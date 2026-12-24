// SPDX-License-Identifier: Apache-2.0

#include "TabGuitar.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

namespace {

using choralim::app::TabVoice;
using choralim::app::renderTabGuitar;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr float gap = std::numeric_limits<float>::quiet_NaN();

double rms(std::span<const float> block)
{
    double power = 0;
    for (float sample : block) power += sample * sample;
    return std::sqrt(power / block.size());
}

// Measure one spectral line after linear playback resampling. A tapered window
// isolates the fundamental even when the test interval spans fractional periods.
double amplitude(std::span<const float> channel, double rate, double speed,
                 double projectTime, double hz)
{
    const auto length = static_cast<std::size_t>(rate * 0.12);
    double real = 0, imag = 0;
    for (std::size_t i = 0; i < length; ++i) {
        const double position = projectTime * rate + speed * i;
        const auto j = static_cast<std::size_t>(position);
        const double sample = std::lerp(channel[j], channel[j + 1], position - j);
        const double window = 1 - std::cos(2 * std::numbers::pi * i / length);
        const double phase = 2 * std::numbers::pi * hz * i / rate;
        real += window * sample * std::cos(phase);
        imag += window * sample * std::sin(phase);
    }
    return 2 * std::hypot(real, imag) / length;
}

} // namespace

TEST_CASE("Tab guitar preserves project frame boundaries and rests", "[tab-guitar]")
{
    const std::array voices{TabVoice{0.125, 0.375, 69, 0.75, 0, 1}};
    for (const auto rate : {44100u, 48000u}) {
        const auto rendered = renderTabGuitar(voices, rate, rate / 2, 1);
        REQUIRE(rendered == renderTabGuitar(voices, rate, rate / 2, 1));
        for (const auto& channel : rendered) {
            REQUIRE(channel.size() == rate / 2);
            const auto block = std::span(channel);
            const auto start = static_cast<std::size_t>(std::ceil(rate * 0.125));
            const auto end = static_cast<std::size_t>(std::ceil(rate * 0.375));
            CHECK(rms(block.first(start + 1)) == 0);
            CHECK(rms(block.subspan(start, end - start)) > 0.02);
            CHECK(rms(block.subspan(end - 1)) == 0);
        }
    }
    const auto clipped = renderTabGuitar(voices, 48000, 10000, 1);
    CHECK(rms(clipped[0]) > 0);
    CHECK(clipped[0].back() == 0);
    CHECK(renderTabGuitar(voices, 48000, 0, 1)[1].empty());
    CHECK(rms(renderTabGuitar({}, 48000, 1000, 1)[0]) == 0);
}

TEST_CASE("Tab guitar pitch survives transport speed changes", "[tab-guitar]")
{
    const std::array voices{TabVoice{0, 0.7, 69.5, 0.8, 0, 2}};
    const double hz = 440 * std::exp2(0.5 / 12);
    for (double speed : {0.5, 0.75, 1.0, 1.25, 1.5}) {
        CAPTURE(speed);
        const auto out = renderTabGuitar(voices, 44100, 30870, speed);
        const auto line = [&](double frequency) {
            return amplitude(out[0], 44100, speed, 0.08, frequency);
        };
        CHECK(line(hz) > 0.055);
        CHECK(line(hz) > 5 * line(hz - 17));
        CHECK(line(hz) > 5 * line(hz + 17));
        CHECK(line(2 * hz) > 0.015);
    }
}

TEST_CASE("Tab guitar follows relative bend traces, gaps and scalar fallback", "[tab-guitar]")
{
    std::array voices{TabVoice{0.125, 1.125, 69, 1, 2, 1,
                               {0, gap, 1200, 1200, 0}, 0.2}};
    const auto measured = renderTabGuitar(voices, 48000, 54000, 0.5);
    // The gap lies halfway through a one-octave test sweep.
    CHECK(amplitude(measured[0], 48000, 0.5, 0.295, 440 * std::sqrt(2.0)) > 0.025);
    CHECK(amplitude(measured[0], 48000, 0.5, 0.56, 880) > 0.03);
    CHECK(amplitude(measured[0], 48000, 0.5, 0.56, 440) < 0.001);
    CHECK(amplitude(measured[0], 48000, 0.5, 0.95, 440) > 0.009);

    voices[0].bendCents = {gap, gap};
    const auto fallback = renderTabGuitar(voices, 48000, 54000, 1);
    CHECK(amplitude(fallback[0], 48000, 1, 0.5, 440 * std::exp2(2.0 / 12)) > 0.06);
    voices[0].bendCents = {1200};
    voices[0].bendStepSec = missing;
    CHECK(fallback == renderTabGuitar(voices, 48000, 54000, 1));
}

