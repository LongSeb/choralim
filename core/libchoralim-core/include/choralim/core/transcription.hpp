// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <choralim/core/guitar_profile.hpp>
#include <choralim/core/transcription_types.hpp>

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace choralim::core {

struct Transcription {
    std::string provider;
    std::vector<TranscribedNote> notes;
    /// Detector proposals excluded for insufficient evidence or an impossible voicing.
    std::size_t rejectedCandidates = 0;
};

/// Offline only. Allocates and may throw. Never call on an audio callback.
/// Input is one dry channel at kAnalysisRate Hz. An empty model path selects
/// the DSP detector. Explicit model requests propagate loading/inference errors.
/// singleString = 0 for polyphony, or a 1-based string for a monophonic line.
[[nodiscard]] Transcription transcribeGuitar(
    std::span<const float> mono48k, const GuitarProfile& profile,
    const std::filesystem::path& modelPath = {}, int singleString = 0);

} // namespace choralim::core
