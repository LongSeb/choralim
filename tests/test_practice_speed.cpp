// SPDX-License-Identifier: Apache-2.0

#include "PracticeSpeed.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <vector>

namespace {

using Stereo = std::array<std::vector<float>, 2>;
using choralim::app::compensatePlaybackSpeed;

Stereo probe(std::size_t frames, double rate, double frequency)
{
    Stereo audio{std::vector<float>(frames), std::vector<float>(frames)};
    for (std::size_t i = 0; i < frames; ++i) {
        const double phase = 2 * std::numbers::pi * frequency * i / rate;
        audio[0][i] = static_cast<float>(0.5 * std::sin(phase));
        audio[1][i] = static_cast<float>(0.5 * std::cos(phase));
    }
    return audio;
}

// Interpolate rising zero crossings away from the two FIR boundaries.
double measuredHz(const std::vector<float>& channel, double effectiveRate)
{
    double first = 0, last = 0;
    int crossings = 0;
    for (std::size_t i = 128; i + 128 < channel.size(); ++i) {
        const double a = channel[i - 1], b = channel[i];
        if (a <= 0 && b > 0) {
            last = static_cast<double>(i) - b / (b - a);
            if (++crossings == 1)
                first = last;
        }
    }
    REQUIRE(crossings > 1);
    return (crossings - 1) * effectiveRate / (last - first);
}

} // namespace

TEST_CASE("Practice speed restores pitch at the transport clock and preserves stereo phase", "[practice]")
{
    for (const auto rate : {44100.0, 48000.0, 96000.0}) {
        const auto frames = static_cast<std::size_t>(rate) + 17;
        for (const auto speed : {0.5, 0.73, 1.17, 1.5}) {
            CAPTURE(rate, speed);
            constexpr double hz = 317.3;
            auto audio = probe(frames, rate, hz);
            compensatePlaybackSpeed(audio, rate, speed);
            for (const auto& channel : audio) {
                REQUIRE(channel.size() == frames);
                CHECK(std::abs(measuredHz(channel, rate * speed) - hz) < 0.002 * hz);
            }
            // A relative phase shift or a dropout perturbs the radius of
            // this quadrature pair, even if both frequencies still match.
            double error = 0;
            for (std::size_t i = 128; i + 128 < frames; ++i) {
                const double power = audio[0][i] * audio[0][i] + audio[1][i] * audio[1][i];
                error += std::abs(power - 0.25);
            }
            CHECK(error / frames < 0.001);
        }
    }
}

TEST_CASE("Practice speed matches low-frequency anti-phase signals without summing to mono", "[practice]")
{
    for (const auto speed : {0.5, 1.5}) {
        auto audio = probe(48000, 48000, 61.3);
        std::transform(audio[0].begin(), audio[0].end(), audio[1].begin(), [](float x) { return -x; });
        compensatePlaybackSpeed(audio, 48000, speed);
        CHECK(std::abs(measuredHz(audio[0], 48000 * speed) - 61.3) < 0.2);
        CHECK(std::equal(audio[0].begin(), audio[0].end(), audio[1].begin(),
                         [](float l, float r) { return l == -r; }));
    }
}

TEST_CASE("Practice speed rejects frequencies that would alias at half speed", "[practice]")
{
    auto audio = probe(48000, 48000, 16000);
    compensatePlaybackSpeed(audio, 48000, 0.5);
    for (const auto& channel : audio)
        CHECK(std::all_of(channel.begin() + 128, channel.end() - 128,
                          [](float x) { return std::abs(x) < 0.001f; }));
}

TEST_CASE("Practice speed keeps a late signal on the project timeline and the silent channel silent", "[practice]")
{
    constexpr std::size_t rate = 44100, onset = 4 * rate;
    for (const auto speed : {0.5, 0.81, 1.5}) {
        auto audio = probe(5 * rate, rate, 713);
        std::fill(audio[0].begin(), audio[0].end(), 0.0f);
        std::fill_n(audio[1].begin(), onset, 0.0f);
        compensatePlaybackSpeed(audio, rate, speed);
        const auto start = std::find_if(audio[1].begin(), audio[1].end(), [](float x) { return std::abs(x) > 0.1f; });
        CHECK(std::abs(static_cast<double>(start - audio[1].begin()) - onset) < 0.025 * rate);
        CHECK(std::all_of(audio[0].begin(), audio[0].end(), [](float x) { return x == 0; }));
    }
}

TEST_CASE("Practice speed bypasses unity and invalid input and bounds extreme speeds", "[practice]")
{
    const auto original = probe(2501, 48000, 701);
    auto audio = original;
    compensatePlaybackSpeed(audio, 48000, 1);
    CHECK(audio == original);
    compensatePlaybackSpeed(audio, 48000, std::numeric_limits<double>::quiet_NaN());
    compensatePlaybackSpeed(audio, std::numeric_limits<double>::infinity(), 0.5);
    compensatePlaybackSpeed(audio, 0, 1.5);
    CHECK(audio == original);
    audio[1].pop_back();
    const auto unequal = audio;
    compensatePlaybackSpeed(audio, 48000, 0.5);
    CHECK(audio == unequal);
    for (double speed : {0.0, 2.0}) {
        audio = original;
        auto expected = original;
        compensatePlaybackSpeed(audio, 48000, speed);
        compensatePlaybackSpeed(expected, 48000, std::clamp(speed, 0.5, 1.5));
        CHECK(audio == expected);
    }
}

TEST_CASE("Practice speed covers short buffers and partial final grains without level changes on DC", "[practice]")
{
    for (auto frames : {0u, 1u, 85u, 127u, 128u, 255u, 256u, 1441u, 4801u, 11521u}) {
        for (double speed : {0.5, 0.755, 1.5}) {
            CAPTURE(frames, speed);
            Stereo audio{std::vector<float>(frames, 0.25f), std::vector<float>(frames, -0.25f)};
            compensatePlaybackSpeed(audio, 48000, speed);
            for (std::size_t c = 0; c < 2; ++c) {
                REQUIRE(audio[c].size() == frames);
                const float expected = c == 0 ? 0.25f : -0.25f;
                CHECK(std::all_of(audio[c].begin(), audio[c].end(),
                                  [expected](float x) { return std::abs(x - expected) < 1e-6f; }));
            }
        }
    }
}
