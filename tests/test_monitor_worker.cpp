// SPDX-License-Identifier: GPL-3.0-or-later
#include <juce_core/juce_core.h>
#include <catch2/catch_test_macros.hpp>
#include <choralim/host/MonitorSharedMemory.h>
#include "MonitorPaths.h"
#include "MonitorHostClient.h"
#include "TakeTransport.h"
#include <choralim/core/rt_safety.hpp>
#include <choralim/core/version.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace choralim::app {
struct MonitorClientTest {
    // Use a private mailbox so tests can suspend publication without a live
    // worker racing the test thread or a real device callback.
    static host::MonitorShmBlock& beginLoad(MonitorHostClient& client)
    {
        client.channel_ = std::make_unique<host::MonitorSharedChannel>();
        REQUIRE(client.channel_->create(host::makeMonitorSessionId()));
        client.status_ = MonitorHostClient::Status::Loading;
        client.pendingLoads_ = 1;
        client.formatDirty_.store(false); // Initial load already carries the stream format.
        client.enqueue(MonitorHostClient::Command::Load);
        client.pumpCommands();
        return *client.channel_->block();
    }

    static void refresh(MonitorHostClient& client) { client.refreshFromWorker(); }
    static std::size_t queued(const MonitorHostClient& client) { return client.queue_.size(); }
    static void expireLoad(MonitorHostClient& client) { client.loadStartedMs_ = host::steadyClockMillis() - 61000; }
    static void tick(MonitorHostClient& client) { client.timerCallback(); }
    static bool ready(const MonitorHostClient& client)
    {
        const auto& shm = *client.rtShm_;
        return shm.responseSeq.load() == client.rtLastSeq_;
    }
   #if JUCE_MAC
    static void stallWorker(MonitorHostClient& client, bool attached)
    {
        client.process_ = std::make_unique<juce::ChildProcess>();
        REQUIRE(client.process_->start(juce::StringArray{"/bin/sleep", "10"}, 0));
        const auto now = host::steadyClockMillis();
        client.spawnedMs_ = now - 11000;
        if (attached) {
            auto* shm = client.channel_->block();
            shm->workerPid.store(host::currentProcessId());
            shm->workerHeartbeatMs.store(now - 3000);
        }
    }
   #endif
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
    static void connect(MonitorHostClient& client, host::MonitorShmBlock& shm, int delay = 128, int fadeSamples = 32)
    {
        client.rtShm_ = &shm;
        client.rtDelay_ = delay;
        client.rtFadeSamples_ = fadeSamples;
        client.rtGeneration_ = 1;
        client.rtEngaged_.store(true);
        shm.workerReadyForAudio.store(1);
    }
};
} // namespace choralim::app

