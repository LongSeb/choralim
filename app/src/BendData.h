// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <choralim/core/transcription_types.hpp>
#include <juce_core/juce_core.h>

namespace choralim::app {

inline void addBendData(juce::DynamicObject& note, double semitones,
                        const std::shared_ptr<const core::BendTrace>& trace)
{
    note.setProperty("bendSemitones", semitones);
    if (!trace) return;
    juce::Array<juce::var> values;
    for (const auto& cents : trace->cents)
        values.add(cents ? juce::var(*cents) : juce::var{});
    note.setProperty("bendStepSec", core::BendTrace::stepSec);
    note.setProperty("bendCents", values);
}

} // namespace choralim::app
