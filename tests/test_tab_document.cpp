// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/tab_document.hpp>
#include <choralim/core/guitar_profile.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace cc = choralim::core;
using Catch::Approx;
namespace {
cc::TranscribedNote plucked(double start, int stringNumber, int fret)
{
    cc::TranscribedNote n;
    n.note.onsetSec = start;
    n.note.offsetSec = start + 0.2;
    n.position = {stringNumber, fret, 0.62};
    return n;
}

// One second per note at 1 kHz keeps sample and second arithmetic exact.
constexpr double kRate = 1000.0;

cc::TabDocument timeline(std::size_t samples = 4000, std::size_t cap = 0)
{
    return cc::TabDocument(6, {plucked(0.5, 1, 0), plucked(1.5, 2, 1), plucked(2.5, 3, 2), plucked(3.5, 4, 3)},
                           kRate, samples, cap);
}

std::vector<double> onsets(const cc::TabDocument& tab)
{
    std::vector<double> out;
    for (const auto& n : tab.notes())
        if (n.position)
            out.push_back(n.onsetSec);
    return out;
}

std::vector<int> ids(const cc::TabDocument& tab)
{
    std::vector<int> out;
    for (const auto& n : tab.notes())
        if (n.position)
            out.push_back(n.id);
    return out;
}

std::vector<std::pair<std::size_t, std::size_t>> sources(const cc::TabDocument& tab)
{
    std::vector<std::pair<std::size_t, std::size_t>> out;
    std::size_t cursor = 0;
    for (const auto& c : tab.clips()) {
        CHECK(c.timelineStart == cursor);
        cursor += c.length;
        out.emplace_back(c.sourceStart, c.length);
    }
    CHECK(cursor == tab.sampleCount());
    return out;
}

using Sources = std::vector<std::pair<std::size_t, std::size_t>>;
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

TEST_CASE("Splits are clip boundaries that leave notes and audio mapping untouched")
{
    auto tab = timeline();
    CHECK(tab.splits().empty());
    CHECK_THROWS_AS(cc::TabDocument(6, {}).split(1.0), std::logic_error);
    CHECK_THROWS_AS(tab.split(0.0), std::invalid_argument);
    CHECK_THROWS_AS(tab.split(4.0), std::invalid_argument);
    CHECK_THROWS_AS(tab.split(-1.0), std::invalid_argument);
    CHECK_FALSE(tab.canUndo());

    const auto before = tab.notes();
    auto result = tab.split(1.25, 3000);
    CHECK(result.timelineChanged);
    CHECK(result.playheadSample == 3000);
    CHECK(tab.splits() == std::vector<double>{1.25});
    CHECK(sources(tab) == Sources{{0, 1250}, {1250, 2750}});
    CHECK(tab.split(1.25).timelineChanged == false); // already a boundary: no history entry
    tab.split(3.0);
    CHECK(tab.splits() == std::vector<double>{1.25, 3.0});
    CHECK(onsets(tab) == onsets(cc::TabDocument(timeline())));
    CHECK(tab.notes().size() == before.size());

    CHECK(tab.undo().playheadSample == 0);
    CHECK(tab.splits() == std::vector<double>{1.25});
    CHECK(tab.undo().playheadSample == 3000);
    CHECK(tab.splits().empty());
    CHECK_FALSE(tab.canUndo());
    tab.redo();
    tab.redo();
    CHECK(tab.splits() == std::vector<double>{1.25, 3.0});
}

TEST_CASE("Deleting a range closes the gap, shifts later notes and maps the playhead")
{
    auto tab = timeline();
    CHECK_THROWS_AS(tab.deleteRange(0, 4), std::invalid_argument);
    CHECK_THROWS_AS(tab.deleteRange(2, 2), std::invalid_argument);
    CHECK_THROWS_AS(tab.deleteRange(3, 5), std::invalid_argument);
    CHECK_FALSE(tab.canUndo());

    auto result = tab.deleteRange(1.0, 2.0, 2500);
    CHECK(result.timelineChanged);
    CHECK(result.playheadSample == 1500);
    CHECK(tab.sampleCount() == 3000);
    CHECK(tab.durationSeconds() == 3.0);
    CHECK(sources(tab) == Sources{{0, 1000}, {2000, 2000}});
    CHECK(tab.splits() == std::vector<double>{1.0});
    CHECK(ids(tab) == std::vector<int>{1, 3, 4});
    CHECK(onsets(tab) == std::vector<double>{0.5, 1.5, 2.5});
    // A playhead inside the deleted range lands on the join.
    tab.undo();
    CHECK(tab.deleteRange(1.0, 2.0, 1200).playheadSample == 1000);
    tab.undo();
    CHECK(tab.deleteRange(1.0, 2.0, 400).playheadSample == 400);

    // A note sustaining into the removed audio is cut at the join.
    cc::TabDocument ringing(6, {plucked(0.9, 1, 0)}, kRate, 4000);
    ringing.deleteRange(1.0, 3.0);
    REQUIRE(ringing.notes().size() == 1);
    CHECK(ringing.notes()[0].offsetSec == Approx(1.0));
}

TEST_CASE("Cut and paste duplicate audio with fresh note IDs within the capture cap")
{
    auto tab = timeline(4000, 6000);
    CHECK_THROWS_AS(tab.paste(1.0), std::logic_error);
    tab.copy(1.0, 2.0);
    CHECK(tab.clipboardSeconds() == 1.0);
    CHECK_FALSE(tab.canUndo()); // copy is not an edit

    auto result = tab.paste(3.0, 3500);
    CHECK(result.playheadSample == 4500);
    CHECK(tab.durationSeconds() == 5.0);
    CHECK(sources(tab) == Sources{{0, 3000}, {1000, 1000}, {3000, 1000}});
    CHECK(onsets(tab) == std::vector<double>{0.5, 1.5, 2.5, 3.5, 4.5});
    CHECK(ids(tab) == std::vector<int>{1, 2, 3, 5, 4});
    CHECK(tab.splits() == std::vector<double>{3.0, 4.0});

    // 5 s + 1 s reaches the 6 s cap; one more paste would exceed it and changes nothing.
    tab.paste(0.0);
    CHECK(tab.durationSeconds() == 6.0);
    const auto full = tab.notes();
    CHECK_THROWS_AS(tab.paste(0.0), std::invalid_argument);
    CHECK(tab.notes().size() == full.size());
    CHECK(tab.durationSeconds() == 6.0);

    tab.undo();
    tab.undo();
    CHECK(tab.durationSeconds() == 4.0);
    CHECK(ids(tab) == std::vector<int>{1, 2, 3, 4});

    // Cut fills the clipboard only when the removal succeeds.
    CHECK_THROWS_AS(tab.cut(0.0, 4.0), std::invalid_argument);
    CHECK(tab.clipboardSeconds() == 1.0);
    tab.cut(2.0, 4.0);
    CHECK(tab.clipboardSeconds() == 2.0);
    CHECK(ids(tab) == std::vector<int>{1, 2});
    tab.paste(0.0);
    CHECK(onsets(tab) == std::vector<double>{0.5, 1.5, 2.5, 3.5});
    // IDs from the undone pastes were abandoned with their redo branch.
    CHECK(ids(tab) == std::vector<int>{5, 6, 1, 2});
    // Redo after undo reproduces the same IDs.
    tab.undo();
    tab.redo();
    CHECK(ids(tab) == std::vector<int>{5, 6, 1, 2});
}

TEST_CASE("Move takes its destination in the timeline before the range is removed")
{
    auto later = timeline();
    CHECK_THROWS_AS(later.move(1.0, 2.0, 1.5), std::invalid_argument);
    CHECK_FALSE(later.move(1.0, 2.0, 2.0).timelineChanged);
    CHECK_FALSE(later.move(1.0, 2.0, 1.0).timelineChanged);
    CHECK_FALSE(later.canUndo());
    CHECK(later.move(1.0, 2.0, 3.0, 1500).playheadSample == 2500);
    CHECK(sources(later) == Sources{{0, 1000}, {2000, 1000}, {1000, 1000}, {3000, 1000}});
    CHECK(ids(later) == std::vector<int>{1, 3, 2, 4});
    CHECK(onsets(later) == std::vector<double>{0.5, 1.5, 2.5, 3.5});
    CHECK(later.durationSeconds() == 4.0);

    auto earlier = timeline();
    CHECK(earlier.move(2.0, 4.0, 0.0, 600).playheadSample == 2600);
    CHECK(sources(earlier) == Sources{{2000, 2000}, {0, 2000}});
    CHECK(ids(earlier) == std::vector<int>{3, 4, 1, 2});
    CHECK(earlier.splits() == std::vector<double>{2.0});

    auto toEnd = timeline();
    toEnd.move(0.0, 1.0, 4.0);
    CHECK(sources(toEnd) == Sources{{1000, 3000}, {0, 1000}});
    CHECK(ids(toEnd) == std::vector<int>{2, 3, 4, 1});
}

TEST_CASE("Trim keeps only the selection and is a no-op on the whole take")
{
    auto tab = timeline();
    CHECK_FALSE(tab.trim(0.0, 4.0).timelineChanged);
    CHECK_FALSE(tab.canUndo());
    CHECK(tab.trim(1.0, 3.0, 3500).playheadSample == 2000);
    CHECK(tab.durationSeconds() == 2.0);
    CHECK(sources(tab) == Sources{{1000, 2000}});
    CHECK(tab.splits().empty());
    CHECK(onsets(tab) == std::vector<double>{0.5, 1.5});
    CHECK(ids(tab) == std::vector<int>{2, 3});
}

TEST_CASE("Tab corrections and timeline edits share one undo history")
{
    auto tab = timeline();
    const auto original = tab.ascii();
    tab.edit(2, {1, 6});                 // 1: correction on a note that will move
    tab.remove(1);                       // 2: removal before a timeline edit
    tab.deleteRange(0.0, 1.0);           // 3: timeline (drops note 1's slot, shifts the rest)
    CHECK(ids(tab) == std::vector<int>{2, 3, 4});
    CHECK(tab.notes()[0].onsetSec == 0.5);
    REQUIRE(tab.notes()[0].position);
    CHECK(tab.notes()[0].position->fret == 6); // correction survives the shift
    CHECK(tab.notes()[0].edited());
    tab.edit(3, {2, 7});                 // 4: correction after the timeline edit
    tab.split(1.0);                      // 5
    const auto edited = tab.ascii();
    const auto editedMidi = tab.midi(cc::makeDefaultGuitarProfile(cc::Tuning{}));

    CHECK(tab.undo().timelineChanged);       // 5
    CHECK(tab.redo().timelineChanged);
    CHECK(tab.undo().timelineChanged);
    CHECK_FALSE(tab.undo().timelineChanged); // 4
    CHECK(tab.undo().timelineChanged);       // 3
    CHECK(tab.durationSeconds() == 4.0);
    CHECK(ids(tab) == std::vector<int>{2, 3, 4});
    tab.undo();                              // 2
    CHECK(ids(tab) == std::vector<int>{1, 2, 3, 4});
    tab.undo();                              // 1
    CHECK(tab.ascii() == original);
    CHECK(std::none_of(tab.notes().begin(), tab.notes().end(), [](const auto& n) { return n.edited(); }));
    CHECK_FALSE(tab.canUndo());

    while (tab.canRedo())
        tab.redo();
    CHECK(tab.ascii() == edited);
    CHECK(tab.midi(cc::makeDefaultGuitarProfile(cc::Tuning{})) == editedMidi);
    CHECK(tab.splits() == std::vector<double>{1.0});

    // A new edit after undo discards the redo branch for both kinds of entries.
    tab.undo();
    tab.undo();
    tab.edit(4, {5, 8});
    CHECK_FALSE(tab.canRedo());
    tab.undo();
    tab.discardRedo();
    CHECK_FALSE(tab.canRedo());
}

TEST_CASE("Timeline history and clip counts stay bounded")
{
    auto tab = cc::TabDocument(6, {plucked(0.5, 1, 0)}, kRate, 10000);
    for (int i = 1; i <= 300; ++i)
        tab.split(i * 0.03);
    CHECK(tab.splits().size() == 300);
    int undos = 0;
    while (tab.canUndo()) {
        tab.undo();
        ++undos;
    }
    CHECK(undos == static_cast<int>(cc::TabDocument::kMaxHistoryEntries));
    CHECK(tab.splits().size() == 300 - cc::TabDocument::kMaxHistoryEntries);

    auto many = cc::TabDocument(6, {}, kRate, cc::TabDocument::kMaxTimelineClips + 10);
    for (std::size_t i = 1; i < cc::TabDocument::kMaxTimelineClips; ++i)
        many.split(static_cast<double>(i) / kRate);
    CHECK(many.clips().size() == cc::TabDocument::kMaxTimelineClips);
    CHECK_THROWS_AS(many.split(static_cast<double>(cc::TabDocument::kMaxTimelineClips) / kRate), std::length_error);
    CHECK(many.clips().size() == cc::TabDocument::kMaxTimelineClips);
    CHECK_THROWS_AS(cc::TabDocument(6, {}, 0.0, 100), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument(6, {}, kRate, 0), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument(6, {}, kRate, 200, 100), std::invalid_argument);
}
