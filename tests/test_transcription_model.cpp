// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/transcription_model.hpp>
#include <choralim/core/transcription_dsp.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <stdexcept>

namespace cc = choralim::core;

TEST_CASE("The compact model only accepts its trained fretboard", "[transcription][onnx]")
{
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    CHECK(cc::supportsStandardModel(profile));
    profile.strings[2].targetHz += 2;
    CHECK_FALSE(cc::supportsStandardModel(profile));
    for (const auto& tuning : {cc::Tuning::fromPreset("drop-a-7"),
                               cc::Tuning::fromPreset("drop-d"), cc::Tuning::fromPreset("e-standard", 432)})
        CHECK_FALSE(cc::supportsStandardModel(cc::makeDefaultGuitarProfile(tuning)));
}

#ifdef CHORALIM_ENABLE_ONNX
namespace {

std::filesystem::path fixture(const char* name)
{
    return std::filesystem::path(CHORALIM_ONNX_TEST_FIXTURE_DIR) / name;
}

constexpr int kTimelineStart = 37;

double seconds(int frame)
{
    return static_cast<double>(kTimelineStart + frame * cc::kAnalysisHop) / cc::kAnalysisRate;
}

std::vector<cc::FeatureFrame> makeFrames(int count)
{
    std::vector<cc::FeatureFrame> frames(count);
    for (int i = 0; i < count; ++i)
        frames[i].sample = kTimelineStart + i * cc::kAnalysisHop;
    return frames;
}

} // namespace

TEST_CASE("Compact inference rejects invalid inputs and stays quiet through padding", "[transcription][onnx]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::string provider;
    bool standard = false;
    auto frames = makeFrames(483);
    CHECK(cc::inferGuitarNotes(frames, profile, CHORALIM_STANDARD_MODEL, provider, &standard).empty());
    CHECK(standard);
    CHECK_FALSE(provider.empty());
    frames[480].raw[100] = std::numeric_limits<float>::quiet_NaN();
    CHECK_THROWS_AS(cc::inferGuitarNotes(frames, profile, CHORALIM_STANDARD_MODEL, provider, &standard),
                    std::invalid_argument);
    CHECK_FALSE(standard);
    CHECK(provider.empty());
    const auto seven = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7"));
    CHECK_THROWS_AS(cc::inferGuitarNotes({}, seven, CHORALIM_STANDARD_MODEL, provider), std::invalid_argument);
}

TEST_CASE("Compact inference tracks calibrated note duration and normalized fret priors", "[transcription][onnx]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const double onsetSec = 0.25;
    const double offsetSec = 0.65;
    std::vector<float> audio(cc::kAnalysisRate, 0.0f);
    const auto start = static_cast<std::size_t>(std::lround(onsetSec * cc::kAnalysisRate));
    const auto stop = static_cast<std::size_t>(std::lround(offsetSec * cc::kAnalysisRate));
    const double f0 = cc::Tuning::midiToHz(64); // E4
    for (std::size_t i = start; i < stop; ++i) {
        const double t = static_cast<double>(i - start) / cc::kAnalysisRate;
        const double attack = 1.0 - std::exp(-1400.0 * t);
        const double release = (offsetSec - onsetSec - t < 0.015)
            ? std::max(0.0, (offsetSec - onsetSec - t) / 0.015) : 1.0;
        double sample = 0.0;
        for (int n = 1; n <= 8; ++n)
            sample += (1.0 / n) * std::exp(-(1.5 + 0.15 * n) * t) * std::sin(2.0 * std::numbers::pi * f0 * n * t);
        audio[i] = static_cast<float>(0.25 * attack * release * sample);
    }

    const auto frames = cc::analyzeGuitar(audio);
    std::string provider;
    bool standard = false;
    const auto notes = cc::inferGuitarNotes(frames, profile, CHORALIM_STANDARD_MODEL, provider, &standard);
    REQUIRE(standard);
    REQUIRE(notes.size() == 1);
    const auto& note = notes.front();
    CHECK(note.pitchHz == Catch::Approx(f0));
    CHECK(std::abs(note.onsetSec - onsetSec) < 0.035);
    CHECK(std::abs(note.offsetSec - offsetSec) < 0.080);
    REQUIRE(note.fretPrior.has_value());
    const float sum = std::accumulate(note.fretPrior->begin(), note.fretPrior->end(), 0.0f);
    CHECK(sum == Catch::Approx(1.0f).margin(1e-3f));
    for (float p : *note.fretPrior)
        CHECK((p >= 0.0f && p <= 1.0f));
}

