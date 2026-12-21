// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "TakeSession.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace choralim::app {

// Owns the native file chooser and opt-in camera. The browser may read only a
// selected movie or the active take's movie, never a path supplied by script.
class StudioMedia final {
public:
    explicit StudioMedia(TakeSession&);
    ~StudioMedia();
    using Completion = std::function<void(juce::var)>;
    static juce::var capabilities();
    bool busy() const;
    void command(const juce::var&, const core::CalibrationSnapshot&, double sampleRate, Completion);
    juce::var takeCommand(const juce::var&, const core::CalibrationSnapshot&, double inputRate, bool output);
    void tick();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace choralim::app
