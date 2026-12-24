// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/calibration_analyzer.hpp>
#include <choralim/core/calibration_session.hpp>
#include <choralim/core/fft.hpp>
#include <choralim/core/fretboard_solver.hpp>
#include <choralim/core/guitar_profile.hpp>
#include <choralim/core/pitch_tracker.hpp>
#include <choralim/core/tab_document.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace cc = choralim::core;
using Catch::Approx;

constexpr double invalidNumber = std::numeric_limits<double>::quiet_NaN();

TEST_CASE("Timeline ranges round to samples before editing and preserve redo on failure", "[tab][edges]")
{
    cc::TabDocument doc(6, {}, 1000, 1000, 1500);
    doc.copy(-0.0000005, 0.4999);
    REQUIRE(doc.clipboardSeconds() == Approx(0.5));
    REQUIRE(doc.paste(1.0000005, 1400).playheadSample == 1000);
    CHECK(doc.sampleCount() == 1500);
    REQUIRE(doc.undo().timelineChanged);

    CHECK_THROWS_AS(doc.copy(0.5001, 0.5004), std::invalid_argument);
    CHECK_THROWS_AS(doc.cut(0, invalidNumber), std::invalid_argument);
    CHECK_THROWS_AS(doc.trim(-0.000002, 0.5), std::invalid_argument);
    CHECK_THROWS_AS(doc.paste(std::numeric_limits<double>::infinity()), std::invalid_argument);
    CHECK(doc.clipboardSeconds() == Approx(0.5));
    REQUIRE(doc.canRedo());
    REQUIRE(doc.redo().timelineChanged);
    CHECK(doc.clips() == std::vector<cc::TimelineClip>{{0, 1000, 0}, {0, 500, 1000}});

    doc.undo();
    doc.discardRedo();
    CHECK_FALSE(doc.canRedo());
    CHECK_FALSE(doc.redo().timelineChanged);
    CHECK(doc.sampleCount() == 1000);
}

TEST_CASE("Moving an interior slice keeps the playhead on its original source sample", "[tab][edges]")
{
    // Exercise both directions at each side of the half-open source and destination boundaries.
    for (double destination : {0.25, 1.75}) {
        for (std::size_t cursor : {249u, 250u, 749u, 750u, 1249u, 1250u, 1749u, 1750u}) {
            CAPTURE(destination, cursor);
            cc::TabDocument doc(6, {}, 1000, 2000);
            doc.split(1.0);
            const auto moved = doc.move(0.75, 1.25, destination, cursor);
            REQUIRE(moved.timelineChanged);
            const auto clip = std::find_if(doc.clips().begin(), doc.clips().end(), [&](const auto& c) {
                return c.timelineStart <= moved.playheadSample && moved.playheadSample < c.timelineStart + c.length;
            });
            REQUIRE(clip != doc.clips().end());
            CHECK(clip->sourceStart + (moved.playheadSample - clip->timelineStart) == cursor);
            CHECK(doc.undo().playheadSample == cursor);
            CHECK(doc.redo().playheadSample == moved.playheadSample);
        }
    }
}

TEST_CASE("A restored take with no remaining note IDs can still move and undo its audio", "[tab][edges]")
{
    cc::TabNote saved;
    saved.id = std::numeric_limits<int>::max() - 1;
    saved.inserted = true;
    saved.position = cc::TabPosition{1, 0};
    saved.onsetSec = 0.5;
    saved.offsetSec = 0.9;
    auto doc = cc::TabDocument::restore(6, {saved}, 1000, 1000, 2000);
    doc.copy(0.5, 0.75);
    CHECK_THROWS_AS(doc.insert(0, 0.1, {1, 0}), std::length_error);
    CHECK_THROWS_AS(doc.paste(0), std::length_error);
    CHECK_FALSE(doc.canUndo());
    CHECK(doc.sampleCount() == 1000);
    CHECK(doc.clipboardSeconds() == Approx(0.25));

    REQUIRE(doc.move(0.5, 0.75, 0.25).timelineChanged);
    REQUIRE(doc.notes().size() == 1);
    CHECK(doc.notes().front().id == saved.id);
    CHECK(doc.notes().front().onsetSec == Approx(0.25));
    CHECK(doc.notes().front().offsetSec == Approx(0.5));
    REQUIRE(doc.undo().timelineChanged);
    CHECK(doc.notes().front().offsetSec == Approx(saved.offsetSec));
}

