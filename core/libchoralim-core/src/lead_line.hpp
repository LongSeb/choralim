// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <choralim/core/transcription.hpp>

namespace choralim::core::detail {
std::vector<NoteObservation> detectLeadLine(std::span<const float>, std::span<const FeatureFrame>, const GuitarProfile&,
                                            std::span<const FretHint> hints);
}
