// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <choralim/core/transcription.hpp>
#include <atomic>
#include <vector>

namespace juce { class File; }

namespace choralim::app {

// Normalized coordinates in the displayed movie, origin at top left. The nut
// may be extrapolated outside a close-up using the visible fret spacing.
struct NeckLine {
    double x0, y0, x12, y12;
};

// macOS worker-thread operations. Both use movie presentation time, including
// any leading silence. Cancellation discards partial hints. Decode errors and
// overlong takes throw std::runtime_error instead of returning truncated data.
[[nodiscard]] std::vector<core::FretHint> trackHands(
    const juce::File&, NeckLine, const std::atomic<bool>& cancel);
[[nodiscard]] std::vector<float> decodeMovieAudio(
    const juce::File&, double targetRate, double maxSeconds);

} // namespace choralim::app