TEST_CASE("Export rejects unrepresentable times and pitches before returning a file", "[tab][edges]")
{
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    cc::TabDocument doc(6, {});
    SECTION("time beyond the ASCII bar and MIDI delta limits")
    {
        doc.insert(200000, 200001, {1, 0});
        CHECK_THROWS_AS(doc.ascii(300, 2), std::length_error);
        CHECK_THROWS_AS(doc.midi(profile), std::length_error);
    }
    SECTION("positive frequency below the lowest MIDI key")
    {
        profile.strings.front().targetHz = 1;
        REQUIRE(cc::validateGuitarProfile(profile));
        CHECK_THROWS_AS(doc.midi(profile), std::invalid_argument);
    }
    SECTION("valid open pitch with an out-of-range fret")
    {
        profile.strings.front().targetHz = cc::Tuning::midiToHz(110);
        doc.insert(0, 0.1, {1, 24});
        CHECK_THROWS_AS(doc.midi(profile), std::invalid_argument);
    }
}

TEST_CASE("Empty custom-tuning tracks set and reset pitch bend only on the detuned channel", "[tab][edges]")
{
    cc::Tuning tuning;
    REQUIRE(tuning.setStringHz(3, cc::Tuning::midiToHz(55.25)));
    const auto bytes = cc::TabDocument(6, {}).midi(cc::makeDefaultGuitarProfile(tuning));
    // RPN 0 sets a two-semitone range. A quarter semitone adds 1024 to the 14-bit centre.
    const std::vector<std::uint8_t> setup{
        0, 0xb2, 101, 0, 0, 0xb2, 100, 0, 0, 0xb2, 6, 2, 0, 0xb2, 38, 0,
        0, 0xb2, 101, 127, 0, 0xb2, 100, 127, 0, 0xe2, 0, 72, 0, 0xe2, 0, 64,
        0, 0xff, 0x2f, 0};
    CHECK(std::search(bytes.begin(), bytes.end(), setup.begin(), setup.end()) != bytes.end());
    CHECK(std::count_if(bytes.begin(), bytes.end(), [](auto b) { return (b & 0xf0) == 0xe0; }) == 2);
}

TEST_CASE("Profile JSON preserves escaped metadata and reads mixed legacy and exact targets", "[profile][edges]")
{
    const auto profile = cc::guitarProfileFromJson(R"({
        "extra": {"flags": [true, false, null, -1.2E+3, "unused", {}, []]},
        "instrument": {"future": {}, "name": "\u0041\/\u00e9\u266D\uD834\uDD1E", "reference_a4_hz": 442},
        "input_environment": {"future": [0], "input_trim_db": -1.5},
        "strings": [
            {"string_index": 7, "target_hz": 57.25, "extra": null},
            {"string_index": 6}, {"string_index": 5}, {"string_index": 4},
            {"string_index": 3}, {"string_index": 2}, {"string_index": 1, "midi_note": 69}
        ]
    })");
    REQUIRE(profile);
    CHECK(profile->instrument.name == "A/\xc3\xa9\xe2\x99\xad\xf0\x9d\x84\x9e");
    CHECK(profile->instrument.stringCount == 7);
    CHECK(profile->inputEnvironment.inputTrimDb == -1.5f);
    REQUIRE(profile->findString(7));
    CHECK(profile->findString(7)->targetHz == Approx(57.25));
    REQUIRE(profile->findString(1));
    CHECK(profile->findString(1)->targetHz == Approx(442));

    auto edited = *profile;
    edited.instrument.name += "\"\\\b\f\n\r\t\x01";
    const auto encoded = cc::guitarProfileToJson(edited);
    CHECK(encoded.find(R"(\"\\\b\f\n\r\t\u0001)") != std::string::npos);
    const auto decoded = cc::guitarProfileFromJson(encoded);
    REQUIRE(decoded);
    CHECK(decoded->instrument.name == edited.instrument.name);
}

