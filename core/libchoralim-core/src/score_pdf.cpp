// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/score_pdf.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <optional>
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
constexpr int stringSpace = 9;

constexpr std::size_t pitchClass(int midi) noexcept
{
    return static_cast<std::size_t>(((midi % 12) + 12) % 12);
}

string literal(const string& text)
{
    string out;
    for (const char c : text) {
        if (c == '(' || c == ')' || c == '\\')
            out += '\\';
        out += c >= 32 && c < 127 ? c : '?';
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
        out << width << " w " << x << ' ' << pageHeight - y << " m "
            << endX << ' ' << pageHeight - endY << " l S\n";
    }
    void label(const string& text, double x, double y, double size, int font = 1, bool centre = false)
    {
        // Helvetica tabular figures are 556 units wide at 1000 em.
        if (centre)
            x -= 0.278 * size * static_cast<double>(text.size());
        out << "BT /F" << font << ' ' << size << " Tf " << x << ' ' << pageHeight - y
            << " Td " << literal(text) << " Tj ET\n";
    }
    void music(const char* path, double x, double y, double space = staffSpace)
    {
        const double scale = space / 250.0;
        out << "q " << scale << " 0 0 " << scale << ' ' << x << ' ' << pageHeight - y
            << " cm /G" << pdf.symbol(path) << " Do Q\n";
    }
    void tie(double x, double y, double end, bool archUp = false)
    {
        if (end <= x + 1.0)
            return;
        const double span = end - x;
        const double lift = std::clamp(0.18 * span, 2.8, 4.5);
        const double ctrlY = archUp ? (pageHeight - y + lift) : (pageHeight - y - lift);
        const double inset = std::min(3.0, span * 0.28);
        out << "0.65 w " << x << ' ' << pageHeight - y << " m "
            << x + inset << ' ' << ctrlY << ' '
            << end - inset << ' ' << ctrlY << ' '
            << end << ' ' << pageHeight - y << " c S\n";
    }
    void slur(double x1, double y1, double x2, double y2, bool archUp, double lift = 4.0)
    {
        if (x2 <= x1 + 1.0)
            return;
        const double dx = x2 - x1;
        const double c1x = x1 + dx * 0.26;
        const double c2x = x2 - dx * 0.26;
        const double delta = archUp ? lift : -lift;
        const double py1 = pageHeight - y1;
        const double py2 = pageHeight - y2;
        out << "0.70 w " << x1 << ' ' << py1 << " m "
            << c1x << ' ' << py1 + delta << ' '
            << c2x << ' ' << py2 + delta << ' '
            << x2 << ' ' << py2 << " c S\n";
    }
    void crossHead(double cx, double cy)
    {
        constexpr double rx = 2.65;
        constexpr double ry = 2.45;
        out << "q 1.05 w "
            << cx - rx << ' ' << pageHeight - (cy - ry) << " m "
            << cx + rx << ' ' << pageHeight - (cy + ry) << " l "
            << cx - rx << ' ' << pageHeight - (cy + ry) << " m "
            << cx + rx << ' ' << pageHeight - (cy - ry) << " l S Q\n";
    }
    void curvedFlag(double stemX, double tipY, bool stemUp, bool sixteenth)
    {
        const auto drawOne = [&](double startY) {
            const double py = pageHeight - startY;
            const double dir = stemUp ? -1.0 : 1.0; // in PDF Y: up-stem flag hangs down (-), down-stem curls up (+)
            out << "q 1.35 w " << stemX << ' ' << py << " m "
                << stemX + 0.6 << ' ' << py + dir * 2.4 << ' '
                << stemX + 5.2 << ' ' << py + dir * 3.8 << ' '
                << stemX + 4.3 << ' ' << py + dir * 7.8 << " c S Q\n";
        };
        drawOne(tipY);
        if (sixteenth)
            drawOne(tipY + (stemUp ? 3.6 : -3.6));
    }
    void bendArrow(double startX, double y, double rise = 5.2)
    {
        const double pyStart = pageHeight - (y + 1.6);
        const double tipX = startX + 4.4;
        const double tipY = y + 1.6 - rise;
        const double pyTip = pageHeight - tipY;
        out << "q 0.72 w " << startX << ' ' << pyStart << " m "
            << startX + 3.1 << ' ' << pyStart << ' '
            << tipX << ' ' << pyStart + rise * 0.45 << ' '
            << tipX << ' ' << pyTip << " c S "
            << tipX << ' ' << pyTip + 1.5 << " m "
            << tipX - 1.55 << ' ' << pyTip - 1.25 << " l "
            << tipX + 1.55 << ' ' << pyTip - 1.25 << " l h f Q\n";
    }
    void vibratoWave(double x1, double x2, double y)
    {
        if (x2 <= x1 + 3.0)
            x2 = x1 + 6.5;
        constexpr double halfCycle = 1.75;
        constexpr double amp = 1.35;
        const int steps = std::max(4, static_cast<int>(std::floor((x2 - x1) / halfCycle)));
        const double step = (x2 - x1) / static_cast<double>(steps);
        const double py = pageHeight - y;
        out << "q 0.72 w " << x1 << ' ' << py << " m ";
        for (int k = 0; k < steps; ++k) {
            const double sx = x1 + static_cast<double>(k) * step;
            const double ex = sx + step;
            const double peak = (k % 2 == 0) ? (py + amp) : (py - amp);
            out << sx + step * 0.35 << ' ' << peak << ' '
                << sx + step * 0.65 << ' ' << peak << ' '
                << ex << ' ' << py << " c ";
        }
        out << "S Q\n";
    }
};

enum class Technique {
    None,
    HammerOn,
    PullOff,
    SlideUp,
    SlideDown,
    Bend,
    Vibrato,
    PalmMute,
    DeadNote,
};

Technique parseTechnique(std::string_view token)
{
    if (token == "h")
        return Technique::HammerOn;
    if (token == "p")
        return Technique::PullOff;
    if (token == "/")
        return Technique::SlideUp;
    if (token == "\\")
        return Technique::SlideDown;
    if (token == "b")
        return Technique::Bend;
    if (token == "~")
        return Technique::Vibrato;
    if (token == "PM")
        return Technique::PalmMute;
    if (token == "x")
        return Technique::DeadNote;
    return Technique::None;
}

bool isConnectiveTechnique(Technique tech) noexcept
{
    return tech == Technique::HammerOn || tech == Technique::PullOff ||
           tech == Technique::SlideUp || tech == Technique::SlideDown;
}

bool isStandardDuration(int d) noexcept
{
    return d == 1 || d == 2 || d == 3 || d == 4 || d == 6 || d == 8 || d == 12 || d == 16;
}

struct Voice {
    int stringNumber = 0;
    int fret = 0;
    int midi = 0;
    int openMidi = 0;
    Technique technique = Technique::None;

    bool isDead() const noexcept { return technique == Technique::DeadNote; }
};

struct Event {
    int start = 0;
    int length = 1;
    std::vector<Voice> voices;
    bool continued = false;
    bool tied = false;
};

struct Bar {
    std::vector<Event> upper; // Voice 1 (primary / stems UP on staff)
    std::vector<Event> lower; // Voice 2 (secondary / stems DOWN on staff; empty when single-voice)

    bool hasLower() const noexcept { return !lower.empty(); }
};

string tabDisplayText(const Voice& v, bool continued)
{
    if (v.isDead())
        return "x";
    if (continued)
        return "(" + to_string(v.fret) + ")";
    return to_string(v.fret);
}

double voiceHalfWidth(const Voice& v, bool continued)
{
    if (v.isDead())
        return 3.2;
    return (v.fret >= 10 ? 5.4 : 3.2) + (continued ? 2.4 : 0.0);
}

bool eventHasPalmMute(const Event& e)
{
    return std::any_of(e.voices.begin(), e.voices.end(),
                       [](const Voice& v) { return v.technique == Technique::PalmMute; });
}

bool eventHasVibrato(const Event& e)
{
    return std::any_of(e.voices.begin(), e.voices.end(),
                       [](const Voice& v) { return v.technique == Technique::Vibrato; });
}

constexpr std::array<const char*, 12> pitchNames{
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};

string chordName(const std::vector<Voice>& voices)
{
    std::vector<int> pitched;
    pitched.reserve(voices.size());
    for (const auto& v : voices) {
        if (!v.isDead())
            pitched.push_back(v.midi);
    }
    if (pitched.size() < 3)
        return {};
    struct Shape { int mask; const char* suffix; };
    constexpr int major = 1 | 16 | 128;
    constexpr int minor = 1 | 8 | 128;
    constexpr Shape shapes[] = {
        {major, ""}, {minor, "m"}, {major | 1024, "7"}, {minor | 1024, "m7"},
        {major | 2048, "maj7"}, {1 | 8 | 64, "dim"}, {1 | 32 | 128, "sus4"}
    };
    for (int rootMidi : pitched) {
        int mask = 0;
        for (int noteMidi : pitched)
            mask |= 1 << ((noteMidi - rootMidi + 156) % 12);
        for (const auto& shape : shapes) {
            if (mask == shape.mask)
                return string(pitchNames[pitchClass(rootMidi)]) + shape.suffix;
        }
    }
    return {};
}

// The octave treble clef places sounding E2 on the third ledger line
// below the staff. Accidentals are scoped to a measure and written octave.
int step(int midi) noexcept
{
    constexpr std::array names{0, 0, 1, 1, 2, 3, 3, 4, 4, 5, 5, 6};
    return (midi / 12 + 1) * 7 + names[pitchClass(midi)];
}

int staffStepForVoice(const Voice& v) noexcept
{
    // Dead notes sit at their string's open-string register and never leak the hidden fret.
    return step(v.isDead() ? v.openMidi : v.midi);
}

