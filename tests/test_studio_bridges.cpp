// SPDX-License-Identifier: GPL-3.0-or-later
#include "AudioEngine.h"
#include "TestChooser.h"
#include "StudioMedia.h"
#include "../plugin/src/PluginProcessor.h"
#include <choralim/shell/CalibrationBridge.h>
#include <choralim/shell/WebUiResources.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <thread>

// Exercise the actual native functions registered with JUCE without opening
// a window, a browser process or a system dialog. The same executable links
// the synthetic device factory from test_audio_engine.cpp.
namespace juce {
class TestBrowser : public Component {
public:
    using Options = WebBrowserComponent::Options;
    using Resource = WebBrowserComponent::Resource;
    using NativeFunctionCompletion = WebBrowserComponent::NativeFunctionCompletion;
    explicit TestBrowser(const Options& o) : options(o) { active = this; }
    ~TestBrowser() override { active = nullptr; }
    static String getResourceProviderRoot() { return WebBrowserComponent::getResourceProviderRoot(); }
    virtual bool pageAboutToLoad(const String&) = 0;
    virtual void pageFinishedLoading(const String&) = 0;
    void goToURL(const String& url) { if (pageAboutToLoad(url)) pageFinishedLoading(url); }
    void duringFileOperation()
    {
        CHECK_FALSE(static_cast<bool>(invoke("mediaCommand", {JSON::parse(R"({"action":"discard"})")})["ok"]));
        CHECK(invoke("takeCommand", {JSON::parse(R"({"action":"record"})")})["error"].toString().isNotEmpty());
        CHECK_FALSE(static_cast<bool>(invoke("exportTake", {JSON::parse(R"({"format":"wav"})")})["ok"]));
    }
    bool isShowing() const { return true; }
    void emitEventIfBrowserIsVisible(const Identifier& id, const var& payload)
    {
        events.setProperty(id, payload);
    }
    var invoke(const char* name, Array<var> args = {})
    {
        const auto& functions = options.getNativeFunctions();
        const auto found = functions.find(Identifier(name));
        REQUIRE(found != functions.end());
        auto reply = std::make_shared<std::optional<var>>();
        found->second(args, [reply](var response) { *reply = response; });
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!*reply && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            Timer::callPendingTimersSynchronously();
        }
        REQUIRE(reply->has_value());
        return **reply;
    }
    void command(const String& action)
    {
        for (const auto& [id, listener] : options.getEventListeners())
            if (id == Identifier("insertCommand")) listener(action);
    }
    Options options;
    DynamicObject events;
    static inline TestBrowser* active = nullptr;
};

struct TestSettings final : PropertiesFile {
    explicit TestSettings(const Options& o)
        : PropertiesFile(choralim::shell::profiles::profilesDirectoryOverride().getChildFile("test.settings"), o) {}
};
} // namespace juce

// Scope substitutions to these two translation units. Rename the editor to
// keep the copy from JUCE's plug-in archive independent of the test adapter.
#define WebBrowserComponent TestBrowser
#define FileChooser TestChooser
#define PropertiesFile TestSettings
#define ChoralimPluginEditor HeadlessInsertEditor
#include "../app/src/MainComponent.cpp"
#include "../plugin/src/PluginEditor.cpp"
#undef ChoralimPluginEditor
#undef PropertiesFile
#undef FileChooser
#undef WebBrowserComponent

