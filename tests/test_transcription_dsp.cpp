// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/transcription_dsp.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <random>
#include <span>
#include <vector>

namespace cc = choralim::core;
namespace {

constexpr double kTwoPi = 2 * std::numbers::pi;

std::size_t samples(double seconds)
{
    return static_cast<std::size_t>(std::lround(seconds * cc::kAnalysisRate));
}

void pluck(std::span<float> audio, double hz, double onset, double end, double stiffness,
           double amplitude = 0.23, int orders = 12)
{
    const auto start = samples(onset);
    for (std::size_t i = start; i < std::min(audio.size(), samples(end)); ++i) {
        const double time = static_cast<double>(i - start) / cc::kAnalysisRate;
        const double attack = 1 - std::exp(-1400 * time);
        double value = 0;
        for (int n = 1; n <= orders; ++n) {
            const double frequency = hz * n * std::sqrt(1 + stiffness * n * n);
            value += std::sin(kTwoPi * frequency * time) * std::exp(-(2.0 + 0.1 * n) * time) / n;
        }
        audio[i] += static_cast<float>(amplitude * attack * value);
    }
}

double cents(double actual, double expected)
{
    return 1200 * std::log2(actual / expected);
}

} // namespace

TEST_CASE("Stage 1 reassignment resolves off-bin frequencies on the VQT clock", "[transcription-dsp]")
{
    constexpr double hz = 445.3;
    std::vector<float> audio(samples(0.30));
    for (std::size_t i = 0; i < audio.size(); ++i)
        audio[i] = static_cast<float>(0.35 * std::sin(kTwoPi * hz * i / cc::kAnalysisRate));

    REQUIRE(cc::analyzeGuitar({}).empty());
    const auto frames = cc::analyzeGuitar(audio);
    REQUIRE(frames.size() == (audio.size() - 1) / cc::kAnalysisHop + 1);
    REQUIRE(frames.front().sample == 0);
    const auto& frame = frames[frames.size() / 2];
    CHECK(frame.sample == static_cast<std::int64_t>(frames.size() / 2) * cc::kAnalysisHop);
    REQUIRE_FALSE(frame.peaks.empty());
    const auto strongest = std::max_element(frame.peaks.begin(), frame.peaks.end(),
                                            [](const auto& a, const auto& b) { return a.magnitude < b.magnitude; });
    CHECK(std::abs(strongest->hz - hz) < 0.1);
    CHECK(std::abs(strongest->magnitude - 0.35) < 0.001);

    const auto bin = static_cast<std::size_t>(std::max_element(frame.raw.begin(), frame.raw.end()) -
                                              frame.raw.begin());
    CHECK(bin == 124);
    CHECK(frame.harmonic[bin] > 0.9f * frame.raw[bin]);
    for (std::size_t i = 0; i < frame.raw.size(); ++i) {
        const auto separated = std::expm1(frame.harmonic[i]) + std::expm1(frame.percussive[i]);
        CHECK(std::abs(separated - std::expm1(frame.raw[i])) < 1e-6);
    }
}

TEST_CASE("HPSS isolates a transient and causal features are prefix invariant", "[transcription-dsp]")
{
    constexpr int impulseFrame = 26;
    std::vector<float> audio(samples(0.36));
    audio[impulseFrame * cc::kAnalysisHop] = 0.8f;
    pluck(audio, 196, 0.205, 0.33, 1e-4);
    const auto centered = cc::analyzeGuitar(audio);
    const auto& impulse = centered[impulseFrame];
    CHECK(impulse.percussive[240] > 4 * impulse.harmonic[240]);

    const auto causal = cc::analyzeGuitar(audio, true);
    const auto prefix = cc::analyzeGuitar(std::span(audio).first(samples(0.22)), true);
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        CHECK(prefix[i].raw == causal[i].raw);
        CHECK(prefix[i].harmonic == causal[i].harmonic);
        CHECK(prefix[i].percussive == causal[i].percussive);
        REQUIRE(prefix[i].peaks.size() == causal[i].peaks.size());
        for (std::size_t j = 0; j < prefix[i].peaks.size(); ++j)
            CHECK(prefix[i].peaks[j].hz == causal[i].peaks[j].hz);
    }
}

