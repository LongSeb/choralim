// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/score_pdf.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using choralim::core::PrintedScore;
using choralim::core::TabNote;
using choralim::core::TabPosition;

// Identical open pitches let us exercise collisions without a performance fixture.
// The default tempo gives exactly eight engraving ticks per second.
PrintedScore blankGrid()
{
    PrintedScore grid;
    grid.openMidi.assign(6, 60);
    grid.bpm = 120;
    return grid;
}

TabNote marker(int string, int fret, int start, int end)
{
    TabNote note;
    note.position = TabPosition{string, fret};
    note.onsetSec = start / 8.;
    note.offsetSec = end / 8.;
    return note;
}

std::string contents(const PrintedScore& grid)
{
    const auto bytes = grid.pdf();
    return {bytes.begin(), bytes.end()};
}

std::size_t instances(std::string_view data, std::string_view token)
{
    std::size_t count = 0;
    for (auto pos = data.find(token); pos != data.npos; pos = data.find(token, pos + token.size()))
        ++count;
    return count;
}

TEST_CASE("PDF rejects invalid visible positions and times without rejecting undo history", "[pdf][limits]")
{
    auto grid = blankGrid();
    grid.notes = {marker(6, 24, 0, 1)};
    const auto original = grid.pdf();
    for (const auto position : {TabPosition{0, 0}, TabPosition{7, 0}, TabPosition{1, -1}, TabPosition{1, 25}}) {
        CAPTURE(position.stringNumber, position.fret);
        grid.notes.front().position = position;
        CHECK_THROWS_AS(grid.pdf(), std::invalid_argument);
    }
    const auto notANumber = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    for (double onset : {-1., .125, .5, notANumber, -inf}) {
        CAPTURE(onset);
        grid.notes.front() = marker(6, 24, 0, 1);
        grid.notes.front().onsetSec = onset;
        CHECK_THROWS_AS(grid.pdf(), std::invalid_argument);
    }
    for (double offset : {0., 3600.001, notANumber, inf}) {
        CAPTURE(offset);
        grid.notes.front() = marker(6, 24, 0, 1);
        grid.notes.front().offsetSec = offset;
        CHECK_THROWS_AS(grid.pdf(), std::invalid_argument);
    }
    // Removed notes are inert even when their old boundaries are stale.
    grid.notes.front().position.reset();
    grid.notes.push_back(marker(6, 24, 0, 1));
    CHECK(std::ranges::equal(grid.pdf(), original));
    grid.notes.back() = marker(6, 24, 28799, 28800);
    CHECK(std::ranges::equal(grid.pdf(), original));
}

TEST_CASE("PDF header raster has exact byte bounds and replaces both text labels", "[pdf][limits]")
{
    auto grid = blankGrid();
    grid.title = "Title fallback";
    grid.artist = "Artist fallback";
    grid.notes = {marker(1, 0, 0, 1)};
    constexpr std::size_t bytes = PrintedScore::headingWidth * PrintedScore::headingHeight;
    for (const auto size : {bytes - 1, bytes + 1}) {
        grid.heading.resize(size);
        CHECK_THROWS_AS(grid.pdf(), std::invalid_argument);
    }
    grid.heading.resize(bytes);
    grid.heading.front() = 255;
    grid.heading[bytes / 2] = 10;
    grid.heading.back() = 127;
    const auto pdf = contents(grid);
    const auto attributes = std::string("/Subtype /Image /ColorSpace /DeviceGray /BitsPerComponent 8 /Width ") +
        std::to_string(PrintedScore::headingWidth) + " /Height " + std::to_string(PrintedScore::headingHeight) +
        " /Length " + std::to_string(bytes) + " >>\nstream\n";
    const auto image = pdf.find(attributes);
    REQUIRE(image != pdf.npos);
    const auto payload = std::string_view(pdf).substr(image + attributes.size());
    REQUIRE(payload.size() >= bytes);
    const std::string_view expected(reinterpret_cast<const char*>(grid.heading.data()), bytes);
    CHECK(std::ranges::equal(payload.substr(0, bytes), expected));
    CHECK(payload.substr(bytes).starts_with("\nendstream"));
    CHECK(instances(pdf, "/Heading Do") == 1);
    CHECK(pdf.find("fallback") == pdf.npos);
    CHECK(pdf.find("Tuning   ") != pdf.npos);
    grid.heading.clear();
    const auto textOnly = contents(grid);
    CHECK(instances(textOnly, "fallback") == 2);
    CHECK(textOnly.find("/Heading") == textOnly.npos);
}

TEST_CASE("PDF resolves same-string tick collisions and near-boundary gaps locally", "[pdf][limits]")
{
    auto grid = blankGrid();
    grid.notes = {marker(2, 18, 0, 8), marker(2, 19, 0, 2)};
    const auto collided = grid.pdf();
    CHECK(grid.notes[0].offsetSec == 1.);
    CHECK(grid.notes[1].onsetSec == 0.);
    grid.notes = {marker(2, 18, 0, 1), marker(2, 19, 1, 2)};
    CHECK(std::ranges::equal(grid.pdf(), collided));

    grid.notes = {marker(2, 18, 0, 7), marker(2, 19, 8, 9)};
    const auto nearBoundary = grid.pdf();
    grid.notes[0].offsetSec = 1.;
    CHECK(std::ranges::equal(grid.pdf(), nearBoundary));
}

