// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/transcription.hpp>
#include "../core/libchoralim-core/src/transcription_line.hpp"
#include <choralim/core/fretboard_solver.hpp>
#include <choralim/core/tuning.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace cc = choralim::core;

namespace {

constexpr double kTwoPi = 2.0 * std::numbers::pi;

constexpr std::array<double, 12> kStandardPartials{
    1.00, 0.50, 0.333, 0.25, 0.20, 0.167, 0.143, 0.125, 0.111, 0.10, 0.091, 0.083
};

constexpr std::array<double, 12> kBrightPartials{
    1.00, 1.35, 1.05, 0.55, 0.50, 0.42, 0.36, 0.28, 0.24, 0.19, 0.15, 0.12
};

std::size_t toSamples(double seconds)
{
    return static_cast<std::size_t>(std::lround(seconds * cc::kAnalysisRate));
}

double centsDelta(double actualHz, double expectedHz)
{
    return 1200.0 * std::log2(actualHz / expectedHz);
}

void addStringPluck(std::span<float> audio, const cc::GuitarProfile& profile,
                    std::uint8_t stringNumber, int fret, double onsetSec, double offsetSec,
                    double amplitude, std::span<const double> partialWeights,
                    bool addBodyResonances = false)
{
    const auto start = toSamples(onsetSec);
    const auto stop = std::min(audio.size(), toSamples(offsetSec));
    const double duration = std::max(0.0, offsetSec - onsetSec);
    for (std::size_t i = start; i < stop; ++i) {
        const double t = static_cast<double>(i - start) / cc::kAnalysisRate;
        const double attack = 1.0 - std::exp(-1400.0 * t);
        const double release = (duration > 0.015 && t > duration - 0.015)
            ? std::max(0.0, (duration - t) / 0.015) : 1.0;
        double value = 0.0;
        for (std::size_t n = 1; n <= partialWeights.size(); ++n) {
            const double hz = profile.predictPartialHz(stringNumber, fret, static_cast<int>(n));
            const double decay = std::exp(-(1.8 + 0.14 * static_cast<double>(n)) * t);
            value += partialWeights[n - 1] * decay * std::sin(kTwoPi * hz * t);
        }
        if (addBodyResonances) {
            // Weak, quickly damped low-Q body resonances (~A0 and ~T1) with
            // slight frequency spread so they do not form a locked string comb.
            const double a0 = 0.16 * std::exp(-22.0 * t)
                * (std::sin(kTwoPi * 102.5 * t) + 0.85 * std::sin(kTwoPi * 107.0 * t));
            const double t1 = 0.13 * std::exp(-26.0 * t)
                * (std::sin(kTwoPi * 181.5 * t) + 0.85 * std::sin(kTwoPi * 187.5 * t));
            value += a0 + t1;
        }
        audio[i] += static_cast<float>(amplitude * attack * release * value);
    }
}

} // namespace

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

TEST_CASE("Local hand regions distinguish E4 plucks without filling tracking gaps",
          "[transcription][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(toSamples(3.0));
    addStringPluck(audio, profile, 2, 5, 0.2, 0.65, 0.16, kStandardPartials);
    addStringPluck(audio, profile, 2, 5, 1.2, 1.65, 0.16, kStandardPartials);
    addStringPluck(audio, profile, 3, 9, 2.2, 2.65, 0.16, kStandardPartials);
    const std::array hints{cc::FretHint{2.22, 10.25, 0.95}, cc::FretHint{0.19, 4.0, 0.95}};
    const auto baseline = cc::transcribeGuitar(audio, profile);
    const auto guided = cc::transcribeGuitar(audio, profile, {}, 0, hints);
    REQUIRE(baseline.notes.size() == 3);
    REQUIRE(guided.notes.size() == baseline.notes.size());
    CHECK(guided.rejectedCandidates == baseline.rejectedCandidates);
    for (std::size_t i = 0; i < guided.notes.size(); ++i) {
        const auto& before = baseline.notes[i];
        const auto& after = guided.notes[i];
        CAPTURE(i, before.position.stringNumber, before.position.confidence,
                after.position.stringNumber, after.position.confidence);
        CHECK(std::abs(centsDelta(after.note.pitchHz, cc::Tuning::midiToHz(64))) < 30);
        CHECK(after.note.pitchHz == before.note.pitchHz);
        CHECK(after.note.onsetSec == before.note.onsetSec);
        REQUIRE(after.note.fletcherB.has_value());
        CHECK(after.note.fletcherB == before.note.fletcherB);
        CHECK_FALSE(after.note.fretPrior.has_value());
        if (i == 1) {
            CHECK(after.position.stringNumber == before.position.stringNumber);
            CHECK(after.position.confidence == before.position.confidence);
        } else {
            CHECK(after.position.stringNumber != before.position.stringNumber);
            CHECK(after.position.stringNumber == (i == 0 ? 2 : 3));
            CHECK(after.position.fret == (i == 0 ? 5 : 9));
        }
    }
}

