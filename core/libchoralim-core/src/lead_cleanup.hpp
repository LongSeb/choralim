// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <choralim/core/transcription.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace choralim::core::detail {
namespace lead_cleanup {

using Frames = std::span<const FeatureFrame>;

inline Frames between(Frames frames, double start, double stop)
{
    const auto index = [&](double t) {
        return std::min(frames.size(), static_cast<std::size_t>(
            std::round(std::max(0., t) * kAnalysisRate / kAnalysisHop)));
    };
    const auto first = index(start);
    return frames.subspan(first, std::max(first, index(stop)) - first);
}

struct Energy {
    std::array<double, 14> partial{};
    double total = 0, harmonic = 0, even = 0;
};

inline Energy measure(Frames frames, double hz)
{
    Energy e;
    for (const auto& frame : frames) {
        for (const auto& p : frame.peaks) {
            const double power = p.magnitude * p.magnitude;
            e.total += power;
            const double ratio = p.hz / hz;
            const auto h = std::round(ratio);
            if (!(h >= 1 && h <= e.partial.size()) || std::abs(ratio - h) > .032 * h)
                continue;
            const auto k = static_cast<std::size_t>(h);
            e.partial[k - 1] += power;
            e.harmonic += power;
            if (k % 2 == 0) e.even += power;
        }
    }
    return e;
}

// A competing transient can break broadband coherence even when the same
// partial rings right through it. Require a stable harmonic fingerprint on
// both sides, audible interference and no deep dip in the dominant partial.
inline bool ringsThrough(Frames frames, double time, double hz)
{
    const auto centre = between(frames, time - .020, time + .020);
    const auto before = between(frames, time - .070, time - .025);
    const auto after = between(frames, time + .025, time + .070);
    if (before.empty() || centre.empty() || after.empty()) return false;
    const auto a = measure(before, hz), b = measure(after, hz);
    const auto power = a.harmonic + b.harmonic;
    if (power < .5 * (a.total + b.total) || power > .9 * (a.total + b.total)) return false;
    const auto peak = static_cast<std::size_t>(
        std::max_element(a.partial.begin(), a.partial.end()) - a.partial.begin());
    if (a.partial[peak] + b.partial[peak] < .8 * power) return false;
    double difference = 0;
    for (std::size_t k = 0; k < a.partial.size(); ++k) {
        const double delta = std::sqrt(a.partial[k] / before.size()) - std::sqrt(b.partial[k] / after.size());
        difference += delta * delta;
    }
    const double reference = std::min(a.partial[peak] / before.size(), b.partial[peak] / after.size());
    if (reference <= 0 || difference > .05 * reference) return false;
    for (const auto& frame : centre)
        if (measure({&frame, 1}, hz).partial[peak] < .4 * reference) return false;
    return true;
}

// A fast slide can occupy an intermediate MIDI bin for several hops.
// Demand a moving, dominant fundamental. Never discard a stable short stop.
inline bool traversed(Frames frames, double hz, double direction)
{
    if (frames.size() < 6) return false;
    double first = 0, last = 0;
    std::size_t stable = 0;
    for (const auto& frame : frames) {
        const auto& peaks = frame.peaks;
        if (peaks.empty()) return false;
        const auto peak = std::ranges::max_element(peaks, {}, &SpectralPeak::magnitude);
        const double position = direction * 12 * std::log2(peak->hz / hz);
        if (std::abs(position) > 2) return false;
        if (&frame == frames.data()) first = position;
        else if (position < last - .2) return false;
        if (std::abs(position) < .2) ++stable;
        last = position;
    }
    if (!(first < -.25 && last > .25 && last - first > 1) || stable >= 5)
        return false;
    // Short picked notes can look like ramps when the analysis window
    // spans both neighbours. Keep them if their own overtone series holds.
    const auto e = measure(frames, hz);
    return e.harmonic - e.partial[0] < .15 * e.total;
}

} // namespace lead_cleanup

