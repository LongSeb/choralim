// SPDX-License-Identifier: GPL-3.0-or-later

#include "PluginEditor.h"
#include <ChoralimInsertUI.h>

#include <choralim/core/version.hpp>
#include <choralim/shell/CalibrationBridge.h>
#include <choralim/shell/VarHelpers.h>
#include <choralim/shell/WebUiResources.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <optional>
#include <utility>

namespace {

constexpr const char* kMode = "plugin";

constexpr int kTelemetryHz = 60;
constexpr int kCalibrationEmitDivider = 2;                     // ~30 Hz calibration updates
constexpr int kTelemetryWorkerDivider = 6;                     // ~10 Hz worker / transport stats
constexpr int kWebViewRevealFallbackTicks = kTelemetryHz * 3 / 2; // ~1.5 s
constexpr int kDefaultWidth = 820;
constexpr int kDefaultHeight = 548;
constexpr int kMaxWidth = 3840;
constexpr int kMaxHeight = 2160;

using choralim::shell::boolFromVar;
using choralim::shell::numberFromVar;

#if JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE
std::optional<juce::WebBrowserComponent::Resource> insertResource(const juce::String& url)
{
    const auto name = url.fromLastOccurrenceOf("/", false, false);
    for (int i = 0; i < ChoralimInsertUI::namedResourceListSize; ++i) {
        if (name == ChoralimInsertUI::originalFilenames[i]) {
            int size = 0;
            const auto* data = reinterpret_cast<const std::byte*>(
                ChoralimInsertUI::getNamedResource(ChoralimInsertUI::namedResourceList[i], size));
            if (data != nullptr)
                return juce::WebBrowserComponent::Resource{{data, data + size}, choralim::shell::mimeTypeForFile(name)};
        }
    }
    return choralim::shell::serveWebUiResource(url);
}
#endif
} // namespace

//==============================================================================================
class ChoralimPluginEditor::StudioWebView final : public juce::WebBrowserComponent {
public:
    StudioWebView(const Options& options, std::function<void(bool)> onPageLoaded)
        : juce::WebBrowserComponent(options), onPageLoaded_(std::move(onPageLoaded))
    {
    }

    bool pageAboutToLoad(const juce::String& newURL) override
    {
        return newURL.startsWith(getResourceProviderRoot()) || newURL == "about:blank";
    }

    void pageFinishedLoading(const juce::String& url) override
    {
        if (url.startsWith(getResourceProviderRoot()) && onPageLoaded_)
            onPageLoaded_(url.endsWith("index.html"));
    }

private:
    std::function<void(bool)> onPageLoaded_;
};

