// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/tab_document.hpp>
#include <choralim/core/guitar_profile.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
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

TEST_CASE("Detected articulations start a clean take and can be corrected", "[tab][technique]")
{
    const std::vector<cc::TranscribedNote> notes{plucked(0, 3, 2), plucked(0.2, 3, 4)};
    cc::TabDocument tab(6, notes, kRate, 1000, 0, {"h", ""});
    REQUIRE_FALSE(tab.canUndo());
    CHECK(tab.notes()[0].technique == "h");
    CHECK(tab.setTechnique(1, "/"));
    CHECK(tab.notes()[0].technique == "/");
    tab.undo();
    CHECK(tab.notes()[0].technique == "h");
    CHECK_FALSE(tab.canUndo());
    CHECK_THROWS_AS(cc::TabDocument(6, notes, kRate, 1000, 0, {"p"}), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument(6, notes, kRate, 1000, 0, {"?", ""}), std::invalid_argument);
}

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

namespace {
struct ParsedMidiNote {
    int channel = 0;
    int note = 0;
    int velocity = 0;
    double onsetSec = 0.0;
    double offsetSec = 0.0;
};

struct ParsedMidi {
    int trackCount = 0;
    int ppqn = 0;
    bool hasTempo = false;
    unsigned usPerQuarter = 500000;
    bool hasTimeSignature = false;
    int tsNum = 0;
    int tsDenomPow = 0;
    std::vector<ParsedMidiNote> notes;
};

std::uint32_t readBe32(const std::vector<std::uint8_t>& data, std::size_t pos)
{
    return (static_cast<std::uint32_t>(data.at(pos)) << 24) |
           (static_cast<std::uint32_t>(data.at(pos + 1)) << 16) |
           (static_cast<std::uint32_t>(data.at(pos + 2)) << 8) |
           static_cast<std::uint32_t>(data.at(pos + 3));
}

std::uint16_t readBe16(const std::vector<std::uint8_t>& data, std::size_t pos)
{
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data.at(pos)) << 8) |
                                      static_cast<std::uint16_t>(data.at(pos + 1)));
}

unsigned readVlq(const std::vector<std::uint8_t>& data, std::size_t& pos)
{
    unsigned value = 0;
    for (int i = 0; i < 4; ++i) {
        const std::uint8_t byte = data.at(pos++);
        value = (value << 7) | static_cast<unsigned>(byte & 0x7fu);
        if ((byte & 0x80u) == 0)
            return value;
    }
    throw std::runtime_error("Invalid VLQ");
}

ParsedMidi parseMidi(const std::vector<std::uint8_t>& bytes)
{
    REQUIRE(bytes.size() >= 14);
    REQUIRE(std::string(bytes.begin(), bytes.begin() + 4) == "MThd");
    REQUIRE(readBe32(bytes, 4) == 6);
    REQUIRE(readBe16(bytes, 8) == 1);
    ParsedMidi out;
    out.trackCount = readBe16(bytes, 10);
    out.ppqn = readBe16(bytes, 12);

    std::size_t pos = 14;
    for (int t = 0; t < out.trackCount; ++t) {
        REQUIRE(pos + 8 <= bytes.size());
        REQUIRE(std::string(bytes.begin() + static_cast<std::ptrdiff_t>(pos),
                            bytes.begin() + static_cast<std::ptrdiff_t>(pos + 4)) == "MTrk");
        const std::uint32_t len = readBe32(bytes, pos + 4);
        pos += 8;
        const std::size_t end = pos + len;
        REQUIRE(end <= bytes.size());

        unsigned tick = 0;
        std::vector<ParsedMidiNote> active;
        while (pos < end) {
            tick += readVlq(bytes, pos);
            const std::uint8_t status = bytes.at(pos++);
            if (status == 0xff) {
                const std::uint8_t metaType = bytes.at(pos++);
                const unsigned metaLen = readVlq(bytes, pos);
                if (metaType == 0x51 && metaLen == 3) {
                    out.hasTempo = true;
                    out.usPerQuarter = (static_cast<unsigned>(bytes.at(pos)) << 16) |
                                       (static_cast<unsigned>(bytes.at(pos + 1)) << 8) |
                                       static_cast<unsigned>(bytes.at(pos + 2));
                } else if (metaType == 0x58 && metaLen == 4) {
                    out.hasTimeSignature = true;
                    out.tsNum = bytes.at(pos);
                    out.tsDenomPow = bytes.at(pos + 1);
                }
                pos += metaLen;
            } else {
                const std::uint8_t type = status & 0xf0u;
                const int channel = status & 0x0fu;
                const std::uint8_t d1 = bytes.at(pos++);
                const std::uint8_t d2 = (type == 0xc0 || type == 0xd0) ? 0 : bytes.at(pos++);
                const double sec = (static_cast<double>(tick) * static_cast<double>(out.usPerQuarter)) /
                                   (static_cast<double>(out.ppqn) * 1000000.0);
                if (type == 0x90 && d2 > 0) {
                    active.push_back(ParsedMidiNote{channel, d1, d2, sec, sec});
                } else if (type == 0x80 || (type == 0x90 && d2 == 0)) {
                    const auto it = std::find_if(active.begin(), active.end(), [&](const ParsedMidiNote& n) {
                        return n.channel == channel && n.note == d1;
                    });
                    if (it != active.end()) {
                        it->offsetSec = sec;
                        out.notes.push_back(*it);
                        active.erase(it);
                    }
                }
            }
        }
        REQUIRE(pos == end);
    }
    REQUIRE(pos == bytes.size());
    return out;
}

const cc::TabNote* noteById(const cc::TabDocument& tab, int id)
{
    for (const auto& n : tab.notes())
        if (n.id == id)
            return &n;
    return nullptr;
}
} // namespace

