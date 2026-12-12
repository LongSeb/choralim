// SPDX-License-Identifier: GPL-3.0-or-later
//
// MainComponent — hosts the ChoralimWebUI bundle in a JUCE 8 WebBrowserComponent, exposes the
// typed native bridge (setTheme, setInputTrimDb, setDcFilterEnabled, setMonitorEnabled,
// clearClip, getInitialState) and streams 60 Hz "telemetry" events to the page.
#pragma once

#include "AudioEngine.h"

#include <juce_gui_extra/juce_gui_extra.h>

#include <memory>

namespace choralim::app {

class MainComponent final : public juce::Component,
                            private juce::Timer,
                            private juce::ChangeListener {
public:
    MainComponent();
    ~MainComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    class StudioWebView;

    void timerCallback() override;
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    [[nodiscard]] juce::var createStatePayload() const;
    [[nodiscard]] juce::var createTelemetryPayload() const;

    void refreshDeviceStatus();
    void revealWebView();
    void saveSettings();

    std::unique_ptr<juce::PropertiesFile> settings_;
    AudioEngine engine_;
    DeviceStatus deviceStatus_;
    juce::String theme_;
    juce::String audioError_;

    std::unique_ptr<StudioWebView> webView_;
    bool pageLoaded_ = false;
    bool webViewRevealed_ = false;
    int timerTicks_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};

} // namespace choralim::app
