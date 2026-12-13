// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/score_pdf.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <locale>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace choralim::core {
namespace {
namespace glyph {
#include "engraving/music_paths.inc"
}
using std::string;
using std::to_string;
constexpr int pageHeight = 842;
constexpr int left = 36;
constexpr int right = 559;
constexpr int staffSpace = 6;
constexpr int stringSpace = 8;

string literal(const string& text)
{
    string out;
    for (const unsigned char c : text) {
        if (c == '(' || c == ')' || c == '\\')
            out += '\\';
        out += c >= 32 && c < 127 ? static_cast<char>(c) : '?';
    }
    return "(" + out + ")";
}

struct Pdf {
    std::vector<string> objects;
    std::map<string, int> symbols;
    std::vector<int> pages;
    string resources;

    int add(string data)
    {
        objects.push_back(std::move(data));
        return static_cast<int>(objects.size());
    }
    int stream(const string& data, const string& attributes = {})
    {
        return add("<< " + attributes + " /Length " + to_string(data.size()) +
                   " >>\nstream\n" + data + "\nendstream");
    }
    explicit Pdf(const PrintedScore& score)
    {
        add("<< /Type /Catalog /Pages 2 0 R >>");
        add({}); // pages tree
        add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
        add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold >>");
        add("<< /Type /Font /Subtype /Type1 /BaseFont /Times-Bold >>");
        resources = "/Font << /F1 3 0 R /F2 4 0 R /F3 5 0 R >> /XObject << ";
        if (!score.heading.empty()) {
            if (score.heading.size() != PrintedScore::headingWidth * PrintedScore::headingHeight)
                throw std::invalid_argument("Invalid score header.");
            const string pixels(reinterpret_cast<const char*>(score.heading.data()), score.heading.size());
            const int image = stream(pixels, "/Type /XObject /Subtype /Image /ColorSpace /DeviceGray "
                "/BitsPerComponent 8 /Width " + to_string(PrintedScore::headingWidth) +
                " /Height " + to_string(PrintedScore::headingHeight));
            resources += "/Heading " + to_string(image) + " 0 R ";
        }
    }
    int symbol(const char* data)
    {
        auto [it, inserted] = symbols.try_emplace(data, 0);
        if (inserted) {
            it->second = stream(data, "/Type /XObject /Subtype /Form /BBox [-500 -1500 1500 1500] /Resources << >>");
            const auto id = to_string(it->second);
            resources += "/G" + id + " " + id + " 0 R ";
        }
        return it->second;
    }
    void page(const string& data)
    {
        const int content = stream(data);
        pages.push_back(add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << " +
                            resources + " >> >> /Contents " + to_string(content) + " 0 R >>"));
    }
    std::vector<std::uint8_t> finish()
    {
        string kids;
        for (int id : pages)
            kids += to_string(id) + " 0 R ";
        objects[1] = "<< /Type /Pages /Count " + to_string(pages.size()) + " /Kids [ " + kids + "] >>";
        string body = "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n";
        std::ostringstream index;
        index.imbue(std::locale::classic());
        index << "xref\n0 " << objects.size() + 1 << "\n0000000000 65535 f \n";
        int id = 0;
        for (const auto& obj : objects) {
            index << std::setfill('0') << std::setw(10) << body.size() << " 00000 n \n";
            body += to_string(++id) + " 0 obj\n" + obj + "\nendobj\n";
        }
        index << "trailer\n<< /Size " << objects.size() + 1 << " /Root 1 0 R >>\nstartxref\n"
              << body.size() << "\n%%EOF\n";
        body += index.str();
        return {body.begin(), body.end()};
    }
};

