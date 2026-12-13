// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/transcription.hpp>
#include <choralim/core/tuning.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace cc = choralim::core;

TEST_CASE("Offline E4 keeps alternate fingerings when overtone patterns overlap", "[transcription]")
{
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    for (auto& string : profile.strings)
        string.calibrated = true;
    // The G and D strings have similar predicted B at E4. They should both
    // remain available to the editor when there is no surrounding phrase.
    constexpr std::array<int, 4> frets{0, 5, 9, 14};
    for (std::uint8_t string = 1; string <= frets.size(); ++string) {
        const auto fret = frets[string - 1];
        CAPTURE(static_cast<int>(string), fret);
        std::vector<float> audio(cc::kAnalysisRate);
        for (int n = 1; n <= 12; ++n) {
            const double hz = profile.predictPartialHz(string, fret, n);
            for (int i = 0; i < 3 * cc::kAnalysisRate / 4; ++i) {
                const double t = static_cast<double>(i) / cc::kAnalysisRate;
                const double level = (1 - std::exp(-2000 * t)) * std::exp(-(1.5 + n * 0.2) * t);
                audio[i + cc::kAnalysisRate / 5] += static_cast<float>(
                    0.2 * level * std::sin(2 * std::numbers::pi * hz * t) / n);
            }
        }
        const auto take = cc::transcribeGuitar(audio, profile);
        REQUIRE(take.notes.size() == 1);
        if (string == 1) {
            // E4 can also be played at fret 5 on the B string. A preset
            // alone should not hide that uncertainty from the editor.
            const auto preset = cc::transcribeGuitar(audio, cc::makeDefaultGuitarProfile(cc::Tuning{}));
            REQUIRE(preset.notes.size() == 1);
            const auto& guess = preset.notes.front();
            CHECK(guess.position.confidence < 0.85);
            CHECK(std::ranges::any_of(guess.alternatives, [](const auto& p) {
                return p.stringNumber == 2 && p.fret == 5 && p.confidence > 0;
            }));
        }
        const auto& entry = take.notes.front();
        CHECK(entry.note.attackHfRatioDb.has_value());
        REQUIRE(entry.note.fletcherB.has_value());
        CHECK(std::abs(*entry.note.fletcherB / profile.predictFletcherB(string, fret) - 1) < 0.15);
        CHECK(entry.alternatives.size() == 3);
        if (string <= 2) {
            CHECK(entry.position.stringNumber == string);
            CHECK(entry.position.fret == fret);
        } else {
            const auto available = [&](int s) {
                const auto matches = [&](const auto& p) {
                    return p.stringNumber == s && p.fret == frets[s - 1];
                };
                return matches(entry.position) || std::ranges::any_of(entry.alternatives, matches);
            };
            CHECK(available(3));
            CHECK(available(4));
            CHECK(entry.position.confidence < 0.85);
        }
    }
}

TEST_CASE("Offline transcription distinguishes silence from invalid input", "[transcription]")
{
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(cc::kAnalysisRate / 4);
    const auto silent = cc::transcribeGuitar(audio, profile);
    CHECK(silent.provider == "dsp");
    CHECK(silent.rejectedCandidates == 0);
    CHECK(silent.notes.empty());
    CHECK_THROWS(cc::transcribeGuitar(audio, profile, "missing-network.onnx"));
    CHECK_THROWS_AS(cc::transcribeGuitar({}, profile), std::invalid_argument);
    audio[100] = std::numeric_limits<float>::quiet_NaN();
    CHECK_THROWS_AS(cc::transcribeGuitar(audio, profile), std::invalid_argument);
    audio[100] = 0;
    profile.strings.pop_back();
    CHECK_THROWS_AS(cc::transcribeGuitar(audio, profile), std::invalid_argument);
}

TEST_CASE("Offline Drop A pluck stays on string seven and ends inside the take", "[transcription]")
{
    const auto tuning = cc::Tuning::fromPreset("drop-a-7");
    const auto profile = cc::makeDefaultGuitarProfile(tuning);
    REQUIRE(profile.strings.size() == 7);
    const double hz = tuning.stringSpec(7).targetHz;
    constexpr auto start = cc::kAnalysisRate / 5;
    // Deliberately end between hops while the lowest string is still sounding.
    std::vector<float> audio(cc::kAnalysisRate + 37);
    for (std::size_t i = start; i < audio.size(); ++i) {
        const double t = static_cast<double>(i - start) / cc::kAnalysisRate;
        const double phase = 2.0 * std::numbers::pi * hz * t;
        for (int n = 1; n <= 8; ++n)
            audio[i] += static_cast<float>(0.3 * std::exp(-1.5 * t) * std::sin(n * phase) / n);
    }
    const auto take = cc::transcribeGuitar(audio, profile);
    REQUIRE(take.notes.size() == 1);
    const auto& event = take.notes.front();
    CHECK(std::abs(event.note.onsetSec - 0.20) <= 0.05);
    CHECK(event.note.offsetSec > event.note.onsetSec);
    CHECK(event.note.offsetSec <= static_cast<double>(audio.size()) / cc::kAnalysisRate);
    CHECK(std::abs(1200 * std::log2(event.note.pitchHz / hz)) < 50);
    CHECK(event.position.stringNumber == 7);
    CHECK(event.position.fret == 0);
    CHECK(event.position.confidence > 0);
    CHECK(event.position.confidence <= 1);
    CHECK(event.alternatives.empty());
}
