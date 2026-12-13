// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/score_pdf.hpp>
#include <catch2/catch_test_macros.hpp>
#include <stdexcept>
#include <string>

namespace {
using namespace choralim::core;

void attack(PrintedScore& score, int chord, int str, int fret, double time, double duration)
{
    TabNote note;
    note.id = static_cast<int>(score.notes.size()) + 1;
    note.chord = chord;
    note.onsetSec = time;
    note.offsetSec = time + duration;
    note.position = TabPosition{str, fret};
    score.notes.push_back(note);
}

std::string render(const PrintedScore& score)
{
    const auto bytes = score.pdf();
    return {bytes.begin(), bytes.end()};
}
}

TEST_CASE("PDF uses edited chord shapes, tuning and selectable staff with valid object offsets", "[pdf]")
{
    PrintedScore score;
    score.openMidi = {64,59,55,50,45,40};
    score.title = "Study (1)";
    attack(score, 1, 5, 3, 3.4, 0.5);
    attack(score, 1, 4, 2, 3.4, 0.5);
    attack(score, 1, 3, 0, 3.4, 0.5);
    attack(score, 2, 2, 22, 4.1, 0.5);
    score.notes.back().position.reset();
    attack(score, 3, 1, 17, 4.7, 1.9);
    const auto full = render(score);
    CHECK(full.starts_with("%PDF-1.4"));
    CHECK(full.ends_with("%%EOF\n"));
    CHECK(full.find("Study \\(1\\)") != std::string::npos);
    CHECK(full.find("(C) Tj") != std::string::npos);
    CHECK(full.find("(17) Tj") != std::string::npos);
    CHECK(full.find("(22) Tj") == std::string::npos);
    CHECK(full.find("E2   A2   D3") != std::string::npos);
    const auto xref = std::stoul(full.substr(full.rfind("startxref\n")+10));
    REQUIRE(full.substr(xref, 5) == "xref\n");
    auto row = full.find("0000000000 65535 f", xref)+20;
    for (int i = 1; full.at(row) != 't'; ++i, row += 20) {
        const auto offset = std::stoul(full.substr(row, 10));
        CHECK(full.find(std::to_string(i)+" 0 obj", offset) == offset);
    }
    score.showStaff = false;
    const auto tab = render(score);
    CHECK(tab.size() < full.size());
    CHECK(tab.find("(17) Tj") != std::string::npos);
    CHECK(score.notes.front().onsetSec == 3.4);
}

TEST_CASE("PDF paginates seven strings and validates meter, tempo and notes", "[pdf]")
{
    PrintedScore score;
    score.openMidi = {64,59,55,50,45,40,33};
    score.beatsPerBar = 3;
    CHECK_THROWS_AS(score.pdf(), std::invalid_argument);
    for (int i = 0; i < 200; ++i)
        attack(score, i + 1, 7, 12, i * 0.5, 0.5);
    const auto bytes = render(score);
    CHECK(bytes.find("A1   E2") != std::string::npos);
    CHECK(bytes.find("(2) Tj") != std::string::npos);
    std::size_t pos = 0;
    for (int i = 0; i < 200; ++i) {
        pos = bytes.find("(12) Tj", pos);
        REQUIRE(pos != std::string::npos);
        ++pos;
    }
    score.bpm = 0;
    CHECK_THROWS_AS(score.pdf(), std::invalid_argument);
    score.bpm = 100;
    score.beatsPerBar = 0;
    CHECK_THROWS_AS(score.pdf(), std::invalid_argument);
}