TEST_CASE("Techniques validate tokens, mark edited, preserve inference and undo cleanly")
{
    auto first = plucked(0.2, 1, 5);
    first.alternatives.push_back({2, 10, 0.38});
    cc::TabDocument tab(6, {first, plucked(0.8, 2, 7)});

    CHECK_FALSE(tab.notes()[0].edited());
    CHECK_FALSE(tab.notes()[0].inserted);
    CHECK(tab.notes()[0].technique.empty());

    const std::vector<std::string> tokens{"h", "p", "/", "\\", "b", "~", "PM", "x", ""};
    for (const auto& token : tokens) {
        tab.setTechnique(1, token);
        CHECK(tab.notes()[0].technique == token);
        CHECK(tab.notes()[0].edited() == !token.empty());
        CHECK(tab.notes()[0].original.stringNumber == 1);
        CHECK(tab.notes()[0].original.fret == 5);
        CHECK(tab.notes()[0].alternatives.size() == 1);
    }

    // Setting the same technique is a no-op and preserves redo.
    CHECK(tab.setTechnique(1, "b"));
    tab.undo();
    CHECK(tab.canRedo());
    CHECK_FALSE(tab.setTechnique(1, ""));
    CHECK(tab.canRedo());

    // Invalid tokens and note IDs throw without disturbing redo or note state.
    for (const char* bad : {"pm", "H", "X", "xx", "bend", " h", "PM ", "x "})
        CHECK_THROWS_AS(tab.setTechnique(1, bad), std::invalid_argument);
    CHECK_THROWS_AS(tab.setTechnique(0, "h"), std::invalid_argument);
    CHECK_THROWS_AS(tab.setTechnique(99, "h"), std::invalid_argument);
    CHECK(tab.canRedo());

    CHECK_FALSE(tab.redo().timelineChanged);
    CHECK(tab.notes()[0].technique == "b");
    CHECK(tab.notes()[0].edited());

    // Removing and undoing retains technique and rejects edits while removed.
    tab.remove(1);
    CHECK_THROWS_AS(tab.setTechnique(1, "~"), std::invalid_argument);
    CHECK_FALSE(tab.undo().timelineChanged);
    REQUIRE(tab.notes()[0].position);
    CHECK(tab.notes()[0].technique == "b");

    // Undoing technique restores unedited state.
    CHECK_FALSE(tab.undo().timelineChanged);
    CHECK(tab.notes()[0].technique.empty());
    CHECK_FALSE(tab.notes()[0].edited());
}