// Layout uses points from the upper left. PDF paths use the lower left.
struct Page {
    Pdf& pdf;
    std::ostringstream out;
    explicit Page(Pdf& file) : pdf(file)
    {
        out.imbue(std::locale::classic());
        out << std::fixed << std::setprecision(3);
    }
    void line(double x, double y, double endX, double endY, double width = 0.48)
    {
        out << width << " w " << x << ' ' << pageHeight-y << " m " << endX << ' ' << pageHeight-endY << " l S\n";
    }
    void label(const string& text, double x, double y, double size, int font = 1, bool centre = false)
    {
        // Helvetica tabular figures are 556 units wide at 1000 em.
        if (centre)
            x -= 0.278 * size * static_cast<double>(text.size());
        out << "BT /F" << font << ' ' << size << " Tf " << x << ' ' << pageHeight-y
            << " Td " << literal(text) << " Tj ET\n";
    }
    void music(const char* path, double x, double y, double space = staffSpace)
    {
        const double scale = space / 250.0;
        out << "q " << scale << " 0 0 " << scale << ' ' << x << ' ' << pageHeight-y
            << " cm /G" << pdf.symbol(path) << " Do Q\n";
    }
    void tie(double x, double y, double end)
    {
        out << "0.65 w " << x << ' ' << pageHeight-y << " m " << x+2 << ' ' << pageHeight-y-4
            << ' ' << end-2 << ' ' << pageHeight-y-4 << ' ' << end << ' ' << pageHeight-y << " c S\n";
    }
};

struct Voice {
    int stringNumber, fret, midi;
};
struct Event {
    int start, length;
    std::vector<Voice> voices;
    bool continued = false;
    bool tied = false;
};
using Bar = std::vector<Event>;
constexpr std::array<const char*, 12> pitchNames{
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};

string chordName(const std::vector<Voice>& voices)
{
    if (voices.size() < 3)
        return {};
    struct Shape { int mask; const char* suffix; };
    constexpr int major = 1 | 16 | 128;
    constexpr int minor = 1 | 8 | 128;
    constexpr Shape shapes[] = {{major,""}, {minor,"m"}, {major | 1024,"7"}, {minor | 1024,"m7"},
        {major | 2048,"maj7"}, {1 | 8 | 64,"dim"}, {1 | 32 | 128,"sus4"}};
    for (const auto& root : voices) {
        int mask = 0;
        for (const auto& note : voices)
            mask |= 1 << ((note.midi - root.midi + 156) % 12);
        for (const auto& shape : shapes)
            if (mask == shape.mask)
                return string(pitchNames[root.midi % 12]) + shape.suffix;
    }
    return {};
}

// One rhythmic voice. Group attacks already identified as a chord. Maintain
// the order of distinct attacks even when two round to the same sixteenth.
std::vector<Bar> measures(const PrintedScore& score)
{
    const int bar = score.beatsPerBar * 4;
    const double ticks = score.bpm / 15.0;
    std::vector<Event> attacks;
    double first = 0;
    int chord = -1;
    for (const auto& note : score.notes) {
        if (!note.position)
            continue;
        const auto [str, fret] = *note.position;
        if (str < 1 || str > static_cast<int>(score.openMidi.size()) || fret < 0 || fret > 24 ||
            !std::isfinite(note.onsetSec) || !std::isfinite(note.offsetSec) ||
            note.onsetSec < 0 || note.offsetSec <= note.onsetSec || note.offsetSec > 3600)
            throw std::invalid_argument("Invalid note in the score.");
        if (attacks.empty())
            first = note.onsetSec;
        const int end = static_cast<int>(std::round((note.offsetSec - first) * ticks));
        if (attacks.empty() || note.chord != chord) {
            chord = note.chord;
            const int previous = attacks.empty() ? -1 : attacks.back().start;
            const int start = std::max(previous + 1, static_cast<int>(std::round((note.onsetSec - first) * ticks)));
            attacks.push_back({start, 1, {}});
        }
        auto& attack = attacks.back();
        attack.length = std::max(attack.length, end - attack.start);
        attack.voices.push_back({str, fret, score.openMidi[static_cast<std::size_t>(str - 1)] + fret});
    }
    if (attacks.empty())
        throw std::invalid_argument("There are no notes to print.");
    std::vector<Bar> bars;
    int cursor = 0;
    const auto append = [&](int until, const std::vector<Voice>& voices) {
        const int start = cursor;
        while (cursor < until) {
            const int available = std::min(until - cursor, bar - cursor % bar);
            int length = 1;
            for (int value : {16, 12, 8, 6, 4, 3, 2}) {
                if (value <= available && (cursor % 4 == 0 || (value <= 3 && cursor % 4 + value <= 4))) {
                    length = value;
                    break;
                }
            }
            if (cursor % bar == 0)
                bars.emplace_back();
            bars.back().push_back({cursor % bar, length, voices, cursor > start, cursor + length < until});
            cursor += length;
        }
    };
    for (std::size_t i = 0; i < attacks.size(); ++i) {
        const auto& event = attacks[i];
        append(event.start, {});
        const int end = event.start + event.length;
        append(i+1 < attacks.size() ? std::min(end, attacks[i+1].start) : end, event.voices);
    }
    append(((cursor + bar - 1) / bar) * bar, {});
    return bars;
}

