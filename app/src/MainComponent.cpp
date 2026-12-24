// SPDX-License-Identifier: GPL-3.0-or-later

#include "MainComponent.h"

#include <choralim/core/version.hpp>
#include <choralim/shell/ProfileStore.h>
#include <choralim/shell/VarHelpers.h>
#include <choralim/shell/WebUiResources.h>

#include <algorithm>
#include <chrono>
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
constexpr const char* kInputChannelKey = "inputChannelIndex";
constexpr const char* kActiveProfileKey = "activeProfileId";
constexpr const char* kFret12PassKey = "calibrationEnableFret12Pass";
constexpr const char* kPlucksPerStringKey = "calibrationPlucksPerString";

constexpr const char* kThemeObsidianAmber = "obsidian-amber";
constexpr const char* kThemeRoyalPurple = "royal-purple";
constexpr const char* kMode = "standalone";

constexpr int kTelemetryHz = 60;
constexpr int kCalibrationEmitDivider = 2;                     // ~30 Hz calibration updates
constexpr int kTelemetryWorkerDivider = 6;                     // ~10 Hz worker stats
constexpr int kDeviceStatusRefreshTicks = kTelemetryHz;        // ~1 s
constexpr int kWebViewRevealFallbackTicks = kTelemetryHz * 3 / 2; // ~1.5 s
constexpr int kDefaultWidth = 1440;
constexpr int kDefaultHeight = 900;

void configurePrint(core::PrintedScore& score, const juce::var& request)
{
    const auto title = request.getProperty("title", "Untitled").toString().trim().substring(0, 120);
    const auto artist = request.getProperty("artist", "").toString().trim().substring(0, 120);
    score.bpm = static_cast<int>(request.getProperty("bpm", 120));
    score.beatsPerBar = static_cast<int>(request.getProperty("beatsPerBar", 4));
    score.showStaff = static_cast<bool>(request.getProperty("showStaff", true));
    score.keepLeadIn = static_cast<bool>(request.getProperty("keepLeadIn", false));
    score.title = title.toStdString();
    score.artist = artist.toStdString();
    // Use the OS font fallback and shaping for multilingual headings.
    // The actual music and tablature always remain vector paths and text.
    if (title.length() <= 32 && artist.length() <= 56 &&
        title.getNumBytesAsUTF8() == static_cast<std::size_t>(title.length()) &&
        artist.getNumBytesAsUTF8() == static_cast<std::size_t>(artist.length()))
        return;
    constexpr int w = core::PrintedScore::headingWidth, h = core::PrintedScore::headingHeight;
    juce::Image header(juce::Image::RGB, w, h, true);
    juce::Graphics graphics(header);
    graphics.fillAll(juce::Colours::white);
    graphics.setColour(juce::Colours::black);
    graphics.setFont(juce::FontOptions(84.0f, juce::Font::bold));
    graphics.drawFittedText(title, 0, 0, w, 144, juce::Justification::centred, 2, 0.45f);
    graphics.setFont(juce::FontOptions(44.0f));
    graphics.drawFittedText(artist, 0, 146, w, 72, juce::Justification::centred, 1, 0.45f);
    score.heading.reserve(w*h);
    const juce::Image::BitmapData data(header, juce::Image::BitmapData::readOnly);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            score.heading.push_back(data.getPixelColour(x, y).getRed());
}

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

using shell::boolFromVar;
using shell::numberFromVar;

