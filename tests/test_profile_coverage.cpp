// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/guitar_profile.hpp>
#include <choralim/core/tab_document.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace {
namespace cc = choralim::core;
using Catch::Approx;

constexpr double nanValue = std::numeric_limits<double>::quiet_NaN();
constexpr double infinity = std::numeric_limits<double>::infinity();

TEST_CASE("Invalid tuning edits preserve the reference and exact string targets", "[tuning][profile]")
{
    auto tuning = cc::Tuning::fromPreset("drop-d", 432.0);
    REQUIRE(tuning.setStringHz(6, 73.25));
    tuning.setReferenceA4Hz(nanValue);
    for (std::uint8_t index : {0, 7, 255}) {
        CAPTURE(index);
        tuning.setStringMidi(index, 42);
        CHECK_FALSE(tuning.hasStringHzOverride(index));
        const auto missing = tuning.stringSpec(index);
        CHECK(missing.stringNumber == index);
        CHECK(missing.midiNote == 0);
        CHECK(missing.targetHz == 0.0);
    }
    CHECK(tuning.referenceA4Hz() == 432.0);
    CHECK(tuning.hasStringHzOverride(6));
    CHECK(tuning.stringSpec(6).targetHz == 73.25);
    for (double hz : {nanValue, infinity, -infinity, -1.0, 0.0}) {
        CAPTURE(hz);
        CHECK(cc::Tuning::hzToMidi(hz) == 0.0);
        CHECK(cc::Tuning::midiToHz(69, hz) == 440.0);
    }
}

TEST_CASE("Pickup priors and calibration completeness follow the instrument", "[profile]")
{
    const auto middle = cc::makeDefaultGuitarProfile({}, "DI", 648, "MIDDLE");
    CHECK(middle.instrument.estimatedPickupRatioXpL0 == Approx(0.18));
    auto neck = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7"), "DI", nanValue, "Neck HB");
    CHECK(neck.instrument.estimatedPickupRatioXpL0 == Approx(0.24));
    CHECK(neck.instrument.scaleLengthMm == 635.0);
    for (auto& string : neck.strings)
        string.calibrated = true;
    REQUIRE(neck.isFullyCalibrated());
    neck.strings.pop_back();
    CHECK_FALSE(neck.isFullyCalibrated());
    CHECK_FALSE(cc::GuitarProfile{}.isFullyCalibrated());
}

TEST_CASE("Profile validation identifies invalid scale lengths and out-of-range MIDI labels", "[profile][json]")
{
    auto profile = cc::makeDefaultGuitarProfile({});
    const auto checkRejected = [&](const char* field) {
        std::string reason;
        CHECK_FALSE(cc::validateGuitarProfile(profile, &reason));
        CHECK(reason.find(field) != std::string::npos);
        std::string parseError;
        CHECK_FALSE(cc::guitarProfileFromJson(cc::guitarProfileToJson(profile), &parseError));
        CHECK(parseError.find(field) != std::string::npos);
    };

    SECTION("Non-finite values must remain invalid after serialization")
    {
        for (double length : {nanValue, infinity, -infinity, 0.0, -635.0}) {
            CAPTURE(length);
            profile.instrument.scaleLengthMm = length;
            checkRejected("scale_length_mm");
        }
    }
    SECTION("The MIDI range is narrower than the stored byte")
    {
        profile.strings.front().midiNote = 127;
        profile.strings.back().midiNote = 0;
        REQUIRE(cc::validateGuitarProfile(profile));
        for (std::uint8_t label : {128, 255}) {
            CAPTURE(label);
            profile.strings.back().midiNote = label;
            checkRejected("string_index 6: midi_note");
        }
    }
}

TEST_CASE("Sparse profile JSON skips nested extensions and resolves late tuning metadata", "[profile][json]")
{
    const auto profile = cc::guitarProfileFromJson(R"({
        "strings": [
            {"string_index":6, "midi_note":45, "f0_hz":1.08e2},
            {"string_index":5}, {"string_index":4}, {"string_index":3}, {"string_index":2},
            {"string_index":1, "target_hz":3.3125E+2, "partial_decay_db_per_s":[0,2.5e-1]}
        ],
        "input_environment": {},
        "instrument": {"extension":{"reference_a4_hz":440,"data":[{"n":0},null]}, "reference_a4_hz":436}
    })");
    REQUIRE(profile);
    CHECK(profile->inputEnvironment.sampleRateHz == 48000);
    REQUIRE(profile->findString(6));
    CHECK(profile->findString(6)->targetHz == Approx(109.0));
    CHECK(profile->findString(6)->f0Hz == 108.0);
    REQUIRE(profile->findString(1));
    CHECK(profile->findString(1)->targetHz == 331.25);
    CHECK(profile->findString(1)->partialDecayDbPerS == std::vector<double>{0.0, 0.25});
}

TEST_CASE("Profile JSON distinguishes empty profiles from damaged object fields", "[profile][json]")
{
    for (const auto* json : {R"({})", R"({"instrument":{},"strings":[]})"}) {
        CAPTURE(json);
        std::string error;
        CHECK_FALSE(cc::guitarProfileFromJson(json, &error));
        CHECK(error.find("strings array has 0") != std::string::npos);
    }
    for (const auto* json : {
             R"({"instrument":null})", R"({"input_environment":[]})", R"({"strings":[false]})",
             R"({"instrument":{"name" "DI"}})", R"({"input_environment":{"input_trim_db" 0}})",
             R"({"strings":[{"string_index" 1}]})", R"({"instrument":{"string_count":"6"}})",
             R"({"instrument":{"string_count":6 "name":"DI"}})",
             R"({"input_environment":{"sample_rate_hz":48000 "input_trim_db":0}})",
             R"({"strings":[{"string_index":1 "midi_note":64}]})"}) {
        CAPTURE(json);
        std::string error;
        CHECK_FALSE(cc::guitarProfileFromJson(json, &error));
        CHECK(error.find("byte offset") != std::string::npos);
    }
}

TEST_CASE("A sub-sample rounding error at a trim boundary keeps a positive duration", "[tab][restore]")
{
    cc::TabNote saved;
    saved.id = 3;
    saved.inserted = true;
    saved.position = cc::TabPosition{1, 0};
    // Both timestamps round to sample 24000, just inside the onset tolerance.
    saved.onsetSec = 0.5 - 5e-10;
    saved.offsetSec = 0.5 - 1e-10;
    auto doc = cc::TabDocument::restore(6, {saved}, 48000, 48000);
    CHECK_FALSE(doc.undo().timelineChanged);
    REQUIRE(doc.trim(0.5, 0.5 + 1.0 / 48000).timelineChanged);
    REQUIRE(doc.sampleCount() == 1);
    REQUIRE(doc.notes().size() == 1);
    CHECK(doc.notes().front().id == saved.id);
    CHECK(doc.notes().front().onsetSec == 0.0);
    CHECK(doc.notes().front().offsetSec == Approx(doc.durationSeconds()));
    REQUIRE(doc.undo().timelineChanged);
    REQUIRE(doc.notes().size() == 1);
    CHECK(doc.notes().front().onsetSec == saved.onsetSec);
    CHECK(doc.notes().front().offsetSec == saved.offsetSec);
}
} // namespace
