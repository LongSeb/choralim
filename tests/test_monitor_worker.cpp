// SPDX-License-Identifier: GPL-3.0-or-later
#include <juce_core/juce_core.h>
#include <catch2/catch_test_macros.hpp>
#include <choralim/host/MonitorSharedMemory.h>
#include "MonitorPaths.h"
#include "MonitorHostClient.h"
#include <choralim/core/rt_safety.hpp>

#include <chrono>
#include <thread>

namespace choralim::app {
struct MonitorClientTest {
    static void tick(MonitorHostClient& client) { client.timerCallback(); }
    static bool ready(const MonitorHostClient& client)
    {
        const auto& shm = *client.rtShm_;
        return shm.responseSeq.load() == client.rtLastSeq_;
    }
    static void stopWorker(MonitorHostClient& client) { client.process_->kill(); }
    static void connect(MonitorHostClient& client, host::MonitorShmBlock& shm)
    {
        client.rtShm_ = &shm;
        client.rtDelay_ = 128;
        client.rtEngaged_.store(true);
        shm.workerReadyForAudio.store(1);
    }
};
} // namespace choralim::app

namespace {
namespace host = choralim::host;
using namespace std::chrono_literals;

struct Session {
    host::MonitorSharedChannel channel;
    juce::ChildProcess worker;
    ~Session()
    {
        if (auto* shared = channel.block())
            shared->shutdownRequested.store(1);
        if (worker.isRunning() && !worker.waitForProcessToFinish(2000))
            worker.kill();
    }

    void start()
    {
        const auto session = host::makeMonitorSessionId();
        std::string error;
        const bool created = channel.create(session, &error);
        INFO(error);
        REQUIRE(created);
        const juce::StringArray args{workerPath, "--session", juce::String(session)};
        REQUIRE(worker.start(args));
    }