TEST_CASE("Inserting notes works in empty takes, validates bounds, avoids overlaps and groups chords")
{
    // Empty take with timeline (zero transcribed notes): clicking empty space works.
    cc::TabDocument emptyTimeline(6, {}, kRate, 4000);
    CHECK(emptyTimeline.notes().empty());
    CHECK(emptyTimeline.ascii().empty());

    const int firstId = emptyTimeline.insert(1.0, 1.4, {3, 5});
    CHECK(firstId == 1);
    REQUIRE(emptyTimeline.notes().size() == 1);
    CHECK(emptyTimeline.notes()[0].inserted);
    CHECK(emptyTimeline.notes()[0].edited());
    CHECK(emptyTimeline.notes()[0].chord == 1);
    CHECK(emptyTimeline.notes()[0].original.stringNumber == 0);
    CHECK(emptyTimeline.notes()[0].original.confidence == 0.0);
    CHECK(emptyTimeline.notes()[0].alternatives.empty());
    CHECK(emptyTimeline.notes()[0].velocity > 0.0);
    CHECK(emptyTimeline.notes()[0].position == cc::TabPosition{3, 5});

    // Different string within chord onset tolerance joins the same chord naturally.
    const int chordMateId = emptyTimeline.insert(1.03, 1.5, {2, 5});
    CHECK(chordMateId == 2);
    REQUIRE(emptyTimeline.notes().size() == 2);
    CHECK(noteById(emptyTimeline, firstId)->chord == noteById(emptyTimeline, chordMateId)->chord);

    // Same string within chord onset tolerance is rejected cleanly.
    CHECK_THROWS_AS(emptyTimeline.insert(1.04, 1.3, {3, 7}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(0.96, 1.3, {3, 7}), std::invalid_argument);

    // Invalid timings and positions are rejected without changing state.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    CHECK_THROWS_AS(emptyTimeline.insert(nan, 1.0, {1, 0}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(0.5, inf, {1, 0}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(-0.1, 0.5, {1, 0}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(0.5, 0.5, {1, 0}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(0.6, 0.4, {1, 0}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(4.0, 4.2, {1, 0}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(3.8, 4.5, {1, 0}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(0.2, 0.4, {0, 0}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(0.2, 0.4, {7, 0}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(0.2, 0.4, {1, -1}), std::invalid_argument);
    CHECK_THROWS_AS(emptyTimeline.insert(0.2, 0.4, {1, 25}), std::invalid_argument);
    CHECK(emptyTimeline.notes().size() == 2);

    // Inserting later on the same string trims the earlier ringing note to avoid overlap.
    const int restrikeId = emptyTimeline.insert(1.2, 1.6, {3, 7});
    CHECK(restrikeId == 3);
    CHECK(noteById(emptyTimeline, firstId)->offsetSec == Approx(1.2));
    CHECK(noteById(emptyTimeline, chordMateId)->offsetSec == Approx(1.5)); // other string untouched
    CHECK(noteById(emptyTimeline, restrikeId)->chord > noteById(emptyTimeline, firstId)->chord);

    // Inserting earlier on the same string clamps the new note's offset to avoid overlap.
    const int leadInId = emptyTimeline.insert(0.7, 1.3, {3, 3});
    CHECK(leadInId == 4);
    CHECK(noteById(emptyTimeline, leadInId)->offsetSec == Approx(1.0));
    CHECK(emptyTimeline.notes().front().id == leadInId);

    // Undo restores clamped/trimmed notes, chord indices and nextNoteId cleanly.
    CHECK_FALSE(emptyTimeline.undo().timelineChanged); // undo leadIn
    CHECK(emptyTimeline.notes().size() == 3);
    CHECK_FALSE(emptyTimeline.undo().timelineChanged); // undo restrike
    CHECK(noteById(emptyTimeline, firstId)->offsetSec == Approx(1.4));
    CHECK_FALSE(emptyTimeline.undo().timelineChanged); // undo chordMate
    CHECK_FALSE(emptyTimeline.undo().timelineChanged); // undo first
    CHECK(emptyTimeline.notes().empty());
    CHECK_FALSE(emptyTimeline.canUndo());

    // Redo reproduces identical IDs and timing.
    while (emptyTimeline.canRedo())
        CHECK_FALSE(emptyTimeline.redo().timelineChanged);
    CHECK(ids(emptyTimeline) == std::vector<int>{leadInId, firstId, chordMateId, restrikeId});
    CHECK(noteById(emptyTimeline, firstId)->offsetSec == Approx(1.2));
    CHECK(noteById(emptyTimeline, leadInId)->offsetSec == Approx(1.0));

    // Also works without a timeline and on a removed note's slot.
    cc::TabDocument noTimeline(6, {});
    const int n1 = noTimeline.insert(0.5, 0.9, {1, 12});
    CHECK(n1 == 1);
    noTimeline.remove(n1);
    const int n2 = noTimeline.insert(0.5, 0.9, {1, 14});
    CHECK(n2 == 2);
    CHECK(noteById(noTimeline, n2)->position == cc::TabPosition{1, 14});
    noTimeline.undo();
    noTimeline.undo();
    REQUIRE(noteById(noTimeline, n1)->position);
    CHECK(noteById(noTimeline, n1)->position == cc::TabPosition{1, 12});
    CHECK(noteById(noTimeline, n1)->chord == 1);
}

TEST_CASE("Inserted notes and techniques interoperate with timeline edits, clipboard and undo/redo")
{
    auto tab = timeline();
    const auto originalAscii = tab.ascii();

    const int insertedId = tab.insert(0.52, 0.85, {2, 3}); // joins note 1's chord at 0.5
    CHECK(insertedId == 5);
    CHECK(noteById(tab, insertedId)->chord == noteById(tab, 1)->chord);
    tab.setTechnique(insertedId, "h");
    tab.setTechnique(1, "PM");

    // Copy range [0, 1) containing inferred note 1 ("PM") and inserted note 5 ("h"), then paste at 2.0.
    tab.copy(0.0, 1.0);
    auto pasteResult = tab.paste(2.0, 2500);
    CHECK(pasteResult.timelineChanged);
    CHECK(tab.durationSeconds() == 5.0);
    REQUIRE(tab.notes().size() == 7);

    // Pasted copies get fresh IDs while preserving technique, inserted flag, edited(), and original inference.
    const auto* pastedInferred = noteById(tab, 6);
    const auto* pastedInserted = noteById(tab, 7);
    REQUIRE(pastedInferred != nullptr);
    REQUIRE(pastedInserted != nullptr);
    CHECK(pastedInferred->onsetSec == Approx(2.5));
    CHECK(pastedInferred->technique == "PM");
    CHECK_FALSE(pastedInferred->inserted);
    CHECK(pastedInferred->edited());
    CHECK(pastedInferred->original.stringNumber == 1);
    CHECK(pastedInferred->original.fret == 0);
    CHECK(pastedInserted->onsetSec == Approx(2.52));
    CHECK(pastedInserted->technique == "h");
    CHECK(pastedInserted->inserted);
    CHECK(pastedInserted->edited());

    // Edit and setTechnique on a pasted inserted note, then cut a range.
    tab.edit(7, {2, 5});
    tab.setTechnique(7, "~");
    const auto finalAscii = tab.ascii(120, 4);

    // Walk all the way back to the untouched take, then redo all the way forward.
    CHECK_FALSE(tab.undo().timelineChanged); // setTechnique(7, "~")
    CHECK_FALSE(tab.undo().timelineChanged); // edit(7, {2, 5})
    CHECK(tab.undo().timelineChanged);       // paste
    CHECK(tab.durationSeconds() == 4.0);
    CHECK_FALSE(tab.undo().timelineChanged); // setTechnique(1, "PM")
    CHECK_FALSE(tab.undo().timelineChanged); // setTechnique(5, "h")
    CHECK_FALSE(tab.undo().timelineChanged); // insert(5)
    CHECK(tab.ascii() == originalAscii);
    CHECK(std::none_of(tab.notes().begin(), tab.notes().end(), [](const auto& n) { return n.edited(); }));
    CHECK_FALSE(tab.canUndo());

    while (tab.canRedo())
        tab.redo();
    CHECK(tab.ascii(120, 4) == finalAscii);
    REQUIRE(noteById(tab, 7) != nullptr);
    CHECK(noteById(tab, 7)->position == cc::TabPosition{2, 5});
    CHECK(noteById(tab, 7)->technique == "~");
    CHECK(noteById(tab, 7)->inserted);
}

TEST_CASE("ASCII renders all techniques and supports optional BPM and bar controls")
{
    std::vector<cc::TranscribedNote> notes{
        plucked(0.2, 1, 5),
        plucked(0.6, 1, 7),
        plucked(1.0, 2, 12),
        plucked(1.4, 3, 9),
        plucked(2.2, 1, 14),
        plucked(2.6, 2, 10),
        plucked(3.0, 6, 0),
    };
    cc::TabDocument tab(6, std::move(notes));
    tab.setTechnique(1, "h");
    tab.setTechnique(2, "p");
    tab.setTechnique(3, "/");
    tab.setTechnique(4, "\\");
    tab.setTechnique(5, "b");
    tab.setTechnique(6, "~");
    tab.setTechnique(7, "PM");

    const auto plain = tab.ascii();
    CHECK(plain.find("5h-") != std::string::npos);
    CHECK(plain.find("7p-") != std::string::npos);
    CHECK(plain.find("12/-") != std::string::npos);
    CHECK(plain.find("9\\-") != std::string::npos);
    CHECK(plain.find("14b-") != std::string::npos);
    CHECK(plain.find("10~-") != std::string::npos);
    CHECK(plain.find("0PM-") != std::string::npos);

    // Every string row in a system has identical length.
    const auto checkAlignedRows = [](const std::string& text, int expectedStrings) {
        std::size_t lineStart = 0;
        std::vector<std::size_t> rowLengths;
        while (lineStart < text.size()) {
            const std::size_t nl = text.find('\n', lineStart);
            const std::string line = text.substr(lineStart, nl - lineStart);
            lineStart = nl + 1;
            if (line.size() >= 2 && line[1] == '|')
                rowLengths.push_back(line.size());
        }
        REQUIRE(rowLengths.size() >= static_cast<std::size_t>(expectedStrings));
        for (std::size_t i = 0; i < rowLengths.size(); i += static_cast<std::size_t>(expectedStrings))
            for (int s = 1; s < expectedStrings; ++s)
                CHECK(rowLengths[i + static_cast<std::size_t>(s)] == rowLengths[i]);
    };
    checkAlignedRows(plain, 6);

    // Barred ASCII at 120 BPM 4/4 (bar = 2.0s -> 2 bars) vs 120 BPM 3/4 (bar = 1.5s -> 3 bars).
    const auto barred44 = tab.ascii(120);
    CHECK(barred44 == tab.ascii(120, 4));
    CHECK(barred44.starts_with("120 BPM | 4/4\n\n"));
    CHECK(barred44.find("14b-") != std::string::npos);
    CHECK(barred44.find("0PM-") != std::string::npos);
    checkAlignedRows(barred44, 6);

    const auto barCountInFirstRow = [](const std::string& text) {
        const std::size_t pos = text.find("1|");
        REQUIRE(pos != std::string::npos);
        const std::string row = text.substr(pos, text.find('\n', pos) - pos);
        return std::count(row.begin(), row.end(), '|');
    };
    CHECK(barCountInFirstRow(barred44) == 3); // 2 bars

    const auto barred34 = tab.ascii(120, 3);
    CHECK(barred34.starts_with("120 BPM | 3/4\n\n"));
    CHECK(barCountInFirstRow(barred34) == 4); // 3 bars
    checkAlignedRows(barred34, 6);

    const auto barred60 = tab.ascii(60, 4); // bar = 4.0s -> all notes in 1 bar
    CHECK(barred60.starts_with("60 BPM | 4/4\n\n"));
    CHECK(barCountInFirstRow(barred60) == 2); // 1 bar

    // Empty intermediate bars are rendered explicitly so bar boundaries stay accurate.
    cc::TabDocument sparse(6, {plucked(0.5, 1, 0), plucked(4.5, 1, 5)});
    const auto sparseBarred = sparse.ascii(120, 4); // bar 0, empty bar 1, bar 2
    CHECK(barCountInFirstRow(sparseBarred) == 4);
    checkAlignedRows(sparseBarred, 6);

    // 7-string insert + technique + barred ASCII.
    cc::TabDocument seven(7, {});
    const int lowB = seven.insert(0.25, 0.75, {7, 12});
    seven.setTechnique(lowB, "PM");
    const auto sevenAscii = seven.ascii(120, 4);
    CHECK(sevenAscii.find("7|-12PM-|") != std::string::npos);
    checkAlignedRows(sevenAscii, 7);

    // Validation bounds (30..300 BPM, 2..12 beats per bar), including on empty takes.
    cc::TabDocument empty(6, {});
    CHECK(empty.ascii(30, 2).empty());
    CHECK(empty.ascii(300, 12).empty());
    CHECK_THROWS_AS(empty.ascii(29, 4), std::invalid_argument);
    CHECK_THROWS_AS(empty.ascii(301, 4), std::invalid_argument);
    CHECK_THROWS_AS(empty.ascii(120, 1), std::invalid_argument);
    CHECK_THROWS_AS(empty.ascii(120, 13), std::invalid_argument);
}

TEST_CASE("MIDI export writes tempo and time signature metadata while preserving absolute timing")
{
    const auto guitar = cc::makeDefaultGuitarProfile(cc::Tuning{});
    cc::TabDocument tab(6, {plucked(0.25, 1, 0), plucked(1.5, 2, 5)}, kRate, 4000);
    tab.insert(0.75, 1.25, {3, 7});

    // Existing 1-arg overload remains compatible.
    const auto legacy = parseMidi(tab.midi(guitar));
    CHECK(legacy.trackCount == 7);
    CHECK(legacy.ppqn == 960);
    CHECK(legacy.hasTempo);
    CHECK(legacy.usPerQuarter == 500000u);
    CHECK(legacy.notes.size() == 3);

    // Tempo + time signature metadata and absolute timing invariance across BPMs and meters.
    for (const auto& [bpm, beats] : std::vector<std::pair<int, int>>{
             {30, 2}, {73, 3}, {120, 4}, {175, 7}, {300, 12}}) {
        const auto parsed = parseMidi(tab.midi(guitar, bpm, beats));
        CHECK(parsed.trackCount == 7);
        CHECK(parsed.ppqn == 960);
        CHECK(parsed.hasTempo);
        CHECK(parsed.usPerQuarter == static_cast<unsigned>(std::llround(60000000.0 / bpm)));
        CHECK(parsed.hasTimeSignature);
        CHECK(parsed.tsNum == beats);
        CHECK(parsed.tsDenomPow == 2); // quarter-note beat denominator (2^2 = 4)

        REQUIRE(parsed.notes.size() == 3);
        CHECK(parsed.notes[0].channel == 0);
        CHECK(parsed.notes[0].note == 64);
        CHECK(parsed.notes[0].onsetSec == Approx(0.25).margin(0.001));
        CHECK(parsed.notes[0].offsetSec == Approx(0.45).margin(0.001));

        CHECK(parsed.notes[1].channel == 1);
        CHECK(parsed.notes[1].note == 64);
        CHECK(parsed.notes[1].onsetSec == Approx(1.5).margin(0.001));
        CHECK(parsed.notes[1].offsetSec == Approx(1.7).margin(0.001));

        CHECK(parsed.notes[2].channel == 2);
        CHECK(parsed.notes[2].note == 62); // G3 (55) + 7
        CHECK(parsed.notes[2].velocity >= 80); // inserted note is audible
        CHECK(parsed.notes[2].onsetSec == Approx(0.75).margin(0.001));
        CHECK(parsed.notes[2].offsetSec == Approx(1.25).margin(0.001));
    }

    // Default beatsPerBar = 4 works with 2-arg call.
    CHECK(tab.midi(guitar, 96) == tab.midi(guitar, 96, 4));

    // 7-string MIDI with custom BPM/meter and inserted notes.
    const auto sevenStr = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("b-standard-7"));
    cc::TabDocument sevenTab(7, {}, kRate, 4000);
    sevenTab.insert(0.5, 1.0, {7, 0});
    const auto sevenMidi = parseMidi(sevenTab.midi(sevenStr, 90, 6));
    CHECK(sevenMidi.trackCount == 8);
    CHECK(sevenMidi.hasTempo);
    CHECK(sevenMidi.hasTimeSignature);
    CHECK(sevenMidi.tsNum == 6);
    CHECK(sevenMidi.tsDenomPow == 2);
    REQUIRE(sevenMidi.notes.size() == 1);
    CHECK(sevenMidi.notes[0].channel == 6);
    CHECK(sevenMidi.notes[0].note == 35); // B1 open 7th string
    CHECK(sevenMidi.notes[0].onsetSec == Approx(0.5).margin(0.001));
    CHECK(sevenMidi.notes[0].offsetSec == Approx(1.0).margin(0.001));

    // Validation bounds (30..300 BPM, 2..12 beats per bar) and tuning checks.
    CHECK_THROWS_AS(tab.midi(guitar, 29, 4), std::invalid_argument);
    CHECK_THROWS_AS(tab.midi(guitar, 301, 4), std::invalid_argument);
    CHECK_THROWS_AS(tab.midi(guitar, 120, 1), std::invalid_argument);
    CHECK_THROWS_AS(tab.midi(guitar, 120, 13), std::invalid_argument);
    CHECK_THROWS_AS(tab.midi(sevenStr, 120, 4), std::invalid_argument);
}

