// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/transcription.hpp>
#include "lead_line.hpp"
#include "lead_cleanup.hpp"
#include "transcription_line.hpp"
#include <choralim/core/calibration_analyzer.hpp>
#include <choralim/core/fretboard_solver.hpp>
#include <choralim/core/pitch_tracker.hpp>
#include <choralim/core/transcription_dsp.hpp>
#include <choralim/core/transcription_model.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <utility>

namespace choralim::core {
namespace {

// A pick excites the guitar body and room as well as the string. A broad
// resonance wanders between neighbouring FFT peaks. A played string either
// holds a stable fundamental or has overtones that follow its pitch motion.
bool hasStringEvidence(std::span<const FeatureFrame> frames, const NoteObservation& note,
                       bool strongerAttack)
{
    // Inspect up to 240 ms. A longer window would be more likely to
    // mistake an intentional slide or bend for an unstable attack.
    const auto first = static_cast<std::size_t>(std::ceil(note.onsetSec * kAnalysisRate / kAnalysisHop));
    const auto end = std::min(frames.size(), static_cast<std::size_t>(std::ceil(
        std::min(note.offsetSec, note.onsetSec + 0.24) * kAnalysisRate / kAnalysisHop)));
    const bool sustained = note.offsetSec - note.onsetSec > 0.12;
    int observed = 0, supported = 0;
    double deviation = 0, motion = 0, last = 0;
    const bool possibleBodyMode = strongerAttack && note.pitchHz < 300 && note.offsetSec - note.onsetSec < 0.20;
    int interior = 0, aligned = 0;
    double fundamental = 0, strongest = 0;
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
        // Ignore the smeared edges of the analysis window. Check how
        // closely the upper partials follow the candidate's fundamental.
        const double time = static_cast<double>(frames[i].sample) / kAnalysisRate;
        if (possibleBodyMode && time >= note.onsetSec + 0.015 &&
            time < std::min(note.offsetSec - 0.010, note.onsetSec + 0.17)) {
            ++interior;
            fundamental += base->magnitude;
            strongest += std::max_element(peaks.begin(), peaks.end(),
                [](const auto& a, const auto& b) { return a.magnitude < b.magnitude; })->magnitude;
            for (int h = 2; h <= 10; ++h) {
                const double hz = base->hz * h;
                const auto* peak = find(hz * 0.996, hz * (1.004 + 0.00016 * (h * h - 1)));
                if (peak && peak->magnitude > 0.04 * base->magnitude)
                    ++aligned;
            }
        }
    }
    // A brief body resonance can be quite loud under a real pluck. Do
    // not suppress a lone damped note, a steady tone or a supported chord
    // voice just because its upper partials are weak.
    const bool steady = motion <= observed * 0.0015;
    if (!steady && interior >= 3 && fundamental < 0.70 * strongest && 2 * aligned < 3 * interior)
        return false;
    // Preserve sparse observations and pure tones. On the 256-sample
    // hop, allow more motion when partials corroborate at least a third
    // of the frames. This also preserves vibrato with no fixed centre.
    const bool stable = deviation <= observed * 0.004 || steady;
    const bool movingString = supported * 3 >= observed && motion <= observed * 0.007;
    return observed < 3 || stable || movingString;
}

// Compare against the original onset-sorted detections so the result does
// not depend on the order in which simultaneous voices are filtered.
void filterStringEvidence(std::span<const FeatureFrame> frames, std::vector<NoteObservation>& notes)
{
    constexpr double window = 0.04;
    std::vector<NoteObservation> kept;
    kept.reserve(notes.size());
    auto first = notes.begin();
    auto last = first;
    for (const auto& note : notes) {
        while (first != notes.end() && first->onsetSec < note.onsetSec - window)
            ++first;
        while (last != notes.end() && last->onsetSec <= note.onsetSec + window)
            ++last;
        const bool stronger = std::any_of(first, last, [&](const auto& other) {
            return other.velocity > note.velocity;
        });
        if (hasStringEvidence(frames, note, stronger))
            kept.push_back(note);
    }
    notes = std::move(kept);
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

constexpr int kReliablePartialCount = 6;

// The generic preset assumes a plain third string. A wound third has much
// lower stiffness, so its fretted notes can be mistaken for notes on the
// first two strings. Test that hypothesis across the take before trusting it.
std::optional<GuitarProfile> estimateWoundSet(std::span<const NoteObservation> notes,
                                              const GuitarProfile& profile,
                                              const SolverOptions& options)
{
    // Broad starting points from the GuitarSet development recordings, high
    // E first. There is no seventh-string evidence in that corpus.
    constexpr std::array openB{2.6e-5, 6.8e-5, 2.5e-5, 6.0e-5, 8.0e-5, 1.0e-4};
    struct Evidence {
        std::vector<double> estimates;
        int firstFret = -1;
        bool multipleFrets = false;
    };
    std::array<Evidence, openB.size()> evidence{};
    constexpr double logTolerance = 0.23; // within a factor of about 1.26
    std::size_t presetMatches = 0;
    std::size_t woundMatches = 0;
    for (const auto& note : notes) {
        if (!note.fletcherB || *note.fletcherB <= 0 || note.cleanPartials < kReliablePartialCount ||
            note.offsetSec - note.onsetSec < options.minDurationForBSec)
            continue;

        // Undo the fret scaling. A given attack can support at most one
        // string, even when a custom tuning makes two slots indistinguishable.
        std::size_t match = openB.size();
        double bestError = logTolerance;
        bool fitsPreset = false;
        double estimate = 0;
        int fret = 0;
        for (const auto& string : profile.strings) {
            const auto i = static_cast<std::size_t>(string.stringIndex - 1);
            if (i >= openB.size())
                continue;
            const double position = 12 * std::log2(note.pitchHz / string.targetHz);
            const double nearest = std::round(position);
            if (nearest < 0 || nearest > options.maxFret ||
                std::abs(position - nearest) * 100 > options.pitchToleranceCents)
                continue;
            const double b = *note.fletcherB * std::exp2(-string.fretScalingGamma * nearest / 12);
            if (string.fletcherB0 > 0 && std::abs(std::log(b / string.fletcherB0)) < logTolerance)
                fitsPreset = true;
            const double error = std::abs(std::log(b / openB[i]));
            if (error < bestError) {
                match = i;
                bestError = error;
                estimate = b;
                fret = static_cast<int>(nearest);
            }
        }
        if (fitsPreset)
            ++presetMatches;
        if (match == openB.size())
            continue;
        ++woundMatches;
        auto& e = evidence[match];
        if (e.estimates.empty())
            e.firstFret = fret;
        e.multipleFrets |= fret != e.firstFret;
        e.estimates.push_back(estimate);
    }

    // Keep the preset if it explains more notes. Require six treble matches
    // across multiple frets on the third string and at least one neighbour.
    const auto treble = evidence[0].estimates.size() + evidence[1].estimates.size()
                      + evidence[2].estimates.size();
    if (woundMatches < presetMatches || treble < 6 || !evidence[2].multipleFrets ||
        !(evidence[0].multipleFrets || evidence[1].multipleFrets))
        return std::nullopt;

    auto inferred = profile;
    for (auto& string : inferred.strings) {
        const auto i = static_cast<std::size_t>(string.stringIndex - 1);
        if (i >= openB.size())
            continue;
        string.fletcherB0 = openB[i];
        auto& e = evidence[i];
        if (e.multipleFrets) {
            // Shrink the median towards the prior to limit the influence
            // of a few imperfect fits in a short recording.
            auto& values = e.estimates;
            const auto mid = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
            std::nth_element(values.begin(), mid, values.end());
            string.fletcherB0 = (openB[i] + *mid) / 2;
        }
    }
    return inferred;
}

// On repeated isolated plucks there is no hand movement to locate the
// finger. Only promote the stiffness evidence when successive independent
// measurements agree and actually fit a playable string in this preset.
bool consistentRepeats(std::span<const NoteObservation> notes, const GuitarProfile& profile)
{
    if (notes.size() < 2 || !notes.front().fletcherB || !(*notes.front().fletcherB > 0))
        return false;
    const auto pitch = notes.front().pitchHz;
    const auto b = *notes.front().fletcherB;
    double lastEnd = 0;
    for (const auto& note : notes) {
        if (note.onsetSec < lastEnd || note.offsetSec - note.onsetSec < 0.15 ||
            note.cleanPartials < kReliablePartialCount || !note.fletcherB ||
            std::abs(*note.fletcherB / b - 1) > 0.12 || std::abs(std::log2(note.pitchHz / pitch)) > 0.025)
            return false;
        lastEnd = note.offsetSec;
    }
    for (const auto& string : profile.strings) {
        const auto fret = std::lround(12 * std::log2(pitch / string.targetHz));
        if (fret < 0 || fret > 24)
            continue;
        const auto predicted = profile.predictFletcherB(string.stringIndex, static_cast<int>(fret));
        if (std::abs(predicted / b - 1) < 0.15)
            return true;
    }
    return false;
}

constexpr double kLineToleranceSec = 0.050;

bool sameLinePitch(const NoteObservation& a, const NoteObservation& b)
{
    return std::abs(std::log2(a.pitchHz / b.pitchHz)) < 0.5 / 12.0;
}

// The training set has no measurements of the player's instrument. On a
// clear calibrated line, trust its measured partials when the model also
// heard every attack. Do not let this path erase a newly picked chord voice.
bool corroboratesLine(std::span<const FeatureFrame> frames, std::span<const NoteObservation> line,
                      std::span<const NoteObservation> predictions)
{
    if (line.empty() || predictions.size() < line.size())
        return false;
    constexpr double tolerance = kLineToleranceSec;
    std::vector<bool> paired(predictions.size());
    std::size_t first = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const auto& note = line[i];
        if (i && note.onsetSec - line[i - 1].onsetSec < 2 * tolerance)
            return false;
        while (first < predictions.size() && predictions[first].onsetSec < note.onsetSec - tolerance)
            ++first;
        auto j = first;
        while (j < predictions.size() && predictions[j].onsetSec <= note.onsetSec + tolerance &&
               !sameLinePitch(note, predictions[j]))
            ++j;
        if (j == predictions.size() || predictions[j].onsetSec > note.onsetSec + tolerance || paired[j])
            return false;
        paired[j] = true;
    }
    for (std::size_t i = 0; i < predictions.size(); ++i) {
        if (paired[i])
            continue;
        const auto& extra = predictions[i];
        const auto attack = attackSpectrum(frames, extra.onsetSec, extra.pitchHz);
        // A bright isolated pluck can also trigger the octave head.
        // Require the same neighbouring-partial evidence used by the DSP.
        if (line.size() == 1 && std::abs(line.front().onsetSec - extra.onsetSec) < tolerance &&
            explainedByAttack(extra, attack, line.front(),
                              attackSpectrum(frames, line.front().onsetSec, line.front().pitchHz), false))
            continue;
        if (attack.prior <= 0 || attack.rise[1] > 0.1 * attack.prior)
            return false;
        bool ringing = false;
        for (auto j = i; j-- > 0 && extra.onsetSec - predictions[j].onsetSec < 1.0;) {
            if (!paired[j] || predictions[j].offsetSec + tolerance < extra.onsetSec)
                continue;
            // A new pluck can also mask and reveal the octave of a ringing
            // bass. Only treat it as decay if the entire partial series
            // lacks an attack. A separately picked octave must survive.
            const auto ratio = extra.pitchHz / predictions[j].pitchHz;
            const bool ringingOctave = std::abs(ratio - 2.0) < 0.03 &&
                                       attack.strength < 0.25 * attack.prior;
            if (sameLinePitch(extra, predictions[j]) || ringingOctave) {
                ringing = true;
                break;
            }
        }
        if (!ringing)
            return false;
    }
    return true;
}

// One observation per 30 ms for each fingertip. Repeating a video frame cannot
// make its location more certain. A single sighting gets reduced weight.
using FingerWindow = std::array<FretContact, 8>;

FretContact consensus(const FingerWindow& frames)
{
    // Find a majority within approximately one fret. Two equally plausible
    // positions during a shift should never create a contact halfway between.
    double total = 0, best = 0, centre = 0;
    constexpr double tolerance = 1.2;
    for (const auto& a : frames) {
        if (!a.confidence)
            continue;
        total += a.confidence;
        double support = 0;
        for (const auto& b : frames)
            if (std::abs(a.fret - b.fret) <= tolerance)
                support += b.confidence;
        if (support > best) {
            centre = a.fret;
            best = support;
        }
    }
    if (best == 0 || best < 0.6 * total)
        return {};

    double fret = 0, peak = 0, stringWeight = 0, string = 0, stringSquared = 0;
    for (const auto& c : frames) {
        if (!c.confidence || std::abs(c.fret - centre) > tolerance)
            continue;
        fret += c.fret * c.confidence;
        peak = std::max(peak, c.confidence);
        if (c.stringNumber >= 1 && c.stringNumber <= 7
            && c.stringConfidence > 0 && c.stringConfidence <= 1) {
            const double weight = c.confidence * c.stringConfidence;
            stringWeight += weight;
            string += weight * c.stringNumber;
            stringSquared += weight * c.stringNumber * c.stringNumber;
        }
    }
    // Sparse reviews may have just one sample at an attack. An explicit
    // string observation is stronger than a single projected fingertip.
    const double persistence = std::min(1.0, std::max(0.6, stringWeight / best) + 0.4 * (best - peak) / peak);
    FretContact result{fret / best, peak * persistence * (best / total)};
    if (stringWeight > 0) {
        result.stringNumber = string / stringWeight;
        const double variance = std::max(0.0, stringSquared / stringWeight
                                              - result.stringNumber * result.stringNumber);
        result.stringConfidence = stringWeight / best * std::exp(-2.0 * variance);
    }
    return result;
}

// A broad hand position is weaker evidence than a fingertip on a string.
// Treat the whole playable stretch of a hand equally.
void applyHandPosition(NoteObservation& note, double centre, double strength)
{
    auto& prior = note.fretPrior.emplace();
    for (std::size_t slot = 0; slot < prior.size(); ++slot) {
        const double d = std::abs(static_cast<double>(slot % 25) - centre);
        prior[slot] = static_cast<float>(std::exp(-strength * std::clamp(d - 2.5, 0., 4.)));
    }
}

bool trackedHand(const FretHint& frame)
{
    return std::ranges::any_of(frame.contacts, [](const auto& c) {
        return c.fret > 0 && c.fret <= 24 && c.confidence >= 0.35 && c.confidence <= 1;
    });
}

// A fretting hand can still be moving in the frame nearest the attack.
// For a sustained lead pitch, prefer a stable landing over a transient
// projection. Keep reviewed string assignments anchored to the attack.
double leadFrameTime(const NoteObservation& note, std::span<const FretHint* const> timeline)
{
    const auto onset = note.onsetSec;
    if (note.offsetSec - onset < 0.30)
        return onset;
    const FretHint* attack = nullptr;
    const FretHint* landing = nullptr;
    double lastTime = onset;
    for (const auto* frame : timeline) {
        const double delta = frame->timeSec - onset;
        if (delta > 0.25)
            break;
        if (!trackedHand(*frame))
            continue;
        if (delta < 0.12 && std::ranges::any_of(frame->contacts, [](const auto& c) {
                return c.confidence >= 0.35 && c.confidence <= 1 && c.stringConfidence >= 0.6
                    && c.stringConfidence <= 1 && c.stringNumber >= 1 && c.stringNumber <= 7;
            }))
            return onset;
        if (std::abs(delta) <= 0.06 && (!attack || std::abs(delta) < std::abs(attack->timeSec - onset)))
            attack = frame;
        if (delta < 0.10)
            continue;
        if (!landing)
            landing = frame;
        if (std::abs(frame->fret - landing->fret) > 1.0)
            return onset;
        lastTime = frame->timeSec;
    }
    if (attack && landing && lastTime - landing->timeSec >= 0.05
        && std::abs(attack->fret - landing->fret) >= 1.5)
        return (landing->timeSec + lastTime) / 2;
    return onset;
}

// A tip can be moving through the right fret at the attack. For a held
// lead note look for the same stop in distinct frames during the sound.
// Stay inside the note and keep reviewed contacts at their original times.
void checkHeldContacts(NoteObservation& note, std::span<const FretHint* const> frames)
{
    if (note.offsetSec - note.onsetSec < .12) return;
    std::array<FingerWindow, FretContacts{}.size()> held{};
    // A bend can climb well after the attack. Observe the fingers
    // through the rise, ignoring motion across string lanes.
    const bool bend = note.bendSemitones > 0;
    const double window = bend ? .96 : .32;
    const double end = std::min(note.offsetSec, note.onsetSec + window);
    std::array<std::array<double, FingerWindow{}.size()>, FretContacts{}.size()> times{};
    for (const auto* frame : frames) {
        if (frame->timeSec >= end) break;
        const double elapsed = frame->timeSec - note.onsetSec;
        for (std::size_t i = 0; i < held.size(); ++i) {
            auto c = frame->contacts[i];
            if (!(c.fret > 0 && c.fret <= 24 && c.confidence >= .35 && c.confidence <= 1))
                continue;
            if (c.stringConfidence >= .60 && c.stringConfidence <= 1 && c.stringNumber >= 1 && c.stringNumber <= 7)
                return;
            if (elapsed < 0) continue;
            c.confidence *= frame->confidence;
            if (bend) c.stringConfidence = 0;
            const auto bin = std::min(held[i].size() - 1, static_cast<std::size_t>(elapsed * held[i].size() / window));
            if (held[i][bin].confidence < c.confidence) {
                held[i][bin] = c;
                times[i][bin] = elapsed;
            }
        }
    }
    FretContacts stable{};
    bool supported = false;
    for (std::size_t i = 0; i < held.size(); ++i) {
        const auto& observations = held[i];
        const auto tip = consensus(observations);
        if (!tip.confidence) continue;
        std::size_t first = observations.size();
        for (std::size_t j = 0; j < observations.size(); ++j) {
            const auto& c = observations[j];
            if (c.confidence == 0 || std::abs(c.fret - tip.fret) > .75) continue;
            first = std::min(first, j);
            // A support finger appearing only after the pitch started
            // climbing is weak evidence of the finger that began the bend.
            if (bend && times[i][first] > .25) break;
            if (times[i][j] - times[i][first] >= .05) {
                stable[i] = tip;
                supported = true;
                break;
            }
        }
    }
    if (supported) note.hand.contacts = stable;
}

struct AlignedHand {
    double centre = 0, strength = 0;
    bool reviewed = false;
    bool outside = false;
    int vote = 0;
};

// Compare the projection with every legal stop, never with the solver's
// preferred string. Otherwise we'd reject exactly the useful ambiguities.
void checkProjection(AlignedHand& hand, const NoteObservation& note, const GuitarProfile& profile,
                     const SolverOptions& options)
{
    const auto& tips = note.hand.contacts;
    hand.reviewed = std::ranges::any_of(tips, [&](const auto& tip) {
        return tip.stringConfidence >= .6 && tip.stringNumber >= 1
            && tip.stringNumber <= profile.instrument.stringCount;
    });
    const bool direct = note.hand.confidence >= .5
        || std::ranges::any_of(tips, [](const auto& tip) { return tip.confidence >= .35; });
    if (!direct && hand.strength == 0) return;

    bool open = false, reachable = false;
    const auto centre = hand.strength > 0 ? hand.centre : note.hand.centre;
    const bool region = hand.strength > 0 || note.hand.confidence > 0;
    const double tolerance = (options.pitchToleranceCents + 1e-9) / 100;
    for (const auto& string : profile.strings) {
        const double hz = string.calibrated ? string.f0Hz : string.targetHz;
        const double pitch = 12 * (std::log2(note.pitchHz) - std::log2(hz));
        // Include both candidates at the solver's half-semitone boundary.
        open |= std::abs(pitch) <= tolerance;
        const int first = std::max(1, static_cast<int>(std::ceil(pitch - tolerance)));
        const int last = std::min(options.maxFret, static_cast<int>(std::floor(pitch + tolerance)));
        for (int fret = first; fret <= last; ++fret) {
            // Allow the full hand span or any tip within the solver's contact
            // radius. Projected string lanes alone can't rule out a position.
            reachable |= (region && std::abs(centre - fret) <= 2.5)
                || std::ranges::any_of(tips, [fret](const auto& tip) {
                    return tip.confidence > 0 && std::abs(tip.fret - fret) <= 2;
                });
        }
    }
    hand.outside = !reachable;
    // Open strings can sound anywhere. Interpolations, bends and unseen
    // fingers also say little about the accuracy of the camera map.
    if (direct && !hand.reviewed && !open && note.bendSemitones == 0)
        hand.vote = reachable ? 1 : -1;
}

} // namespace

