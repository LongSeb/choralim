// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// choralim::core::Tuning — preset library (6 & 7-string), per-string custom
// overrides, A4 reference scaling/clamping and MIDI <-> Hz precision.
//
// String numbering follows guitar convention (AGENTS.md): string 1 is the
// highest-pitched string (E4 in E Standard), string N the lowest.

#include <choralim/core/tuning.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using choralim::core::Tuning;
using Catch::Approx;

namespace
{

using choralim::core::StringSpec;

int countOf(const Tuning& t)
{
    return static_cast<int>(t.stringCount());
}

StringSpec spec(const Tuning& t, int stringNumber)
{
    return t.stringSpec(static_cast<std::uint8_t>(stringNumber));
}

double midiOf(const StringSpec& s)
{
    return static_cast<double>(s.midiNote);
}

double hzOf(const StringSpec& s)
{
    return s.targetHz;
}

double midiToHz(double midi, double a4 = Tuning::kDefaultReferenceA4Hz)
{
    return Tuning::midiToHz(midi, a4);
}

double hzToMidi(double hz, double a4 = Tuning::kDefaultReferenceA4Hz)
{
    return Tuning::hzToMidi(hz, a4);
}

std::vector<int> midiNotesOf(const Tuning& t)
{
    std::vector<int> notes;
    for (int s = 1; s <= countOf(t); ++s)
        notes.push_back(static_cast<int>(std::lround(midiOf(spec(t, s)))));
    return notes;
}

struct ExpectedPreset
{
    const char* label;
    std::vector<int> midiHighToLow; // string 1 .. string N
};

// Canonical Milestone 1.1 preset table (string 1 = highest).
const std::vector<ExpectedPreset>& expectedPresets()
{
    static const std::vector<ExpectedPreset> table = {
        { "E Standard",        { 64, 59, 55, 50, 45, 40 } },     // E4 B3 G3 D3 A2 E2
        { "Drop D",            { 64, 59, 55, 50, 45, 38 } },     // ... D2
        { "Eb Standard",       { 63, 58, 54, 49, 44, 39 } },     // Eb4 Bb3 Gb3 Db3 Ab2 Eb2
        { "DADGAD",            { 62, 57, 55, 50, 45, 38 } },     // D4 A3 G3 D3 A2 D2
        { "Drop C",            { 62, 57, 53, 48, 43, 36 } },     // D4 A3 F3 C3 G2 C2
        { "Open G",            { 62, 59, 55, 50, 43, 38 } },     // D4 B3 G3 D3 G2 D2
        { "B Standard 7-Str",  { 64, 59, 55, 50, 45, 40, 35 } }, // ... B1
        { "Drop A 7-Str",      { 64, 59, 55, 50, 45, 40, 33 } }, // ... A1
    };
    return table;
}

// Builds every library preset and returns (label, tuning) pairs matched to the
// expected table by their exact MIDI layout.
std::vector<std::pair<std::string, Tuning>> buildAllPresets(double a4 = Tuning::kDefaultReferenceA4Hz)
{
    std::vector<std::pair<std::string, Tuning>> built;
    for (const auto& preset : Tuning::presets())
    {
        Tuning t = Tuning::fromPreset(preset.id, a4);
        const auto notes = midiNotesOf(t);
        std::string label = "<unmatched>";
        for (const auto& e : expectedPresets())
        {
            if (e.midiHighToLow == notes)
                label = e.label;
        }
        built.emplace_back(label, std::move(t));
    }
    return built;
}

Tuning presetByLabel(const std::string& label, double a4 = Tuning::kDefaultReferenceA4Hz)
{
    std::optional<Tuning> found;
    for (auto& [name, tuning] : buildAllPresets(a4))
    {
        if (name == label)
            found.emplace(std::move(tuning));
    }
    INFO("preset looked up by MIDI layout: " << label);
    REQUIRE(found.has_value());
    return std::move(*found);
}

constexpr double kE2 = 82.40688922821750;  // MIDI 40
constexpr double kB1 = 61.73541265701280;  // MIDI 35
constexpr double kA1 = 55.0;               // MIDI 33
constexpr double kD2 = 73.41619197935190;  // MIDI 38
constexpr double kE4 = 329.6275569128700;  // MIDI 64

} // namespace