namespace {
namespace host = choralim::host;
using namespace std::chrono_literals;
using choralim::app::MonitorHostClient;
using choralim::app::MonitorClientTest;

#ifdef CHORALIM_BUILTIN_GAIN_VST3
constexpr auto builtInGain = CHORALIM_BUILTIN_GAIN_VST3;
#else
constexpr auto builtInGain = "";
#endif

juce::String gainFixture()
{
    const auto path = juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_GAIN_VST3", builtInGain);
    if (path.isEmpty())
        SKIP("Set CHORALIM_TEST_GAIN_VST3 to the half-gain VST3 test fixture.");
    return path;
}

juce::String runHelper(const juce::StringArray& args, juce::uint32 expectedExit,
                       int streams = juce::ChildProcess::wantStdOut)
{
    INFO(args.joinIntoString(" ").toStdString());
    juce::ChildProcess process;
    REQUIRE(process.start(args, streams));
    if (!process.waitForProcessToFinish(15000)) {
        process.kill();
        FAIL("Host helper timed out");
    }
    const auto output = process.readAllProcessOutput().trim();
    INFO(output.toStdString());
    REQUIRE(process.getExitCode() == expectedExit);
    return output;
}

juce::var helperJson(const juce::StringArray& args, juce::uint32 expectedExit)
{
    // Stdout is the protocol. JUCE and macOS diagnostics may appear on stderr.
    const auto output = runHelper(args, expectedExit);
    INFO(output.toStdString());
    REQUIRE_FALSE(output.containsChar('\n'));
    auto json = juce::JSON::parse(output);
    REQUIRE(json.isObject());
    return json;
}

juce::var settledState(MonitorHostClient& client)
{
    const auto until = std::chrono::steady_clock::now() + 15s;
    while (std::chrono::steady_clock::now() < until) {
        MonitorClientTest::tick(client);
        if (MonitorClientTest::caughtUp(client)) {
            // An acknowledgement can land between the timer's snapshot and caughtUp().
            MonitorClientTest::tick(client);
            auto state = client.state();
            if (state["status"].toString() != "loading" && !static_cast<bool>(state["resetting"]))
                return state;
        }
        std::this_thread::sleep_for(5ms);
    }
    FAIL("Monitor host did not settle: " << juce::JSON::toString(client.state()).toStdString());
}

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
        while (std::chrono::steady_clock::now() < until) {
            if (host::readWorkerStatus(shm, status) && status.ackCommandSeq == seq &&
                status.status != host::MonitorStatusCode::Loading)
                return status;
            if (!worker.isRunning())
                break;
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

    float* nextInput()
    {
        auto& shm = *channel.block();
        return shm.audio(shm.requestSeq.load() + 1).inputMono;
    }

    const host::MonitorAudioBlock& process(std::uint32_t count, std::uint32_t generation)
    {
        auto& shm = *channel.block();
        const auto seq = shm.requestSeq.load() + 1;
        auto& block = shm.audio(seq);
        block.requestNumSamples = count;
        block.requestGeneration = generation;
        shm.requestSeq.store(seq, std::memory_order_release);
        const auto until = std::chrono::steady_clock::now() + 2s;
        while (shm.responseSeq.load() != seq && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(1ms);
        REQUIRE(shm.responseSeq.load() == seq);
        REQUIRE(block.responseGeneration == generation);
        return block;
    }

    void verifyGain(float gain, std::uint32_t count = 128, std::uint32_t generation = 1)
    {
        REQUIRE(count <= host::kMonitorMaxBlockSamples);
        const auto signal = [](std::uint32_t i) { return (static_cast<float>(i) - 64.0f) / 256.0f; };
        auto* input = nextInput();
        for (std::uint32_t i = 0; i < count; ++i)
            input[i] = signal(i);
        const auto& block = process(count, generation);
        REQUIRE(block.responseNumSamples == count);
        for (std::uint32_t i = 0; i < count; ++i) {
            REQUIRE(block.inputMono[i] == signal(i));
            REQUIRE(block.outputLeft[i] == gain * signal(i));
            REQUIRE(block.outputRight[i] == gain * signal(i));
        }
    }
};

TEST_CASE("Monitor helpers advertise compatible IPC and reject malformed commands", "[monitor]")
{
    for (const auto* tool : {scannerPath, workerPath}) {
        const bool scanner = juce::String(tool) == scannerPath;
        const auto info = helperJson({tool, "--protocol"}, 0);
        const auto name = info["tool"].toString();
        CHECK(name == (scanner ? "choralim-scanner" : "choralim-plugin-host"));
        CHECK(info["protocol"].toString() == (scanner ? "choralim.scanner" : "choralim.plugin-host"));
        CHECK(static_cast<int>(info["protocolVersion"]) == (scanner ? 1 : 3));
        CHECK(info["coreVersion"].toString() == choralim::core::kVersionString);
        const auto* capabilities = info["capabilities"].getArray();
        REQUIRE(capabilities != nullptr);
        if (scanner) {
            CHECK(capabilities->contains("vst3-scan"));
        } else {
            CHECK(static_cast<int>(info["shmVersion"]) == static_cast<int>(host::kMonitorShmVersion));
            CHECK(capabilities->contains("shared-memory-audio"));
            CHECK(capabilities->contains("serial-chain"));
        }
        CHECK(runHelper({tool, "--version"}, 0) == name + " " + choralim::core::kVersionString);
        CHECK(runHelper({tool, "--help"}, 0).contains(scanner ? "--scan" : "--session"));
        CHECK(runHelper({tool}, 2, juce::ChildProcess::wantStdErr).contains("Usage:"));
        CHECK(runHelper({tool, "--unsupported"}, 2, juce::ChildProcess::wantStdErr).contains("--unsupported"));
    }
}

TEST_CASE("Scanner distinguishes invalid arguments from an effect it cannot load", "[monitor]")
{
    CHECK(runHelper({scannerPath, "--help", "extra"}, 2, juce::ChildProcess::wantStdErr).contains("Usage:"));
    const auto usage = helperJson({scannerPath, "--scan"}, 2);
    CHECK_FALSE(static_cast<bool>(usage["ok"]));
    CHECK(usage["error"].toString().contains("--scan"));
    const auto blank = helperJson({scannerPath, "--scan", "  "}, 1);
    CHECK_FALSE(static_cast<bool>(blank["ok"]));
    CHECK(blank["error"].toString().contains("empty"));
    const juce::TemporaryFile missing(".vst3"), malformed(".vst3"), unsupported(".txt");
    REQUIRE(unsupported.getFile().create().wasOk());
    REQUIRE(malformed.getFile().create().wasOk());
    for (const auto* candidate : {&missing, &unsupported, &malformed}) {
        const auto path = candidate->getFile().getFullPathName();
        CAPTURE(path.toStdString());
        const auto result = helperJson({scannerPath, "--scan", path}, 1);
        REQUIRE(result["ok"].isBool());
        CHECK_FALSE(static_cast<bool>(result["ok"]));
        CHECK(result["error"].toString().isNotEmpty());
        CHECK(result["name"].toString().isEmpty());
        CHECK(result["manufacturer"].toString().isEmpty());
    }
}

#ifdef CHORALIM_SELF_VST3
TEST_CASE("The scanner identifies Choralim and rejects a recursive monitor insert", "[monitor][host-edge]")
{
    const juce::File ownPlugin(CHORALIM_SELF_VST3);
    REQUIRE(ownPlugin.exists());
    const auto result = helperJson({scannerPath, "--scan", ownPlugin.getFullPathName()}, 1);
    CHECK_FALSE(static_cast<bool>(result["ok"]));
    CHECK(result["name"].toString().containsIgnoreCase("Choralim"));
    CHECK(result["error"].toString().contains("self-load"));
}
#endif

TEST_CASE("Interrupted monitor status writes leave the last complete snapshot intact", "[monitor][host-edge]")
{
    using Code = host::MonitorStatusCode;
    CHECK(std::string_view(host::monitorStatusToString(Code::Empty)) == "empty");
    CHECK(std::string_view(host::monitorStatusToString(Code::Loading)) == "loading");
    CHECK(std::string_view(host::monitorStatusToString(Code::Active)) == "active");
    CHECK(std::string_view(host::monitorStatusToString(Code::Error)) == "error");
    CHECK(std::string_view(host::monitorStatusToString(static_cast<Code>(999u))) == "error");
    CHECK_FALSE(host::isProcessAlive(0));
    CHECK(host::isProcessAlive(host::currentProcessId()));
    CHECK(host::sanitizeMonitorSample(std::numeric_limits<float>::quiet_NaN()) == 0.f);

    auto shm = std::make_unique<host::MonitorShmBlock>();
    host::MonitorStatusSnapshot last;
    last.ackCommandSeq = 4;
    last.pluginName = "Last complete";
    shm->statusVersion.store(1);
    shm->statusAckCommandSeq = 5;
    REQUIRE_FALSE(host::readWorkerStatus(*shm, last));
    CHECK(last.ackCommandSeq == 4);
    CHECK(last.pluginName == "Last complete");

    shm->statusCode = 999u;
    shm->slotCount = static_cast<std::uint32_t>(host::kMonitorMaxSlots) + 1;
    shm->latencySamples = -5;
    shm->slots[0].latencySamples = -10;
    std::fill_n(shm->slots[0].name, sizeof(shm->slots[0].name), 'x');
    host::copyCString(shm->slots[0].name, 0, "ignored");
    CHECK(host::readCString(nullptr, 42).empty());
    shm->statusVersion.store(2);
    REQUIRE(host::readWorkerStatus(*shm, last));
    CHECK(last.ackCommandSeq == 5);
    CHECK(last.status == Code::Error);
    CHECK(last.latencySamples == 0);
    REQUIRE(last.slots.size() == host::kMonitorMaxSlots);
    CHECK(last.slots[0].latencySamples == 0);
    CHECK(last.slots[0].name == std::string(sizeof(shm->slots[0].name), 'x'));
}

TEST_CASE("The monitor client waits for a coherent generation before enabling wet audio", "[monitor][host-edge]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    MonitorHostClient client;
    client.unloadSlot(-1);
    client.setSlotBypassed(0, true);
    client.moveSlot(0, 1);
    client.showEditor();
    client.hideEditor();
    client.resetEffects();
    MonitorClientTest::tick(client);
    CHECK(client.state()["status"].toString() == "empty");

    auto& shm = MonitorClientTest::beginLoad(client);
    shm.statusVersion.store(1);
    MonitorClientTest::refresh(client);
    CHECK(client.state()["status"].toString() == "loading");
    shm.statusVersion.store(2);
    host::MonitorStatusSnapshot snap;
    snap.status = host::MonitorStatusCode::Active;
    snap.slots.resize(1);
    snap.slots.front().name = "First";
    snap.activeStreamGeneration = shm.streamGeneration + 1;
    auto deliver = [&] {
        host::publishWorkerStatus(shm, snap);
        MonitorClientTest::refresh(client);
    };
    deliver();
    CHECK(client.slotCount() == 0); // Previous acknowledgement.
    snap.ackCommandSeq = shm.commandSeq.load();
    deliver();
    REQUIRE(client.slotCount() == 1);
    CHECK(static_cast<bool>(client.state()["resetting"]));
    CHECK(client.insertDelayMs() == 0.);
    snap.activeStreamGeneration = shm.streamGeneration;
    deliver();
    CHECK_FALSE(static_cast<bool>(client.state()["resetting"]));
    CHECK(client.insertDelayMs() > 0.);

    SECTION("Unexpected removal reports the reason and falls back to dry")
    {
        snap.slots.clear();
        snap.status = host::MonitorStatusCode::Empty;
        deliver();
        CHECK(client.state()["status"].toString() == "error");
        CHECK(client.state()["error"].toString().contains("unloaded"));
    }
    SECTION("An active response with no slots cannot leave a phantom effect")
    {
        snap.slots.clear();
        deliver();
        CHECK(client.state()["status"].toString() == "empty");
        CHECK(client.state()["name"].toString().isEmpty());
    }
    SECTION("The last slot's unload acknowledgement clears the client")
    {
        client.unloadSlot(0);
        CHECK(shm.commandType == static_cast<std::uint32_t>(host::MonitorCommandType::UnloadPlugin));
        snap.ackCommandSeq = shm.commandSeq.load();
        snap.slots.clear();
        snap.status = host::MonitorStatusCode::Empty;
        deliver();
        CHECK(client.state()["status"].toString() == "empty");
        CHECK(client.state()["error"].toString().isEmpty());
    }
    CHECK(client.slotCount() == 0);
    CHECK(client.insertDelayMs() == 0.);
}

#if JUCE_MAC
TEST_CASE("Missing attach and expired worker heartbeat both disarm monitoring", "[monitor][host-edge]")
{
    // A sleeping child has no access to the private mailbox. Timeout checks
    // exercise real process teardown without a timing race or a hung plug-in.
    juce::ScopedJuceInitialiser_GUI juceInit;
    for (bool attached : {false, true}) {
        MonitorHostClient client;
        MonitorClientTest::beginLoad(client);
        MonitorClientTest::stallWorker(client, attached);
        MonitorClientTest::tick(client);
        CHECK(client.state()["status"].toString() == "error");
        CHECK(client.state()["error"].toString().contains(attached ? "stopped responding" : "did not start"));
        CHECK(client.slotCount() == 0);
        CHECK(MonitorClientTest::workerPid(client) == 0);
        CHECK(client.insertDelayMs() == 0.);
    }
}
#endif

TEST_CASE("Duplicate pending editor requests collapse and unload cancels them", "[monitor][host-edge]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    MonitorHostClient client;
    auto& shm = MonitorClientTest::beginLoad(client);
    client.showEditor(-1);
    client.showEditor(1);
    CHECK(MonitorClientTest::queued(client) == 0);
    client.showEditor(0);
    client.showEditor(0);
    CHECK(MonitorClientTest::queued(client) == 1);
    CHECK(shm.commandType == static_cast<std::uint32_t>(host::MonitorCommandType::LoadPlugin));
    client.unload();
    CHECK(MonitorClientTest::queued(client) == 1);
    CHECK(client.state()["status"].toString() == "empty");
}

TEST_CASE("A timed out monitor load discards queued effects and allows a fresh insert", "[monitor][host-edge]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    const juce::File file(gainFixture());
    MonitorHostClient client;
    client.load(file);
    REQUIRE(settledState(client)["status"].toString() == "active");
    client.load(file);
    client.load(file);
    MonitorClientTest::expireLoad(client);
    MonitorClientTest::tick(client);
    CHECK(client.state()["status"].toString() == "error");
    CHECK(client.state()["error"].toString().contains("too long"));
    CHECK(client.insertDelayMs() == 0.);
    CHECK(client.slotCount() == 0);
    CHECK(MonitorClientTest::workerPid(client) == 0);
    CHECK(MonitorClientTest::queued(client) == 0);
    client.load(file);
    CHECK(settledState(client)["status"].toString() == "active");
    CHECK(client.slotCount() == 1);
}

TEST_CASE("Monitor sessions reject collisions and incompatible or expired mappings", "[monitor]")
{
    host::MonitorSharedChannel owner, peer;
    const auto id = host::makeMonitorSessionId();
    std::string error;
    REQUIRE(owner.create(id));
    REQUIRE_FALSE(peer.create(id, &error));
    CHECK_FALSE(error.empty());
    REQUIRE(peer.open(id));
    CHECK(std::as_const(peer).block()->hostPid == host::currentProcessId());
    CHECK(owner.block()->workerPid.load() == host::currentProcessId());
    peer.close();
    owner.block()->version = host::kMonitorShmVersion + 1;
    CHECK(runHelper({workerPath, "--session", juce::String(id)}, 1, juce::ChildProcess::wantStdErr)
              .contains("Incompatible"));
    owner.close();
    CHECK_FALSE(peer.open(id));
    CHECK_FALSE(peer.open("invalid/name"));
    CHECK(peer.block() == nullptr);
}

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

TEST_CASE("An empty monitor session handles stale slot commands and shuts down cleanly", "[monitor]")
{
    using Command = host::MonitorCommandType;
    Session session;
    session.start();
    for (auto command : {Command::ConfigureStream, Command::ShowEditor, Command::HideEditor,
                         Command::SetSlotBypass, Command::MoveSlot, Command::UnloadPlugin, Command::None}) {
        const auto state = session.sendCommand(command, {}, 2);
        CHECK(state.status == host::MonitorStatusCode::Empty);
        CHECK(state.slots.empty());
        CHECK_FALSE(state.editorVisible);
    }
    CHECK(session.process(64, 1).responseNumSamples == 0);
    session.sendCommand(Command::Shutdown);
    REQUIRE(session.worker.waitForProcessToFinish(5000));
    CHECK(session.worker.getExitCode() == 0);
}

TEST_CASE("The isolated VST3 gain fixture processes a dry mono block in stereo", "[monitor][fixture]")
{
    const auto file = gainFixture();
    const auto scan = helperJson({scannerPath, "--scan", file}, 0);
    REQUIRE(static_cast<bool>(scan["ok"]));
    CHECK(scan["error"].toString().isEmpty());
    CHECK(scan["name"].toString().isNotEmpty());
    if (file == builtInGain) {
        CHECK(scan["name"].toString() == "Half Gain");
        CHECK(scan["manufacturer"].toString() == "Choralim Tests");
    }
    Session session;
    session.start();
    const auto loaded = session.load(file);
    INFO(loaded.errorMessage);
    REQUIRE(loaded.status == host::MonitorStatusCode::Active);
    REQUIRE(loaded.slots.size() == 1);
    CHECK(loaded.slots.front().name == scan["name"].toString().toStdString());
    CHECK(loaded.slots.front().path == file.toStdString());
    for (int i = 0; i < 8; ++i)
        session.verifyGain(0.5f, i % 2 == 0 ? 128 : 61);
}

TEST_CASE("Stream changes discard stale monitor audio and split valid blocks at the prepared size", "[monitor][fixture]")
{
    const auto file = gainFixture();
    Session session;
    session.start();
    REQUIRE(session.load(file).status == host::MonitorStatusCode::Active);
    // Appending with a new stream format must also re-prepare the first effect.
    const auto changed = session.sendCommand(host::MonitorCommandType::LoadPlugin, file, 0, 0, 0, 2, 96000, 32);
    REQUIRE(changed.status == host::MonitorStatusCode::Active);
    REQUIRE(changed.activeStreamGeneration == 2);
    REQUIRE(changed.slots.size() == 2);
    CHECK(session.process(32, 1).responseNumSamples == 0);
    CHECK(session.process(0, 2).responseNumSamples == 0);
    CHECK(session.process(host::kMonitorMaxBlockSamples + 1, 2).responseNumSamples == 0);
    session.verifyGain(0.25f, 97, 2);

    // Preserve internal headroom across both effects, then limit only the final stereo output.
    constexpr std::array<float, 5> input{3.0f, -8.0f, 10.0f, std::numeric_limits<float>::infinity(),
                                          std::numeric_limits<float>::quiet_NaN()};
    constexpr std::array<float, 5> expected{0.75f, -1.0f, 1.0f, 0.0f, 0.0f};
    std::copy(input.begin(), input.end(), session.nextInput());
    const auto& reply = session.process(input.size(), 2);
    REQUIRE(reply.responseNumSamples == input.size());
    CHECK(std::equal(expected.begin(), expected.end(), reply.outputLeft));
    CHECK(std::equal(expected.begin(), expected.end(), reply.outputRight));
    CHECK(std::isnan(reply.inputMono[4]));
}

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
    shm->audio(1).outputLeft[0] = 0.75f;
    shm->audio(1).responseNumSamples = 128;
    shm->responseSeq.store(1);
    REQUIRE(client.processRt(mono.data(), output.data(), nullptr, 128));
    CHECK(output.front() == 0.0f);
    CHECK(shm->requestSeq.load() == 2);
}

TEST_CASE("The monitor client recovers from rejected inserts and cancels queued loads", "[monitor][fixture]")
{
    const juce::File gain(gainFixture());
    const juce::TemporaryFile missing(".vst3"), invalid(".vst3");
    juce::ScopedJuceInitialiser_GUI juceInit;
    MonitorHostClient client;
    client.load(missing.getFile());
    REQUIRE(client.state()["status"].toString() == "error");
    CHECK(MonitorClientTest::workerPid(client) == 0);
    client.clearError();
    CHECK(client.state()["status"].toString() == "empty");
    CHECK(client.state()["path"].toString().isEmpty());

    // An existing but malformed bundle reaches the worker, unlike a missing path.
    REQUIRE(invalid.getFile().create().wasOk());
    client.load(invalid.getFile());
    auto state = settledState(client);
    REQUIRE(state["status"].toString() == "error");
    CHECK(state["path"].toString() == invalid.getFile().getFullPathName());
    CHECK(state["error"].toString().isNotEmpty());
    const auto pid = MonitorClientTest::workerPid(client);
    REQUIRE(pid != 0);
    client.clearError();
    client.load(gain);
    state = settledState(client);
    REQUIRE(state["status"].toString() == "active");
    REQUIRE(client.slotCount() == 1);

    client.load(invalid.getFile());
    state = settledState(client);
    CHECK(state["status"].toString() == "active");
    CHECK(state["error"].toString().isNotEmpty());
    CHECK(client.slotCount() == 1);
    CHECK(MonitorClientTest::workerPid(client) == pid);

    // A stream change and a burst of inserts share the one-command mailbox.
    client.setStreamFormat(96000, 64);
    for (int i = 1; i < MonitorHostClient::kMaxSlots; ++i)
        client.load(gain);
    client.load(gain);
    CHECK(client.state()["error"].toString().contains("full"));
    state = settledState(client);
    REQUIRE(client.slotCount() == MonitorHostClient::kMaxSlots);
    CHECK(static_cast<int>(state["pipelineSamples"]) == 64);
    CHECK(std::abs(client.insertDelayMs() - 64.0 / 96.0) < 0.001);
    client.clearError();
    CHECK(client.state()["error"].toString().isEmpty());
    client.setSlotBypassed(0, true);
    client.moveSlot(0, MonitorHostClient::kMaxSlots - 1);
    client.hideEditor();
    state = settledState(client);
    REQUIRE(state["slots"].size() == MonitorHostClient::kMaxSlots);
    CHECK(static_cast<bool>(state["slots"][MonitorHostClient::kMaxSlots - 1]["bypassed"]));
    CHECK_FALSE(static_cast<bool>(state["editorVisible"]));
    client.unload();
    REQUIRE(settledState(client)["status"].toString() == "empty");

    client.load(gain);
    client.load(gain);
    client.unload();
    CHECK(client.insertDelayMs() == 0.0);
    state = settledState(client);
    CHECK(state["status"].toString() == "empty");
    CHECK(client.slotCount() == 0);
    CHECK(MonitorClientTest::workerPid(client) == pid);
    client.load(gain);
    REQUIRE(settledState(client)["status"].toString() == "active");
    CHECK(client.slotCount() == 1);
}

TEST_CASE("Malformed and parked monitor blocks never enter wet capture", "[monitor][wet]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    auto shm = std::make_unique<host::MonitorShmBlock>();
    MonitorHostClient client;
    MonitorClientTest::connect(client, *shm, 32);
    choralim::app::MonitorCapture capture;
    std::array<float, 64> dry{}, out{};
    dry.fill(0.25f);
    out = dry;
    capture.delay = 32;
    CHECK_FALSE(client.processRt(nullptr, out.data(), nullptr, 32, &capture));
    CHECK_FALSE(client.processRt(dry.data(), nullptr, nullptr, 32, &capture));
    CHECK_FALSE(client.processRt(dry.data(), out.data(), nullptr, 0, &capture));
    CHECK(out == dry);
    CHECK(capture.delay == 0);

    // Neither a callback larger than the configured delay nor a parked worker
    // may submit audio. Only the currently requested channel may be touched.
    REQUIRE(client.processRt(dry.data(), nullptr, out.data(), 64, &capture));
    CHECK(std::all_of(out.begin(), out.end(), [](float v) { return v == 0.0f; }));
    shm->workerReadyForAudio.store(0);
    REQUIRE(client.processRt(dry.data(), out.data(), nullptr, 32, &capture));
    CHECK(shm->requestSeq.load() == 0);
    CHECK(capture.delay == 0);
    shm->workerReadyForAudio.store(1);
    REQUIRE(client.processRt(dry.data(), out.data(), nullptr, 32, &capture));
    REQUIRE(shm->requestSeq.load() == 1);
    shm->audio(1).requestNumSamples = 33; // More frames than were submitted.
    shm->responseSeq.store(1);
    REQUIRE(client.processRt(dry.data(), out.data(), nullptr, 32, &capture));
    CHECK(capture.delay == 0);
    CHECK(shm->requestSeq.load() == 1);
    shm->responseSeq.store(2); // Response for a sequence the client never issued.
    REQUIRE(client.processRt(dry.data(), out.data(), nullptr, 32, &capture));
    CHECK(capture.delay == 0);
    CHECK(shm->requestSeq.load() == 1);
    CHECK(static_cast<juce::int64>(client.state()["processedBlocks"]) == 0);
}

TEST_CASE("Only real worker returns are eligible for recording, including plugin latency", "[monitor][wet]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    auto shm = std::make_unique<host::MonitorShmBlock>();
    MonitorHostClient client;
    MonitorClientTest::connect(client, *shm);
    shm->liveLatencySamples.store(17);
    choralim::app::MonitorCapture capture;
    std::array<float, 128> dry{}, out{};
    const auto process = [&] {
        return client.processRt(dry.data(), out.data(), nullptr, 128, &capture);
    };
    REQUIRE(process());
    CHECK(capture.delay == 145);
    CHECK(std::none_of(capture.valid.begin(), capture.valid.begin() + 128, [](auto v) { return v != 0; }));
    auto& reply = shm->audio(1);
    reply.responseNumSamples = 128;
    reply.responseGeneration = 1;
    reply.outputLeft[17] = -.25f;
    reply.outputRight[17] = .75f;
    shm->responseSeq.store(1);
    REQUIRE(process());
    CHECK(capture.delay == 145);
    CHECK(capture.valid[17] == 1);
    CHECK(capture.left[17] == -.25f);
    CHECK(capture.right[17] == .75f); // stereo capture on a mono output device
    shm->audio(2).responseNumSamples = 0;
    shm->responseSeq.store(2);
    REQUIRE(process());
    CHECK(capture.valid[17] == 0);
    REQUIRE(process()); // missed deadline, concealment only
    CHECK(capture.delay == 0);
    client.setBypassed(true);
    CHECK_FALSE(process());
    CHECK(capture.delay == 0);
}

TEST_CASE("The device client delays wet audio one buffer across short blocks and survives a worker exit", "[monitor][fixture][wet]")
{
    const auto wet = juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_WET_VST3", {});
    const bool halfGain = wet.isEmpty()
        || juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_GAIN_VST3", {}).isNotEmpty();
    const auto path = halfGain ? gainFixture() : wet;
    juce::ScopedJuceInitialiser_GUI juceInit;
    MonitorHostClient client;
    client.setStreamFormat(48000, 128);
    client.load(juce::File(path));
    const auto initial = settledState(client);
    INFO(initial["error"].toString().toStdString());
    REQUIRE(initial["status"].toString() == "active");
    CHECK(static_cast<int>(client.state()["pipelineSamples"]) == 128);
    const int delay = 128 + static_cast<int>(client.state()["latencySamples"]);
    CHECK(std::abs(client.insertDelayMs() - delay / 48.0) < 0.001);
    std::array<float, 128> dry{}, left{}, right{};
    const auto signal = [](int i) { return i < 0 ? 0.0f : static_cast<float>((i % 241) - 120) / 256.0f; };
    choralim::app::TakeTransport take(1.0);
    take.setWetCaptureLimit(48000);
    REQUIRE(take.startRecording(48000));
    choralim::app::MonitorCapture capture;
    int pos = 0;
    std::vector<float> heardL, heardR;
    std::vector<int> blocks {128, 61, 42, 128, 128, 12, 67, 128};
    if (!halfGain)
        blocks.resize(128, 128);
    for (int n : blocks) {
        for (int i = 0; i < n; ++i) dry[static_cast<std::size_t>(i)] = signal(pos + i);
        REQUIRE(client.processRt(dry.data(), left.data(), right.data(), n, &capture));
        REQUIRE(capture.delay == static_cast<std::size_t>(delay));
        take.processCapture(dry.data(), static_cast<std::size_t>(n), 48000, true,
                            {capture.left.data(), capture.right.data(), capture.delay, capture.valid.data()});
        for (int i = 0; i < n; ++i) {
            const auto slot = static_cast<std::size_t>(i);
            REQUIRE(dry[slot] == signal(pos + i));
            if (halfGain) {
                REQUIRE(left[slot] == 0.5f * signal(pos + i - 128));
                REQUIRE(right[slot] == left[slot]);
            }
            heardL.push_back(left[slot]);
            heardR.push_back(right[slot]);
        }
        pos += n;
        const auto until = std::chrono::steady_clock::now() + 1s;
        while (!MonitorClientTest::ready(client) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(1ms);
        REQUIRE(MonitorClientTest::ready(client));
    }
    take.stopRecording();
    client.setBypassed(true);
    CHECK(client.insertDelayMs() == 0.0);
    left = dry;
    CHECK_FALSE(client.processRt(dry.data(), left.data(), nullptr, 128));
    CHECK(left == dry);
    client.setBypassed(false);
    REQUIRE(client.processRt(dry.data(), left.data(), nullptr, 128));
    CHECK(std::all_of(left.begin(), left.end(), [](float v) { return v == 0.0f; }));
    MonitorClientTest::stopWorker(client);
    const auto untilExit = std::chrono::steady_clock::now() + 8s;
    do {
        MonitorClientTest::tick(client);
        if (client.state()["status"].toString() == "error") break;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < untilExit);
    REQUIRE(client.state()["status"].toString() == "error");
    CHECK(client.insertDelayMs() == 0.0);
    left = dry;
    CHECK_FALSE(client.processRt(dry.data(), left.data(), nullptr, 128));
    CHECK(left == dry);

    // No helper is available now. Replaying the take still reproduces the VST3.
    REQUIRE(take.hasWetPlayback());
    REQUIRE(take.play());
    const auto source = take.copySamples();
    std::vector<float> replayL(source.size()), replayR(source.size());
    take.processPlayback(replayL.data(), replayR.data(), source.size(), 48000);
    bool different = false;
    for (int i = 0; i < pos; ++i) {
        const auto frame = static_cast<std::size_t>(i);
        REQUIRE(source[frame] == signal(i));
        const auto heard = frame + static_cast<std::size_t>(delay);
        // A forced stop (no drain) retains dry DI for the unavailable tail.
        REQUIRE(replayL[frame] == (heard < heardL.size() ? heardL[heard] : source[frame]));
        REQUIRE(replayR[frame] == (heard < heardR.size() ? heardR[heard] : source[frame]));
        different |= replayL[frame] != source[frame] || replayR[frame] != source[frame];
    }
    CHECK(different);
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
    const auto file = gainFixture();

    Session session;
    session.start();

    auto& shm = *session.channel.block();
    // Append 3 serial instances into the same single worker.
    auto st = session.load(file);
    INFO(st.errorMessage);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    REQUIRE(st.slots.size() == 1);
    const std::uint32_t workerPid = shm.workerPid.load();
    REQUIRE(workerPid != 0);
    session.verifyGain(0.5f);

    st = session.load(file);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    REQUIRE(st.slots.size() == 2);
    CHECK(shm.workerPid.load() == workerPid);
    session.verifyGain(0.25f);

    st = session.load(file);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    REQUIRE(st.slots.size() == 3);
    CHECK(shm.workerPid.load() == workerPid);
    session.verifyGain(0.125f, 61);

    // Per-slot bypass and all-bypassed dry.
    st = session.sendCommand(host::MonitorCommandType::SetSlotBypass, {}, 1, 0, 1);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    REQUIRE(st.slots.size() == 3);
    CHECK_FALSE(st.slots[0].bypassed);
    CHECK(st.slots[1].bypassed);
    CHECK_FALSE(st.slots[2].bypassed);
    session.verifyGain(0.25f);

    st = session.sendCommand(host::MonitorCommandType::SetSlotBypass, {}, 0, 0, 1);
    REQUIRE(st.slots[0].bypassed);
    session.verifyGain(0.5f);

    st = session.sendCommand(host::MonitorCommandType::SetSlotBypass, {}, 2, 0, 1);
    REQUIRE(st.slots[2].bypassed);
    CHECK(st.latencySamples == 0);
    session.verifyGain(1.0f); // all slots bypassed -> dry output

    // Un-bypass slot 1 only, then move it across the chain and verify bypass state follows the slot.
    st = session.sendCommand(host::MonitorCommandType::SetSlotBypass, {}, 1, 0, 0);
    REQUIRE_FALSE(st.slots[1].bypassed);
    session.verifyGain(0.5f);

    st = session.sendCommand(host::MonitorCommandType::MoveSlot, {}, 1, 0);
    REQUIRE(st.slots.size() == 3);
    CHECK_FALSE(st.slots[0].bypassed);
    CHECK(st.slots[1].bypassed);
    CHECK(st.slots[2].bypassed);
    session.verifyGain(0.5f);

    st = session.sendCommand(host::MonitorCommandType::MoveSlot, {}, 0, 2);
    REQUIRE(st.slots.size() == 3);
    CHECK(st.slots[0].bypassed);
    CHECK(st.slots[1].bypassed);
    CHECK_FALSE(st.slots[2].bypassed);
    session.verifyGain(0.5f);

    // Failed append must preserve existing slots, their bypass flags, and live audio.
    const juce::TemporaryFile missing(".vst3");
    st = session.load(missing.getFile().getFullPathName());
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    CHECK_FALSE(st.errorMessage.empty());
    REQUIRE(st.slots.size() == 3);
    CHECK(st.slots[0].bypassed);
    CHECK(st.slots[1].bypassed);
    CHECK_FALSE(st.slots[2].bypassed);
    session.verifyGain(0.5f);

    // Per-slot removal preserves remaining slots and their bypass states.
    st = session.sendCommand(host::MonitorCommandType::UnloadPlugin, {}, 0);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    REQUIRE(st.slots.size() == 2);
    CHECK(st.slots[0].bypassed);
    CHECK_FALSE(st.slots[1].bypassed);
    session.verifyGain(0.5f);

    st = session.sendCommand(host::MonitorCommandType::SetSlotBypass, {}, 0, 0, 0);
    session.verifyGain(0.25f);

    // Fill to the 6-slot maximum and verify serial compounding (0.5^6 = 1/64) and 7th-slot rejection.
    for (int extra = 0; extra < 4; ++extra) {
        st = session.load(file);
        REQUIRE(st.status == host::MonitorStatusCode::Active);
    }
    REQUIRE(st.slots.size() == host::kMonitorMaxSlots);
    session.verifyGain(1.0f / 64.0f);

    st = session.load(file);
    REQUIRE(st.status == host::MonitorStatusCode::Active);
    CHECK_FALSE(st.errorMessage.empty());
    REQUIRE(st.slots.size() == host::kMonitorMaxSlots);
    session.verifyGain(1.0f / 64.0f);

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
    const auto path = gainFixture();

    juce::ScopedJuceInitialiser_GUI juceInit;
    MonitorHostClient client;
    client.setStreamFormat(48000, 128);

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
    auto st = settledState(client);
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
    st = settledState(client);
    REQUIRE(st["status"].toString() == "active");
    REQUIRE(st["slots"].getArray()->size() == 2);
    CHECK(MonitorClientTest::workerPid(client) == pid);
    CHECK(static_cast<int>(st["pipelineSamples"]) == 128);
    CHECK(std::abs(client.insertDelayMs() - 128.0 / 48.0) < 0.001);
    verifyChainGain(0.25f);

    client.load(juce::File(path));
    st = settledState(client);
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

    // The built-in effect deliberately has no editor, so CI runs without a window.
    // An external editor-equipped fixture additionally verifies ownership across moves.
    const bool hasEditor = path != builtInGain;
    client.showEditor(1);
    st = settledState(client);
    REQUIRE(st["slots"].getArray()->size() == 3);
    CHECK(static_cast<bool>(st["editorVisible"]) == hasEditor);
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[0]["editorVisible"]));
    CHECK(static_cast<bool>((*st["slots"].getArray())[1]["editorVisible"]) == hasEditor);
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[2]["editorVisible"]));

    // Per-slot bypass and move keep slot metadata, editor ownership, and audio in sync.
    client.setSlotBypassed(1, true);
    st = settledState(client);
    REQUIRE(st["slots"].getArray()->size() == 3);
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[0]["bypassed"]));
    CHECK(static_cast<bool>((*st["slots"].getArray())[1]["bypassed"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[2]["bypassed"]));
    verifyChainGain(0.25f);

    client.resetEffects();
    st = settledState(client);
    REQUIRE(st["slots"].getArray()->size() == 3);
    CHECK_FALSE(static_cast<bool>(st["resetting"]));
    CHECK(static_cast<bool>((*st["slots"].getArray())[1]["bypassed"]));
    CHECK(static_cast<bool>((*st["slots"].getArray())[1]["editorVisible"]) == hasEditor);
    CHECK(MonitorClientTest::workerPid(client) == pid);
    verifyChainGain(0.25f);

    client.moveSlot(1, 0);
    st = settledState(client);
    REQUIRE(st["slots"].getArray()->size() == 3);
    CHECK(static_cast<bool>((*st["slots"].getArray())[0]["bypassed"]));
    CHECK(static_cast<bool>((*st["slots"].getArray())[0]["editorVisible"]) == hasEditor);
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[1]["bypassed"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[1]["editorVisible"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[2]["bypassed"]));
    verifyChainGain(0.25f);

    client.hideEditor(0);
    st = settledState(client);
    CHECK_FALSE(static_cast<bool>(st["editorVisible"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[0]["editorVisible"]));

    // Stream format change re-prepares all slots while preserving order and bypass flags.
    client.setStreamFormat(48000, 64);
    st = settledState(client);
    REQUIRE(st["status"].toString() == "active");
    REQUIRE(st["slots"].getArray()->size() == 3);
    CHECK(static_cast<int>(st["pipelineSamples"]) == 64);
    CHECK(static_cast<bool>((*st["slots"].getArray())[0]["bypassed"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[1]["bypassed"]));
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[2]["bypassed"]));
    client.setStreamFormat(48000, 128);
    st = settledState(client);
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
    st = settledState(client);
    CHECK_FALSE(static_cast<bool>(st["bypassed"])); // global bypass still off
    CHECK(static_cast<int>(st["pipelineSamples"]) == 0);
    CHECK(static_cast<int>(st["latencySamples"]) == 0);
    CHECK(client.insertDelayMs() == 0.0);
    out = dry;
    CHECK_FALSE(client.processRt(dry.data(), out.data(), nullptr, 128));
    CHECK(out == dry);

    // Re-enable slot 2, remove the two bypassed slots, and verify the surviving slot still processes.
    client.setSlotBypassed(2, false);
    st = settledState(client);
    CHECK(static_cast<int>(st["pipelineSamples"]) == 128);
    verifyChainGain(0.5f);

    client.unloadSlot(0);
    client.unloadSlot(0);
    st = settledState(client);
    REQUIRE(st["status"].toString() == "active");
    REQUIRE(st["slots"].getArray()->size() == 1);
    CHECK_FALSE(static_cast<bool>((*st["slots"].getArray())[0]["bypassed"]));
    verifyChainGain(0.5f);

    // Removing the last slot returns to empty dry state cleanly.
    client.unloadSlot(0);
    st = settledState(client);
    CHECK(st["status"].toString() == "empty");
    CHECK(st["slots"].getArray()->isEmpty());
    CHECK(client.insertDelayMs() == 0.0);
    out = dry;
    CHECK_FALSE(client.processRt(dry.data(), out.data(), nullptr, 128));
    CHECK(out == dry);
}