TEST_CASE("TabDocument::restore rebuilds a single-clip take with evidence, edits, IDs, chords and future edits")
{
    cc::TabNote editedInferred;
    editedInferred.id = 3;
    editedInferred.chord = 99; // stale chord index must be rebuilt
    editedInferred.onsetSec = 0.50;
    editedInferred.offsetSec = 0.80;
    editedInferred.velocity = 0.72;
    editedInferred.original = {1, 0, 0.61};
    editedInferred.alternatives = {{2, 5, 0.34}, {3, 9, 0.05}};
    editedInferred.position = cc::TabPosition{2, 5};
    editedInferred.technique = "h";
    editedInferred.inserted = false;

    cc::TabNote chordMateInserted;
    chordMateInserted.id = 12;
    chordMateInserted.chord = 0;
    chordMateInserted.onsetSec = 0.52;
    chordMateInserted.offsetSec = 0.85;
    chordMateInserted.velocity = 0.80;
    chordMateInserted.original = {};
    chordMateInserted.position = cc::TabPosition{3, 7};
    chordMateInserted.technique = "PM";
    chordMateInserted.inserted = true;

    cc::TabNote uneditedInferred;
    uneditedInferred.id = 7;
    uneditedInferred.chord = 0;
    uneditedInferred.onsetSec = 1.50;
    uneditedInferred.offsetSec = 4.004; // open-ended note ringing past take end
    uneditedInferred.velocity = 0.65;
    uneditedInferred.original = {4, 2, 0.93};
    uneditedInferred.position = cc::TabPosition{4, 2};
    uneditedInferred.inserted = false;

    // Pass unsorted notes to verify canonical onset ordering and chord rebuilding.
    auto restored = cc::TabDocument::restore(
        6, {uneditedInferred, chordMateInserted, editedInferred}, kRate, 4000, 6000);

    CHECK(restored.hasTimeline());
    CHECK(restored.sampleRate() == Approx(kRate));
    CHECK(restored.sourceSampleCount() == 4000);
    CHECK(restored.sampleCount() == 4000);
    CHECK(restored.maxSampleCount() == 6000);
    CHECK(restored.durationSeconds() == Approx(4.0));
    CHECK(sources(restored) == Sources{{0, 4000}});
    CHECK(restored.splits().empty());
    CHECK_FALSE(restored.hasClipboard());
    CHECK_FALSE(restored.canUndo());
    CHECK_FALSE(restored.canRedo());

    REQUIRE(restored.notes().size() == 3);
    CHECK(ids(restored) == std::vector<int>{3, 12, 7});

    const auto& n0 = restored.notes()[0];
    CHECK(n0.id == 3);
    CHECK(n0.chord == 1);
    CHECK(n0.onsetSec == Approx(0.50));
    CHECK(n0.offsetSec == Approx(0.80));
    CHECK(n0.velocity == Approx(0.72));
    CHECK(n0.original.stringNumber == 1);
    CHECK(n0.original.fret == 0);
    CHECK(n0.original.confidence == Approx(0.61));
    REQUIRE(n0.alternatives.size() == 2);
    CHECK(n0.alternatives[0].stringNumber == 2);
    CHECK(n0.alternatives[0].fret == 5);
    CHECK(n0.alternatives[0].confidence == Approx(0.34));
    CHECK(n0.position == cc::TabPosition{2, 5});
    CHECK(n0.technique == "h");
    CHECK_FALSE(n0.inserted);
    CHECK(n0.edited());

    const auto& n1 = restored.notes()[1];
    CHECK(n1.id == 12);
    CHECK(n1.chord == 1); // grouped with note 3 within chordOnsetToleranceSec
    CHECK(n1.inserted);
    CHECK(n1.edited());
    CHECK(n1.technique == "PM");
    CHECK(n1.original.stringNumber == 0);
    CHECK(n1.original.confidence == 0.0);
    CHECK(n1.alternatives.empty());

    const auto& n2 = restored.notes()[2];
    CHECK(n2.id == 7);
    CHECK(n2.chord == 2);
    CHECK_FALSE(n2.inserted);
    CHECK_FALSE(n2.edited());
    CHECK(n2.offsetSec == Approx(4.004));

    // Future inserts advance past the highest restored ID (12 -> 13) and undo cleanly.
    const int nextId = restored.insert(2.5, 2.9, {1, 12});
    CHECK(nextId == 13);
    CHECK(restored.canUndo());
    CHECK_FALSE(restored.canRedo());
    CHECK(noteById(restored, 13)->chord == 3);

    // Future edits, techniques, clipboard paste up to capacity, and exports all work.
    restored.edit(7, {5, 7});
    CHECK(noteById(restored, 7)->edited());
    CHECK(noteById(restored, 7)->original.stringNumber == 4);
    restored.copy(0.0, 2.0);
    CHECK(restored.paste(4.0).timelineChanged);
    CHECK(restored.sampleCount() == 6000);
    CHECK_THROWS_AS(restored.paste(0.0), std::invalid_argument); // exceeds 6000 cap
    CHECK_FALSE(restored.ascii(120, 4).empty());
    CHECK_FALSE(restored.midi(cc::makeDefaultGuitarProfile(cc::Tuning{}), 120, 4).empty());

    // Undo walks back cleanly to the restored baseline and stops there.
    while (restored.canUndo())
        restored.undo();
    CHECK(restored.sampleCount() == 4000);
    CHECK(ids(restored) == std::vector<int>{3, 12, 7});
    CHECK_FALSE(noteById(restored, 7)->edited());

    // Timeline-spliced takes can place two non-simultaneous notes on the same string
    // within chord tolerance; restore rebuilds them into separate chords cleanly.
    cc::TabNote spliceA = uneditedInferred;
    spliceA.id = 1;
    spliceA.onsetSec = 0.98;
    spliceA.offsetSec = 1.00;
    cc::TabNote spliceB = uneditedInferred;
    spliceB.id = 2;
    spliceB.onsetSec = 1.01;
    spliceB.offsetSec = 1.25;
    auto spliced = cc::TabDocument::restore(6, {spliceA, spliceB}, kRate, 4000, 4000);
    REQUIRE(spliced.notes().size() == 2);
    CHECK(spliced.notes()[0].chord == 1);
    CHECK(spliced.notes()[1].chord == 2);

    // Restoring an empty note list and a 7-string take with default capacity (0) works.
    auto emptyRestored = cc::TabDocument::restore(7, {}, kRate, 2000, 0);
    CHECK(emptyRestored.notes().empty());
    CHECK(emptyRestored.maxSampleCount() >= 2000);
    CHECK(emptyRestored.insert(0.5, 0.9, {7, 24}) == 1);
}

