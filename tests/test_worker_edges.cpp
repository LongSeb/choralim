// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>
#include <juce_audio_processors/juce_audio_processors.h>
#include "../host/worker/TabRenderIpc.h"
#include <mach/mach_time.h>
#include <mach/thread_act.h>
#include <mach/thread_policy.h>

// Drive the real worker mailbox synchronously. No plugin loading, native windows,
// operating system thread scheduling or dispatch loop are needed in this fixture.
namespace juce::worker_test {
enum class Kind { mono, stereo, noOutput, unsupported, losesOutput, loaderError, nullEditor };
struct Scenario {
    Kind next = Kind::mono;
    int latency = 0;
    bool suspended = false;
    int editors = 0;
    int fallbackStarts = 0;
    std::uint64_t now = 1000;
    std::function<void()> pending;
};
thread_local Scenario state;

struct TimerStub {
    static inline thread_local TimerStub* current = nullptr;
    virtual ~TimerStub() = default;
    virtual void timerCallback() = 0;
    void startTimer(int) { current = this; }
    void stopTimer() { current = nullptr; }
};

struct ThreadStub {
    static inline thread_local ThreadStub* current = nullptr;
    using Priority = Thread::Priority;
    using RealtimeOptions = Thread::RealtimeOptions;
    explicit ThreadStub(const char*) {}
    virtual ~ThreadStub() = default;
    virtual void run() = 0;
    bool startRealtimeThread(const RealtimeOptions&) { return false; }
    void startThread(Priority) { ++state.fallbackStarts; current = this; }
    void signalThreadShouldExit() {}
    void stopThread(int) { current = nullptr; }
    int remaining = 0;
    bool threadShouldExit() { return remaining-- <= 0; }
};

struct Editor {
    Editor() { ++state.editors; }
    ~Editor() { --state.editors; }
    bool isResizable() const { return true; }
};

struct Window {
    static inline thread_local Window* current = nullptr;
    enum { closeButton = 1, minimiseButton = 2 };
    Window(const String&, Colour, int) { current = this; }
    virtual ~Window() { current = nullptr; }
    virtual void closeButtonPressed() = 0;
    void setUsingNativeTitleBar(bool) {}
    void setContentNonOwned(Editor*, bool) {}
    void setResizable(bool, bool) {}
    void centreWithSize(int, int) {}
    int getWidth() const { return 100; }
    int getHeight() const { return 100; }
    void toFront(bool) {}
    void setVisible(bool value) { visible = value; }
    bool isVisible() const { return visible; }
    bool visible = false;
};

struct Dispatch {
    static void callAsync(std::function<void()> fn) { state.pending = std::move(fn); }
    static Dispatch* getInstance() { static Dispatch d; return &d; }
    void stopDispatchLoop() {}
    void runDispatchLoop() {}
    static void setDockIconVisible(bool) {}
    static void makeForegroundProcess() {}
};
struct NoGui { ~NoGui() {} };

struct Instance {
    explicit Instance(Kind type) : kind(type) {}
    Kind kind;
    CriticalSection lock;
    int channels = 0;
    String getName() const { return "Probe"; }
    int getBusCount(bool) const { return kind == Kind::noOutput ? 0 : 2; }
    AudioProcessor::BusesLayout getBusesLayout() const
    {
        AudioProcessor::BusesLayout layout;
        for (auto* buses : { &layout.inputBuses, &layout.outputBuses }) {
            buses->add(AudioChannelSet::stereo());
            buses->add(AudioChannelSet::stereo());
        }
        return layout;
    }
    bool checkBusesLayoutSupported(const AudioProcessor::BusesLayout& layout) const
    {
        const auto target = kind == Kind::stereo ? AudioChannelSet::stereo() : AudioChannelSet::mono();
        return kind != Kind::unsupported && layout.inputBuses[0] == target && layout.outputBuses[0] == target
            && layout.inputBuses[1].isDisabled() && layout.outputBuses[1].isDisabled();
    }
    bool setBusesLayout(const AudioProcessor::BusesLayout& layout)
    {
        channels = layout.outputBuses[0].size();
        return true;
    }
    int getMainBusNumInputChannels() const { return channels; }
    int getMainBusNumOutputChannels() const { return channels; }
    int getTotalNumInputChannels() const { return channels; }
    int getTotalNumOutputChannels() const { return channels; }
    int getLatencySamples() const { return state.latency; }
    void setNonRealtime(bool) {}
    void setRateAndBufferSizeDetails(double, int) {}
    void releaseResources() {}
    void prepareToPlay(double rate, int) { if (kind == Kind::losesOutput && rate > 48000) channels = 0; }
    void reset() {}
    CriticalSection& getCallbackLock() { return lock; }
    bool isSuspended() const { return state.suspended; }
    void processBlock(AudioBuffer<float>& audio, MidiBuffer&)
    {
        if (channels == 2) audio.clear(1, 0, audio.getNumSamples());
        else audio.applyGain(0, 0, audio.getNumSamples(), 0.5f);
    }
    bool hasEditor() const { return true; }
    Editor* createEditorAndMakeActive() { return kind == Kind::nullEditor ? nullptr : new Editor(); }
};

struct Format {
    void findAllTypesForFile(OwnedArray<PluginDescription>& out, const String&)
    {
        out.add(new PluginDescription())->isInstrument = false;
    }
    std::unique_ptr<Instance> createInstanceFromDescription(const PluginDescription&, double, int, String& error)
    {
        if (state.next == Kind::loaderError) {
            error = "Test loader failed";
            return {};
        }
        return std::make_unique<Instance>(state.next);
    }
};
} // namespace juce::worker_test