TEST_CASE("The fallback rejects silence, white noise, and low-pass noise", "[transcription-dsp]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(samples(0.8));
    CHECK(cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile).empty());

    std::mt19937 random(53);
    for (auto& sample : audio)
        sample = 0.03f * (static_cast<float>(random() >> 16) / 32768.0f - 1.0f);
    CHECK(cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile).empty());

    float lowPass = 0;
    for (auto& sample : audio) {
        const float white = static_cast<float>(random() >> 16) / 32768.0f - 1.0f;
        lowPass = 0.97f * lowPass + 0.07f * white;
        sample = 0.13f * lowPass;
    }
    CHECK(cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile).empty());
}

TEST_CASE("A sustained Drop A remains one note and same-pitch attacks retrigger", "[transcription-dsp]")
{
    SECTION("Long lowest-string pluck")
    {
        const auto tuning = cc::Tuning::fromPreset("drop-a-7");
        const auto profile = cc::makeDefaultGuitarProfile(tuning);
        const double hz = tuning.stringSpec(7).targetHz;
        std::vector<float> audio(samples(2.0));
        pluck(audio, hz, 0.20, 2.0, profile.strings.back().fletcherB0);
        const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
        REQUIRE(notes.size() == 1);
        CHECK(std::abs(cents(notes.front().pitchHz, hz)) < 20);
        CHECK(std::abs(notes.front().onsetSec - 0.20) < 0.030);
        CHECK(notes.front().offsetSec >= 1.94);
        CHECK(notes.front().offsetSec <= 2.01);
    }
    SECTION("Repeated E4 with a short gap")
    {
        const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
        const auto& string = profile.strings.front();
        std::vector<float> audio(samples(0.85));
        pluck(audio, string.targetHz, 0.13, 0.34, string.fletcherB0);
        pluck(audio, string.targetHz, 0.39, 0.70, string.fletcherB0);
        const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
        REQUIRE(notes.size() == 2);
        CHECK(std::abs(notes[0].onsetSec - 0.13) < 0.025);
        CHECK(std::abs(notes[0].offsetSec - 0.34) < 0.035);
        CHECK(std::abs(notes[1].onsetSec - 0.39) < 0.025);
        CHECK(std::abs(notes[1].offsetSec - 0.70) < 0.035);
    }
    SECTION("One lost peak frame during a sustained E4")
    {
        const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
        const auto& string = profile.strings.front();
        std::vector<float> audio(samples(0.75));
        pluck(audio, string.targetHz, 0.13, 0.65, string.fletcherB0);
        auto frames = cc::analyzeGuitar(audio);
        frames[samples(0.31) / cc::kAnalysisHop].peaks.clear();
        const auto notes = cc::detectGuitarNotes(frames, profile);
        REQUIRE(notes.size() == 1);
        CHECK(std::abs(notes[0].onsetSec - 0.13) < 0.025);
        CHECK(std::abs(notes[0].offsetSec - 0.65) < 0.035);
    }
}

TEST_CASE("Chord detection rejects summed harmonics and keeps open voices", "[transcription-dsp]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<float> audio(samples(1.60));
    std::vector<double> expected;
    SECTION("Six-string open strum")
    {
        for (std::size_t i = 0; i < profile.strings.size(); ++i) {
            const auto& string = profile.strings[profile.strings.size() - i - 1];
            pluck(audio, string.f0Hz, 0.20 + 0.005 * i, 1.40 + 0.005 * i, string.fletcherB0);
            expected.push_back(string.f0Hz);
        }
    }
    SECTION("E power chord with a shared octave")
    {
        for (int i = 0; i < 3; ++i) {
            const auto& string = profile.strings[5 - i];
            const int fret = i == 0 ? 0 : 2;
            const double hz = string.f0Hz * std::exp2(fret / 12.0);
            pluck(audio, hz, 0.20 + i * 0.005, 1.30 + i * 0.005,
                  profile.predictFletcherB(string.stringIndex, fret));
            expected.push_back(hz);
        }
    }
    auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
    REQUIRE(notes.size() == expected.size());
    CHECK(std::is_sorted(notes.begin(), notes.end(),
                         [](const auto& a, const auto& b) { return a.onsetSec < b.onsetSec; }));
    std::sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) { return a.pitchHz < b.pitchHz; });
    for (std::size_t i = 0; i < expected.size(); ++i) {
        CHECK(std::abs(cents(notes[i].pitchHz, expected[i])) < 25);
        CHECK(std::abs(notes[i].onsetSec - 0.21) < 0.035);
        CHECK(notes[i].offsetSec > 1.23);
    }
}

