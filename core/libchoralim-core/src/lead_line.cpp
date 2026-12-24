// SPDX-License-Identifier: Apache-2.0
#include "lead_line.hpp"
#include "lead_bends.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace choralim::core::detail {
namespace {
constexpr int bins = 128;
constexpr double hop = static_cast<double>(kAnalysisHop) / kAnalysisRate;
using Scores = std::array<float, bins>;

// Vote for fundamentals, including those obscured by the amp or backing.
// Accumulate at third-semitone resolution before quantizing. A consistent
// series of upper partials can outweigh a louder, unrelated single peak.
Scores salience(const FeatureFrame& frame, int lo, int hi, double reference)
{
    std::array<float, bins * 3> votes{};
    double peak = 0;
    for (const auto& p : frame.peaks) peak = std::max(peak, p.magnitude);
    static const auto offsets = [] {
        std::array<double, 12> table{};
        for (std::size_t i = 0; i < table.size(); ++i)
            table[i] = 36 * std::log2(1.0 + static_cast<double>(i));
        return table;
    }();
    static const auto weights = [] {
        std::array<double, 12> table{};
        for (std::size_t i = 0; i < table.size(); ++i)
            table[i] = std::pow(1.0 + static_cast<double>(i), -0.68);
        return table;
    }();
    for (const auto& p : frame.peaks) {
        if (p.hz < 30 || p.magnitude < peak * 0.035) continue;
        const auto pitch = 3 * 69 + 36 * std::log2(p.hz / reference);
        for (std::size_t h = 0; h < offsets.size(); ++h) {
            const double centre = pitch - offsets[h];
            if (centre < lo * 3 - 2) break;
            if (centre > hi * 3 + 2) continue;
            const auto strength = std::sqrt(p.magnitude) * weights[h];
            const int b = static_cast<int>(std::round(centre));
            for (int j = b - 2; j <= b + 2; ++j) {
                if (j < 0 || j >= static_cast<int>(votes.size())) continue;
                const double d = centre - j;
                votes[static_cast<std::size_t>(j)] += static_cast<float>(strength / (1 + d*d));
            }
        }
    }
    Scores score{};
    for (int i = lo; i <= hi; ++i) {
        const auto k = static_cast<std::size_t>(i);
        score[k] = std::max({votes[3*k], votes[3*k-1]*0.96f, votes[3*k+1]*0.96f});
    }
    return score;
}
// A re-picked string loses phase coherence across the attack, even when
// the pitch stays the same. Test nearby lags to allow vibrato. Decimate
// within these short windows to bound the cost on sustained material.
double coherence(std::span<const float> audio, std::size_t pos)
{
    constexpr std::size_t window = 768, search = 384;
    if (pos < window || pos + window + search > audio.size()) return 1;
    double best = 0;
    for (std::size_t lag = 0; lag <= search; lag += 3) {
        double xy = 0, xx = 0, yy = 0;
        for (std::size_t i = 0; i < window; i += 4) {
            const double x = audio[pos - window + i], y = audio[pos + lag + i];
            xy += x*y;
            xx += x*x;
            yy += y*y;
        }
        best = std::max(best, xy / std::sqrt(1e-30 + xx*yy));
    }
    return best;
}
// Quantization turns wide vibrato into a rapid alternation of adjacent
// frets. A real trill spends most of its time at two stable pitch centres.
// Require at least two cycles and spectral evidence between the centres.
void mergeVibrato(std::vector<std::uint8_t>& path, std::span<const FeatureFrame> frames,
                  double reference)
{
    for (std::size_t start = 0; start < path.size();) {
        const auto first = path[start];
        auto next = start + 1;
        while (next < path.size() && path[next] == first) ++next;
        if (next == path.size()) break;
        const auto second = path[next];
        if (std::abs(first - second) != 1 || !first || !second) {
            start = next;
            continue;
        }
        auto end = next;
        int crossings = 0;
        while (end < path.size() && (path[end] == first || path[end] == second)) {
            auto run = end;
            while (run < path.size() && path[run] == path[end]) ++run;
            if (run - end > 30) break;
            ++crossings;
            end = run;
        }
        if (crossings < 4 || end - next < 44) {
            start = next;
            continue;
        }
        const double midpoint = reference * std::exp2(((first + second) * 0.5 - 69) / 12);
        double between = 0, total = 0;
        for (auto j = next; j < end; ++j) {
            for (const auto& p : frames[j].peaks) {
                const double ratio = p.hz / midpoint;
                const double partial = std::round(ratio);
                if (partial < 1 || partial > 5) continue;
                const double deviation = std::abs(ratio / partial - 1);
                if (deviation < 0.05) total += p.magnitude;
                if (deviation < 0.016) between += p.magnitude;
            }
        }
        if (between > 0.18 * total) {
            std::fill(path.data() + next, path.data() + end, first);
            start = end;
        } else {
            start = next;
        }
    }
}
} // namespace