juce::var exportResponse(const juce::String& error, bool cancelled)
{
    juce::var response(new juce::DynamicObject());
    response.getDynamicObject()->setProperty("ok", error.isEmpty() && !cancelled);
    response.getDynamicObject()->setProperty("cancelled", cancelled);
    response.getDynamicObject()->setProperty("error", error);
    return response;
}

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
    engine_.setInputChannelIndex(settings_->getIntValue(kInputChannelKey, 0));

    // Calibration: options first (loadProfile keeps them), then the last active saved profile.
    calibrationOptions_.enableFret12Pass = settings_->getBoolValue(kFret12PassKey, false);
    calibrationOptions_.plucksPerString = std::clamp(settings_->getIntValue(kPlucksPerStringKey, 2), 1, 3);

    activeProfileId_ = settings_->getValue(kActiveProfileKey, {}).trim();
    std::optional<core::GuitarProfile> startupProfile;
    if (activeProfileId_.isNotEmpty()) {
        startupProfile = shell::profiles::loadProfile(activeProfileId_);
        if (!startupProfile.has_value())
            activeProfileId_.clear(); // deleted / unreadable: start an unsaved session
    }
    shell::restoreSession(engine_.getCalibrationSession(),
                          calibrationOptions_,
                          startupProfile.has_value() ? &*startupProfile : nullptr);

    calibrationBridge_ = std::make_unique<shell::CalibrationBridge>(static_cast<shell::CalibrationHost&>(*this),
                                                                     [this] { emitStateIfVisible(); });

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
                  .withResourceProvider([](const juce::String& url) { return shell::serveWebUiResource(url); })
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
                                      })
                  .withNativeFunction("projectFile",
                                      [this](const Args& args, Completion completion) {
                                          projectFile(args.isEmpty() ? juce::var{} : args[0], std::move(completion));
                                      })
                  .withNativeFunction("mediaCommand",
                                      [this](const Args& args, Completion completion) {
                                          const auto action = args.isEmpty() ? juce::String{} : args[0].getProperty("action", {}).toString();
                                          if ((projectPending_ || exportCallback_) && action != "disable" && action != "preview") {
                                              completion(exportResponse("Finish the file operation first.", false));
                                              return;
                                          }
                                          media_.command(args.isEmpty() ? juce::var{} : args[0],
                                              calibrationSession().getSnapshot(), engine_.getDeviceStatus().sampleRate,
                                              std::move(completion));
                                      })
                  .withNativeFunction("takeCommand",
                                      [this](const Args& args, Completion completion) {
                                          if (projectBusy()) {
                                              auto response = take_.state();
                                              response.getDynamicObject()->setProperty("error", "Finish the project file operation first.");
                                              completion(response);
                                              return;
                                          }
                                          if (!args.isEmpty() && args[0]["action"] == "tabPlugin") {
                                              tabPlugin(args[0], std::move(completion));
                                              return;
                                          }
                                          const auto status = engine_.getDeviceStatus();
                                          const auto* device = engine_.getDeviceManager().getCurrentAudioDevice();
                                          const bool output = status.isOpen && device != nullptr &&
                                                              !device->getActiveOutputChannels().isZero();
                                          const auto rate = status.isOpen && status.inputChannelActive
                                                          ? status.sampleRate : 0.0;
                                          completion(media_.takeCommand(args.isEmpty() ? juce::var{} : args[0],
                                              calibrationSession().getSnapshot(), rate, output));
                                      })
                 #if CHORALIM_WITH_MONITOR
                  .withNativeFunction("monitorCommand",
                                      [this](const Args& args, Completion completion) {
                                          pluginPicker_->command(args.isEmpty() ? juce::var{} : args[0],
                                                                 std::move(completion));
                                      })
                 #endif
                  .withNativeFunction("exportTake",
                                      [this](const Args& args, Completion completion) {
                                          exportTake(args.isEmpty() ? juce::var{} : args[0], std::move(completion));
                                      })
                  .withNativeFunction("getAudioDevices",
                                      [this](const Args& args, Completion completion) {
                                          const auto type = args.size() > 0 && args[0].isString()
                                                                ? args[0].toString().trim()
                                                                : juce::String {};
                                          completion(engine_.getAudioDevicesJson(type));
                                      })
                  .withNativeFunction("setAudioConfig",
                                      [this](const Args& args, Completion completion) {
                                          const juce::var configArg = args.size() > 0 ? args[0] : juce::var {};
                                          completion(applyAudioConfigFromVar(configArg));
                                      });

    options = calibrationBridge_->addNativeFunctions(std::move(options));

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
   #if CHORALIM_WITH_MONITOR
    pluginPicker_.reset();
   #endif
    exportChooser_.reset();
    exportCallback_ = {};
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
    media_.tick();
   #if CHORALIM_WITH_MONITOR
    if (timerTicks_ % kTelemetryWorkerDivider == 0)
        pluginPicker_->tick();
   #endif
    if (openJob_.valid() && openJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            take_.openSet(openJob_.get());
            finishExport({});
        } catch (const std::exception& e) {
            finishExport(juce::String::fromUTF8(e.what()));
        }
    }
    if (exportJob_.valid() && exportJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            const auto result = exportJob_.get();
            if (projectPending_ && result.wasOk()) {
                if (savingSet_)
                    take_.markSetSaved();
                else
                    take_.markProjectSaved(projectFileName_);
            }
            finishExport(result.getErrorMessage());
        } catch (const std::exception& e) {
            finishExport(juce::String::fromUTF8(e.what()));
        }
    }
    if (timerTicks_ % kCalibrationEmitDivider == 0) {
        if (take_.rendering()) {
            const auto* output = engine_.getDeviceManager().getCurrentAudioDevice();
            if (output == nullptr || output->getActiveOutputChannels().isZero() ||
                calibrationSession().getSnapshot().active)
                take_.pausePractice();
        }
        const auto event = take_.tick(webView_ != nullptr && pageLoaded_ && webView_->isShowing());
        if (!event.isVoid())
            webView_->emitEventIfBrowserIsVisible("take", event);
    }

    if (!webViewRevealed_ && timerTicks_ >= kWebViewRevealFallbackTicks)
        revealWebView();

    if (timerTicks_ % kDeviceStatusRefreshTicks == 0)
        refreshDeviceStatus();

    if (webView_ != nullptr && pageLoaded_ && webView_->isShowing()) {
        webView_->emitEventIfBrowserIsVisible("telemetry", createTelemetryPayload());

        if (timerTicks_ % kCalibrationEmitDivider == 0) {
            webView_->emitEventIfBrowserIsVisible("calibration", calibrationBridge_->createEventPayload());

            if (calibrationBridge_->consumeSummaryChange())
                webView_->emitEventIfBrowserIsVisible("state", createStatePayload());
        }
    }
}