namespace detail {

// Align observations to attacks. Never carry finger contacts across gaps.
// The strongest local sample bounds confidence regardless of camera frame rate.
void alignFretHints(std::span<NoteObservation> notes, std::span<const FretHint> hints,
                    double duration, bool leadOnly, const GuitarProfile& profile, const SolverOptions& options)
{
    if (hints.empty() || notes.empty())
        return;

    std::vector<const FretHint*> timeline;
    for (const auto& hint : hints) {
        if (hint.timeSec >= 0 && hint.timeSec < duration && hint.fret >= 0 && hint.fret <= 24 &&
            hint.confidence >= 0.5 && hint.confidence <= 1)
            timeline.push_back(&hint);
    }
    std::ranges::sort(timeline, {}, &FretHint::timeSec);

    constexpr double radius = 0.12;
    constexpr double fullWeightSec = 0.06;
    std::vector<AlignedHand> hands(notes.size());
    auto first = timeline.begin();
    for (std::size_t n = 0; n < notes.size(); ++n) {
        auto& note = notes[n];
        auto& hand = hands[n];
        while (first != timeline.end() && (*first)->timeSec <= note.onsetSec - radius)
            ++first;

        const double target = leadOnly ? leadFrameTime(note, {first, timeline.end()}) : note.onsetSec;
        std::array<FingerWindow, FretContacts{}.size()> fingers{};
        bool hasContacts = false;
        double weight = 0, sum = 0, sumSquares = 0, strongest = 0;
        for (auto it = first; it != timeline.end() && (*it)->timeSec < target + radius; ++it) {
            const auto& hint = **it;
            const double delta = hint.timeSec - target;
            if (delta <= -radius || (target != note.onsetSec && hint.timeSec >= note.offsetSec))
                continue;
            const double age = std::abs(delta);
            const double w = hint.confidence * std::clamp((radius - age) / (radius - fullWeightSec), 0.0, 1.0);
            weight += w;
            sum += w * hint.fret;
            sumSquares += w * hint.fret * hint.fret;
            strongest = std::max(strongest, w);
            for (std::size_t i = 0; i < fingers.size(); ++i) {
                auto c = hint.contacts[i];
                if (c.fret == 0 && c.confidence == 0)
                    continue;
                hasContacts = true;
                if (!(c.fret > 0 && c.fret <= 24 && c.confidence >= 0.35 && c.confidence <= 1))
                    continue;
                // Finger movement is faster than a hand shift. Prefer frames
                // close to the attack even inside the legacy full-weight range.
                // A reviewed frame's confidence is already the strongest
                // contact score. Avoid multiplying that probability twice.
                if (c.stringConfidence >= .6 && c.stringConfidence <= 1 && c.stringNumber >= 1 && c.stringNumber <= 7)
                    c.confidence = std::min(c.confidence, hint.confidence)
                        * std::clamp((radius - age) / .04, 0., 1.);
                else
                    c.confidence *= w * std::exp(-0.5 * (age / 0.06) * (age / 0.06));
                auto& window = fingers[i];
                const double phase = std::clamp((delta + radius) / (2 * radius), 0.0, 1.0);
                auto& sample = window[std::min(window.size() - 1, static_cast<std::size_t>(phase * window.size()))];
                if (sample.confidence < c.confidence)
                    sample = c;
            }
        }
        if (leadOnly && hasContacts && weight > 0 && strongest >= 0.5) {
            // Keep a broad position prior even if no individual fingertip
            // is clear. Suppress it when the tracked region is unstable.
            const auto centre = sum / weight;
            if (sumSquares / weight - centre * centre <= 4.0)
                hand = {centre, strongest};
        } else if (leadOnly && weight == 0 && first != timeline.begin() && first != timeline.end()) {
            // During a short occlusion, two agreeing hand detections can
            // still distinguish an open string from a nearby fretted note.
            // No extrapolation at either end or through a position shift.
            const auto& left = **(first - 1);
            const auto& right = **first;
            if (right.timeSec - left.timeSec <= 0.45 && std::abs(right.fret - left.fret) <= 2
                && trackedHand(left) && trackedHand(right))
                hand = {(left.fret + right.fret) / 2, (left.confidence + right.confidence) / 2};
        }
        if (hasContacts) {
            for (std::size_t i = 0; i < fingers.size(); ++i)
                note.hand.contacts[i] = consensus(fingers[i]);
            if (leadOnly) checkHeldContacts(note, {first, timeline.end()});
        } else if (weight > 0) {
            // Legacy hand regions allow about two frets of tracking scatter.
            const double centre = sum / weight;
            if (sumSquares / weight - centre * centre <= 4.0)
                note.hand = {centre, strongest};
        }
        checkProjection(hand, note, profile, options);
        // One chord can have several pitches behind a single visible finger.
        if ((n && note.onsetSec - notes[n - 1].onsetSec <= options.chordOnsetToleranceSec)
            || (n + 1 < notes.size() && notes[n + 1].onsetSec - note.onsetSec <= options.chordOnsetToleranceSec))
            hand.vote = 0;
    }

    // A shifted grid can coincide with an occasional alternate string.
    // Require at least three independent misses and 75% disagreement
    // nearby. A camera cut mustn't invalidate another section of the take.
    constexpr double neighbourhood = 2.0;
    std::size_t left = 0, right = 0, hits = 0, misses = 0;
    for (std::size_t n = 0; n < notes.size(); ++n) {
        auto& note = notes[n];
        while (right < notes.size() && notes[right].onsetSec <= note.onsetSec + neighbourhood) {
            const auto vote = hands[right++].vote;
            hits += vote > 0;
            misses += vote < 0;
        }
        while (notes[left].onsetSec < note.onsetSec - neighbourhood) {
            const auto vote = hands[left++].vote;
            hits -= vote > 0;
            misses -= vote < 0;
        }
        const auto& hand = hands[n];
        if (hand.outside || (!hand.reviewed && misses >= 3 && misses >= 3 * hits))
            note.hand = {};
        else if (hand.strength > 0 && !note.fretPrior)
            applyHandPosition(note, hand.centre, hand.strength);
    }
}

} // namespace detail