TEST_CASE("Repeated fingertip locations resolve synthetic E4 attacks across a tracking gap",
          "[transcription][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(toSamples(3.0));
    addStringPluck(audio, profile, 2, 5, 0.2, 0.65, 0.16, kStandardPartials);
    addStringPluck(audio, profile, 1, 0, 1.2, 1.65, 0.16, kStandardPartials);
    addStringPluck(audio, profile, 3, 9, 2.2, 2.65, 0.16, kStandardPartials);

    // Both poses have the same centre and frets. The contacted strings change.
    const auto pose = [](double t, bool onB) {
        cc::FretHint hint{t, 7, 0.95};
        hint.contacts[0] = {5.1, 0.95, onB ? 2.1 : 4.1, 0.95};
        hint.contacts[3] = {8.9, 0.95, onB ? 5.1 : 3.1, 0.95};
        return hint;
    };
    std::array hints{pose(2.22, false), pose(0.22, true), pose(0.18, true), pose(2.18, false),
                     pose(0.25, true), pose(2.25, false), pose(2.13, false)};
    hints.back().contacts[3].fret = 5; // One bad frame during the shift.
    const auto baseline = cc::transcribeGuitar(audio, profile);
    const auto guided = cc::transcribeGuitar(audio, profile, {}, 0, hints);
    REQUIRE(baseline.notes.size() == 3);
    REQUIRE(guided.notes.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(guided.notes[i].note.pitchHz == baseline.notes[i].note.pitchHz);
        CHECK(guided.notes[i].note.onsetSec == baseline.notes[i].note.onsetSec);
    }
    CHECK(guided.notes[0].position.stringNumber == 2);
    CHECK(guided.notes[0].position.fret == 5);
    CHECK(guided.notes[1].position.stringNumber == baseline.notes[1].position.stringNumber);
    CHECK(guided.notes[1].position.confidence == baseline.notes[1].position.confidence);
    CHECK(guided.notes[2].position.stringNumber == 3);
    CHECK(guided.notes[2].position.fret == 9);
    CHECK(std::abs(guided.notes[2].note.hand.contacts[3].fret - 8.9) < 0.01);
}

TEST_CASE("Unusable hand samples leave audio-only notes and alternatives unchanged",
          "[transcription][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(toSamples(0.8));
    addStringPluck(audio, profile, 2, 5, 0.2, 0.65, 0.16, kStandardPartials);
    const auto baseline = cc::transcribeGuitar(audio, profile);
    REQUIRE(baseline.notes.size() == 1);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const cc::FretHint invalid[]{{0.2, 5, 0.49}, {0.2, 5, 1.1}, {0.2, -1, 1}, {0.2, 25, 1},
                                 {nan, 5, 1}, {0.2, nan, 1}, {0.2, 5, nan}, {0.4, 5, 1}};
    const cc::FretHint conflict[]{{0.2, 4, 1}, {0.2, 14, 1}};
    const auto checkUnchanged = [&](std::span<const cc::FretHint> hints) {
        const auto result = cc::transcribeGuitar(audio, profile, {}, 0, hints);
        REQUIRE(result.notes.size() == baseline.notes.size());
        CHECK(result.rejectedCandidates == baseline.rejectedCandidates);
        const auto& before = baseline.notes.front();
        const auto& after = result.notes.front();
        CHECK(after.note.hand.confidence == 0);
        CHECK(after.note.pitchHz == before.note.pitchHz);
        CHECK(after.note.onsetSec == before.note.onsetSec);
        CHECK(after.note.offsetSec == before.note.offsetSec);
        const auto checkPosition = [](cc::Fingering a, cc::Fingering b) {
            CHECK(a.stringNumber == b.stringNumber);
            CHECK(a.fret == b.fret);
            CHECK(a.confidence == b.confidence);
        };
        checkPosition(before.position, after.position);
        REQUIRE(before.alternatives.size() == after.alternatives.size());
        for (std::size_t i = 0; i < before.alternatives.size(); ++i)
            checkPosition(before.alternatives[i], after.alternatives[i]);
    };
    checkUnchanged({});
    checkUnchanged(invalid);
    checkUnchanged(conflict);
    std::array frames{cc::FretHint{0.18, 5, 1}, cc::FretHint{0.22, 5, 1}};
    frames[0].contacts[0] = {nan, 1};
    frames[1].contacts[0] = {5, 0.34};
    checkUnchanged(frames);
    frames[0].contacts[0] = {3, 1};
    frames[1].contacts[0] = {10, 1};
    checkUnchanged(frames);
}