namespace {
struct StudioFixture {
    juce::ScopedJuceInitialiser_GUI init;
    juce::TemporaryFile base;
    juce::ScopedValueSetter<juce::File> location{choralim::shell::profiles::profilesDirectoryOverride(), base.getFile()};
    StudioFixture() { REQUIRE(base.getFile().createDirectory().wasOk()); }
    ~StudioFixture() { juce::TestChooser::next = juce::File{}; base.getFile().deleteRecursively(); }
};

void checkCommon(juce::TestBrowser& ui)
{
    CHECK_FALSE(ui.pageAboutToLoad("https://example.org/"));
    CHECK(ui.pageAboutToLoad("about:blank"));
    CHECK(ui.options.getResourceProvider()("/index.html").has_value());
    CHECK(ui.invoke("setTheme", {"royal-purple"}).toString() == "royal-purple");
    CHECK(static_cast<double>(ui.invoke("setInputTrimDb", {-6.})) == -6.);
    CHECK(static_cast<bool>(ui.invoke("setDcFilterEnabled", {true})));
    CHECK(static_cast<bool>(ui.invoke("clearClip")));
    CHECK(ui.invoke("getInitialState")["theme"].toString() == "royal-purple");
    CHECK(ui.invoke("getAudioDevices").isObject());
    CHECK(ui.invoke("getCalibrationState")["phase"].toString() == "idle");
    for (int i = 0; i < 8; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        juce::Timer::callPendingTimersSynchronously();
    }
    CHECK(ui.events.hasProperty("telemetry"));
    CHECK(ui.events.hasProperty("calibration"));
}

TEST_CASE_METHOD(StudioFixture, "Headless insert bridge keeps routing under host control", "[bridges]")
{
    ChoralimPluginProcessor processor;
    processor.setRateAndBufferSizeDetails(48000, 128);
    processor.prepareToPlay(48000, 128);
    HeadlessInsertEditor editor(processor);
    auto& ui = *juce::TestBrowser::active;
    ui.goToURL(ui.getResourceProviderRoot() + "index.html");
    checkCommon(ui);
    const auto state = ui.invoke("getAudioDevices");
    CHECK(static_cast<double>(state["sampleRates"][0]) == 48000.);
    CHECK(static_cast<int>(state["bufferSizes"][0]) == 128);
    ui.command("right"); // The setup window must ignore insert-only controls.
    CHECK(processor.getTapAInputChannel() == 0);
    juce::MemoryBlock saved;
    processor.getStateInformation(saved);
    processor.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    for (int i = 0; i < 5; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        juce::Timer::callPendingTimersSynchronously();
    }
    CHECK(ui.events.hasProperty("state"));
    ui.goToURL(ui.getResourceProviderRoot() + "insert.html");
    CHECK(ui.options.getResourceProvider()("/insert.html").has_value());
    CHECK_FALSE(static_cast<bool>(ui.invoke("setMonitorEnabled", {true})));
    const auto config = ui.invoke("setAudioConfig", {juce::JSON::parse(R"({"inputChannelIndex":1})")});
    CHECK(static_cast<bool>(config["managedByHost"]));
    CHECK(processor.getTapAInputChannel() == 1);
    ui.command("left");
    CHECK(processor.getTapAInputChannel() == 0);
    for (auto action : {"right","arm","finish","clear","armManual","finish","clear"}) ui.command(action);
    CHECK(ui.events.hasProperty("insertState"));
    ui.goToURL(ui.getResourceProviderRoot() + "index.html");
    CHECK(editor.getWidth() == 1280);
    ui.goToURL(ui.getResourceProviderRoot() + "insert.html");
    CHECK(editor.getWidth() == 820);
    juce::Image frame(juce::Image::RGB, 80, 40, true);
    juce::Graphics paint(frame);
    editor.paint(paint);
    CHECK(frame.getPixelAt(12, 15) == juce::Colours::black);
    ui.command("copy"); // No result yet. This must leave the clipboard alone.
    ui.command("arm");
    for (int tick = 0; tick < 6; ++tick) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        juce::Timer::callPendingTimersSynchronously();
    }
    CHECK(ui.events.hasProperty("insertState"));
}