void MainComponent::changeListenerCallback(juce::ChangeBroadcaster* /*source*/)
{
    // AudioDeviceManager broadcasts on device / sample-rate / buffer-size changes.
    refreshDeviceStatus();
    emitStateIfVisible();
}

void MainComponent::finishExport(const juce::String& error, bool cancelled)
{
    auto response = exportResponse(error, cancelled);
    if (std::exchange(projectPending_, false) && !cancelled && error.isEmpty()) {
        response.getDynamicObject()->setProperty("name", projectFileName_);
        response.getDynamicObject()->setProperty("take", take_.state());
    }
    projectFileName_.clear();
    savingSet_ = false;
    if (auto callback = std::exchange(exportCallback_, {}))
        callback(response);
}

void MainComponent::tabPlugin(const juce::var& request, ExportCallback done)
{
    const auto slot = request.getProperty("slot", {}).toString();
    const auto operation = request.getProperty("operation", {}).toString();
    const bool instrument = slot == "instrument";
    const int takeId = take_.activeId();
    auto finish = [this, instrument, takeId, done = std::move(done)](
                      std::optional<juce::File> file, juce::String error = {}) {
        try {
            if (file) {
                if (takeId != take_.activeId() || projectBusy())
                    throw std::logic_error("Choose the sound again on the active take.");
                take_.selectTabPlugin(instrument, *file);
            }
        } catch (const std::exception& e) {
            error = juce::String::fromUTF8(e.what());
        }
        auto response = take_.state();
        if (error.isNotEmpty()) response.getDynamicObject()->setProperty("error", error);
        done(response);
    };
    if (!take_.ready() || choosingTabPlugin_ || exportCallback_ ||
        (request.hasProperty("expectedTakeId") && static_cast<int>(request["expectedTakeId"]) != takeId) ||
        (!instrument && slot != "effect"))
        return finish({}, "Choose an active take and finish any open dialog first.");
    if (operation == "clear") return finish(juce::File{});
   #if CHORALIM_WITH_MONITOR
    if (!instrument && operation == "monitor") {
        const auto state = engine_.monitorPluginState();
        if (state["status"] == "active" && !static_cast<bool>(state["bypassed"])) {
            if (const auto* slots = state["slots"].getArray()) {
                for (const auto& item : *slots)
                    if (!static_cast<bool>(item["bypassed"]) && item["path"].toString().isNotEmpty())
                        return finish(juce::File(item["path"].toString()));
            }
        }
        return finish({}, "Enable a VST3 effect in Monitor first.");
    }
    if (operation != "choose") return finish({}, "Choose an instrument or effect.");
   #if JUCE_WINDOWS
    const auto root = juce::File::getSpecialLocation(juce::File::globalApplicationsDirectory)
                          .getChildFile("Common Files/VST3");
   #else
    const juce::File root("/Library/Audio/Plug-Ins/VST3");
   #endif
    // The WebView can request a picker, but cannot supply a loadable file path.
    tabChooser_ = std::make_unique<juce::FileChooser>(
        instrument ? "Choose a VST3 instrument" : "Choose a VST3 effect", root, "*.vst3", true, false);
    choosingTabPlugin_ = true;
    using Browser = juce::FileBrowserComponent;
    tabChooser_->launchAsync(Browser::openMode | Browser::canSelectFiles,
        [this, finish = std::move(finish)](const juce::FileChooser& chooser) {
            choosingTabPlugin_ = false;
            const auto file = chooser.getResult();
            if (file == juce::File{}) finish({});
            else finish(file);
        });
   #else
    finish({}, "This build does not include the VST3 host.");
   #endif
}