TEST_CASE("PDF balances five measures over two systems even after a silent lead-in", "[pdf][limits]")
{
    auto grid = blankGrid();
    grid.keepLeadIn = true;
    grid.notes = {marker(1, 24, 64, 65)};
    for (bool staff : {true, false}) {
        grid.showStaff = staff;
        std::istringstream lines(contents(grid));
        std::vector<double> rows;
        constexpr std::string_view prefix = "BT /F1 6.500 Tf ";
        for (std::string line; std::getline(lines, line);) {
            if (!line.starts_with(prefix))
                continue;
            std::istringstream label(line.substr(prefix.size()));
            label.imbue(std::locale::classic());
            double x = 0., y = 0.;
            std::string op, number;
            REQUIRE(static_cast<bool>(label >> x >> y >> op >> number));
            rows.push_back(y);
            CHECK(op == "Td");
            CHECK(number == std::string("(") + std::to_string(rows.size()) + ")");
        }
        REQUIRE(rows.size() == 5);
        // A greedy wrap would leave the fifth measure alone on the second row.
        CHECK(rows[0] == rows[1]);
        CHECK(rows[1] == rows[2]);
        CHECK(rows[2] > rows[3]);
        CHECK(rows[3] == rows[4]);
    }
}

TEST_CASE("PDF splits a long muted marker into one cross and silence", "[pdf][limits]")
{
    auto grid = blankGrid();
    grid.notes = {marker(3, 24, 0, 5)};
    grid.notes.front().technique = "x";
    const auto pdf = contents(grid);
    CHECK(instances(pdf, "q 1.05 w ") == 1);
    CHECK(instances(pdf, " Td (x) Tj") == 1);
    CHECK(instances(pdf, " Td (24) Tj") == 0);
    CHECK(instances(pdf, "0.65 w ") == 0); // No tie to the following rest.
}

TEST_CASE("PDF separates neighboring heads and deduplicates only identical unisons", "[pdf][limits]")
{
    auto grid = blankGrid();
    grid.notes = {marker(1, 0, 0, 4), marker(2, 2, 0, 4)};
    const auto pair = contents(grid);
    grid.notes.push_back(marker(3, 0, 0, 4));
    grid.notes.push_back(marker(4, 24, 0, 4));
    grid.notes.back().technique = "x";
    const auto mixed = contents(grid);
    CHECK(instances(mixed, " Td (0) Tj") == 2);
    CHECK(instances(mixed, " Td (2) Tj") == 1);
    CHECK(instances(mixed, "q 1.05 w ") == 1);
    CHECK(instances(mixed, " cm /G") == instances(pair, " cm /G"));
}

TEST_CASE("PDF preserves independent short lower attacks under a sustained upper marker", "[pdf][limits]")
{
    auto grid = blankGrid();
    grid.notes = {marker(1, 12, 0, 12), marker(3, 12, 0, 1), marker(3, 12, 4, 5)};
    for (bool staff : {true, false}) {
        grid.showStaff = staff;
        const auto pdf = contents(grid);
        CHECK(instances(pdf, " Td (12) Tj") == 3);
        CHECK(instances(pdf, "q 1.35 w ") == 4);
        CHECK(instances(pdf, "q 1 G ") == 3);
    }
}

TEST_CASE("PDF preserves every string when both voices have unfinished markers", "[pdf][limits]")
{
    auto grid = blankGrid();
    grid.notes = {marker(3, 17, 0, 8), marker(1, 17, 1, 6),
                  marker(2, 17, 2, 3), marker(5, 17, 2, 3), marker(6, 17, 2, 3)};
    for (bool staff : {true, false}) {
        grid.showStaff = staff;
        const auto pdf = contents(grid);
        CHECK(instances(pdf, " Td (17) Tj") == 5);
    }
}

TEST_CASE("PDF reserves a dot for a three-tick lead-in", "[pdf][limits]")
{
    auto grid = blankGrid();
    grid.keepLeadIn = true;
    for (bool staff : {true, false}) {
        grid.showStaff = staff;
        grid.notes = {marker(1, 0, 2, 4)};
        const auto plain = contents(grid);
        grid.notes = {marker(1, 0, 3, 4)};
        const auto dotted = contents(grid);
        // The TAB-only one-tick flag is made of curves, while the staff
        // uses a glyph for either flag. Only the rest gains a glyph.
        CHECK(instances(dotted, " cm /G") == instances(plain, " cm /G") + 1);
    }
}

TEST_CASE("Repeated high-position shapes share one diagram and retain both labels", "[pdf][limits]")
{
    auto grid = blankGrid();
    // The same isolated shape duplicated in adjacent columns tests label
    // spacing and diagram deduplication independently of the tuning preset.
    grid.openMidi = {67, 64, 60, 60, 60, 60};
    for (int string : {1, 2, 3}) {
        grid.notes.push_back(marker(string, 12, 0, 4));
        grid.notes.push_back(marker(string, 12, 4, 8));
    }
    const auto pdf = contents(grid);
    CHECK(instances(pdf, " Td (C) Tj") == 3);
    CHECK(instances(pdf, " Td (9) Tj") == 1);
    CHECK(instances(pdf, " Td (12) Tj") == 6);
}
} // namespace