TEST_CASE("Unknown profile fields must still be valid JSON and respect nesting limits", "[profile][edges]")
{
    const auto json = cc::guitarProfileToJson(cc::makeDefaultGuitarProfile(cc::Tuning{}));
    const auto withExtension = [&](const std::string& value) {
        return "{\"extension\":" + value + "," + json.substr(1);
    };
    const auto nested = [](std::size_t depth) {
        return std::string(depth, '[') + "0" + std::string(depth, ']');
    };
    REQUIRE(cc::guitarProfileFromJson(withExtension(nested(64))));
    std::string error;
    CHECK_FALSE(cc::guitarProfileFromJson(withExtension(nested(65)), &error));
    CHECK(error.find("depth") != std::string::npos);

    for (const auto* value : {
             "01", "-", "1.", "1e+", "1e9999", "nul", "fals", "?", "[1 2]", "[1,]",
             R"({"k" 0})", R"({"k": 1 "v": 2})", R"("\q")", R"("\uZZZZ")", R"("\ud800")",
             R"("\ud800\u0041")", R"("\ud800\uZZZZ")", R"("\udfff")", "\"line\nbreak\""}) {
        CAPTURE(value);
        error.clear();
        CHECK_FALSE(cc::guitarProfileFromJson(withExtension(value), &error));
        CHECK(error.find("byte offset") != std::string::npos);
    }
    CHECK_FALSE(cc::guitarProfileFromJson(json + "{}"));
}

TEST_CASE("Malformed typed profile fields report a parse error before structural validation", "[profile][edges]")
{
    for (const auto* input : {
             R"({"instrument":{"string_count":6.5}})", R"({"instrument":{"string_count":256}})",
             R"({"input_environment":{"input_trim_db":null}})", R"({"strings":{}})",
             R"({"strings":[{} {}]})", R"({"strings":[{"calibrated":1}]})",
             R"({"strings":[{"partial_frequencies_hz":false}]})",
             R"({"strings":[{"partial_decay_db_per_s":[1 2]}]})",
             R"({"strings":[{"partial_amplitudes_rel_db":[null]}]})",
             R"({"profile_id":"unfinished)", R"({"profile_id":"\)", R"({"profile_id":"\u1)",
             R"({"instrument":{"reference_a4_hz":)", R"({"instrument":{"reference_a4_hz":-)"}) {
        CAPTURE(input);
        std::string error;
        CHECK_FALSE(cc::guitarProfileFromJson(input, &error));
        CHECK(error.find("byte offset") != std::string::npos);
    }
}

TEST_CASE("Profile prediction distinguishes an ideal string from a missing measurement", "[profile][edges]")
{
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{}, " -- ", 635, "Neck + Middle");
    CHECK(profile.instrument.estimatedPickupRatioXpL0 == Approx(0.21));
    CHECK(profile.profileId == "guitar-e-standard-neck-middle");
    auto& first = profile.strings.front();
    first.f0Hz = 330;
    first.fletcherB0 = 0;
    CHECK(profile.predictPartialHz(1, 12, 3) == Approx(1980));
    CHECK(profile.predictPartialHz(1, -1, 1) == Approx(330));
    CHECK(profile.predictPartialHz(1, 0, 0) == 0);
    CHECK(profile.predictPartialHz(7, 0, 1) == 0);
    CHECK(profile.predictFletcherB(7, 12) == 0);
    CHECK(profile.findString(0) == nullptr);
    first.fletcherB0 = 0.001;
    first.fretScalingGamma = 2;
    CHECK(profile.predictPartialHz(1, 12, 3) == Approx(1980 * std::sqrt(1 + 0.004 * 9)));
}

cc::NoteObservation observation(double hz)
{
    cc::NoteObservation note;
    note.pitchHz = hz;
    note.offsetSec = 0.25;
    return note;
}

TEST_CASE("The solver and playable filter agree at the open-string pitch tolerance", "[fretboard][edges]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    cc::SolverOptions options;
    options.maxFret = 0;
    options.maxFrettingFingers = 0;
    options.pitchToleranceCents = 25;
    const auto hz = profile.strings.back().targetHz;
    for (const double sign : {-1.0, 1.0}) {
        CAPTURE(sign);
        const std::array edge{observation(hz * std::exp2(sign * 25 / 1200))};
        REQUIRE(cc::selectPlayableNotes(edge, profile, options).size() == 1);
        const auto solved = cc::solveFretboard(edge, profile, options);
        REQUIRE(solved.size() == 1);
        CHECK(solved.front().position.stringNumber == 6);
        CHECK(solved.front().position.fret == 0);
        CHECK(solved.front().position.confidence == Approx(1));

        const std::array outside{observation(hz * std::exp2(sign * 25.01 / 1200))};
        CHECK(cc::selectPlayableNotes(outside, profile, options).empty());
        CHECK_THROWS_AS(cc::solveFretboard(outside, profile, options), cc::FretboardSolverError);
    }

    options.maxFret = 1;
    const std::array fretted{observation(cc::Tuning::midiToHz(41))};
    CHECK(cc::selectPlayableNotes(fretted, profile, options).empty());
    CHECK_THROWS_AS(cc::solveFretboard(fretted, profile, options), cc::FretboardSolverError);
}