TEST_CASE("Hand observations cannot trigger a note or redirect a selected string",
          "[transcription][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(toSamples(0.8));
    const std::array hints{cc::FretHint{0.2, 9, 1}};
    CHECK(cc::transcribeGuitar(audio, profile, {}, 0, hints).notes.empty());
    addStringPluck(audio, profile, 2, 5, 0.2, 0.65, 0.16, kStandardPartials);
    const auto result = cc::transcribeGuitar(audio, profile, {}, 2, hints);
    REQUIRE(result.notes.size() == 1);
    CHECK(result.notes[0].position.stringNumber == 2);
    CHECK(result.notes[0].position.fret == 5);
    CHECK(result.notes[0].alternatives.empty());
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

TEST_CASE("Offline arpeggio across strings resists harmonics and body resonances with low fingering",
          "[transcription]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    struct ArpeggioNote {
        std::uint8_t stringNumber;
        int fret;
        double onsetSec;
        double offsetSec;
    };
    // Original four-string open/low-position Dm7 arpeggio with overlapping sustain.
    constexpr std::array<ArpeggioNote, 4> expected{{
        {4, 0, 0.15, 1.45}, // D3
        {3, 2, 0.38, 1.50}, // A3
        {2, 1, 0.61, 1.55}, // C4
        {1, 1, 0.84, 1.60}, // F4
    }};

    std::vector<float> audio(toSamples(1.80));
    for (const auto& note : expected) {
        addStringPluck(audio, profile, note.stringNumber, note.fret,
                       note.onsetSec, note.offsetSec, 0.16, kBrightPartials, true);
    }

    const auto take = cc::transcribeGuitar(audio, profile);
    CHECK(take.provider == "dsp");
    REQUIRE(take.notes.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& actual = take.notes[i];
        const double expectedHz = profile.predictPartialHz(expected[i].stringNumber, expected[i].fret, 1);
        CAPTURE(i, actual.note.onsetSec, actual.note.offsetSec, actual.note.pitchHz,
                actual.position.stringNumber, actual.position.fret);
        CHECK(std::abs(centsDelta(actual.note.pitchHz, expectedHz)) < 30.0);
        CHECK(std::abs(actual.note.onsetSec - expected[i].onsetSec) < 0.035);
        CHECK(actual.note.offsetSec > actual.note.onsetSec + 0.20);
        if (i + 1 < expected.size())
            CHECK(actual.note.offsetSec > take.notes[i + 1].note.onsetSec);
        CHECK(actual.position.stringNumber == expected[i].stringNumber);
        CHECK(actual.position.fret == expected[i].fret);
    }
}

TEST_CASE("A ringing bass does not push the next pluck an octave too high", "[transcription]")
{
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    for (auto& string : profile.strings)
        string.calibrated = true;
    constexpr std::array<double, 10> bright{0.6, 1.0, 0.42, 0.8, 0.12, 0.15, 0.48, 0.26, 0.16, 0.08};

    // Change the phase of the new fundamental against the open string's
    // second partial. In one case the fundamental actually gets quieter.
    for (double delay : {0.35, 0.40}) {
        CAPTURE(delay);
        std::vector<float> audio(toSamples(1.4));
        addStringPluck(audio, profile, 4, 0, 0.15, 1.32, 0.30, kStandardPartials);
        addStringPluck(audio, profile, 2, 3, 0.15 + delay, 1.23, 0.12, bright);
        const auto take = cc::transcribeGuitar(audio, profile);
        REQUIRE(take.notes.size() == 2);
        const auto& upper = take.notes.back();
        CHECK(std::abs(upper.note.onsetSec - (0.15 + delay)) < 0.05);
        CHECK(std::abs(centsDelta(upper.note.pitchHz, profile.predictPartialHz(2, 3, 1))) < 25);
        CHECK(upper.position.stringNumber == 2);
        CHECK(upper.position.fret == 3);
        CHECK_FALSE(upper.alternatives.empty());
    }
}

TEST_CASE("A softer staccato pluck can follow a louder note within 120 ms", "[transcription]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(toSamples(0.65));
    addStringPluck(audio, profile, 2, 1, 0.15, 0.26, 0.24, kStandardPartials);
    // A damped note has little energy above the second partial.
    constexpr std::array<double, 3> damped{1, 0.2, 0.02};
    addStringPluck(audio, profile, 1, 1, 0.265, 0.38, 0.09, damped);
    const auto take = cc::transcribeGuitar(audio, profile);
    REQUIRE(take.notes.size() == 2);
    CHECK(std::abs(take.notes[1].note.onsetSec - 0.265) < 0.035);
    CHECK(std::abs(centsDelta(take.notes[1].note.pitchHz, profile.predictPartialHz(1, 1, 1))) < 25);
}

TEST_CASE("Offline transcription preserves simultaneous chords and octave intervals", "[transcription]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    struct VoicedNote {
        std::uint8_t stringNumber;
        int fret;
        double onsetSec;
        double amplitude;
    };

    const auto check = [&](std::span<const VoicedNote> expected) {
        std::vector<float> audio(toSamples(1.25));
        for (const auto& voice : expected) {
            addStringPluck(audio, profile, voice.stringNumber, voice.fret,
                           voice.onsetSec, 1.08, voice.amplitude, kStandardPartials);
        }

        auto take = cc::transcribeGuitar(audio, profile);
        CHECK(take.provider == "dsp");
        REQUIRE(take.notes.size() == expected.size());
        std::sort(take.notes.begin(), take.notes.end(), [](const auto& a, const auto& b) {
            return a.note.pitchHz < b.note.pitchHz;
        });
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto& actual = take.notes[i];
            const double expectedHz = profile.predictPartialHz(expected[i].stringNumber, expected[i].fret, 1);
            CAPTURE(i, actual.note.onsetSec, actual.note.offsetSec, actual.note.pitchHz,
                    actual.position.stringNumber, actual.position.fret);
            CHECK(std::abs(centsDelta(actual.note.pitchHz, expectedHz)) < 30.0);
            CHECK(std::abs(actual.note.onsetSec - expected[i].onsetSec) < 0.04);
            CHECK(actual.note.offsetSec > 0.90);
            CHECK(actual.position.stringNumber == expected[i].stringNumber);
            CHECK(actual.position.fret == expected[i].fret);
        }
    };

    SECTION("C major across three strings")
    {
        check(std::array<VoicedNote, 3>{{{5, 3, 0.180, 0.22}, {4, 2, 0.188, 0.22}, {3, 0, 0.196, 0.22}}});
    }
    SECTION("D3 and D4 together")
    {
        check(std::array<VoicedNote, 2>{{{4, 0, 0.180, 0.22}, {2, 3, 0.186, 0.24}}});
    }
}