TEST_CASE("TabDocument::restore rejects malformed values and collisions")
{
    const auto validNote = [](int id, double onset, int str = 1, int fret = 0) {
        cc::TabNote n;
        n.id = id;
        n.onsetSec = onset;
        n.offsetSec = onset + 0.2;
        n.velocity = 0.7;
        n.original = {str, fret, 0.8};
        n.position = cc::TabPosition{str, fret};
        return n;
    };

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // Document-level parameters.
    CHECK_THROWS_AS(cc::TabDocument::restore(5, {}, kRate, 1000, 1000), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(8, {}, kRate, 1000, 1000), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {}, 0.0, 1000, 1000), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {}, -1000.0, 1000, 1000), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {}, nan, 1000, 1000), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {}, inf, 1000, 1000), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {}, 500000.0, 1000, 1000), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {}, kRate, 0, 1000), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {}, kRate, 2000, 1000), std::invalid_argument);

    // Invalid and colliding IDs.
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {validNote(0, 0.5)}, kRate, 4000, 4000), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {validNote(-2, 0.5)}, kRate, 4000, 4000), std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {validNote(std::numeric_limits<int>::max(), 0.5)}, kRate, 4000, 4000),
                    std::invalid_argument);
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {validNote(4, 0.5, 1, 0), validNote(4, 1.5, 2, 0)}, kRate, 4000, 4000),
                    std::invalid_argument);

    // Removed note (empty optional position) and out-of-range positions.
    {
        auto removed = validNote(1, 0.5);
        removed.position.reset();
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {removed}, kRate, 4000, 4000), std::invalid_argument);
    }
    for (const auto& badPos : {cc::TabPosition{0, 0}, {7, 0}, {1, -1}, {1, 25}}) {
        auto n = validNote(1, 0.5);
        n.position = badPos;
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {n}, kRate, 4000, 4000), std::invalid_argument);
    }

    // Invalid timing and velocity.
    for (const auto& [onset, offset] : std::vector<std::pair<double, double>>{
             {-0.1, 0.5}, {0.5, 0.5}, {0.6, 0.4}, {4.0, 4.2}, {5.0, 5.2}, {nan, 0.5}, {0.5, inf}}) {
        auto n = validNote(1, 0.5);
        n.onsetSec = onset;
        n.offsetSec = offset;
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {n}, kRate, 4000, 4000), std::invalid_argument);
    }
    for (const double badVel : {-0.01, 1.01, nan, inf}) {
        auto n = validNote(1, 0.5);
        n.velocity = badVel;
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {n}, kRate, 4000, 4000), std::invalid_argument);
    }

    // Invalid technique.
    {
        auto n = validNote(1, 0.5);
        n.technique = "pm";
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {n}, kRate, 4000, 4000), std::invalid_argument);
    }

    // Invalid original evidence / alternatives on inferred notes.
    {
        auto badOrig = validNote(1, 0.5);
        badOrig.original = {0, 0, 0.5};
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {badOrig}, kRate, 4000, 4000), std::invalid_argument);
        badOrig.original = {1, 25, 0.5};
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {badOrig}, kRate, 4000, 4000), std::invalid_argument);
        badOrig.original = {1, 0, 1.5};
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {badOrig}, kRate, 4000, 4000), std::invalid_argument);
        badOrig.original = {1, 0, nan};
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {badOrig}, kRate, 4000, 4000), std::invalid_argument);

        auto badAlt = validNote(1, 0.5);
        badAlt.alternatives = {{7, 0, 0.2}};
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {badAlt}, kRate, 4000, 4000), std::invalid_argument);
        badAlt.alternatives = {{2, 5, -0.1}};
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {badAlt}, kRate, 4000, 4000), std::invalid_argument);
    }

    // Invalid inserted note carrying inference evidence or alternatives.
    {
        auto badIns = validNote(1, 0.5);
        badIns.inserted = true;
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {badIns}, kRate, 4000, 4000), std::invalid_argument);
        badIns.original = {};
        badIns.alternatives = {{2, 5, 0.2}};
        CHECK_THROWS_AS(cc::TabDocument::restore(6, {badIns}, kRate, 4000, 4000), std::invalid_argument);
    }

    // Same-string simultaneous onset collision.
    CHECK_THROWS_AS(
        cc::TabDocument::restore(6, {validNote(1, 0.5, 2, 3), validNote(2, 0.5, 2, 5)}, kRate, 4000, 4000),
        std::invalid_argument);
}