TEST_CASE("Tab guitar suppresses partials above the project Nyquist limit", "[tab-guitar]")
{
    // At half speed the 880 Hz test fundamental occupies 1760 Hz in the
    // project. The third partial would fold to about 2720 Hz at 8 kHz.
    const std::array voices{TabVoice{0, 0.4, 81, 1, 0, 1}};
    const auto out = renderTabGuitar(voices, 8000, 3200, 0.5);
    CHECK(amplitude(out[0], 8000, 1, 0.04, 1760) > 0.08);
    CHECK(amplitude(out[0], 8000, 1, 0.04, 2720) < 0.001);
}

TEST_CASE("Tab guitar velocity, string and palm muting affect an isolated pluck", "[tab-guitar]")
{
    std::array voices{TabVoice{0, 0.6, 64, 1, 0, 1}};
    const auto loud = renderTabGuitar(voices, 48000, 28800, 1);
    CHECK(rms(loud[1]) > rms(loud[0]));
    voices[0].velocity = 0.25;
    const auto quiet = renderTabGuitar(voices, 48000, 28800, 1);
    CHECK(rms(loud[0]) > 2 * rms(quiet[0]));
    voices[0].velocity = 1;
    voices[0].stringNumber = 3;
    const auto fretted = renderTabGuitar(voices, 48000, 28800, 1);
    const auto color = [](const auto& stereo) {
        return amplitude(stereo[0], 48000, 1, 0.05, 3 * 329.63)
             / amplitude(stereo[0], 48000, 1, 0.05, 329.63);
    };
    CHECK(std::abs(color(loud) - color(fretted)) > 0.05);
    voices[0].palmMuted = true;
    const auto muted = renderTabGuitar(voices, 48000, 28800, 1);
    CHECK(rms(std::span(muted[0]).first(2000)) > 0.01);
    CHECK(rms(std::span(muted[0]).last(12000)) < 0.02 * rms(std::span(fretted[0]).last(12000)));
}

TEST_CASE("Tab guitar sums overlapping inputs and limits dense peaks", "[tab-guitar]")
{
    std::vector<TabVoice> voices(1, TabVoice{0, 0.125, 69, 0.15, 0, 1});
    const auto one = renderTabGuitar(voices, 48000, 6000, 1);
    voices.resize(2, voices.front());
    const auto two = renderTabGuitar(voices, 48000, 6000, 1);
    CHECK(rms(two[0]) == 2 * rms(one[0]));
    voices.resize(96, voices.front());
    const auto dense = renderTabGuitar(voices, 48000, 6000, 1);
    for (const auto& channel : dense) {
        CHECK(*std::max_element(channel.begin(), channel.end()) > 0.9f);
        CHECK(std::all_of(channel.begin(), channel.end(), [](float s) {
            return std::isfinite(s) && std::abs(s) <= 0.981f;
        }));
    }
}

TEST_CASE("Tab guitar rejects malformed voices before frame conversion", "[tab-guitar]")
{
    const std::array voices{
        TabVoice{missing, 1, 69, 1}, TabVoice{0, missing, 69, 1},
        TabVoice{0, 1, missing, 1}, TabVoice{0, 1, 69, missing},
        TabVoice{0, 1, 69, 0}, TabVoice{1e200, 1e300, 69, 1},
        TabVoice{0.02, 0.01, 69, 1}, TabVoice{-0.01, 0.01, 69, 1}};
    CHECK(rms(renderTabGuitar(voices, 48000, 4800, 1)[0]) == 0);
    const std::array valid{TabVoice{0, 1e300, 69, 2, missing, -1}};
    CHECK(rms(renderTabGuitar(valid, missing, 4800, 1)[0]) == 0);
    CHECK(rms(renderTabGuitar(valid, 48000, 4800, missing)[0]) > 0);
}