// The octave treble clef places sounding E2 on the third ledger line
// below the staff. Accidentals are scoped to a measure and written octave.
int step(int midi)
{
    constexpr std::array names{0,0,1,1,2,3,3,4,4,5,5,6};
    return (midi / 12 + 1) * 7 + names[midi % 12];
}

void drawMeasure(Page& page, const Bar& bar, double x, double width, int staff,
                 int tab, int strings, bool showStaff, int number)
{
    page.label(to_string(number), x+1, (showStaff ? staff : tab)-11, 6.5);
    const double bottom = tab + stringSpace * (strings-1);
    const double middle = showStaff ? staff + 12 : (tab + bottom) / 2;
    const double rhythm = showStaff ? staff - 10 : bottom + 19;
    std::array<double, 4> beams{rhythm, rhythm, rhythm, rhythm};
    if (showStaff) {
        for (const auto& e : bar) {
            auto& beamY = beams[static_cast<std::size_t>(e.start / 4)];
            if (e.length < 4)
                for (const auto& v : e.voices)
                    beamY = std::min(beamY, staff + 3.0 * (45-step(v.midi)) - 19);
        }
    }
    const int direction = showStaff ? 1 : -1;
    std::map<int, bool> sharp;
    std::vector<double> centres;
    double weight = 0;
    for (const auto& e : bar) {
        centres.push_back(weight);
        weight += 1 + 0.42 * std::sqrt(e.length);
    }
    for (auto& cx : centres)
        cx = x + 13 + cx * (width - 15) / weight;

    for (std::size_t i = 0; i < bar.size(); ++i) {
        const auto& e = bar[i];
        const double cx = centres[i];
        const double next = i+1 < bar.size() ? centres[i+1] : x + width;
        const bool dotted = e.length == 3 || e.length == 6 || e.length == 12;
        if (e.voices.empty()) {
            const auto* rest = e.length >= 16 ? glyph::rest1 : e.length >= 8 ? glyph::rest2 :
                e.length >= 4 ? glyph::rest4 : e.length >= 2 ? glyph::rest8 : glyph::rest16;
            const double y = showStaff ? middle : bottom + 12;
            page.music(rest, cx-3, y - (e.length >= 16 ? staffSpace : 0));
            if (dotted)
                page.music(glyph::dot, cx+6, y-2);
            continue;
        }
        const auto symbol = chordName(e.voices);
        if (!e.continued && !symbol.empty())
            page.label(symbol, cx-4, (showStaff ? staff - 34 : tab - 12), 9, 2);
        double low = -1000, high = 1000;
        std::vector<int> pitches;
        for (const auto& v : e.voices) {
            const auto digits = e.continued ? "(" + to_string(v.fret) + ")" : to_string(v.fret);
            const double y = tab + stringSpace * (v.stringNumber-1);
            const double margin = (v.fret >= 10 ? 5.4 : 3.2) + (e.continued ? 2.4 : 0);
            page.out << "q 1 G ";
            page.line(cx-margin, y, cx+margin, y, 2);
            page.out << "Q\n";
            page.label(digits, cx, y+(e.continued ? 2.2 : 2.55), e.continued ? 6.3 : 7.8, 2, true);
            if (e.tied)
                page.tie(cx + margin, y+1, next - (i+1 < bar.size() ? margin : 1));
            if (e.continued && i == 0)
                page.tie(x+1, y+1, cx-margin);
            if (showStaff)
                pitches.push_back(v.midi);
        }
        std::sort(pitches.begin(), pitches.end());
        int previous = -100;
        bool shifted = false;
        for (int midi : pitches) {
            const auto pos = step(midi);
            const auto y = static_cast<double>(staff + 3 * (45 - pos));
            if (y == low || y == high)
                continue;
            low = std::max(low, y);
            high = std::min(high, y);
            const bool raised = pitchNames[midi % 12][1] == '#';
            if (sharp[pos] != raised)
                page.music(raised ? glyph::sharp : glyph::natural, cx-11, y, 5.4);
            sharp[pos] = raised;
            shifted = pos == previous + 1 && !shifted;
            previous = pos;
            const double head = cx + (shifted ? 6.6 : 0);
            for (int ly = staff+30; ly <= y; ly += staffSpace)
                page.line(head-5.5, ly, head+5.5, ly, 0.75);
            for (int ly = staff-6; ly >= y; ly -= staffSpace)
                page.line(head-5.5, ly, head+5.5, ly, 0.75);
            page.music(e.length >= 16 ? glyph::whole : e.length >= 8 ? glyph::half : glyph::black,
                       head-(e.length >= 16 ? 5.0 : 3.55), y);
            if (dotted)
                page.music(glyph::dot, head+5, y - (pos % 2 == 1 ? 3 : 0));
            if (e.tied)
                page.tie(head+3, y+2, next-(i+1 < bar.size() ? 3 : 1));
            if (e.continued && i == 0)
                page.tie(x+1, y+2, head-3);
        }
        if (e.length >= 16)
            continue;
        const double stem = cx + (showStaff ? 3.25 : 0);
        const double foot = showStaff ? low : bottom+4;
        const auto joins = [&](std::size_t j) {
            return j < bar.size() && !bar[j].voices.empty() && bar[j].length < 4
                && e.start / 4 == bar[j].start / 4;
        };
        const bool before = i > 0 && joins(i-1);
        const bool after = joins(i+1);
        const bool beam = e.length < 4 && (before || after);
        const double tip = showStaff && !beam ? high-20 : beams[static_cast<std::size_t>(e.start / 4)];
        page.line(stem, foot, stem, tip, 0.72);
        if (!showStaff && dotted)
            page.music(glyph::dot, cx+2.5, bottom+7);
        if (e.length >= 4)
            continue;
        if (after)
            page.line(stem, tip, stem+next-cx, tip, 2.6);
        if (beam && e.length == 1) {
            const double secondary = tip + direction * 4.2;
            if (after && bar[i+1].length == 1)
                page.line(stem, secondary, stem+next-cx, secondary, 2.1);
            else if (!before || bar[i-1].length != 1)
                page.line(stem, secondary, stem+(after ? 5 : -5), secondary, 2.1);
        }
        if (!beam) {
            if (showStaff)
                page.music(e.length == 1 ? glyph::flag16 : glyph::flag8, stem-0.35, tip);
            else {
                page.line(stem, tip, stem+5, tip-3, 1.8);
                if (e.length == 1)
                    page.line(stem, tip-4, stem+5, tip-7, 1.8);
            }
        }
    }
}