bool validNoteDur(int pos, int d, int barTicks) noexcept
{
    if (d <= 0 || pos + d > barTicks)
        return false;
    if (barTicks == 16) {
        switch (d) {
        case 16: return pos == 0;
        case 12: return pos == 0 || pos == 4;
        case 8:  return pos == 0 || pos == 4 || pos == 8;
        case 6:  return pos == 0 || pos == 2 || pos == 8 || pos == 10;
        case 4:  return (pos % 4 == 0) || pos == 2 || pos == 10;
        case 3:  return (pos % 4 == 0) || (pos % 4 == 1);
        case 2:  return (pos % 2 == 0) || (pos % 4 == 1);
        case 1:  return true;
        default: return false;
        }
    }
    // 3/4 (barTicks == 12)
    switch (d) {
    case 12: return pos == 0;
    case 8:  return pos == 0 || pos == 4;
    case 6:  return pos == 0 || pos == 2 || pos == 4 || pos == 6;
    case 4:  return (pos % 4 == 0) || pos == 2 || pos == 6;
    case 3:  return (pos % 4 == 0) || (pos % 4 == 1);
    case 2:  return (pos % 2 == 0) || (pos % 4 == 1);
    case 1:  return true;
    default: return false;
    }
}

bool validRestDur(int pos, int d, int barTicks, bool fullBar) noexcept
{
    if (d <= 0 || pos + d > barTicks)
        return false;
    if (barTicks == 16) {
        switch (d) {
        case 16: return pos == 0 && fullBar;
        case 8:  return pos == 0 || pos == 8;
        case 4:  return pos % 4 == 0;
        case 3:  return pos % 4 == 0;
        case 2:  return pos % 2 == 0;
        case 1:  return true;
        default: return false;
        }
    }
    // 3/4 (barTicks == 12)
    switch (d) {
    case 12: return pos == 0 && fullBar;
    case 8:  return pos == 0;
    case 4:  return pos % 4 == 0;
    case 3:  return pos % 4 == 0;
    case 2:  return pos % 2 == 0;
    case 1:  return true;
    default: return false;
    }
}

// Provably minimal-tie / minimal-rest decomposition of [start, end) inside one bar.
std::vector<int> decomposeBarSpan(int start, int end, int barTicks, bool isRest)
{
    constexpr int kInf = 1'000'000'000;
    const bool fullBar = (start == 0 && end == barTicks);
    std::array<int, 17> cost{};
    std::array<int, 17> pick{};
    cost.fill(kInf);
    pick.fill(0);
    cost[static_cast<std::size_t>(end)] = 0;

    for (int p = end - 1; p >= start; --p) {
        int best = kInf;
        int bestD = 1;
        for (int d : {16, 12, 8, 6, 4, 3, 2, 1}) {
            if (p + d > end)
                continue;
            const bool ok = isRest ? validRestDur(p, d, barTicks, fullBar)
                                   : validNoteDur(p, d, barTicks);
            if (!ok)
                continue;
            const int rem = cost[static_cast<std::size_t>(p + d)];
            if (rem >= kInf)
                continue;
            int stepCost = 1000;
            const int next = p + d;
            if (next < end) {
                if (barTicks == 16 && next == 8)
                    stepCost -= 45;
                if (next % 4 == 0)
                    stepCost -= 25;
                else if (next % 2 == 0)
                    stepCost -= 8;
            }
            if (isRest && d == 3)
                stepCost += 12;
            if (!isRest && p % 4 == 0)
                stepCost -= d;
            const int total = stepCost + rem;
            if (total < best) {
                best = total;
                bestD = d;
            }
        }
        cost[static_cast<std::size_t>(p)] = best;
        pick[static_cast<std::size_t>(p)] = bestD;
    }

    std::vector<int> lengths;
    for (int p = start; p < end;) {
        const int d = std::max(1, pick[static_cast<std::size_t>(p)]);
        lengths.push_back(d);
        p += d;
    }
    return lengths;
}

struct QNote {
    int start = 0;
    int end = 1;
    int stringNumber = 1;
    int fret = 0;
    int midi = 0;
    int openMidi = 0;
    Technique technique = Technique::None;
    std::size_t order = 0;
    int voiceIdx = 0; // 0 = upper, 1 = lower
};

struct VoiceAttack {
    int start = 0;
    int end = 1;
    std::vector<Voice> voices;
};

void appendVoiceEvents(std::vector<Bar>& bars,
                       const std::vector<VoiceAttack>& attacks,
                       int barTicks,
                       int voiceIdx)
{
    if (attacks.empty())
        return;

    const int numBars = static_cast<int>(bars.size());
    auto targetVec = [&](int b) -> std::vector<Event>& {
        return voiceIdx == 0 ? bars[static_cast<std::size_t>(b)].upper
                             : bars[static_cast<std::size_t>(b)].lower;
    };

    // Determine which bars contain at least one sounding note for Voice 2.
    std::vector<bool> barActive(static_cast<std::size_t>(numBars), voiceIdx == 0);
    if (voiceIdx == 1) {
        for (const auto& a : attacks) {
            const int b0 = a.start / barTicks;
            const int b1 = (a.end - 1) / barTicks;
            for (int b = b0; b <= b1 && b < numBars; ++b)
                barActive[static_cast<std::size_t>(b)] = true;
        }
    }

    auto emitRests = [&](int from, int until) {
        int cur = from;
        while (cur < until) {
            const int b = cur / barTicks;
            const int barEnd = (b + 1) * barTicks;
            const int segEnd = std::min(until, barEnd);
            if (b < numBars && barActive[static_cast<std::size_t>(b)]) {
                const int localStart = cur - b * barTicks;
                const int localEnd = segEnd - b * barTicks;
                auto& dst = targetVec(b);
                int pos = localStart;
                for (int len : decomposeBarSpan(localStart, localEnd, barTicks, true)) {
                    dst.push_back({pos, len, {}, false, false});
                    pos += len;
                }
            }
            cur = segEnd;
        }
    };

    auto emitNote = [&](int from, int until, const std::vector<Voice>& voices) {
        // Dead notes are percussive and never sustain across tied continuations.
        std::vector<Voice> sustainVoices;
        sustainVoices.reserve(voices.size());
        for (const auto& v : voices) {
            if (!v.isDead())
                sustainVoices.push_back(v);
        }
        if (sustainVoices.empty()) {
            // Pure dead-note attack: keep as a single un-tied rhythmic slot within its bar.
            const int b = from / barTicks;
            const int localStart = from - b * barTicks;
            const int localEnd = std::min(until, (b + 1) * barTicks) - b * barTicks;
            const auto parts = decomposeBarSpan(localStart, localEnd, barTicks, false);
            const int firstLen = parts.empty() ? 1 : parts.front();
            targetVec(b).push_back({localStart, firstLen, voices, false, false});
            if (from + firstLen < until)
                emitRests(from + firstLen, until);
            return;
        }

        int cur = from;
        while (cur < until) {
            const int b = cur / barTicks;
            const int barEnd = (b + 1) * barTicks;
            const int segEnd = std::min(until, barEnd);
            const int localStart = cur - b * barTicks;
            const int localEnd = segEnd - b * barTicks;
            auto& dst = targetVec(b);
            int pos = localStart;
            for (int len : decomposeBarSpan(localStart, localEnd, barTicks, false)) {
                const bool isContinued = (b * barTicks + pos) > from;
                const bool isTiedOut = (b * barTicks + pos + len) < until;
                const auto& segVoices = isContinued ? sustainVoices : voices;
                dst.push_back({pos, len, segVoices, isContinued, isTiedOut});
                pos += len;
            }
            cur = segEnd;
        }
    };

    int cursor = 0;
    for (std::size_t i = 0; i < attacks.size(); ++i) {
        const auto& a = attacks[i];
        if (a.start > cursor)
            emitRests(cursor, a.start);
        const int clampedEnd = (i + 1 < attacks.size()) ? std::min(a.end, attacks[i + 1].start) : a.end;
        const int actualEnd = std::max(a.start + 1, clampedEnd);
        emitNote(a.start, actualEnd, a.voices);
        cursor = actualEnd;
    }
    const int totalTicks = numBars * barTicks;
    if (cursor < totalTicks)
        emitRests(cursor, totalTicks);
}