// Reconcile only connected lead passages. The video can explain a string
// choice, but a visible finger cannot create an extra attack in this pass.
inline void cleanLeadLine(std::vector<NoteObservation>& notes,
                          std::span<const FeatureFrame> frames,
                          const GuitarProfile& profile)
{
    using namespace lead_cleanup;
    if (notes.size() < 2 || frames.empty()) return;
    const auto semitones = [](double a, double b) { return std::round(12 * std::log2(a / b)); };
    std::size_t out = 0;
    for (std::size_t i = 0; i < notes.size();) {
        const auto& note = notes[i];
        auto end = i + 1;
        while (end < notes.size() && notes[end].pitchHz == note.pitchHz
               && notes[end - 1].offsetSec == notes[end].onsetSec
               && notes[end - 1].bendSemitones == 0 && notes[end].bendSemitones == 0)
            ++end;

        const double hz = note.pitchHz, start = note.onsetSec, stop = notes[end - 1].offsetSec;
        const auto length = stop - start;
        if (out && end < notes.size() && note.bendSemitones == 0 && length <= .4
            && notes[out - 1].offsetSec == start && notes[end].onsetSec == stop
            && notes[out - 1].bendSemitones == 0 && notes[end].bendSemitones == 0) {
            const double left = semitones(notes[out - 1].pitchHz, hz);
            const double right = semitones(notes[end].pitchHz, hz);
            const auto body = between(frames, start, stop);
            // A low accompaniment note leaks through between high notes
            // and continues under the returning melody at comparable power.
            if (left >= 18 && right >= 18 && std::abs(left - right) <= 5
                && length <= .25 && notes[end].offsetSec - stop >= .1) {
                const auto e = measure(body, hz);
                const auto tail = between(frames, stop, stop + .1);
                const auto sustain = measure(tail, hz);
                if (e.harmonic < .6 * e.total && e.partial[0] > .08 * e.total
                    && sustain.partial[0] * body.size() > .5 * e.partial[0] * tail.size()) {
                    i = end;
                    continue;
                }
            }
            if (end == i + 1) {
                // A weak lower fundamental can drag an otherwise strongly
                // supported upper-register phrase down a whole octave.
                if (std::abs(left - 12) <= 4 && std::abs(right - 12) <= 4) {
                    const auto e = measure(body, hz);
                    const double midi = 69 + semitones(2 * hz, profile.instrument.referenceA4Hz);
                    if (e.even > .75 * e.harmonic && e.partial[1] > .3 * e.total
                        && e.partial[5] > .01 * e.total && std::ranges::any_of(profile.strings, [&](const auto& s) {
                            return midi >= s.midiNote && midi <= s.midiNote + 24;
                        }))
                        notes[i].pitchHz *= 2;
                }
                const bool passing = length < .09 && left * right < 0 && std::abs(left) <= 4
                    && std::abs(right) <= 4 && traversed(body, hz, right > 0 ? 1 : -1);
                // A short upper harmonic can win during a transition
                // between two lower notes. Check the underlying odd series.
                bool overtone = false;
                if (length <= .12 && std::abs(left + 12) <= 4 && std::abs(right + 12) <= 4
                    && (left + 12) * (right + 12) < 0) {
                    const auto low = measure(body, hz / 2);
                    overtone = low.harmonic > .5 * low.total && low.harmonic - low.even > low.even
                        && low.even < .35 * low.total;
                }
                if (passing || overtone) {
                    notes[out - 1].offsetSec = stop;
                    i = end;
                    continue;
                }
            }
        }
        for (auto k = i; k < end; ++k) {
            if (k > i && ringsThrough(frames, notes[k].onsetSec, hz))
                notes[out - 1].offsetSec = notes[k].offsetSec;
            else {
                if (out != k) notes[out] = notes[k];
                ++out;
            }
        }
        i = end;
    }
    notes.resize(out);
}
} // namespace choralim::core::detail
