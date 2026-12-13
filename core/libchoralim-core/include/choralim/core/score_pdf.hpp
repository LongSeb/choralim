// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "choralim/core/tab_document.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace choralim::core {

// Snapshot of the edited positions and recording-time tuning, highest string
// first. Rendering and quantisation never touch take or MIDI timing.
struct PrintedScore {
    std::vector<int> openMidi;
    std::vector<TabNote> notes;
    std::string title = "Untitled";
    std::string artist;
    int bpm = 120;
    int beatsPerBar = 4;
    bool showStaff = true;

    // Optional grayscale header raster for scripts requiring platform font
    // shaping. It covers the first 523 x 56 points above the tuning line.
    std::vector<std::uint8_t> heading;
    bool keepLeadIn = false; // Align the downbeat to recording time zero.
    static constexpr int headingWidth = 2092;
    static constexpr int headingHeight = 224;
    static constexpr int minBpm = 20;
    static constexpr int maxBpm = 400;

    // Offline only. Renders optional staff, TAB frets, rhythmic stems/beams,
    // and TabNote::technique annotations ("h", "p", "/", "\\", "b", "~", "PM",
    // "x"). Throws on invalid tuning, tempo (minBpm..maxBpm), meter (3 or 4
    // beats/bar), or empty notes.
    std::vector<std::uint8_t> pdf() const;
};

} // namespace choralim::core
