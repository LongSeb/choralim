// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <choralim/core/guitar_profile.hpp>
#include <choralim/core/transcription_types.hpp>

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace choralim::core {

/// Runs the offline ChoralimNet-v1 ONNX model. Allocates and may throw.
/// Returns notes sorted by onset and pitch, and sets provider to the ONNX
/// Runtime execution provider that was assigned work (or the CPU provider).
/// On failure, provider is empty and the error is propagated to the caller.
///
/// All model tensors are float32, with the following names and shapes:
///   features      [1, 8, 288, T]   raw, harmonic (h=1), percussive, h=2..6
///   conditioning  [1, 64]          seven groups of five values, then zeros
///   contour       [1, T, 216]      logits at MIDI 28 + bin/3, A4=440 Hz
///   onset, frame, offset [1, T, 7, 25]  logits in string/fret order
///   velocity      [1, T, 1]        probability in [0,1]
///   articulation  [1, T, 6]        logits for pick, legato, slide, palm mute,
///                                 harmonic and dead note, in that order
///
/// Features are frame log1p magnitudes. Harmonic channels sample the harmonic
/// VQT at bin + 36*log2(h), linearly interpolated and zero outside the VQT.
/// Conditioning is in string order (highest first). Each present string uses
/// [log2(f0Hz/440), log10(max(B0, 1e-8)), open MIDI/127, pickup ratio, count/7].
/// Absent strings are all zeros. T may be static or dynamic. Static end chunks
/// are zero-padded and chunks overlap for up to four frames of context per side.
[[nodiscard]] std::vector<NoteObservation> inferGuitarNotes(
    std::span<const FeatureFrame> frames, const GuitarProfile& profile,
    const std::filesystem::path& modelPath, std::string& provider);

} // namespace choralim::core
