// SPDX-License-Identifier: GPL-3.0-or-later
#include "TakeExport.h"
#include "TakeProject.h"

#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

namespace {
namespace cc = choralim::core;
namespace ca = choralim::app;

// Original 12-bar study. Time and length are in sixteenths. Bass and melody
// deliberately ring for different lengths, even when they attack together.
struct Pluck {
    int bar, time, length, string, fret;
    const char* mark = "";
};
constexpr Pluck ferry[] {
    {1,0,16,6,0}, {1,0,4,2,0}, {1,4,2,2,0,"h"}, {1,6,2,2,3},
    {1,8,6,1,0}, {1,14,2,2,3},
    {2,0,12,5,3}, {2,0,3,2,1}, {2,3,1,2,0}, {2,4,4,3,2}, {2,8,4,3,0},
    {2,12,2,4,2,"x"}, {2,14,2,3,0},
    {3,0,8,5,0}, {3,0,2,2,1,"/"}, {3,2,6,2,3},
    {3,8,4,4,2}, {3,8,2,2,3,"p"}, {3,10,2,2,1}, {3,12,4,2,0},
    {4,0,12,6,0}, {4,0,12,4,2}, {4,0,12,3,0}, {4,0,12,2,0},
    {5,0,2,6,0,"PM"}, {5,2,1,6,0,"PM"}, {5,3,1,6,0,"PM"},
    {5,4,2,4,2}, {5,6,2,4,2,"x"}, {5,8,2,6,0,"PM"}, {5,10,2,6,0,"PM"},
    {5,12,4,3,2,"/"},
    {6,0,6,3,4,"~"}, {6,6,2,2,3}, {6,8,2,3,4,"\\"}, {6,10,2,3,2},
    {6,12,2,3,0}, {6,14,2,4,2},
    {7,0,4,5,3}, {7,0,4,4,2}, {7,0,4,3,0}, {7,4,2,4,2,"x"},
    {7,6,2,3,0}, {7,8,4,2,1}, {7,12,2,2,3,"b"}, {7,14,2,2,3},
    {8,0,8,5,2}, {8,0,8,4,1}, {8,0,8,3,2}, {8,0,8,2,0},
    {8,10,2,2,0}, {8,12,2,2,1,"p"}, {8,14,2,2,0},
    {9,0,16,6,0}, {9,0,4,2,0}, {9,4,2,2,0,"h"}, {9,6,2,2,3},
    {9,8,6,1,0}, {9,14,2,1,3},
    {10,0,8,5,3}, {10,0,4,1,0}, {10,4,4,2,3},
    {10,8,8,5,0}, {10,8,4,2,1}, {10,12,8,2,0},
    {11,0,8,5,2}, {11,4,2,3,2}, {11,6,2,3,0}, {11,8,4,4,4}, {11,12,4,4,1},
    {12,0,16,6,0}, {12,0,16,4,2}, {12,0,16,3,0}, {12,0,16,2,0}, {12,0,16,1,0}
};

// A synthesized guide track for editing practice, never an accuracy fixture.
ca::TakeProject study()
{
    ca::TakeProject take;
    take.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    take.bpm = 96;
    take.sampleRate = 48000;
    take.sections = {{1, "Theme"}, {5, "Muted riff"}, {9, "Return"}};
    constexpr int step = 7500; // 48 kHz at 96 bpm
    take.samples.resize(12 * 16 * step);
    std::mt19937 rng(218);
    for (const auto& p : ferry) {
        const int start = ((p.bar - 1) * 16 + p.time) * step;
        const int count = p.length * step;
        auto& n = take.notes.emplace_back();
        n.id = static_cast<int>(take.notes.size());
        n.chord = start / step + 1;
        n.inserted = true;
        n.position = cc::TabPosition{p.string, p.fret};
        n.technique = p.mark;
        n.onsetSec = start / take.sampleRate;
        n.offsetSec = (start + count) / take.sampleRate;
        n.velocity = p.time % 4 == 0 ? 0.95 : 0.75;
        const double hz = take.profile.predictPartialHz(static_cast<std::uint8_t>(p.string), p.fret, 1);
        const double decay = n.technique == "PM" ? 23.0 : 1.9;
        double phase = 0;
        for (int i = 0; i < count; ++i) {
            const double t = i / take.sampleRate;
            double semitones = 0;
            if (n.technique == "/" || n.technique == "\\")
                semitones = (n.technique == "/" ? 2 : -2) * std::max(0.0, 1 - (count-i) / 4500.0);
            else if (n.technique == "b")
                semitones = 2 * std::min(1.0, t / 0.16);
            else if (n.technique == "~")
                semitones = 0.15 * std::sin(34 * t);
            phase += 2 * std::numbers::pi * hz * std::exp2(semitones / 12) / take.sampleRate;
            const double noise = 2.0 * rng() / rng.max() - 1.0;
            const double signal = n.technique == "x" ?
                (0.65 * noise + std::sin(t * 1030)) * std::exp(-64 * t) :
                (std::sin(phase) + (0.4 * std::sin(2 * phase) + 0.22 * std::sin(3 * phase)
                 + 0.12 * std::sin(5 * phase)) * std::exp(-4 * t)) * std::exp(-decay * t);
            const double gain = std::min({1.0, i / 96.0, (count - i) / 700.0});
            take.samples[static_cast<std::size_t>(start + i)] += static_cast<float>(0.12 * n.velocity * gain * signal);
        }
    }
    return take;
}
} // namespace