void MainComponent::projectFile(const juce::var& request, ExportCallback completion)
{
    const auto action = request.getProperty("action", {}).toString();
    const bool all = action == "saveAll";
    const bool save = all || action == "save";
    if (media_.busy() || exportCallback_ || (!save && action != "open")) {
        completion(exportResponse(media_.busy() || exportCallback_ ? "Finish the file operation first." : "Unknown project action.", false));
        return;
    }
    if (!save && !take_.canOpenProject()) {
        completion(exportResponse("Finish or close a take before opening another project.", false));
        return;
    }

    if (all && !take_.canSaveAll()) {
        completion(exportResponse("Choose two or more finished takes with at most 512 MiB of audio.", false));
        return;
    }
    projectPending_ = true;
    savingSet_ = all;
    exportCallback_ = std::move(completion);
    try {
        using Browser = juce::FileBrowserComponent;
        const auto folder = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
        const juce::String suffix = all ? ".choralimset" : ".choralim";
        const auto initial = save ? folder.getNonexistentChildFile(all ? "Choralim Session" : "Choralim Take", suffix)
                                  : folder;
        const auto title = all ? "Save all takes" : save ? "Save project" : "Open project";
        const juce::String filter = save ? "*" + suffix : juce::String("*.choralim;*.choralimset");
        exportChooser_ = std::make_unique<juce::FileChooser>(title, initial, filter);
        const auto mode = save ? Browser::saveMode | Browser::warnAboutOverwriting : Browser::openMode;
        exportChooser_->launchAsync(mode | Browser::canSelectFiles, [this, save, all, suffix](const juce::FileChooser& chooser) {
            try {
                auto file = chooser.getResult();
                if (file == juce::File{}) {
                    finishExport({}, true);
                    return;
                }
                if (save && file.getFileExtension().isEmpty() && !file.withFileExtension(suffix).exists())
                    file = file.withFileExtension(suffix);
                if (save && !file.hasFileExtension(suffix)) {
                    finishExport("Choose a file ending in " + suffix + ".");
                    return;
                }
                if (!save && !file.hasFileExtension(".choralim") && !file.hasFileExtension(".choralimset")) {
                    finishExport("Choose a .choralim project or a .choralimset session.");
                    return;
                }
                projectFileName_ = file.getFileName();
                if (all) {
                    exportJob_ = std::async(std::launch::async, [file, set = take_.snapshotForSet()] {
                        return set.write(file);
                    });
                } else if (save) {
                    exportJob_ = std::async(std::launch::async, [file, project = take_.snapshotForProject()] {
                        return project.write(file);
                    });
                } else {
                    openJob_ = std::async(std::launch::async, [file] { return TakeSet::read(file); });
                }
            } catch (const std::exception& e) {
                finishExport(juce::String::fromUTF8(e.what()));
            }
        });
    } catch (const std::exception& e) {
        finishExport(juce::String::fromUTF8(e.what()));
    }
}

