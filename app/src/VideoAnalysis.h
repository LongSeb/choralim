// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <choralim/core/transcription.hpp>
#include <array>
#include <atomic>
#include <optional>
#include <string>
#include "HandModel.h"
#include <vector>

namespace juce { class File; }

namespace choralim::app {

// Normalized coordinates in the displayed movie, origin at top left. The nut
// may be extrapolated outside a close-up using the visible fret spacing.
struct NeckLine {
    double x0, y0, x12, y12;
    int firstFret = 0, lastFret = 12;
    std::array<HandPoint, 4> points{}; // high/low string on first, then last wire
    bool mapped = false;
    double timeSec = 0;
};

struct HandFrame {
    HandPose pose;
    core::FretHint hint;
};

struct TrackingResult {
    std::vector<core::FretHint> hints;
    std::vector<HandFrame> frames;
    std::string review;
};

[[nodiscard]] TrackingResult analyzeHands(const juce::File&, const std::optional<NeckLine>&,
    const std::atomic<bool>& cancel, int strings, bool sendFrames,
    std::vector<core::FretHint> annotations = {}, const std::vector<double>& attacks = {});

// macOS worker-thread operations. Both use movie presentation time, including
// any leading silence. Cancellation discards partial hints. Decode errors and
// overlong takes throw std::runtime_error instead of returning truncated data.
[[nodiscard]] std::vector<core::FretHint> trackHands(
    const juce::File&, NeckLine, const std::atomic<bool>& cancel);
[[nodiscard]] std::vector<float> decodeMovieAudio(
    const juce::File&, double targetRate, double maxSeconds);

} // namespace choralim::app
