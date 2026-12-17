// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <choralim/core/transcription_types.hpp>
#include <cstddef>
#include <span>
#include <vector>

namespace choralim::core::detail {

inline constexpr std::size_t kStandardPitches = 49;
inline constexpr std::size_t kStandardChannels = 8;

// Stitched compact model output, one [49, 8] score matrix per three frames.
std::vector<NoteObservation> decodeStandardScores(std::span<const FeatureFrame> frames,
                                                   std::span<const float> scores);

} // namespace choralim::core::detail