TEST_CASE("A brief body resonance under a ringing string needs its own harmonic evidence",
          "[transcription]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(toSamples(1.0));
    constexpr std::array<double, 2> soft{1, 0.4};
    addStringPluck(audio, profile, 1, 0, 0.12, 0.63, 0.20, soft);

    SECTION("Nearby modes beating around G sharp do not produce a second note")
    {
        // Two damped modes rise after the pick. Their combined peak drifts
        // around G sharp without a matching series of overtones.
        for (auto i = toSamples(0.137); i < toSamples(0.307); ++i) {
            const double t = static_cast<double>(i) / cc::kAnalysisRate - 0.137;
            const double phase = kTwoPi * 209 * t;
            const double env = (1 - std::exp(-1400 * t)) * std::min(1.0, (0.170 - t) / 0.015);
            audio[i] += static_cast<float>(0.115 * env * (
                std::exp(-10 * t) * (std::sin(phase) + 0.25 * std::sin(2 * phase)) +
                0.72 * std::exp(-12 * t) * std::sin(1.035 * phase)));
        }
        const auto take = cc::transcribeGuitar(audio, profile);
        REQUIRE(take.notes.size() == 1);
        CHECK(std::abs(centsDelta(take.notes[0].note.pitchHz, 329.63)) < 25);
    }

    SECTION("A real, quieter G sharp at the same time survives")
    {
        addStringPluck(audio, profile, 3, 1, 0.137, 0.307, 0.10, kStandardPartials);
        const auto take = cc::transcribeGuitar(audio, profile);
        REQUIRE(take.notes.size() == 2);
        CHECK(std::abs(centsDelta(take.notes[1].note.pitchHz, 207.65)) < 25);
    }
}

