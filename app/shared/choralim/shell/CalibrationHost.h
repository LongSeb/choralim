// SPDX-License-Identifier: GPL-3.0-or-later
//
// CalibrationHost — the interface CalibrationBridge talks to. Implemented by the object that owns
// the CalibrationSession and its persisted settings: choralim::app::MainComponent (settings file)
// and ChoralimPluginProcessor (DAW project state). Kept free of GUI headers so processor headers
// can implement it without pulling in juce_gui_extra.
#pragma once

#include <choralim/core/calibration_session.hpp>

#include <juce_core/juce_core.h>

namespace choralim::shell {

/// Calibration settings that live outside core::CalibrationSnapshot and are persisted by the host.
struct CalibrationOptions {
    bool enableFret12Pass = false;
    int plucksPerString = 2; // [1, 3]
};

class CalibrationHost {
public:
    virtual ~CalibrationHost() = default;

    virtual core::CalibrationSession& calibrationSession() = 0;
    virtual bool canStartCalibration() const { return true; }

    /// Id of the saved profile currently loaded into the session ("" = unsaved session).
    virtual juce::String getActiveProfileId() const = 0;
    virtual void setActiveProfileId(const juce::String& profileId) = 0;

    virtual CalibrationOptions getCalibrationOptions() const = 0;
    virtual void setCalibrationOptions(const CalibrationOptions& options) = 0;
};

} // namespace choralim::shell