TEST_CASE("A one-path live beam replaces an earlier candidate with stronger evidence", "[fretboard][edges]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::array input{observation(profile.strings.front().targetHz)};
    auto& prior = input.front().fretPrior.emplace();
    prior.fill(0);
    prior[25 + 5] = 1;
    cc::SolverOptions options;
    options.style = cc::PlayerStyle::OpenPosition;
    options.mode = cc::SolverMode::Live;
    options.beamWidth = 1;
    options.liveLookaheadEvents = 0;
    const auto live = cc::solveFretboard(input, profile, options);
    REQUIRE(live.size() == 1);
    CHECK(live.front().position.stringNumber == 2);
    CHECK(live.front().position.fret == 5);
    CHECK(live.front().position.confidence == Approx(1));
    CHECK(live.front().alternatives.empty());

    options.mode = cc::SolverMode::Offline;
    const auto offline = cc::solveFretboard(input, profile, options);
    REQUIRE(offline.size() == 1);
    CHECK(offline.front().position.stringNumber == live.front().position.stringNumber);
    CHECK(offline.front().position.confidence < 1);
    CHECK_FALSE(offline.front().alternatives.empty());
}

TEST_CASE("Solver rejects bad evidence and reports numeric overflow at its input index", "[fretboard][edges]")
{
    using Code = cc::FretboardSolverError::Code;
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    cc::SolverOptions options;
    std::array input{observation(profile.strings.front().targetHz)};
    auto expected = Code::InvalidNote;
    SECTION("negative calibration damping")
    {
        profile.strings.back().partialDecayDbPerS = {1, -1};
        expected = Code::InvalidProfile;
    }
    SECTION("non-finite decay estimate") { input.front().decayDbPerS = invalidNumber; }
    SECTION("probability outside the unit interval") { input.front().fretPrior.emplace().back() = 1.01f; }
    SECTION("unrepresentable weighted cost")
    {
        input.front().fretPrior.emplace().fill(0);
        options.neuralWeight = std::numeric_limits<double>::max();
        expected = Code::InvalidOptions;
    }
    try {
        cc::solveFretboard(input, profile, options);
        FAIL("Invalid solver input was accepted");
    } catch (const cc::FretboardSolverError& error) {
        CHECK(error.code() == expected);
        if (expected == Code::InvalidProfile)
            CHECK_FALSE(error.noteIndex());
        else
            CHECK(error.noteIndex() == 0);
    }
}

TEST_CASE("Calibration FFT handles degenerate windows and leaves a mismatched buffer intact", "[calibration][edges]")
{
    CHECK_THROWS_AS(cc::Radix2Fft(0), std::invalid_argument);
    CHECK_THROWS_AS(cc::Radix2Fft(3), std::invalid_argument);
    CHECK(cc::makeBlackmanHarrisWindow(0).empty());
    CHECK(cc::makeBlackmanHarrisWindow(1) == std::vector<double>{1});
    CHECK(cc::makeBlackmanHarrisDerivativeWindow(1) == std::vector<double>{0});

    std::array data{std::complex<double>{1, 2}, std::complex<double>{3, 4}};
    const auto original = data;
    cc::Radix2Fft(4).forward(data);
    CHECK(data == original);
}

TEST_CASE("Pitch tracking rejects frames with too little overlap for a lag estimate", "[calibration][edges]")
{
    const cc::PitchTracker tracker(48000);
    for (const auto size : {63, 66, 80}) {
        const std::vector<float> frame(size, 0.125f);
        CHECK_FALSE(tracker.analyzeFrame(frame).valid);
    }
    CHECK(cc::PitchTracker::minFrameSizeFor(invalidNumber, invalidNumber) ==
          cc::PitchTracker::minFrameSizeFor(20, 48000));
    CHECK(cc::PitchTracker::minFrameSizeFor(1, 384000) == 32768);
}