std::vector<Bar> measures(const PrintedScore& score)
{
    const int barTicks = score.beatsPerBar * 4;
    const double ticksPerSec = static_cast<double>(score.bpm) / 15.0;
    const int stringCount = static_cast<int>(score.openMidi.size());

    struct RawNote {
        double onsetSec = 0.0;
        double offsetSec = 0.0;
        int str = 1;
        int fret = 0;
        int midi = 0;
        int openMidi = 0;
        int chord = 0;
        Technique technique = Technique::None;
        std::size_t order = 0;
    };

    std::vector<RawNote> raw;
    raw.reserve(score.notes.size());
    for (std::size_t idx = 0; idx < score.notes.size(); ++idx) {
        const auto& note = score.notes[idx];
        if (!note.position)
            continue;
        const auto [str, fret] = *note.position;
        if (str < 1 || str > stringCount || fret < 0 || fret > 24 ||
            !std::isfinite(note.onsetSec) || !std::isfinite(note.offsetSec) ||
            note.onsetSec < 0.0 || note.offsetSec <= note.onsetSec || note.offsetSec > 3600.0)
            throw std::invalid_argument("Invalid note in the score.");
        const int open = score.openMidi[static_cast<std::size_t>(str - 1)];
        raw.push_back({note.onsetSec, note.offsetSec, str, fret, open + fret, open,
                       note.chord, parseTechnique(note.technique), idx});
    }
    if (raw.empty())
        throw std::invalid_argument("There are no notes to print.");

    std::stable_sort(raw.begin(), raw.end(), [](const RawNote& a, const RawNote& b) {
        if (a.onsetSec != b.onsetSec)
            return a.onsetSec < b.onsetSec;
        return a.order < b.order;
    });

    const double first = score.keepLeadIn ? 0.0 : raw.front().onsetSec;
    std::vector<QNote> notes;
    notes.reserve(raw.size());

    int activeChord = -1;
    double chordAnchorSec = -1.0;
    int chordStartTick = 0;
    unsigned chordStrings = 0;
    std::map<int, unsigned> occupiedAtTick;

    for (const auto& rn : raw) {
        const unsigned strBit = 1u << static_cast<unsigned>(rn.str);
        int startTick = static_cast<int>(std::llround((rn.onsetSec - first) * ticksPerSec));
        if (startTick < 0)
            startTick = 0;

        const bool joinsExplicitChord =
            rn.chord > 0 && rn.chord == activeChord &&
            (rn.onsetSec - chordAnchorSec) <= 0.15 &&
            (chordStrings & strBit) == 0 &&
            (occupiedAtTick[chordStartTick] & strBit) == 0;

        if (joinsExplicitChord) {
            startTick = chordStartTick;
        } else {
            while ((occupiedAtTick[startTick] & strBit) != 0)
                ++startTick;
            activeChord = rn.chord;
            chordAnchorSec = rn.onsetSec;
            chordStartTick = startTick;
            chordStrings = 0;
        }
        chordStrings |= strBit;
        occupiedAtTick[startTick] |= strBit;

        const int rawEnd = static_cast<int>(std::llround((rn.offsetSec - first) * ticksPerSec));
        const int rawDur = static_cast<int>(std::llround((rn.offsetSec - rn.onsetSec) * ticksPerSec));
        int endTick = rawEnd > startTick ? rawEnd : (startTick + std::max(1, rawDur));
        if (endTick <= startTick)
            endTick = startTick + 1;

        notes.push_back({startTick, endTick, rn.str, rn.fret, rn.midi, rn.openMidi,
                         rn.technique, rn.order, 0});
    }

    std::stable_sort(notes.begin(), notes.end(), [](const QNote& a, const QNote& b) {
        if (a.start != b.start)
            return a.start < b.start;
        if (a.stringNumber != b.stringNumber)
            return a.stringNumber < b.stringNumber;
        return a.order < b.order;
    });

    // Enforce physical guitar constraint: a string cannot sustain past its own next attack.
    std::array<int, 8> lastOnString{};
    lastOnString.fill(-1);
    for (int i = 0; i < static_cast<int>(notes.size()); ++i) {
        auto& curr = notes[static_cast<std::size_t>(i)];
        const int prevIdx = lastOnString[static_cast<std::size_t>(curr.stringNumber)];
        if (prevIdx >= 0) {
            auto& prev = notes[static_cast<std::size_t>(prevIdx)];
            if (prev.end > curr.start)
                prev.end = std::max(prev.start + 1, curr.start);
        }
        lastOnString[static_cast<std::size_t>(curr.stringNumber)] = i;
    }

    // Build onset groups so we can clean awkward 1-sixteenth trailing micro-gaps
    // and identify genuine polyphonic ringing overlaps.
    struct OnsetGroup {
        int start = 0;
        std::vector<std::size_t> indices;
        int maxEnd = 0;
        int minEnd = 0;
    };
    std::vector<OnsetGroup> groups;
    for (std::size_t i = 0; i < notes.size(); ++i) {
        if (groups.empty() || groups.back().start != notes[i].start) {
            groups.push_back({notes[i].start, {i}, notes[i].end, notes[i].end});
        } else {
            groups.back().indices.push_back(i);
            groups.back().maxEnd = std::max(groups.back().maxEnd, notes[i].end);
            groups.back().minEnd = std::min(groups.back().minEnd, notes[i].end);
        }
    }

    // Clean up 1-sixteenth trailing micro-gaps on non-standard durations (e.g. 7->8 half,
    // 11->12 dotted half, 15->16 whole) when ending right before a silent beat/bar boundary.
    for (std::size_t gi = 0; gi < groups.size(); ++gi) {
        const int nextGroupStart = (gi + 1 < groups.size())
            ? groups[gi + 1].start
            : std::numeric_limits<int>::max();
        for (std::size_t idx : groups[gi].indices) {
            auto& n = notes[idx];
            if (n.technique == Technique::DeadNote) {
                const int barEnd = ((n.start / barTicks) + 1) * barTicks;
                n.end = std::min(n.end, barEnd);
                continue;
            }
            const int dur = n.end - n.start;
            if (!isStandardDuration(dur) && isStandardDuration(dur + 1) &&
                ((n.end + 1) % 4 == 0) &&
                (n.start / barTicks == n.end / barTicks) &&
                n.end + 1 <= nextGroupStart) {
                // Verify no earlier attack on the same string blocks the +1 tick extension.
                bool sameStringClear = true;
                for (std::size_t j = idx + 1; j < notes.size(); ++j) {
                    if (notes[j].stringNumber == n.stringNumber) {
                        sameStringClear = (notes[j].start >= n.end + 1);
                        break;
                    }
                }
                if (sameStringClear)
                    n.end += 1;
            }
        }
        // Recompute group min/max end after snapping.
        groups[gi].maxEnd = 0;
        groups[gi].minEnd = std::numeric_limits<int>::max();
        for (std::size_t idx : groups[gi].indices) {
            groups[gi].maxEnd = std::max(groups[gi].maxEnd, notes[idx].end);
            groups[gi].minEnd = std::min(groups[gi].minEnd, notes[idx].end);
        }
        // If a chord has slightly staggered releases with no intervening attack, unify the chord.
        if (groups[gi].indices.size() > 1 && groups[gi].maxEnd <= nextGroupStart) {
            int pitchedMaxEnd = 0;
            for (std::size_t idx : groups[gi].indices) {
                if (notes[idx].technique != Technique::DeadNote)
                    pitchedMaxEnd = std::max(pitchedMaxEnd, notes[idx].end);
            }
            if (pitchedMaxEnd > 0) {
                for (std::size_t idx : groups[gi].indices) {
                    if (notes[idx].technique != Technique::DeadNote)
                        notes[idx].end = pitchedMaxEnd;
                }
                groups[gi].maxEnd = pitchedMaxEnd;
                groups[gi].minEnd = pitchedMaxEnd;
            }
        }
    }

    int maxEndTick = 1;
    for (const auto& n : notes)
        maxEndTick = std::max(maxEndTick, n.end);
    const int numBars = std::max(1, (maxEndTick + barTicks - 1) / barTicks);

    // Detect genuine polyphonic ringing overlaps (ignoring tiny 1-sixteenth finger bleed).
    std::vector<bool> isSustainer(notes.size(), false);
    std::vector<double> overlappedAvgStr(notes.size(), 0.0);
    std::vector<bool> barPolyphonic(static_cast<std::size_t>(numBars), false);

    for (std::size_t gi = 0; gi < groups.size(); ++gi) {
        for (std::size_t idx : groups[gi].indices) {
            const auto& n = notes[idx];
            if (n.technique == Technique::DeadNote)
                continue;
            double strSum = 0.0;
            int strCount = 0;
            bool genuine = false;
            for (std::size_t gj = gi + 1; gj < groups.size() && groups[gj].start < n.end; ++gj) {
                const int overlap = n.end - groups[gj].start;
                if (overlap >= 2 || (n.end >= groups[gj].maxEnd && (n.end - n.start) >= 4)) {
                    genuine = true;
                    for (std::size_t jIdx : groups[gj].indices) {
                        strSum += static_cast<double>(notes[jIdx].stringNumber);
                        ++strCount;
                    }
                    const int b0 = groups[gj].start / barTicks;
                    const int b1 = (groups[gj].maxEnd - 1) / barTicks;
                    for (int b = b0; b <= b1 && b < numBars; ++b)
                        barPolyphonic[static_cast<std::size_t>(b)] = true;
                }
            }
            if (genuine) {
                isSustainer[idx] = true;
                overlappedAvgStr[idx] = strCount > 0 ? (strSum / static_cast<double>(strCount)) : 3.5;
                const int b0 = n.start / barTicks;
                const int b1 = (n.end - 1) / barTicks;
                for (int b = b0; b <= b1 && b < numBars; ++b)
                    barPolyphonic[static_cast<std::size_t>(b)] = true;
            }
        }
    }

    // Assign notes to Voice 0 (upper) and Voice 1 (lower) so overlapping ringing
    // durations stay intact without cluttering homophonic measures.
    int upperEnd = 0;
    int lowerEnd = 0;
    int upperActiveStr = 1;
    int lowerActiveStr = stringCount;

    for (std::size_t gi = 0; gi < groups.size(); ++gi) {
        const auto& g = groups[gi];
        const int b = g.start / barTicks;
        const bool activePoly = barPolyphonic[static_cast<std::size_t>(b)] ||
                                upperEnd > g.start || lowerEnd > g.start;

        if (!activePoly) {
            const int nextStart = (gi + 1 < groups.size())
                ? groups[gi + 1].start
                : std::numeric_limits<int>::max();
            for (std::size_t idx : g.indices) {
                auto& n = notes[idx];
                // Trim tiny 1-sixteenth bleed in homophonic passages.
                if (n.end > nextStart)
                    n.end = std::max(n.start + 1, nextStart);
                n.voiceIdx = 0;
                upperEnd = std::max(upperEnd, n.end);
                upperActiveStr = n.stringNumber;
            }
            continue;
        }

        const bool upperBusy = upperEnd > g.start;
        const bool lowerBusy = lowerEnd > g.start;

        if (!upperBusy && !lowerBusy) {
            std::vector<std::size_t> sust;
            std::vector<std::size_t> moving;
            for (std::size_t idx : g.indices) {
                if (isSustainer[idx])
                    sust.push_back(idx);
                else
                    moving.push_back(idx);
            }
            if (!sust.empty()) {
                double sustStr = 0.0;
                double refStr = 0.0;
                for (std::size_t idx : sust) {
                    sustStr += static_cast<double>(notes[idx].stringNumber);
                    refStr += overlappedAvgStr[idx];
                }
                sustStr /= static_cast<double>(sust.size());
                refStr /= static_cast<double>(sust.size());
                if (!moving.empty()) {
                    double movStr = 0.0;
                    for (std::size_t idx : moving)
                        movStr += static_cast<double>(notes[idx].stringNumber);
                    refStr = movStr / static_cast<double>(moving.size());
                }
                // Higher stringNumber = lower pitch (bass -> Voice 1 / lower).
                const int sustVoice = (sustStr >= refStr) ? 1 : 0;
                const int movVoice = 1 - sustVoice;
                for (std::size_t idx : sust)
                    notes[idx].voiceIdx = sustVoice;
                for (std::size_t idx : moving)
                    notes[idx].voiceIdx = movVoice;
            } else {
                for (std::size_t idx : g.indices)
                    notes[idx].voiceIdx = 0;
            }
        } else if (lowerBusy && !upperBusy) {
            for (std::size_t idx : g.indices)
                notes[idx].voiceIdx = 0;
        } else if (upperBusy && !lowerBusy) {
            for (std::size_t idx : g.indices)
                notes[idx].voiceIdx = 1;
        } else {
            // Both voices busy (e.g. 3+ string arpeggio): preserve the bass/upper anchor
            // by routing higher strings to upper and lower strings to lower.
            for (std::size_t idx : g.indices) {
                const int s = notes[idx].stringNumber;
                if (s < lowerActiveStr)
                    notes[idx].voiceIdx = 0;
                else if (s > upperActiveStr)
                    notes[idx].voiceIdx = 1;
                else
                    notes[idx].voiceIdx = (upperEnd <= lowerEnd) ? 0 : 1;
            }
        }

        // Update active voice end cursors and string anchors.
        for (std::size_t idx : g.indices) {
            const auto& n = notes[idx];
            if (n.voiceIdx == 0) {
                upperEnd = std::max(upperEnd, n.end);
                upperActiveStr = n.stringNumber;
            } else {
                lowerEnd = std::max(lowerEnd, n.end);
                lowerActiveStr = n.stringNumber;
            }
        }
    }

    // Build monophonic attack streams for Voice 0 and Voice 1.
    std::array<std::vector<VoiceAttack>, 2> streams;
    for (const auto& n : notes) {
        auto& st = streams[static_cast<std::size_t>(n.voiceIdx)];
        Voice v{n.stringNumber, n.fret, n.midi, n.openMidi, n.technique};
        if (st.empty() || st.back().start != n.start) {
            st.push_back({n.start, n.end, {v}});
        } else {
            st.back().end = std::max(st.back().end, n.end);
            st.back().voices.push_back(v);
        }
    }

    // Recompute numBars in case minor trimming changed the final end tick.
    int finalEnd = 1;
    for (const auto& st : streams) {
        for (const auto& a : st)
            finalEnd = std::max(finalEnd, a.end);
    }
    const int finalBars = std::max(1, (finalEnd + barTicks - 1) / barTicks);
    std::vector<Bar> bars(static_cast<std::size_t>(finalBars));

    appendVoiceEvents(bars, streams[0], barTicks, 0);
    appendVoiceEvents(bars, streams[1], barTicks, 1);
    return bars;
}