TEST_CASE("Dead note 'x' preserves fret for undo, renders bare x in ASCII and omits pitched MIDI")
{
    const auto guitar = cc::makeDefaultGuitarProfile(cc::Tuning{});

    auto n1 = plucked(0.25, 1, 14);
    n1.alternatives.push_back({2, 19, 0.31});
    auto n2 = plucked(0.27, 2, 12); // same chord as n1
    auto n3 = plucked(1.00, 1, 5);  // same string as n1, later
    auto n4 = plucked(1.80, 6, 0);
    cc::TabDocument tab(6, {n1, n2, n3, n4}, kRate, 4000);

    // Edit n1's fret first, then mark it dead ('x') so we verify edited fret survives undo/clear.
    tab.edit(1, {1, 17});
    tab.setTechnique(2, "b");
    tab.setTechnique(1, "x");
    tab.setTechnique(4, "x");

    REQUIRE(noteById(tab, 1)->position == cc::TabPosition{1, 17});
    CHECK(noteById(tab, 1)->original.stringNumber == 1);
    CHECK(noteById(tab, 1)->original.fret == 14);
    CHECK(noteById(tab, 1)->alternatives.size() == 1);
    CHECK(noteById(tab, 1)->technique == "x");
    CHECK(noteById(tab, 1)->edited());

    // ASCII (event-based and barred) renders bare 'x' without the underlying fret and keeps rows aligned.
    const auto checkAlignedRows = [](const std::string& text, int expectedStrings) {
        std::size_t lineStart = 0;
        std::vector<std::size_t> rowLengths;
        while (lineStart < text.size()) {
            const std::size_t nl = text.find('\n', lineStart);
            const std::string line = text.substr(lineStart, nl - lineStart);
            lineStart = nl + 1;
            if (line.size() >= 2 && line[1] == '|')
                rowLengths.push_back(line.size());
        }
        REQUIRE(rowLengths.size() >= static_cast<std::size_t>(expectedStrings));
        for (std::size_t i = 0; i < rowLengths.size(); i += static_cast<std::size_t>(expectedStrings))
            for (int s = 1; s < expectedStrings; ++s)
                CHECK(rowLengths[i + static_cast<std::size_t>(s)] == rowLengths[i]);
    };

    const auto plain = tab.ascii();
    CHECK(plain.find("1|-x---5--") != std::string::npos); // aligned with "12b-" (width 4)
    CHECK(plain.find("2|-12b-") != std::string::npos);
    CHECK(plain.find("6|--------x--|") != std::string::npos);
    CHECK(plain.find("17x") == std::string::npos);
    CHECK(plain.find("0x") == std::string::npos);
    checkAlignedRows(plain, 6);

    const auto barred = tab.ascii(120, 4);
    CHECK(barred.find("1|-x---5--") != std::string::npos);
    CHECK(barred.find("6|--------x--|") != std::string::npos);
    CHECK(barred.find("17x") == std::string::npos);
    CHECK(barred.find("0x") == std::string::npos);
    checkAlignedRows(barred, 6);

    // Both MIDI exports omit dead notes (1 and 4) while keeping pitched notes (2 and 3) exact.
    for (const auto& bytes : {tab.midi(guitar), tab.midi(guitar, 96, 3)}) {
        const auto parsed = parseMidi(bytes);
        REQUIRE(parsed.notes.size() == 2);
        CHECK(parsed.notes[0].channel == 0);
        CHECK(parsed.notes[0].note == 64 + 5); // string 1 fret 5 (note 3)
        CHECK(parsed.notes[0].onsetSec == Approx(1.00).margin(0.001));
        CHECK(parsed.notes[0].offsetSec == Approx(1.20).margin(0.001));
        CHECK(parsed.notes[1].channel == 1);
        CHECK(parsed.notes[1].note == 59 + 12); // string 2 fret 12 (note 2)
        CHECK(parsed.notes[1].onsetSec == Approx(0.27).margin(0.001));
        CHECK(parsed.notes[1].offsetSec == Approx(0.47).margin(0.001));
    }

    // Undo and clearing 'x' both restore the underlying fret in state, ASCII, and MIDI.
    tab.setTechnique(4, "");
    CHECK(noteById(tab, 4)->position == cc::TabPosition{6, 0});
    CHECK_FALSE(noteById(tab, 4)->edited());
    CHECK(parseMidi(tab.midi(guitar)).notes.size() == 3);
    CHECK(parseMidi(tab.midi(guitar, 120, 4)).notes.size() == 3);

    tab.undo(); // back to n4 = "x"
    tab.undo(); // back to n4 = ""
    tab.undo(); // back to n1 = "" with edited fret 17 intact
    REQUIRE(noteById(tab, 1)->position == cc::TabPosition{1, 17});
    CHECK(noteById(tab, 1)->technique.empty());
    CHECK(tab.ascii().find("1|-17--") != std::string::npos);
    CHECK(parseMidi(tab.midi(guitar)).notes.size() == 4);
    CHECK(parseMidi(tab.midi(guitar, 120, 4)).notes.size() == 4);

    // A dead note on the same string damps an overlapping pitched note without emitting a pitched MIDI note.
    auto ringing = plucked(0.50, 1, 7);
    ringing.note.offsetSec = 1.20;
    cc::TabDocument damped(6, {ringing, plucked(0.80, 1, 9)}, kRate, 4000);
    damped.setTechnique(2, "x");
    for (const auto& bytes : {damped.midi(guitar), damped.midi(guitar, 110, 4)}) {
        const auto parsed = parseMidi(bytes);
        REQUIRE(parsed.notes.size() == 1);
        CHECK(parsed.notes[0].channel == 0);
        CHECK(parsed.notes[0].note == 64 + 7);
        CHECK(parsed.notes[0].onsetSec == Approx(0.50).margin(0.001));
        CHECK(parsed.notes[0].offsetSec == Approx(0.80).margin(0.001));
    }

    // A take with only dead notes (including 7-string) exports valid empty-note MIDI and bare-x ASCII.
    const auto sevenStr = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("b-standard-7"));
    cc::TabDocument onlyDead(7, {}, kRate, 2000);
    const int d7 = onlyDead.insert(0.4, 0.7, {7, 12});
    onlyDead.setTechnique(d7, "x");
    CHECK(onlyDead.ascii().find("7|-x--|") != std::string::npos);
    CHECK(onlyDead.ascii(120, 4).find("7|-x--|") != std::string::npos);
    CHECK(parseMidi(onlyDead.midi(sevenStr)).notes.empty());
    CHECK(parseMidi(onlyDead.midi(sevenStr, 120, 4)).notes.empty());

    // TabDocument::restore accepts 'x', rejects 'X', and timeline copy/paste preserves 'x'.
    cc::TabNote savedDead;
    savedDead.id = 5;
    savedDead.onsetSec = 0.5;
    savedDead.offsetSec = 0.8;
    savedDead.velocity = 0.7;
    savedDead.original = {3, 9, 0.85};
    savedDead.position = cc::TabPosition{3, 9};
    savedDead.technique = "x";
    auto restored = cc::TabDocument::restore(6, {savedDead}, kRate, 4000, 6000);
    REQUIRE(restored.notes().size() == 1);
    CHECK(restored.notes()[0].technique == "x");
    CHECK(restored.notes()[0].position == cc::TabPosition{3, 9});
    CHECK(restored.ascii().find("3|-x--|") != std::string::npos);
    CHECK(parseMidi(restored.midi(guitar)).notes.empty());
    CHECK(parseMidi(restored.midi(guitar, 120, 4)).notes.empty());

    restored.copy(0.0, 1.0);
    REQUIRE(restored.paste(2.0).timelineChanged);
    REQUIRE(restored.notes().size() == 2);
    CHECK(restored.notes()[1].technique == "x");
    CHECK(restored.notes()[1].position == cc::TabPosition{3, 9});
    CHECK(parseMidi(restored.midi(guitar)).notes.empty());

    savedDead.technique = "X";
    CHECK_THROWS_AS(cc::TabDocument::restore(6, {savedDead}, kRate, 4000, 6000), std::invalid_argument);
}

