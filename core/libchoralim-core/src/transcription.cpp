// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/transcription.hpp>
#include <choralim/core/calibration_analyzer.hpp>
#include <choralim/core/fretboard_solver.hpp>
#include <choralim/core/pitch_tracker.hpp>
#include <choralim/core/transcription_dsp.hpp>
#include <choralim/core/transcription_model.hpp>

#include <algorithm>
#include <array>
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

// Compare the new harmonic energy with the sound already in the room.
// An earlier open string can be louder than the next pluck for seconds.
struct AttackSpectrum {
    // Indexed by harmonic number. The fundamental is partial 1.
    std::array<double, 11> rise{};
    double prior = 0;
    double strength = 0;
    int harmonics = 0;
    int sustainedPartials = 0;
};

AttackSpectrum attackSpectrum(std::span<const FeatureFrame> frames, double time, double pitch)
{
    const auto average = [&](double start, double end, int h) {
        const auto index = [&](double t) {
            return std::min(frames.size(), static_cast<std::size_t>(
                std::round(std::max(0.0, t) * kAnalysisRate / kAnalysisHop)));
        };
        const auto first = index(start), last = index(end);
        const double hz = pitch * h;
        const double bandwidth = hz * (0.013 + 0.00012 * h * h);
        double sum = 0;
        for (auto i = first; i < last; ++i) {
            const auto& peaks = frames[i].peaks;
            auto it = std::lower_bound(peaks.begin(), peaks.end(), hz - bandwidth,
                [](const auto& peak, double lo) { return peak.hz < lo; });
            double peak = 0;
            for (; it != peaks.end() && it->hz <= hz + bandwidth; ++it)
                peak = std::max(peak, it->magnitude);
            sum += peak;
        }
        return last > first ? sum / static_cast<double>(last - first) : 0.0;
    };
    AttackSpectrum attack;
    double fundamental = 0;
    for (int h = 1; h <= 10; ++h) {
        const double before = average(time - 0.105, time - 0.030, h);
        const double after = average(time + 0.030, time + 0.125, h);
        if (h == 1) {
            attack.prior = before;
            fundamental = after;
        } else if (h <= 6 && fundamental > 0 && after > 0.08 * fundamental) {
            ++attack.sustainedPartials;
        }
        const double rise = std::max(0.0, after - before);
        attack.rise[h] = rise;
        attack.strength += rise * rise;
    }
    attack.strength = std::sqrt(attack.strength);
    for (int h = 2; h <= 9; ++h)
        if (attack.rise[h] > 0.06 * attack.strength)
            ++attack.harmonics;
    return attack;
}

// Count only partials that the stronger voice could not itself have
// supplied. A fifth, for example, shares every third partial of the bass.
int independentHarmonics(const AttackSpectrum& attack, double ratio, double competingLevel)
{
    int independent = 0;
    for (int h = 2; h <= 9; ++h) {
        const double multiple = h * ratio;
        if (attack.rise[h] > std::max(0.06 * attack.strength, 0.025 * competingLevel) &&
            std::abs(multiple - std::round(multiple)) > 0.025 * multiple)
            ++independent;
    }
    return independent;
}

bool explainedByAttack(const NoteObservation& note, const AttackSpectrum& attack,
                       const NoteObservation& otherNote, const AttackSpectrum& other, bool repeated)
{
    if (other.harmonics < 2 || other.strength <= attack.strength)
        return false;
    const double ratio = note.pitchHz / otherNote.pitchHz;
    if (std::abs(ratio - 1) < 0.03)
        return false; // Repeated attacks can match their predecessor's level.

    const int order = static_cast<int>(std::round(ratio));
    const bool distinctRepeat = repeated && attack.sustainedPartials >= 2 &&
                                note.velocity > 0.65 * otherNote.velocity;
    if (order >= 2 && std::abs(ratio / order - 1) < 0.015) {
        // The upper pitch must already be present at a level comparable
        // to the new bass to override the shared-partial test.
        if (distinctRepeat && attack.prior > 0.5 * other.strength)
            return false;
        if (order > 4 || std::abs(otherNote.onsetSec - note.onsetSec) >= 0.04)
            return false;
        // Two strings an octave apart reinforce the even partials.
        // Compare the upper harmonics against their neighbours.
        // A single bright string excites both sets together.
        double aligned = 0, neighbours = 0;
        for (int h = order * 2; h < 10; h += order) {
            aligned += other.rise[h];
            neighbours += 0.5 * (other.rise[h - 1] + other.rise[h + 1]);
        }
        return other.prior > 0.3 * other.strength ||
               (other.harmonics >= 5 && aligned < 1.35 * neighbours);
    }

    // A repeated pluck often restores the preceding level instead of
    // exceeding it. Retain a clear string spectrum against a new voice,
    // while still applying the overtone checks above.
    if (distinctRepeat)
        return false;

    const int independent = independentHarmonics(attack, ratio, other.strength);
    const bool ringing = attack.prior > attack.strength && attack.rise[1] < 0.1 * attack.prior;
    if (ringing && independent == 0 && attack.strength < 0.15 * other.strength)
        return true;
    // A short note following a stronger pluck can be a distinct attack,
    // even if its pitch was already present in the preceding sustain.
    if (std::abs(note.onsetSec - otherNote.onsetSec) > 0.060 &&
        (note.velocity > 0.65 * otherNote.velocity || attack.strength > 0.20 * other.strength))
        return false;
    return note.offsetSec - note.onsetSec < 0.21 && independent < 2 &&
           (attack.strength < 0.45 * other.strength ||
            (attack.rise[1] < 0.10 * other.strength && attack.strength < 0.55 * other.strength));
}