TEST_CASE("Calibration rejects DC and incomplete captures without inventing a pitch", "[calibration][edges]")
{
    using Analyzer = cc::CalibrationAnalyzer;
    const std::vector<float> dc(4096, 0.125f);
    const auto floor = Analyzer::analyzeNoiseFloor(dc, 48000);
    CHECK(floor.dcOffset == Approx(0.125));
    CHECK(floor.noiseFloorDbfs == Approx(-120));
    CHECK(floor.mainsHumDbfs == Approx(-120));
    CHECK(Analyzer::analyzeNoiseFloor(dc, invalidNumber).dcOffset == 0);
    CHECK(Analyzer::analyzeAttackHfRatioDb(dc, invalidNumber) == Approx(-10));
    CHECK(Analyzer::analyzeAttackHfRatioDb({}, 48000) == Approx(-10));
    const auto pluck = Analyzer::analyzePluck(dc, 48000, 110);
    CHECK_FALSE(pluck.valid);
    CHECK(pluck.rejectionReason == "low_clarity");
    CHECK(pluck.partials.empty());
    CHECK_FALSE(Analyzer::analyzePluck({}, 48000, 110).valid);
    CHECK_FALSE(Analyzer::analyzePluck(dc, 48000, invalidNumber).valid);
}

TEST_CASE("Noise measurement restarts on rate changes and skips only reuse enough samples", "[calibration][edges]")
{
    cc::CalibrationSession session;
    session.startSession();
    const std::vector<float> silence(2000, 0);
    session.processSamples(silence, 8000);
    REQUIRE(session.getSnapshot().noiseFloorProgress == Approx(0.125));
    for (double invalidRate : {invalidNumber, 7999.0, 384001.0}) {
        session.setSampleRate(invalidRate);
        CHECK(session.getSnapshot().noiseFloorProgress == Approx(0.125));
    }

    SECTION("skip at the quarter-second threshold keeps the measurement")
    {
        session.skipNoiseFloor();
        const auto snap = session.getSnapshot();
        CHECK(snap.phase == cc::CalibrationPhase::OpenPluck);
        CHECK(snap.profile.inputEnvironment.noiseFloorDbfs == Approx(-120));
    }
    SECTION("a new rate discards old samples even with no incoming audio")
    {
        session.processSamples({}, 16000);
        const auto snap = session.getSnapshot();
        CHECK(snap.phase == cc::CalibrationPhase::NoiseFloor);
        CHECK(snap.profile.inputEnvironment.sampleRateHz == 16000);
        CHECK(snap.noiseFloorProgress == 0);
        session.processSamples(silence, 16000);
        session.skipNoiseFloor();
        CHECK(session.getSnapshot().profile.inputEnvironment.noiseFloorDbfs == Approx(-80));
    }
    SECTION("retry clears the partial measurement")
    {
        session.retryActiveString();
        CHECK(session.getSnapshot().noiseFloorProgress == 0);
        session.skipNoiseFloor();
        CHECK(session.getSnapshot().profile.inputEnvironment.noiseFloorDbfs == Approx(-80));
    }
}

TEST_CASE("Retrying a loaded seven-string profile isolates the selected calibration", "[calibration][edges]")
{
    cc::CalibrationSession session;
    cc::CalibrationConfig config;
    config.instrumentName.clear();
    config.pickupLabel.clear();
    config.scaleLengthMm = invalidNumber;
    config.plucksPerString = 99;
    session.configure(config);
    const auto defaults = session.getSnapshot();
    CHECK(defaults.plucksRequiredForString == 3);
    CHECK(defaults.profile.instrument.name == "Electric Guitar");
    CHECK(defaults.profile.instrument.pickupPositionLabel == "Bridge");
    CHECK(defaults.profile.instrument.scaleLengthMm == Approx(635));

    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("b-standard-7"));
    profile.instrument.tuningPresetId = "unknown";
    for (auto& s : profile.strings)
        s.calibrated = true;
    REQUIRE(session.loadProfile(profile));
    REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::Completed);
    session.retryActiveString();
    session.selectString(0);
    session.selectString(8);
    const auto retry = session.getSnapshot();
    REQUIRE(retry.active);
    CHECK(retry.phase == cc::CalibrationPhase::OpenPluck);
    CHECK(retry.activeStringNumber == 7);
    for (const auto& s : retry.profile.strings)
        CHECK(s.calibrated == (s.stringIndex != 7));

    profile.strings.front().fletcherB0 = -1;
    std::string error;
    CHECK_FALSE(session.loadProfile(profile, &error));
    CHECK(error.find("fletcher_B0") != std::string::npos);
    const auto after = session.getSnapshot();
    CHECK(after.active);
    CHECK(after.phase == retry.phase);
    CHECK(after.activeStringNumber == retry.activeStringNumber);
    CHECK(cc::guitarProfileToJson(after.profile) == cc::guitarProfileToJson(retry.profile));
}

} // namespace
