// SPDX-License-Identifier: Apache-2.0
#include "../core/libchoralim-core/src/lead_bends.hpp"
#include <choralim/core/guitar_profile.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace cc = choralim::core;

TEST_CASE("A dominant partial bridges brief gaps in a masked unison bend", "[lead][bend]")
{
    enum class Signal { rise, lone, held, jump, partial, returns, longGap };
    const auto signal = GENERATE(Signal::rise, Signal::lone, Signal::held, Signal::jump,
                                 Signal::partial, Signal::returns, Signal::longGap);
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<cc::FeatureFrame> frames(100);
    for (int i = 0; i < 100; ++i) {
        const auto peak = [&](int order, double interval, double level) {
            frames[static_cast<std::size_t>(i)].peaks.push_back({440.0 * order * std::exp2(interval / 12.0), level});
        };
        if (signal != Signal::lone) {
            peak(1, 2, .9);
            peak(2, 2, .8);
            peak(4, 2, .25);
        }
        double f = std::clamp((i - 10) * .10, 0., 2.);
        if (signal == Signal::held) f = 0;
        if (signal == Signal::jump) f = i < 15 ? 0. : 2.;
        if (signal == Signal::partial) f = std::min(f, 1.5);
        if (signal == Signal::returns && i > 38) f = 0;
        if (i == 18 || i == 19 || (signal == Signal::longGap && i >= 20 && i <= 23)) continue;
        peak(3, f, 1.);
        if (i < 16 || i > 22) peak(4, f, .4);
    }
    std::size_t onset = 32;
    const auto trace = cc::detail::bends::maskedRise(frames, profile, {}, 69, 0, 32, frames.size(), onset);
    REQUIRE(static_cast<bool>(trace) == (signal == Signal::rise));
    if (trace) {
        REQUIRE(onset < 32);
        REQUIRE(trace->cents.size() == (frames.size() - onset + cc::BendTrace::stride - 1) / cc::BendTrace::stride);
        REQUIRE(trace->cents.back() == 200);
    } else CHECK(onset == 32);
}
