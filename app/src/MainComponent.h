// SPDX-License-Identifier: GPL-3.0-or-later
//
// MainComponent — hosts the ChoralimWebUI bundle in a JUCE 8 WebBrowserComponent, exposes the
// typed native bridge (setTheme, setInputTrimDb, setDcFilterEnabled, setMonitorEnabled,
// clearClip, getInitialState, getAudioDevices, setAudioConfig + the shared calibration functions
// from choralim::shell::CalibrationBridge) and streams 60 Hz "telemetry" and 30 Hz "calibration"
// events to the page. Owns the persisted settings (Choralim.settings) and is the
// CalibrationHost for the engine's CalibrationSession.
#pragma once

#include "AudioEngine.h"
#if CHORALIM_WITH_MONITOR
#include "PluginPicker.h"
#endif
#include "TakeSession.h"
#include "StudioMedia.h"

#include <choralim/shell/CalibrationBridge.h>

#include <juce_gui_extra/juce_gui_extra.h>

#include <memory>

namespace choralim::app {

class MainComponent final : public juce::Component,
                            private juce::Timer,
                            private juce::ChangeListener,
                            private shell::CalibrationHost {
public:
    MainComponent();
    ~MainComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    bool hasUnsavedTake() const noexcept { return take_.hasUnsavedTakes(); }
    bool projectBusy() const noexcept { return projectPending_ || media_.busy(); }

private:
    class StudioWebView;

    void timerCallback() override;
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    // shell::CalibrationHost
    core::CalibrationSession& calibrationSession() override { return engine_.getCalibrationSession(); }
    bool canStartCalibration() const override;
    juce::String getActiveProfileId() const override { return activeProfileId_; }
    void setActiveProfileId(const juce::String& profileId) override;
    shell::CalibrationOptions getCalibrationOptions() const override { return calibrationOptions_; }
    void setCalibrationOptions(const shell::CalibrationOptions& options) override;

    [[nodiscard]] juce::var createStatePayload() const;
    [[nodiscard]] juce::var createTelemetryPayload() const;
    [[nodiscard]] juce::var applyAudioConfigFromVar(const juce::var& configObj);

    void refreshDeviceStatus();
    void emitStateIfVisible();
    void revealWebView();
    void saveSettings();
    using ExportCallback = std::function<void(juce::var)>;
    void tabPlugin(const juce::var& request, ExportCallback done);
    void projectFile(const juce::var& request, ExportCallback completion);
    void exportTake(const juce::var& request, ExportCallback completion);
    void finishExport(const juce::String& error, bool cancelled = false);

    std::unique_ptr<juce::PropertiesFile> settings_;
    AudioEngine engine_;
    TakeSession take_ { engine_.takeTransport() };
    StudioMedia media_{take_};
    DeviceStatus deviceStatus_;
    juce::String theme_;
    juce::String audioError_;
    juce::String activeProfileId_;
    shell::CalibrationOptions calibrationOptions_;

    // Declared before webView_: the browser's native-function lambdas reference the bridge.
    std::unique_ptr<shell::CalibrationBridge> calibrationBridge_;
    std::unique_ptr<StudioWebView> webView_;
   #if CHORALIM_WITH_MONITOR
    std::unique_ptr<PluginPicker> pluginPicker_ = std::make_unique<PluginPicker>(engine_);
   #endif
    bool choosingTabPlugin_ = false;
    std::unique_ptr<juce::FileChooser> tabChooser_;
    std::unique_ptr<juce::FileChooser> exportChooser_;
    ExportCallback exportCallback_;
    std::future<juce::Result> exportJob_;
    std::future<TakeSet> openJob_;
    juce::String projectFileName_;
    bool projectPending_ = false;
    bool savingSet_ = false;
    bool pageLoaded_ = false;
    bool webViewRevealed_ = false;
    int timerTicks_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};

} // namespace choralim::app