void MainComponent::exportTake(const juce::var& request, ExportCallback completion)
{
    const auto format = request.getProperty("format", {}).toString();
    if (media_.busy() || exportCallback_) {
        completion(exportResponse("An export is already in progress.", false));
        return;
    }
    exportCallback_ = std::move(completion);
    try {
        auto snapshot = std::make_shared<TakeExport>(take_.snapshotForExport(format));
        if (snapshot->score)
            configurePrint(*snapshot->score, request);
        const juce::String suffix = format == "wav" ? ".wav" : format == "pdf" ? ".pdf" : ".mid";
        const auto name = format == "pdf" ? juce::File::createLegalFileName(
            request.getProperty("title", {}).toString()).trim().substring(0, 120) : juce::String{};
        const auto folder = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
        exportChooser_ = std::make_unique<juce::FileChooser>(
            format == "wav" ? "Save recorded audio" : format == "pdf" ? "Save score as PDF" : "Export MIDI",
            folder.getNonexistentChildFile(name.isEmpty() ? "Choralim Take" : name, suffix), "*" + suffix);
        using Browser = juce::FileBrowserComponent;
        exportChooser_->launchAsync(Browser::saveMode | Browser::canSelectFiles | Browser::warnAboutOverwriting,
            [this, suffix, snapshot](const juce::FileChooser& chooser) {
                // The native dialog may keep a copy of this callback until the next export.
                auto data = std::move(*snapshot);
                auto file = chooser.getResult();
                if (file == juce::File{}) {
                    finishExport({}, true);
                    return;
                }
                if (file.getFileExtension().isEmpty() && !file.withFileExtension(suffix).exists())
                    file = file.withFileExtension(suffix);
                if (!file.hasFileExtension(suffix)) {
                    finishExport("Choose a file ending in " + suffix + ".");
                    return;
                }
                try {
                    exportJob_ = std::async(std::launch::async, [file, payload = std::move(data)] {
                        return payload.write(file);
                    });
                } catch (const std::exception& e) {
                    finishExport(juce::String::fromUTF8(e.what()));
                }
            });
    } catch (const std::exception& e) {
        finishExport(juce::String::fromUTF8(e.what()));
    }
}

bool MainComponent::canStartCalibration() const
{
    return !take_.recording() && !take_.playing();
}

void MainComponent::setActiveProfileId(const juce::String& profileId)
{
    activeProfileId_ = profileId.trim();
    if (settings_ != nullptr) {
        settings_->setValue(kActiveProfileKey, activeProfileId_);
        settings_->saveIfNeeded();
    }
}