TEST_CASE("Missed worker deadlines fade smoothly to silence without clicks, stale replay, or dry leak", "[monitor]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    for (const int blockSize : { 32, 64, 128 }) {
        auto shm = std::make_unique<host::MonitorShmBlock>();
        MonitorHostClient client;
        const int fadeLen = 32;
        MonitorClientTest::connect(client, *shm, blockSize, fadeLen);

        std::vector<float> dry(static_cast<std::size_t>(blockSize), 0.35f);
        std::vector<float> outL(static_cast<std::size_t>(blockSize), 0.35f);
        std::vector<float> outR(static_cast<std::size_t>(blockSize), 0.35f);

        auto completeWorker = [&](float wetL, float wetR, std::uint32_t numSamples) {
            for (std::uint32_t i = 0; i < numSamples; ++i) {
                shm->audio(shm->requestSeq.load()).outputLeft[i] = wetL;
                shm->audio(shm->requestSeq.load()).outputRight[i] = wetR;
            }
            shm->audio(shm->requestSeq.load()).responseNumSamples = numSamples;
            shm->audio(shm->requestSeq.load()).responseGeneration = 1;
            shm->responseSeq.store(shm->requestSeq.load(std::memory_order_acquire), std::memory_order_release);
        };

        choralim::core::resetRealTimeAllocationCount();
        {
            const choralim::core::RTAllocGuard guard;

            // Block 0: clean pipeline fill -> silence, submits seq 1.
            REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), blockSize));
            CHECK(std::all_of(outL.begin(), outL.end(), [](float v) { return v == 0.0f; }));

            // Block 1: worker delivers loud steady wet audio (+0.8 L, -0.6 R) on time.
            completeWorker(0.8f, -0.6f, static_cast<std::uint32_t>(blockSize));
            REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), blockSize));
            CHECK(outL.front() == 0.8f);
            CHECK(outL.back() == 0.8f);
            CHECK(outR.back() == -0.6f);

            // Block 2: worker misses deadline (responseSeq still 1, requestSeq is 2).
            // Must NOT leak dry (0.35), must ramp smoothly from (+0.8, -0.6) to (0.0, 0.0).
            std::fill(outL.begin(), outL.end(), 0.35f);
            std::fill(outR.begin(), outR.end(), 0.35f);
            REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), blockSize));
            const int expectedFade = std::min(blockSize, fadeLen);
            const float maxAllowedStepL = 0.8f / static_cast<float>(expectedFade) + 1e-5f;
            const float maxAllowedStepR = 0.6f / static_cast<float>(expectedFade) + 1e-5f;
            float prevL = 0.8f;
            float prevR = -0.6f;
            for (int i = 0; i < blockSize; ++i) {
                const auto idx = static_cast<std::size_t>(i);
                CHECK(std::abs(outL[idx] - prevL) <= maxAllowedStepL);
                CHECK(std::abs(outR[idx] - prevR) <= maxAllowedStepR);
                prevL = outL[idx];
                prevR = outR[idx];
            }
            CHECK(outL.back() == 0.0f);
            CHECK(outR.back() == 0.0f);

            // Block 3: second consecutive missed block stays exact digital silence.
            REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), blockSize));
            CHECK(std::all_of(outL.begin(), outL.end(), [](float v) { return v == 0.0f; }));
            CHECK(std::all_of(outR.begin(), outR.end(), [](float v) { return v == 0.0f; }));

            // Block 4: worker finally finishes the STALE seq 2 with sentinel (+0.95, -0.95).
            // Stale block must be discarded (never replayed); fresh seq 3 is submitted.
            completeWorker(0.95f, -0.95f, static_cast<std::uint32_t>(blockSize));
            REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), blockSize));
            CHECK(std::all_of(outL.begin(), outL.end(), [](float v) { return v == 0.0f; }));
            CHECK(std::all_of(outR.begin(), outR.end(), [](float v) { return v == 0.0f; }));
            CHECK(shm->requestSeq.load() == 3);

            // Block 5: worker finishes fresh seq 3 on time (+0.8, -0.6).
            // Must smoothly fade back in from 0.0 without a hard step.
            completeWorker(0.8f, -0.6f, static_cast<std::uint32_t>(blockSize));
            REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), blockSize));
            prevL = 0.0f;
            prevR = 0.0f;
            for (int i = 0; i < blockSize; ++i) {
                const auto idx = static_cast<std::size_t>(i);
                CHECK(std::abs(outL[idx] - prevL) <= maxAllowedStepL);
                CHECK(std::abs(outR[idx] - prevR) <= maxAllowedStepR);
                prevL = outL[idx];
                prevR = outR[idx];
            }
            CHECK(std::abs(outL.back() - 0.8f) < 1e-5f);
            CHECK(std::abs(outR.back() - (-0.6f)) < 1e-5f);

            // Block 6: worker replies on time with an empty/parked block (responseNumSamples == 0).
            // Must fade smoothly to silence rather than hard-cutting.
            completeWorker(0.0f, 0.0f, 0);
            REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), blockSize));
            prevL = 0.8f;
            prevR = -0.6f;
            for (int i = 0; i < blockSize; ++i) {
                const auto idx = static_cast<std::size_t>(i);
                CHECK(std::abs(outL[idx] - prevL) <= maxAllowedStepL);
                CHECK(std::abs(outR[idx] - prevR) <= maxAllowedStepR);
                prevL = outL[idx];
                prevR = outR[idx];
            }
            CHECK(outL.back() == 0.0f);
            CHECK(outR.back() == 0.0f);

            // Block 7: worker resumes normal output -> smooth fade-in again.
            completeWorker(0.8f, -0.6f, static_cast<std::uint32_t>(blockSize));
            REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), blockSize));
            prevL = 0.0f;
            prevR = 0.0f;
            for (int i = 0; i < blockSize; ++i) {
                const auto idx = static_cast<std::size_t>(i);
                CHECK(std::abs(outL[idx] - prevL) <= maxAllowedStepL);
                CHECK(std::abs(outR[idx] - prevR) <= maxAllowedStepR);
                prevL = outL[idx];
                prevR = outR[idx];
            }
            CHECK(std::abs(outL.back() - 0.8f) < 1e-5f);
        }
        CHECK(choralim::core::getRealTimeAllocationCount() == 0);
    }

    // Short callbacks (16 samples on a 64-sample delay) place the recovery fade-in on the actual
    // first returning wet samples and span across consecutive short blocks cleanly.
    {
        auto shm = std::make_unique<host::MonitorShmBlock>();
        MonitorHostClient client;
        MonitorClientTest::connect(client, *shm, 64, 32);

        std::array<float, 16> dry {}, outL {}, outR {};
        dry.fill(0.25f);

        auto completeShort = [&](float wet) {
            for (int i = 0; i < 16; ++i) {
                shm->audio(shm->requestSeq.load()).outputLeft[i] = wet;
                shm->audio(shm->requestSeq.load()).outputRight[i] = wet;
            }
            shm->audio(shm->requestSeq.load()).responseNumSamples = 16;
            shm->audio(shm->requestSeq.load()).responseGeneration = 1;
            shm->responseSeq.store(shm->requestSeq.load(), std::memory_order_release);
        };

        // Submit seq 1, miss seq 1, then discard stale seq 1 and stream fresh 16-sample blocks.
        REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), 16));
        REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), 16)); // late -> arms fade-in
        completeShort(0.9f); // stale
        REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), 16)); // discards stale, submits seq 2

        // Collect the next 8 short blocks (128 samples): first 48 samples fill the 64-sample pipeline
        // (silence), then samples 48..79 ramp smoothly from 0 -> 0.8 across two 16-sample blocks.
        std::vector<float> recovered;
        for (int b = 0; b < 8; ++b) {
            completeShort(0.8f);
            REQUIRE(client.processRt(dry.data(), outL.data(), outR.data(), 16));
            recovered.insert(recovered.end(), outL.begin(), outL.end());
        }
        float prev = 0.0f;
        for (const float s : recovered) {
            CHECK(std::abs(s - prev) <= (0.8f / 32.0f + 1e-5f));
            prev = s;
        }
        CHECK(std::abs(recovered.back() - 0.8f) < 1e-5f);
    }
}