TEST_CASE("Uncalibrated wound-G acoustic transcription solves mid-neck positions from stiffness evidence",
          "[transcription]")
{
    auto acoustic = cc::makeDefaultGuitarProfile(cc::Tuning{});
    acoustic.instrument.name = "Synthetic Wound-G Acoustic";
    acoustic.instrument.type = "acoustic_mic";
    // Physically plausible open-string Fletcher B0 values for a six-string
    // steel-string acoustic guitar with a wound G (much lower B0 than the
    // default plain-G electric prior).
    constexpr std::array<double, 6> kAcousticOpenB{
        2.5e-5, // string 1: plain E4
        6.8e-5, // string 2: plain B3
        2.5e-5, // string 3: wound G3
        4.5e-5, // string 4: wound D3
        5.5e-5, // string 5: wound A2
        6.8e-5, // string 6: wound E2
    };
    for (std::uint8_t string = 1; string <= kAcousticOpenB.size(); ++string) {
        auto* spec = acoustic.findString(string);
        REQUIRE(spec != nullptr);
        spec->fletcherB0 = kAcousticOpenB[string - 1];
        spec->constructionInferred = string >= 3 ? "wound" : "plain";
    }

    const auto uncalibrated = cc::makeDefaultGuitarProfile(cc::Tuning{});
    REQUIRE_FALSE(uncalibrated.isFullyCalibrated());

    struct Pluck {
        std::uint8_t stringNumber;
        int fret;
        double onsetSec;
        double offsetSec;
    };

    SECTION("Sustained 15-pluck take resolves an independent mid-neck line on strings 2 and 3")
    {
        // Phrase 1 (open position on strings 3, 2, 1) followed by a 0.55 s rest
        // (> phraseRestSec = 0.40 s) so no hand anchor carries into Phrase 2.
        // Phrase 2 is a coherent 5th-position line on strings 2 and 3 whose
        // pitches (C4, D4, E4, F#4, G4) are all also playable in open position.
        constexpr std::array<Pluck, 15> expected{{
            {3, 0, 0.15, 0.37}, // G3
            {3, 2, 0.43, 0.65}, // A3
            {2, 0, 0.71, 0.93}, // B3
            {2, 3, 0.99, 1.21}, // D4
            {1, 0, 1.27, 1.49}, // E4
            {1, 3, 1.55, 1.77}, // G4
            {3, 5, 2.32, 2.54}, // C4  (open alt: 2:1)
            {2, 5, 2.60, 2.82}, // E4  (open alt: 1:0)
            {2, 7, 2.88, 3.10}, // F#4 (open alt: 1:2)
            {3, 7, 3.16, 3.38}, // D4  (open alt: 2:3)
            {2, 7, 3.44, 3.66}, // F#4 (open alt: 1:2)
            {2, 8, 3.72, 3.94}, // G4  (open alt: 1:3)
            {2, 5, 4.00, 4.22}, // E4  (open alt: 1:0)
            {3, 5, 4.28, 4.50}, // C4  (open alt: 2:1)
            {3, 7, 4.56, 4.78}, // D4  (open alt: 2:3)
        }};

        std::vector<float> audio(toSamples(5.00));
        for (const auto& pluck : expected) {
            addStringPluck(audio, acoustic, pluck.stringNumber, pluck.fret,
                           pluck.onsetSec, pluck.offsetSec, 0.20, kStandardPartials);
        }

        const auto take = cc::transcribeGuitar(audio, uncalibrated);
        CHECK(take.provider == "dsp");
        REQUIRE(take.notes.size() == expected.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto& actual = take.notes[i];
            const double expectedHz = acoustic.predictPartialHz(expected[i].stringNumber, expected[i].fret, 1);
            const double expectedB = acoustic.predictFletcherB(expected[i].stringNumber, expected[i].fret);
            const int expectedString = expected[i].stringNumber;
            const double measuredB = actual.note.fletcherB.value_or(0.0);
            CAPTURE(i, expectedString, expected[i].fret, actual.note.onsetSec, actual.note.pitchHz,
                    measuredB, expectedB, actual.position.stringNumber, actual.position.fret,
                    actual.position.confidence);
            CHECK(std::abs(centsDelta(actual.note.pitchHz, expectedHz)) < 30.0);
            CHECK(std::abs(actual.note.onsetSec - expected[i].onsetSec) < 0.04);
            REQUIRE(actual.note.fletcherB.has_value());
            CHECK(std::abs(*actual.note.fletcherB / expectedB - 1.0) < 0.15);
            CHECK(actual.position.stringNumber == expected[i].stringNumber);
            CHECK(actual.position.fret == expected[i].fret);
            if (i >= 6)
                CHECK_FALSE(actual.alternatives.empty());
        }
    }

    SECTION("Sparse-harmonic control without stiffness evidence falls back to open position")
    {
        constexpr std::array<Pluck, 4> played{{
            {3, 5, 0.15, 0.33}, // C4
            {2, 5, 0.39, 0.57}, // E4
            {2, 8, 0.63, 0.81}, // G4
            {3, 7, 0.87, 1.05}, // D4
        }};
        struct Position {
            int stringNumber;
            int fret;
        };
        constexpr std::array<Position, 4> expectedOpen{{
            {2, 1},
            {1, 0},
            {1, 3},
            {2, 3},
        }};
        // Only three partials: cleanly detectable, but below the 4th-partial
        // stiffness fit requirement so Fletcher B evidence stays absent.
        constexpr std::array<double, 3> kSparsePartials{1.0, 0.35, 0.12};

        std::vector<float> audio(toSamples(1.25));
        for (const auto& pluck : played) {
            addStringPluck(audio, acoustic, pluck.stringNumber, pluck.fret,
                           pluck.onsetSec, pluck.offsetSec, 0.20, kSparsePartials);
        }

        const auto control = cc::transcribeGuitar(audio, uncalibrated);
        CHECK(control.provider == "dsp");
        REQUIRE(control.notes.size() == played.size());
        for (std::size_t i = 0; i < played.size(); ++i) {
            const auto& actual = control.notes[i];
            const double expectedHz = acoustic.predictPartialHz(played[i].stringNumber, played[i].fret, 1);
            CAPTURE(i, actual.note.onsetSec, actual.note.pitchHz,
                    actual.position.stringNumber, actual.position.fret, actual.position.confidence);
            CHECK(std::abs(centsDelta(actual.note.pitchHz, expectedHz)) < 30.0);
            CHECK(std::abs(actual.note.onsetSec - played[i].onsetSec) < 0.04);
            CHECK_FALSE(actual.note.fletcherB.has_value());
            CHECK(actual.position.stringNumber == expectedOpen[i].stringNumber);
            CHECK(actual.position.fret == expectedOpen[i].fret);
            CHECK_FALSE(actual.alternatives.empty());
        }
    }
}

#ifdef CHORALIM_ENABLE_ONNX
TEST_CASE("A hand region can resolve a neural string ambiguity without changing the model prior",
          "[transcription][onnx][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    // Three attacks keep the standard model on its neural path. At D3 it
    // favours the low E string but also hears support for the played A string.
    std::vector<float> audio(toSamples(3.0));
    for (int i = 0; i < 3; ++i)
        addStringPluck(audio, profile, 5, 5 + i, 0.2 + i, 0.65 + i, 0.16, kStandardPartials);
    const std::array hints{cc::FretHint{0.21, 5.5, 0.95}};
    const auto baseline = cc::transcribeGuitar(audio, profile, CHORALIM_STANDARD_MODEL);
    const auto guided = cc::transcribeGuitar(audio, profile, CHORALIM_STANDARD_MODEL, 0, hints);
    REQUIRE(baseline.notes.size() == 3);
    REQUIRE(guided.notes.size() == baseline.notes.size());
    const auto& before = baseline.notes.front();
    const auto& after = guided.notes.front();
    REQUIRE(before.note.fretPrior.has_value());
    REQUIRE(after.note.fretPrior.has_value());
    CHECK(before.position.stringNumber == 6);
    CHECK(after.position.stringNumber == 5);
    CHECK(after.position.fret == 5);
    CHECK(after.note.pitchHz == before.note.pitchHz);
    for (std::size_t slot = 0; slot < cc::kFretSlots; ++slot)
        CHECK(std::abs((*after.note.fretPrior)[slot] - (*before.note.fretPrior)[slot]) < 1e-4);

    // The D3 at E10 matches the region. The index finger puts D3 at A5.
    std::array frames{cc::FretHint{0.18, 10, 0.93}, cc::FretHint{0.22, 10, 0.94}};
    for (auto& frame : frames) {
        frame.contacts[0] = {5, 0.95, 5.1, 0.9};
        frame.contacts[3] = {10, 0.95, 2, 0.9};
    }
    const auto fingers = cc::transcribeGuitar(audio, profile, CHORALIM_STANDARD_MODEL, 0, frames);
    REQUIRE(fingers.notes.size() == baseline.notes.size());
    CHECK(fingers.notes.front().position.stringNumber == 5);
    CHECK(fingers.notes.front().position.fret == 5);
    CHECK(fingers.notes.front().note.pitchHz == before.note.pitchHz);
}

