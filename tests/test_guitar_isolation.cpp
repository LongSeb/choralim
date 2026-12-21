// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/guitar_isolation.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

using choralim::core::isolateGuitar;

#ifndef CHORALIM_ENABLE_ONNX
TEST_CASE("Guitar isolation reports unavailable inference in DSP-only builds", "[isolation]")
{
    constexpr std::array samples{0.1f, -0.1f};
    CHECK_THROWS_AS(isolateGuitar(samples, "guitar.onnx"), std::runtime_error);
    CHECK_THROWS_AS(isolateGuitar(samples, samples, "guitar.onnx"), std::runtime_error);
}
#else
TEST_CASE("Guitar isolation rejects invalid channels and unrelated models", "[isolation][onnx]")
{
    const auto dir = std::filesystem::path(CHORALIM_ONNX_TEST_FIXTURE_DIR);
    const auto fixture = dir / "static.onnx";
    REQUIRE(std::filesystem::is_regular_file(fixture));
    constexpr std::array samples{0.1f, -0.1f};
    constexpr std::array invalid{0.f, std::numeric_limits<float>::quiet_NaN()};
    constexpr std::array infinite{std::numeric_limits<float>::infinity(), 0.f};
    CHECK_THROWS_AS(isolateGuitar({}, fixture), std::invalid_argument);
    CHECK_THROWS_AS(isolateGuitar(samples, {}, fixture), std::invalid_argument);
    CHECK_THROWS_AS(isolateGuitar(invalid, fixture), std::invalid_argument);
    CHECK_THROWS_AS(isolateGuitar(samples, infinite, fixture), std::invalid_argument);
    CHECK_THROWS_AS(isolateGuitar(samples, {}), std::invalid_argument);
    CHECK_THROWS_AS(isolateGuitar(samples, dir / "missing.onnx"), std::runtime_error);
    CHECK_THROWS_AS(isolateGuitar(samples, fixture), std::runtime_error);
}

TEST_CASE("Guitar isolation preserves the timeline without amplifying silence", "[isolation][onnx]")
{
    // Even a non-separator fixture suffices here. Near-silence bypasses inference.
    const auto fixture = std::filesystem::path(CHORALIM_ONNX_TEST_FIXTURE_DIR) / "static.onnx";
    const std::vector<float> silence(48001);
    auto bleed = silence;
    bleed[24000] = 1.e-9f;
    CHECK(isolateGuitar(silence, fixture) == silence);
    CHECK(isolateGuitar(bleed, silence, fixture) == silence);
}

#ifdef CHORALIM_TEST_GUITAR_MODEL
TEST_CASE("Stereo guitar isolation keeps quiet plucks aligned across overlapping chunks", "[isolation][onnx]")
{
    // A full chunk is 374400 samples at 48 kHz. The second starts at 280800.
    // Cover a single prediction, the overlap, and the final padded prediction.
    std::vector<float> left(384001), right(left.size());
    constexpr std::array<std::size_t, 3> attacks{24000, 318000, 373000};
    for (const auto start : attacks) {
        for (std::size_t i = 0; i < 24000 && start + i < left.size(); ++i) {
            const double t = static_cast<double>(i) / 48000;
            const double phase = 2 * std::numbers::pi * 220 * t;
            left[start + i] = static_cast<float>(.008 * std::exp(-7 * t) *
                (std::sin(phase) + .45 * std::sin(2 * phase) + .25 * std::sin(3 * phase)));
            right[start + i] = .8f * left[start + i];
        }
    }
    const auto stem = isolateGuitar(left, right, CHORALIM_TEST_GUITAR_MODEL);
    REQUIRE(stem.size() == left.size());
    REQUIRE(std::ranges::all_of(stem, [](float x) { return std::isfinite(x) && std::abs(x) < .03f; }));
    for (const auto start : attacks) {
        CAPTURE(start);
        double cross = 0, source = 0, estimate = 0;
        for (std::size_t i = start; i < start + 9600; ++i) {
            source += left[i] * left[i];
            estimate += stem[i] * stem[i];
            cross += stem[i] * left[i];
        }
        CHECK(estimate > .01 * source);
        CHECK(cross > .6 * std::sqrt(source * estimate));
    }
}
#endif
#endif