namespace {

// Two strongly identified fretted neighbours can establish a local hand
// position. Leave a compatible melody note to the solver without pulling
// it back towards a different fingering from earlier in the take.
bool inLocalPosition(std::span<const NoteObservation> notes, std::size_t i)
{
    if (i == 0 || i + 1 == notes.size())
        return false;
    const auto& left = notes[i - 1];
    const auto& note = notes[i];
    const auto& right = notes[i + 1];
    const auto adjacent = [](const NoteObservation& a, const NoteObservation& b) {
        constexpr SolverOptions defaults{};
        return b.onsetSec - a.onsetSec > defaults.chordOnsetToleranceSec
            && b.onsetSec - a.offsetSec <= defaults.phraseRestSec;
    };
    if (!adjacent(left, note) || !adjacent(note, right))
        return false;

    const auto fret = [](const NoteObservation& n, float minimum) {
        if (!n.fretPrior)
            return -1;
        const auto& prior = *n.fretPrior;
        const auto best = std::ranges::max_element(prior);
        return *best >= minimum ? static_cast<int>(best - prior.begin()) % 25 : -1;
    };
    const int a = fret(left, 0.9f), b = fret(right, 0.9f), own = fret(note, 0.5f);
    if (a <= 0 || b <= 0 || own < 0)
        return false;
    // An open string fits any hand position.
    const auto low = std::min(a, b), high = std::max(a, b);
    return high - low <= 4 && (own == 0 || (own >= high - 4 && own <= low + 4));
}

} // namespace