TEST_CASE("Standard model ignores unmeasured string stiffness and tone when placing a phrase",
          "[transcription][onnx]")
{
    const auto standard = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(toSamples(3.2));
    // Each of these pitches also exists at higher frets on lower strings.
    constexpr std::array<std::uint8_t, 5> strings{3, 2, 1, 2, 3};
    for (std::size_t i = 0; i < strings.size(); ++i) {
        const double onset = 0.2 + 0.58 * static_cast<double>(i);
        addStringPluck(audio, standard, strings[i], 0, onset, onset + 0.48, 0.15, kStandardPartials);
    }
    const auto reference = cc::transcribeGuitar(audio, standard, CHORALIM_STANDARD_MODEL);
    REQUIRE(reference.notes.size() == strings.size());
    auto other = standard;
    for (auto& s : other.strings) {
        REQUIRE_FALSE(s.calibrated);
        s.fletcherB0 = s.stringIndex < 4 ? 1.2e-3 : 1.0e-5;
        s.spectralTiltDbPerOct = s.stringIndex < 4 ? -18.0 : -4.0;
    }
    const auto changed = cc::transcribeGuitar(audio, other, CHORALIM_STANDARD_MODEL);
    REQUIRE(changed.notes.size() == reference.notes.size());
    for (std::size_t i = 0; i < reference.notes.size(); ++i) {
        CAPTURE(i);
        REQUIRE(reference.notes[i].note.fretPrior.has_value());
        const auto& before = reference.notes[i].position;
        const auto& after = changed.notes[i].position;
        CHECK(after.stringNumber == before.stringNumber);
        CHECK(after.fret == before.fret);
        CHECK(std::abs(after.confidence - before.confidence) < 1e-4);
    }
}

TEST_CASE("Standard model separates plucks on both sides of inference seams", "[transcription][onnx]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(toSamples(4.4));
    // The first committed chunk ends at 128 * 16 ms, the next at 224 * 16 ms.
    constexpr std::array onsets{0.25, 2.048, 3.584};
    constexpr std::array<std::uint8_t, 3> strings{5, 4, 3};
    for (std::size_t i = 0; i < onsets.size(); ++i)
        addStringPluck(audio, profile, strings[i], 0, onsets[i], onsets[i] + 0.52,
                       0.15, kStandardPartials);
    const auto result = cc::transcribeGuitar(audio, profile, CHORALIM_STANDARD_MODEL);
    CHECK(result.provider != "dsp");
    REQUIRE(result.notes.size() == onsets.size());
    for (std::size_t i = 0; i < onsets.size(); ++i) {
        const auto& note = result.notes[i].note;
        CHECK(std::abs(note.onsetSec - onsets[i]) < 0.05);
        CHECK(std::abs(centsDelta(note.pitchHz, profile.findString(strings[i])->targetHz)) < 50);
        CHECK(note.fretPrior.has_value());
        CHECK(note.offsetSec > note.onsetSec);
    }
}
#endif

TEST_CASE("Two isolated attacks on one pitch use repeatable stiffness to place the string", "[transcription]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    for (const std::uint8_t string : std::array<std::uint8_t, 3>{1, 2, 3}) {
        const int fret = 68 - profile.findString(string)->midiNote;
        std::vector<float> audio(toSamples(2.45));
        for (const auto t : {0.25, 1.25})
            addStringPluck(audio, profile, string, fret, t, t + 0.87, 0.16, kStandardPartials);
        const auto result = cc::transcribeGuitar(audio, profile);
        CAPTURE(string, fret);
#ifdef CHORALIM_ENABLE_ONNX
        const auto hybrid = cc::transcribeGuitar(audio, profile, CHORALIM_STANDARD_MODEL);
        REQUIRE(hybrid.notes.size() == 2);
        for (const auto& note : hybrid.notes) {
            CHECK(note.position.stringNumber == string);
            CHECK(note.position.fret == fret);
        }
#endif
        REQUIRE(result.notes.size() == 2);
        for (const auto& n : result.notes) {
            CHECK(n.position.stringNumber == string);
            CHECK(n.position.fret == fret);
            CHECK_FALSE(n.alternatives.empty());
        }
    }
}