    host::MonitorStatusSnapshot load(const juce::String& path)
    {
        auto& shm = *channel.block();
        shm.sampleRate = 48000;
        shm.maxBlockSize = 128;
        shm.streamGeneration = 1;
        shm.commandType = static_cast<std::uint32_t>(host::MonitorCommandType::LoadPlugin);
        host::copyCString(shm.commandPluginPath, sizeof(shm.commandPluginPath), path.toStdString());
        const auto seq = shm.commandSeq.fetch_add(1) + 1;
        const auto until = std::chrono::steady_clock::now() + 15s;
        host::MonitorStatusSnapshot status;
        while (worker.isRunning() && std::chrono::steady_clock::now() < until) {
            if (host::readWorkerStatus(shm, status) && status.ackCommandSeq == seq &&
                status.status != host::MonitorStatusCode::Loading)
                return status;
            std::this_thread::sleep_for(5ms);
        }
        if (!worker.isRunning()) {
            const auto output = worker.readAllProcessOutput();
            throw std::runtime_error("Effect worker exited before acknowledging load (exit " +
                                     std::to_string(worker.getExitCode()) + ") " + output.toStdString());
        }
        throw std::runtime_error("Timed out waiting for the effect worker to acknowledge load");
    }
};

TEST_CASE("An invalid effect does not terminate the monitor worker", "[monitor]")
{
    Session session;
    session.start();
    const juce::TemporaryFile missing(".vst3");
    const auto rejected = session.load(missing.getFile().getFullPathName());
    REQUIRE(rejected.status == host::MonitorStatusCode::Error);
    CHECK_FALSE(rejected.errorMessage.empty());
    CHECK(session.channel.block()->workerReadyForAudio.load() == 0);
    CHECK(session.worker.isRunning());
}

TEST_CASE("The isolated VST3 gain fixture processes a dry mono block in stereo", "[monitor][fixture]")
{
    const auto file = juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_GAIN_VST3", {});
    if (file.isEmpty())
        SKIP("Set CHORALIM_TEST_GAIN_VST3 to the half-gain VST3 test fixture.");
    juce::ChildProcess scanner;
    const juce::StringArray args{scannerPath, "--scan", file};
    REQUIRE(scanner.start(args));
    REQUIRE(scanner.waitForProcessToFinish(15000));
    REQUIRE(scanner.getExitCode() == 0);
    CHECK(static_cast<bool>(juce::JSON::parse(scanner.readAllProcessOutput())["ok"]));
    Session session;
    session.start();
    const auto loaded = session.load(file);
    INFO(loaded.errorMessage);
    REQUIRE(loaded.status == host::MonitorStatusCode::Active);
    auto& shm = *session.channel.block();
    for (std::uint64_t seq = 1; seq <= 8; ++seq) {
        const std::uint32_t count = seq % 2 ? 128 : 61;
        shm.requestNumSamples = count;
        shm.requestGeneration = 1;
        for (std::uint32_t i = 0; i < count; ++i)
            shm.inputMono[i] = (static_cast<float>(i) - 64.0f) / 256.0f;
        shm.requestSeq.store(seq);
        const auto until = std::chrono::steady_clock::now() + 1s;
        while (shm.responseSeq.load() != seq && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(1ms);
        REQUIRE(shm.responseSeq.load() == seq);
        REQUIRE(shm.responseNumSamples == count);
        REQUIRE(shm.responseGeneration == 1);
        for (std::uint32_t i = 0; i < count; ++i) {
            const float dry = (static_cast<float>(i) - 64.0f) / 256.0f;
            REQUIRE(shm.inputMono[i] == dry);
            REQUIRE(shm.outputLeft[i] == 0.5f * dry);
            REQUIRE(shm.outputRight[i] == 0.5f * dry);
        }
    }
}
using choralim::app::MonitorHostClient;
using choralim::app::MonitorClientTest;

TEST_CASE("A stalled insert cannot block the device or replay a late block", "[monitor]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    auto shm = std::make_unique<host::MonitorShmBlock>();
    MonitorHostClient client;
    MonitorClientTest::connect(client, *shm);
    std::array<float, 128> mono{}, output{};
    mono.fill(0.25f);
    bool allWet = true;
    choralim::core::resetRealTimeAllocationCount();
    {
        const choralim::core::RTAllocGuard guard;
        for (int i = 0; i < 4096; ++i)
            allWet &= client.processRt(mono.data(), output.data(), nullptr, 128);
    }
    const auto allocations = choralim::core::getRealTimeAllocationCount();
    CHECK(allocations == 0);
    CHECK(allWet);
    CHECK(shm->requestSeq.load() == 1);
    CHECK(static_cast<juce::int64>(client.state()["lateBlocks"]) == 4095);
    shm->outputLeft[0] = 0.75f;
    shm->responseNumSamples = 128;
    shm->responseSeq.store(1);
    REQUIRE(client.processRt(mono.data(), output.data(), nullptr, 128));
    CHECK(output.front() == 0.0f);
    CHECK(shm->requestSeq.load() == 2);
}

TEST_CASE("The device client delays wet audio one buffer across short blocks and survives a worker exit", "[monitor][fixture]")
{
    const auto path = juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_GAIN_VST3", {});
    if (path.isEmpty()) SKIP("Set CHORALIM_TEST_GAIN_VST3 to the half-gain VST3 test fixture.");
    juce::ScopedJuceInitialiser_GUI juceInit;
    MonitorHostClient client;
    client.setStreamFormat(48000, 128);
    client.load(juce::File(path));
    auto waitForState = [&](const char* status) {
        const auto until = std::chrono::steady_clock::now() + 8s;
        while (std::chrono::steady_clock::now() < until) {
            MonitorClientTest::tick(client);
            const auto state = client.state()["status"].toString();
            if (state == status) return true;
            if (state == "error") break;
            std::this_thread::sleep_for(5ms);
        }
        return false;
    };
    const bool active = waitForState("active");
    INFO(client.state()["error"].toString().toStdString());
    REQUIRE(active);
    CHECK(static_cast<int>(client.state()["pipelineSamples"]) == 128);
    CHECK(std::abs(client.insertDelayMs() - 128.0 / 48.0) < 0.001);
    std::array<float, 128> dry{}, left{}, right{};
    const auto signal = [](int i) { return i < 0 ? 0.0f : static_cast<float>((i % 241) - 120) / 256.0f; };
    int pos = 0;
    for (int n : {128, 61, 42, 128, 128, 12, 67, 128}) {
        for (int i = 0; i < n; ++i) dry[static_cast<std::size_t>(i)] = signal(pos + i);
        REQUIRE(client.processRt(dry.data(), left.data(), right.data(), n));
        for (int i = 0; i < n; ++i) {
            const auto slot = static_cast<std::size_t>(i);
            REQUIRE(dry[slot] == signal(pos + i));
            REQUIRE(left[slot] == 0.5f * signal(pos + i - 128));
            REQUIRE(right[slot] == left[slot]);
        }
        pos += n;
        const auto until = std::chrono::steady_clock::now() + 1s;
        while (!MonitorClientTest::ready(client) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(1ms);
        REQUIRE(MonitorClientTest::ready(client));
    }
    client.setBypassed(true);
    CHECK(client.insertDelayMs() == 0.0);
    left = dry;
    CHECK_FALSE(client.processRt(dry.data(), left.data(), nullptr, 128));
    CHECK(left == dry);
    client.setBypassed(false);
    REQUIRE(client.processRt(dry.data(), left.data(), nullptr, 128));
    CHECK(std::all_of(left.begin(), left.end(), [](float v) { return v == 0.0f; }));
    MonitorClientTest::stopWorker(client);
    REQUIRE(waitForState("error"));
    CHECK(client.insertDelayMs() == 0.0);
    left = dry;
    CHECK_FALSE(client.processRt(dry.data(), left.data(), nullptr, 128));
    CHECK(left == dry);
}
} // namespace