TEST_CASE("Repeated FX stalls enable bounded jitter protection without replaying expired audio", "[monitor]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    auto shm = std::make_unique<host::MonitorShmBlock>();
    MonitorHostClient client;
    constexpr int size = 32;
    MonitorClientTest::connect(client, *shm, size);
    std::array<float, size> dry{}, left{}, right{};
    auto process = [&](float value) {
        dry.fill(value);
        const choralim::core::RTAllocGuard guard;
        return client.processRt(dry.data(), left.data(), right.data(), size);
    };
    auto complete = [&] {
        const auto seq = shm->responseSeq.load() + 1;
        REQUIRE(seq <= shm->requestSeq.load());
        auto& block = shm->audio(seq);
        for (int i = 0; i < size; ++i) {
            block.outputLeft[i] = block.inputMono[i];
            block.outputRight[i] = -block.inputMono[i];
        }
        block.responseGeneration = block.requestGeneration;
        block.responseNumSamples = block.requestNumSamples;
        shm->responseSeq.store(seq);
    };
    choralim::core::resetRealTimeAllocationCount();
    REQUIRE(process(0.9f));
    for (int i = 1; i <= 3; ++i) {
        REQUIRE(process(0.9f)); // previously submitted block still pending
        CHECK(static_cast<int>(client.state()["guardSamples"]) == (i == 3 ? size : 0));
        complete();
        REQUIRE(process(i == 3 ? 0.1f : 0.9f));
        CHECK(left.back() == 0.0f);
    }
    CHECK(std::abs(client.insertDelayMs() - 64.0 / 48.0) < 0.001);

    // Worker runs a full callback behind for an extended interval. The second
    // submission must not overwrite the first, and both channels stay aligned.
    REQUIRE(process(0.2f));
    CHECK(left.back() == 0.0f);
    for (int i = 1; i <= 5000; ++i) {
        complete();
        const float input = static_cast<float>((i + 2) % 8) / 10.0f;
        REQUIRE(process(input));
        const float expected = static_cast<float>(i % 8) / 10.0f;
        REQUIRE(left.back() == expected);
        REQUIRE(right.back() == -expected);
        if (i > 1) REQUIRE(left.front() == expected);
    }
    complete();
    complete(); // both responses arrive in one callback
    REQUIRE(process(0.3f));
    CHECK(left.front() == 0.1f);
    complete();
    REQUIRE(process(0.4f));
    CHECK(left.front() == 0.2f);
    CHECK(static_cast<juce::int64>(client.state()["lateBlocks"]) == 3);

    // Overload beyond both slots remains bounded. No stale output leaks into recovery.
    REQUIRE(process(0.8f));
    const auto last = shm->requestSeq.load();
    REQUIRE(process(0.8f));
    CHECK(shm->requestSeq.load() == last);
    CHECK(left.back() == 0.0f);
    complete();
    complete();
    REQUIRE(process(0.1f));
    CHECK(left.back() == 0.0f);
    CHECK(choralim::core::getRealTimeAllocationCount() == 0);
}