//==============================================================================================
ChoralimPluginEditor::ChoralimPluginEditor(ChoralimPluginProcessor& owner)
    : juce::AudioProcessorEditor(owner),
      pluginProcessor_(owner),
      lastStateRevision_(owner.getStateRevision())
{
    setOpaque(true);

    calibrationBridge_ = std::make_unique<choralim::shell::CalibrationBridge>(
        static_cast<choralim::shell::CalibrationHost&>(pluginProcessor_), [this] { emitStateIfVisible(); });

#if JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE
    using Options = juce::WebBrowserComponent::Options;
    using Completion = juce::WebBrowserComponent::NativeFunctionCompletion;
    using Args = juce::Array<juce::var>;

    auto options = Options {};

   #if JUCE_WINDOWS && JUCE_USE_WIN_WEBVIEW2
    // A separate profile folder from the standalone app keeps WebView2 environment options from
    // colliding when both run at once.
    options = options.withBackend(Options::Backend::webview2)
                  .withWinWebView2Options(
                      Options::WinWebView2 {}
                          .withUserDataFolder(juce::File::getSpecialLocation(juce::File::tempDirectory)
                                                  .getChildFile("ChoralimWebView2Plugin"))
                          .withBackgroundColour(juce::Colours::black)
                          .withStatusBarDisabled()
                          .withBuiltInErrorPageDisabled());
   #endif

    options = options.withNativeIntegrationEnabled()
                  .withKeepPageLoadedWhenBrowserIsHidden()
                  .withResourceProvider(insertResource)
                  .withEventListener("insertCommand", [this](juce::var event) { insertCommand(event.toString()); })
                  .withUserScript(R"JS(
                    document.addEventListener("DOMContentLoaded", () => {
                      const nav = document.querySelector(".workspace-nav");
                      if (!nav) return;
                      const back = document.createElement("a");
                      back.href = "../insert.html";
                      back.textContent = "Back to insert";
                      back.className = "ws-tab";
                      nav.prepend(back);
                      for (const key of ["record", "tablature"])
                        document.getElementById("tab-" + key).style.display = "none";
                      window.addEventListener("keydown", event => {
                        if ((event.metaKey || event.ctrlKey) && ["3", "4"].includes(event.key)) {
                          event.preventDefault();
                          event.stopImmediatePropagation();
                          back.click();
                        }
                      }, true);
                    });
                  )JS")
                  .withNativeFunction("setTheme",
                                      [this](const Args& args, Completion completion) {
                                          if (args.size() > 0)
                                              pluginProcessor_.setTheme(args[0].toString());
                                          completion(pluginProcessor_.getTheme());
                                      })
                  .withNativeFunction("setInputTrimDb",
                                      [this](const Args& args, Completion completion) {
                                          if (args.size() > 0) {
                                              if (const auto db = numberFromVar(args[0]))
                                                  pluginProcessor_.setInputTrimDb(static_cast<float>(*db));
                                          }
                                          completion(static_cast<double>(pluginProcessor_.getInputTrimDb()));
                                      })
                  .withNativeFunction("setDcFilterEnabled",
                                      [this](const Args& args, Completion completion) {
                                          if (args.size() > 0) {
                                              if (const auto enabled = boolFromVar(args[0]))
                                                  pluginProcessor_.setDcFilterEnabled(*enabled);
                                          }
                                          completion(pluginProcessor_.isDcFilterEnabled());
                                      })
                  .withNativeFunction("setMonitorEnabled",
                                      [](const Args&, Completion completion) {
                                          // DAW host owns monitoring on the track; Tap B is always passthrough.
                                          completion(false);
                                      })
                  .withNativeFunction("clearClip",
                                      [this](const Args&, Completion completion) {
                                          pluginProcessor_.clearClipFlag();
                                          completion(true);
                                      })
                  .withNativeFunction("getInitialState",
                                      [this](const Args&, Completion completion) {
                                          completion(createStatePayload());
                                      })
                  .withNativeFunction("getAudioDevices",
                                      [this](const Args&, Completion completion) {
                                          completion(createAudioDevicesPayload());
                                      })
                  .withNativeFunction("setAudioConfig",
                                      [this](const Args& args, Completion completion) {
                                          // The DAW owns device, rate and block size; only the input
                                          // channel feeding Tap A is selectable here.
                                          if (args.size() > 0) {
                                              if (const auto* obj = args[0].getDynamicObject()) {
                                                  const auto ch = numberFromVar(choralim::shell::firstProperty(
                                                      *obj, { "inputChannelIndex", "inputChannel" }));
                                                  if (ch.has_value())
                                                      pluginProcessor_.setTapAInputChannel(
                                                          static_cast<int>(std::lround(*ch)));
                                              }
                                          }
                                          emitStateIfVisible();
                                          juce::DynamicObject::Ptr res { new juce::DynamicObject() };
                                          res->setProperty("ok", true);
                                          res->setProperty("error", juce::String {});
                                          res->setProperty("managedByHost", true);
                                          res->setProperty("state", createStatePayload());
                                          completion(juce::var { res.get() });
                                      });

    options = calibrationBridge_->addNativeFunctions(std::move(options));

    webView_ = std::make_unique<StudioWebView>(options, [this](bool setup) {
        pageLoaded_ = true;
        displayedTab_.clear();
        if (setupVisible_ != setup) {
            setupVisible_ = setup;
            if (setup)
                pluginProcessor_.finishTake();
            pluginProcessor_.setCalibrationListening(setup && isShowing());
            setResizeLimits(setup ? 1280 : 660, setup ? 760 : 480, kMaxWidth, kMaxHeight);
            setSize(setup ? 1280 : kDefaultWidth, setup ? 760 : kDefaultHeight);
        }
        revealWebView();
    });
    addAndMakeVisible(*webView_);
    webView_->goToURL(juce::WebBrowserComponent::getResourceProviderRoot() + "insert.html");
#endif

    setResizable(true, true);
    setResizeLimits(660, 480, kMaxWidth, kMaxHeight);
    setSize(kDefaultWidth, kDefaultHeight);
    startTimerHz(kTelemetryHz);
}