// Compute per-column geometry & weighted spacing for one measure so no fret,
// accidental, dot, tie, slur, slide, bend, chord symbol, or PM mark collides.
struct MeasureLayout {
    std::vector<int> ticks;
    std::vector<double> leftNeed;
    std::vector<double> rightNeed;
    std::vector<double> minGap;
    std::vector<double> weights;
    double leftPad = 14.0;
    double rightPad = 12.0;
    double minWidth = 96.0;

    std::size_t columnOf(int tick) const noexcept
    {
        const auto it = std::lower_bound(ticks.begin(), ticks.end(), tick);
        return static_cast<std::size_t>(it - ticks.begin());
    }
};

std::vector<Voice> collectAttackVoicesAtTick(const Bar& bar, int tick)
{
    std::vector<Voice> out;
    auto collect = [&](const std::vector<Event>& evs) {
        for (const auto& e : evs) {
            if (e.start == tick && !e.continued) {
                for (const auto& v : e.voices)
                    out.push_back(v);
            }
        }
    };
    collect(bar.upper);
    collect(bar.lower);
    return out;
}

bool barHasPalmMute(const Bar& bar)
{
    auto check = [](const std::vector<Event>& evs) {
        return std::any_of(evs.begin(), evs.end(), [](const Event& e) {
            return !e.continued && eventHasPalmMute(e);
        });
    };
    return check(bar.upper) || check(bar.lower);
}

bool barHasVibrato(const Bar& bar)
{
    auto check = [](const std::vector<Event>& evs) {
        return std::any_of(evs.begin(), evs.end(), [](const Event& e) {
            return !e.continued && eventHasVibrato(e);
        });
    };
    return check(bar.upper) || check(bar.lower);
}

bool barHasSimultaneousPmAndVibrato(const Bar& bar)
{
    std::vector<int> ticks;
    for (const auto& e : bar.upper)
        ticks.push_back(e.start);
    for (const auto& e : bar.lower)
        ticks.push_back(e.start);
    std::sort(ticks.begin(), ticks.end());
    ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
    for (int t : ticks) {
        const auto voices = collectAttackVoicesAtTick(bar, t);
        bool pm = false;
        bool vib = false;
        for (const auto& v : voices) {
            if (v.technique == Technique::PalmMute)
                pm = true;
            if (v.technique == Technique::Vibrato)
                vib = true;
        }
        if (pm && vib)
            return true;
    }
    return false;
}

MeasureLayout computeMeasureLayout(const Bar& bar, int barTicks, bool showStaff, int measureNumber)
{
    MeasureLayout layout;
    for (const auto& e : bar.upper)
        layout.ticks.push_back(e.start);
    for (const auto& e : bar.lower)
        layout.ticks.push_back(e.start);
    std::sort(layout.ticks.begin(), layout.ticks.end());
    layout.ticks.erase(std::unique(layout.ticks.begin(), layout.ticks.end()), layout.ticks.end());
    if (layout.ticks.empty())
        layout.ticks.push_back(0);

    const std::size_t n = layout.ticks.size();
    layout.leftNeed.assign(n, 4.0);
    layout.rightNeed.assign(n, 4.0);

    // Track measure-scoped accidentals chronologically to reserve space left of sharps/naturals.
    std::map<int, bool> sharp;
    std::vector<bool> colHasPm(n, false);
    std::vector<double> colChordWidth(n, 0.0);

    for (std::size_t c = 0; c < n; ++c) {
        const int tick = layout.ticks[c];
        const auto inspectEvent = [&](const Event& e) {
            if (e.voices.empty()) {
                layout.leftNeed[c] = std::max(layout.leftNeed[c], 4.0);
                layout.rightNeed[c] = std::max(layout.rightNeed[c],
                    (e.length == 3 || e.length == 6 || e.length == 12) ? 9.0 : 5.0);
                return;
            }
            const bool dotted = (e.length == 3 || e.length == 6 || e.length == 12);
            if (!e.continued && eventHasPalmMute(e))
                colHasPm[c] = true;
            for (const auto& v : e.voices) {
                const double hw = voiceHalfWidth(v, e.continued);
                layout.leftNeed[c] = std::max(layout.leftNeed[c], hw);
                double r = hw;
                if (dotted)
                    r = std::max(r, 7.5);
                if (!e.continued) {
                    switch (v.technique) {
                    case Technique::HammerOn:
                    case Technique::PullOff:
                        // Reserve generous room for curved slur + centered h/p label.
                        r = std::max(r, hw + 10.5);
                        break;
                    case Technique::SlideUp:
                    case Technique::SlideDown:
                        // Reserve room for crisp diagonal slide stroke.
                        r = std::max(r, hw + 9.5);
                        break;
                    case Technique::Bend:
                        // Bend arrow (5.4pt) + "b" label (~3.4pt) + clearance.
                        r = std::max(r, hw + 11.2);
                        break;
                    case Technique::Vibrato:
                        r = std::max(r, hw + 6.5);
                        break;
                    case Technique::None:
                    case Technique::PalmMute:
                    case Technique::DeadNote:
                        break;
                    }
                }
                if (e.tied)
                    r = std::max(r, hw + 5.0);
                layout.rightNeed[c] = std::max(layout.rightNeed[c], r);

                if (showStaff && !v.isDead()) {
                    const int pos = step(v.midi);
                    const bool raised = pitchNames[pitchClass(v.midi)][1] == '#';
                    if (e.continued) {
                        sharp[pos] = raised;
                    } else {
                        if (sharp[pos] != raised)
                            layout.leftNeed[c] = std::max(layout.leftNeed[c], 12.5);
                        sharp[pos] = raised;
                    }
                }
            }
            if (showStaff && e.voices.size() > 1) {
                std::vector<int> steps;
                for (const auto& v : e.voices)
                    steps.push_back(staffStepForVoice(v));
                std::sort(steps.begin(), steps.end());
                for (std::size_t k = 1; k < steps.size(); ++k) {
                    if (steps[k] == steps[k - 1] + 1) {
                        layout.rightNeed[c] = std::max(layout.rightNeed[c], 10.5);
                        break;
                    }
                }
            }
        };

        for (const auto& e : bar.upper) {
            if (e.start == tick)
                inspectEvent(e);
        }
        for (const auto& e : bar.lower) {
            if (e.start == tick)
                inspectEvent(e);
        }

        const auto atk = collectAttackVoicesAtTick(bar, tick);
        const auto sym = chordName(atk);
        if (!sym.empty()) {
            colChordWidth[c] = static_cast<double>(sym.size()) * 5.6 + 3.0;
        }
    }

    // Reserve enough left padding so measure number never collides with beat-1 chord symbol.
    const double barNumRight = 1.0 + static_cast<double>(to_string(measureNumber).size()) * 4.0;
    layout.leftPad = std::max(13.0, layout.leftNeed[0] + 4.5);
    if (colChordWidth[0] > 0.0)
        layout.leftPad = std::max(layout.leftPad, barNumRight + 7.5);
    if (colHasPm[0])
        layout.leftPad = std::max(layout.leftPad, 8.0);

    layout.rightPad = std::max(10.0, layout.rightNeed[n - 1] + 5.0);
    if (colChordWidth[n - 1] > 0.0)
        layout.rightPad = std::max(layout.rightPad, colChordWidth[n - 1] - 2.0);

    layout.minGap.assign(n > 0 ? n - 1 : 0, 0.0);
    layout.weights.assign(n, 1.0);

    double gapSum = 0.0;
    for (std::size_t c = 0; c < n; ++c) {
        const int dt = (c + 1 < n ? layout.ticks[c + 1] : barTicks) - layout.ticks[c];
        const double durWeight = 0.75 + 0.60 * std::pow(static_cast<double>(std::max(1, dt)), 0.62);
        layout.weights[c] = durWeight;
        if (c + 1 < n) {
            const double contentGap = layout.rightNeed[c] + layout.leftNeed[c + 1] + 4.5;
            // Allow a four-bar phrase on a line when the actual glyphs fit.
            // Sparse systems still expand to the printable width below.
            const double musicalGap = 8.5 + 4.7 * std::pow(static_cast<double>(std::max(1, dt)), 0.58);
            double gap = std::max(contentGap, musicalGap);
            if (colChordWidth[c] > 0.0 && colChordWidth[c + 1] > 0.0)
                gap = std::max(gap, colChordWidth[c] + 4.0);
            if (colHasPm[c] && !colHasPm[c + 1] && c + 2 < n && colHasPm[c + 2])
                gap = std::max(gap, 13.0);
            layout.minGap[c] = gap;
            gapSum += gap;
        }
    }

    const int tailTicks = std::max(1, barTicks - layout.ticks.back());
    const double tailMusical = 11.0 + 5.2 * std::pow(static_cast<double>(tailTicks), 0.58);
    layout.rightPad = std::max(layout.rightPad, tailMusical);
    layout.minWidth = std::max(96.0, layout.leftPad + gapSum + layout.rightPad);
    return layout;
}