TEST_CASE_METHOD(StudioFixture, "Headless desktop bridge keeps project and device changes separate", "[bridges]")
{
    choralim::app::MainComponent studio;
    auto& ui = *juce::TestBrowser::active;
    checkCommon(ui);
    ui.pageFinishedLoading(ui.getResourceProviderRoot());
    const auto call = [&](const char* key, const char* data) {
        return ui.invoke(key, {juce::JSON::parse(data)});
    };
    CHECK(static_cast<bool>(ui.invoke("setMonitorEnabled", {true})));
    CHECK(ui.invoke("setTheme", {"unknown"}).toString() == "royal-purple");
    CHECK(ui.invoke("getInitialState")["mode"].toString() == "standalone");
    CHECK(static_cast<bool>(call("setAudioConfig", R"({"inputChannelIndex":1,"bufferSize":64,"sampleRate":48000})")["ok"]));
    CHECK_FALSE(static_cast<bool>(call("setAudioConfig", R"({"deviceType":"unknown"})")["ok"]));
    CHECK(static_cast<bool>(call("mediaCommand", R"({"action":"discard"})")["ok"]));
    CHECK_FALSE(static_cast<bool>(call("projectFile", R"({"action":"unknown"})")["ok"]));
    CHECK_FALSE(static_cast<bool>(call("projectFile", R"({"action":"saveAll"})")["ok"]));
    CHECK(static_cast<bool>(call("projectFile", R"({"action":"open"})")["cancelled"]));
    juce::TestChooser::next = base.getFile().getChildFile("invalid.txt");
    CHECK_FALSE(static_cast<bool>(call("projectFile", R"({"action":"open"})")["ok"]));
    juce::TestChooser::next = base.getFile().getChildFile("invalid.choralim");
    REQUIRE(juce::TestChooser::next.replaceWithText("bad data"));
    CHECK_FALSE(static_cast<bool>(call("projectFile", R"({"action":"open"})")["ok"]));
    CHECK_FALSE(studio.projectBusy());
    choralim::app::TakeProject project;
    project.profile = choralim::core::makeDefaultGuitarProfile(choralim::core::Tuning{});
    project.sampleRate = 44100;
    project.samples.resize(44100);
    auto& marker = project.notes.emplace_back();
    marker.id = 1;
    marker.position = choralim::core::TabPosition{1, 0};
    marker.original = {1, 0, 1.0};
    marker.technique = "x";
    marker.onsetSec = .1;
    marker.offsetSec = .2;
    juce::TestChooser::next = base.getFile().getChildFile("input.choralim");
    REQUIRE(project.write(juce::TestChooser::next).wasOk());
    REQUIRE(static_cast<bool>(call("projectFile", R"({"action":"open"})")["ok"]));
    CHECK_FALSE(studio.projectBusy());
    CHECK_FALSE(studio.hasUnsavedTake());
    CHECK(call("takeCommand", R"({"action":"get"})")["phase"].toString() == "ready");
    CHECK(call("takeCommand", R"({"action":"tabPlugin","operation":"clear","slot":"effect"})")["error"].toString().isEmpty());
    CHECK(call("takeCommand", R"({"action":"tabPlugin","operation":"choose","slot":"instrument"})")["error"].toString().isEmpty());
#if CHORALIM_WITH_MONITOR
    CHECK(call("takeCommand", R"({"action":"tabPlugin","operation":"monitor","slot":"effect"})")["error"].toString().isNotEmpty());
    for (auto message : {R"({"action":"bypass","bypassed":true})",R"({"action":"resetEffects"})",
            R"({"action":"move","index":1,"toIndex":0})",R"({"action":"editor","index":-1})",
            R"({"action":"unload","index":0})",R"({"action":"unload"})",R"({"action":"choose"})"})
        CHECK(call("monitorCommand", message).isObject());
#endif
    juce::TestChooser::next = base.getFile().getChildFile("absent.vst3");
    CHECK(call("takeCommand", R"({"action":"tabPlugin","operation":"choose","slot":"effect"})")["error"].toString().isNotEmpty());
    juce::TestChooser::next = base.getFile().getChildFile("input.choralim");
    REQUIRE(static_cast<bool>(call("projectFile", R"({"action":"open"})")["ok"]));
    juce::TestChooser::next = base.getFile().getChildFile("session");
    const auto& handlers = ui.options.getNativeFunctions();
    std::optional<juce::var> response;
    handlers.at(juce::Identifier("projectFile"))({juce::JSON::parse(R"({"action":"saveAll"})")},
        [&](juce::var value) { response = value; });
    REQUIRE(studio.projectBusy());
    ui.duringFileOperation();
    for (int tick = 0; tick < 150 && !response; ++tick) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        juce::Timer::callPendingTimersSynchronously();
    }
    REQUIRE(response.has_value());
    REQUIRE(static_cast<bool>((*response)["ok"]));
    CHECK(base.getFile().getChildFile("session.choralimset").existsAsFile());
    CHECK_FALSE(studio.projectBusy());
    juce::TestChooser::next = base.getFile().getChildFile("output");
    CHECK(static_cast<bool>(call("projectFile", R"({"action":"save"})")["ok"]));
    const auto saved = base.getFile().getChildFile("output.choralim");
    REQUIRE(saved.existsAsFile());
    CHECK(choralim::app::TakeProject::read(saved).sampleRate == 44100.);
    CHECK(static_cast<bool>(call("exportTake", R"({"format":"pdf","title":"演奏"})")["cancelled"]));
    juce::TestChooser::next = base.getFile().getChildFile("wrong.txt");
    CHECK_FALSE(static_cast<bool>(call("exportTake", R"({"format":"wav"})")["ok"]));
    juce::TestChooser::next = base.getFile().getChildFile("silence");
    CHECK(static_cast<bool>(call("exportTake", R"({"format":"wav"})")["ok"]));
    CHECK(base.getFile().getChildFile("silence.wav").getSize() > 44100);
    juce::TestChooser::next = base.getFile().getChildFile("wrong.txt");
    CHECK_FALSE(static_cast<bool>(call("projectFile", R"({"action":"save"})")["ok"]));
    CHECK_FALSE(static_cast<bool>(call("exportTake", R"({"format":"invalid"})")["ok"]));
    CHECK(call("takeCommand", R"({"action":"tabPlugin","operation":"clear","slot":"unknown"})")["error"].toString().isNotEmpty());
    juce::Image frame(juce::Image::RGB, 160, 90, true);
    juce::Graphics paint(frame);
    studio.paint(paint);
    CHECK(frame.getPixelAt(12, 15) == juce::Colours::black);
}