void MainComponent::setCalibrationOptions(const shell::CalibrationOptions& options)
{
    calibrationOptions_ = options;
    calibrationOptions_.plucksPerString = std::clamp(calibrationOptions_.plucksPerString, 1, 3);
    if (settings_ != nullptr) {
        settings_->setValue(kFret12PassKey, calibrationOptions_.enableFret12Pass);
        settings_->setValue(kPlucksPerStringKey, calibrationOptions_.plucksPerString);
    }
}

void MainComponent::emitStateIfVisible()
{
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
    settings_->setValue(kInputChannelKey, engine_.getInputChannelIndex());
    settings_->setValue(kActiveProfileKey, activeProfileId_);
    settings_->setValue(kFret12PassKey, calibrationOptions_.enableFret12Pass);
    settings_->setValue(kPlucksPerStringKey, calibrationOptions_.plucksPerString);

    if (const auto deviceState = engine_.createDeviceStateXml())
        settings_->setValue(kAudioDeviceKey, deviceState.get());

    settings_->saveIfNeeded();
}

juce::var MainComponent::applyAudioConfigFromVar(const juce::var& configObj)
{
    if (take_.recording()) {
        juce::var response(new juce::DynamicObject());
        response.getDynamicObject()->setProperty("ok", false);
        response.getDynamicObject()->setProperty("error", "Stop recording before changing devices.");
        response.getDynamicObject()->setProperty("state", createStatePayload());
        return response;
    }
    juce::String deviceType = deviceStatus_.deviceType;
    juce::String inputDevice = deviceStatus_.inputDeviceName;
    juce::String outputDevice = deviceStatus_.outputDeviceName;
    int inputChannelIndex = engine_.getInputChannelIndex();
    double sampleRate = deviceStatus_.sampleRate;
    int bufferSize = deviceStatus_.bufferSize;

    if (const auto* obj = configObj.getDynamicObject()) {
        if (obj->hasProperty("deviceType"))
            deviceType = obj->getProperty("deviceType").toString().trim();
        if (obj->hasProperty("inputDevice"))
            inputDevice = obj->getProperty("inputDevice").toString().trim();
        if (obj->hasProperty("outputDevice"))
            outputDevice = obj->getProperty("outputDevice").toString().trim();

        if (obj->hasProperty("inputChannelIndex")) {
            if (const auto ch = numberFromVar(obj->getProperty("inputChannelIndex")))
                inputChannelIndex = std::max(0, static_cast<int>(std::lround(*ch)));
        } else if (obj->hasProperty("inputChannel")) {
            if (const auto ch = numberFromVar(obj->getProperty("inputChannel")))
                inputChannelIndex = std::max(0, static_cast<int>(std::lround(*ch)));
        }

        if (obj->hasProperty("sampleRate")) {
            if (const auto sr = numberFromVar(obj->getProperty("sampleRate")))
                sampleRate = *sr;
        }

        if (obj->hasProperty("bufferSize")) {
            if (const auto bs = numberFromVar(obj->getProperty("bufferSize")))
                bufferSize = static_cast<int>(std::lround(*bs));
        }
    }

    const auto error = engine_.applyAudioConfig(deviceType,
                                                inputDevice,
                                                outputDevice,
                                                inputChannelIndex,
                                                sampleRate,
                                                bufferSize);

    if (error.isEmpty()) {
        audioError_.clear();
        if (settings_ != nullptr) {
            settings_->setValue(kInputChannelKey, engine_.getInputChannelIndex());
            if (const auto deviceState = engine_.createDeviceStateXml())
                settings_->setValue(kAudioDeviceKey, deviceState.get());
            settings_->saveIfNeeded();
        }
    } else {
        audioError_ = error;
    }

    refreshDeviceStatus();
    emitStateIfVisible();

    juce::DynamicObject::Ptr res { new juce::DynamicObject() };
    res->setProperty("ok", error.isEmpty());
    res->setProperty("error", error);
    res->setProperty("state", createStatePayload());
    return juce::var { res.get() };
}

