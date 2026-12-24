// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <choralim/core/transcription.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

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
        // A re-bend can follow a false subharmonic in the original path.
        const int key = keys[i] < base - 3 ? base + static_cast<int>(std::round(steps)) : keys[i];
        const auto tone = measure(audio, i, key, reference);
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
                    if (delta >= .85 && std::abs(delta - rise) < .85) ++shifted;
                }
            }
            held = held || stable > shifted;
            moved = moved || shifted > stable;
        }
    }
    if (moved) return Motion::slide;
    return held ? Motion::held : Motion::unknown;
}

// A bend can begin before the pick, leaving only a descending pitch arc.
// Look for the same tip on the base fret moving across string lanes. A
// neighbouring finger already sitting at the lower fret is insufficient.
inline bool pushed(std::span<const FretHint* const> hints, const GuitarProfile& profile,
                   int base, double cut, bool releasing)
{
    const auto first = std::lower_bound(hints.begin(), hints.end(), cut - .24,
        [](const FretHint* h, double time) { return h->timeSec < time; });
    for (const auto& s : profile.strings) {
        const int fret = base - s.midiNote;
        if (fret < 1 || fret > 24) continue;
        for (std::size_t finger = 0; finger < FretContacts{}.size(); ++finger) {
            bool relaxed = false;
            double earliest = 1., latest = -1.;
            for (auto it = first; it != hints.end() && (*it)->timeSec <= cut + .24; ++it) {
                const auto& c = (*it)->contacts[finger];
                if (!(c.confidence >= .45 && c.confidence <= 1 && std::abs(c.fret - fret) < .85)) continue;
                const double dt = ((*it)->timeSec - cut) * (releasing ? -1 : 1);
                const bool located = c.stringNumber >= 1 && c.stringNumber <= profile.strings.size() &&
                                     c.stringConfidence > 0 && c.stringConfidence <= 1;
                // A tip on the high E can project just outside the neck.
                if (dt <= -.02) {
                    if ((located && std::abs(c.stringNumber - s.stringIndex) < .75) ||
                        (!located && s.stringIndex == 1 && c.stringNumber == 0))
                        relaxed = true;
                } else if (dt >= .02 && located && std::abs(c.stringNumber - s.stringIndex) >= 1.25) {
                    earliest = std::min(earliest, dt);
                    latest = std::max(latest, dt);
                }
            }
            if (relaxed && latest - earliest >= .04) return true;
        }
    }
    return false;
}

constexpr double hop = static_cast<double>(kAnalysisHop) / kAnalysisRate;

struct PartialPitch {
    double semitones;
    std::size_t support;
};

// Estimate one voice in a narrow band. When two strings approach unison
// the fundamental merges first, but their higher partials remain separate.
// Give each partial one vote so a loud stationary string cannot pull the
// estimate towards the destination. Require at least one upper partial.
inline std::optional<PartialPitch> partialPitch(const FeatureFrame& frame, double baseHz,
                                                double low, double high)
{
    const double lower = baseHz * std::exp2(low / 12);
    const double upper = baseHz * std::exp2(high / 12);
    std::array<SpectralPeak, 6> strongest{};
    double level = 0;
    for (const auto& p : frame.peaks) {
        level = std::max(level, p.magnitude);
        const auto order = static_cast<int>(std::round(p.hz / ((lower + upper) * .5)));
        if (order < 1 || order > 6 || p.hz < order * lower || p.hz > order * upper) continue;
        auto& best = strongest[static_cast<std::size_t>(order - 1)];
        if (p.magnitude > best.magnitude) best = {p.hz / order, p.magnitude};
    }
    std::array<double, 6> pitches{};
    std::size_t count = 0;
    // Insert at most six votes in pitch order. This also keeps the range
    // statically bounded on libstdc++ versions with a 16-element sort tail.
    for (const auto& p : strongest) {
        if (!(p.magnitude > .025 * level)) continue;
        const double value = 12 * std::log2(p.hz / baseHz);
        auto i = count++;
        while (i > 0 && pitches[i - 1] > value) {
            pitches[i] = pitches[i - 1];
            --i;
        }
        pitches[i] = value;
    }
    if (count < 2) return {};
    const double centre = .5 * (pitches[(count - 1) / 2] + pitches[count / 2]);
    std::size_t support = 0;
    for (std::size_t i = 0; i < count; ++i)
        if (std::abs(pitches[i] - centre) < .16) ++support;
    if (support < 2 || support * 2 <= count) return {};
    return PartialPitch{centre, support};
}

