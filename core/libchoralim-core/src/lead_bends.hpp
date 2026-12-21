// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <choralim/core/transcription.hpp>
#include <algorithm>
#include <cmath>

namespace choralim::core::detail::bends {

// The semitone path tells us which octave to inspect. Re-estimate the
// period in a short window so a smooth rise and a jump between picked
// pitches do not look identical after quantization.
struct Tone {
    double pitch = 0, clarity = 0, level = 0;
};

inline Tone measure(std::span<const float> audio, std::size_t i, int key, double reference)
{
    const double period = kAnalysisRate / (reference * std::exp2((key - 69) / 12.));
    const int half = std::max(288, static_cast<int>(std::round(period * 2.5)));
    const int low = static_cast<int>(period * .9);
    const int high = static_cast<int>(std::ceil(period * 1.1));
    const auto pos = i * kAnalysisHop;
    const auto margin = static_cast<std::size_t>(half + high);
    if (pos < margin || pos + margin >= audio.size()) return {};
    const float* centre = audio.data() + pos;
    // Bound the number of products per lag for the bass strings.
    const int stride = std::max(3, half / 120);
    const auto correlation = [&](int lag) {
        double x = 0, y = 0, z = 0;
        for (int k = -half - lag / 2; k < half - lag / 2; k += stride) {
            const double a = centre[k], b = centre[k + lag];
            x += a * a;
            y += b * b;
            z += a * b;
        }
        return z / std::sqrt(1e-24 + x * y);
    };
    double best = 0;
    int lag = low;
    for (int j = low; j <= high; ++j) {
        const double r = correlation(j);
        if (r > best) {
            best = r;
            lag = j;
        }
    }
    if (lag == low || lag == high) return {};
    double level = 0;
    for (int k = -half; k < half; k += stride)
        level += static_cast<double>(centre[k]) * centre[k];
    const double l = correlation(lag - 1), r = correlation(lag + 1);
    const double exact = lag + .5 * (r - l) / (2 * best - l - r + 1e-12);
    return {key + 12 * std::log2(period / exact), best, std::sqrt(level * stride / (2 * half))};
}

// Read the period against the original pitch path before its semitones
// are folded into a bend. Keep the plot blank where the period is unclear.
inline std::shared_ptr<const BendTrace> trace(std::span<const float> audio,
                                               std::span<const std::uint8_t> keys,
                                               std::size_t from, std::size_t to,
                                               int base, double steps, double reference)
{
    auto result = std::make_shared<BendTrace>();
    for (auto i = from; i < to; i += BendTrace::stride) {
        auto& cents = result->cents.emplace_back();
        if (!keys[i]) continue;
        const auto tone = measure(audio, i, keys[i], reference);
        const double rise = tone.pitch - base;
        if (tone.clarity >= .60 && rise >= -.65 && rise <= steps + .65)
            cents = static_cast<int>(std::round(100 * rise));
    }
    return result;
}

enum class Motion { unknown, held, slide };

// Follow the same fingertip on the source fret. A bend displaces the
// string across the neck, so a projected string row can change. Fingers
// resting elsewhere on the neck cannot confirm the bend.
inline Motion motion(std::span<const FretHint* const> hints, const GuitarProfile& profile,
                     int base, int rise, double begin, double end)
{
    const auto first = std::lower_bound(hints.begin(), hints.end(), begin - .16,
        [](const FretHint* h, double time) { return h->timeSec < time; });
    bool held = false, moved = false;
    for (const auto& string : profile.strings) {
        const int fret = base - string.midiNote;
        if (fret < 1 || fret > 24) continue;
        for (std::size_t finger = 0; finger < FretContacts{}.size(); ++finger) {
            const FretContact* before = nullptr;
            int stable = 0, shifted = 0;
            for (auto it = first; it != hints.end() && (*it)->timeSec <= end + .15; ++it) {
                const auto& c = (*it)->contacts[finger];
                if (!(c.confidence >= .45 && c.confidence <= 1 && c.fret > 0 && c.fret <= 24)) continue;
                if ((*it)->timeSec <= begin - .015) {
                    if (std::abs(c.fret - fret) < .9 &&
                        !(c.stringConfidence >= .6 && std::abs(c.stringNumber - string.stringIndex) > .6))
                        before = &c;
                } else if (before && (*it)->timeSec >= end) {
                    const auto delta = c.fret - before->fret;
                    if (std::abs(delta) < .65 && std::abs(c.fret - fret) < 1.) ++stable;
                    if (delta >= .65 && std::abs(delta - rise) < .85) ++shifted;
                }
            }
            held = held || stable > shifted;
            moved = moved || shifted > stable;
        }
    }
    if (moved) return Motion::slide;
    return held ? Motion::held : Motion::unknown;
}

constexpr double hop = static_cast<double>(kAnalysisHop) / kAnalysisRate;

// Follow a single continuous ramp through the intervening fractional
// pitches. Reject a dead spot, renewed attack or sudden legato jump.
// Require stronger acoustic evidence if the hand is hidden.
inline bool ramp(std::span<const float> audio, std::span<const std::uint8_t> path,
                 double reference, std::size_t start, std::size_t cut, std::size_t top,
                 std::size_t end, Motion hand)
{
    if (hand == Motion::slide) return false;
    const int delta = path[top] - path[start];
    const int steps = std::abs(delta);
    const bool held = hand == Motion::held;
    const auto first = std::max(start, cut - std::min(cut, std::size_t{20}));
    bool anchored = false;
    int between = 0, reversal = 0;
    double initial = 0, last = 0;
    for (auto i = first; i < std::min(end, top + 22); ++i) {
        // A fading release may have dropped into the decoder's rest
        // state. Use interpolation only as the period search seed. The
        // waveform must still support the full return without a gap.
        int key = path[i];
        if (!key) {
            if (i < cut || i >= top) return false;
            const double progress = static_cast<double>(i - cut) / static_cast<double>(top - cut);
            key = path[start] + static_cast<int>(std::round(delta * progress));
        }
        const auto t = measure(audio, i, key, reference);
        const auto f = (t.pitch - path[start]) * (delta < 0 ? -1 : 1);
        if (t.clarity < (held ? .5 : .7)) {
            if (between || i >= cut) return false;
            anchored = false;
            continue;
        }
        if (std::abs(f) < .26) {
            anchored = true;
            initial = t.level;
            last = f;
            between = reversal = 0;
            continue;
        }
        if (!anchored) continue;
        if (std::abs(f - last) > (held ? .75 : .45) ||
            t.level < initial * .35 || t.level > initial * 1.75)
            return false;
        if (f > steps - .35) return between >= (held ? 2 + steps : 5 + 2 * steps);
        if (f < -.26 || (f < last - .12 && ++reversal > 2)) return false;
        ++between;
        last = f;
    }
    return false;
}

// Store one marker inside the source note. The following pick detector
// still splits a genuine reattack on the returned pitch.
struct Marker {
    std::uint8_t steps = 0;
    bool newAttack = false;
};

inline std::vector<Marker> merge(std::vector<std::uint8_t>& path, std::span<const float> audio,
                                 const GuitarProfile& profile, std::span<const FretHint* const> hints)
{
    std::vector<Marker> markers(path.size());
    const auto runEnd = [&](std::size_t i) {
        auto j = i + 1;
        while (j < path.size() && path[i] == path[j]) ++j;
        return j;
    };
    const double reference = profile.instrument.referenceA4Hz;
    for (std::size_t start = 0, cut; start < path.size(); start = cut) {
        cut = runEnd(start);
        if (!path[start] || cut - start < 9 || cut == path.size() || path[cut] <= path[start]) continue;
        auto top = cut, end = runEnd(top);
        // Intermediate semitones on a slow bend can survive quantization
        // for up to 170 ms. A separate pick still fails the ramp test.
        while (end < path.size() && end - top < 32 && path[end] > path[top] && path[end] - path[start] <= 3) {
            top = end;
            end = runEnd(top);
        }
        const int rise = path[top] - path[start];
        if (rise > 3 || end - top < (rise == 1 ? 24u : 16u)) continue;
        const auto hand = motion(hints, profile, path[start], rise,
                                 static_cast<double>(cut) * hop, static_cast<double>(top) * hop);
        if (!ramp(audio, path, reference, start, cut, top, end, hand)) continue;
        markers[cut].steps = static_cast<std::uint8_t>(rise);
        if (end < path.size() && path[end] < path[top]) {
            auto tail = end;
            while (path[tail] > path[start] || !path[tail]) {
                const auto next = runEnd(tail);
                if (next == path.size() || next - tail >= 40 ||
                    (path[tail] ? path[next] >= path[tail] : path[next] != path[start])) break;
                tail = next;
            }
            if (path[tail] == path[start]) {
                if (ramp(audio, path, reference, top, end, tail, runEnd(tail), Motion::held))
                    end = tail;
                else if (tail == end)
                    markers[tail].newAttack = true;
            }
        }
        std::fill(path.data() + cut, path.data() + end, path[start]);
        cut = end;
    }
    return markers;
}
} // namespace choralim::core::detail::bends
