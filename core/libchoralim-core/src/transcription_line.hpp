// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <choralim/core/transcription_types.hpp>
#include <span>
#include <vector>

namespace choralim::core::detail {

// Share string evidence among nearby repeats before solving standard-model
// fingerings. Notes without a model prior are left untouched.
void poolRepeatedPitchPriors(std::vector<NoteObservation>& notes);

// Internal reconciliation for calibrated profiles. The measured line is
// replaced only if the aligned plucks pass the independent-attack checks.
bool recoverCalibratedLine(std::span<const FeatureFrame> frames,
                           std::vector<NoteObservation>& measured,
                           std::span<const NoteObservation> predictions);

} // namespace choralim::core::detail