// A louder string already at the target can hide the entire source run
// from the single-pitch decoder. Reconsider only the attack of an existing
// note. A whole-step rise must be audible independently of the target.
inline std::shared_ptr<const BendTrace> unison(std::span<const FeatureFrame> frames,
                                              const GuitarProfile& profile,
                                              std::span<const FretHint* const> hints,
                                              int base, std::size_t from, std::size_t target, std::size_t to)
{
    if (to - from < 24 || !std::ranges::any_of(profile.strings, [&](const auto& s) {
            return base > s.midiNote && base <= s.midiNote + 24;
        })) return {};
    const double hz = profile.instrument.referenceA4Hz * std::exp2((base - 69) / 12.);
    // Inspect at most 256 ms, reserving a further 53 ms for the landing.
    std::array<std::optional<PartialPitch>, 48> rise{};
    std::size_t anchor = 0, landing = 0;
    int overlap = 0, moving = 0, supported = 0;
    double previous = 0;
    for (std::size_t i = 0; i < rise.size() && from + i + 10 < to; ++i) {
        const auto& frame = frames[from + i];
        rise[i] = partialPitch(frame, hz, -.3, 1.7);
        if (!rise[i]) {
            if (moving || i >= 10) return {};
            overlap = 0;
            continue;
        }
        const double f = rise[i]->semitones;
        if (f < .25 && !moving) {
            if (partialPitch(frame, hz, 1.8, 2.2)) ++overlap;
            anchor = i;
        } else {
            if (overlap < 3 || f < previous - .14 || f > previous + .75)
                return {};
            ++moving;
            if (f > .4 && f < 1.4 && rise[i]->support >= 3) ++supported;
            if (f >= 1.4) {
                landing = i;
                break;
            }
        }
        previous = f;
    }
    // The shortest ramps need three agreeing harmonics at every
    // intermediate step, otherwise a jump can smear into a false rise.
    if (!landing || moving < 4 || (moving == 4 && supported < 3) || moving > 24 ||
        (target > from && (target + 3 < from + anchor || target > from + landing + 3)) ||
        motion(hints, profile, base, 2, static_cast<double>(from + anchor) * hop,
               static_cast<double>(from + landing) * hop) == Motion::slide)
        return {};
    // A stationary neighbour or wide vibrato separates again after the
    // apparent landing. Check for a returning voice over the next 200 ms.
    for (auto j = from + landing + 7; j <= from + landing + 10; ++j)
        if (!partialPitch(frames[j], hz, 1.75, 2.25)) return {};
    for (auto j = from + landing + 7; j < std::min(to, from + landing + 45); j += 2)
        if (partialPitch(frames[j], hz, -.3, 1.7)) return {};
    auto result = std::make_shared<BendTrace>();
    for (auto i = from; i < to; i += BendTrace::stride) {
        const auto value = i - from <= landing ? rise[i - from] : partialPitch(frames[i], hz, 1.65, 2.35);
        auto& cents = result->cents.emplace_back();
        if (value) cents = static_cast<int>(std::round(100 * value->semitones));
    }
    return result;
}

