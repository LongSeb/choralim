// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/calibration_session.hpp>
#include <choralim/core/transcription_dsp.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string>
#include <vector>

namespace {
namespace cc = choralim::core;
using Catch::Approx;

// Integer-period calibration signal. Repeating the same sample block prevents
// numerical phase drift from showing up as extra harmonics in a long capture.
std::vector<float> periodicFixture(std::size_t length, int period, int orders, double level = .2)
{
    std::vector<float> samples(length);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto phase = static_cast<double>(i % static_cast<std::size_t>(period)) / period;
        double sum = 0;
        for (int n = 1; n <= orders; ++n)
            sum += std::sin(2. * std::numbers::pi * n * phase) / n;
        samples[i] = static_cast<float>(level * sum);
    }
    return samples;
}

TEST_CASE("A short high-rate calibration adapts the analysis window without inventing decay", "[calibration][limits]")
{
    // At 96 kHz both captures are shorter than the preferred 8192-sample
    // analysis window and end before the first 60 ms decay observation.
    for (const std::size_t count : {2048u, 3081u, 4096u}) {
        CAPTURE(count);
        const auto result = cc::CalibrationAnalyzer::analyzePluck(periodicFixture(count, 256, 6), 96000, 375);
        REQUIRE(result.valid);
        CHECK(result.f0Hz == Approx(375).margin(.1));
        REQUIRE(result.partials.size() >= 6);
        for (int i = 1; i <= 6; ++i) {
            const auto& p = result.partials[static_cast<std::size_t>(i - 1)];
            CHECK(p.measuredHz == Approx(i * 375.).margin(.25));
            CHECK(p.decayDbPerS == 0);
        }
    }
}

TEST_CASE("Band-limited calibration needs three partials and a visible notch before inferring pickup position",
          "[calibration][limits]")
{
    // The analysis guard at 0.45 of 8000 Hz leaves just three measurable
    // harmonics for an eight-sample period. A pure carrier has stable pitch
    // but no evidence for stiffness or a calibrated pickup location.
    const auto single = cc::CalibrationAnalyzer::analyzePluck(periodicFixture(2048, 8, 1), 8000, 1000);
    CHECK_FALSE(single.valid);
    CHECK(single.f0Hz == Approx(1000).margin(.1));
    CHECK(single.rejectionReason == "insufficient_partials");
    CHECK(single.partials.empty());
    for (int period : {8, 16}) {
        const int orders = period / 2 - 1;
        const auto result = cc::CalibrationAnalyzer::analyzePluck(
            periodicFixture(4096, period, orders), 8000, 8000. / period);
        REQUIRE(result.valid);
        REQUIRE(result.partials.size() == static_cast<std::size_t>(orders));
        CHECK(result.partials.back().measuredHz < 3600.);
        CHECK(result.spectralTiltDbPerOct == Approx(-20 * std::log10(2.)).margin(.05));
        CHECK(result.estimatedPickupRatio == Approx(.14));
    }
}

TEST_CASE("A corrected tuner reading retires a pitch hint without counting an unarmed pluck", "[calibration][limits]")
{
    for (int period : {612, 652}) {
        CAPTURE(period);
        cc::CalibrationSession session;
        session.startSession();
        session.skipNoiseFloor();
        session.processSamples(periodicFixture(36000, period, 6), 48000);
        const auto rejected = session.getSnapshot();
        REQUIRE(rejected.lastRejectionReason == "out_of_tune");
        const auto expected = period == 612 ? "Tune up toward E2" : "Heard D2 instead of E2";
        CHECK(rejected.captureHint.find(expected) != std::string::npos);
        session.processSamples(std::vector<float>(4800), 48000);
        CHECK(session.getSnapshot().captureHint == rejected.captureHint);
        // Below the capture threshold, but still readable by the tuner.
        session.processSamples(periodicFixture(4800, 582, 6, .0025), 48000);
        const auto corrected = session.getSnapshot();
        REQUIRE(corrected.liveTuner.valid);
        CHECK(corrected.captureHint.empty());
        CHECK(corrected.plucksCompletedForString == 0);
        CHECK(corrected.captureProgress == 0.);
        CHECK_FALSE(corrected.profile.findString(6)->calibrated);
    }
}

TEST_CASE("An in-tune carrier with no harmonics invites another capture instead of committing a profile",
          "[calibration][limits]")
{
    cc::CalibrationConfig config;
    REQUIRE(config.tuning.setStringHz(6, 1000.));
    cc::CalibrationSession session;
    session.configure(config);
    session.startSession();
    session.skipNoiseFloor();
    session.processSamples(periodicFixture(6000, 8, 1), 8000);
    auto state = session.getSnapshot();
    REQUIRE(state.lastRejectionReason == "insufficient_partials");
    CHECK(state.statusMessage.find("Insufficient harmonics") != std::string::npos);
    CHECK(state.captureHint.find("Unclear note") != std::string::npos);
    CHECK(state.plucksCompletedForString == 0);
    // An overload during the re-arm interval needs an immediate warning
    // even though the user has not yet qualified for a new capture.
    session.processSamples(std::vector<float>(256, 1.f), 8000);
    state = session.getSnapshot();
    CHECK(state.captureHint.find("clipping") != std::string::npos);
    CHECK(state.captureProgress == 0.);
}