ChoralimPluginEditor::~ChoralimPluginEditor()
{
    stopTimer();
    if (pluginProcessor_.getTake().phase == PluginTake::Phase::armed)
        pluginProcessor_.finishTake();
    pluginProcessor_.setCalibrationListening(false);
    // The native-function lambdas capture `this`; destroy the browser first.
    webView_.reset();
}

//==============================================================================================
void ChoralimPluginEditor::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colours::black);

#if !JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE
    g.setColour(juce::Colour { 0xfff3f1ee });
    g.setFont(juce::Font { juce::FontOptions { 15.0f } });
    g.drawFittedText("This build has no embedded WebView backend. Reconfigure with "
                     "CHORALIM_ENABLE_WEBVIEW2=ON to load the Choralim studio interface.",
                     getLocalBounds().reduced(48),
                     juce::Justification::centred,
                     3);
#endif
}

void ChoralimPluginEditor::resized()
{
    if (webView_ != nullptr)
        webView_->setBounds(webViewRevealed_ ? getLocalBounds() : juce::Rectangle<int> {});
}

void ChoralimPluginEditor::revealWebView()
{
    if (webViewRevealed_)
        return;

    webViewRevealed_ = true;
    resized();
}

void ChoralimPluginEditor::emitStateIfVisible()
{
    if (webView_ != nullptr && pageLoaded_ && webView_->isShowing())
        webView_->emitEventIfBrowserIsVisible("state", createStatePayload());
}

void ChoralimPluginEditor::insertCommand(const juce::String& command)
{
    if (setupVisible_)
        return;
    commandError_.clear();
    bool copied = false;
    if (command == "arm" || command == "armManual") {
        if (!pluginProcessor_.armTake(command == "arm"))
            commandError_ = "Cannot arm. Finish calibration and check the DAW input, then try again.";
    } else if (command == "finish") {
        pluginProcessor_.finishTake();
    } else if (command == "clear") {
        pluginProcessor_.clearTake();
    } else if (command == "copy") {
        const auto tab = pluginProcessor_.getTake().tab;
        if (tab.isNotEmpty()) {
            juce::SystemClipboard::copyTextToClipboard(tab);
            copied = true;
        }
    } else if (command == "left" || command == "right") {
        pluginProcessor_.setTapAInputChannel(command == "left" ? 0 : 1);
    }
    emitInsertState(copied);
}

void ChoralimPluginEditor::emitInsertState(bool copied)
{
    if (webView_ == nullptr || !webView_->isShowing())
        return;
    const auto state = pluginProcessor_.getTake();
    const auto host = pluginProcessor_.getLastHostTransport();
    const bool offline = pluginProcessor_.isNonRealtime();
    const auto inputs = pluginProcessor_.getTotalNumInputChannels();
    const auto idle = state.phase == PluginTake::Phase::idle;
    const auto channel = idle ? pluginProcessor_.getTapAInputChannel() : state.channel;
    const auto rate = state.sampleRate;
    const auto profile = pluginProcessor_.getCalibrationSession().getSnapshot().profile;
    constexpr const char* phases[] = {"idle", "armed", "recording", "transcribing", "ready", "error"};
    juce::DynamicObject::Ptr obj {new juce::DynamicObject()};
    obj->setProperty("phase", phases[static_cast<int>(state.phase)]);
    obj->setProperty("transport", offline ? "Offline" : host.bypassed ? "Bypassed" :
                     !host.known ? "Transport unavailable" : host.isRecording ? "DAW recording" :
                     host.isPlaying ? "DAW playback" : "DAW stopped");
    obj->setProperty("theme", pluginProcessor_.getTheme());
    obj->setProperty("tuning", idle ? juce::String(profile.instrument.tuningPresetId) : state.tuning);
    obj->setProperty("calibrated", idle ? profile.isFullyCalibrated() : state.calibrated);
    obj->setProperty("samples", static_cast<juce::int64>(state.samples));
    obj->setProperty("rate", rate);
    obj->setProperty("inputs", inputs);
    obj->setProperty("channel", channel);
    obj->setProperty("available", state.armable && !offline && !host.bypassed && channel < inputs);
    obj->setProperty("requireTrack", pluginProcessor_.requiresTrack());
    obj->setProperty("maxSeconds", PluginTake::maxSeconds);
    obj->setProperty("notes", state.notes);
    obj->setProperty("limit", state.limit);
    obj->setProperty("copied", copied);
    obj->setProperty("error", state.error.isEmpty() ? commandError_ : state.error);
    if (displayedTab_ != state.tab) {
        displayedTab_ = state.tab;
        obj->setProperty("tab", displayedTab_);
    }
    webView_->emitEventIfBrowserIsVisible("insertState", juce::var{obj.get()});
}