// A masked rise can survive on one loud upper partial while the other
// harmonics intermittently merge with the stationary voice. Keep that
// partial's order fixed, requiring agreement at both ends and in transit.
inline std::shared_ptr<const BendTrace> maskedRise(std::span<const FeatureFrame> frames,
    const GuitarProfile& profile, std::span<const FretHint* const> hints,
    int base, std::size_t first, std::size_t cut, std::size_t to, std::size_t& onset)
{
    if (first > cut || cut > to || to > frames.size() || to - cut < 16 || !std::ranges::any_of(profile.strings, [&](const auto& s) {
            return base > s.midiNote && base <= s.midiNote + 24;
        })) return {};
    const double hz = profile.instrument.referenceA4Hz * std::exp2((base - 69) / 12.);
    // A louder note can delay the attack boundary. Inspect about 210 ms
    // before the cut, never moving an onset over an unrelated attack.
    constexpr std::size_t lookback = 40, lookahead = 48;
    first = std::max(first, cut - std::min(cut, lookback));
    const auto end = std::min(to - 12, cut + lookahead);
    struct Point { double pitch = 0, level = 0; };
    using Row = std::array<Point, 6>;
    std::array<Row, lookback + lookahead> data{};
    for (auto i = first; i < end; ++i) {
        auto& row = data[i - first];
        double level = 0;
        for (const auto& peak : frames[i].peaks) {
            level = std::max(level, peak.magnitude);
            const auto order = static_cast<int>(std::round(peak.hz / (hz * 1.04)));
            if (order < 1 || order > 6) continue;
            const double ratio = peak.hz / (hz * order);
            if (ratio < .982 || ratio > 1.103) continue;
            auto& p = row[static_cast<std::size_t>(order - 1)];
            if (peak.magnitude > p.level) p = {12 * std::log2(ratio), peak.magnitude};
        }
        if (level > 0)
            for (auto& p : row) p.level /= level;
    }
    for (std::size_t order = 1; order < Row{}.size(); ++order) {
        std::size_t start = first, last = first;
        int anchored = 0, middle = 0, matched = 0, high = 0, overlap = 0;
        double previous = 0;
        for (auto i = first; i < end; ++i) {
            const auto& row = data[i - first];
            const auto [f, level] = row[order];
            if (level < .4) continue;
            if (i > last + 3 || f < previous - .14 || f > previous + .75 ||
                i - start > 28 || (middle && f < .25)) {
                anchored = middle = matched = high = overlap = 0;
            }
            previous = f;
            last = i;
            const auto votes = std::ranges::count_if(row, [f](const Point& p) {
                return p.level >= .05 && std::abs(p.pitch - f) <= .20;
            });
            if (f < .25) {
                if (votes >= 2 && partialPitch(frames[i], hz, 1.8, 2.2)) {
                    if (!anchored) start = i;
                    ++anchored;
                    start = std::max(start, i - std::min(i, std::size_t{6}));
                }
                continue;
            }
            if (anchored < 3) continue;
            if (f >= .4 && f < 1.4) {
                ++middle;
                if (votes >= 2) ++matched;
                if (partialPitch(frames[i], hz, 1.8, 2.2)) ++overlap;
            }
            if (f >= 1.35 && votes >= 2) ++high;
            if (f < 1.5 || high < 2 || middle < 6 || matched < 2 || overlap < 4 ||
                i + 16 < cut || i > start + 28) continue;
            if (motion(hints, profile, base, 2, static_cast<double>(start) * hop, static_cast<double>(i) * hop) == Motion::slide) break;
            int held = 0, returning = 0;
            for (auto j = i + 5; j <= i + 12; ++j)
                if (partialPitch(frames[j], hz, 1.75, 2.25)) ++held;
            for (auto j = i + 16; j < std::min(to, i + 45); ++j)
                if (partialPitch(frames[j], hz, -.3, 1.7)) ++returning;
            if (held < 6 || returning >= 8) break;
            auto result = std::make_shared<BendTrace>();
            onset = std::min(onset, start);
            for (auto j = onset; j < to; j += BendTrace::stride) {
                auto& cents = result->cents.emplace_back();
                if (j < start) {
                    if (const auto p = partialPitch(frames[j], hz, -.3, .3))
                        cents = static_cast<int>(std::round(100 * p->semitones));
                } else if (j <= i) {
                    const auto& p = data[j - first][order];
                    if (p.level >= .4) cents = static_cast<int>(std::round(100 * p.pitch));
                } else if (const auto p = partialPitch(frames[j], hz, 1.65, 2.35))
                    cents = static_cast<int>(std::round(100 * p->semitones));
            }
            return result;
        }
    }
    return {};
}

