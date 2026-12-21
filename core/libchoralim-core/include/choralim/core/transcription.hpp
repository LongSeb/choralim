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

/// Approximate centre of the fretting hand, in fractional frets from the nut.
/// Time is relative to the start of the dry channel. Valid frets span [0, 24].
/// Frames below 0.5 confidence and contacts below 0.35 are ignored.
/// Contacts normally align within 120 ms of the attack. Lead mode may
/// align sustained notes to a stable hand position just after the attack
/// or use a broad position estimate across short gaps in tracking.
struct FretHint {
    double timeSec = 0;
    double fret = 0;
    double confidence = 0;
    FretContacts contacts{};
};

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
/// Lead mode tracks one foreground guitar across strings on an isolated stem.
/// It replaces the polyphonic detector. Both use hand hints for fingering.
/// Hints may be unordered. Missing or invalid samples leave audio in control.
[[nodiscard]] Transcription transcribeGuitar(
    std::span<const float> mono48k, const GuitarProfile& profile,
    const std::filesystem::path& modelPath = {}, int singleString = 0,
    std::span<const FretHint> hints = {}, bool leadOnly = false);

} // namespace choralim::core