// The standard model judges each string from the first few frames of an
// attack. A player who returns to a pitch within a section usually frets it
// in the same place, so pool the string evidence of nearby repeats. Each
// note keeps half of its own evidence. Only strings that its own frames
// already support take part: raising a near-zero open string would let it
// escape the hand-movement costs of a fretted box.
namespace detail {

void poolRepeatedPitchPriors(std::vector<NoteObservation>& notes)
{
    constexpr double kOwnShare = 0.5;
    constexpr double kMinSupport = 0.04;
    constexpr double kWindowSec = 30.0;
    std::vector<std::pair<long, std::size_t>> order;
    for (std::size_t i = 0; i < notes.size(); ++i) {
        if (notes[i].fretPrior)
            order.emplace_back(std::lround(12 * std::log2(notes[i].pitchHz / 440.0)), i);
    }
    // Keep onset order within each pitch for the sliding window.
    std::ranges::stable_sort(order, [&](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : notes[a.second].onsetSec < notes[b.second].onsetSec;
    });

    std::vector<std::array<float, kFretSlots>> pooled(order.size());
    std::array<double, kFretSlots> window{};
    for (std::size_t first = 0; first < order.size();) {
        auto end = first;
        while (end < order.size() && order[end].first == order[first].first)
            ++end;
        window.fill(0.0);
        auto low = first, high = first;
        for (auto i = first; i < end; ++i) {
            const auto& note = notes[order[i].second];
            for (; high < end && notes[order[high].second].onsetSec <= note.onsetSec + kWindowSec; ++high)
                for (int k = 0; k < kFretSlots; ++k)
                    window[k] += (*notes[order[high].second].fretPrior)[k];
            for (; notes[order[low].second].onsetSec < note.onsetSec - kWindowSec; ++low)
                for (int k = 0; k < kFretSlots; ++k)
                    window[k] -= (*notes[order[low].second].fretPrior)[k];
            const auto& own = *note.fretPrior;
            const auto others = static_cast<double>(high - low - 1);
            // A single repeat moves the evidence less than a recurring figure.
            const double share = others > 0 && !inLocalPosition(notes, order[i].second)
                ? (1 - kOwnShare) * others / (others + 1) : 0.0;
            for (int k = 0; k < kFretSlots; ++k) {
                pooled[i][k] = own[k];
                if (share > 0 && own[k] >= kMinSupport) {
                    const double mean = std::max(0.0, window[k] - own[k]) / others;
                    pooled[i][k] = static_cast<float>((1 - share) * own[k] + share * mean);
                }
            }
        }
        first = end;
    }
    for (std::size_t i = 0; i < order.size(); ++i)
        *notes[order[i].second].fretPrior = pooled[i];
}

} // namespace detail