std::vector<double> computeColumnPositions(const MeasureLayout& layout, double x, double width)
{
    const std::size_t n = layout.ticks.size();
    std::vector<double> cx(n, x + layout.leftPad);
    if (n <= 1) {
        if (n == 1 && layout.ticks[0] == 0) {
            // Keep whole-bar single event gracefully anchored near left or centered if rest.
            cx[0] = x + layout.leftPad;
        }
        return cx;
    }

    double baseSpan = layout.leftPad + layout.rightPad;
    for (double g : layout.minGap)
        baseSpan += g;

    const double surplus = std::max(0.0, width - baseSpan);
    double totalWeight = 0.0;
    for (double w : layout.weights)
        totalWeight += w;
    if (totalWeight <= 0.0)
        totalWeight = 1.0;

    double curX = x + layout.leftPad;
    cx[0] = curX;
    for (std::size_t c = 0; c + 1 < n; ++c) {
        const double extra = surplus * (layout.weights[c] / totalWeight);
        curX += layout.minGap[c] + extra;
        cx[c + 1] = curX;
    }
    return cx;
}

struct SameStringTarget {
    bool found = false;
    int anchorTick = 0;
    bool anchorContinued = false;
    int targetTick = 0;
    Voice targetVoice{};
};

SameStringTarget findSameStringTarget(const Bar& bar, int sourceTick, int strNum)
{
    SameStringTarget result;
    result.anchorTick = sourceTick;

    // Collect all events in the bar that contain a voice on strNum after sourceTick.
    struct Hit {
        int start = 0;
        bool continued = false;
        Voice voice{};
    };
    std::vector<Hit> hits;
    auto scan = [&](const std::vector<Event>& evs) {
        for (const auto& e : evs) {
            if (e.start <= sourceTick)
                continue;
            for (const auto& v : e.voices) {
                if (v.stringNumber == strNum)
                    hits.push_back({e.start, e.continued, v});
            }
        }
    };
    scan(bar.upper);
    scan(bar.lower);
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        return a.start < b.start;
    });

    for (const auto& h : hits) {
        if (h.continued) {
            result.anchorTick = h.start;
            result.anchorContinued = true;
            continue;
        }
        result.found = true;
        result.targetTick = h.start;
        result.targetVoice = h.voice;
        return result;
    }
    return result;
}

struct SystemExtents {
    int staffTopPad = 0;    // extra vertical space above staff for very high notes
    int staffBottomPad = 0; // extra vertical space below staff for low Voice-2 stems
    int tabStemUpPad = 0;   // space above TAB for Voice-1 upward stems in tabs-only dual-voice
    int aboveLanePad = 0;   // space above TAB (or above tabStemUpPad) for PM / vibrato
    bool hasPm = false;
    bool hasVib = false;
    bool pmVibStack = false;
};

SystemExtents measureSystemExtents(const std::vector<Bar>& bars,
                                   std::size_t startIdx,
                                   std::size_t count,
                                   bool showStaff)
{
    SystemExtents ext;
    double highestAboveStaff = 0.0; // negative offset above `staff`
    double lowestBelowStaff = 24.0; // positive offset below `staff`

    for (std::size_t k = 0; k < count; ++k) {
        const auto& bar = bars[startIdx + k];
        if (barHasPalmMute(bar))
            ext.hasPm = true;
        if (barHasVibrato(bar))
            ext.hasVib = true;
        if (barHasSimultaneousPmAndVibrato(bar))
            ext.pmVibStack = true;
        if (!showStaff && bar.hasLower())
            ext.tabStemUpPad = 18;

        if (showStaff) {
            auto inspectVoice = [&](const std::vector<Event>& evs, bool stemUp) {
                for (const auto& e : evs) {
                    if (e.voices.empty())
                        continue;
                    double minY = 1000.0;
                    double maxY = -1000.0;
                    for (const auto& v : e.voices) {
                        const double relY = 3.0 * static_cast<double>(45 - staffStepForVoice(v));
                        minY = std::min(minY, relY);
                        maxY = std::max(maxY, relY);
                    }
                    highestAboveStaff = std::min(highestAboveStaff, minY);
                    lowestBelowStaff = std::max(lowestBelowStaff, maxY);
                    if (e.length < 16) {
                        if (stemUp)
                            highestAboveStaff = std::min(highestAboveStaff, minY - 20.0);
                        else
                            lowestBelowStaff = std::max(lowestBelowStaff, maxY + 20.0);
                    }
                }
            };
            inspectVoice(bar.upper, true);
            inspectVoice(bar.lower, false);
        }
    }

    if (ext.hasPm && ext.pmVibStack)
        ext.aboveLanePad = 16;
    else if (ext.hasPm || ext.hasVib)
        ext.aboveLanePad = 10;

    if (showStaff) {
        if (highestAboveStaff < -24.0)
            ext.staffTopPad = static_cast<int>(std::ceil(-24.0 - highestAboveStaff));
        if (lowestBelowStaff > 52.0)
            ext.staffBottomPad = static_cast<int>(std::ceil(lowestBelowStaff - 52.0));
    }
    return ext;
}