void reconcileAttacks(std::span<const FeatureFrame> frames, std::vector<NoteObservation>& notes,
                      const GuitarProfile& profile)
{
    std::vector<AttackSpectrum> attacks;
    attacks.reserve(notes.size());
    for (auto& note : notes) {
        auto attack = attackSpectrum(frames, note.onsetSec, note.pitchHz);
        // A ringing lower string can mask the attack of its octave. The
        // tracker then starts a track on partial 2 instead. Require both
        // an existing fundamental and newly excited *odd* partials that
        // cannot belong to that higher pitch.
        if (attack.prior > 0.10 * attack.strength) {
            const auto lower = attackSpectrum(frames, note.onsetSec, note.pitchHz / 2);
            int odd = 0;
            for (int h : {3, 5, 7, 9})
                if (lower.rise[h] > 0.08 * lower.strength)
                    ++odd;
            // When the two fundamentals interfere destructively, insist
            // on an extra odd partial in place of a rise in the first.
            const int requiredOdd = lower.rise[1] > 0.08 * lower.strength ? 2 : 3;
            if (lower.prior > 0.5 * lower.strength && lower.strength > attack.strength &&
                odd >= requiredOdd &&
                std::ranges::any_of(profile.strings, [&](const auto& string) {
                    const double openHz = string.calibrated ? string.f0Hz : string.targetHz;
                    const double fret = std::round(12 * std::log2(note.pitchHz / (2 * openHz)));
                    return fret >= 0 && fret <= 24;
                })) {
                note.pitchHz /= 2;
                attack = lower;
            }
        }
        attacks.push_back(attack);
    }

    std::vector<NoteObservation> kept;
    double recent = 0.0, previousTime = 0.0;
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const auto& note = notes[i];
        const auto& attack = attacks[i];
        // Decay the playing level continuously (two-second half-life).
        recent *= std::exp2((previousTime - note.onsetSec) / 2);
        previousTime = note.onsetSec;
        // A very quiet, spectrally sparse release should not re-arm the
        // detector once its original attack leaves the local peak window.
        if (note.velocity * note.velocity < 0.15 * recent &&
            (attack.harmonics < 2 || attack.rise[1] < 0.1 * attack.strength) &&
            attack.strength < 0.03 * recent)
            continue;
        // Room modes often peak slightly later than the string. Also
        // allow brief pre-attack peaks from the centred analysis window.
        auto first = i;
        while (first > 0 && note.onsetSec - notes[first - 1].onsetSec <= 0.14)
            --first;
        // A lower string can briefly hide the upper note. When the
        // lower string stops, a fading upper partial becomes visible
        // again without a fresh attack. Join the two parts of the sustain.
        NoteObservation* previous = nullptr;
        for (auto it = kept.rbegin(); it != kept.rend() && note.onsetSec - it->onsetSec < 0.65; ++it) {
            if (std::abs(it->pitchHz / note.pitchHz - 1) < 0.028) {
                previous = &*it;
                break;
            }
        }
        const double gap = previous ? note.onsetSec - previous->offsetSec : 0.0;
        const bool repeated = previous && std::abs(gap) < 0.045;
        if (previous && gap >= 0.045 && gap < 0.25 && note.velocity < 0.80 * previous->velocity &&
            attack.strength < 0.10 * attack.prior) {
            const auto start = std::lower_bound(kept.begin(), kept.end(), previous->offsetSec - 0.04,
                [](const auto& earlier, double time) { return earlier.onsetSec < time; });
            const bool masked = std::any_of(start, kept.end(), [&](const auto& bass) {
                const double ratio = note.pitchHz / bass.pitchHz;
                return bass.onsetSec < previous->offsetSec + 0.04 &&
                    std::abs(bass.offsetSec - note.onsetSec) < 0.04 &&
                    ratio > 1.9 && ratio < 4.1 && std::abs(ratio / std::round(ratio) - 1) < 0.02;
            });
            if (masked) {
                previous->offsetSec = note.offsetSec;
                continue;
            }
        }
        bool secondary = false;
        for (auto j = first; j < notes.size() && notes[j].onsetSec - note.onsetSec <= 0.09; ++j) {
            if (explainedByAttack(note, attack, notes[j], attacks[j], repeated)) {
                secondary = true;
                break;
            }
        }
        // A recovered fundamental can coincide with an existing track.
        for (auto it = kept.rbegin(); it != kept.rend() && note.onsetSec - it->onsetSec < 0.04; ++it)
            if (std::abs(it->pitchHz / note.pitchHz - 1) < 0.02)
                secondary = true;
        if (!secondary) {
            kept.push_back(note);
            recent = std::max(recent, note.velocity * note.velocity);
        }
    }
    notes = std::move(kept);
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
            const auto before = notes.size();
            std::erase_if(notes, [&](const auto& note) { return !hasStringEvidence(frames, note); });
            reconcileAttacks(frames, notes, profile);
            result.rejectedCandidates += before - notes.size();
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
            if (profile.isFullyCalibrated()) {
                // Partial fits and spectral tilt change with pick position,
                // room resonances and ringing neighbours. Keep these as
                // evidence, but require a clear match to justify a large shift.
                options.style = PlayerStyle::OpenPosition;
                options.inharmonicityWeight = 0.35;
                options.timbreWeight = 0.12;
                options.posteriorTemperature = 2.0;
            }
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
            // Resonance can outlast the finger on a fret. With no measured
            // decay model, favour a nearby re-strike over a jump up the
            // neck just to let the old pitch ring. The solver still ends
            // the earlier note before reusing the string.
            options.sustainConflictPenalty = 3.0;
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