TEST_CASE("Calibrated lines keep isolated plucks through detector dropouts without losing chord voices",
          "[transcription]")
{
    const auto note = [](double time, double pitch) {
        cc::NoteObservation n;
        n.onsetSec = time;
        n.offsetSec = time + 0.45;
        n.pitchHz = pitch;
        return n;
    };
    std::vector<cc::NoteObservation> predicted{
        note(0.2, 110), note(0.5, 165), note(0.8, 247), note(1.1, 330), note(1.4, 220)
    };
    // The microphone has an extra body resonance near the first pluck and
    // loses the third pluck. The other four have precise measured pitches.
    std::vector<cc::NoteObservation> measured{
        note(0.19, 104), note(0.21, 110.5), note(0.49, 164.5), note(1.09, 329), note(1.41, 221)
    };
    SECTION("Recover the missing pluck without inventing a sixth attack") {
        REQUIRE(cc::detail::recoverCalibratedLine({}, measured, predicted));
        REQUIRE(measured.size() == 5);
        CHECK(measured[0].pitchHz == 110.5);
        CHECK(measured[2].pitchHz == 247);
        CHECK(measured[4].pitchHz == 221);
    }
    SECTION("Keep an independent octave, even when the DSP missed it") {
        predicted.insert(predicted.begin() + 2, note(0.51, 220));
        measured.insert(measured.begin() + 3, note(0.81, 247));
        std::vector<cc::FeatureFrame> frames(300);
        for (std::size_t i = 0; i < frames.size(); ++i)
            frames[i].peaks.push_back({220, i < 96 ? 0.1 : 0.9});
        CHECK_FALSE(cc::detail::recoverCalibratedLine(frames, measured, predicted));
        REQUIRE(measured.size() == 6);
        CHECK(measured.front().pitchHz == 104);
    }
    SECTION("A fading octave under a different pluck is not a second attack") {
        predicted.insert(predicted.begin() + 2, note(0.51, 220));
        measured.insert(measured.begin() + 3, note(0.81, 247));
        std::vector<cc::FeatureFrame> frames(300);
        for (std::size_t i = 0; i < frames.size(); ++i)
            frames[i].peaks.push_back({220, i < 96 ? 0.9 : 0.1});
        REQUIRE(cc::detail::recoverCalibratedLine(frames, measured, predicted));
        REQUIRE(measured.size() == 5);
        CHECK(measured[1].pitchHz == 164.5);
        CHECK(measured[2].pitchHz == 247);
    }
    SECTION("Weak agreement leaves the model output in control") {
        predicted.push_back(note(1.7, 392));
        CHECK_FALSE(cc::detail::recoverCalibratedLine({}, measured, predicted));
        CHECK(measured.front().pitchHz == 104);
    }
}

namespace {

constexpr int slotOf(int stringNumber, int fret)
{
    return (stringNumber - 1) * 25 + fret;
}

cc::NoteObservation priorNote(double onset, double hz, std::initializer_list<std::pair<int, float>> prior)
{
    cc::NoteObservation n;
    n.onsetSec = onset;
    n.offsetSec = onset + 0.4;
    n.pitchHz = hz;
    n.velocity = 0.5;
    auto& p = n.fretPrior.emplace();
    p.fill(0.0f);
    for (const auto& [slot, value] : prior)
        p[slot] = value;
    return n;
}

} // namespace

TEST_CASE("A repeated chord keeps the fingering its other attacks agree on", "[transcription]")
{
    // An open D shape heard four times. On the third attack the model hears
    // the same pitches as a shape at the fifth fret, one string lower.
    std::vector<cc::NoteObservation> notes;
    for (int i = 0; i < 4; ++i) {
        const double t = 1.0 * i;
        const bool outlier = i == 2;
        notes.push_back(priorNote(t, 146.83, {{slotOf(4, 0), outlier ? 0.30f : 0.70f},
                                             {slotOf(5, 5), outlier ? 0.60f : 0.20f},
                                             {slotOf(6, 10), 0.10f}}));
        notes.push_back(priorNote(t, 220.00, {{slotOf(3, 2), outlier ? 0.30f : 0.90f},
                                             {slotOf(4, 7), outlier ? 0.70f : 0.10f}}));
        notes.push_back(priorNote(t, 293.66, {{slotOf(2, 3), outlier ? 0.30f : 0.95f},
                                             {slotOf(3, 7), outlier ? 0.70f : 0.05f}}));
        notes.push_back(priorNote(t, 369.99, {{slotOf(1, 2), outlier ? 0.30f : 0.95f},
                                             {slotOf(2, 7), outlier ? 0.70f : 0.05f}}));
    }
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    cc::SolverOptions options;
    options.inharmonicityWeight = 0;
    options.timbreWeight = 0;
    const auto strings = [&](const std::vector<cc::NoteObservation>& input) {
        std::vector<int> result;
        for (const auto& n : cc::solveFretboard(input, profile, options))
            result.push_back(n.position.stringNumber);
        return result;
    };
    const std::vector<int> open{4, 3, 2, 1};
    const auto before = strings(notes);
    // Without pooling, the third chord follows its own frames.
    REQUIRE(std::vector<int>(before.begin() + 8, before.begin() + 12) == std::vector<int>{5, 4, 3, 2});

    cc::detail::poolRepeatedPitchPriors(notes);
    const auto after = strings(notes);
    for (int i = 0; i < 4; ++i) {
        CAPTURE(i);
        CHECK(std::vector<int>(after.begin() + 4 * i, after.begin() + 4 * i + 4) == open);
    }
}