// A room mode can introduce a DSP-only event, and a quiet attack can go
// missing in the DSP pass. Neither should discard the string evidence for
// every other pluck. Build a candidate line from one-to-one matches. Preserve
// isolated neural-only notes and defer all close voices to corroboratesLine.
bool detail::recoverCalibratedLine(std::span<const FeatureFrame> frames,
                                   std::vector<NoteObservation>& measured,
                                   std::span<const NoteObservation> predictions)
{
    if (measured.size() < 4 || predictions.size() < 4)
        return false;
    constexpr double tolerance = kLineToleranceSec;
    std::vector<NoteObservation> aligned;
    std::size_t first = 0, matched = 0;
    for (std::size_t i = 0; i < predictions.size(); ++i) {
        const auto& note = predictions[i];
        while (first < measured.size() && measured[first].onsetSec < note.onsetSec - tolerance)
            ++first;
        auto best = measured.size();
        for (auto j = first; j < measured.size() && measured[j].onsetSec <= note.onsetSec + tolerance; ++j) {
            if (sameLinePitch(note, measured[j]) &&
                (best == measured.size() || std::abs(measured[j].onsetSec - note.onsetSec) <
                                            std::abs(measured[best].onsetSec - note.onsetSec)))
                best = j;
        }
        if (best != measured.size()) {
            aligned.push_back(measured[best]);
            first = best + 1;
            ++matched;
        } else if ((i == 0 || note.onsetSec - predictions[i - 1].onsetSec >= 2 * tolerance) &&
                   (i + 1 == predictions.size() || predictions[i + 1].onsetSec - note.onsetSec >= 2 * tolerance)) {
            aligned.push_back(note);
        }
    }
    // Sparse agreement gives too little evidence to change the solver.
    if (matched < 4 || matched * 4 < predictions.size() * 3 ||
        !corroboratesLine(frames, aligned, predictions))
        return false;
    measured = std::move(aligned);
    return true;
}