TEST_CASE_METHOD(StudioFixture, "Headless calibration and capture keep device configuration mutually exclusive", "[bridges]")
{
    choralim::app::MainComponent studio;
    auto& ui = *juce::TestBrowser::active;
    auto json = [](const char* s) { return juce::JSON::parse(s); };
    const auto setup = json(R"({"inputDevice":"Test A","outputDevice":"Test A","inputChannel":1,"sampleRate":48000,"bufferSize":64})");
    CHECK(static_cast<bool>(ui.invoke("setAudioConfig", {setup})["ok"]));
    ui.invoke("configureCalibration", {json(R"({"plucksPerString":3,"includeFret12Pass":true})")});
    CHECK(static_cast<bool>(ui.invoke("saveCalibrationProfile", {"Test rig"})["ok"]));
    CHECK(ui.invoke("getInitialState")["activeProfileId"].toString().isNotEmpty());
    REQUIRE(ui.invoke("takeCommand", {json(R"({"action":"record"})")})["phase"].toString() == "recording");
    CHECK_FALSE(static_cast<bool>(ui.invoke("setAudioConfig", {setup})["ok"]));
    CHECK_FALSE(static_cast<bool>(ui.invoke("projectFile", {json(R"({"action":"open"})")})["ok"]));
    CHECK_FALSE(static_cast<bool>(ui.invoke("startCalibration")["active"]));
    ui.invoke("takeCommand", {json(R"({"action":"stop"})")});
}