TEST_CASE("Fletcher fitting excludes partials shared by an overlapping octave", "[transcription-dsp]")
{
    constexpr double stiffness = 1.7e-4;
    constexpr double hz = 110;
    std::vector<float> audio(samples(0.55));
    pluck(audio, hz, 0.10, 0.48, stiffness, 0.35, 14);
    const auto frames = cc::analyzeGuitar(audio);
    cc::NoteObservation low;
    low.onsetSec = 0.10;
    low.offsetSec = 0.48;
    low.pitchHz = hz;
    auto isolated = low;
    cc::measureNotePartials(frames, std::span(&isolated, 1));
    REQUIRE(isolated.fletcherB.has_value());
    CHECK(std::abs(*isolated.fletcherB - stiffness) < 0.12 * stiffness);
    CHECK(isolated.cleanPartials >= 12);
    REQUIRE(isolated.spectralTiltDbPerOct.has_value());
    CHECK(*isolated.spectralTiltDbPerOct < 0);

    // Include a second source whose first six harmonics blend with the lower
    // string's even orders, and use the same measurement path as the model.
    auto high = low;
    high.pitchHz *= 2;
    pluck(audio, high.pitchHz, 0.10, 0.48, stiffness * 4, 0.24, 6);
    std::array chord{low, high};
    cc::measureNotePartials(cc::analyzeGuitar(audio), chord);
    CHECK(chord[0].cleanPartials < isolated.cleanPartials);
    CHECK(chord[0].cleanPartials >= 4);
    REQUIRE(chord[0].fletcherB.has_value());
    CHECK(std::abs(*chord[0].fletcherB - stiffness) < 0.20 * stiffness);
    CHECK_FALSE(chord[1].fletcherB.has_value());
}

TEST_CASE("Overtone reconciliation suppresses boosted single-string partials while preserving octaves",
          "[transcription-dsp]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const double g3 = profile.strings[2].f0Hz;
    const double stiffness = profile.strings[2].fletcherB0;

    // Mimic a real bridge/piezo pickup where partials 2 and 3 exceed f0 while
    // odd and even upper partials stay balanced around a single string envelope.
    auto brightPluck = [&](std::span<float> audio, double hz, double onset, double end,
                           double b, double amplitude) {
        constexpr std::array<double, 12> weights{
            1.0, 1.55, 1.15, 0.55, 0.60, 0.52, 0.48, 0.35, 0.34, 0.28, 0.24, 0.20
        };
        const auto start = samples(onset);
        for (std::size_t i = start; i < std::min(audio.size(), samples(end)); ++i) {
            const double time = static_cast<double>(i - start) / cc::kAnalysisRate;
            const double attack = 1 - std::exp(-1400 * time);
            double value = 0;
            for (int n = 1; n <= static_cast<int>(weights.size()); ++n) {
                const double frequency = hz * n * std::sqrt(1 + b * n * n);
                value += weights[static_cast<std::size_t>(n - 1)]
                    * std::sin(kTwoPi * frequency * time) * std::exp(-(1.8 + 0.08 * n) * time);
            }
            audio[i] += static_cast<float>(amplitude * attack * value);
        }
    };

    SECTION("Single bright string emits only its fundamental")
    {
        std::vector<float> audio(samples(1.0));
        brightPluck(audio, g3, 0.15, 0.85, stiffness, 0.14);
        const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
        REQUIRE(notes.size() == 1);
        CHECK(std::abs(cents(notes.front().pitchHz, g3)) < 25);
    }

    SECTION("Simultaneous octave over a bright string keeps both voices")
    {
        std::vector<float> audio(samples(1.0));
        brightPluck(audio, g3, 0.15, 0.85, stiffness, 0.14);
        pluck(audio, 2 * g3, 0.155, 0.85, profile.predictFletcherB(1, 3), 0.24, 10);
        auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
        REQUIRE(notes.size() == 2);
        std::sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) {
            return a.pitchHz < b.pitchHz;
        });
        CHECK(std::abs(cents(notes[0].pitchHz, g3)) < 25);
        CHECK(std::abs(cents(notes[1].pitchHz, 2 * g3)) < 25);
    }
}