std::vector<NoteObservation> detectLeadLine(std::span<const float> audio,
                                            std::span<const FeatureFrame> frames, const GuitarProfile& profile,
                                            std::span<const FretHint> hints)
{
    if (frames.empty()) return {};
    int low = 127, high = 0;
    for (const auto& string : profile.strings) {
        low = std::min(low, static_cast<int>(string.midiNote));
        high = std::max(high, string.midiNote + 24);
    }
    low = std::max(1, low);
    high = std::min(bins - 1, high);
    const double reference = profile.instrument.referenceA4Hz;
    std::vector<Scores> evidence;
    std::vector<float> loudness;
    evidence.reserve(frames.size());
    loudness.reserve(frames.size());
    // Weakly penalize octave errors outside the visible hand span. No
    // sound means no vote, regardless of the state of the video tracker.
    std::vector<const FretHint*> visible;
    for (const auto& h : hints)
        if (h.confidence >= 0.5 && h.confidence <= 1 && h.fret >= 0 && h.fret <= 24 &&
            h.timeSec >= 0 && std::isfinite(h.timeSec)) visible.push_back(&h);
    std::sort(visible.begin(), visible.end(), [](auto* a, auto* b) { return a->timeSec < b->timeSec; });
    std::size_t next = 0;
    for (const auto& frame : frames) {
        auto& values = evidence.emplace_back(salience(frame, low, high, reference));
        const double time = static_cast<double>(frame.sample) / kAnalysisRate;
        while (next + 1 < visible.size() &&
               std::abs(visible[next + 1]->timeSec - time) <= std::abs(visible[next]->timeSec - time))
            ++next;
        if (!visible.empty() && std::abs(visible[next]->timeSec - time) < 0.12) {
            const auto& h = *visible[next];
            for (int i = low; i <= high; ++i) {
                double distance = 24;
                for (const auto& s : profile.strings) {
                    const int fret = i - s.midiNote;
                    if (fret >= 0 && fret <= 24)
                        distance = std::min(distance, fret ? std::abs(fret - h.fret) : 3.0);
                }
                values[static_cast<std::size_t>(i)] *= static_cast<float>(
                    1 - 0.32 * h.confidence * std::clamp((distance - 2.5) / 2, 0.0, 1.0));
            }
        }
        loudness.push_back(*std::max_element(values.begin(), values.end()));
    }
    const auto rank = loudness.begin() + static_cast<std::ptrdiff_t>(loudness.size() * 95 / 100);
    std::nth_element(loudness.begin(), rank, loudness.end());
    const float scale = std::max({*rank, *std::max_element(loudness.begin(), loudness.end()) * 0.35f, 1e-6f});

    // A single path, including rests in slot zero. Renormalize each hop.
    // A pitch change must pay for itself over several frames of evidence.
    std::vector<std::array<std::uint8_t, bins>> previous(frames.size());
    Scores costs{};
    std::uint8_t best = 0;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        auto& values = evidence[i];
        values[0] = scale * 0.38f;
        const float norm = 1 / std::max(scale * 0.5f, *std::max_element(values.begin(), values.end()));
        for (std::size_t k = 0; k < bins; ++k) {
            const float change = k && best ? 2.8f : 2.0f;
            const bool stay = costs[k] >= -change;
            previous[i][k] = stay ? static_cast<std::uint8_t>(k) : best;
            costs[k] = (stay ? costs[k] : -change) + values[k] * norm;
        }
        const auto top = std::max_element(costs.begin(), costs.end());
        best = static_cast<std::uint8_t>(top - costs.begin());
        const float bias = *top;
        for (auto& cost : costs) cost -= bias;
    }
    std::vector<std::uint8_t> path(frames.size());
    for (auto i = frames.size(); i-- > 0;) {
        path[i] = best;
        best = previous[i][best];
    }
    mergeVibrato(path, frames, reference);
    const auto originalKeys = path;
    const auto bendMarkers = bends::merge(path, audio, profile, visible);

    // Smooth short semitone detours within sustained vibrato. Keep
    // distinct attacks and legato runs with sustained new pitch centres.
    for (std::size_t start = 1, end; start < path.size(); start = end) {
        end = start + 1;
        while (end < path.size() && path[end] == path[start]) ++end;
        if (std::abs(path[start] - path[start-1]) != 1) continue;
        const bool returns = end < path.size() && path[end] == path[start-1];
        double continuity = 1;
        for (std::size_t j = start > 6 ? start - 6 : 0; j < start + 7; ++j)
            continuity = std::min(continuity, coherence(audio, j*kAnalysisHop));
        const bool sustained = start >= 44 &&
            std::all_of(path.data() + start - 44, path.data() + start, [&](auto n) { return n == path[start-1]; });
        if (sustained && ((returns && end - start < 20 && continuity > 0.35)
            || (continuity > 0.55 && end - start < 50)))
            std::fill_n(path.data() + start, end - start, path[start-1]);
    }

    std::vector<NoteObservation> notes;
    for (std::size_t start = 0, end; start < path.size(); start = end) {
        auto pitch = path[start];
        end = start + 1;
        float strength = evidence[start][pitch];
        while (end < path.size() && path[end] == pitch && !bendMarkers[end].newAttack) {
            strength = std::max(strength, evidence[end][pitch]);
            ++end;
        }
        if (!pitch || end - start < 9) continue;
        // A low string can dip by half a semitone on the attack.
        // Compare its upper partials against the previous pitch before
        // declaring a one-fret move.
        if (pitch < 60 && start && std::abs(pitch - path[start-1]) == 1) {
            const auto upperSupport = [&](int midi) {
                const auto fundamental = reference * std::exp2((midi - 69.0) / 12);
                double sum = 0;
                for (auto i = start; i < end; ++i)
                    for (const auto& peak : frames[i].peaks) {
                        const auto ratio = peak.hz / fundamental;
                        if (ratio > 1.9 && std::abs(ratio - std::round(ratio)) < 0.02 * ratio)
                            sum += peak.magnitude;
                    }
                return sum;
            };
            float current = 0, previousPitch = 0;
            for (auto i = start; i < end; ++i) {
                current += evidence[i][pitch];
                previousPitch += evidence[i][path[start-1]];
            }
            if (previousPitch > 0.75f * current &&
                upperSupport(path[start-1]) > 1.5 * upperSupport(pitch))
                pitch = path[start-1];
        }
        const auto hz = reference * std::exp2((pitch - 69.0) / 12);
        // Reject a weak isolated fragment of accompaniment when most
        // of its energy belongs to unrelated pitches. Do not apply the
        // test to quiet notes within a connected run.
        if (strength < 0.72f * scale && (!start || !path[start-1])
            && (end == path.size() || !path[end])) {
            double harmonic = 0, total = 0;
            for (auto i = start; i < end; ++i) {
                for (const auto& peak : frames[i].peaks) {
                    const auto ratio = peak.hz / hz;
                    const auto partial = std::round(ratio);
                    const double energy = peak.magnitude * peak.magnitude;
                    total += energy;
                    if (partial >= 1 && std::abs(ratio - partial) < 0.035 * partial)
                        harmonic += energy;
                }
            }
            if (harmonic < total * 0.65) continue;
        }
        const auto emit = [&](std::size_t from, std::size_t to) {
            NoteObservation note;
            note.pitchHz = hz;
            note.velocity = std::clamp(std::pow(strength / scale, 2.0), 0.1, 1.0);
            for (auto j = from; j < to; ++j)
                if (bendMarkers[j].steps) note.bendSemitones = bendMarkers[j].steps;
            if (note.bendSemitones > 0)
                note.bendTrace = bends::trace(audio, originalKeys, from, to, pitch, note.bendSemitones, reference);
            else {
                // The lower voice may win briefly before the target takes
                // over. Only join adjacent events if the rise spans the cut.
                const double baseHz = reference * std::exp2((pitch - 2 - 69.) / 12);
                auto source = from;
                if (!notes.empty() && notes.back().pitchHz == baseHz && notes.back().bendSemitones == 0 &&
                    notes.back().offsetSec == static_cast<double>(from) * hop &&
                    notes.back().offsetSec - notes.back().onsetSec < .2)
                    source = static_cast<std::size_t>(std::round(notes.back().onsetSec / hop));
                auto trace = bends::unison(frames, profile, visible, pitch - 2, source, from, to);
                if (!trace) {
                    auto first = source;
                    if (!notes.empty() && notes.back().offsetSec == static_cast<double>(from) * hop &&
                        ((notes.back().pitchHz == hz && !notes.back().bendSemitones) ||
                         (notes.back().pitchHz == baseHz && notes.back().bendSemitones == 2))) {
                        first = std::min(from, static_cast<std::size_t>(std::round(notes.back().onsetSec / hop)) + 24);
                    }
                    std::size_t onset = source;
                    trace = bends::maskedRise(frames, profile, visible, pitch - 2, first, from, to, onset);
                    if (trace && source == from && onset < from) {
                        notes.back().offsetSec = static_cast<double>(onset) * hop;
                        if (notes.back().bendTrace) {
                            auto shorter = std::make_shared<BendTrace>(*notes.back().bendTrace);
                            const auto prior = static_cast<std::size_t>(std::round(notes.back().onsetSec / hop));
                            shorter->cents.resize((onset - prior + BendTrace::stride - 1) / BendTrace::stride);
                            notes.back().bendTrace = std::move(shorter);
                        }
                        from = source = onset;
                    }
                }
                if (trace) {
                    if (source < from) {
                        note.velocity = notes.back().velocity;
                        notes.pop_back();
                        from = source;
                    }
                    note.pitchHz = baseHz;
                    note.bendSemitones = 2;
                    note.bendTrace = std::move(trace);
                }
            }
            note.onsetSec = static_cast<double>(from) * hop;
            note.offsetSec = static_cast<double>(to) * hop;
            notes.push_back(std::move(note));
        };
        auto from = start;
        constexpr std::size_t spacing = 20;
        for (auto i = start + spacing; i + spacing < end; ++i) {
            const auto c = coherence(audio, i * kAnalysisHop);
            if (c > (pitch < 60 ? 0.37 : 0.28)) continue;
            auto cut = i;
            double minimum = c;
            for (auto j = i + 1; j < i + 8 && j + spacing < end; ++j) {
                const auto candidate = coherence(audio, j * kAnalysisHop);
                if (candidate < minimum) {
                    minimum = candidate;
                    cut = j;
                }
            }
            // A changing period also breaks coherence. A verified bend
            // transition alone is not evidence of a second pick.
            if (bendMarkers[cut].changing) continue;
            auto power = [&](std::size_t centre) {
                double energy = 0;
                for (const auto x : audio.subspan(centre - 640, 1280)) energy += static_cast<double>(x)*x;
                return energy;
            };
            // A fading or muting string alone is not a fresh pick.
            if (power(cut * kAnalysisHop + 1600) < 0.55 * power(cut * kAnalysisHop - 1600)) continue;
            emit(from, cut);
            from = cut;
            i = cut + spacing - 1;
        }
        emit(from, end);
    }
    return notes;
}
} // namespace choralim::core::detail