#if defined(CHORALIM_BUILTIN_GAIN_VST3) && CHORALIM_WITH_MONITOR
TEST_CASE_METHOD(StudioFixture, "Studio picker recovers from a bad scan and hands the selected gain to the worker", "[bridges]")
{
    choralim::app::MainComponent studio;
    auto& ui = *juce::TestBrowser::active;
    const auto call = [&](const char* data) {
        return ui.invoke("monitorCommand", {juce::JSON::parse(data)});
    };
    const auto choose = [&] { return call(R"({"action":"choose"})"); };
    const auto waitFor = [&](const char* status) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (;;) {
            const auto state = call("{}");
            if (state["status"].toString() == status) return state;
            if (std::chrono::steady_clock::now() >= until) {
                FAIL(juce::JSON::toString(state).toStdString());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            juce::Timer::callPendingTimersSynchronously();
        }
    };
    juce::TestChooser::next = base.getFile().getChildFile("absent.vst3");
    CHECK(choose()["error"].toString().isNotEmpty());
    const auto bad = base.getFile().getChildFile("bad.vst3");
    REQUIRE(bad.replaceWithText("not a plugin"));
    juce::TestChooser::next = bad;
    REQUIRE(choose()["status"].toString() == "scanning");
    CHECK(waitFor("error")["error"].toString().isNotEmpty());
    juce::TestChooser::next = juce::File(CHORALIM_BUILTIN_GAIN_VST3);
    REQUIRE(choose()["status"].toString() == "scanning");
    CHECK(waitFor("active")["slots"].size() == 1);

    // The rehearsal effect is explicitly copied from an enabled slot.
    choralim::app::TakeProject silent;
    silent.profile = choralim::core::makeDefaultGuitarProfile(choralim::core::Tuning{});
    silent.sampleRate = 44100;
    silent.samples.resize(44100);
    juce::TestChooser::next = base.getFile().getChildFile("practice.choralim");
    REQUIRE(silent.write(juce::TestChooser::next).wasOk());
    REQUIRE(static_cast<bool>(ui.invoke("projectFile", {juce::JSON::parse(R"({"action":"open"})")})["ok"]));
    const auto monitorRequest = juce::JSON::parse(R"({"action":"tabPlugin","operation":"monitor","slot":"effect"})");
    const auto result = ui.invoke("takeCommand", {monitorRequest});
    CHECK(result["error"].toString().isEmpty());
    CHECK(result["playback"]["effect"].toString() ==
          juce::File(CHORALIM_BUILTIN_GAIN_VST3).getFileNameWithoutExtension());
    for (const auto* index : {"0.0", "0.5", "1e24", "null"}) {
        const auto msg = juce::String("{\"action\":\"move\",\"index\":") + index + ",\"toIndex\":0}";
        CHECK(call(msg.toRawUTF8())["slots"].size() == 1);
    }
    call(R"({"action":"bypass","index":0,"bypassed":true})");
    REQUIRE(ui.invoke("takeCommand", {monitorRequest})["error"].toString().isNotEmpty());
    call(R"({"action":"unload","index":0})");
    juce::TestChooser::next = bad;
    REQUIRE(choose()["status"].toString() == "scanning");
    CHECK(call(R"({"action":"unload"})")["status"].toString() != "scanning");
}
#endif
}

// Keep window management and the confirmation sheet in memory. Opening or
// closing the test application must never start an OS event loop or quit it.
namespace juce {
struct TestApplication {
    TestApplication() { instance = this; }
    virtual ~TestApplication() { instance = nullptr; }
    virtual const String getApplicationName() = 0;
    virtual const String getApplicationVersion() = 0;
    virtual bool moreThanOneInstanceAllowed() = 0;
    virtual void initialise(const String&) = 0;
    virtual void shutdown() = 0;
    virtual void systemRequestedQuit() = 0;
    virtual void anotherInstanceStarted(const String&) = 0;
    void quit() { requested = true; }
    static auto* getInstance() { return instance; }
    static inline TestApplication* instance = nullptr;
    bool requested = false;
};

struct TestWindow : Component {
    enum { allButtons = 7 };
    TestWindow(String, Colour, int) { active = this; }
    ~TestWindow() override { active = nullptr; }
    void setUsingNativeTitleBar(bool) {}
    void setBackgroundColour(Colour) {}
    void setContentOwned(Component* c, bool) { content.reset(c); }
    Component* getContentComponent() { return content.get(); }
    void setResizable(bool, bool) {}
    void setResizeLimits(int, int, int, int) {}
    void centreWithSize(int w, int h) { setSize(w, h); }
    void toFront(bool) { raised = true; }
    virtual void closeButtonPressed() = 0;
    static inline TestWindow* active = nullptr;
    std::unique_ptr<Component> content;
    bool raised = false;
};

struct TestConfirmation {
    static inline std::function<void(int)> reply;
    static void showAsync(const MessageBoxOptions&, std::function<void(int)> callback)
    {
        REQUIRE_FALSE(reply);
        reply = std::move(callback);
    }
    static void choose(int button)
    {
        REQUIRE(reply);
        std::exchange(reply, {})(button);
    }
};
} // namespace juce