TEST_CASE("Tuning reference constants and anchor frequencies", "[tuning][math]")
{
    STATIC_CHECK(Tuning::kDefaultReferenceA4Hz == 440.0);

    CHECK(midiToHz(69.0) == 440.0); // exact: 2^0
    CHECK(midiToHz(57.0) == Approx(220.0).epsilon(1e-12));
    CHECK(midiToHz(81.0) == Approx(880.0).epsilon(1e-12));
    CHECK(midiToHz(40.0) == Approx(82.4069).margin(1e-4));
    CHECK(midiToHz(35.0) == Approx(61.7354).margin(1e-4));
    CHECK(midiToHz(33.0) == Approx(55.0).margin(1e-9));
    CHECK(midiToHz(64.0) == Approx(kE4).epsilon(1e-12));

    CHECK(hzToMidi(440.0) == Approx(69.0).margin(1e-12));
    CHECK(hzToMidi(82.4069) == Approx(40.0).margin(1e-4));
}

TEST_CASE("Tuning midiToHz / hzToMidi round-trip precision < 1e-9", "[tuning][math]")
{
    double worstMidi = 0.0;
    double worstHzRel = 0.0;

    for (double a4 : { 415.0, 432.0, 440.0, 442.0, 466.0 })
    {
        // Fractional MIDI (cents) across the full range incl. extended-range lows.
        for (double m = 0.0; m <= 127.0; m += 0.37)
        {
            const double hz = midiToHz(m, a4);
            worstMidi = std::max(worstMidi, std::abs(hzToMidi(hz, a4) - m));
        }
        for (double hz = 20.0; hz <= 20000.0; hz *= 1.0137)
        {
            const double back = midiToHz(hzToMidi(hz, a4), a4);
            worstHzRel = std::max(worstHzRel, std::abs(back - hz) / hz);
        }
    }

    INFO("worst MIDI error " << worstMidi << ", worst relative Hz error " << worstHzRel);
    CHECK(worstMidi < 1e-9);
    CHECK(worstHzRel < 1e-9);
}

TEST_CASE("Tuning preset library contains all 8 presets with exact MIDI layouts", "[tuning][presets]")
{
    std::size_t libraryCount = 0;
    for ([[maybe_unused]] const auto& p : Tuning::presets())
        ++libraryCount;
    CHECK(libraryCount == expectedPresets().size());

    const auto built = buildAllPresets();
    for (const auto& expected : expectedPresets())
    {
        INFO("expected preset: " << expected.label);
        int matches = 0;
        for (const auto& [name, tuning] : built)
        {
            if (name == expected.label)
                ++matches;
        }
        CHECK(matches == 1);
    }

    for (const auto& [name, tuning] : built)
    {
        INFO("built preset matched as: " << name << " with " << countOf(tuning) << " strings");
        CHECK(name != "<unmatched>");
        CHECK_FALSE(tuning.isCustom());
        CHECK(tuning.referenceA4Hz() == Approx(440.0));

        // Frequencies agree with equal temperament for every string.
        for (int s = 1; s <= countOf(tuning); ++s)
        {
            const auto& st = spec(tuning, s);
            INFO("string " << s);
            CHECK(hzOf(st) == Approx(midiToHz(midiOf(st))).epsilon(1e-9));
        }

        // Strings descend in pitch from string 1 (high) to string N (low).
        for (int s = 1; s < countOf(tuning); ++s)
            CHECK(midiOf(spec(tuning, s)) >= midiOf(spec(tuning, s + 1)));
    }

    // presetId() round-trips the id used to build it.
    for (const auto& preset : Tuning::presets())
    {
        const Tuning t = Tuning::fromPreset(preset.id, 440.0);
        CHECK(t.presetId() == preset.id);
        CHECK(static_cast<std::size_t>(t.stringCount()) == static_cast<std::size_t>(preset.stringCount));
    }
}

TEST_CASE("Tuning preset anchor frequencies (E2, B1, A1, E4)", "[tuning][presets]")
{
    const Tuning eStd = presetByLabel("E Standard");
    REQUIRE(countOf(eStd) == 6);
    CHECK(hzOf(spec(eStd, 6)) == Approx(82.4069).margin(1e-4));
    CHECK(hzOf(spec(eStd, 6)) == Approx(kE2).epsilon(1e-9));
    CHECK(hzOf(spec(eStd, 1)) == Approx(kE4).epsilon(1e-9));

    const Tuning dropD = presetByLabel("Drop D");
    CHECK(hzOf(spec(dropD, 6)) == Approx(kD2).epsilon(1e-9));

    const Tuning bStd7 = presetByLabel("B Standard 7-Str");
    REQUIRE(countOf(bStd7) == 7);
    CHECK(hzOf(spec(bStd7, 7)) == Approx(61.7354).margin(1e-4));
    CHECK(hzOf(spec(bStd7, 7)) == Approx(kB1).epsilon(1e-9));

    const Tuning dropA7 = presetByLabel("Drop A 7-Str");
    REQUIRE(countOf(dropA7) == 7);
    CHECK(hzOf(spec(dropA7, 7)) == Approx(kA1).epsilon(1e-9));
    CHECK(hzOf(spec(dropA7, 6)) == Approx(kE2).epsilon(1e-9));
}

