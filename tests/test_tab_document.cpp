// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/tab_document.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace cc = choralim::core;
namespace {
cc::TranscribedNote plucked(double start, int stringNumber, int fret)
{
    cc::TranscribedNote n;
    n.note.onsetSec = start;
    n.note.offsetSec = start + 0.2;
    n.position = {stringNumber, fret, 0.62};
    return n;
}
}

TEST_CASE("Tab corrections retain inference, chord timing and IDs through undo and redo")
{
    auto first = plucked(0.1, 1, 0);
    first.alternatives.push_back({2, 5, 0.38});
    cc::TabDocument tab(6, {first, plucked(0.12, 3, 9), plucked(0.25, 2, 5)});
    tab.edit(1, {2, 5});
    CHECK(tab.notes()[0].edited());
    CHECK(tab.notes()[0].original.stringNumber == 1);
    CHECK(tab.notes()[0].alternatives.front().fret == 5);
    CHECK(tab.notes()[0].onsetSec == 0.1);
    CHECK_THROWS_AS(tab.edit(2, {2, 4}), std::invalid_argument);
    tab.remove(1);
    CHECK_FALSE(tab.notes()[0].position);
    CHECK_THROWS_AS(tab.remove(1), std::invalid_argument);
    tab.edit(2, {2, 24});
    tab.undo();
    tab.undo();
    REQUIRE(tab.notes()[0].position);
    CHECK(tab.notes()[0].position->stringNumber == 2);
    tab.undo();
    CHECK_FALSE(tab.notes()[0].edited());
    CHECK_FALSE(tab.canUndo());
    tab.redo();
    CHECK(tab.canRedo());
    tab.edit(1, {2, 5});
    CHECK(tab.canRedo());
    tab.edit(3, {1, 0});
    CHECK_FALSE(tab.canRedo());
    CHECK(tab.notes()[2].id == 3);
}

TEST_CASE("Tab rejects invalid positions and preserves redo after invalid edits")
{
    cc::TabDocument tab(6, {plucked(0, 1, 1)});
    tab.remove(1);
    tab.undo();
    for (const auto& p : {cc::TabPosition{0, 0}, {7, 0}, {1, -1}, {1, 25}})
        CHECK_THROWS_AS(tab.edit(1, p), std::invalid_argument);
    CHECK_THROWS_AS(tab.edit(0, {1, 0}), std::invalid_argument);
    CHECK_THROWS_AS(tab.remove(2), std::invalid_argument);
    CHECK(tab.canRedo());
    tab.redo();
    CHECK(tab.ascii().empty());
    CHECK_THROWS_AS(cc::TabDocument(6, {plucked(0.1, 2, 3), plucked(0.11, 2, 4)}), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument(6, {plucked(0.5, 2, 3), plucked(0.1, 1, 3)}), std::invalid_argument);
}

TEST_CASE("ASCII tab aligns seven-string chords and wraps only between events")
{
    std::vector<cc::TranscribedNote> notes{plucked(0, 1, 0), plucked(0.03, 7, 12)};
    for (int i = 1; i <= 24; ++i)
        notes.push_back(plucked(i, 7, i));
    cc::TabDocument tab(7, std::move(notes));
    const auto text = tab.ascii();
    CHECK(text.starts_with("1|-0--"));
    CHECK(text.find("7|-12-1--2--") != std::string::npos);
    CHECK(text.ends_with("7|-24-|\n"));
    CHECK(std::count(text.begin(), text.end(), '\n') == 15);
}
