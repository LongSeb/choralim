// SPDX-License-Identifier: GPL-3.0-or-later

#include "MainComponent.h"

#include <ChoralimWebUI.h>
#include <choralim/core/version.hpp>

#include <cmath>
#include <cstddef>
#include <functional>
#include <optional>
#include <utility>

namespace choralim::app {

namespace {

// ---- Settings (Choralim.settings) ----------------------------------------------------------
constexpr const char* kThemeKey = "theme";
constexpr const char* kInputTrimKey = "inputTrimDb";
constexpr const char* kDcFilterKey = "dcFilterEnabled";
constexpr const char* kMonitorKey = "monitorEnabled";
constexpr const char* kAudioDeviceKey = "audioDeviceState";

constexpr const char* kThemeObsidianAmber = "obsidian-amber";
constexpr const char* kThemeRoyalPurple = "royal-purple";
constexpr const char* kMode = "standalone";

constexpr int kTelemetryHz = 60;
constexpr int kDeviceStatusRefreshTicks = kTelemetryHz;        // ~1 s
constexpr int kWebViewRevealFallbackTicks = kTelemetryHz * 3 / 2; // ~1.5 s
constexpr int kDefaultWidth = 1440;
constexpr int kDefaultHeight = 900;

bool isValidTheme(const juce::String& theme)
{
    return theme == kThemeObsidianAmber || theme == kThemeRoyalPurple;
}

juce::String sanitiseTheme(const juce::String& theme)
{
    return isValidTheme(theme) ? theme : juce::String { kThemeObsidianAmber };
}

std::unique_ptr<juce::PropertiesFile> createSettingsFile()
{
    juce::PropertiesFile::Options options;
    options.applicationName = "Choralim";
    options.filenameSuffix = ".settings";
    options.folderName = "Choralim";
    options.osxLibrarySubFolder = "Application Support";
    options.commonToAllUsers = false;
    options.ignoreCaseOfKeyNames = false;
    options.millisecondsBeforeSaving = 1000; // coalesce rapid knob drags into one write
    options.storageFormat = juce::PropertiesFile::storeAsXML;
    return std::make_unique<juce::PropertiesFile>(options);
}

/// Accepts JS numbers (int / double) and numeric strings; rejects NaN / Inf.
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

/// Serves the ChoralimWebUI binary-data bundle. Requests arrive as paths ("/", "/index.html",
/// "/styles/tokens.css", "/src/bridge.js"), possibly with a scheme/host prefix or a query string.
/// juce_add_binary_data records only basenames in originalFilenames, so the request's basename
/// is matched against that table and resolved through getNamedResource().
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
// StudioWebView — keeps navigation pinned to the bundled UI and reports first page load so the
// native view is only revealed once the obsidian page has painted (no white flash).
//==============================================================================================
class MainComponent::StudioWebView final : public juce::WebBrowserComponent {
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
MainComponent::MainComponent()
{
    setOpaque(true);

    settings_ = createSettingsFile();
    theme_ = sanitiseTheme(settings_->getValue(kThemeKey, kThemeObsidianAmber));
    engine_.setInputTrimDb(static_cast<float>(settings_->getDoubleValue(kInputTrimKey, 0.0)));
    engine_.setDcFilterEnabled(settings_->getBoolValue(kDcFilterKey, true));
    engine_.setMonitorEnabled(settings_->getBoolValue(kMonitorKey, false));

    const auto savedDeviceState = settings_->getXmlValue(kAudioDeviceKey);
    audioError_ = engine_.start(savedDeviceState.get());
    engine_.getDeviceManager().addChangeListener(this);
    refreshDeviceStatus();

#if JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE
    using Options = juce::WebBrowserComponent::Options;
    using Completion = juce::WebBrowserComponent::NativeFunctionCompletion;
    using Args = juce::Array<juce::var>;

    auto options = Options {};

   #if JUCE_WINDOWS && JUCE_USE_WIN_WEBVIEW2
    options = options.withBackend(Options::Backend::webview2)
                  .withWinWebView2Options(
                      Options::WinWebView2 {}
                          .withUserDataFolder(juce::File::getSpecialLocation(juce::File::tempDirectory)
                                                  .getChildFile("ChoralimWebView2"))
                          .withBackgroundColour(juce::Colours::black)
                          .withStatusBarDisabled()
                          .withBuiltInErrorPageDisabled());
   #endif

    options = options.withNativeIntegrationEnabled()
                  .withKeepPageLoadedWhenBrowserIsHidden()
                  .withResourceProvider([](const juce::String& url) { return serveWebUiResource(url); })
                  .withNativeFunction("setTheme",
                                      [this](const Args& args, Completion completion) {
                                          if (args.size() > 0 && isValidTheme(args[0].toString())) {
                                              theme_ = args[0].toString();
                                              settings_->setValue(kThemeKey, theme_);
                                          }
                                          completion(theme_);
                                      })
                  .withNativeFunction("setInputTrimDb",
                                      [this](const Args& args, Completion completion) {
                                          if (args.size() > 0) {
                                              if (const auto db = numberFromVar(args[0])) {
                                                  engine_.setInputTrimDb(static_cast<float>(*db));
                                                  settings_->setValue(kInputTrimKey,
                                                                      static_cast<double>(engine_.getInputTrimDb()));
                                              }
                                          }
                                          completion(static_cast<double>(engine_.getInputTrimDb()));
                                      })
                  .withNativeFunction("setDcFilterEnabled",
                                      [this](const Args& args, Completion completion) {
                                          if (args.size() > 0) {
                                              if (const auto enabled = boolFromVar(args[0])) {
                                                  engine_.setDcFilterEnabled(*enabled);
                                                  settings_->setValue(kDcFilterKey, engine_.isDcFilterEnabled());
                                              }
                                          }
                                          completion(engine_.isDcFilterEnabled());
                                      })
                  .withNativeFunction("setMonitorEnabled",
                                      [this](const Args& args, Completion completion) {
                                          if (args.size() > 0) {
                                              if (const auto enabled = boolFromVar(args[0])) {
                                                  engine_.setMonitorEnabled(*enabled);
                                                  settings_->setValue(kMonitorKey, engine_.isMonitorEnabled());
                                              }
                                          }
                                          completion(engine_.isMonitorEnabled());
                                      })
                  .withNativeFunction("clearClip",
                                      [this](const Args&, Completion completion) {
                                          engine_.clearClipFlag();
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

    setSize(kDefaultWidth, kDefaultHeight);
    startTimerHz(kTelemetryHz);
}

MainComponent::~MainComponent()
{
    stopTimer();
    engine_.getDeviceManager().removeChangeListener(this);
    saveSettings();

    // The native-function lambdas capture `this`; tear the browser down before anything they use.
    webView_.reset();
    engine_.stop();
}

//==============================================================================================
void MainComponent::paint(juce::Graphics& g)
{
    // Obsidian base while the WebView initialises (and behind it afterwards).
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

void MainComponent::resized()
{
    if (webView_ != nullptr) {
        // Until the first page load completes the native view stays collapsed so the platform
        // WebView's default white surface is never shown over the obsidian background.
        webView_->setBounds(webViewRevealed_ ? getLocalBounds() : juce::Rectangle<int> {});
    }
}

void MainComponent::revealWebView()
{
    if (webViewRevealed_)
        return;

    webViewRevealed_ = true;
    resized();
}

//==============================================================================================
void MainComponent::timerCallback()
{
    ++timerTicks_;

    if (!webViewRevealed_ && timerTicks_ >= kWebViewRevealFallbackTicks)
        revealWebView();

    if (timerTicks_ % kDeviceStatusRefreshTicks == 0)
        refreshDeviceStatus();

    if (webView_ != nullptr && pageLoaded_ && webView_->isShowing())
        webView_->emitEventIfBrowserIsVisible("telemetry", createTelemetryPayload());
}

void MainComponent::changeListenerCallback(juce::ChangeBroadcaster* /*source*/)
{
    // AudioDeviceManager broadcasts on device / sample-rate / buffer-size changes.
    refreshDeviceStatus();

    if (webView_ != nullptr && pageLoaded_ && webView_->isShowing())
        webView_->emitEventIfBrowserIsVisible("state", createStatePayload());
}

void MainComponent::refreshDeviceStatus()
{
    deviceStatus_ = engine_.getDeviceStatus();
    if (deviceStatus_.isOpen)
        audioError_.clear();
}

void MainComponent::saveSettings()
{
    if (settings_ == nullptr)
        return;

    settings_->setValue(kThemeKey, theme_);
    settings_->setValue(kInputTrimKey, static_cast<double>(engine_.getInputTrimDb()));
    settings_->setValue(kDcFilterKey, engine_.isDcFilterEnabled());
    settings_->setValue(kMonitorKey, engine_.isMonitorEnabled());

    if (const auto deviceState = engine_.createDeviceStateXml())
        settings_->setValue(kAudioDeviceKey, deviceState.get());

    settings_->saveIfNeeded();
}

//==============================================================================================
juce::var MainComponent::createStatePayload() const
{
    auto* state = new juce::DynamicObject();
    state->setProperty("theme", theme_);
    state->setProperty("inputTrimDb", static_cast<double>(engine_.getInputTrimDb()));
    state->setProperty("dcFilterEnabled", engine_.isDcFilterEnabled());
    state->setProperty("monitorEnabled", engine_.isMonitorEnabled());
    state->setProperty("deviceName", deviceStatus_.deviceName);
    state->setProperty("deviceType", deviceStatus_.deviceType);
    state->setProperty("deviceOpen", deviceStatus_.isOpen);
    state->setProperty("sampleRate", deviceStatus_.sampleRate);
    state->setProperty("bufferSize", deviceStatus_.bufferSize);
    state->setProperty("latencyMs", deviceStatus_.latencyMs);
    state->setProperty("audioError", audioError_);
    state->setProperty("version", juce::String { core::kVersionString });
    state->setProperty("mode", kMode);
    return juce::var { state };
}

juce::var MainComponent::createTelemetryPayload() const
{
    const auto snapshot = engine_.getTelemetrySnapshot();

    auto* telemetry = new juce::DynamicObject();
    telemetry->setProperty("peakDb", static_cast<double>(snapshot.inputPeakDb));
    telemetry->setProperty("rmsDb", static_cast<double>(snapshot.inputRmsDb));
    telemetry->setProperty("clipped", snapshot.clipped);
    telemetry->setProperty("sampleRate", deviceStatus_.sampleRate);
    telemetry->setProperty("bufferSize", deviceStatus_.bufferSize);
    telemetry->setProperty("latencyMs", deviceStatus_.latencyMs);
    telemetry->setProperty("tapADropped", static_cast<juce::int64>(snapshot.tapADroppedSamples));
    telemetry->setProperty("dcFilterEnabled", engine_.isDcFilterEnabled());
    telemetry->setProperty("inputTrimDb", static_cast<double>(engine_.getInputTrimDb()));
    telemetry->setProperty("monitorEnabled", engine_.isMonitorEnabled());
    telemetry->setProperty("deviceOpen", deviceStatus_.isOpen);
    telemetry->setProperty("mode", kMode);
    return juce::var { telemetry };
}

} // namespace choralim::app