namespace choralim::host {
struct LocalChannel {
    std::unique_ptr<MonitorShmBlock> data = std::make_unique<MonitorShmBlock>();
    MonitorShmBlock* block() const { return data.get(); }
    bool open(std::string_view, std::string*) { return false; }
    void close() {}
};
static std::uint64_t workerClockMillis() { return juce::worker_test::state.now; }
static void fixtureMacApplication() {}
static void fixtureMonitorActivity(bool) {}
namespace fixture_tab { static int run(const std::string&) { return 1; } }
} // namespace choralim::host

static int ignorePolicy(thread_act_t, thread_policy_flavor_t, thread_policy_t, mach_msg_type_number_t)
{
    return KERN_SUCCESS;
}

#define CHORALIM_HOST_WITH_JUCE 1
#define MonitorSharedChannel LocalChannel
#define steadyClockMillis workerClockMillis
#define initialiseMacApplication fixtureMacApplication
#define setMacMonitorActivity fixtureMonitorActivity
#define tab fixture_tab
#define thread_policy_set ignorePolicy
#define DocumentWindow worker_test::Window
#define AudioProcessorEditor worker_test::Editor
#define AudioPluginInstance worker_test::Instance
#define VST3PluginFormat worker_test::Format
#define Timer worker_test::TimerStub
#define Thread worker_test::ThreadStub
#define MessageManager worker_test::Dispatch
#define Process worker_test::Dispatch
#define ScopedJuceInitialiser_GUI worker_test::NoGui
#define main workerFixtureEntry
#include "../host/worker/main.cpp"
#undef main
#undef ScopedJuceInitialiser_GUI
#undef Process
#undef MessageManager
#undef Thread
#undef Timer
#undef VST3PluginFormat
#undef AudioPluginInstance
#undef AudioProcessorEditor
#undef DocumentWindow
#undef thread_policy_set
#undef tab
#undef setMacMonitorActivity
#undef initialiseMacApplication
#undef steadyClockMillis
#undef MonitorSharedChannel
#undef CHORALIM_HOST_WITH_JUCE
#undef CHORALIM_WORKER_HOSTS_PLUGINS

