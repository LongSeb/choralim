// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "choralim/core/guitar_profile.hpp"
#include "choralim/core/transcription_types.hpp"

#include <span>
#include <vector>

namespace choralim::core {

/// Worker-thread analysis of finite mono 48 kHz audio. Produces a frame at
/// each hop starting at sample zero. The 288 VQT centers begin at E1 with
/// 36 bins per octave. Causal mode uses trailing windows and past-only HPSS.
std::vector<FeatureFrame> analyzeGuitar(std::span<const float> mono48k, bool causal = false);

/// DSP fallback for takes without a trained model. Returns onset-sorted events.
/// The caller can clamp the final offset to the exact recording duration.
std::vector<NoteObservation> detectGuitarNotes(std::span<const FeatureFrame> frames,
                                               const GuitarProfile& profile);

/// Measures acoustic evidence for onset-sorted notes from either detector.
/// Only partials that can be distinguished from overlapping notes enter the fit.
void measureNotePartials(std::span<const FeatureFrame> frames, std::span<NoteObservation> notes);

} // namespace choralim::core