void drawMeasure(Page& page,
                 const Bar& bar,
                 const MeasureLayout& layout,
                 double x,
                 double width,
                 int staff,
                 int tab,
                 int strings,
                 int barTicks,
                 bool showStaff,
                 int number,
                 const SystemExtents& ext)
{
    const int totalAbove = ext.tabStemUpPad + ext.aboveLanePad;
    const double bottom = tab + stringSpace * (strings - 1);
    const double middle = showStaff ? static_cast<double>(staff + 12) : (tab + bottom) / 2.0;

    page.label(to_string(number), x + 1.0,
               showStaff ? static_cast<double>(staff - 11) : static_cast<double>(tab - 11 - totalAbove), 6.5);

    const auto colX = computeColumnPositions(layout, x, width);
    const auto xOf = [&](int tick) -> double {
        const auto idx = layout.columnOf(tick);
        return idx < colX.size() ? colX[idx] : (x + width);
    };

    const bool dualVoice = bar.hasLower();

    // Compute per-beat beam Y levels for each voice.
    auto computeBeamLevels = [&](const std::vector<Event>& evs, bool stemUp) {
        std::array<double, 4> levels{};
        const double defaultY = showStaff
            ? (stemUp ? static_cast<double>(staff - 10) : static_cast<double>(staff + 36))
            : (stemUp ? static_cast<double>(tab - 18) : (bottom + 20.0));
        levels.fill(defaultY);
        if (!showStaff)
            return levels;
        for (const auto& e : evs) {
            if (e.voices.empty() || e.length >= 4)
                continue;
            auto& beamY = levels[static_cast<std::size_t>(e.start / 4)];
            for (const auto& v : e.voices) {
                const double noteY = static_cast<double>(staff + 3 * (45 - staffStepForVoice(v)));
                if (stemUp)
                    beamY = std::min(beamY, noteY - 19.0);
                else
                    beamY = std::max(beamY, noteY + 19.0);
            }
        }
        return levels;
    };

    const auto upperBeams = computeBeamLevels(bar.upper, showStaff ? true : dualVoice);
    const auto lowerBeams = computeBeamLevels(bar.lower, false);

    // Build fast lookup of events by (voiceIdx, tick) so columns draw in chronological order.
    std::map<int, std::size_t> upperAtTick;
    std::map<int, std::size_t> lowerAtTick;
    for (std::size_t i = 0; i < bar.upper.size(); ++i)
        upperAtTick[bar.upper[i].start] = i;
    for (std::size_t i = 0; i < bar.lower.size(); ++i)
        lowerAtTick[bar.lower[i].start] = i;

    // Compute per-tick horizontal shift for Voice 2 when Voice 1 and Voice 2 share close pitches on staff.
    std::map<int, double> lowerShiftByTick;
    if (showStaff && dualVoice) {
        for (const auto& [tick, uIdx] : upperAtTick) {
            const auto lIt = lowerAtTick.find(tick);
            if (lIt == lowerAtTick.end())
                continue;
            const auto& uEv = bar.upper[uIdx];
            const auto& lEv = bar.lower[lIt->second];
            if (uEv.voices.empty() || lEv.voices.empty())
                continue;
            int minU = 1000;
            int maxL = -1000;
            for (const auto& v : uEv.voices)
                minU = std::min(minU, staffStepForVoice(v));
            for (const auto& v : lEv.voices)
                maxL = std::max(maxL, staffStepForVoice(v));
            if (minU <= maxL + 1)
                lowerShiftByTick[tick] = 6.8;
        }
    }
    const auto voiceShiftFor = [&](int voiceIdx, int tick) -> double {
        if (voiceIdx != 1)
            return 0.0;
        const auto it = lowerShiftByTick.find(tick);
        return it != lowerShiftByTick.end() ? it->second : 0.0;
    };

    // Track staff notehead X coordinates per (tick, stringNumber) for slurs and slides.
    std::map<std::pair<int, int>, std::pair<double, double>> staffHeadPos;
    std::map<int, bool> sharp;

    // 1. Draw chord symbols once per column (combining non-continued pitched voices).
    for (std::size_t c = 0; c < layout.ticks.size(); ++c) {
        const int tick = layout.ticks[c];
        const auto atk = collectAttackVoicesAtTick(bar, tick);
        const auto symbol = chordName(atk);
        if (!symbol.empty()) {
            const double symY = showStaff
                ? static_cast<double>(staff - 34 - ext.staffTopPad)
                : static_cast<double>(tab - 12 - totalAbove);
            page.label(symbol, colX[c] - 4.0, symY, 9.0, 2);
        }
    }

    // 2. Render rests, TAB frets, staff noteheads, stems, beams, flags, and ties.
    auto drawRest = [&](const Event& e, double cx, int voiceIdx, bool sharedRest,
                        const Event* opposite = nullptr) {
        const bool isWholeBarRest = (e.start == 0 && e.length == barTicks);
        const bool dotted = !isWholeBarRest && (e.length == 3 || e.length == 6 || e.length == 12);
        const char* restGlyph =
            (isWholeBarRest || e.length >= 16) ? glyph::rest1 :
            e.length >= 8 ? glyph::rest2 :
            e.length >= 4 ? glyph::rest4 :
            e.length >= 2 ? glyph::rest8 : glyph::rest16;
        const double restX = isWholeBarRest && layout.ticks.size() == 1 ? (x + width * 0.5) : cx;
        double y = 0.0;
        if (showStaff) {
            if (!dualVoice || sharedRest)
                y = middle;
            else
                y = (voiceIdx == 0) ? static_cast<double>(staff + 6) : static_cast<double>(staff + 21);
        } else {
            if (!dualVoice || sharedRest || voiceIdx == 1)
                y = bottom + 12.0;
            else
                y = static_cast<double>(tab - 11);
        }
        if (showStaff && opposite) {
            // Keep both voices on the same beat without printing a quarter
            // rest through a low melody note or an upper bass note.
            for (const auto& v : opposite->voices) {
                const double noteY = staff + 3 * (45 - staffStepForVoice(v));
                y = voiceIdx == 1 ? std::max(y, noteY + 15.0) : std::min(y, noteY - 15.0);
            }
        }
        const double anchorShift = (isWholeBarRest || e.length >= 16) ? static_cast<double>(staffSpace) : 0.0;
        page.music(restGlyph, restX - 3.0, y - anchorShift);
        if (dotted)
            page.music(glyph::dot, restX + 6.0, y - 2.0);
    };

    auto drawVoiceNote = [&](const std::vector<Event>& evs,
                             std::size_t idx,
                             int voiceIdx,
                             bool stemUp,
                             const std::array<double, 4>& beams,
                             double voiceStaffShiftX) {
        const auto& e = evs[idx];
        const double cx = xOf(e.start);
        const double nextX = (idx + 1 < evs.size()) ? xOf(evs[idx + 1].start) : (x + width);
        const bool dotted = (e.length == 3 || e.length == 6 || e.length == 12);

        // Draw TAB fret / dead-note x and ties.
        for (const auto& v : e.voices) {
            const string digits = tabDisplayText(v, e.continued);
            const double y = tab + stringSpace * (v.stringNumber - 1);
            const double hw = voiceHalfWidth(v, e.continued);
            page.out << "q 1 G ";
            page.line(cx - hw, y, cx + hw, y, 2.2);
            page.out << "Q\n";
            page.label(digits, cx, y + (e.continued ? 2.2 : 2.55), e.continued ? 6.3 : 7.8, 2, true);

            if (!v.isDead()) {
                if (e.tied) {
                    const double nextMargin = (idx + 1 < evs.size())
                        ? (voiceHalfWidth(v, true) + 1.0)
                        : 1.5;
                    const double techPad = (!e.continued && v.technique == Technique::Bend) ? 10.2 : 0.0;
                    const double tieStart = cx + hw + 0.8 + techPad;
                    const double tieEnd = nextX - nextMargin;
                    if (tieEnd > tieStart + 1.5)
                        page.tie(tieStart, y + 1.4, tieEnd, false);
                }
                if (e.continued && e.start == 0) {
                    page.tie(x + 1.0, y + 1.4, cx - hw - 0.8, false);
                }
            }
        }

        // Draw Staff noteheads, accidentals, ledger lines, and staff ties.
        double lowY = -1000.0;
        double highY = 1000.0;
        if (showStaff) {
            struct StaffItem {
                int pos = 0;
                int midi = 0;
                int str = 0;
                bool dead = false;
                bool raised = false;
            };
            std::vector<StaffItem> items;
            items.reserve(e.voices.size());
            for (const auto& v : e.voices) {
                items.push_back({
                    staffStepForVoice(v),
                    v.midi,
                    v.stringNumber,
                    v.isDead(),
                    !v.isDead() && pitchNames[pitchClass(v.midi)][1] == '#'
                });
            }
            std::sort(items.begin(), items.end(), [](const StaffItem& a, const StaffItem& b) {
                if (a.pos != b.pos)
                    return a.pos < b.pos;
                if (a.dead != b.dead)
                    return !a.dead && b.dead;
                return a.midi < b.midi;
            });

            int prevPos = -1000;
            bool shifted = false;
            for (std::size_t k = 0; k < items.size(); ++k) {
                const auto& it = items[k];
                const double y = static_cast<double>(staff + 3 * (45 - it.pos));
                // Deduplicate identical (pos, raised, dead) unison heads on staff, but record position for slurs.
                const bool duplicateHead = k > 0 && items[k - 1].pos == it.pos &&
                                           items[k - 1].raised == it.raised &&
                                           items[k - 1].dead == it.dead;
                if (!duplicateHead) {
                    lowY = std::max(lowY, y);
                    highY = std::min(highY, y);
                    if (!it.dead) {
                        if (e.continued) {
                            sharp[it.pos] = it.raised;
                        } else {
                            if (sharp[it.pos] != it.raised)
                                page.music(it.raised ? glyph::sharp : glyph::natural, cx + voiceStaffShiftX - 11.0, y, 5.4);
                            sharp[it.pos] = it.raised;
                        }
                    }
                    shifted = (it.pos == prevPos + 1) && !shifted;
                    prevPos = it.pos;
                }
                const double secondShift = shifted ? (stemUp ? 6.6 : -6.6) : 0.0;
                const double headX = cx + voiceStaffShiftX + secondShift;
                staffHeadPos[{e.start, it.str}] = {headX, y};
                if (duplicateHead)
                    continue;

                for (int ly = staff + 30; ly <= static_cast<int>(std::round(y)); ly += staffSpace)
                    page.line(headX - 5.5, ly, headX + 5.5, ly, 0.75);
                for (int ly = staff - 6; ly >= static_cast<int>(std::round(y)); ly -= staffSpace)
                    page.line(headX - 5.5, ly, headX + 5.5, ly, 0.75);

                if (it.dead) {
                    page.crossHead(headX, y);
                } else {
                    const char* headGlyph =
                        e.length >= 16 ? glyph::whole :
                        e.length >= 8 ? glyph::half : glyph::black;
                    page.music(headGlyph, headX - (e.length >= 16 ? 5.0 : 3.55), y);
                }

                if (dotted) {
                    const double dotX = headX + (e.length >= 16 ? 6.4 : 5.0);
                    page.music(glyph::dot, dotX, y - (it.pos % 2 == 1 ? 3.0 : 0.0));
                }
                if (!it.dead) {
                    const bool tieArchUp = dualVoice && voiceIdx == 0;
                    const double tieY = tieArchUp ? (y - 2.2) : (y + 2.2);
                    if (e.tied)
                        page.tie(headX + 3.2, tieY, nextX - (idx + 1 < evs.size() ? 3.5 : 1.5), tieArchUp);
                    if (e.continued && e.start == 0)
                        page.tie(x + 1.0, tieY, headX - 3.5, tieArchUp);
                }
            }
        }

        // Draw rhythmic stems, whole-note indicators (tabs-only), beams, flags, and dots.
        if (e.length >= 16) {
            if (!showStaff) {
                // Whole note in tabs-only: clean hollow whole-note symbol on the rhythm rail.
                const double railY = stemUp ? static_cast<double>(tab - 11) : (bottom + 13.0);
                page.music(glyph::whole, cx - 3.8, railY, 4.6);
                if (dotted)
                    page.music(glyph::dot, cx + 5.4, railY);
            }
            return;
        }

        const auto joins = [&](std::size_t j) {
            return j < evs.size() && !evs[j].voices.empty() && evs[j].length < 4 &&
                   (e.start / 4) == (evs[j].start / 4);
        };
        const bool before = idx > 0 && joins(idx - 1);
        const bool after = joins(idx + 1);
        const bool beamed = e.length < 4 && (before || after);

        double stemX = cx;
        double footY = 0.0;
        double tipY = 0.0;
        if (showStaff) {
            stemX = cx + voiceStaffShiftX + (stemUp ? 3.25 : -3.25);
            footY = stemUp ? lowY : highY;
            if (beamed) {
                tipY = beams[static_cast<std::size_t>(e.start / 4)];
            } else {
                tipY = stemUp ? (highY - 20.0) : (lowY + 20.0);
            }
        } else {
            stemX = cx;
            const bool isHalf = (e.length >= 8); // half (8) or dotted half (12)
            if (stemUp) {
                tipY = static_cast<double>(tab - 18);
                // Half-note stem in tabs-only is unmistakably half the height of quarter/eighth stems.
                footY = isHalf ? static_cast<double>(tab - 10) : static_cast<double>(tab - 4);
            } else {
                tipY = bottom + 20.0;
                footY = isHalf ? (bottom + 11.5) : (bottom + 4.0);
            }
        }

        page.line(stemX, footY, stemX, tipY, 0.72);
        if (!showStaff && dotted) {
            const double dotY = stemUp ? static_cast<double>(tab - 12.5) : (bottom + 15.0);
            page.music(glyph::dot, stemX + 3.2, dotY);
        }

        if (e.length >= 4)
            return;

        if (after) {
            const double nextShift = voiceShiftFor(voiceIdx, evs[idx + 1].start);
            const double nextStemX = showStaff
                ? (nextX + nextShift + (stemUp ? 3.25 : -3.25))
                : nextX;
            page.line(stemX, tipY, nextStemX, tipY, 2.5);
        }
        if (beamed && e.length == 1) {
            const double secY = tipY + (stemUp ? 3.8 : -3.8);
            if (after && evs[idx + 1].length == 1) {
                const double nextShift = voiceShiftFor(voiceIdx, evs[idx + 1].start);
                const double nextStemX = showStaff
                    ? (nextX + nextShift + (stemUp ? 3.25 : -3.25))
                    : nextX;
                page.line(stemX, secY, nextStemX, secY, 2.0);
            } else if (!before || evs[idx - 1].length != 1) {
                page.line(stemX, secY, stemX + (after ? 5.2 : -5.2), secY, 2.0);
            }
        }
        if (!beamed) {
            if (showStaff && stemUp)
                page.music(e.length == 1 ? glyph::flag16 : glyph::flag8, stemX - 0.35, tipY);
            else
                page.curvedFlag(stemX, tipY, stemUp, e.length == 1);
        }
    };

    // Walk columns in chronological order so measure accidentals update cleanly.
    for (std::size_t c = 0; c < layout.ticks.size(); ++c) {
        const int tick = layout.ticks[c];
        const auto uIt = upperAtTick.find(tick);
        const auto lIt = lowerAtTick.find(tick);
        const bool hasU = uIt != upperAtTick.end();
        const bool hasL = lIt != lowerAtTick.end();

        if (hasU && hasL) {
            const auto& uEv = bar.upper[uIt->second];
            const auto& lEv = bar.lower[lIt->second];
            if (uEv.voices.empty() && lEv.voices.empty() && uEv.length == lEv.length) {
                drawRest(uEv, colX[c], 0, true);
                continue;
            }
            const double lowerShiftX = voiceShiftFor(1, tick);
            if (uEv.voices.empty())
                drawRest(uEv, colX[c], 0, false, &lEv);
            else
                drawVoiceNote(bar.upper, uIt->second, 0, showStaff ? true : dualVoice, upperBeams, 0.0);

            if (lEv.voices.empty())
                drawRest(lEv, colX[c], 1, false, &uEv);
            else
                drawVoiceNote(bar.lower, lIt->second, 1, false, lowerBeams, lowerShiftX);
        } else if (hasU) {
            const auto& uEv = bar.upper[uIt->second];
            if (uEv.voices.empty())
                drawRest(uEv, colX[c], 0, !dualVoice);
            else
                drawVoiceNote(bar.upper, uIt->second, 0, showStaff ? true : dualVoice, upperBeams, 0.0);
        } else if (hasL) {
            const auto& lEv = bar.lower[lIt->second];
            if (lEv.voices.empty())
                drawRest(lEv, colX[c], 1, false);
            else
                drawVoiceNote(bar.lower, lIt->second, 1, false, lowerBeams, 0.0);
        }
    }

    // 3. Draw guitar techniques (same-string h/p slurs, ascending/descending slide strokes,
    //    bends, vibrato waves) — always bound to the source attack, never duplicated on ties.
    auto drawTechniquesForVoice = [&](const std::vector<Event>& evs, bool stemUp) {
        for (std::size_t idx = 0; idx < evs.size(); ++idx) {
            const auto& e = evs[idx];
            if (e.continued || e.voices.empty())
                continue;
            const double srcCx = xOf(e.start);
            for (const auto& v : e.voices) {
                if (v.technique == Technique::None ||
                    v.technique == Technique::PalmMute ||
                    v.technique == Technique::DeadNote ||
                    v.technique == Technique::Vibrato)
                    continue;

                const double y = tab + stringSpace * (v.stringNumber - 1);
                const double srcHw = voiceHalfWidth(v, false);

                if (v.technique == Technique::Bend) {
                    const double bx = srcCx + srcHw + 1.0;
                    page.bendArrow(bx, y, 5.0);
                    // Clear string line behind small "b" label.
                    page.out << "q 1 G ";
                    page.line(bx + 5.5, y, bx + 9.2, y, 2.0);
                    page.out << "Q\n";
                    page.label("b", bx + 6.0, y + 1.4, 5.2, 2, false);
                    if (showStaff) {
                        const auto it = staffHeadPos.find({e.start, v.stringNumber});
                        if (it != staffHeadPos.end())
                            page.bendArrow(it->second.first + 4.0, it->second.second, 5.2);
                    }
                    continue;
                }

                if (isConnectiveTechnique(v.technique)) {
                    const auto target = findSameStringTarget(bar, e.start, v.stringNumber);
                    const double anchorCx = xOf(target.anchorTick);
                    const double anchorHw = voiceHalfWidth(v, target.anchorContinued);
                    const double sx = anchorCx + anchorHw + 1.2;

                    if (v.technique == Technique::HammerOn || v.technique == Technique::PullOff) {
                        const char* mark = (v.technique == Technique::HammerOn) ? "h" : "p";
                        if (target.found) {
                            const double dstCx = xOf(target.targetTick);
                            const double dstHw = voiceHalfWidth(target.targetVoice, false);
                            const double ex = dstCx - dstHw - 1.2;
                            const double midX = 0.5 * (sx + ex);
                            const double slurLift = std::clamp(0.16 * (ex - sx), 2.8, 3.9);
                            page.slur(sx, y - 2.2, ex, y - 2.2, true, slurLift);
                            page.out << "q 1 G ";
                            page.line(midX - 2.2, y, midX + 2.2, y, 2.2);
                            page.out << "Q\n";
                            page.label(mark, midX, y + 1.5, 5.2, 2, true);

                            if (showStaff) {
                                const auto sIt = staffHeadPos.find({target.anchorTick, v.stringNumber});
                                const auto dIt = staffHeadPos.find({target.targetTick, v.stringNumber});
                                if (sIt != staffHeadPos.end() && dIt != staffHeadPos.end()) {
                                    const bool staffArchUp = !stemUp;
                                    const double yOff = staffArchUp ? -3.0 : 3.0;
                                    page.slur(sIt->second.first + 1.0, sIt->second.second + yOff,
                                              dIt->second.first - 1.0, dIt->second.second + yOff,
                                              staffArchUp, 4.2);
                                }
                            }
                        } else {
                            // Trailing/unpaired h or p (e.g. end of bar/phrase): short arc + mark.
                            const double ex = std::min(x + width - 2.0, sx + 7.5);
                            const double midX = 0.5 * (sx + ex);
                            page.slur(sx, y - 2.2, ex, y - 2.2, true, 2.8);
                            page.out << "q 1 G ";
                            page.line(midX - 2.2, y, midX + 2.2, y, 2.2);
                            page.out << "Q\n";
                            page.label(mark, midX, y + 1.5, 5.2, 2, true);
                        }
                    } else {
                        // SlideUp (/) or SlideDown (\): crisp vector diagonal stroke.
                        const bool ascending = (v.technique == Technique::SlideUp);
                        double x1 = sx;
                        double x2 = std::min(x + width - 2.0, sx + 7.0);
                        if (target.found) {
                            const double dstCx = xOf(target.targetTick);
                            const double dstHw = voiceHalfWidth(target.targetVoice, false);
                            const double ex = dstCx - dstHw - 1.2;
                            if (ex > sx + 2.5) {
                                const double span = std::min(ex - sx, 16.0);
                                const double midX = 0.5 * (sx + ex);
                                x1 = midX - span * 0.5;
                                x2 = midX + span * 0.5;
                            }
                        }
                        const double y1 = ascending ? (y + 2.6) : (y - 2.6);
                        const double y2 = ascending ? (y - 2.6) : (y + 2.6);
                        page.out << "q 1 G ";
                        page.line(x1, y, x2, y, 1.8);
                        page.out << "Q\n";
                        page.line(x1, y1, x2, y2, 0.90);

                        if (showStaff) {
                            const auto sIt = staffHeadPos.find({target.anchorTick, v.stringNumber});
                            const auto dIt = target.found
                                ? staffHeadPos.find({target.targetTick, v.stringNumber})
                                : staffHeadPos.end();
                            if (sIt != staffHeadPos.end()) {
                                if (dIt != staffHeadPos.end() && dIt->second.first > sIt->second.first + 8.0) {
                                    page.line(sIt->second.first + 4.2, sIt->second.second,
                                              dIt->second.first - 4.2, dIt->second.second, 0.78);
                                } else {
                                    const double sy = sIt->second.second;
                                    page.line(sIt->second.first + 4.2, ascending ? sy + 2.2 : sy - 2.2,
                                              sIt->second.first + 10.5, ascending ? sy - 2.2 : sy + 2.2, 0.78);
                                }
                            }
                        }
                    }
                }
            }
        }
    };
    drawTechniquesForVoice(bar.upper, showStaff ? true : dualVoice);
    drawTechniquesForVoice(bar.lower, false);

    // 4. Draw above-TAB Palm Mute brackets and Vibrato waves.
    if (ext.aboveLanePad > 0) {
        const double pmBaseline = static_cast<double>(tab - ext.tabStemUpPad) - 7.5;
        const double pmDashY = static_cast<double>(tab - ext.tabStemUpPad) - 9.4;

        // Per-column PM status across both voices.
        const std::size_t nCols = layout.ticks.size();
        std::vector<bool> colHasVoice(nCols, false);
        std::vector<bool> colPmAttack(nCols, false);
        std::vector<bool> colPmAny(nCols, false);
        std::vector<bool> colVibAttack(nCols, false);

        for (std::size_t c = 0; c < nCols; ++c) {
            const int tick = layout.ticks[c];
            auto scanCol = [&](const std::vector<Event>& evs) {
                for (const auto& e : evs) {
                    if (e.start != tick || e.voices.empty())
                        continue;
                    colHasVoice[c] = true;
                    if (eventHasPalmMute(e)) {
                        colPmAny[c] = true;
                        if (!e.continued)
                            colPmAttack[c] = true;
                    }
                    if (!e.continued && eventHasVibrato(e))
                        colVibAttack[c] = true;
                }
            };
            scanCol(bar.upper);
            scanCol(bar.lower);
        }

        // Coalesce consecutive PM runs.
        std::size_t c = 0;
        while (c < nCols) {
            if (!colPmAttack[c]) {
                ++c;
                continue;
            }
            std::size_t lastAttack = c;
            std::size_t j = c + 1;
            while (j < nCols && colHasVoice[j] && colPmAny[j]) {
                if (colPmAttack[j])
                    lastAttack = j;
                ++j;
            }
            const double pmX = std::max(x + 2.0, colX[c] - 4.5);
            page.label("PM", pmX, pmBaseline, 6.0, 2, false);
            if (lastAttack > c) {
                const double dashStart = pmX + 10.5;
                const double dashEnd = std::min(x + width - 4.0, colX[lastAttack] + 4.5);
                if (dashEnd > dashStart + 2.5) {
                    page.out << "q 0.55 w [2 2] 0 d " << dashStart << ' ' << pageHeight - pmDashY
                             << " m " << dashEnd << ' ' << pageHeight - pmDashY << " l S Q\n";
                    page.line(dashEnd, pmDashY, dashEnd, pmDashY + 2.4, 0.55);
                }
            }
            c = j;
        }

        // Draw vector vibrato waves above TAB.
        for (std::size_t k = 0; k < nCols; ++k) {
            if (!colVibAttack[k])
                continue;
            const double nextPad = (k + 1 < nCols && colPmAttack[k + 1]) ? 6.0 : 4.0;
            const double nextEdge = (k + 1 < nCols) ? (colX[k + 1] - nextPad) : (x + width - 3.5);
            const double vx1 = std::max(x + 2.5, colX[k] - 2.5);
            const double vx2 = std::min(nextEdge, std::max(vx1 + 7.5, vx1 + std::min(28.0, nextEdge - vx1)));
            const double vibY = colPmAny[k]
                ? (static_cast<double>(tab - ext.tabStemUpPad) - 14.2)
                : (static_cast<double>(tab - ext.tabStemUpPad) - 9.0);
            page.vibratoWave(vx1, vx2, vibY);
        }
    }
}