TEST_CASE("setDuration validates bounds, respects timeline and next same-string onset, and shares undo history")
{
    const auto guitar = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // Timeline take (4.0s): notes at 0.5 (str 1), 1.5 (str 2), 2.5 (str 1), 3.5 (str 1).
    cc::TabDocument tab(
        6,
        {plucked(0.5, 1, 0), plucked(1.5, 2, 5), plucked(2.5, 1, 7), plucked(3.5, 1, 12)},
        kRate,
        4000);

    // Basic lengthen and shorten, verified in both MIDI exports.
    CHECK(tab.setDuration(1, 0.75)); // 0.5 -> 1.25
    CHECK(noteById(tab, 1)->onsetSec == Approx(0.5));
    CHECK(noteById(tab, 1)->offsetSec == Approx(1.25));
    CHECK(noteById(tab, 1)->chord == 1);
    CHECK_FALSE(tab.canRedo());

    // Extending past another string's onset (str 2 at 1.5s) is allowed, but clamps to next same-string onset (2.5s).
    tab.setDuration(1, 5.0);
    CHECK(noteById(tab, 1)->offsetSec == Approx(2.5));

    // Extending the last note past the timeline end (4.0s) clamps to timeline durationSeconds().
    tab.setDuration(4, 2.0);
    CHECK(noteById(tab, 4)->offsetSec == Approx(4.0));

    for (const auto& bytes : {tab.midi(guitar), tab.midi(guitar, 90, 3)}) {
        const auto parsed = parseMidi(bytes);
        REQUIRE(parsed.notes.size() == 4);
        CHECK(parsed.notes[0].onsetSec == Approx(0.5).margin(0.001));
        CHECK(parsed.notes[0].offsetSec == Approx(2.5).margin(0.001));
        CHECK(parsed.notes[2].onsetSec == Approx(3.5).margin(0.001));
        CHECK(parsed.notes[2].offsetSec == Approx(4.0).margin(0.001));
    }

    // No-op calls (clamped to current offset or matching current duration) preserve redo and add no history.
    tab.undo(); // note 4 back to 3.7
    CHECK(tab.canRedo());
    CHECK_FALSE(tab.setDuration(1, 2.0)); // already 0.5..2.5
    CHECK(tab.canRedo());
    CHECK_FALSE(tab.setDuration(1, 10.0)); // clamps to 2.5, already 2.5
    CHECK(tab.canRedo());

    // Invalid IDs, non-finite, zero, negative, and subnormal underflow throw without disturbing redo.
    CHECK_THROWS_AS(tab.setDuration(0, 0.5), std::invalid_argument);
    CHECK_THROWS_AS(tab.setDuration(-1, 0.5), std::invalid_argument);
    CHECK_THROWS_AS(tab.setDuration(99, 0.5), std::invalid_argument);
    CHECK_THROWS_AS(tab.setDuration(1, nan), std::invalid_argument);
    CHECK_THROWS_AS(tab.setDuration(1, inf), std::invalid_argument);
    CHECK_THROWS_AS(tab.setDuration(1, -inf), std::invalid_argument);
    CHECK_THROWS_AS(tab.setDuration(1, 0.0), std::invalid_argument);
    CHECK_THROWS_AS(tab.setDuration(1, -0.0), std::invalid_argument);
    CHECK_THROWS_AS(tab.setDuration(1, -0.5), std::invalid_argument);
    CHECK_THROWS_AS(tab.setDuration(1, 1e-300), std::invalid_argument);
    CHECK(tab.canRedo());
    CHECK(noteById(tab, 1)->offsetSec == Approx(2.5));

    // Redo restores note 4's clamped duration.
    CHECK_FALSE(tab.redo().timelineChanged);
    CHECK(noteById(tab, 4)->offsetSec == Approx(4.0));

    // Removed notes are rejected for setDuration, and do not clamp earlier notes on the same string.
    tab.remove(3); // remove str 1 note at 2.5
    CHECK_THROWS_AS(tab.setDuration(3, 0.5), std::invalid_argument);
    tab.setDuration(1, 5.0); // now clamps to note 4 at 3.5 (ignoring removed note 3)
    CHECK(noteById(tab, 1)->offsetSec == Approx(3.5));

    // Dead note ('x') on the same string still bounds earlier same-string notes, and its own duration can be edited.
    tab.setTechnique(4, "x");
    tab.setDuration(4, 0.25);
    CHECK(noteById(tab, 4)->offsetSec == Approx(3.75));
    tab.setDuration(1, 5.0); // still clamps to note 4 at 3.5 -> no-op
    CHECK(noteById(tab, 1)->offsetSec == Approx(3.5));

    // Interop with insert (which trims an earlier edited note), edit, technique, and timeline edits.
    const int insertedId = tab.insert(1.0, 1.4, {1, 3}); // trims note 1 from 3.5 -> 1.0
    CHECK(noteById(tab, 1)->offsetSec == Approx(1.0));
    tab.setDuration(insertedId, 0.8); // 1.0 -> 1.8
    CHECK(noteById(tab, insertedId)->offsetSec == Approx(1.8));

    tab.copy(0.0, 2.0);
    CHECK(tab.paste(4.0).timelineChanged);
    const auto* pastedInserted = noteById(tab, 7); // note 1 -> 6, inserted 5 -> 7, note 2 -> 8
    REQUIRE(pastedInserted != nullptr);
    CHECK(pastedInserted->onsetSec == Approx(5.0));
    CHECK(pastedInserted->offsetSec == Approx(5.8));
    tab.setDuration(7, 0.4); // 5.0 -> 5.4
    CHECK(noteById(tab, 7)->offsetSec == Approx(5.4));

    const auto finalMidi = tab.midi(guitar, 120, 4);

    // Undo all the way back to initial baseline.
    while (tab.canUndo())
        tab.undo();
    CHECK(tab.durationSeconds() == Approx(4.0));
    CHECK(ids(tab) == std::vector<int>{1, 2, 3, 4});
    CHECK(noteById(tab, 1)->offsetSec == Approx(0.7));
    CHECK(noteById(tab, 2)->offsetSec == Approx(1.7));
    CHECK(noteById(tab, 3)->offsetSec == Approx(2.7));
    CHECK(noteById(tab, 4)->offsetSec == Approx(3.7));
    CHECK(std::none_of(tab.notes().begin(), tab.notes().end(), [](const auto& n) { return n.edited(); }));

    // Redo all the way forward reproduces identical offsets and MIDI.
    while (tab.canRedo())
        tab.redo();
    CHECK(noteById(tab, 1)->offsetSec == Approx(1.0));
    CHECK(noteById(tab, 5)->offsetSec == Approx(1.8));
    CHECK(noteById(tab, 7)->offsetSec == Approx(5.4));
    CHECK(tab.midi(guitar, 120, 4) == finalMidi);

    // Without a timeline: next same-string onset still clamps, last note has no timeline cap, overflow rejected.
    cc::TabDocument noTimeline(6, {plucked(0.5, 1, 0), plucked(1.2, 1, 2)});
    noTimeline.setDuration(1, 5.0);
    CHECK(noTimeline.notes()[0].offsetSec == Approx(1.2));
    noTimeline.setDuration(2, 10.0);
    CHECK(noTimeline.notes()[1].offsetSec == Approx(11.2));
    noTimeline.undo();
    CHECK(noTimeline.notes()[1].offsetSec == Approx(1.4));
    noTimeline.discardRedo();
    CHECK_FALSE(noTimeline.canRedo());

    cc::TranscribedNote huge = plucked(1.0, 1, 0);
    huge.note.onsetSec = 1e308;
    huge.note.offsetSec = 1.1e308;
    cc::TabDocument hugeTab(6, {huge});
    CHECK_THROWS_AS(hugeTab.setDuration(1, 1e308), std::invalid_argument);

    // Open-ended restored note (offsetSec > durationSeconds()) clamps cleanly to timeline end and undoes cleanly.
    cc::TabNote openEnded;
    openEnded.id = 1;
    openEnded.onsetSec = 3.5;
    openEnded.offsetSec = 4.004;
    openEnded.velocity = 0.7;
    openEnded.original = {1, 0, 0.9};
    openEnded.position = cc::TabPosition{1, 0};
    auto restored = cc::TabDocument::restore(6, {openEnded}, kRate, 4000, 4000);
    restored.setDuration(1, 2.0);
    CHECK(restored.notes()[0].offsetSec == Approx(4.0));
    restored.undo();
    CHECK(restored.notes()[0].offsetSec == Approx(4.004));

    // A note whose onset is already at timeline end cannot receive any positive duration within the timeline.
    cc::TabDocument atEnd(6, {plucked(4.0, 1, 0)}, kRate, 4000);
    CHECK_THROWS_AS(atEnd.setDuration(1, 0.5), std::invalid_argument);

    // Floating-point near-equal duration (0.1 + 0.2 vs literal 0.3) is a no-op and preserves redo.
    cc::TranscribedNote fp = plucked(0.1, 1, 0);
    fp.note.offsetSec = 0.3;
    cc::TabDocument fpTab(6, {fp});
    CHECK(fpTab.setDuration(1, 0.5));
    fpTab.undo();
    CHECK(fpTab.canRedo());
    CHECK_FALSE(fpTab.setDuration(1, 0.2));
    CHECK(fpTab.canRedo());
}

TEST_CASE("A detected bend labels its starting fret and survives undo", "[tab][technique]")
{
    auto bent = plucked(0.1, 1, 15);
    bent.note.bendSemitones = 2;
    bent.finger = 3;
    cc::TabDocument tab(6, {bent}, kRate, 1000, 0, {"/"});
    REQUIRE(tab.notes().size() == 1);
    CHECK(tab.notes()[0].technique == "b");
    CHECK(tab.notes()[0].finger == 3);
    CHECK(tab.notes()[0].bendSemitones == 2);
    CHECK(tab.ascii().find("15b") != std::string::npos);
    CHECK_FALSE(tab.canUndo());
    REQUIRE(tab.setTechnique(1, ""));
    CHECK(tab.ascii().find("15b") == std::string::npos);
    tab.undo();
    CHECK(tab.notes()[0].technique == "b");
}
