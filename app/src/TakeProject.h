// SPDX-License-Identifier: GPL-3.0-or-later
//
// TakeProject — compact, portable, versioned `.choralim` project codec.
//
// Stores a single take's rendered mono dry audio, active edited notes (tombstones
// stripped on write), guitar calibration profile, single-string mode, and meter/tempo
// in a bounded, checksummed binary container saved atomically via juce::TemporaryFile.
#pragma once

#include <choralim/core/guitar_profile.hpp>
#include <choralim/core/tab_document.hpp>
#include <choralim/core/take_limits.hpp>
#include <juce_core/juce_core.h>

#include <cstdint>
#include <map>
#include <vector>

namespace choralim::app {

struct TakeProject {
    static constexpr const char* kFileExtension = ".choralim";
    static constexpr std::uint32_t kFormatVersion = 1;
    static constexpr double kMaxDurationSeconds = core::kDefaultTakeSeconds;
    static constexpr double kMinSampleRate = 8000.0;
    static constexpr double kMaxSampleRate = 384000.0;

    std::vector<float> samples;
    double sampleRate = 0.0;
    core::GuitarProfile profile;
    int singleString = 0;
    int bpm = 120;
    int beatsPerBar = 4;
    std::vector<core::TabNote> notes;
    // Bookmarks belong to the bar grid. Temporarily shortening a take must not
    // destroy a section that will be visible again after undo.
    using Sections = std::map<int, juce::String>;
    static constexpr std::size_t kMaxSections = 64;
    Sections sections;
    static void validateSection(int bar, const juce::String& name);

    juce::Result write(const juce::File& target) const;
    static TakeProject read(const juce::File& file);
};

} // namespace choralim::app
