// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/transcription.hpp>
#include <choralim/core/calibration_analyzer.hpp>
#include <choralim/core/fretboard_solver.hpp>
#include <choralim/core/transcription_dsp.hpp>
#include <choralim/core/transcription_model.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace choralim::core {

Transcription transcribeGuitar(std::span<const float> mono48k, const GuitarProfile& profile,
                               const std::filesystem::path& modelPath)
{
    std::string error;
    if (!validateGuitarProfile(profile, &error))
        throw std::invalid_argument(error);
    if (mono48k.empty() || !std::all_of(mono48k.begin(), mono48k.end(),
                                      [](float x) { return std::isfinite(x); }))
        throw std::invalid_argument("Expected a non-empty recording with finite samples");

    Transcription result;
    std::vector<NoteObservation> notes;
    {
        const auto frames = analyzeGuitar(mono48k);
        if (modelPath.empty()) {
            result.provider = "dsp";
            notes = detectGuitarNotes(frames, profile);
        } else {
            notes = inferGuitarNotes(frames, profile, modelPath, result.provider);
        }

        // Frame padding must never extend playback beyond the take.
        const double duration = static_cast<double>(mono48k.size()) / kAnalysisRate;
        for (auto& note : notes) {
            note.onsetSec = std::max(0.0, note.onsetSec);
            note.offsetSec = std::min(duration, note.offsetSec);
        }
        std::erase_if(notes, [](const auto& n) { return n.offsetSec <= n.onsetSec; });
        measureNotePartials(frames, notes);
    } // Release the spectrogram before constructing the solver lattice.

    // A chord's broadband attack belongs to the mix. Only compare clean
    // attacks against the per-string measurements in a calibrated profile.
    if (profile.isFullyCalibrated()) {
        double soundingUntil = 0;
        for (std::size_t i = 0; i < notes.size(); ++i) {
            auto& note = notes[i];
            const double end = note.onsetSec + 0.015;
            if (note.onsetSec >= soundingUntil && note.offsetSec >= end &&
                (i + 1 == notes.size() || notes[i + 1].onsetSec >= end)) {
                const auto start = static_cast<std::size_t>(std::round(note.onsetSec * kAnalysisRate));
                note.attackHfRatioDb = CalibrationAnalyzer::analyzeAttackHfRatioDb(
                    mono48k.subspan(start), kAnalysisRate);
            }
            soundingUntil = std::max(soundingUntil, note.offsetSec);
        }
    }
    if (!notes.empty()) {
        // A detector can propose more simultaneous pitches than there are
        // strings. Resolve those conflicts before the strict solver sees them.
        SolverOptions options;
        if (modelPath.empty() && std::none_of(profile.strings.begin(), profile.strings.end(),
                                            [](const auto& s) { return s.calibrated; })) {
            // The default profile has identical timbre values on every string.
            // Fret-dependent corrections to those placeholders can bias a whole
            // phrase. Retain the weaker stiffness prior and favour low positions.
            options.style = PlayerStyle::OpenPosition;
            options.timbreWeight = 0;
            options.inharmonicityWeight = 0.5;
            // Without a measured profile, prefer a stable hand and repeated
            // attacks at the same position over small acoustic fluctuations.
            options.shiftWeight = 0.024;
            options.restrikeBonus = 1.0;
            // With no measured string evidence the preferred hand position
            // can dominate the posterior. Temperature scaling preserves the
            // Viterbi path while exposing plausible alternatives for review.
            // Fitted on the GuitarSet development split (tests/bench).
            options.posteriorTemperature = 4.5;
        }
        const auto playable = selectPlayableNotes(notes, profile, options);
        result.rejectedCandidates = notes.size() - playable.size();
        result.notes = solveFretboard(playable, profile, options);
    }
    return result;
}

} // namespace choralim::core
