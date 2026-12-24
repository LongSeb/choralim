// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <span>
#include <vector>

namespace choralim::app {
namespace practice_speed {

using Stereo = std::array<std::vector<float>, 2>;
using Frame = std::array<float, 2>;

// Resample to speed * frames before restoring the duration with WSOLA. At
// slow speeds the new Nyquist limit is lower, even for integral read steps.
class Resampler {
public:
    explicit Resampler(double speed) : step_(1.0 / speed), kernels_(phases + 1)
    {
        const double cutoff = 0.90 * std::min(speed, 1.0);
        for (std::size_t p = 0; p <= phases; ++p) {
            auto& kernel = kernels_[p];
            double sum = 0;
            for (std::size_t i = 0; i < kernel.size(); ++i) {
                const double x = static_cast<double>(i) - (radius - 1) - static_cast<double>(p) / phases;
                const double a = std::numbers::pi * x;
                const double window = 0.42 + 0.5 * std::cos(a / radius) + 0.08 * std::cos(2 * a / radius);
                const double value = window * (x == 0 ? cutoff : std::sin(cutoff * a) / a);
                kernel[i] = static_cast<float>(value);
                sum += value;
            }
            for (auto& weight : kernel)
                weight /= static_cast<float>(sum);
        }
    }

    Frame read(const Stereo& source, std::size_t index) const noexcept
    {
        const double pos = static_cast<double>(index) * step_;
        const auto center = static_cast<std::size_t>(pos);
        const auto& kernel = kernels_[static_cast<std::size_t>((pos - center) * phases + 0.5)];
        const auto size = source[0].size();
        Frame result{};
        if (center >= radius - 1 && center + radius < size) {
            const auto start = center - (radius - 1);
            // Independent accumulators let the compiler vectorize the FIR
            // without enabling fast-math for the rest of the app.
            std::array<float, 4> left{}, right{};
            for (std::size_t i = 0; i < kernel.size(); i += 4) {
                for (std::size_t j = 0; j < 4; ++j) {
                    left[j] += source[0][start + i + j] * kernel[i + j];
                    right[j] += source[1][start + i + j] * kernel[i + j];
                }
            }
            for (std::size_t i = 0; i < 4; ++i) {
                result[0] += left[i];
                result[1] += right[i];
            }
        } else {
            for (std::size_t i = 0; i < kernel.size(); ++i) {
                const auto j = std::clamp(center + i, radius - 1, size + radius - 2) - (radius - 1);
                result[0] += source[0][j] * kernel[i];
                result[1] += source[1][j] * kernel[i];
            }
        }
        return result;
    }

private:
    static constexpr std::size_t radius = 24, phases = 512;
    double step_;
    std::vector<std::array<float, 2 * radius>> kernels_;
};

// Evaluate both channels together. A mono sum would lose an anti-phase
// signal, and choosing independent lags would move the stereo image.
inline std::size_t match(std::span<const Frame> tail, const Frame* candidates,
                         std::size_t count, std::size_t target)
{
    const auto hop = tail.size();
    auto best = target;
    double bestScore = -2;
    const auto score = [&](std::size_t lag, std::size_t stride) {
        const Frame* next = candidates + lag;
        float dot = 0, energy = 0;
        for (std::size_t i = 0; i < hop; i += stride) {
            const auto& a = tail[i];
            const auto& b = next[i];
            dot += a[0] * b[0] + a[1] * b[1];
            energy += a[0] * a[0] + a[1] * a[1] + b[0] * b[0] + b[1] * b[1];
        }
        // The distance term breaks ties in silence and limits timing jitter
        // on sustained signals with many equally good matches.
        const double distance = (static_cast<double>(lag) - target) / hop;
        const double value = 2.0 * dot / (energy + 1e-16) - 0.04 * distance * distance;
        if (value > bestScore) {
            bestScore = value;
            best = lag;
        }
    };

    // Bound the coarse work even at high sample rates, then refine the
    // winning neighborhood to single-sample precision.
    const auto step = 1 + hop / 200;
    for (std::size_t lag = 0; lag < count; lag += step)
        score(lag, 1 + hop / 96);
    const auto first = best > step ? best - step : 0;
    const auto end = std::min(count, best + step + 1);
    bestScore = -2;
    for (auto lag = first; lag < end; ++lag)
        score(lag, 1 + hop / 384);
    return best;
}

} // namespace practice_speed

/// Offline only. Pass a disposable playback copy, never the capture or an
/// active transport buffer. The transport reads at speed, so this shifts
/// pitch by 1/speed while retaining the original project sample positions.
inline void compensatePlaybackSpeed(std::array<std::vector<float>, 2>& stereo, double rate, double speed)
{
    using namespace practice_speed;
    const auto frames = stereo[0].size();
    if (!std::isfinite(speed) || speed == 1.0 || !std::isfinite(rate) || rate < 1 || rate > 384000
        || stereo[1].size() != frames)
        return;
    speed = std::clamp(speed, 0.5, 1.5);
    const auto length = static_cast<std::size_t>(std::llround(frames * speed));
    if (length < 128) // Too short for four 32-sample hops.
        return;

    // Two 20 ms halves per grain and up to 11 ms of search on either
    // side, measured in the source recording's clock.
    const auto hop = std::clamp(static_cast<std::size_t>(std::llround(0.020 * rate * speed)),
                                std::size_t{32}, length / 4);
    const auto search = hop * 11 / 20;
    const Resampler resample(speed);
    std::vector<Frame> window(2 * (hop + search)), tail(hop);
    std::vector<float> fade(hop);
    for (std::size_t i = 0; i < hop; ++i)
        fade[i] = static_cast<float>(0.5 - 0.5 * std::cos(std::numbers::pi * i / (hop - 1)));

    std::size_t loaded = 0;
    for (std::size_t out = 0; out < frames; out += hop) {
        // Anchor each grain's center to absolute project time so matching
        // errors cannot accumulate. Allow a partial final grain.
        const auto center = static_cast<std::size_t>(std::llround((out + hop) * speed));
        const auto last = length - std::min(2 * hop, frames - out);
        const auto target = std::min(last, center > hop ? center - hop : 0);
        const auto low = target > search ? target - search : 0;
        const auto high = std::min(last, target + search);
        const auto base = std::min(low, length - window.size());

        // Only resample new frames. This window looks at least one hop
        // plus the FIR radius ahead of writes, or contains the entire
        // remaining input. Scratch storage is independent of take length.
        if (loaded > base && loaded < base + window.size())
            std::move(window.end() - (loaded - base), window.end(), window.begin());
        for (auto i = std::max(base, loaded); i < base + window.size(); ++i)
            window[i - base] = resample.read(stereo, i);
        loaded = base + window.size();

        const Frame* grain = window.data() + (low - base);
        const auto count = std::min(hop, frames - out);
        if (out != 0)
            grain += match(std::span(tail).first(count), grain, high - low + 1, target - low);
        for (std::size_t i = 0; i < count; ++i) {
            const float mix = out == 0 ? 1.0f : fade[i];
            for (std::size_t c = 0; c < 2; ++c)
                stereo[c][out + i] = tail[i][c] * (1 - mix) + grain[i][c] * mix;
        }
        if (frames - out > hop)
            std::copy_n(grain + hop, std::min(hop, frames - out - hop), tail.begin());
    }
}

} // namespace choralim::app