// Draw only voicings that actually occur in this take. No implied bass
// strings, invented finger numbers or inferred performance techniques.
void diagram(Page& page, const std::vector<Voice>& voices, double cx, double y, int strings)
{
    int maxFret = 0;
    for (const auto& v : voices) {
        if (!v.isDead())
            maxFret = std::max(maxFret, v.fret);
    }
    const int base = std::max(1, maxFret - 3);
    const double x = cx - (strings - 1) * 3;
    page.label(chordName(voices), cx, y - 12, 9, 2, true);
    for (int i = 0; i < 5; ++i)
        page.line(x, y + i * 7, x + (strings - 1) * 6, y + i * 7, i == 0 && base == 1 ? 1.4 : 0.5);
    if (base > 1)
        page.label(to_string(base), x - 10, y + 5.5, 6.5);
    for (int i = 1; i <= strings; ++i) {
        const double sx = x + (strings - i) * 6;
        page.line(sx, y, sx, y + 28);
        const auto it = std::find_if(voices.begin(), voices.end(),
            [i](const auto& v) { return v.stringNumber == i && !v.isDead(); });
        if (it == voices.end() || it->fret == 0)
            page.label(it == voices.end() ? "x" : "o", sx, y - 2.8, 7, 1, true);
        else
            page.music(glyph::dot, sx - 2.3, y + (it->fret - base) * 7 + 3.5, 11.5);
    }
}

} // namespace

