// SPDX-License-Identifier: GPL-3.0-or-later

#include "PluginEditor.h"

#include <ChoralimWebUI.h>
#include <choralim/core/version.hpp>

#include <cmath>
#include <cstddef>
#include <functional>
#include <optional>
#include <utility>

namespace {

constexpr const char* kMode = "plugin";

constexpr int kTelemetryHz = 60;
constexpr int kWebViewRevealFallbackTicks = kTelemetryHz * 3 / 2; // ~1.5 s
constexpr int kDefaultWidth = 1280;
constexpr int kDefaultHeight = 760;
constexpr int kMaxWidth = 3840;
constexpr int kMaxHeight = 2160;

[[maybe_unused]] std::optional<double> numberFromVar(const juce::var& value)
{
    double number = 0.0;

    if (value.isDouble() || value.isInt() || value.isInt64())
        number = static_cast<double>(value);
    else if (value.isString() && value.toString().trim().containsOnly("+-.0123456789eE"))
        number = value.toString().getDoubleValue();
    else
        return std::nullopt;

    if (!std::isfinite(number))
        return std::nullopt;

    return number;
}

[[maybe_unused]] std::optional<bool> boolFromVar(const juce::var& value)
{
    if (value.isBool() || value.isInt() || value.isInt64() || value.isDouble())
        return static_cast<bool>(value);

    if (value.isString()) {
        const auto text = value.toString().trim();
        if (text.equalsIgnoreCase("true") || text == "1")
            return true;
        if (text.equalsIgnoreCase("false") || text == "0")
            return false;
    }

    return std::nullopt;
}

#if JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE

const char* mimeTypeForFile(const juce::String& fileName)
{
    const auto extension = fileName.fromLastOccurrenceOf(".", false, false).toLowerCase();

    if (extension == "html" || extension == "htm") return "text/html";
    if (extension == "css")                        return "text/css";
    if (extension == "js" || extension == "mjs")   return "application/javascript";
    if (extension == "json")                       return "application/json";
    if (extension == "svg")                        return "image/svg+xml";
    if (extension == "png")                        return "image/png";
    if (extension == "woff2")                      return "font/woff2";
    if (extension == "woff")                       return "font/woff";
    return "application/octet-stream";
}

/// Serves the ChoralimWebUI binary-data bundle by matching the request's basename against
/// ChoralimWebUI::originalFilenames (juce_add_binary_data stores basenames only).
std::optional<juce::WebBrowserComponent::Resource> serveWebUiResource(const juce::String& url)
{
    auto path = url.upToFirstOccurrenceOf("?", false, false).upToFirstOccurrenceOf("#", false, false);

    if (path.contains("://"))
        path = path.fromFirstOccurrenceOf("://", false, false).fromFirstOccurrenceOf("/", true, false);

    if (path.isEmpty() || path.endsWithChar('/'))
        path += "index.html";

    const auto fileName = path.fromLastOccurrenceOf("/", false, false);
    if (fileName.isEmpty())
        return std::nullopt;

    for (int index = 0; index < ChoralimWebUI::namedResourceListSize; ++index) {
        if (fileName != juce::String { ChoralimWebUI::originalFilenames[index] })
            continue;

        int size = 0;
        const char* data = ChoralimWebUI::getNamedResource(ChoralimWebUI::namedResourceList[index], size);
        if (data == nullptr || size <= 0)
            return std::nullopt;

        const auto* bytes = reinterpret_cast<const std::byte*>(data);

        juce::WebBrowserComponent::Resource resource;
        resource.data.assign(bytes, bytes + size);
        resource.mimeType = mimeTypeForFile(fileName);
        return resource;
    }

    return std::nullopt;
}

#endif // JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE

} // namespace

//==============================================================================================
class ChoralimPluginEditor::StudioWebView final : public juce::WebBrowserComponent {
public:
    StudioWebView(const Options& options, std::function<void()> onPageLoaded)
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
            onPageLoaded_();
    }

private:
    std::function<void()> onPageLoaded_;
};

//==============================================================================================
ChoralimPluginEditor::ChoralimPluginEditor(ChoralimPluginProcessor& owner)
    : juce::AudioProcessorEditor(owner),
      pluginProcessor_(owner),
      lastStateRevision_(owner.getStateRevision())
{
    setOpaque(true);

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
                  .withResourceProvider([](const juce::String& url) { return serveWebUiResource(url); })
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
                                      });

    webView_ = std::make_unique<StudioWebView>(options, [this] {
        pageLoaded_ = true;
        revealWebView();
    });
    addAndMakeVisible(*webView_);
    webView_->goToURL(juce::WebBrowserComponent::getResourceProviderRoot());
#endif

    setResizable(true, true);
    setResizeLimits(kDefaultWidth, kDefaultHeight, kMaxWidth, kMaxHeight);
    setSize(kDefaultWidth, kDefaultHeight);
    startTimerHz(kTelemetryHz);
}

ChoralimPluginEditor::~ChoralimPluginEditor()
{
    stopTimer();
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

void ChoralimPluginEditor::timerCallback()
{
    ++timerTicks_;

    if (!webViewRevealed_ && timerTicks_ >= kWebViewRevealFallbackTicks)
        revealWebView();

    if (webView_ != nullptr && pageLoaded_ && webView_->isShowing()) {
        const auto rev = pluginProcessor_.getStateRevision();
        if (rev != lastStateRevision_) {
            lastStateRevision_ = rev;
            webView_->emitEventIfBrowserIsVisible("state", createStatePayload());
        }
        webView_->emitEventIfBrowserIsVisible("telemetry", createTelemetryPayload());
    }
}

//==============================================================================================
juce::var ChoralimPluginEditor::createStatePayload() const
{
    const double sampleRate = pluginProcessor_.getSampleRate();
    const int blockSize = pluginProcessor_.getBlockSize();

    auto* state = new juce::DynamicObject();
    state->setProperty("theme", pluginProcessor_.getTheme());
    state->setProperty("inputTrimDb", static_cast<double>(pluginProcessor_.getInputTrimDb()));
    state->setProperty("dcFilterEnabled", pluginProcessor_.isDcFilterEnabled());
    state->setProperty("monitorEnabled", false);
    state->setProperty("deviceName", juce::String { juce::PluginHostType().getHostDescription() });
    state->setProperty("deviceType", juce::String { juce::AudioProcessor::getWrapperTypeDescription(
                                         pluginProcessor_.wrapperType) });
    state->setProperty("deviceOpen", sampleRate > 0.0);
    state->setProperty("sampleRate", sampleRate);
    state->setProperty("bufferSize", blockSize);
    state->setProperty("latencyMs", 0.0); // latency added by Choralim on the DAW track
    state->setProperty("audioError", juce::String {});
    state->setProperty("version", juce::String { choralim::core::kVersionString });
    state->setProperty("mode", kMode);
    return juce::var { state };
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
    telemetry->setProperty("mode", kMode);
    return juce::var { telemetry };
}
