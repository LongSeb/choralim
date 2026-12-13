// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/score_pdf.hpp>
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace choralim::core;

void attack(PrintedScore& score, int chord, int str, int fret, double time, double duration,
            std::string technique = {})
{
    TabNote note;
    note.id = static_cast<int>(score.notes.size()) + 1;
    note.chord = chord;
    note.onsetSec = time;
    note.offsetSec = time + duration;
    note.position = TabPosition{str, fret};
    note.technique = std::move(technique);
    score.notes.push_back(std::move(note));
}

std::string render(const PrintedScore& score)
{
    const auto bytes = score.pdf();
    return {bytes.begin(), bytes.end()};
}

void checkValidPdf(const std::string& pdf)
{
    CHECK(pdf.starts_with("%PDF-1.4"));
    CHECK(pdf.ends_with("%%EOF\n"));
    const auto xref = std::stoul(pdf.substr(pdf.rfind("startxref\n") + 10));
    REQUIRE(pdf.substr(xref, 5) == "xref\n");
    auto row = pdf.find("0000000000 65535 f", xref) + 20;
    for (int i = 1; pdf.at(row) != 't'; ++i, row += 20) {
        const auto offset = std::stoul(pdf.substr(row, 10));
        CHECK(pdf.find(std::to_string(i) + " 0 obj", offset) == offset);
    }
}

struct PdfLabel {
    int page = 0;
    int font = 0;
    double size = 0.0;
    double x = 0.0;
    double y = 0.0; // PDF coordinate (origin bottom-left)
    std::string text;
};

struct Box {
    double left = 0.0;
    double right = 0.0;
    double bottom = 0.0;
    double top = 0.0;
};

Box labelBox(const PdfLabel& lbl)
{
    double width = 0.0;
    bool hasDescender = false;
    for (const char c : lbl.text) {
        if (c == '/' || c == '\\')
            width += 0.30 * lbl.size;
        else if (c == 'M')
            width += 0.84 * lbl.size;
        else if (c == 'P')
            width += 0.67 * lbl.size;
        else if (c == 'h' || c == 'p' || c == 'b' || c == '~')
            width += 0.62 * lbl.size;
        else if ((c >= '0' && c <= '9') || c == '(' || c == ')')
            width += 0.56 * lbl.size;
        else
            width += 0.60 * lbl.size;
        if (c == 'p' || c == 'g' || c == 'j' || c == 'q' || c == 'y')
            hasDescender = true;
    }
    return {
        lbl.x,
        lbl.x + width,
        lbl.y - (hasDescender ? 0.21 * lbl.size : 0.0),
        lbl.y + 0.72 * lbl.size,
    };
}

bool boxesOverlap(const Box& a, const Box& b)
{
    return a.left < b.right && b.left < a.right && a.bottom < b.top && b.bottom < a.top;
}

std::vector<PdfLabel> parseLabels(const std::string& pdf)
{
    std::vector<PdfLabel> out;
    std::istringstream in(pdf);
    std::string line;
    int page = 0;
    while (std::getline(in, line)) {
        if (line == "stream") {
            ++page;
            continue;
        }
        if (!line.starts_with("BT /F"))
            continue;
        std::istringstream ls(line);
        std::string bt, fontTok, tf, td;
        PdfLabel lbl;
        lbl.page = page;
        if (!(ls >> bt >> fontTok >> lbl.size >> tf >> lbl.x >> lbl.y >> td))
            continue;
        if (tf != "Tf" || td != "Td" || fontTok.size() < 3)
            continue;
        lbl.font = std::stoi(fontTok.substr(2));
        const auto open = line.find('(', static_cast<std::size_t>(ls.tellg()));
        if (open == std::string::npos)
            continue;
        std::string decoded;
        for (std::size_t i = open + 1; i < line.size(); ++i) {
            if (line[i] == '\\' && i + 1 < line.size()) {
                decoded += line[++i];
            } else if (line[i] == ')') {
                break;
            } else {
                decoded += line[i];
            }
        }
        lbl.text = std::move(decoded);
        out.push_back(std::move(lbl));
    }
    return out;
}