TEST_CASE("Night Ferry is playable after project restore and printable in both layouts", "[studio-score]")
{
    const auto take = study();
    const auto dir = juce::SystemStats::getEnvironmentVariable("CHORALIM_SCORE_EXAMPLE_DIR", {});
    const juce::TemporaryFile scratch(".choralim");
    const auto file = dir.isEmpty() ? scratch.getFile() : juce::File(dir).getChildFile("Night Ferry.choralim");
    REQUIRE(take.write(file).wasOk());
    const auto loaded = ca::TakeProject::read(file);
    REQUIRE(loaded.samples == take.samples);
    const auto tab = cc::TabDocument::restore(6, loaded.notes, loaded.sampleRate, loaded.samples.size());
    REQUIRE(tab.notes().size() == std::size(ferry));
    REQUIRE(tab.durationSeconds() == 30.0);
    for (std::size_t i = 0; i < tab.notes().size(); ++i) {
        CHECK(tab.notes()[i].offsetSec == take.notes[i].offsetSec);
        CHECK(tab.notes()[i].technique == take.notes[i].technique);
    }
    ca::TakeExport out;
    auto& s = out.score.emplace();
    s.title = "Night Ferry";
    s.artist = "Solo guitar";
    s.bpm = loaded.bpm;
    s.notes = tab.notes();
    s.openMidi = {64, 59, 55, 50, 45, 40};
    for (const bool staff : {true, false}) {
        s.showStaff = staff;
        const auto bytes = s.pdf();
        const std::string pdf(bytes.begin(), bytes.end());
        REQUIRE(pdf.find("(PM)") != std::string::npos);
        REQUIRE(pdf.find("/Count 1 ") != std::string::npos);
        // Chord diagrams also use "x". Count the three dead notes on
        // the actual strings by comparing with an unmuted print.
        auto unmuted = s;
        for (auto& note : unmuted.notes)
            if (note.technique == "x")
                note.technique.clear();
        const auto plain = unmuted.pdf();
        const auto crosses = [](const std::string& data) {
            std::size_t count = 0;
            for (auto i = data.find("(x)"); i != std::string::npos; i = data.find("(x)", i + 3))
                ++count;
            return count;
        };
        REQUIRE(crosses(pdf) == crosses(std::string(plain.begin(), plain.end())) + 3);
        if (dir.isNotEmpty())
            REQUIRE(out.write(file.getSiblingFile(staff ? "Night Ferry - Score.pdf" : "Night Ferry - TAB.pdf")).wasOk());
    }
}