TEST_CASE("Low-latency 32 and 64 frame monitor buffers stay accurate across active streaming and idle resume",
          "[monitor][fixture]")
{
    const auto path = gainFixture();

    juce::ScopedJuceInitialiser_GUI juceInit;
    MonitorHostClient client;
    auto waitWorkerReady = [&]() {
        const auto until = std::chrono::steady_clock::now() + 1s;
        while (!MonitorClientTest::ready(client) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(1ms);
        REQUIRE(MonitorClientTest::ready(client));
    };

    client.setStreamFormat(48000.0, 32);
    client.load(juce::File(path));
    auto st = settledState(client);
    INFO(st["error"].toString().toStdString());
    REQUIRE(st["status"].toString() == "active");

    for (const int blockSize : { 32, 64 }) {
        client.setStreamFormat(48000.0, blockSize);
        st = settledState(client);
        REQUIRE(st["status"].toString() == "active");
        CHECK(static_cast<int>(st["pipelineSamples"]) == blockSize);
        CHECK(std::abs(client.insertDelayMs() - static_cast<double>(blockSize) / 48.0) < 0.001);

        std::vector<float> dry(static_cast<std::size_t>(blockSize), 0.0f);
        std::vector<float> left(static_cast<std::size_t>(blockSize), 0.0f);
        std::vector<float> right(static_cast<std::size_t>(blockSize), 0.0f);
        const auto signal = [](int i) { return i < 0 ? 0.0f : static_cast<float>((i % 97) - 48) / 128.0f; };

        auto runBurst = [&](int numBlocks) {
            client.resetPipeline();
            int pos = 0;
            for (int b = 0; b < numBlocks; ++b) {
                for (int i = 0; i < blockSize; ++i)
                    dry[static_cast<std::size_t>(i)] = signal(pos + i);
                REQUIRE(client.processRt(dry.data(), left.data(), right.data(), blockSize));
                for (int i = 0; i < blockSize; ++i) {
                    const auto idx = static_cast<std::size_t>(i);
                    REQUIRE(dry[idx] == signal(pos + i));
                    REQUIRE(std::abs(left[idx] - 0.5f * signal(pos + i - blockSize)) < 1e-6f);
                    REQUIRE(std::abs(right[idx] - left[idx]) < 1e-6f);
                }
                pos += blockSize;
                waitWorkerReady();
            }
        };

        runBurst(16);
        // Pause long enough for the worker to exit its active spin window into armed idle sleep,
        // then verify it stays healthy and resumes cleanly without a multi-millisecond cold stall.
        std::this_thread::sleep_for(80ms);
        MonitorClientTest::tick(client);
        REQUIRE(client.state()["status"].toString() == "active");
        runBurst(16);
    }

    // Dry monitoring remains zero-delay when bypassed.
    client.setBypassed(true);
    CHECK(client.insertDelayMs() == 0.0);
    CHECK(static_cast<int>(client.state()["pipelineSamples"]) == 0);
    std::array<float, 32> dry {}, out {};
    dry.fill(0.42f);
    out = dry;
    CHECK_FALSE(client.processRt(dry.data(), out.data(), nullptr, 32));
    CHECK(out == dry);
}

TEST_CASE("Opt-in real-time cadence monitor latency and deadline benchmark", "[.][monitor-bench]")
{
    auto path = juce::SystemStats::getEnvironmentVariable("CHORALIM_MONITOR_BENCH_VST3", {});
    if (path.isEmpty())
        path = juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_GAIN_VST3", {});
    if (path.isEmpty())
        SKIP("Set CHORALIM_MONITOR_BENCH_VST3 (or CHORALIM_TEST_GAIN_VST3) to benchmark a VST3 effect.");

    const double sampleRate = 48000.0;
    const auto durationEnv = juce::SystemStats::getEnvironmentVariable("CHORALIM_MONITOR_BENCH_SECONDS", "2.0");
    const double durationSec = std::clamp(durationEnv.getDoubleValue(), 0.25, 10.0);
    const std::array<int, 3> blockSizes { 32, 64, 128 };

    juce::ScopedJuceInitialiser_GUI juceInit;
    using Clock = std::chrono::steady_clock;

    auto waitUntilTime = [](Clock::time_point target) {
        for (;;) {
            const auto now = Clock::now();
            if (now >= target)
                break;
            const auto rem = target - now;
            if (rem > 2ms)
                std::this_thread::sleep_for(1ms);
            else
                std::this_thread::yield();
        }
    };

    auto percentile = [](std::vector<double> v, double p) -> double {
        if (v.empty())
            return 0.0;
        std::sort(v.begin(), v.end());
        const auto idx = static_cast<std::size_t>(
            std::clamp(std::floor(p * static_cast<double>(v.size() - 1)), 0.0, static_cast<double>(v.size() - 1)));
        return v[idx];
    };

    auto synthBlock = [&](float* dst, int numSamples, std::uint64_t sampleOffset) {
        // Synthesized silent-to-speakers test excitation (never routed to audio hardware):
        // mild E2 + harmonic guitar-like tone (~ -18 dBFS) so amp/gate/cab stages stay exercised.
        constexpr double kTwoPi = 6.28318530717958647692;
        for (int i = 0; i < numSamples; ++i) {
            const double t = static_cast<double>(sampleOffset + static_cast<std::uint64_t>(i)) / sampleRate;
            const double s = 0.08 * std::sin(kTwoPi * 110.0 * t)
                           + 0.04 * std::sin(kTwoPi * 220.0 * t)
                           + 0.02 * std::sin(kTwoPi * 330.0 * t);
            dst[i] = static_cast<float>(s);
        }
    };

    std::printf("\n=== Choralim Monitor Benchmark (%s) ===\n", path.toRawUTF8());

    // 1. Direct worker IPC round-trip latency at real-time block cadence.
    {
        Session session;
        session.start();
        auto& shm = *session.channel.block();
        std::uint32_t gen = 1;
        auto st = session.sendCommand(host::MonitorCommandType::LoadPlugin, path, 0, 0, 0, gen, sampleRate, 128);
        INFO(st.errorMessage);
        REQUIRE(st.status == host::MonitorStatusCode::Active);
        std::uint64_t seq = 0;

        for (const int blockSize : blockSizes) {
            ++gen;
            st = session.sendCommand(host::MonitorCommandType::ConfigureStream, {}, 0, 0, 0, gen, sampleRate,
                                     static_cast<std::uint32_t>(blockSize));
            REQUIRE(st.status == host::MonitorStatusCode::Active);

            const double budgetUs = 1.0e6 * static_cast<double>(blockSize) / sampleRate;
            const auto period = std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double, std::micro>(budgetUs));
            const int warmupBlocks = std::max(32, static_cast<int>(0.25 * sampleRate / blockSize));
            const int measuredBlocks = std::max(64, static_cast<int>(durationSec * sampleRate / blockSize));
            std::vector<double> rttUs;
            rttUs.reserve(static_cast<std::size_t>(measuredBlocks));
            int overBudget = 0;
            std::uint64_t samplePos = 0;

            auto nextTick = Clock::now() + 2ms;
            for (int b = 0; b < warmupBlocks + measuredBlocks; ++b) {
                waitUntilTime(nextTick);
                nextTick += period;
                if (Clock::now() > nextTick + period)
                    nextTick = Clock::now() + period;

                synthBlock(shm.audio(seq + 1).inputMono, blockSize, samplePos);
                samplePos += static_cast<std::uint64_t>(blockSize);
                shm.audio(seq + 1).requestNumSamples = static_cast<std::uint32_t>(blockSize);
                shm.audio(seq + 1).requestGeneration = gen;
                const auto t0 = Clock::now();
                shm.requestSeq.store(++seq, std::memory_order_release);

                const auto deadline = t0 + 100ms;
                while (shm.responseSeq.load(std::memory_order_acquire) != seq && Clock::now() < deadline) {
                    // Tight poll in benchmark harness to measure true worker completion time.
                }
                const auto t1 = Clock::now();
                REQUIRE(shm.responseSeq.load(std::memory_order_acquire) == seq);

                if (b >= warmupBlocks) {
                    const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
                    rttUs.push_back(us);
                    if (us > budgetUs)
                        ++overBudget;
                }
            }

            std::printf("[Worker RTT] 48k/%3d (budget %6.1f us) pluginLat=%d smp | "
                        "p50=%6.1f us  p95=%6.1f us  p99=%6.1f us  max=%6.1f us | overBudget=%d/%d (%.2f%%)\n",
                        blockSize,
                        budgetUs,
                        st.latencySamples,
                        percentile(rttUs, 0.50),
                        percentile(rttUs, 0.95),
                        percentile(rttUs, 0.99),
                        percentile(rttUs, 1.00),
                        overBudget,
                        measuredBlocks,
                        100.0 * static_cast<double>(overBudget) / static_cast<double>(measuredBlocks));
        }
    }

    // 2. End-to-end MonitorHostClient::processRt at real-time cadence.
    {
        MonitorHostClient client;
        auto waitUntilSettled = [&]() {
            const auto until = Clock::now() + 30s;
            while (Clock::now() < until) {
                MonitorClientTest::tick(client);
                const auto st = client.state();
                if (MonitorClientTest::caughtUp(client) && st["status"].toString() != "loading")
                    return st;
                std::this_thread::sleep_for(5ms);
            }
            return client.state();
        };

        client.setStreamFormat(sampleRate, 128);
        client.load(juce::File(path));
        auto st = waitUntilSettled();
        INFO(st["error"].toString().toStdString());
        REQUIRE(st["status"].toString() == "active");

        std::array<float, 128> dry {}, left {}, right {};
        for (const int blockSize : blockSizes) {
            client.setStreamFormat(sampleRate, blockSize);
            st = waitUntilSettled();
            REQUIRE(st["status"].toString() == "active");

            const double budgetUs = 1.0e6 * static_cast<double>(blockSize) / sampleRate;
            const auto period = std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double, std::micro>(budgetUs));
            const int warmupBlocks = std::max(32, static_cast<int>(0.25 * sampleRate / blockSize));
            const int measuredBlocks = std::max(64, static_cast<int>(durationSec * sampleRate / blockSize));

            std::uint64_t samplePos = 0;
            auto nextTick = Clock::now() + 2ms;

            for (int b = 0; b < warmupBlocks; ++b) {
                waitUntilTime(nextTick);
                nextTick += period;
                if (Clock::now() > nextTick + period)
                    nextTick = Clock::now() + period;
                synthBlock(dry.data(), blockSize, samplePos);
                samplePos += static_cast<std::uint64_t>(blockSize);
                REQUIRE(client.processRt(dry.data(), left.data(), right.data(), blockSize));
            }

            const auto startLate = static_cast<juce::int64>(client.state()["lateBlocks"]);
            const auto startProc = static_cast<juce::int64>(client.state()["processedBlocks"]);
            float prevSample = left[static_cast<std::size_t>(blockSize - 1)];
            float maxStep = 0.0f;
            float peakOut = 0.0f;

            for (int b = 0; b < measuredBlocks; ++b) {
                waitUntilTime(nextTick);
                nextTick += period;
                if (Clock::now() > nextTick + period)
                    nextTick = Clock::now() + period;
                synthBlock(dry.data(), blockSize, samplePos);
                samplePos += static_cast<std::uint64_t>(blockSize);
                REQUIRE(client.processRt(dry.data(), left.data(), right.data(), blockSize));
                for (int i = 0; i < blockSize; ++i) {
                    const float s = left[static_cast<std::size_t>(i)];
                    maxStep = std::max(maxStep, std::abs(s - prevSample));
                    peakOut = std::max(peakOut, std::abs(s));
                    prevSample = s;
                }
                if ((b & 63) == 0)
                    MonitorClientTest::tick(client);
            }

            const auto endState = client.state();
            const auto lateDelta = static_cast<juce::int64>(endState["lateBlocks"]) - startLate;
            const auto procDelta = static_cast<juce::int64>(endState["processedBlocks"]) - startProc;
            std::printf("[Client  RT] 48k/%3d (budget %6.1f us) pipe=%d plugin=%d insertDelay=%.2f ms | "
                        "proc=%lld late=%lld/%d (%.2f%%) peak=%.3f maxStep=%.4f\n",
                        blockSize,
                        budgetUs,
                        static_cast<int>(endState["pipelineSamples"]),
                        static_cast<int>(endState["latencySamples"]),
                        client.insertDelayMs(),
                        static_cast<long long>(procDelta),
                        static_cast<long long>(lateDelta),
                        measuredBlocks,
                        100.0 * static_cast<double>(lateDelta) / static_cast<double>(measuredBlocks),
                        peakOut,
                        maxStep);
        }
    }
    std::fflush(stdout);
}
} // namespace
