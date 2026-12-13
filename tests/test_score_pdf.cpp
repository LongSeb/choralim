// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/score_pdf.hpp>
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <cmath>
#include <map>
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

struct PdfLine {
    int page = 0;
    double width = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
    double x2 = 0.0;
    double y2 = 0.0;
    bool whiteMask = false;
};

struct PdfCurve {
    int page = 0;
    double width = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
    double x2 = 0.0;
    double y2 = 0.0;
    int segments = 0;
};

struct PdfGlyphUse {
    int page = 0;
    int objectId = 0;
    double scale = 0.0;
    double x = 0.0;
    double y = 0.0;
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
        else if (c == 'h' || c == 'p' || c == 'b' || c == '~' || c == 'x')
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

std::vector<PdfLine> parseLines(const std::string& pdf)
{
    std::vector<PdfLine> out;
    std::istringstream in(pdf);
    std::string line;
    int page = 0;
    while (std::getline(in, line)) {
        if (line == "stream") {
            ++page;
            continue;
        }
        std::string work = line;
        bool white = false;
        if (work.starts_with("q 1 G ")) {
            white = true;
            work = work.substr(6);
        }
        std::istringstream ls(work);
        double w = 0.0, x1 = 0.0, y1 = 0.0, x2 = 0.0, y2 = 0.0;
        std::string wTok, mTok, lTok, sTok;
        if ((ls >> w >> wTok >> x1 >> y1 >> mTok >> x2 >> y2 >> lTok >> sTok) &&
            wTok == "w" && mTok == "m" && lTok == "l" && sTok == "S") {
            out.push_back({page, w, x1, y1, x2, y2, white});
        }
    }
    return out;
}

std::vector<PdfCurve> parseCurves(const std::string& pdf)
{
    std::vector<PdfCurve> out;
    std::istringstream in(pdf);
    std::string line;
    int page = 0;
    while (std::getline(in, line)) {
        if (line == "stream") {
            ++page;
            continue;
        }
        std::string work = line;
        if (work.starts_with("q "))
            work = work.substr(2);
        std::istringstream ls(work);
        double w = 0.0, x1 = 0.0, y1 = 0.0;
        std::string wTok, mTok;
        if (!(ls >> w >> wTok >> x1 >> y1 >> mTok) || wTok != "w" || mTok != "m")
            continue;
        double lastX = x1;
        double lastY = y1;
        int segs = 0;
        while (true) {
            double c1x = 0.0, c1y = 0.0, c2x = 0.0, c2y = 0.0, ex = 0.0, ey = 0.0;
            std::string cTok;
            const auto pos = ls.tellg();
            if ((ls >> c1x >> c1y >> c2x >> c2y >> ex >> ey >> cTok) && cTok == "c") {
                lastX = ex;
                lastY = ey;
                ++segs;
            } else {
                ls.clear();
                ls.seekg(pos);
                break;
            }
        }
        std::string endTok;
        if (segs > 0 && (ls >> endTok) && endTok == "S")
            out.push_back({page, w, x1, y1, lastX, lastY, segs});
    }
    return out;
}

// Map glyph name prefix (from Bravura paths in music_paths.inc) to PDF Form XObject IDs.
std::map<std::string, int> parseGlyphObjectIds(const std::string& pdf)
{
    static const std::vector<std::pair<std::string, std::string>> signatures = {
        {"whole",   "216 125 m 83 125 0 70 0 2 c"},
        {"half",    "97 -125 m 262 -125 295 9 295 42 c"},
        {"black",   "97 -125 m 186 -125 295 -43 295 42 c"},
        {"flag8",   "238 -790 m 238 -790 264 -695 264 -617 c"},
        {"flag16",  "272 -796 m 276 -791 279 -734 279 -686 c"},
        {"natural", "141 181 m 139 181 138 180 137 180 c"},
        {"sharp",   "237 118 m 244 121 249 129 249 135 c"},
        {"rest1",   "282 -109 m 282 -17 l"},
        {"rest2",   "282 24 m 282 116 l"},
        {"rest4",   "78 -38 m 94 -58 108 -77 121 -98 c"},
        {"rest8",   "134 107 m 134 144 104 174 67 174 c"},
        {"rest16",  "208 111 m 208 149 178 179 140 179 c"},
        {"dot",     "100 0 m 100 28 78 50 50 50 c"},
    };
    std::map<std::string, int> ids;
    std::istringstream in(pdf);
    std::string line;
    int currentObj = 0;
    bool inStream = false;
    while (std::getline(in, line)) {
        if (line.ends_with(" 0 obj")) {
            currentObj = std::stoi(line.substr(0, line.find(' ')));
            inStream = false;
            continue;
        }
        if (line == "stream") {
            inStream = true;
            continue;
        }
        if (line == "endstream") {
            inStream = false;
            continue;
        }
        if (inStream && currentObj > 0) {
            for (const auto& [name, sig] : signatures) {
                if (line.find(sig) != std::string::npos)
                    ids[name] = currentObj;
            }
        }
    }
    return ids;
}

std::vector<PdfGlyphUse> parseGlyphUses(const std::string& pdf)
{
    std::vector<PdfGlyphUse> out;
    std::istringstream in(pdf);
    std::string line;
    int page = 0;
    while (std::getline(in, line)) {
        if (line == "stream") {
            ++page;
            continue;
        }
        if (!line.starts_with("q "))
            continue;
        std::istringstream ls(line);
        std::string q, cm, gTok, doTok, Q;
        double s1 = 0.0, z1 = 0.0, z2 = 0.0, s2 = 0.0, x = 0.0, y = 0.0;
        if ((ls >> q >> s1 >> z1 >> z2 >> s2 >> x >> y >> cm >> gTok >> doTok >> Q) &&
            q == "q" && cm == "cm" && doTok == "Do" && Q == "Q" && gTok.starts_with("/G")) {
            out.push_back({page, std::stoi(gTok.substr(2)), s1, x, y});
        }
    }
    return out;
}

std::size_t countGlyph(const std::string& pdf, const std::string& glyphName)
{
    const auto ids = parseGlyphObjectIds(pdf);
    const auto it = ids.find(glyphName);
    if (it == ids.end())
        return 0;
    const auto uses = parseGlyphUses(pdf);
    std::size_t count = 0;
    for (const auto& u : uses) {
        if (u.objectId == it->second)
            ++count;
    }
    return count;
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

TEST_CASE("PDF can retain the take's first downbeat through opening rests", "[pdf][rhythm]")
{
    PrintedScore score;
    score.openMidi = {64, 59, 55, 50, 45, 40};
    score.bpm = 120;
    attack(score, 1, 2, 5, 2.5, 0.5);
    for (const bool staff : {true, false}) {
        score.showStaff = staff;
        score.keepLeadIn = false;
        CHECK(render(score).find("(2) Tj") == std::string::npos);
        score.keepLeadIn = true;
        CHECK(render(score).find("(2) Tj") != std::string::npos);
        CHECK(score.notes.front().onsetSec == 2.5);
    }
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
    attack(score, 5, 3, 5, 1.00, 0.25, "");
    attack(score, 6, 2, 10, 1.25, 0.25, "b");
    attack(score, 7, 2, 12, 1.50, 0.25, "~");
    attack(score, 8, 6, 0, 1.75, 0.25, "PM");
    attack(score, 9, 5, 3, 2.00, 0.25, "");
    // Unknown token is ignored cleanly; removed note never leaks into the PDF.
    attack(score, 10, 4, 2, 2.25, 0.25, "unknown");
    attack(score, 11, 1, 21, 2.50, 0.25, "b");
    score.notes.back().position.reset();

    for (const bool showStaff : {true, false}) {
        score.showStaff = showStaff;
        const auto pdf = render(score);
        checkValidPdf(pdf);
        CHECK(pdf.find("(h) Tj") != std::string::npos);
        CHECK(pdf.find("(p) Tj") != std::string::npos);
        CHECK(pdf.find("(b) Tj") != std::string::npos);
        CHECK(pdf.find("(PM) Tj") != std::string::npos);
        CHECK(pdf.find("(unknown) Tj") == std::string::npos);
        CHECK(pdf.find("(21) Tj") == std::string::npos);

        // Slurs for h/p (0.70 w), ascending/descending vector slide strokes (0.90 w),
        // bend arrow + vibrato multi-segment Bezier wave (0.72 w).
        const auto lines = parseLines(pdf);
        const auto curves = parseCurves(pdf);
        int ascendingSlides = 0;
        int descendingSlides = 0;
        for (const auto& ln : lines) {
            if (!ln.whiteMask && std::abs(ln.width - 0.90) < 0.02 && ln.x2 > ln.x1 + 2.0) {
                if (ln.y2 > ln.y1 + 2.0)
                    ++ascendingSlides;
                else if (ln.y2 < ln.y1 - 2.0)
                    ++descendingSlides;
            }
        }
        CHECK(ascendingSlides == 1);
        CHECK(descendingSlides == 1);

        int slurs = 0;
        int vibratoWaves = 0;
        for (const auto& cv : curves) {
            if (std::abs(cv.width - 0.70) < 0.02 && cv.segments == 1)
                ++slurs;
            if (std::abs(cv.width - 0.72) < 0.02 && cv.segments >= 4)
                ++vibratoWaves;
        }
        CHECK(slurs >= (showStaff ? 4 : 2)); // TAB slurs (+ staff slurs when showStaff)
        CHECK(vibratoWaves == 1);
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
        // 3 bars of 10 dense sixteenth-note attacks so techniques force wider spacing/wrapping.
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

            // h (2/bar), p (2/bar), b (1/bar) => 5 text technique labels per bar * 3 bars = 15 labels.
            // / (2/bar), \ (2/bar) => 12 vector slide strokes; ~ (1/bar) => 3 vector vibrato waves.
            const auto labels = parseLabels(annotatedPdf);
            std::vector<PdfLabel> techLabels;
            for (const auto& lbl : labels) {
                if (std::abs(lbl.size - 5.2) < 0.05 && lbl.font == 2)
                    techLabels.push_back(lbl);
            }
            REQUIRE(techLabels.size() == 15);
            for (const auto& tech : techLabels) {
                const auto tb = labelBox(tech);
                double nearestNextFretLeft = 1e9;
                for (const auto& other : labels) {
                    if (other.page != tech.page || std::abs(other.size - 7.8) >= 0.05 || other.font != 2)
                        continue;
                    if (std::abs(other.y - tech.y) > 2.5)
                        continue;
                    if (other.x > tech.x)
                        nearestNextFretLeft = std::min(nearestNextFretLeft, other.x);
                }
                if (nearestNextFretLeft < 1e8)
                    CHECK(nearestNextFretLeft - tb.right >= 1.5);
            }

            const auto lines = parseLines(annotatedPdf);
            int slideStrokes = 0;
            for (const auto& ln : lines) {
                if (!ln.whiteMask && std::abs(ln.width - 0.90) < 0.02)
                    ++slideStrokes;
            }
            CHECK(slideStrokes == 12);

            const auto curves = parseCurves(annotatedPdf);
            int vibCount = 0;
            for (const auto& cv : curves) {
                if (std::abs(cv.width - 0.72) < 0.02 && cv.segments >= 4)
                    ++vibCount;
            }
            CHECK(vibCount == 3);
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
    CHECK(fastCommon.find("(PM) Tj") != std::string::npos);
    const auto fastCurves = parseCurves(fastCommon);
    CHECK(std::any_of(fastCurves.begin(), fastCurves.end(), [](const PdfCurve& cv) {
        return std::abs(cv.width - 0.72) < 0.02 && cv.segments >= 4;
    }));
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

TEST_CASE("PDF engraves sustained whole, half, dotted, syncopated notes, sensible rests and beat beaming", "[pdf][rhythm]")
{
    SECTION("Standard sustained values and tabs-only rhythm distinctions")
    {
        PrintedScore score;
        score.openMidi = {64, 59, 55, 50, 45, 40};
        score.bpm = 120; // 1 beat = 0.5s, 1 bar (4/4) = 2.0s
        score.beatsPerBar = 4;

        // Bar 1: whole note (2.0s)
        attack(score, 1, 5, 3, 0.00, 2.00);
        // Bar 2: dotted half (1.5s) + quarter (0.5s)
        attack(score, 2, 4, 2, 2.00, 1.50);
        attack(score, 3, 3, 0, 3.50, 0.50);
        // Bar 3: two half notes (1.0s + 1.0s), first with slight human early release (0.88s -> snaps to half)
        attack(score, 4, 2, 1, 4.00, 0.88);
        attack(score, 5, 1, 0, 5.00, 1.00);
        // Bar 4: dotted quarter (0.75s) + eighth (0.25s) + dotted eighth (0.375s) + sixteenth (0.125s) + quarter (0.5s)
        attack(score, 6, 1, 3, 6.00, 0.75);
        attack(score, 7, 1, 5, 6.75, 0.25);
        attack(score, 8, 1, 7, 7.00, 0.375);
        attack(score, 9, 1, 8, 7.375, 0.125);
        attack(score, 10, 1, 10, 7.50, 0.50);

        // Staff + TAB checks
        score.showStaff = true;
        const auto full = render(score);
        checkValidPdf(full);
        checkNoLabelOverlaps(full);
        CHECK(countGlyph(full, "whole") == 1);
        CHECK(countGlyph(full, "half") == 3); // dotted half + 2 half notes
        // Dotted half + dotted quarter + dotted eighth = 3 rhythm dots (no chord diagrams here).
        CHECK(countGlyph(full, "dot") == 3);
        // Zero unnecessary ties across these standard durations.
        const auto fullCurves = parseCurves(full);
        const int tieCount = static_cast<int>(std::count_if(fullCurves.begin(), fullCurves.end(),
            [](const PdfCurve& cv) { return std::abs(cv.width - 0.65) < 0.02; }));
        CHECK(tieCount == 0);
        // Only beat 3 of bar 4 (dotted eighth + sixteenth) is beamed -> 1 primary beam + 1 secondary beamlet.
        const auto fullLines = parseLines(full);
        int primaryBeams = 0;
        int secondaryBeams = 0;
        for (const auto& ln : fullLines) {
            if (!ln.whiteMask && std::abs(ln.width - 2.5) < 0.05)
                ++primaryBeams;
            if (!ln.whiteMask && std::abs(ln.width - 2.0) < 0.05)
                ++secondaryBeams;
        }
        CHECK(primaryBeams == 1);
        CHECK(secondaryBeams == 1);

        // Tabs-only checks: whole note uses whole glyph, half stems are visibly shorter than quarter stems.
        score.showStaff = false;
        const auto tab = render(score);
        checkValidPdf(tab);
        checkNoLabelOverlaps(tab);
        CHECK(countGlyph(tab, "whole") == 1);
        CHECK(countGlyph(tab, "dot") == 3);
        const auto tabLines = parseLines(tab);
        int shortStems = 0;
        int fullStems = 0;
        for (const auto& ln : tabLines) {
            if (!ln.whiteMask && std::abs(ln.width - 0.72) < 0.02 && std::abs(ln.x1 - ln.x2) < 0.01) {
                const double len = std::abs(ln.y2 - ln.y1);
                if (len > 6.0 && len < 11.0)
                    ++shortStems;
                else if (len >= 13.0)
                    ++fullStems;
            }
        }
        CHECK(shortStems == 3); // dotted half + 2 half notes
        CHECK(fullStems == 6);  // 2 quarters + dotted quarter + eighth + dotted eighth + sixteenth
    }

    SECTION("Syncopated quarter stays untied instead of splitting into connected eighths")
    {
        PrintedScore score;
        score.openMidi = {64, 59, 55, 50, 45, 40};
        score.bpm = 120;
        score.beatsPerBar = 4;

        // Beats 1-2: eighth (0..2) + syncopated quarter (2..6) + eighth (6..8)
        // Beats 3-4: half note (8..16)
        attack(score, 1, 3, 5, 0.00, 0.25);
        attack(score, 2, 3, 7, 0.25, 0.50);
        attack(score, 3, 3, 9, 0.75, 0.25);
        attack(score, 4, 3, 12, 1.00, 1.00);

        for (const bool showStaff : {true, false}) {
            score.showStaff = showStaff;
            const auto pdf = render(score);
            checkValidPdf(pdf);
            checkNoLabelOverlaps(pdf);
            // Zero ties and zero beamed eighths (the 2 eighths are separated by the syncopated quarter!).
            const auto curves = parseCurves(pdf);
            const int ties = static_cast<int>(std::count_if(curves.begin(), curves.end(),
                [](const PdfCurve& cv) { return std::abs(cv.width - 0.65) < 0.02; }));
            CHECK(ties == 0);
            const auto lines = parseLines(pdf);
            const int beams = static_cast<int>(std::count_if(lines.begin(), lines.end(),
                [](const PdfLine& ln) { return !ln.whiteMask && std::abs(ln.width - 2.5) < 0.05; }));
            CHECK(beams == 0);
            CHECK(pdf.find("(\\(7\\)) Tj") == std::string::npos);
        }
    }

    SECTION("Sensible rests in 4/4 and 3/4 never place dotted half or half rests on beat 2")
    {
        // 4/4: quarter note on beat 1 (0..4) -> quarter rest (4..8) + half rest (8..16)
        PrintedScore common;
        common.openMidi = {64, 59, 55, 50, 45, 40};
        common.bpm = 120;
        common.beatsPerBar = 4;
        attack(common, 1, 4, 5, 0.0, 0.5);
        const auto pdf44 = render(common);
        checkValidPdf(pdf44);
        CHECK(countGlyph(pdf44, "rest4") == 1);
        CHECK(countGlyph(pdf44, "rest2") == 1);
        CHECK(countGlyph(pdf44, "dot") == 0);

        // 4/4: quarter note on beat 1 (0..4) and quarter note on beat 4 (12..16) -> TWO quarter rests (4..8, 8..12)
        PrintedScore midGap = common;
        attack(midGap, 2, 4, 7, 1.5, 0.5);
        const auto pdfMid = render(midGap);
        checkValidPdf(pdfMid);
        CHECK(countGlyph(pdfMid, "rest4") == 2);
        CHECK(countGlyph(pdfMid, "rest2") == 0);

        // 3/4: quarter note on beat 1 (0..4), then silence on beats 2-3 (4..12) -> TWO quarter rests, plus empty bar 2 -> whole-bar rest
        PrintedScore waltz;
        waltz.openMidi = {64, 59, 55, 50, 45, 40};
        waltz.bpm = 120;
        waltz.beatsPerBar = 3; // 1 bar = 1.5s
        attack(waltz, 1, 5, 3, 0.0, 0.5);
        attack(waltz, 2, 5, 5, 3.0, 1.5); // bar 3 dotted half, leaving bar 2 completely empty
        const auto pdf34 = render(waltz);
        checkValidPdf(pdf34);
        CHECK(countGlyph(pdf34, "rest4") == 2); // beats 2 & 3 of bar 1
        CHECK(countGlyph(pdf34, "rest2") == 0); // never a half rest on beat 2 of 3/4
        CHECK(countGlyph(pdf34, "rest1") == 1); // whole-bar rest in empty bar 2
        CHECK(countGlyph(pdf34, "dot") == 1);   // only the dotted half note in bar 3, not the whole-bar rest
    }

    SECTION("Beaming groups strictly by beat and staggered strummed chords stay unified")
    {
        PrintedScore score;
        score.openMidi = {64, 59, 55, 50, 45, 40};
        score.bpm = 120;
        score.beatsPerBar = 4;

        // Beat 1: strummed C major chord with slightly staggered onsets and different chord IDs within same quantized tick.
        attack(score, 1, 5, 3, 0.00, 0.50);
        attack(score, 2, 4, 2, 0.02, 0.50);
        attack(score, 3, 3, 0, 0.04, 0.50);
        // Beats 2 & 3: 4 eighth notes across beat 2 (0.50, 0.75) and beat 3 (1.00, 1.25) -> 2 separate beat beams.
        attack(score, 4, 2, 1, 0.50, 0.25);
        attack(score, 5, 1, 0, 0.75, 0.25);
        attack(score, 6, 1, 1, 1.00, 0.25);
        attack(score, 7, 1, 3, 1.25, 0.25);
        // Beat 4: quarter note
        attack(score, 8, 1, 5, 1.50, 0.50);

        const auto pdf = render(score);
        checkValidPdf(pdf);
        checkNoLabelOverlaps(pdf);
        CHECK(pdf.find("(C) Tj") != std::string::npos);
        // Exactly 2 beat-grouped primary beams (beat 2 pair + beat 3 pair), never bridging beat 2 into beat 3.
        const auto lines = parseLines(pdf);
        const int primaryBeams = static_cast<int>(std::count_if(lines.begin(), lines.end(),
            [](const PdfLine& ln) { return !ln.whiteMask && std::abs(ln.width - 2.5) < 0.05; }));
        CHECK(primaryBeams == 2);
    }
}

TEST_CASE("PDF preserves overlapping independent ringing durations in two voices without cluttering monophonic lines", "[pdf][rhythm][polyphony]")
{
    SECTION("Held bass whole/half notes stay sustained under moving treble melody")
    {
        PrintedScore score;
        score.openMidi = {64, 59, 55, 50, 45, 40};
        score.bpm = 120;
        score.beatsPerBar = 4;

        // Bar 1: bass Str 6 Fret 3 held for a whole note (2.0s) while melody plays 4 quarter notes on Str 1-2.
        attack(score, 1, 6, 3, 0.00, 2.00);
        attack(score, 1, 2, 0, 0.00, 0.50);
        attack(score, 2, 1, 3, 0.50, 0.50);
        attack(score, 3, 2, 1, 1.00, 0.50);
        attack(score, 4, 1, 0, 1.50, 0.50);

        // Bar 2: bass Str 5 Fret 3 held for a half note (1.0s) under ringing eighth arpeggio on Str 4, 3, 2.
        attack(score, 5, 5, 3, 2.00, 1.00);
        attack(score, 6, 4, 2, 2.25, 0.75);
        attack(score, 7, 3, 0, 2.50, 0.50);
        attack(score, 8, 2, 1, 2.75, 0.25);

        for (const bool showStaff : {true, false}) {
            score.showStaff = showStaff;
            const auto pdf = render(score);
            checkValidPdf(pdf);
            checkNoLabelOverlaps(pdf);
            // Bass whole note in bar 1 must be preserved as a whole note!
            CHECK(countGlyph(pdf, "whole") == 1);
            if (showStaff) {
                // Bass half note in bar 2 must be preserved as a hollow half notehead (not chopped to eighth)!
                CHECK(countGlyph(pdf, "half") == 1);
            } else {
                // In tabs-only dual voice, Voice 1 uses upper stems and Voice 2 uses lower half-stem + whole glyph.
                const auto lines = parseLines(pdf);
                const bool hasHalfStem = std::any_of(lines.begin(), lines.end(), [](const PdfLine& ln) {
                    return !ln.whiteMask && std::abs(ln.width - 0.72) < 0.02 &&
                           std::abs(ln.x1 - ln.x2) < 0.01 &&
                           std::abs(ln.y2 - ln.y1) > 6.0 && std::abs(ln.y2 - ln.y1) < 11.0;
                });
                CHECK(hasHalfStem);
            }
        }
    }

    SECTION("Small cross-string 1-sixteenth bleed stays clean single-voice melody")
    {
        PrintedScore score;
        score.openMidi = {64, 59, 55, 50, 45, 40};
        score.bpm = 120;
        score.beatsPerBar = 4;

        // Monophonic quarter-note line with 1-sixteenth (0.125s) finger-lift bleed across strings.
        attack(score, 1, 4, 2, 0.00, 0.625);
        attack(score, 2, 3, 0, 0.50, 0.625);
        attack(score, 3, 2, 1, 1.00, 0.625);
        attack(score, 4, 1, 0, 1.50, 0.500);

        const auto pdf = render(score);
        checkValidPdf(pdf);
        checkNoLabelOverlaps(pdf);
        // No spurious second-voice rests or ties created from 1-sixteenth bleed.
        CHECK(countGlyph(pdf, "rest4") == 0);
        CHECK(countGlyph(pdf, "rest8") == 0);
        CHECK(countGlyph(pdf, "rest16") == 0);
        const auto curves = parseCurves(pdf);
        const int ties = static_cast<int>(std::count_if(curves.begin(), curves.end(),
            [](const PdfCurve& cv) { return std::abs(cv.width - 0.65) < 0.02; }));
        CHECK(ties == 0);
    }
}

TEST_CASE("PDF renders dead note 'x' as x fret and cross staff head without printing hidden fret or chord pitch", "[pdf][deadnote]")
{
    PrintedScore score;
    score.openMidi = {64, 59, 55, 50, 45, 40};
    score.bpm = 120;
    score.beatsPerBar = 4;

    // Beat 1: 2 pitched notes (C3, E3) + 1 dead note with hidden fret 19 on Str 3 (must NOT form a C major chord!).
    attack(score, 1, 5, 3, 0.00, 0.50);
    attack(score, 1, 4, 2, 0.00, 0.50);
    attack(score, 1, 3, 19, 0.00, 0.50, "x");

    // Beat 2: pure dead-note chuck with hidden frets 17 and 18 (must NEVER print 17 or 18, and no sharps/naturals).
    attack(score, 2, 4, 17, 0.50, 0.25, "x");
    attack(score, 2, 3, 18, 0.50, 0.25, "x");

    // Beat 2.5: dead note with hidden fret 23.
    attack(score, 3, 2, 23, 0.75, 0.25, "x");

    // Beat 3: real C major triad (3 pitched notes) + 1 dead note on Str 6 hidden fret 21 -> chord is "C", diagram omits 21.
    attack(score, 4, 6, 21, 1.00, 1.00, "x");
    attack(score, 4, 5, 3, 1.00, 1.00);
    attack(score, 4, 4, 2, 1.00, 1.00);
    attack(score, 4, 3, 0, 1.00, 1.00);

    for (const bool showStaff : {true, false}) {
        score.showStaff = showStaff;
        const auto pdf = render(score);
        checkValidPdf(pdf);
        checkNoLabelOverlaps(pdf);

        // Hidden frets must NEVER leak into TAB, chord diagrams, or anywhere in the PDF.
        CHECK(pdf.find("(17) Tj") == std::string::npos);
        CHECK(pdf.find("(18) Tj") == std::string::npos);
        CHECK(pdf.find("(19) Tj") == std::string::npos);
        CHECK(pdf.find("(21) Tj") == std::string::npos);
        CHECK(pdf.find("(23) Tj") == std::string::npos);

        // Dead notes print 'x' on TAB (5 dead notes total; chord diagram also prints 'x' for muted strings).
        const auto labels = parseLabels(pdf);
        int tabDeadLabels = 0;
        int measureChordC = 0;
        for (const auto& lbl : labels) {
            if (lbl.text == "x" && lbl.font == 2 && std::abs(lbl.size - 7.8) < 0.05)
                ++tabDeadLabels;
            if (lbl.text == "C" && lbl.font == 2 && std::abs(lbl.size - 9.0) < 0.05 && lbl.y < 700.0)
                ++measureChordC;
        }
        CHECK(tabDeadLabels == 5);
        // Only beat 3 (3 real pitched notes) produces a "C" chord symbol; beat 1 (2 pitched + 1 dead) does NOT.
        CHECK(measureChordC == 1);

        if (showStaff) {
            // Each dead note emits a cross notehead ("1.05 w" diagonal X path) and zero accidentals.
            CHECK(countOccurrences(pdf, "q 1.05 w ") == 5);
            CHECK(countGlyph(pdf, "sharp") == 0);
            CHECK(countGlyph(pdf, "natural") == 0);
        }
    }
}

TEST_CASE("PDF handles mixed rhythm, polyphony, ties across barlines, dead notes and same-string techniques without collisions", "[pdf][rhythm][technique]")
{
    for (const std::vector<int>& tuning : {std::vector<int>{64, 59, 55, 50, 45, 40},
                                           std::vector<int>{64, 59, 55, 50, 45, 40, 33}}) {
        PrintedScore score;
        score.openMidi = tuning;
        score.title = "Mixed Studio Etude";
        score.artist = "Choralim";
        score.bpm = 112;
        score.beatsPerBar = 4;
        const double beat = 60.0 / score.bpm;

        // Bar 1: sustained bass half note + melody hammer-on/pull-off + dead-note chuck + slide up.
        attack(score, 1, 6, 0, 0.0 * beat, 2.0 * beat);
        attack(score, 1, 3, 5, 0.0 * beat, 0.5 * beat, "h");
        attack(score, 2, 3, 7, 0.5 * beat, 0.5 * beat, "p");
        attack(score, 3, 3, 5, 1.0 * beat, 0.5 * beat, "");
        attack(score, 4, 3, 14, 1.5 * beat, 0.5 * beat, "x"); // hidden fret 14
        attack(score, 5, 2, 8, 2.0 * beat, 0.5 * beat, "/");
        attack(score, 6, 2, 10, 2.5 * beat, 0.5 * beat, "\\");
        attack(score, 7, 2, 8, 3.0 * beat, 0.5 * beat, "");
        // Beat 4: bent note tied across the barline into bar 2 beat 1 (no duplicate bend).
        attack(score, 8, 1, 12, 3.5 * beat, 1.5 * beat, "b");

        // Bar 2: beat 2 vibrato half note + beats 3-4 palm-muted eighth run.
        attack(score, 9, 1, 15, 5.0 * beat, 1.0 * beat, "~");
        attack(score, 10, 6, 0, 6.0 * beat, 0.5 * beat, "PM");
        attack(score, 11, 6, 3, 6.5 * beat, 0.5 * beat, "PM");
        attack(score, 12, 6, 5, 7.0 * beat, 0.5 * beat, "PM");
        attack(score, 13, 6, 7, 7.5 * beat, 0.5 * beat, "PM");

        for (const bool showStaff : {true, false}) {
            score.showStaff = showStaff;
            const auto pdf = render(score);
            checkValidPdf(pdf);
            checkNoLabelOverlaps(pdf);
            CHECK(pdf.find("(14) Tj") == std::string::npos); // dead note fret hidden
            CHECK(countOccurrences(pdf, "(h) Tj") == 1);
            CHECK(countOccurrences(pdf, "(p) Tj") == 1);
            CHECK(countOccurrences(pdf, "(b) Tj") == 1);
            CHECK(countOccurrences(pdf, "(PM) Tj") == 1); // coalesced 4-note PM run
            CHECK(pdf.find("(\\(12\\)) Tj") != std::string::npos); // barline tie continuation
        }
    }
}
