// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/transcription.hpp>
#include <choralim/core/calibration_analyzer.hpp>
#include <choralim/core/fretboard_solver.hpp>
#include <choralim/core/pitch_tracker.hpp>
#include <choralim/core/transcription_dsp.hpp>
#include <choralim/core/transcription_model.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace choralim::core {
namespace {

// A pick excites the guitar body and room as well as the string. A broad
// resonance wanders between neighbouring FFT peaks. A played string either
// holds a stable fundamental or has overtones that follow its pitch motion.
bool hasStringEvidence(std::span<const FeatureFrame> frames, const NoteObservation& note)
{
    // Inspect up to 240 ms. A longer window would be more likely to
    // mistake an intentional slide or bend for an unstable attack.
    const auto first = static_cast<std::size_t>(std::ceil(note.onsetSec * kAnalysisRate / kAnalysisHop));
    const auto end = std::min(frames.size(), static_cast<std::size_t>(std::ceil(
        std::min(note.offsetSec, note.onsetSec + 0.24) * kAnalysisRate / kAnalysisHop)));
    const bool sustained = note.offsetSec - note.onsetSec > 0.12;
    int observed = 0, supported = 0;
    double deviation = 0, motion = 0, last = 0;
    for (auto i = first; i < end; ++i) {
        const auto& peaks = frames[i].peaks;
        const auto find = [&](double lo, double hi) -> const SpectralPeak* {
            auto it = std::lower_bound(peaks.begin(), peaks.end(), lo,
                [](const auto& p, double hz) { return p.hz < hz; });
            return it != peaks.end() && it->hz <= hi ? &*it : nullptr;
        };
        const auto* base = find(note.pitchHz * 0.966, note.pitchHz * 1.034);
        if (!base)
            continue;
        if (last > 0)
            motion += std::abs(base->hz / last - 1.0);
        last = base->hz;
        ++observed;
        deviation += std::abs(base->hz / note.pitchHz - 1.0);
        int matches = 0;
        for (int h = 2; h <= 6; ++h) {
            const double hz = base->hz * h;
            const auto* harmonic = find(hz * 0.992, hz * (1.008 + 0.00035 * (h * h - 1)));
            if (harmonic && harmonic->magnitude > base->magnitude * 0.04)
                ++matches;
        }
        if (matches >= (sustained ? 1 : 2))
            ++supported;
    }
    // Preserve sparse observations and pure tones. On the 256-sample
    // hop, allow more motion when partials corroborate at least a third
    // of the frames. This also preserves vibrato with no fixed centre.
    const bool stable = deviation <= observed * 0.004 || motion <= observed * 0.0015;
    const bool movingString = supported * 3 >= observed && motion <= observed * 0.007;
    return observed < 3 || stable || movingString;
}

// When the player specifies one string, cross-check the detector's attack
// candidates against the periodicity of the waveform. A room mode can be
// strong in the spectrum without defining the period of the played note.
std::vector<TranscribedNote> singleStringLine(std::span<const float> samples,
                                              std::span<const NoteObservation> notes,
                                              const StringCalibrationProfile& string)
{
    const double openHz = string.calibrated ? string.f0Hz : string.targetHz;
    PitchTracker tracker(kAnalysisRate);
    std::vector<TranscribedNote> line;
    double previousScore = 0;
    for (const auto& note : notes) {
        const int fret = static_cast<int>(std::round(12 * (std::log2(note.pitchHz) - std::log2(openHz))));
        const auto length = note.pitchHz < 100 && note.offsetSec - note.onsetSec >= 0.086 ? 4096u : 2048u;
        const auto end = std::min(samples.size(), static_cast<std::size_t>(note.offsetSec * kAnalysisRate));
        const auto start = static_cast<std::size_t>(note.onsetSec * kAnalysisRate);
        int votes = 0, total = 0;
        double clarity = 0;
        // Probe at 20 ms intervals. A single unstable pick transient
        // shouldn't invalidate the rest of a sustained note.
        for (std::size_t i = start + length; i <= end && total < 9; i += kAnalysisRate / 50) {
            const auto pitch = tracker.analyzeFrame(samples.subspan(i - length, length));
            ++total;
            if (pitch.valid && std::abs(1200 * std::log2(pitch.frequencyHz / note.pitchHz)) < 50) {
                clarity += pitch.clarity;
                ++votes;
            }
        }
        if (votes == 0 || votes * 2 <= total)
            continue;
        const double score = clarity * note.velocity;
        TranscribedNote next{note, {string.stringIndex, fret, clarity / total}, {}};
        if (!line.empty()) {
            const auto& prior = line.back();
            const double gap = note.onsetSec - prior.note.offsetSec;
            const double elapsed = note.onsetSec - prior.note.onsetSec;
            // A short slide into a held note can cross the fret boundary
            // during the attack. Keep the attack time and settled pitch.
            const auto energy = [&](std::size_t from, std::size_t to) {
                double sum = 0;
                for (auto i = from; i < to; ++i)
                    sum += static_cast<double>(samples[i]) * samples[i];
                return sum;
            };
            constexpr auto attackWindow = kAnalysisRate / 100;
            const bool settling = std::abs(fret - prior.position.fret) == 1 &&
                elapsed < 0.085 && gap < 0.012 && note.offsetSec - note.onsetSec > 2 * elapsed &&
                start >= attackWindow && energy(start, start + attackWindow) <
                    4.0 * energy(start - attackWindow, start);
            if (elapsed < 0.05 || settling) {
                if (previousScore >= score)
                    continue;
                next.note.onsetSec = prior.note.onsetSec;
                line.pop_back();
            }
        }
        if (!line.empty())
            line.back().note.offsetSec = std::min(line.back().note.offsetSec, next.note.onsetSec);
        line.push_back(std::move(next));
        previousScore = score;
    }
    // Resolve competing octaves before enforcing reach. Otherwise a faint
    // subharmonic can win solely because the actual note is out of range.
    std::erase_if(line, [](const auto& n) { return n.position.fret < 0 || n.position.fret > 24; });
    return line;
}

} // namespace