#include "OpenAIHandReview.h"
namespace choralim::app { static void preserveTestEnvironment() {} }
#pragma push_macro("START_JUCE_APPLICATION")
#undef START_JUCE_APPLICATION
#define START_JUCE_APPLICATION(App)
#define initializeOpenAIReview preserveTestEnvironment
#define DocumentWindow TestWindow
#define JUCEApplication TestApplication
#define NativeMessageBox TestConfirmation
#ifndef JUCE_APPLICATION_NAME_STRING
#define JUCE_APPLICATION_NAME_STRING "Choralim"
#define JUCE_APPLICATION_VERSION_STRING "test"
#endif
#include "../app/src/Main.cpp"
#undef NativeMessageBox
#undef JUCEApplication
#undef DocumentWindow
#undef initializeOpenAIReview
#pragma pop_macro("START_JUCE_APPLICATION")

TEST_CASE_METHOD(StudioFixture, "Closing with an unsaved take requires one explicit discard", "[bridges]")
{
    choralim::app::ChoralimApplication app;
    REQUIRE_FALSE(app.moreThanOneInstanceAllowed());
    CHECK(app.getApplicationName().isNotEmpty());
    CHECK(app.getApplicationVersion().isNotEmpty());
    app.initialise({});
    auto* window = juce::TestWindow::active;
    REQUIRE(window != nullptr);
    CHECK(window->getWidth() >= 1280);
    CHECK(window->getHeight() >= 760);
    app.anotherInstanceStarted({});
    CHECK(window->raised);
    const auto result = juce::TestBrowser::active->invoke("takeCommand", {juce::JSON::parse(R"({"action":"record"})")});
    REQUIRE(result["phase"].toString() == "recording");
    window->closeButtonPressed();
    app.systemRequestedQuit();
    CHECK_FALSE(app.requested);
    juce::TestConfirmation::choose(0);
    CHECK_FALSE(app.requested);
    app.systemRequestedQuit();
    juce::TestConfirmation::choose(1);
    CHECK(app.requested);
    app.shutdown();
    CHECK(juce::TestBrowser::active == nullptr);
    CHECK(juce::TestWindow::active == nullptr);
}

TEST_CASE_METHOD(StudioFixture, "Desktop restores a saved calibration and tolerates its deletion", "[bridges]")
{
    juce::String id;
    {
        choralim::app::MainComponent app;
        auto& ui = *juce::TestBrowser::active;
        REQUIRE(static_cast<bool>(ui.invoke("saveCalibrationProfile", {"Bridge rig"})["ok"]));
        id = ui.invoke("getInitialState")["activeProfileId"].toString();
        REQUIRE(id.isNotEmpty());
    }
    {
        choralim::app::MainComponent reopened;
        CHECK(juce::TestBrowser::active->invoke("getInitialState")["activeProfileId"].toString() == id);
    }
    const auto files = base.getFile().findChildFiles(juce::File::findFiles, true, "*.json");
    REQUIRE_FALSE(files.isEmpty());
    for (const auto& file : files)
        REQUIRE(file.deleteFile());
    choralim::app::MainComponent withoutProfile;
    CHECK(juce::TestBrowser::active->invoke("getInitialState")["activeProfileId"].toString().isEmpty());
}