TEST_CASE("Pooling repeats never revives a string that the note itself ruled out", "[transcription]")
{
    // A B3 played as the open second string several times, then fretted on
    // the third string inside a box. The boxed attack has no open-string
    // evidence of its own, so its repeats must not reintroduce it.
    std::vector<cc::NoteObservation> notes;
    for (int i = 0; i < 5; ++i)
        notes.push_back(priorNote(0.5 * i, 246.94, {{slotOf(2, 0), 0.60f}, {slotOf(3, 4), 0.40f}}));
    notes.push_back(priorNote(3.0, 246.94, {{slotOf(3, 4), 0.97f}, {slotOf(2, 0), 0.02f}, {slotOf(4, 9), 0.01f}}));
    cc::detail::poolRepeatedPitchPriors(notes);

    const auto& boxed = *notes.back().fretPrior;
    CHECK(boxed[slotOf(2, 0)] == 0.02f);
    CHECK(boxed[slotOf(4, 9)] == 0.01f);
    CHECK(boxed[slotOf(3, 4)] > 0.5f);
    // The open attacks keep their own majority while borrowing some support.
    const auto& open = *notes.front().fretPrior;
    CHECK(open[slotOf(2, 0)] > open[slotOf(3, 4)]);
    CHECK(open[slotOf(3, 4)] > 0.40f);
}

TEST_CASE("A melody can return to a pitch in a new hand position", "[transcription]")
{
    // G#4 on B9 in the first phrase, then G13 between G10 and D11.
    // The new attack favours G13 but B9 is still a viable alternative.
    std::vector<cc::NoteObservation> notes;
    for (int i = 0; i < 6; ++i)
        notes.push_back(priorNote(i * 0.5, 415.30, {{slotOf(2, 9), 0.98f}, {slotOf(3, 13), 0.02f}}));
    notes.push_back(priorNote(5.0, 349.23, {{slotOf(3, 10), 0.99f}}));
    notes.push_back(priorNote(5.4, 415.30, {{slotOf(3, 13), 0.62f}, {slotOf(2, 9), 0.30f},
                                            {slotOf(1, 4), 0.08f}}));
    notes.push_back(priorNote(5.8, 277.18, {{slotOf(4, 11), 0.97f}}));
    const auto original = notes[7].fretPrior;
    SECTION("nearby notes establish the new position") {
        cc::detail::poolRepeatedPitchPriors(notes);
        CHECK(notes[7].fretPrior == original);
        cc::SolverOptions options;
        options.inharmonicityWeight = options.timbreWeight = 0;
        const auto solved = cc::solveFretboard(notes, cc::makeDefaultGuitarProfile(cc::Tuning{}), options);
        REQUIRE(solved.size() == notes.size());
        CHECK(solved[7].position.stringNumber == 3);
        CHECK(solved[7].position.fret == 13);
    }
    SECTION("a note after a rest cannot establish the previous hand position") {
        notes.back().onsetSec += 2;
        notes.back().offsetSec += 2;
        cc::detail::poolRepeatedPitchPriors(notes);
        CHECK((*notes[7].fretPrior)[slotOf(2, 9)] > (*original)[slotOf(2, 9)]);
    }
    SECTION("an open string can ring inside a fretted phrase") {
        for (int i = 0; i < 6; ++i)
            notes[i] = priorNote(i * 0.5, 196.0, {{slotOf(4, 5), 0.99f}});
        notes[7] = priorNote(5.4, 196.0, {{slotOf(3, 0), 0.93f}, {slotOf(4, 5), 0.07f}});
        cc::detail::poolRepeatedPitchPriors(notes);
        CHECK((*notes[7].fretPrior)[slotOf(3, 0)] == 0.93f);
    }
}

TEST_CASE("Pooling skips distant sections and other pitches and leaves DSP notes alone",
          "[transcription]")
{
    std::vector<cc::NoteObservation> notes{
        priorNote(0.0, 196.00, {{slotOf(3, 0), 0.90f}, {slotOf(4, 5), 0.10f}}),
        priorNote(0.5, 220.00, {{slotOf(3, 2), 0.20f}, {slotOf(4, 7), 0.80f}}),
        priorNote(1.0, 220.00, {{slotOf(3, 2), 0.90f}, {slotOf(4, 7), 0.10f}}),
        // The same G3 much later, in a different hand position.
        priorNote(45.0, 196.00, {{slotOf(3, 0), 0.10f}, {slotOf(4, 5), 0.90f}}),
    };
    cc::NoteObservation dsp;
    dsp.onsetSec = 1.5;
    dsp.offsetSec = 1.9;
    dsp.pitchHz = 220.0;
    notes.push_back(dsp);
    const auto original = notes;

    cc::detail::poolRepeatedPitchPriors(notes);
    CHECK(*notes[0].fretPrior == *original[0].fretPrior);
    CHECK(*notes[3].fretPrior == *original[3].fretPrior);
    CHECK_FALSE(notes[4].fretPrior.has_value());
    // The two nearby A3 attacks share evidence; a single repeat moves less
    // than half way.
    const auto& first = *notes[1].fretPrior;
    CHECK(first[slotOf(3, 2)] > 0.20f);
    CHECK(first[slotOf(4, 7)] > first[slotOf(3, 2)]);
    for (std::size_t i = 0; i < notes.size(); ++i) {
        CAPTURE(i);
        CHECK(notes[i].onsetSec == original[i].onsetSec);
        CHECK(notes[i].pitchHz == original[i].pitchHz);
    }
}