TEST_CASE("A missing VQT envelope keeps one sustained spectral attack, ignoring unusable strings",
          "[transcription-dsp][limits]")
{
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    REQUIRE(cc::detectGuitarNotes({}, profile).empty());
    std::vector<cc::FeatureFrame> frames(60);
    for (std::size_t i = 0; i < frames.size(); ++i) {
        auto& frame = frames[i];
        frame.sample = static_cast<std::int64_t>(i) * cc::kAnalysisHop;
        frame.peaks = {{110, .8}, {220, .4}, {330, .2}, {440, .1}};
    }
    for (auto& s : profile.strings) {
        if (s.stringIndex != 5)
            s.f0Hz = 0;
    }
    const auto detected = cc::detectGuitarNotes(frames, profile);
    REQUIRE(detected.size() == 1);
    CHECK(detected.front().pitchHz == Approx(110));
    CHECK(detected.front().offsetSec == Approx(.32));
    profile.findString(5)->stringIndex = 8;
    CHECK(cc::detectGuitarNotes(frames, profile).empty());
}

TEST_CASE("Short captures separate DC and broadband energy without claiming mains hum", "[calibration][limits]")
{
    const auto noise = cc::CalibrationAnalyzer::analyzeNoiseFloor(std::array{0.f, .5f, 0.f, .5f}, 48000);
    CHECK(noise.dcOffset == Approx(.25));
    CHECK(noise.noiseFloorDbfs == Approx(20 * std::log10(.25)));
    CHECK(noise.mainsHumDbfs <= -100.);
}

TEST_CASE("A decay estimate requires three measurable frames after the attack", "[calibration][limits]")
{
    // At 384 kHz, the decay fit starts at sample 23040 (60 ms) and
    // uses 4096 samples per window with 1024-sample hops. Test one
    // complete window, a silent tail, and two windows above the floor.
    for (const std::size_t active : {27300u, 23040u, 25000u}) {
        CAPTURE(active);
        auto samples = periodicFixture(active, 512, 6);
        if (active != 27300)
            samples.resize(33000);
        const auto result = cc::CalibrationAnalyzer::analyzePluck(samples, 384000, 750);
        REQUIRE(result.valid);
        REQUIRE_FALSE(result.partials.empty());
        for (const auto& partial : result.partials)
            CHECK(partial.decayDbPerS == 0.);
    }
}

TEST_CASE("A partial fret-12 pass keeps the current string active", "[calibration][limits]")
{
    cc::CalibrationConfig config;
    config.plucksPerString = 2;
    config.includeFret12Pass = true;
    for (std::uint8_t string = 1; string <= 6; ++string)
        REQUIRE(config.tuning.setStringHz(string, 375.));
    cc::CalibrationSession session;
    session.configure(config);
    session.startSession();
    session.skipNoiseFloor();
    const auto open = periodicFixture(36000, 128, 6);
    const std::vector<float> gap(4800);
    for (int i = 0; i < 6 * config.plucksPerString; ++i) {
        session.processSamples(open, 48000);
        session.processSamples(gap, 48000);
    }
    REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::Fret12Pluck);
    session.processSamples(periodicFixture(36000, 64, 6), 48000);
    const auto snapshot = session.getSnapshot();
    CHECK(snapshot.phase == cc::CalibrationPhase::Fret12Pluck);
    CHECK(snapshot.activeStringNumber == 6);
    CHECK(snapshot.plucksCompletedForString == 1);
    CHECK(snapshot.statusMessage.find("1/2") != std::string::npos);
}

TEST_CASE("Short or out-of-range observations release stale spectral measurements", "[transcription-dsp][limits]")
{
    std::array<cc::NoteObservation, 2> notes{};
    notes[0].offsetSec = .04;
    notes[1].onsetSec = 1.;
    notes[1].offsetSec = 1.2;
    for (auto& note : notes) {
        note.pitchHz = 110.;
        note.cleanPartials = 3;
        note.fletcherB = .0001;
        note.spectralTiltDbPerOct = -6.;
        note.decayDbPerS = -20.;
    }
    const std::array<cc::FeatureFrame, 1> frames{};
    cc::measureNotePartials(frames, notes);
    for (const auto& note : notes) {
        CHECK(note.cleanPartials == 0);
        CHECK_FALSE(note.fletcherB);
        CHECK_FALSE(note.spectralTiltDbPerOct);
        CHECK_FALSE(note.decayDbPerS);
        CHECK(note.pitchHz == 110.);
    }
}
} // namespace