namespace {
using namespace juce::worker_test;
using Command = MonitorCommandType;

struct WorkerFixture {
    juce::TemporaryFile file{".vst3"};
    LocalChannel channel;
    MonitorShmBlock& shm = *channel.block();
    std::unique_ptr<MonitorWorker> worker;
    WorkerFixture()
    {
        state = {};
        REQUIRE(file.getFile().create().wasOk());
        copyCString(shm.commandPluginPath, sizeof(shm.commandPluginPath), file.getFile().getFullPathName().toStdString());
        shm.hostPid = static_cast<std::uint32_t>(::getpid());
        shm.sampleRate = 48000;
        shm.maxBlockSize = 16;
        shm.streamGeneration = 7;
        worker = std::make_unique<MonitorWorker>(channel);
        REQUIRE(state.fallbackStarts == 1);
    }
    MonitorStatusSnapshot poll()
    {
        REQUIRE(TimerStub::current != nullptr);
        TimerStub::current->timerCallback();
        MonitorStatusSnapshot status;
        REQUIRE(readWorkerStatus(shm, status));
        REQUIRE(status.ackCommandSeq == shm.commandSeq.load());
        return status;
    }
    MonitorStatusSnapshot command(Command action, std::uint32_t slot = 0)
    {
        shm.commandSlotIndex = slot;
        shm.commandType = static_cast<std::uint32_t>(action);
        ++shm.commandSeq;
        return poll();
    }
    MonitorStatusSnapshot load(Kind kind)
    {
        state.next = kind;
        return command(Command::LoadPlugin);
    }
};

TEST_CASE_METHOD(WorkerFixture, "Worker folds stereo into mono and duplicates the mono result across a short tail", "[worker]")
{
    REQUIRE(load(Kind::mono).slots.size() == 1);
    REQUIRE(load(Kind::stereo).slots.size() == 2);
    REQUIRE(load(Kind::mono).slots.size() == 3);
    auto& block = shm.audio(1);
    block.requestGeneration = shm.streamGeneration;
    block.requestNumSamples = 35;
    std::fill_n(block.inputMono, 35, 0.5f);
    block.inputMono[34] = -0.25f;
    shm.requestSeq.store(1);
    REQUIRE(ThreadStub::current != nullptr);
    ThreadStub::current->remaining = 1;
    ThreadStub::current->run();
    REQUIRE(shm.responseSeq.load() == 1);
    CHECK(block.responseGeneration == shm.streamGeneration);
    REQUIRE(block.responseNumSamples == 35);
    // Half gain, right muted, average L/R, half gain.
    for (int i = 0; i < 35; ++i) {
        CHECK(block.outputLeft[i] == block.inputMono[i] * 0.125f);
        CHECK(block.outputRight[i] == block.outputLeft[i]);
    }
    state.suspended = true;
    ThreadStub::current->remaining = 1;
    ThreadStub::current->run();
    CHECK(block.responseNumSamples == 0);
    CHECK(shm.workerAudioBusy.load() == 0);
}

TEST_CASE_METHOD(WorkerFixture, "Worker detaches only effects which lose their output on reconfiguration", "[worker]")
{
    REQUIRE(load(Kind::losesOutput).status == MonitorStatusCode::Active);
    SECTION("last failed slot parks the stream")
    {
        shm.sampleRate = 96000;
        const auto status = command(Command::ConfigureStream);
        CHECK(status.status == MonitorStatusCode::Error);
        CHECK(status.errorMessage.find("96000 Hz") != std::string::npos);
        CHECK(status.slots.empty());
        CHECK(shm.workerReadyForAudio.load() == 0);
    }
    SECTION("remaining effect stays active")
    {
        REQUIRE(load(Kind::mono).slots.size() == 2);
        shm.sampleRate = 96000;
        ++shm.streamGeneration;
        const auto status = command(Command::ConfigureStream);
        CHECK(status.status == MonitorStatusCode::Active);
        CHECK(status.errorMessage.find("96000 Hz") != std::string::npos);
        CHECK(status.slots.size() == 1);
        CHECK(status.activeStreamGeneration == shm.streamGeneration);
        CHECK(shm.workerReadyForAudio.load() == 1);
    }
}

TEST_CASE_METHOD(WorkerFixture, "Worker preserves active slots on loader and layout failure", "[worker]")
{
    CHECK(load(Kind::loaderError).errorMessage == "Test loader failed");
    CHECK(load(Kind::noOutput).status == MonitorStatusCode::Error);
    REQUIRE(load(Kind::mono).status == MonitorStatusCode::Active);
    const auto status = load(Kind::unsupported);
    CHECK(status.errorMessage.find("mono or stereo") != std::string::npos);
    CHECK(status.status == MonitorStatusCode::Active);
    CHECK(status.slots.size() == 1);
    CHECK(shm.workerReadyForAudio.load() == 1);
}

TEST_CASE_METHOD(WorkerFixture, "Worker republishes latency changes on idle polls excluding bypassed effects", "[worker]")
{
    REQUIRE(load(Kind::mono).latencySamples == 0);
    REQUIRE(load(Kind::stereo).latencySamples == 0);
    state.latency = 64;
    state.now += 500;
    CHECK(poll().latencySamples == 128);
    shm.commandFlag = 1;
    CHECK(command(Command::SetSlotBypass).latencySamples == 64);
    state.latency = 19;
    state.now += 500;
    const auto status = poll();
    REQUIRE(status.slots.size() == 2);
    CHECK(status.slots[0].latencySamples == 19);
    CHECK(status.slots[1].latencySamples == 19);
    CHECK(status.latencySamples == 19);
}

TEST_CASE_METHOD(WorkerFixture, "Monitor editor close is deferred and safe across slot or worker removal", "[worker]")
{
    REQUIRE(load(Kind::nullEditor).status == MonitorStatusCode::Active);
    CHECK_FALSE(command(Command::ShowEditor).editorVisible);
    REQUIRE(load(Kind::mono).slots.size() == 2);
    REQUIRE(command(Command::ShowEditor, 1).editorVisible);
    CHECK(command(Command::ShowEditor, 1).editorVisible);
    REQUIRE(state.editors == 1);
    REQUIRE(Window::current != nullptr);
    Window::current->closeButtonPressed();
    REQUIRE(Window::current != nullptr);
    CHECK_FALSE(Window::current->isVisible());
    REQUIRE(state.pending);
    auto finishClose = std::move(state.pending);
    SECTION("ordinary close")
    {
        finishClose();
        CHECK(state.editors == 0);
        CHECK_FALSE(poll().editorVisible);
        CHECK(shm.workerReadyForAudio.load() == 1);
    }
    SECTION("unloaded and replaced before dispatch")
    {
        REQUIRE(command(Command::UnloadPlugin, 1).slots.size() == 1);
        REQUIRE(load(Kind::mono).slots.size() == 2);
        REQUIRE(command(Command::ShowEditor, 1).editorVisible);
        finishClose();
        CHECK(state.editors == 1);
        CHECK(poll().editorVisible);
        CHECK_FALSE(command(Command::HideEditor, kMonitorAllSlots).editorVisible);
        CHECK(state.editors == 0);
    }
    SECTION("worker shutdown before dispatch")
    {
        worker.reset();
        finishClose();
        CHECK(Window::current == nullptr);
        CHECK(state.editors == 0);
    }
}
} // namespace
