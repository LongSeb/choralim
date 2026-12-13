// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <choralim/core/transcription_types.hpp>
#include <span>
#include <vector>

namespace choralim::core::detail {

// Internal reconciliation for calibrated profiles. The measured line is
// replaced only if the aligned plucks pass the independent-attack checks.
bool recoverCalibratedLine(std::span<const FeatureFrame> frames,
                           std::vector<NoteObservation>& measured,
                           std::span<const NoteObservation> predictions);

} // namespace choralim::core::detail