// Follow a single continuous ramp through the intervening fractional
// pitches. Reject a dead spot, renewed attack or sudden legato jump.
// Require stronger acoustic evidence if the hand is hidden.
inline bool ramp(std::span<const float> audio, std::span<const std::uint8_t> path,
                 double reference, std::size_t start, std::size_t cut, std::size_t top,
                 std::size_t end, Motion hand, int harmonicOffset = 0)
{
    if (hand == Motion::slide) return false;
    const int delta = path[top] + harmonicOffset - path[start];
    const int steps = std::abs(delta);
    const bool held = hand == Motion::held;
    const auto first = std::max(start, cut - std::min(cut, std::size_t{20}));
    bool anchored = false;
    int between = 0, reversal = 0;
    double initial = 0, last = 0;
    int gaps = 0;
    for (auto i = first; i < std::min(end, top + 22); ++i) {
        // A fading release may have dropped into the decoder's rest
        // state. Use interpolation only as the period search seed. The
        // waveform must still support the full return without a gap.
        int key = path[i] + (i >= top ? harmonicOffset : 0);
        if (!key) {
            if (i < cut || i >= top) return false;
            const double progress = static_cast<double>(i - cut) / static_cast<double>(top - cut);
            key = path[start] + static_cast<int>(std::round(delta * progress));
        }
        const auto t = measure(audio, i, key, reference);
        const auto f = (t.pitch - path[start]) * (delta < 0 ? -1 : 1);
        if (t.clarity < (held ? .45 : .7)) {
            if (held && delta < 0 && anchored && ++gaps <= 4) continue;
            if (i >= cut) return false;
            anchored = false;
            continue;
        }
        if (std::abs(f) < (held ? .35 : .26)) {
            anchored = true;
            initial = t.level;
            last = f;
            between = reversal = gaps = 0;
            continue;
        }
        if (!anchored) continue;
        if (std::abs(f - last) > (held ? .75 : .45) ||
            t.level < initial * .35 || t.level > initial * 1.75 ||
            f < -.26 || (f < last - .12 && ++reversal > 2)) {
            if (i >= cut) return false;
            anchored = false;
            continue;
        }
        if (harmonicOffset && f > steps - .55 && i >= top)
            return between >= steps + 3 && t.clarity >= .6;
        if (!harmonicOffset && f > steps - (held ? .28 : .35))
            return between >= (held ? 1 + steps : 5 + 2 * steps);
        ++between;
        last = f;
    }
    return false;
}

// A quarter-tone push can sit entirely inside one pitch bin, or cross
// briefly into the next. Require a held fingertip and a single sustained
// plateau above an in-tune start. Oscillations and pitch drift fail closed.
inline std::size_t quarterTone(std::span<const float> audio, int key, double reference,
                               std::size_t from, std::size_t to)
{
    int low = 0, high = 0, rising = 0;
    std::size_t peak = 0;
    double previous = 0;
    bool released = false;
    for (auto i = from + 4; i + 4 < to; i += 3) {
        const auto t = measure(audio, i, key, reference);
        const auto f = t.pitch - key;
        if (t.clarity < .8 || f < -.16 || f > .68 || std::abs(f - previous) > .23) return 0;
        previous = f;
        if (f >= .44) {
            if (low < 4 || rising < 2 || released) return 0;
            if (!peak) peak = i;
            ++high;
        } else if (peak) {
            if (f < .35) released = true;
        } else if (f < .15) {
            ++low;
            rising = 0;
        } else if (++rising > 12) return 0;
    }
    return high >= 6 ? peak : 0;
}