// Draw only voicings that actually occur in this take. No implied bass
// strings, invented finger numbers or inferred performance techniques.
void diagram(Page& page, const Event& chord, double cx, double y, int strings)
{
    int fret = 0;
    for (const auto& v : chord.voices)
        fret = std::max(fret, v.fret);
    const int base = std::max(1, fret - 3);
    const double x = cx - (strings - 1) * 3;
    page.label(chordName(chord.voices), cx, y-12, 9, 2, true);
    for (int i = 0; i < 5; ++i)
        page.line(x, y+i*7, x+(strings-1)*6, y+i*7, i == 0 && base == 1 ? 1.4 : 0.5);
    if (base > 1)
        page.label(to_string(base), x-10, y+5.5, 6.5);
    for (int i = 1; i <= strings; ++i) {
        const double sx = x+(strings-i)*6;
        page.line(sx, y, sx, y+28);
        const auto it = std::find_if(chord.voices.begin(), chord.voices.end(),
            [i](const auto& v) { return v.stringNumber == i; });
        if (it == chord.voices.end() || it->fret == 0)
            page.label(it == chord.voices.end() ? "x" : "o", sx, y-2.8, 7, 1, true);
        else
            page.music(glyph::dot, sx-2.3, y+(it->fret-base)*7+3.5, 11.5);
    }
}

} // namespace