TEST_CASE("Local-dynamics gating suppresses faint nearby transients and is gain invariant",
          "[transcription-dsp]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const double e4 = profile.strings[0].f0Hz;
    const double a2 = profile.strings[4].f0Hz;

    SECTION("Faint sympathetic burst after a loud pluck is rejected at any recording gain")
    {
        std::vector<float> base(samples(1.2));
        pluck(base, e4, 0.15, 0.65, profile.strings[0].fletcherB0, 0.30, 10);
        // -28 dB brief open-string ring during the post-release gap.
        pluck(base, a2, 0.78, 0.85, profile.strings[4].fletcherB0, 0.012, 10);

        for (double gain : {1.0, 0.0625}) {
            std::vector<float> scaled(base.size());
            for (std::size_t i = 0; i < base.size(); ++i)
                scaled[i] = static_cast<float>(base[i] * gain);
            const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(scaled), profile);
            REQUIRE(notes.size() == 1);
            CHECK(std::abs(cents(notes.front().pitchHz, e4)) < 25);
        }
    }

    SECTION("The same quiet pluck played in isolation is still detected")
    {
        std::vector<float> audio(samples(0.8));
        pluck(audio, a2, 0.20, 0.60, profile.strings[4].fletcherB0, 0.012, 10);
        const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
        REQUIRE(notes.size() == 1);
        CHECK(std::abs(cents(notes.front().pitchHz, a2)) < 25);
    }
}

TEST_CASE("Sustained re-strike detection splits rapid same-pitch attacks and stays gain invariant",
          "[transcription-dsp]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const auto& string = profile.strings.front();
    const double e4 = string.f0Hz;

    SECTION("Zero-gap re-strike on a sustaining string retriggers identically across input gains")
    {
        std::vector<float> base(samples(0.85));
        pluck(base, e4, 0.12, 0.30, string.fletcherB0, 0.25);
        pluck(base, e4, 0.30, 0.72, string.fletcherB0, 0.25);

        for (double gain : {1.0, 0.0625}) {
            std::vector<float> scaled(base.size());
            for (std::size_t i = 0; i < base.size(); ++i)
                scaled[i] = static_cast<float>(base[i] * gain);
            const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(scaled), profile);
            REQUIRE(notes.size() == 2);
            CHECK(std::abs(cents(notes[0].pitchHz, e4)) < 25);
            CHECK(std::abs(cents(notes[1].pitchHz, e4)) < 25);
            CHECK(std::abs(notes[0].onsetSec - 0.12) < 0.025);
            CHECK(std::abs(notes[1].onsetSec - 0.30) < 0.025);
            CHECK(notes[0].offsetSec <= notes[1].onsetSec + 1e-6);
        }
    }

    SECTION("Rapid repeated 16th-note re-strikes with brief pick damping all retrigger")
    {
        constexpr std::array<double, 4> onsets{0.12, 0.25, 0.38, 0.51};
        std::vector<float> audio(samples(0.95));
        for (std::size_t i = 0; i < onsets.size(); ++i) {
            const double end = (i + 1 < onsets.size()) ? onsets[i + 1] - 0.010 : 0.82;
            pluck(audio, e4, onsets[i], end, string.fletcherB0, 0.24);
        }
        const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
        REQUIRE(notes.size() == onsets.size());
        for (std::size_t i = 0; i < onsets.size(); ++i) {
            CHECK(std::abs(cents(notes[i].pitchHz, e4)) < 25);
            CHECK(std::abs(notes[i].onsetSec - onsets[i]) < 0.025);
        }
    }
}