//==============================================================================================
juce::var MainComponent::createStatePayload() const
{
    const auto calSnapshot = engine_.getCalibrationSession().getSnapshot();
    const bool calibrated = calSnapshot.profile.isFullyCalibrated();
    const auto profileName = shell::toJuceString(calSnapshot.profile.instrument.name);

    juce::String channelLabel;
    if (deviceStatus_.isOpen && deviceStatus_.inputChannelActive) {
        channelLabel = "CH " + juce::String(deviceStatus_.inputChannelIndex + 1);
        if (deviceStatus_.inputChannelName.isNotEmpty())
            channelLabel += juce::String::fromUTF8(" \xC2\xB7 ") + deviceStatus_.inputChannelName;
    }

    juce::DynamicObject::Ptr state { new juce::DynamicObject() };
    state->setProperty("theme", theme_);
    state->setProperty("inputTrimDb", static_cast<double>(engine_.getInputTrimDb()));
    state->setProperty("dcFilterEnabled", engine_.isDcFilterEnabled());
    state->setProperty("monitorEnabled", engine_.isMonitorEnabled());
    state->setProperty("deviceName", deviceStatus_.deviceName);
    state->setProperty("deviceType", deviceStatus_.deviceType);
    state->setProperty("inputDeviceName", deviceStatus_.inputDeviceName);
    state->setProperty("outputDeviceName", deviceStatus_.outputDeviceName);
    state->setProperty("inputChannelIndex", deviceStatus_.inputChannelIndex);
    state->setProperty("inputChannelName", deviceStatus_.inputChannelName);
    state->setProperty("inputChannelActive", deviceStatus_.inputChannelActive);
    state->setProperty("numInputChannels", deviceStatus_.numInputChannels);
    state->setProperty("channelLabel", channelLabel);
    state->setProperty("deviceOpen", deviceStatus_.isOpen);
    state->setProperty("sampleRate", deviceStatus_.sampleRate);
    state->setProperty("bufferSize", deviceStatus_.bufferSize);
    state->setProperty("latencyMs", deviceStatus_.latencyMs + engine_.monitorInsertDelayMs());
    state->setProperty("audioError", audioError_);
    state->setProperty("activeProfileName", profileName);
    state->setProperty("calibrated", calibrated);
    state->setProperty("activeProfileId", activeProfileId_);
    state->setProperty("version", juce::String { core::kVersionString });
    state->setProperty("mode", kMode);
    state->setProperty("media", StudioMedia::capabilities());
    state->setProperty("take", take_.state());
    return juce::var { state.get() };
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
    telemetry->setProperty("latencyMs", deviceStatus_.latencyMs + engine_.monitorInsertDelayMs());
    telemetry->setProperty("tapADropped", static_cast<juce::int64>(snapshot.tapADroppedSamples));
    telemetry->setProperty("dcFilterEnabled", engine_.isDcFilterEnabled());
    telemetry->setProperty("inputTrimDb", static_cast<double>(engine_.getInputTrimDb()));
    telemetry->setProperty("monitorEnabled", engine_.isMonitorEnabled());
    telemetry->setProperty("deviceOpen", deviceStatus_.isOpen);
    telemetry->setProperty("inputChannelActive", deviceStatus_.inputChannelActive);
    if (timerTicks_ % kTelemetryWorkerDivider == 0) {
        const auto worker = engine_.getWorkerStats();
        telemetry->setProperty("tapAConsumedSamples", static_cast<juce::int64>(worker.consumedSamples));
        telemetry->setProperty("analysisWorkerRunning", worker.running);
    }
    telemetry->setProperty("mode", kMode);
    return juce::var { telemetry };
}

} // namespace choralim::app