// Store one marker inside the source note. The following pick detector
// still splits a genuine reattack on the returned pitch.
struct Marker {
    double steps = 0;
    bool newAttack = false, changing = false;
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
    const auto transition = [&](std::size_t frame) {
        for (std::size_t i = frame > 8 ? frame - 8 : 0; i < std::min(path.size(), frame + 9); ++i)
            markers[i].changing = true;
    };
    const double reference = profile.instrument.referenceA4Hz;
    for (std::size_t start = 0, cut; start < path.size(); start = cut) {
        cut = runEnd(start);
        if (!path[start] || cut - start < 9) continue;
        if (!hints.empty() && cut - start >= 20) {
            const bool adjacent = cut < path.size() && path[cut] == path[start] + 1;
            const auto end = adjacent ? runEnd(cut) : cut;
            if (end - start >= 50) {
                const auto peak = quarterTone(audio, path[start], reference, start, end);
                const double time = static_cast<double>(peak) * hop;
                if (peak && motion(hints, profile, path[start], 1, time, time) == Motion::held) {
                    markers[peak].steps = .5;
                    std::fill(path.data() + cut, path.data() + end, path[start]);
                    cut = end;
                    continue;
                }
            }
        }
        if (cut == path.size() || !path[cut]) continue;
        if (path[cut] < path[start]) {
            const auto base = path[cut];
            const auto fall = path[start] - base;
            // The second push of a bend/release/bend can be masked by a
            // lower note with a matching second or third harmonic. Only
            // follow the higher period with a recent verified bend on the
            // same note, another visible push and a fresh acoustic ramp.
            if (fall >= 9 && fall <= 18 && !markers[start].newAttack) {
                auto prior = cut;
                while (prior && cut - prior < 100 && path[prior - 1] == path[start]) {
                    --prior;
                    if (markers[prior].steps || markers[prior].newAttack) break;
                }
                const int offset = fall + static_cast<int>(markers[prior].steps);
                const auto end = runEnd(cut);
                if (markers[prior].steps >= 1 && (offset == 12 || offset == 19) &&
                    end - cut >= 10 && end - cut <= 100 &&
                    pushed(hints, profile, path[start], static_cast<double>(cut) * hop, false) &&
                    ramp(audio, path, reference, start, cut, cut, end, Motion::held, offset)) {
                    transition(cut);
                    // Retain only the audible sustain. A stretch of
                    // incoherent string noise at the tail can otherwise
                    // trigger a spurious re-pick at the restored pitch.
                    auto last = end;
                    while (last > cut + 10) {
                        if (measure(audio, last - 1, base + offset, reference).clarity >= .5 ||
                            measure(audio, last - 1, base, reference).clarity >= .5) break;
                        --last;
                    }
                    if (end - last < 9) last = end;
                    std::fill(path.data() + cut, path.data() + last, path[start]);
                    std::fill(path.data() + last, path.data() + end, 0);
                    cut = end;
                }
                continue;
            }
            if (fall > 3 || cut - start < 18) continue;
            auto tail = cut, end = runEnd(tail);
            while (end < path.size() && end - tail < 32 && path[end] < path[tail] &&
                   path[start] - path[end] <= 3) {
                tail = end;
                end = runEnd(tail);
            }
            if (end - tail >= 14 &&
                pushed(hints, profile, path[tail], static_cast<double>(cut) * hop, true) &&
                ramp(audio, path, reference, start, cut, tail, end, Motion::held)) {
                transition(cut);
                transition(tail);
                markers[start].steps = path[start] - path[tail];
                std::fill(path.data() + start, path.data() + tail, path[tail]);
                cut = tail;
            }
            continue;
        }
        auto top = cut, end = runEnd(top);
        // Intermediate semitones on a slow bend can survive quantization
        // for up to 170 ms. A separate pick still fails the ramp test.
        while (end < path.size() && end - top < 32 && path[end] > path[top] && path[end] - path[start] <= 3) {
            top = end;
            end = runEnd(top);
        }
        const int rise = path[top] - path[start];
        if (rise > 3 || end - top < 10) continue;
        const auto hand = motion(hints, profile, path[start], rise,
                                 static_cast<double>(cut) * hop, static_cast<double>(top) * hop);
        if (end - top < (rise == 1 ? 24u : 16u) &&
            (hand != Motion::held || end == path.size() || path[end] != path[start] ||
             !ramp(audio, path, reference, top, end, end, runEnd(end), Motion::held)))
            continue;
        if (!ramp(audio, path, reference, start, cut, top, end, hand)) continue;
        transition(cut);
        markers[cut].steps = rise;
        if (end < path.size() && path[end] < path[top]) {
            auto tail = end;
            while (path[tail] > path[start] || !path[tail]) {
                const auto next = runEnd(tail);
                if (next == path.size() || next - tail >= 40 ||
                    (path[tail] ? path[next] >= path[tail] : path[next] != path[start])) break;
                tail = next;
            }
            if (path[tail] == path[start]) {
                if (ramp(audio, path, reference, top, end, tail, runEnd(tail), Motion::held)) {
                    transition(end);
                    end = tail;
                } else if (tail == end)
                    markers[tail].newAttack = true;
            }
        }
        std::fill(path.data() + cut, path.data() + end, path[start]);
        cut = end;
    }
    return markers;
}
} // namespace choralim::core::detail::bends