TEST_CASE("Tuning per-string custom override marks the tuning custom and retargets Hz", "[tuning][custom]")
{
    SECTION("6-string: manual drop of string 6 to D2")
    {
        Tuning t = presetByLabel("E Standard");
        REQUIRE_FALSE(t.isCustom());
        const auto before = midiNotesOf(t);

        t.setStringMidi(6, 38);

        CHECK(t.isCustom());
        CHECK(midiOf(spec(t, 6)) == Approx(38.0));
        CHECK(hzOf(spec(t, 6)) == Approx(kD2).epsilon(1e-9));

        // Other strings are untouched.
        const auto after = midiNotesOf(t);
        for (std::size_t i = 0; i + 1 < before.size(); ++i)
            CHECK(after[i] == before[i]);
    }

    SECTION("6-string: override of a treble string")
    {
        Tuning t = presetByLabel("E Standard");
        t.setStringMidi(1, 62); // E4 -> D4
        CHECK(t.isCustom());
        CHECK(hzOf(spec(t, 1)) == Approx(midiToHz(62.0)).epsilon(1e-9));
    }

    SECTION("7-string: low B dropped to A1")
    {
        Tuning t = presetByLabel("B Standard 7-Str");
        t.setStringMidi(7, 33);
        CHECK(t.isCustom());
        CHECK(hzOf(spec(t, 7)) == Approx(kA1).epsilon(1e-9));
    }

    SECTION("custom strings follow the A4 reference")
    {
        Tuning t = presetByLabel("E Standard");
        t.setStringMidi(6, 38);
        t.setReferenceA4Hz(432.0);
        CHECK(hzOf(spec(t, 6)) == Approx(kD2 * 432.0 / 440.0).epsilon(1e-9));
    }
}

TEST_CASE("Tuning A4 reference scales every string and clamps to [415, 466] Hz", "[tuning][reference]")
{
    SECTION("setReferenceA4Hz(432) scales frequencies exactly")
    {
        Tuning t = presetByLabel("E Standard");
        const int n = countOf(t);
        std::vector<double> hz440;
        for (int s = 1; s <= n; ++s)
            hz440.push_back(hzOf(spec(t, s)));

        t.setReferenceA4Hz(432.0);
        CHECK(t.referenceA4Hz() == Approx(432.0));

        for (int s = 1; s <= n; ++s)
        {
            INFO("string " << s);
            CHECK(hzOf(spec(t, s)) == Approx(hz440[static_cast<std::size_t>(s - 1)] * 432.0 / 440.0).epsilon(1e-9));
            CHECK(hzOf(spec(t, s)) == Approx(midiToHz(midiOf(spec(t, s)), 432.0)).epsilon(1e-9));
        }
        CHECK(hzOf(spec(t, 6)) == Approx(80.9086).margin(1e-4)); // E2 @ A4 = 432 Hz
    }

    SECTION("fromPreset honours a non-default A4")
    {
        const Tuning t = presetByLabel("Drop A 7-Str", 432.0);
        CHECK(t.referenceA4Hz() == Approx(432.0));
        CHECK(hzOf(spec(t, 7)) == Approx(kA1 * 432.0 / 440.0).epsilon(1e-9));
    }

    SECTION("out-of-range references clamp")
    {
        Tuning t = presetByLabel("E Standard");

        t.setReferenceA4Hz(300.0);
        CHECK(t.referenceA4Hz() == Approx(415.0));
        CHECK(hzOf(spec(t, 6)) == Approx(kE2 * 415.0 / 440.0).epsilon(1e-9));

        t.setReferenceA4Hz(1000.0);
        CHECK(t.referenceA4Hz() == Approx(466.0));
        CHECK(hzOf(spec(t, 6)) == Approx(kE2 * 466.0 / 440.0).epsilon(1e-9));

        // Boundaries themselves are accepted unchanged.
        t.setReferenceA4Hz(415.0);
        CHECK(t.referenceA4Hz() == Approx(415.0));
        t.setReferenceA4Hz(466.0);
        CHECK(t.referenceA4Hz() == Approx(466.0));
    }

    SECTION("changing A4 does not by itself make a preset custom")
    {
        Tuning t = presetByLabel("DADGAD");
        t.setReferenceA4Hz(442.0);
        CHECK_FALSE(t.isCustom());
    }
}
