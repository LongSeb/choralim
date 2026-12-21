// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cmath>
#include <span>
#include <vector>

namespace choralim::app {
// Select one attack per interval so short bursts cannot consume the entire
// image budget. Audio samples and scores remain local to the decoder worker.
inline std::vector<double> reviewTimes(std::span<const float> audio, double rate)
{
    if (audio.empty() || !(rate >= 8000 && rate <= 384000)) return {};
    const auto duration = static_cast<double>(audio.size()) / rate;
    const auto count = static_cast<std::size_t>(std::clamp(std::ceil(duration * 4), 1., 32.));
    const auto step = duration / static_cast<double>(count);
    const auto block = static_cast<std::size_t>(rate * .01);
    std::vector<double> times(count), peaks(count);
    for (std::size_t i = 0; i < count; ++i)
        times[i] = (static_cast<double>(i) + .5) * step;
    double prior = 0;
    for (std::size_t i = 0; i + block <= audio.size(); i += block) {
        double power = 0;
        for (auto sample : audio.subspan(i,block))
            power += static_cast<double>(sample) * sample;
        const auto time = static_cast<double>(i) / rate;
        const auto bin = std::min(static_cast<std::size_t>(time / step), count - 1);
        const auto score = std::sqrt(power) - prior;
        prior = .6 * prior + .4 * std::sqrt(power);
        if (score > peaks[bin] && time + .04 < static_cast<double>(bin + 1) * step) {
            peaks[bin] = score;
            times[bin] = time + .015;
        }
    }
    return times;
}
} // namespace choralim::app