std::size_t countOccurrences(const std::string& haystack, const std::string& needle)
{
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

void checkNoLabelOverlaps(const std::string& pdf)
{
    const auto labels = parseLabels(pdf);
    REQUIRE(!labels.empty());
    for (std::size_t i = 0; i < labels.size(); ++i) {
        if (labels[i].text.empty())
            continue;
        const auto bi = labelBox(labels[i]);
        for (std::size_t j = i + 1; j < labels.size(); ++j) {
            if (labels[i].page != labels[j].page || labels[j].text.empty())
                continue;
            const auto bj = labelBox(labels[j]);
            CHECK_FALSE(boxesOverlap(bi, bj));
        }
    }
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

TEST_CASE("PDF renders all guitar technique tokens cleanly with and without staff", "[pdf][technique]")
{
    PrintedScore score;
    score.openMidi = {64, 59, 55, 50, 45, 40};
    score.title = "Technique Study";
    score.artist = "Choralim";
    score.bpm = 120;
    score.beatsPerBar = 4;

    attack(score, 1, 3, 5, 0.00, 0.25, "h");
    attack(score, 2, 3, 7, 0.25, 0.25, "p");
    attack(score, 3, 3, 5, 0.50, 0.25, "/");
    attack(score, 4, 3, 9, 0.75, 0.25, "\\");
    attack(score, 5, 2, 10, 1.00, 0.25, "b");
    attack(score, 6, 2, 12, 1.25, 0.25, "~");
    attack(score, 7, 6, 0, 1.50, 0.25, "PM");
    attack(score, 8, 5, 3, 1.75, 0.25, "");
    // Unknown token is ignored cleanly; removed note never leaks into the PDF.
    attack(score, 9, 4, 2, 2.00, 0.25, "unknown");
    attack(score, 10, 1, 21, 2.25, 0.25, "b");
    score.notes.back().position.reset();

    for (const bool showStaff : {true, false}) {
        score.showStaff = showStaff;
        const auto pdf = render(score);
        checkValidPdf(pdf);
        CHECK(pdf.find("(h) Tj") != std::string::npos);
        CHECK(pdf.find("(p) Tj") != std::string::npos);
        CHECK(pdf.find("(/) Tj") != std::string::npos);
        CHECK(pdf.find("(\\\\) Tj") != std::string::npos);
        CHECK(pdf.find("(b) Tj") != std::string::npos);
        CHECK(pdf.find("(~) Tj") != std::string::npos);
        CHECK(pdf.find("(PM) Tj") != std::string::npos);
        CHECK(pdf.find("(unknown) Tj") == std::string::npos);
        CHECK(pdf.find("(21) Tj") == std::string::npos);
        checkNoLabelOverlaps(pdf);
    }

    score.showStaff = true;
    const auto withStaff = render(score);
    score.showStaff = false;
    const auto tabOnly = render(score);
    CHECK(tabOnly.size() < withStaff.size());
}

TEST_CASE("PDF prevents overlap and adapts spacing for dense techniques, chords, ties and palm-mute runs", "[pdf][technique]")
{
    SECTION("Dense sixteenth-note bar with double-digit frets and inline techniques")
    {
        PrintedScore unmarked;
        unmarked.openMidi = {64, 59, 55, 50, 45, 40};
        unmarked.bpm = 120;
        unmarked.beatsPerBar = 4;

        PrintedScore annotated = unmarked;
        const std::vector<std::string> tokens = {"h", "p", "/", "\\", "b", "~"};
        // 3 bars of 10 dense sixteenth-note attacks so inline techniques force wider spacing/wrapping.
        for (int bar = 0; bar < 3; ++bar) {
            for (int n = 0; n < 10; ++n) {
                const double t = bar * 2.0 + n * 0.125;
                const int fret = 10 + (n % 5) * 2;
                attack(unmarked, bar * 16 + n + 1, 2, fret, t, 0.125);
                attack(annotated, bar * 16 + n + 1, 2, fret, t, 0.125,
                       tokens[static_cast<std::size_t>(n) % tokens.size()]);
            }
        }

        for (const bool showStaff : {true, false}) {
            unmarked.showStaff = showStaff;
            annotated.showStaff = showStaff;
            const auto unmarkedPdf = render(unmarked);
            const auto annotatedPdf = render(annotated);
            checkValidPdf(annotatedPdf);
            checkNoLabelOverlaps(annotatedPdf);

            // Verify every inline technique sits strictly between its own fret and the next fret.
            const auto labels = parseLabels(annotatedPdf);
            std::vector<PdfLabel> techLabels;
            for (const auto& lbl : labels) {
                if (std::abs(lbl.size - 5.6) < 0.05 && lbl.font == 2)
                    techLabels.push_back(lbl);
            }
            REQUIRE(techLabels.size() == 30);
            for (const auto& tech : techLabels) {
                const auto tb = labelBox(tech);
                double nearestNextFretLeft = 1e9;
                for (const auto& other : labels) {
                    if (other.page != tech.page || std::abs(other.size - 7.8) >= 0.05 || other.font != 2)
                        continue;
                    if (std::abs(other.y - tech.y) > 2.0)
                        continue;
                    if (other.x > tech.x)
                        nearestNextFretLeft = std::min(nearestNextFretLeft, other.x);
                }
                if (nearestNextFretLeft < 1e8)
                    CHECK(nearestNextFretLeft - tb.right >= 2.0);
            }
            CHECK(annotatedPdf.size() > unmarkedPdf.size());
        }
    }

    SECTION("Stacked adjacent-string chord techniques and tied sustain do not overlap or duplicate")
    {
        PrintedScore score;
        score.openMidi = {64, 59, 55, 50, 45, 40};
        score.bpm = 120;
        score.beatsPerBar = 4;

        // Adjacent strings with tall/descender marks on double-digit frets.
        attack(score, 1, 1, 12, 0.0, 0.5, "p");
        attack(score, 1, 2, 14, 0.0, 0.5, "h");
        // Sustained bent note crossing a barline (creates tied continuation "(15)").
        attack(score, 2, 3, 15, 1.5, 1.0, "b");

        for (const bool showStaff : {true, false}) {
            score.showStaff = showStaff;
            const auto pdf = render(score);
            checkValidPdf(pdf);
            checkNoLabelOverlaps(pdf);
            CHECK(countOccurrences(pdf, "(p) Tj") == 1);
            CHECK(countOccurrences(pdf, "(h) Tj") == 1);
            // Bend is rendered once on the attack, never duplicated on the tied continuation.
            CHECK(countOccurrences(pdf, "(b) Tj") == 1);
            CHECK(pdf.find("(\\(15\\)) Tj") != std::string::npos);
        }
    }

    SECTION("Palm-mute runs coalesce, adapt vertical lane and clear chord symbols on 6 and 7 strings")
    {
        for (const std::vector<int>& tuning : {std::vector<int>{64, 59, 55, 50, 45, 40},
                                               std::vector<int>{64, 59, 55, 50, 45, 40, 33}}) {
            PrintedScore plain;
            plain.openMidi = tuning;
            plain.bpm = 120;
            plain.beatsPerBar = 4;

            // Beat 1: C major triad (triggers chord symbol "C" above TAB when showStaff == false).
            attack(plain, 1, 5, 3, 0.00, 0.25);
            attack(plain, 1, 4, 2, 0.00, 0.25);
            attack(plain, 1, 3, 0, 0.00, 0.25);
            // Beat 1.5 & Beat 2: consecutive power-chord attacks.
            attack(plain, 2, 6, 0, 0.25, 0.25);
            attack(plain, 2, 5, 2, 0.25, 0.25);
            attack(plain, 3, 6, 0, 0.50, 0.25);
            attack(plain, 3, 5, 2, 0.50, 0.25);
            // Beat 2.5: unmarked note breaking the PM run.
            attack(plain, 4, 1, 12, 0.75, 0.25);
            // Beat 3: isolated palm-muted note on top string (high fret 17).
            attack(plain, 5, 1, 17, 1.00, 0.25);

            PrintedScore muted = plain;
            muted.notes[0].technique = "PM";
            muted.notes[1].technique = "PM";
            muted.notes[2].technique = "PM";
            muted.notes[3].technique = "PM";
            muted.notes[4].technique = "PM";
            muted.notes[5].technique = "PM";
            muted.notes[6].technique = "PM";
            muted.notes[8].technique = "PM";

            for (const bool showStaff : {true, false}) {
                plain.showStaff = showStaff;
                muted.showStaff = showStaff;
                const auto plainPdf = render(plain);
                const auto mutedPdf = render(muted);
                checkValidPdf(mutedPdf);
                checkNoLabelOverlaps(mutedPdf);

                // First three consecutive PM events coalesce into one PM---- bracket; isolated event gets its own PM.
                CHECK(countOccurrences(mutedPdf, "(PM) Tj") == 2);
                CHECK(mutedPdf.find("[2 2] 0 d") != std::string::npos);

                // Verify vertical adaptation: top-string fret shifts down by 10pt in PDF Y (smaller Y) when PM lane is added.
                const auto plainLabels = parseLabels(plainPdf);
                const auto mutedLabels = parseLabels(mutedPdf);
                const auto findText = [](const std::vector<PdfLabel>& list, const std::string& text, double size) {
                    return std::find_if(list.begin(), list.end(), [&](const PdfLabel& l) {
                        return l.text == text && std::abs(l.size - size) < 0.05;
                    });
                };
                const auto plainFret = findText(plainLabels, "17", 7.8);
                const auto mutedFret = findText(mutedLabels, "17", 7.8);
                const auto pmMark = findText(mutedLabels, "PM", 6.0);
                REQUIRE(plainFret != plainLabels.end());
                REQUIRE(mutedFret != mutedLabels.end());
                REQUIRE(pmMark != mutedLabels.end());
                CHECK(std::abs((plainFret->y - mutedFret->y) - 10.0) < 0.01);
                // PM sits strictly above String 1 fret numeral (higher PDF Y).
                CHECK(labelBox(*pmMark).bottom > labelBox(*mutedFret).top + 3.0);
                if (!showStaff) {
                    // Use the measure chord symbol (below the page-1 chord diagram header).
                    const auto chordMark = std::find_if(mutedLabels.begin(), mutedLabels.end(),
                        [](const PdfLabel& l) {
                            return l.text == "C" && std::abs(l.size - 9.0) < 0.05 && l.y < 700.0;
                        });
                    REQUIRE(chordMark != mutedLabels.end());
                    CHECK(labelBox(*chordMark).bottom > labelBox(*pmMark).top + 5.0);
                }
            }
        }
    }
}

TEST_CASE("PDF preserves unmarked output and supports BPM and meter controls with techniques", "[pdf][technique]")
{
    PrintedScore baseline;
    baseline.openMidi = {64, 59, 55, 50, 45, 40};
    baseline.title = "Unmarked Regression";
    attack(baseline, 1, 5, 3, 0.0, 0.5);
    attack(baseline, 1, 4, 2, 0.0, 0.5);
    attack(baseline, 1, 3, 0, 0.0, 0.5);
    attack(baseline, 2, 1, 12, 0.5, 0.75);

    PrintedScore explicitEmpty = baseline;
    for (auto& note : explicitEmpty.notes)
        note.technique = "";
    // A removed note with a technique must not change unmarked PDF output.
    attack(explicitEmpty, 3, 2, 7, 1.5, 0.25, "PM");
    explicitEmpty.notes.back().position.reset();

    for (const bool showStaff : {true, false}) {
        baseline.showStaff = showStaff;
        explicitEmpty.showStaff = showStaff;
        const auto a = render(baseline);
        const auto b = render(explicitEmpty);
        CHECK(a == b);
        CHECK(a.find("(PM) Tj") == std::string::npos);
        CHECK(a.find("[2 2] 0 d") == std::string::npos);
    }

    // BPM boundary controls and 3/4 vs 4/4 meter with techniques.
    PrintedScore meterScore;
    meterScore.openMidi = {64, 59, 55, 50, 45, 40};
    attack(meterScore, 1, 3, 5, 0.0, 0.5, "h");
    attack(meterScore, 2, 3, 7, 0.5, 0.5, "~");
    attack(meterScore, 3, 6, 0, 1.0, 0.5, "PM");

    meterScore.bpm = PrintedScore::minBpm;
    meterScore.beatsPerBar = 3;
    const auto slowWaltz = render(meterScore);
    checkValidPdf(slowWaltz);
    CHECK(slowWaltz.find("(= 20) Tj") != std::string::npos);
    CHECK(slowWaltz.find("(h) Tj") != std::string::npos);
    CHECK(slowWaltz.find("(PM) Tj") != std::string::npos);
    checkNoLabelOverlaps(slowWaltz);

    meterScore.bpm = PrintedScore::maxBpm;
    meterScore.beatsPerBar = 4;
    meterScore.showStaff = false;
    const auto fastCommon = render(meterScore);
    checkValidPdf(fastCommon);
    CHECK(fastCommon.find("(= 400) Tj") != std::string::npos);
    CHECK(fastCommon.find("(~) Tj") != std::string::npos);
    CHECK(fastCommon.find("(PM) Tj") != std::string::npos);
    checkNoLabelOverlaps(fastCommon);

    meterScore.bpm = PrintedScore::minBpm - 1;
    CHECK_THROWS_AS(meterScore.pdf(), std::invalid_argument);
    meterScore.bpm = PrintedScore::maxBpm + 1;
    CHECK_THROWS_AS(meterScore.pdf(), std::invalid_argument);
    meterScore.bpm = 120;
    meterScore.beatsPerBar = 2;
    CHECK_THROWS_AS(meterScore.pdf(), std::invalid_argument);
    meterScore.beatsPerBar = 5;
    CHECK_THROWS_AS(meterScore.pdf(), std::invalid_argument);
}
