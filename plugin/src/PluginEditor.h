// SPDX-License-Identifier: GPL-3.0-or-later
//
// Compact DAW insert with the shared tuner/calibration workspace available on demand.
#pragma once

#include "PluginProcessor.h"

#include <choralim/shell/CalibrationBridge.h>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>

#include <memory>

class ChoralimPluginEditor final : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit ChoralimPluginEditor(ChoralimPluginProcessor& owner);
    ~ChoralimPluginEditor() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    class StudioWebView;

    void timerCallback() override;
    void emitInsertState(bool copied = false);
    void insertCommand(const juce::String& command);
    bool setupVisible_ = false;
    juce::String displayedTab_;
    juce::String commandError_;

    [[nodiscard]] juce::var createStatePayload() const;
    [[nodiscard]] juce::var createTelemetryPayload() const;
    [[nodiscard]] juce::var createAudioDevicesPayload() const;

    void emitStateIfVisible();
    void revealWebView();

    ChoralimPluginProcessor& pluginProcessor_;
    // Declared before webView_: the browser's native-function lambdas reference the bridge.
    std::unique_ptr<choralim::shell::CalibrationBridge> calibrationBridge_;
    std::unique_ptr<StudioWebView> webView_;
    bool pageLoaded_ = false;
    bool webViewRevealed_ = false;
    int timerTicks_ = 0;
    std::uint64_t lastStateRevision_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChoralimPluginEditor)
};