std::vector<std::uint8_t> PrintedScore::pdf() const
{
    if ((openMidi.size() != 6 && openMidi.size() != 7) ||
        std::any_of(openMidi.begin(), openMidi.end(), [](int m) { return m < 0 || m > 127; }) ||
        bpm < minBpm || bpm > maxBpm || (beatsPerBar != 3 && beatsPerBar != 4))
        throw std::invalid_argument("Check the score tuning, tempo and meter.");

    const int barTicks = beatsPerBar * 4;
    const auto bars = measures(*this);
    const int strings = static_cast<int>(openMidi.size());

    // Collect unique chord voicings (excluding dead notes and tied continuations).
    std::vector<std::vector<Voice>> shapes;
    for (const auto& bar : bars) {
        std::vector<int> ticks;
        for (const auto& e : bar.upper)
            ticks.push_back(e.start);
        for (const auto& e : bar.lower)
            ticks.push_back(e.start);
        std::sort(ticks.begin(), ticks.end());
        ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());

        for (int tick : ticks) {
            auto voices = collectAttackVoicesAtTick(bar, tick);
            const auto name = chordName(voices);
            if (name.empty() || shapes.size() == 7 ||
                std::any_of(shapes.begin(), shapes.end(), [&](const auto& other) {
                    return chordName(other) == name;
                }))
                continue;
            int lo = 24;
            int hi = 0;
            for (const auto& v : voices) {
                if (v.isDead())
                    continue;
                if (v.fret > 0)
                    lo = std::min(lo, v.fret);
                hi = std::max(hi, v.fret);
            }
            if (hi == 0 || hi - lo < 4)
                shapes.push_back(std::move(voices));
        }
    }

    // Pre-compute weighted layouts for every bar.
    std::vector<MeasureLayout> layouts;
    layouts.reserve(bars.size());
    for (std::size_t i = 0; i < bars.size(); ++i)
        layouts.push_back(computeMeasureLayout(bars[i], barTicks, showStaff, static_cast<int>(i + 1)));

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
                tuning += string(pitchNames[pitchClass(*it)]) + to_string(*it / 12 - 1) + "   ";
            page.label(tuning, left, 99, 8);
            page.music(glyph::black, right - 51, 97, 5.5);
            page.line(right - 44.9, 97, right - 44.9, 83, 0.7);
            page.label("= " + to_string(bpm), right - 40, 99, 9, 2);
            page.line(left, 107, right, 107);
            if (!shapes.empty()) {
                const double count = static_cast<double>(shapes.size());
                for (std::size_t i = 0; i < shapes.size(); ++i)
                    diagram(page, shapes[i], 297.5 + (static_cast<double>(i) - (count - 1) / 2.0) * 68.0, 137, strings);
            }
            y = shapes.empty() ? 120 : 176;
        }
        const int baseHeight = (showStaff ? 168 : 112) + (strings - 6) * stringSpace;
        while (index < bars.size()) {
            double x = left + (index == 0 ? 42 : 25);
            std::vector<double> widths;
            double total = 0.0;
            while (index + widths.size() < bars.size() && widths.size() < 4) {
                const double minimum = layouts[index + widths.size()].minWidth;
                if (total + minimum > right - x && !widths.empty())
                    break;
                widths.push_back(minimum);
                total += minimum;
            }
            // Balance the last two systems when a greedy wrap would give
            // just one measure an entire line (or a page turn of its own).
            if (widths.size() >= 3 && index + widths.size() + 1 == bars.size()
                && widths.back() + layouts.back().minWidth <= right - left - 25) {
                total -= widths.back();
                widths.pop_back();
            }
            const auto ext = measureSystemExtents(bars, index, widths.size(), showStaff);
            const int totalAbove = ext.tabStemUpPad + ext.aboveLanePad;
            const int height = baseHeight + ext.staffTopPad + ext.staffBottomPad + totalAbove;
            if (y + height > 806)
                break;

            const int staff = y + 40 + ext.staffTopPad;
            const int tab = showStaff
                ? (staff + 67 + ext.staffBottomPad + totalAbove)
                : (y + 21 + totalAbove);
            const int bottom = tab + (strings - 1) * stringSpace;
            const int top = showStaff ? staff : tab;

            if (showStaff) {
                for (int i = 0; i < 5; ++i)
                    page.line(left, staff + i * staffSpace, right, staff + i * staffSpace);
                page.music(glyph::treble, left + 3, staff + 18);
            }
            page.line(left, top, left, bottom, 1.2);
            for (int i = 0; i < strings; ++i)
                page.line(left, tab + i * stringSpace, right, tab + i * stringSpace);
            page.music(glyph::tab, left + 4, (tab + bottom) / 2.0, 8.2);
            if (index == 0) {
                const double middle = showStaff ? static_cast<double>(staff + 12) : (tab + bottom) / 2.0;
                page.music(beatsPerBar == 3 ? glyph::three : glyph::four, left + 24, middle - 6);
                page.music(glyph::four, left + 24, middle + 6);
            }
            const double scale = (right - x) / total;
            for (double width : widths) {
                drawMeasure(page, bars[index], layouts[index], x, width * scale, staff, tab, strings,
                            barTicks, showStaff, static_cast<int>(index + 1), ext);
                ++index;
                x += width * scale;
                page.line(x, top, x, bottom, index == bars.size() ? 1.8 : 0.65);
                if (index == bars.size())
                    page.line(x - 3.4, top, x - 3.4, bottom);
            }
            y += height;
        }
        page.label(to_string(file.pages.size() + 1), 297.5, 818, 8, 1, true);
        file.page(page.out.str());
    }
    return file.finish();
}

} // namespace choralim::core