TEST_CASE("ONNX static chunks decode pitch, articulation, fret priors and offsets", "[transcription][onnx]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto frames = makeFrames(27);
    for (int t = 9; t < 27; ++t)
        frames[t].raw[0] = 1.0f;
    for (int t = 9; t < 18; ++t)
        frames[t].harmonic[38] = 1.0f;
    frames[9].percussive[1] = 1.0f;
    frames[9].percussive[3] = 1.0f;
    frames[20].percussive[2] = 1.0f;
    frames[23].percussive[1] = 1.0f;
    frames[23].percussive[4] = 1.0f;

    std::string provider;
    const auto notes = cc::inferGuitarNotes(frames, profile, fixture("static.onnx"), provider);
    INFO("Execution provider: " << provider);
    CHECK((provider == "CPUExecutionProvider" || provider == "DmlExecutionProvider" ||
           provider == "CoreMLExecutionProvider"));
    REQUIRE(notes.size() == 3);
    CHECK(notes[0].onsetSec == Catch::Approx(seconds(9)));
    CHECK(notes[0].offsetSec == Catch::Approx(seconds(18)));
    CHECK(notes[0].pitchHz == Catch::Approx(cc::Tuning::midiToHz(45.0 + 1.0 / 3.0, 440.0)));
    CHECK_FALSE(notes[0].fretPrior.has_value());

    const auto& e4 = notes[1];
    CHECK(e4.onsetSec == Catch::Approx(seconds(9)));
    CHECK(e4.offsetSec == Catch::Approx(seconds(20)));
    CHECK(e4.pitchHz == Catch::Approx(cc::Tuning::midiToHz(64.0, 440.0)));
    CHECK_FALSE(e4.legato);
    REQUIRE(e4.fretPrior.has_value());
    CHECK((*e4.fretPrior)[0] > 0.99f);
    CHECK((*e4.fretPrior)[30] > 0.7f);
    CHECK((*e4.fretPrior)[31] == 0.0f);

    CHECK(notes[2].onsetSec == Catch::Approx(seconds(23)));
    CHECK(notes[2].offsetSec == Catch::Approx(seconds(27)));
    CHECK(notes[2].legato);
}

TEST_CASE("ONNX dynamic chunks consume profile conditioning and respect string count", "[transcription][onnx]")
{
    const auto tuning = cc::Tuning::fromPreset("drop-a-7");
    auto profile = cc::makeDefaultGuitarProfile(tuning);
    profile.instrument.estimatedPickupRatioXpL0 = 0.4;
    auto frames = makeFrames(137);
    for (int t = 120; t < 134; ++t)
        frames[t].raw[4] = 1.0f;
    profile.inputEnvironment.noiseFloorDbfs = -70.0f;
    const auto hz = tuning.stringSpec(7).targetHz;
    frames[119].peaks = {{hz, 0.9}}; // Before the attack.
    frames[126].peaks = {{hz, 0.1}, {hz * 2, 0.8}}; // Louder octave.
    frames[134].peaks = {{hz, 0.7}}; // After the note.
    std::string provider;
    const auto notes = cc::inferGuitarNotes(frames, profile, fixture("dynamic.onnx"), provider);
    INFO("Execution provider: " << provider);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].onsetSec == Catch::Approx(seconds(120)));
    CHECK(notes[0].offsetSec == Catch::Approx(seconds(134)));
    CHECK(notes[0].pitchHz == Catch::Approx(tuning.stringSpec(7).targetHz));
    CHECK(notes[0].snrDb == Catch::Approx(50.0));
    CHECK(notes[0].velocity == Catch::Approx(1.0 / (1.0 + std::exp(-0.4))));
    REQUIRE(notes[0].fretPrior.has_value());
    CHECK((*notes[0].fretPrior)[150] > 0.99f);

    const auto sixString = cc::makeDefaultGuitarProfile(cc::Tuning{});
    CHECK(cc::inferGuitarNotes(frames, sixString, fixture("dynamic.onnx"), provider).empty());
}

TEST_CASE("ONNX model failures clear the execution provider and propagate", "[transcription][onnx]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto frames = makeFrames(10);
    std::string provider = "old provider";
    CHECK_THROWS_WITH(cc::inferGuitarNotes(frames, profile, fixture("invalid-layout.onnx"), provider),
                      "Unexpected ONNX tensor shape for 'articulation'");
    CHECK(provider.empty());
    CHECK_THROWS_WITH(cc::inferGuitarNotes(frames, profile, fixture("invalid-length.onnx"), provider),
                      "Unexpected ONNX tensor shape for 'velocity'");
    CHECK_THROWS_AS(cc::inferGuitarNotes(frames, profile, fixture("missing.onnx"), provider), std::runtime_error);
    frames[2].raw[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK_THROWS_AS(cc::inferGuitarNotes(frames, profile, fixture("static.onnx"), provider), std::invalid_argument);
    ++frames[2].sample;
    CHECK_THROWS_AS(cc::inferGuitarNotes(frames, profile, fixture("static.onnx"), provider), std::invalid_argument);
    CHECK(provider.empty());
}
#else
TEST_CASE("An explicitly requested model fails when ONNX is disabled", "[transcription][onnx]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::string provider = "old provider";
    CHECK_THROWS_WITH(cc::inferGuitarNotes({}, profile, "model.onnx", provider),
                      "ONNX inference is unavailable. Rebuild with CHORALIM_ENABLE_ONNX=ON.");
    CHECK(provider.empty());
}
#endif