TEST_CASE("Sustained re-strike guards reject beating, vibrato, noise bursts, and unrelated chord voices",
          "[transcription-dsp]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const double e4 = profile.strings[0].f0Hz;
    const double g3 = profile.strings[2].f0Hz;
    const double e2 = profile.strings[5].f0Hz;
    const double bE4 = profile.strings[0].fletcherB0;
    const double bG3 = profile.strings[2].fletcherB0;
    const double bE2 = profile.strings[5].fletcherB0;

    SECTION("Detuned unison beating does not split a sustaining note")
    {
        for (double detuneHz : {4.0, 8.0}) {
            std::vector<float> audio(samples(1.2));
            pluck(audio, e4, 0.12, 1.10, bE4, 0.20);
            pluck(audio, e4 + detuneHz, 0.12, 1.10, bE4, 0.16);
            const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
            REQUIRE(notes.size() == 1);
            CHECK(std::abs(cents(notes.front().pitchHz, e4)) < 30);
        }
    }

    SECTION("Coherent amplitude modulation does not split a sustaining note")
    {
        std::vector<float> audio(samples(1.2));
        pluck(audio, e4, 0.12, 1.10, bE4, 0.25);
        for (std::size_t i = samples(0.12); i < samples(1.10); ++i) {
            const double t = static_cast<double>(i - samples(0.12)) / cc::kAnalysisRate;
            audio[i] *= static_cast<float>(0.65 + 0.35 * std::cos(kTwoPi * 6.0 * t));
        }
        const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
        REQUIRE(notes.size() == 1);
        CHECK(std::abs(cents(notes.front().pitchHz, e4)) < 25);
    }

    SECTION("Legato vibrato does not split a sustaining note")
    {
        std::vector<float> audio(samples(1.2));
        double phase = 0;
        for (std::size_t i = samples(0.12); i < samples(1.10); ++i) {
            const double t = static_cast<double>(i - samples(0.12)) / cc::kAnalysisRate;
            const double attack = 1 - std::exp(-1400 * t);
            const double vib = std::exp2((0.40 * std::sin(kTwoPi * 5.5 * t)) / 12.0);
            phase += kTwoPi * e4 * vib / cc::kAnalysisRate;
            double value = 0;
            for (int n = 1; n <= 12; ++n)
                value += std::sin(phase * n) * std::exp(-(2.0 + 0.1 * n) * t) / n;
            audio[i] = static_cast<float>(0.25 * attack * value);
        }
        const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
        REQUIRE(notes.size() == 1);
        CHECK(std::abs(cents(notes.front().pitchHz, e4)) < 25);
    }

    SECTION("Mid-sustain percussive click or fret noise does not split a ringing note")
    {
        std::vector<float> audio(samples(1.0));
        pluck(audio, e4, 0.12, 0.90, bE4, 0.25);
        std::mt19937 rng(42);
        const auto clickStart = samples(0.45);
        const auto clickEnd = samples(0.462);
        for (std::size_t i = clickStart; i < clickEnd; ++i) {
            const double env = std::sin(std::numbers::pi * (i - clickStart) / (clickEnd - clickStart));
            const double white = static_cast<double>(rng() >> 16) / 32768.0 - 1.0;
            audio[i] += static_cast<float>(0.18 * env * white);
        }
        const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
        REQUIRE(notes.size() == 1);
        CHECK(std::abs(cents(notes.front().pitchHz, e4)) < 25);
    }

    SECTION("Entering unrelated chord voices do not split a sustaining note")
    {
        struct VoicePair {
            double sustainHz, sustainB, enterHz, enterB;
        };
        const std::array<VoicePair, 3> pairs{{
            {e2, bE2, g3, bG3}, // non-harmonic higher chord voice
            {e2, bE2, e4, bE4}, // higher octave voice
            {e4, bE4, e2, bE2}, // lower octave voice (whose 4th harmonic matches e4)
        }};
        for (const auto& pair : pairs) {
            std::vector<float> audio(samples(1.0));
            pluck(audio, pair.sustainHz, 0.12, 0.90, pair.sustainB, 0.25);
            pluck(audio, pair.enterHz, 0.40, 0.90, pair.enterB, 0.30);
            const auto notes = cc::detectGuitarNotes(cc::analyzeGuitar(audio), profile);
            REQUIRE(notes.size() == 2);
            CHECK(std::abs(cents(notes[0].pitchHz, pair.sustainHz)) < 25);
            CHECK(std::abs(cents(notes[1].pitchHz, pair.enterHz)) < 25);
            CHECK(std::abs(notes[0].onsetSec - 0.12) < 0.030);
            CHECK(std::abs(notes[1].onsetSec - 0.40) < 0.030);
            CHECK(notes[0].offsetSec > 0.82);
        }
    }
}