Transcription transcribeGuitar(std::span<const float> mono48k, const GuitarProfile& profile,
                               const std::filesystem::path& modelPath, int singleString,
                               std::span<const FretHint> hints, bool leadOnly)
{
    if (leadOnly && (singleString || !modelPath.empty()))
        throw std::invalid_argument("Lead detection cannot be combined with a string lock or a polyphonic model");
    std::string error;
    if (!validateGuitarProfile(profile, &error))
        throw std::invalid_argument(error);
    if (singleString < 0 || singleString > profile.instrument.stringCount)
        throw std::invalid_argument("Selected string is outside the guitar profile");
    if (mono48k.empty() || !std::all_of(mono48k.begin(), mono48k.end(),
                                      [](float x) { return std::isfinite(x); }))
        throw std::invalid_argument("Expected a non-empty recording with finite samples");

    Transcription result;
    const double duration = static_cast<double>(mono48k.size()) / kAnalysisRate;
    bool usePhysics = !leadOnly && modelPath.empty();
    bool standard = false;
    std::vector<NoteObservation> notes;
    {
        const auto frames = analyzeGuitar(mono48k);
        if (leadOnly) {
            result.provider = "lead";
            notes = detail::detectLeadLine(mono48k, frames, profile, hints);
            const auto proposed = notes.size();
            detail::cleanLeadLine(notes, frames, profile);
            result.rejectedCandidates += proposed - notes.size();
        } else if (modelPath.empty()) {
            result.provider = "dsp";
            notes = detectGuitarNotes(frames, profile);
        } else {
            notes = inferGuitarNotes(frames, profile, modelPath, result.provider, &standard);
            if (standard && !singleString && (profile.isFullyCalibrated() || notes.size() <= 2)) {
                auto line = detectGuitarNotes(frames, profile);
                filterStringEvidence(frames, line);
                reconcileAttacks(frames, line, profile);
                if (corroboratesLine(frames, line, notes) ||
                    (profile.isFullyCalibrated() && detail::recoverCalibratedLine(frames, line, notes))) {
                    usePhysics = true;
                    notes = std::move(line);
                }
            }
        }

        // Frame padding must never extend playback beyond the take.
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
        if (!leadOnly && modelPath.empty()) {
            const auto before = notes.size();
            filterStringEvidence(frames, notes);
            reconcileAttacks(frames, notes, profile);
            result.rejectedCandidates += before - notes.size();
        }
        if (!leadOnly) measureNotePartials(frames, notes);
    } // Release the spectrogram before constructing the solver lattice.

    // A chord's broadband attack belongs to the mix. Only compare clean
    // attacks against the per-string measurements in a calibrated profile.
    if (!leadOnly && profile.isFullyCalibrated()) {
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
        if (leadOnly) {
            options.stringCrossWeight = 0.75;
            options.restrikeBonus = 1.0;
            options.shiftWeight = 0.008;
        }
        if (usePhysics) {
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
        const bool uncalibrated = std::none_of(profile.strings.begin(),
            profile.strings.end(), [](const auto& s) { return s.calibrated; });
        if (leadOnly || (standard && !usePhysics && uncalibrated)) {
            // Generic electric-string stiffness and timbre can contradict a
            // real acoustic guitar. Let the trained prior and hand path choose
            // the position until this instrument has measured string data.
            options.inharmonicityWeight = 0;
            options.timbreWeight = 0;
        }
        const bool usePreset = usePhysics && uncalibrated;
        if (usePreset) {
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
            if (consistentRepeats(notes, profile)) {
                options.style = PlayerStyle::Balanced;
                options.uncalibratedLogBStd = 0.30;
                options.inharmonicityWeight = 1.0;
            }
        }
        auto playable = selectPlayableNotes(notes, profile, options);
        result.rejectedCandidates += notes.size() - playable.size();
        if (standard && !usePhysics)
            detail::poolRepeatedPitchPriors(playable);
        const auto inferred = usePreset ? estimateWoundSet(playable, profile, options) : std::nullopt;
        if (inferred) {
            options.minCleanPartialsForB = kReliablePartialCount;
            options.uncalibratedLogBStd = 0.30;
            options.inharmonicityWeight = 2.0;
            options.maxEvidencePenalty = 4.0;
        }
        detail::alignFretHints(playable, hints, duration, leadOnly, profile, options);
        result.notes = solveFretboard(playable, inferred ? *inferred : profile, options);
    }
    return result;
}

} // namespace choralim::core