Transcription transcribeGuitar(std::span<const float> mono48k, const GuitarProfile& profile,
                               const std::filesystem::path& modelPath, int singleString)
{
    std::string error;
    if (!validateGuitarProfile(profile, &error))
        throw std::invalid_argument(error);
    if (singleString < 0 || singleString > profile.instrument.stringCount)
        throw std::invalid_argument("Selected string is outside the guitar profile");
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
        if (singleString != 0) {
            result.notes = singleStringLine(mono48k, notes,
                *profile.findString(static_cast<std::uint8_t>(singleString)));
            result.rejectedCandidates = notes.size() - result.notes.size();
            return result;
        }
        if (modelPath.empty()) {
            result.rejectedCandidates += std::erase_if(notes, [&](const auto& note) {
                return !hasStringEvidence(frames, note);
            });
        }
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
        if (modelPath.empty()) {
            // Prefer a compact hand even with calibration. Measured string
            // evidence can still outweigh the cost of a deliberate shift.
            options.shiftWeight = 0.024;
            options.spanWeight = 2.0;
            options.restrikeBonus = 1.0;
        }
        if (modelPath.empty() && std::none_of(profile.strings.begin(), profile.strings.end(),
                                            [](const auto& s) { return s.calibrated; })) {
            // The default profile has identical timbre values on every string.
            // Fret-dependent corrections to those placeholders can bias a whole
            // phrase. Retain the weaker stiffness prior and favour low positions.
            options.style = PlayerStyle::OpenPosition;
            options.timbreWeight = 0;
            options.inharmonicityWeight = 0.25;
            // Without a measured profile, prefer a stable hand and repeated
            // attacks at the same position over small acoustic fluctuations.
            options.shiftWeight = 0.035;
            // With no measured string evidence the preferred hand position
            // can dominate the posterior. Temperature scaling preserves the
            // Viterbi path while exposing plausible alternatives for review.
            // Fitted on the GuitarSet development split (tests/bench).
            options.posteriorTemperature = 4.5;
        }
        const auto playable = selectPlayableNotes(notes, profile, options);
        result.rejectedCandidates += notes.size() - playable.size();
        result.notes = solveFretboard(playable, profile, options);
    }
    return result;
}

} // namespace choralim::core
