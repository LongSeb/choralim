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
    // Optional physical positions before projection, first through last wire
    // inclusive. An empty vector uses standard equal-tempered fret spacing.
    std::vector<double> wires{};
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

// Tracking runs on a worker. Cancellation discards partial hints.
[[nodiscard]] std::vector<core::FretHint> trackHands(
    const juce::File&, NeckLine, const std::atomic<bool>& cancel);

// Side is only retained for stereo sources on request. Both planes share
// the presentation clock, including edit gaps. L = mono + side, R = mono - side.
struct DecodedAudio {
    std::vector<float> mono;
    std::vector<float> side;
};

// Offline decode only. Invalid and overlong movies throw std::runtime_error.
[[nodiscard]] DecodedAudio decodeMovieAudio(
    const juce::File&, double targetRate, double maxSeconds, bool keepSide);
[[nodiscard]] inline std::vector<float> decodeMovieAudio(
    const juce::File& file, double targetRate, double maxSeconds)
{
    return decodeMovieAudio(file, targetRate, maxSeconds, false).mono;
}

} // namespace choralim::app