void ChoralimPluginEditor::timerCallback()
{
    ++timerTicks_;

    if (!webViewRevealed_ && timerTicks_ >= kWebViewRevealFallbackTicks)
        revealWebView();

    if (setupVisible_)
        pluginProcessor_.setCalibrationListening(isShowing());
    if (webView_ != nullptr && pageLoaded_ && webView_->isShowing()) {
        if (!setupVisible_) {
            if (timerTicks_ % kTelemetryWorkerDivider == 0)
                emitInsertState();
            return;
        }
        const auto rev = pluginProcessor_.getStateRevision();
        if (rev != lastStateRevision_) {
            lastStateRevision_ = rev;
            emitStateIfVisible();
        }
        webView_->emitEventIfBrowserIsVisible("telemetry", createTelemetryPayload());

        if (timerTicks_ % kCalibrationEmitDivider == 0) {
            webView_->emitEventIfBrowserIsVisible("calibration", calibrationBridge_->createEventPayload());

            if (calibrationBridge_->consumeSummaryChange())
                webView_->emitEventIfBrowserIsVisible("state", createStatePayload());
        }
    }
}

//==============================================================================================
juce::var ChoralimPluginEditor::createAudioDevicesPayload() const
{
    const double sampleRate = pluginProcessor_.getSampleRate();
    const int blockSize = pluginProcessor_.getBlockSize();
    const juce::String hostDesc { juce::PluginHostType().getHostDescription() };
    const juce::String wrapperDesc {
        juce::AudioProcessor::getWrapperTypeDescription(pluginProcessor_.wrapperType)
    };

    juce::Array<juce::var> deviceTypes;
    deviceTypes.add(wrapperDesc);

    juce::Array<juce::var> devices;
    devices.add(hostDesc);

    juce::Array<juce::var> inputChannels;
    const int numInputs = std::max(1, pluginProcessor_.getTotalNumInputChannels());
    for (int ch = 0; ch < numInputs; ++ch)
        inputChannels.add("DAW Input " + juce::String(ch + 1));
    const int tapChannel = std::clamp(pluginProcessor_.getTapAInputChannel(), 0, numInputs - 1);

    juce::Array<juce::var> sampleRates;
    if (sampleRate > 0.0)
        sampleRates.add(sampleRate);

    juce::Array<juce::var> bufferSizes;
    if (blockSize > 0)
        bufferSizes.add(blockSize);

    juce::DynamicObject::Ptr obj { new juce::DynamicObject() };
    obj->setProperty("deviceTypes", deviceTypes);
    obj->setProperty("currentDeviceType", wrapperDesc);
    obj->setProperty("inputDevices", devices);
    obj->setProperty("outputDevices", devices);
    obj->setProperty("currentInputDevice", hostDesc);
    obj->setProperty("currentOutputDevice", hostDesc);
    obj->setProperty("inputChannels", inputChannels);
    obj->setProperty("currentInputChannel", tapChannel);
    obj->setProperty("inputChannelActive", true);
    obj->setProperty("managedByHost", true);
    obj->setProperty("queriedDeviceType", wrapperDesc);
    obj->setProperty("sampleRates", sampleRates);
    obj->setProperty("currentSampleRate", sampleRate);
    obj->setProperty("bufferSizes", bufferSizes);
    obj->setProperty("currentBufferSize", blockSize);
    obj->setProperty("mode", kMode);
    return juce::var { obj.get() };
}