std::vector<std::uint8_t> PrintedScore::pdf() const
{
    if ((openMidi.size() != 6 && openMidi.size() != 7) ||
        std::any_of(openMidi.begin(), openMidi.end(), [](int m) { return m < 0 || m > 127; }) ||
        bpm < 20 || bpm > 400 || (beatsPerBar != 3 && beatsPerBar != 4))
        throw std::invalid_argument("Check the score tuning, tempo and meter.");
    const auto bars = measures(*this);
    const int strings = static_cast<int>(openMidi.size());
    std::vector<const Event*> shapes;
    for (const auto& bar : bars) {
        for (const auto& event : bar) {
            const auto name = chordName(event.voices);
            if (name.empty() || shapes.size() == 7 ||
                std::any_of(shapes.begin(), shapes.end(), [&](auto* other) {
                    return chordName(other->voices) == name;
                }))
                continue;
            int lo = 24, hi = 0;
            for (const auto& v : event.voices) {
                if (v.fret > 0)
                    lo = std::min(lo, v.fret);
                hi = std::max(hi, v.fret);
            }
            if (hi - lo < 4)
                shapes.push_back(&event);
        }
    }

    Pdf file(*this);
    std::size_t index = 0;
    while (index < bars.size()) {
        Page page(file);
        int y = 48;
        if (index == 0) {
            if (heading.empty()) {
                page.label(title.substr(0, 50), 297.5, 57, title.size() > 32 ? 14 : 21, 3, true);
                page.label(artist.substr(0, 64), 297.5, 75, 10, 1, true);
            } else {
                page.out << "q 523 0 0 56 36 756 cm /Heading Do Q\n";
            }
            string tuning = "Tuning   ";
            for (auto it = openMidi.rbegin(); it != openMidi.rend(); ++it)
                tuning += string(pitchNames[*it % 12]) + to_string(*it / 12 - 1) + "   ";
            page.label(tuning, left, 99, 8);
            page.music(glyph::black, right-51, 97, 5.5);
            page.line(right-44.9, 97, right-44.9, 83, 0.7);
            page.label("= " + to_string(bpm), right-40, 99, 9, 2);
            page.line(left, 107, right, 107);
            if (!shapes.empty()) {
                const double count = static_cast<double>(shapes.size());
                for (std::size_t i = 0; i < shapes.size(); ++i)
                    diagram(page, *shapes[i], 297.5 + (static_cast<double>(i)-(count-1)/2)*68, 137, strings);
            }
            y = shapes.empty() ? 120 : 176;
        }
        const int height = (showStaff ? 163 : 104) + (strings - 6) * stringSpace;
        while (index < bars.size() && y + height <= 806) {
            const int staff = y + 40;
            const int tab = showStaff ? staff+67 : y+21;
            const int bottom = tab+(strings-1)*stringSpace;
            const int top = showStaff ? staff : tab;
            if (showStaff) {
                for (int i = 0; i < 5; ++i)
                    page.line(left, staff+i*staffSpace, right, staff+i*staffSpace);
                page.music(glyph::treble, left+3, staff+18);
            }
            page.line(left, top, left, bottom, 1.2);
            for (int i = 0; i < strings; ++i)
                page.line(left, tab+i*stringSpace, right, tab+i*stringSpace);
            page.music(glyph::tab, left+4, (tab+bottom)/2.0, 7.4);
            if (index == 0) {
                const double middle = showStaff ? staff+12 : (tab+bottom)/2.0;
                page.music(beatsPerBar == 3 ? glyph::three : glyph::four, left+24, middle-6);
                page.music(glyph::four, left+24, middle+6);
            }
            double x = left + (index == 0 ? 42 : 25);
            std::vector<double> widths;
            double total = 0;
            while (index+widths.size() < bars.size() && widths.size() < 4) {
                const auto& next = bars[index+widths.size()];
                const double minimum = std::max(100.0, 15 + 22.0*static_cast<double>(next.size()));
                if (total + minimum > right-x && !widths.empty())
                    break;
                widths.push_back(minimum);
                total += minimum;
            }
            const double scale = (right-x)/total;
            for (double width : widths) {
                drawMeasure(page, bars[index], x, width*scale, staff, tab, strings, showStaff,
                            static_cast<int>(index+1));
                ++index;
                x += width*scale;
                page.line(x, top, x, bottom, index == bars.size() ? 1.8 : 0.65);
                if (index == bars.size())
                    page.line(x-3.4, top, x-3.4, bottom);
            }
            y += height;
        }
        page.label(to_string(file.pages.size()+1), 297.5, 818, 8, 1, true);
        file.page(page.out.str());
    }
    return file.finish();
}

} // namespace choralim::core
