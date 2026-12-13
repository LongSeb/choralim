// SPDX-License-Identifier: GPL-3.0-or-later
#include <juce_core/juce_core.h>
#include <catch2/catch_test_macros.hpp>
#include <choralim/host/MonitorSharedMemory.h>
#include "MonitorPaths.h"
#include "MonitorHostClient.h"
#include <choralim/core/rt_safety.hpp>

#include <chrono>
#include <cmath>
#include <limits>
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
    static std::uint32_t workerPid(const MonitorHostClient& client)
    {
        return client.channel_ != nullptr && client.channel_->block() != nullptr
            ? client.channel_->block()->workerPid.load()
            : 0u;
    }
    static bool caughtUp(const MonitorHostClient& client)
    {
        if (client.channel_ == nullptr || client.channel_->block() == nullptr)
            return true;
        return client.queue_.empty()
            && client.channel_->block()->ackCommandSeq.load(std::memory_order_acquire) >= client.sentSeq_;
    }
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

    host::MonitorStatusSnapshot sendCommand(host::MonitorCommandType type,
                                            const juce::String& path = {},
                                            std::uint32_t slotIndex = 0,
                                            std::uint32_t targetSlotIndex = 0,
                                            std::uint32_t flag = 0,
                                            std::uint32_t generation = 1,
                                            double sampleRate = 48000.0,
                                            std::uint32_t maxBlockSize = 128)
    {
        auto& shm = *channel.block();
        shm.sampleRate = sampleRate;
        shm.maxBlockSize = maxBlockSize;
        shm.streamGeneration = generation;
        shm.commandSlotIndex = slotIndex;
        shm.commandTargetSlotIndex = targetSlotIndex;
        shm.commandFlag = flag;
        shm.commandType = static_cast<std::uint32_t>(type);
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
            throw std::runtime_error("Effect worker exited before acknowledging command (exit " +
                                     std::to_string(worker.getExitCode()) + ") " + output.toStdString());
        }
        throw std::runtime_error("Timed out waiting for the effect worker to acknowledge command");
    }

    host::MonitorStatusSnapshot load(const juce::String& path)
    {
        return sendCommand(host::MonitorCommandType::LoadPlugin, path);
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

TEST_CASE("Multi-slot IPC snapshot preserves 6 slots, headroom sanitization, and client state shape", "[monitor]")
{
    auto shm = std::make_unique<host::MonitorShmBlock>();
    host::MonitorStatusSnapshot published;
    published.ackCommandSeq = 7;
    published.status = host::MonitorStatusCode::Active;
    published.activeStreamGeneration = 3;
    published.pluginName = "Gate";
    published.pluginPath = "/fx/Gate.vst3";
    published.editorVisible = true;
    published.latencySamples = 160; // active slots: 16 + 0(bypassed) + 64 + 80 + 0(bypassed) + 0
    for (int i = 0; i < static_cast<int>(host::kMonitorMaxSlots); ++i) {
        host::MonitorSlotSnapshot slot;
        slot.name = "Slot" + std::to_string(i);
        slot.path = "/fx/Slot" + std::to_string(i) + ".vst3";
        slot.bypassed = (i == 1 || i == 4);
        slot.latencySamples = (i == 0 ? 16 : i == 1 ? 32 : i == 2 ? 64 : i == 3 ? 80 : i == 4 ? 128 : 0);
        slot.editorVisible = (i == 2);
        published.slots.push_back(std::move(slot));
    }

    host::publishWorkerStatus(*shm, published);
    host::MonitorStatusSnapshot readBack;
    REQUIRE(host::readWorkerStatus(*shm, readBack));
    REQUIRE(readBack.slots.size() == host::kMonitorMaxSlots);
    CHECK(readBack.ackCommandSeq == 7);
    CHECK(readBack.status == host::MonitorStatusCode::Active);
    CHECK(readBack.latencySamples == 160);
    CHECK(readBack.editorVisible);
    for (std::size_t i = 0; i < host::kMonitorMaxSlots; ++i) {
        CHECK(readBack.slots[i].name == published.slots[i].name);
        CHECK(readBack.slots[i].path == published.slots[i].path);
        CHECK(readBack.slots[i].bypassed == published.slots[i].bypassed);
        CHECK(readBack.slots[i].latencySamples == published.slots[i].latencySamples);
        CHECK(readBack.slots[i].editorVisible == published.slots[i].editorVisible);
    }

    // Internal chain sanitization preserves inter-effect boost headroom while stripping NaN/Inf.
    CHECK(host::sanitizeMonitorInternalSample(3.5f) == 3.5f);
    CHECK(host::sanitizeMonitorInternalSample(-4.0f) == -4.0f);
    CHECK(host::sanitizeMonitorInternalSample(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
    CHECK(host::sanitizeMonitorInternalSample(std::numeric_limits<float>::infinity()) == 0.0f);
    CHECK(host::sanitizeMonitorSample(3.5f) == 1.0f);
    CHECK(host::sanitizeMonitorSample(-4.0f) == -1.0f);

    juce::ScopedJuceInitialiser_GUI juceInit;
    MonitorHostClient client;
    const auto emptyState = client.state();
    CHECK(emptyState["status"].toString() == "empty");
    CHECK(static_cast<int>(emptyState["maxSlots"]) == 6);
    REQUIRE(emptyState["slots"].isArray());
    CHECK(emptyState["slots"].getArray()->isEmpty());
}

TEST_CASE("A single isolated worker chains up to 6 VST3 instances with per-slot bypass, move, removal, and failure isolation",
          "[monitor][fixture]")
{
    const auto file = juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_GAIN_VST3", {});
    if (file.isEmpty())
        SKIP("Set CHORALIM_TEST_GAIN_VST3 to the half-gain VST3 test fixture.");

    Session session;
    session.start();

    auto& shm = *session.channel.block();
    std::uint64_t audioSeq = 0;
    auto processAndVerifyGain = [&](float expectedGain, std::uint32_t count = 128) {
        ++audioSeq;
        shm.requestNumSamples = count;
        shm.requestGeneration = 1;
        for (std::uint32_t i = 0; i < count; ++i)
            shm.inputMono[i] = (static_cast<float>(i) - 64.0f) / 256.0f;
        shm.requestSeq.store(audioSeq, std::memory_order_release);
        const auto until = std::chrono::steady_clock::now() + 1s;
        while (shm.responseSeq.load(std::memory_order_acquire) != audioSeq && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(1ms);
        REQUIRE(shm.responseSeq.load(std::memory_order_acquire) == audioSeq);
        REQUIRE(shm.responseNumSamples == count);
        REQUIRE(shm.responseGeneration == 1);
        for (std::uint32_t i = 0; i < count; ++i) {
            const float dry = (static_cast<float>(i) - 64.0f) / 256.0f;
            REQUIRE(shm.inputMono[i] == dry);
            REQUIRE(std::abs(shm.outputLeft[i] - expectedGain * dry) < 1e-6f);
            REQUIRE(std::abs(shm.outputRight[i] - expectedGain * dry) < 1e-6f);
        }
    };

    // Append 3 serial instances into the same single worker.
    auto st = session.load(file);
    INFO(st.errorMessage);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    REQUIRE(st.slots.size() == 1);
    const std::uint32_t workerPid = shm.workerPid.load();
    REQUIRE(workerPid != 0);
    processAndVerifyGain(0.5f);

    st = session.load(file);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    REQUIRE(st.slots.size() == 2);
    CHECK(shm.workerPid.load() == workerPid);
    processAndVerifyGain(0.25f);

    st = session.load(file);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    REQUIRE(st.slots.size() == 3);
    CHECK(shm.workerPid.load() == workerPid);
    processAndVerifyGain(0.125f, 61);

    // Per-slot bypass and all-bypassed dry.
    st = session.sendCommand(host::MonitorCommandType::SetSlotBypass, {}, 1, 0, 1);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    REQUIRE(st.slots.size() == 3);
    CHECK_FALSE(st.slots[0].bypassed);
    CHECK(st.slots[1].bypassed);
    CHECK_FALSE(st.slots[2].bypassed);
    processAndVerifyGain(0.25f);

    st = session.sendCommand(host::MonitorCommandType::SetSlotBypass, {}, 0, 0, 1);
    REQUIRE(st.slots[0].bypassed);
    processAndVerifyGain(0.5f);

    st = session.sendCommand(host::MonitorCommandType::SetSlotBypass, {}, 2, 0, 1);
    REQUIRE(st.slots[2].bypassed);
    CHECK(st.latencySamples == 0);
    processAndVerifyGain(1.0f); // all slots bypassed -> dry output

    // Un-bypass slot 1 only, then move it across the chain and verify bypass state follows the slot.
    st = session.sendCommand(host::MonitorCommandType::SetSlotBypass, {}, 1, 0, 0);
    REQUIRE_FALSE(st.slots[1].bypassed);
    processAndVerifyGain(0.5f);

    st = session.sendCommand(host::MonitorCommandType::MoveSlot, {}, 1, 0);
    REQUIRE(st.slots.size() == 3);
    CHECK_FALSE(st.slots[0].bypassed);
    CHECK(st.slots[1].bypassed);
    CHECK(st.slots[2].bypassed);
    processAndVerifyGain(0.5f);

    st = session.sendCommand(host::MonitorCommandType::MoveSlot, {}, 0, 2);
    REQUIRE(st.slots.size() == 3);
    CHECK(st.slots[0].bypassed);
    CHECK(st.slots[1].bypassed);
    CHECK_FALSE(st.slots[2].bypassed);
    processAndVerifyGain(0.5f);

    // Failed append must preserve existing slots, their bypass flags, and live audio.
    const juce::TemporaryFile missing(".vst3");
    st = session.load(missing.getFile().getFullPathName());
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    CHECK_FALSE(st.errorMessage.empty());
    REQUIRE(st.slots.size() == 3);
    CHECK(st.slots[0].bypassed);
    CHECK(st.slots[1].bypassed);
    CHECK_FALSE(st.slots[2].bypassed);
    processAndVerifyGain(0.5f);

    // Per-slot removal preserves remaining slots and their bypass states.
    st = session.sendCommand(host::MonitorCommandType::UnloadPlugin, {}, 0);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    REQUIRE(st.slots.size() == 2);
    CHECK(st.slots[0].bypassed);
    CHECK_FALSE(st.slots[1].bypassed);
    processAndVerifyGain(0.5f);

    st = session.sendCommand(host::MonitorCommandType::SetSlotBypass, {}, 0, 0, 0);
    processAndVerifyGain(0.25f);

    // Fill to the 6-slot maximum and verify serial compounding (0.5^6 = 1/64) and 7th-slot rejection.
    for (int extra = 0; extra < 4; ++extra) {
        st = session.load(file);
        REQUIRE(st.status == host::MonitorStatusCode::Active);
    }
    REQUIRE(st.slots.size() == host::kMonitorMaxSlots);
    processAndVerifyGain(1.0f / 64.0f);

    st = session.load(file);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    CHECK_FALSE(st.errorMessage.empty());
    REQUIRE(st.slots.size() == host::kMonitorMaxSlots);
    processAndVerifyGain(1.0f / 64.0f);

    // Unload all slots cleanly.
    st = session.sendCommand(host::MonitorCommandType::UnloadPlugin, {}, host::kMonitorAllSlots);
    REQUIRE(st.status == host::MonitorStatusCode::Empty);
    CHECK(st.slots.empty());
    CHECK(shm.workerReadyForAudio.load() == 0);
    CHECK(session.worker.isRunning());
}

TEST_CASE("MonitorHostClient drives a multi-slot chain over one block pipeline with RT safety, bypass, move, and dry fallback",
          "[monitor][fixture]")
{
    const auto path = juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_GAIN_VST3", {});
    if (path.isEmpty())
        SKIP("Set CHORALIM_TEST_GAIN_VST3 to the half-gain VST3 test fixture.");

    juce::ScopedJuceInitialiser_GUI juceInit;
    MonitorHostClient client;
    client.setStreamFormat(48000, 128);

    auto waitUntilSettled = [&]() {
        const auto until = std::chrono::steady_clock::now() + 8s;
        while (std::chrono::steady_clock::now() < until) {
            MonitorClientTest::tick(client);
            const auto st = client.state();
            const auto status = st["status"].toString();
            if (MonitorClientTest::caughtUp(client) && status != "loading")
                return st;
            std::this_thread::sleep_for(5ms);
        }
        return client.state();
    };

    auto waitWorkerAudioReady = [&]() {
        const auto until = std::chrono::steady_clock::now() + 1s;
        while (!MonitorClientTest::ready(client) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(1ms);
        REQUIRE(MonitorClientTest::ready(client));
    };

    auto verifyChainGain = [&](float expectedGain, bool checkZeroAllocs = false) {
        client.resetPipeline();
        std::array<float, 128> dry{}, left{}, right{};
        const auto signal = [](int i) { return i < 0 ? 0.0f : static_cast<float>((i % 241) - 120) / 256.0f; };
        int pos = 0;
        if (checkZeroAllocs)
            choralim::core::resetRealTimeAllocationCount();
        for (int n : {128, 61, 67, 128}) {
            for (int i = 0; i < n; ++i)
                dry[static_cast<std::size_t>(i)] = signal(pos + i);
            bool wet = false;
            if (checkZeroAllocs) {
                const choralim::core::RTAllocGuard guard;
                wet = client.processRt(dry.data(), left.data(), right.data(), n);
            } else {
                wet = client.processRt(dry.data(), left.data(), right.data(), n);
            }
            REQUIRE(wet);
            for (int i = 0; i < n; ++i) {
                const auto idx = static_cast<std::size_t>(i);
                REQUIRE(dry[idx] == signal(pos + i));
                REQUIRE(std::abs(left[idx] - expectedGain * signal(pos + i - 128)) < 1e-6f);
                REQUIRE(std::abs(right[idx] - left[idx]) < 1e-6f);
            }
            pos += n;
            waitWorkerAudioReady();
        }
        if (checkZeroAllocs)
            CHECK(choralim::core::getRealTimeAllocationCount() == 0);
    };

    // Load 3 instances sequentially into ONE worker and verify one-block pipeline throughout.
    client.load(juce::File(path));
    auto st = waitUntilSettled();
    INFO(st["error"].toString().toStdString());
    REQUIRE(st["status"].toString() == "active");
    REQUIRE(static_cast<int>(st["maxSlots"]) == 6);
    REQUIRE(st["slots"].getArray()->size() == 1);
    const std::uint32_t pid = MonitorClientTest::workerPid(client);
    REQUIRE(pid != 0);
    CHECK(static_cast<int>(st["pipelineSamples"]) == 128);
    CHECK(std::abs(client.insertDelayMs() - 128.0 / 48.0) < 0.001);
    verifyChainGain(0.5f);

    client.load(juce::File(path));
    st = waitUntilSettled();
    REQUIRE(st["status"].toString() == "active");
    REQUIRE(st["slots"].getArray()->size() == 2);
    CHECK(MonitorClientTest::workerPid(client) == pid);
    CHECK(static_cast<int>(st["pipelineSamples"]) == 128);
    CHECK(std::abs(client.insertDelayMs() - 128.0 / 48.0) < 0.001);
    verifyChainGain(0.25f);

    client.load(juce::File(path));
    st = waitUntilSettled();
    REQUIRE(st["status"].toString() == "active");
    REQUIRE(st["slots"].getArray()->size() == 3);
    CHECK(MonitorClientTest::workerPid(client) == pid);
    verifyChainGain(0.125f, true /* checkZeroAllocs */);

    // Invalid append keeps existing 3 slots active and surfaces error (even across timer ticks).
    const juce::TemporaryFile missing(".vst3");
    client.load(missing.getFile());
    MonitorClientTest::tick(client);
    st = client.state();
    CHECK(st["status"].toString() == "active");
    CHECK(st["error"].toString().isNotEmpty());
    REQUIRE(st["slots"].getArray()->size() == 3);
    verifyChainGain(0.125f);

    // Per-slot editor visibility tracks its slot across moves and unrelated removals.
    client.showEditor(1);
    st = waitUntilSettled();
    REQUIRE(st["slots"].getArray()->size() == 3);
    CHECK(static_cast<bool>(st["editorVisible"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[0]["editorVisible"]));
    CHECK(static_cast<bool>((*st["slots"].getArray())[1]["editorVisible"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[2]["editorVisible"]));

    // Per-slot bypass and move keep slot metadata, editor ownership, and audio in sync.
    client.setSlotBypassed(1, true);
    st = waitUntilSettled();
    REQUIRE(st["slots"].getArray()->size() == 3);
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[0]["bypassed"]));
    CHECK(static_cast<bool>((*st["slots"].getArray())[1]["bypassed"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[2]["bypassed"]));
    verifyChainGain(0.25f);

    client.moveSlot(1, 0);
    st = waitUntilSettled();
    REQUIRE(st["slots"].getArray()->size() == 3);
    CHECK(static_cast<bool>((*st["slots"].getArray())[0]["bypassed"]));
    CHECK(static_cast<bool>((*st["slots"].getArray())[0]["editorVisible"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[1]["bypassed"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[1]["editorVisible"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[2]["bypassed"]));
    verifyChainGain(0.25f);

    client.hideEditor(0);
    st = waitUntilSettled();
    CHECK_FALSE(static_cast<bool>(st["editorVisible"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[0]["editorVisible"]));

    // Stream format change re-prepares all slots while preserving order and bypass flags.
    client.setStreamFormat(48000, 64);
    st = waitUntilSettled();
    REQUIRE(st["status"].toString() == "active");
    REQUIRE(st["slots"].getArray()->size() == 3);
    CHECK(static_cast<int>(st["pipelineSamples"]) == 64);
    CHECK(static_cast<bool>((*st["slots"].getArray())[0]["bypassed"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[1]["bypassed"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[2]["bypassed"]));
    client.setStreamFormat(48000, 128);
    st = waitUntilSettled();
    REQUIRE(st["status"].toString() == "active");
    CHECK(static_cast<int>(st["pipelineSamples"]) == 128);
    verifyChainGain(0.25f);

    // Global bypass (Ctrl+Shift+B) falls back to dry while preserving per-slot bypass flags.
    client.setBypassed(true);
    st = client.state();
    CHECK(static_cast<bool>(st["bypassed"]));
    CHECK(static_cast<int>(st["pipelineSamples"]) == 0);
    CHECK(client.insertDelayMs() == 0.0);
    CHECK(static_cast<bool>((*st["slots"].getArray())[0]["bypassed"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[1]["bypassed"]));
    std::array<float, 128> dry{}, out{};
    dry.fill(0.4f);
    out = dry;
    CHECK_FALSE(client.processRt(dry.data(), out.data(), nullptr, 128));
    CHECK(out == dry);
    client.setBypassed(false);
    verifyChainGain(0.25f);

    // Bypassing every remaining active slot yields zero-delay dry passthrough.
    client.setSlotBypassed(1, true);
    client.setSlotBypassed(2, true);
    st = waitUntilSettled();
    CHECK_FALSE(static_cast<bool>(st["bypassed"])); // global bypass still off
    CHECK(static_cast<int>(st["pipelineSamples"]) == 0);
    CHECK(static_cast<int>(st["latencySamples"]) == 0);
    CHECK(client.insertDelayMs() == 0.0);
    out = dry;
    CHECK_FALSE(client.processRt(dry.data(), out.data(), nullptr, 128));
    CHECK(out == dry);

    // Re-enable slot 2, remove the two bypassed slots, and verify the surviving slot still processes.
    client.setSlotBypassed(2, false);
    st = waitUntilSettled();
    CHECK(static_cast<int>(st["pipelineSamples"]) == 128);
    verifyChainGain(0.5f);

    client.unloadSlot(0);
    client.unloadSlot(0);
    st = waitUntilSettled();
    REQUIRE(st["status"].toString() == "active");
    REQUIRE(st["slots"].getArray()->size() == 1);
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[0]["bypassed"]));
    verifyChainGain(0.5f);

    // Removing the last slot returns to empty dry state cleanly.
    client.unloadSlot(0);
    st = waitUntilSettled();
    CHECK(st["status"].toString() == "empty");
    CHECK(st["slots"].getArray()->isEmpty());
    CHECK(client.insertDelayMs() == 0.0);
    out = dry;
    CHECK_FALSE(client.processRt(dry.data(), out.data(), nullptr, 128));
    CHECK(out == dry);
}
} // namespace