juce::var ChoralimPluginEditor::createStatePayload() const
{
    const double sampleRate = pluginProcessor_.getSampleRate();
    const int blockSize = pluginProcessor_.getBlockSize();
    const auto calSnapshot = pluginProcessor_.getCalibrationSession().getSnapshot();
    const bool calibrated = calSnapshot.profile.isFullyCalibrated();
    const auto profileName = choralim::shell::toJuceString(calSnapshot.profile.instrument.name);
    const int numInputs = std::max(1, pluginProcessor_.getTotalNumInputChannels());
    const int tapChannel = std::clamp(pluginProcessor_.getTapAInputChannel(), 0, numInputs - 1);

    juce::DynamicObject::Ptr state { new juce::DynamicObject() };
    state->setProperty("theme", pluginProcessor_.getTheme());
    state->setProperty("inputTrimDb", static_cast<double>(pluginProcessor_.getInputTrimDb()));
    state->setProperty("dcFilterEnabled", pluginProcessor_.isDcFilterEnabled());
    state->setProperty("monitorEnabled", false);
    state->setProperty("deviceName", juce::String { juce::PluginHostType().getHostDescription() });
    state->setProperty("deviceType", juce::String { juce::AudioProcessor::getWrapperTypeDescription(
                                         pluginProcessor_.wrapperType) });
    state->setProperty("deviceOpen", sampleRate > 0.0);
    state->setProperty("inputChannelIndex", tapChannel);
    state->setProperty("inputChannelName", "DAW Input " + juce::String(tapChannel + 1));
    state->setProperty("channelLabel", "DAW IN " + juce::String(tapChannel + 1));
    state->setProperty("inputChannelActive", true);
    state->setProperty("numInputChannels", numInputs);
    state->setProperty("sampleRate", sampleRate);
    state->setProperty("bufferSize", blockSize);
    state->setProperty("latencyMs", 0.0); // latency added by Choralim on the DAW track
    state->setProperty("audioError", juce::String {});
    state->setProperty("activeProfileName", profileName);
    state->setProperty("calibrated", calibrated);
    state->setProperty("activeProfileId", pluginProcessor_.getActiveProfileId());
    state->setProperty("version", juce::String { choralim::core::kVersionString });
    state->setProperty("mode", kMode);
    return juce::var { state.get() };
}

juce::var ChoralimPluginEditor::createTelemetryPayload() const
{
    const auto snapshot = pluginProcessor_.getTelemetrySnapshot();
    const double sampleRate = pluginProcessor_.getSampleRate();

    auto* telemetry = new juce::DynamicObject();
    telemetry->setProperty("peakDb", static_cast<double>(snapshot.inputPeakDb));
    telemetry->setProperty("rmsDb", static_cast<double>(snapshot.inputRmsDb));
    telemetry->setProperty("clipped", snapshot.clipped);
    telemetry->setProperty("sampleRate", sampleRate);
    telemetry->setProperty("bufferSize", pluginProcessor_.getBlockSize());
    telemetry->setProperty("latencyMs", 0.0);
    telemetry->setProperty("tapADropped", static_cast<juce::int64>(snapshot.tapADroppedSamples));
    telemetry->setProperty("dcFilterEnabled", pluginProcessor_.isDcFilterEnabled());
    telemetry->setProperty("inputTrimDb", static_cast<double>(pluginProcessor_.getInputTrimDb()));
    telemetry->setProperty("monitorEnabled", false);
    telemetry->setProperty("deviceOpen", sampleRate > 0.0);
    telemetry->setProperty("inputChannelActive", true);
    if (timerTicks_ % kTelemetryWorkerDivider == 0) {
        const auto transport = pluginProcessor_.getLastHostTransport();
        telemetry->setProperty("tapAConsumedSamples", static_cast<juce::int64>(pluginProcessor_.getTapAConsumedSamples()));
        telemetry->setProperty("analysisWorkerRunning", pluginProcessor_.isAnalysisWorkerRunning());
        telemetry->setProperty("hostBpm", transport.bpm);
        telemetry->setProperty("hostIsPlaying", transport.isPlaying);
        telemetry->setProperty("hostIsRecording", transport.isRecording);
    }
    telemetry->setProperty("mode", kMode);
    return juce::var { telemetry };
}
