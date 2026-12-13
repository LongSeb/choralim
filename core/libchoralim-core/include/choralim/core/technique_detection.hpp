// SPDX-License-Identifier: Apache-2.0
//
// Offline, conservative guitar articulation detector for monophonic same-string
// legato transitions (hammer-ons, pull-offs, and slides).
//
// Pure C++20, zero JUCE headers. Allocates; never call on an audio callback.
#pragma once

#include <choralim/core/transcription_types.hpp>

#include <span>
#include <string>
#include <vector>

namespace choralim::core {

/// Offline only. Allocates; never call on an audio callback thread.
///
/// Analyzes mono 48 kHz dry audio (`mono48k`, at `kAnalysisRate` Hz) alongside
/// solved fretboard notes (`notes`) and returns one technique marker per input
/// note in the exact same order and count:
///   ""   - default / picked / polyphonic / ambiguous / abstained
///   "h"  - ascending hammer-on (marked on the source note)
///   "p"  - descending pull-off (marked on the source note)
///   "/"  - ascending slide (marked on the source note)
///   "\\" - descending slide (marked on the source note)
///
/// Conservative by design: targets clean monophonic, same-string legato
/// transitions (especially slides with sustained continuous intervening pitch)
/// and abstains whenever polyphony, a re-picked attack, silence/muting, or
/// ambiguous acoustic evidence is present.
[[nodiscard]] std::vector<std::string> detectTechniques(
    std::span<const float> mono48k,
    std::span<const TranscribedNote> notes);

} // namespace choralim::core
