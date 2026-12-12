// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/guitar_profile.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace choralim::core {

namespace {

constexpr std::array<const char*, 12> kNoteNames{
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};

std::string slugify(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    bool lastWasDash = true;
    for (unsigned char ch : text) {
        if (std::isalnum(ch) != 0) {
            out.push_back(static_cast<char>(std::tolower(ch)));
            lastWasDash = false;
        } else if (!lastWasDash) {
            out.push_back('-');
            lastWasDash = true;
        }
    }
    while (!out.empty() && out.back() == '-')
        out.pop_back();
    return out;
}

std::string currentUtcIso8601()
{
    const std::time_t now = std::time(nullptr);
    std::tm tmUtc{};
#if defined(_WIN32)
    gmtime_s(&tmUtc, &now);
#else
    gmtime_r(&now, &tmUtc);
#endif
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::setfill('0')
        << std::setw(4) << (tmUtc.tm_year + 1900) << '-'
        << std::setw(2) << (tmUtc.tm_mon + 1) << '-'
        << std::setw(2) << tmUtc.tm_mday << 'T'
        << std::setw(2) << tmUtc.tm_hour << ':'
        << std::setw(2) << tmUtc.tm_min << ':'
        << std::setw(2) << tmUtc.tm_sec << 'Z';
    return oss.str();
}

double priorPickupRatioFromLabel(std::string_view label) noexcept
{
    std::string lower;
    lower.reserve(label.size());
    for (unsigned char ch : label)
        lower.push_back(static_cast<char>(std::tolower(ch)));

    if (lower.find("neck") != std::string::npos && lower.find("middle") != std::string::npos)
        return 0.21;
    if (lower.find("neck") != std::string::npos)
        return 0.24;
    if (lower.find("middle") != std::string::npos)
        return 0.18;
    return 0.14;
}

double priorFletcherB0FromF0(double f0Hz) noexcept
{
    if (f0Hz >= 290.0)
        return 4.0e-5; // plain high E
    if (f0Hz >= 220.0)
        return 7.5e-5; // plain B
    if (f0Hz >= 175.0)
        return 1.8e-4; // plain G
    if (f0Hz >= 130.0)
        return 9.0e-5; // wound D
    if (f0Hz >= 95.0)
        return 8.0e-5; // wound A
    return 7.5e-5;     // wound E2 / B1
}

// -----------------------------------------------------------------------------
// Minimal self-contained RFC 8259 JSON Writer
// -----------------------------------------------------------------------------

void writeJsonString(std::ostringstream& out, std::string_view s)
{
    out.put('"');
    for (unsigned char ch : s) {
        switch (ch) {
        case '"':  out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b";  break;
        case '\f': out << "\\f";  break;
        case '\n': out << "\\n";  break;
        case '\r': out << "\\r";  break;
        case '\t': out << "\\t";  break;
        default:
            if (ch < 0x20U) {
                static constexpr char kHex[] = "0123456789abcdef";
                out << "\\u00" << kHex[(ch >> 4U) & 0xFU] << kHex[ch & 0xFU];
            } else {
                out.put(static_cast<char>(ch));
            }
            break;
        }
    }
    out.put('"');
}

void writeJsonNumber(std::ostringstream& out, double v)
{
    if (!std::isfinite(v)) {
        out << "0.0";
        return;
    }
    if (v == 0.0) {
        out << "0.0";
        return;
    }
    std::ostringstream num;
    num.imbue(std::locale::classic());
    num << std::setprecision(15) << v;
    out << num.str();
}

void writeJsonNumberArray(std::ostringstream& out, const std::vector<double>& values)
{
    out.put('[');
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i > 0)
            out << ", ";
        writeJsonNumber(out, values[i]);
    }
    out.put(']');
}

// -----------------------------------------------------------------------------
// Minimal self-contained RFC 8259 JSON Parser
// -----------------------------------------------------------------------------

class JsonParser {
public:
    explicit JsonParser(std::string_view input) noexcept
        : input_(input)
    {
    }

    bool ok() const noexcept { return error_.empty(); }
    const std::string& error() const noexcept { return error_; }

    void skipWhitespace() noexcept
    {
        while (pos_ < input_.size()) {
            const char c = input_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
                ++pos_;
            else
                break;
        }
    }

    bool atEnd() const noexcept { return pos_ >= input_.size(); }

    char peek() const noexcept
    {
        return pos_ < input_.size() ? input_[pos_] : '\0';
    }

    bool consume(char expected)
    {
        skipWhitespace();
        if (pos_ < input_.size() && input_[pos_] == expected) {
            ++pos_;
            return true;
        }
        std::string msg = "Expected '";
        msg.push_back(expected);
        msg += "'";
        setError(msg);
        return false;
    }

    bool parseString(std::string& out)
    {
        skipWhitespace();
        if (pos_ >= input_.size() || input_[pos_] != '"') {
            setError("Expected string");
            return false;
        }
        ++pos_;
        out.clear();

        while (pos_ < input_.size()) {
            const unsigned char c = static_cast<unsigned char>(input_[pos_++]);
            if (c == '"')
                return true;
            if (c < 0x20U) {
                setError("Unescaped control character in string");
                return false;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= input_.size()) {
                setError("Unterminated escape sequence in string");
                return false;
            }
            const char esc = input_[pos_++];
            switch (esc) {
            case '"':  out.push_back('"');  break;
            case '\\': out.push_back('\\'); break;
            case '/':  out.push_back('/');  break;
            case 'b':  out.push_back('\b'); break;
            case 'f':  out.push_back('\f'); break;
            case 'n':  out.push_back('\n'); break;
            case 'r':  out.push_back('\r'); break;
            case 't':  out.push_back('\t'); break;
            case 'u': {
                std::uint32_t codeUnit = 0;
                if (!parseHex4(codeUnit))
                    return false;
                std::uint32_t codePoint = codeUnit;
                if (codeUnit >= 0xD800U && codeUnit <= 0xDBFFU) {
                    if (pos_ + 6 <= input_.size() && input_[pos_] == '\\' && input_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        std::uint32_t low = 0;
                        if (!parseHex4(low))
                            return false;
                        if (low >= 0xDC00U && low <= 0xDFFFU) {
                            codePoint = 0x10000U + (((codeUnit - 0xD800U) << 10U) | (low - 0xDC00U));
                        } else {
                            setError("Invalid UTF-16 low surrogate");
                            return false;
                        }
                    } else {
                        setError("Unpaired UTF-16 high surrogate");
                        return false;
                    }
                } else if (codeUnit >= 0xDC00U && codeUnit <= 0xDFFFU) {
                    setError("Unexpected UTF-16 low surrogate");
                    return false;
                }
                appendUtf8(out, codePoint);
                break;
            }
            default:
                setError("Invalid escape sequence in string");
                return false;
            }
        }
        setError("Unterminated string");
        return false;
    }

    bool parseDouble(double& out)
    {
        skipWhitespace();
        const std::size_t start = pos_;
        if (pos_ >= input_.size()) {
            setError("Expected number");
            return false;
        }
        if (input_[pos_] == '-')
            ++pos_;
        if (pos_ >= input_.size()) {
            setError("Invalid number");
            return false;
        }
        if (input_[pos_] == '0') {
            ++pos_;
            if (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_])) != 0) {
                setError("Leading zeros are not allowed in JSON numbers");
                return false;
            }
        } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
            while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_])) != 0)
                ++pos_;
        } else {
            setError("Expected number");
            return false;
        }

        if (pos_ < input_.size() && input_[pos_] == '.') {
            ++pos_;
            if (pos_ >= input_.size() || std::isdigit(static_cast<unsigned char>(input_[pos_])) == 0) {
                setError("Expected digit after decimal point");
                return false;
            }
            while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_])) != 0)
                ++pos_;
        }

        if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-'))
                ++pos_;
            if (pos_ >= input_.size() || std::isdigit(static_cast<unsigned char>(input_[pos_])) == 0) {
                setError("Expected digit in exponent");
                return false;
            }
            while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_])) != 0)
                ++pos_;
        }

        const std::string token(input_.substr(start, pos_ - start));
        std::istringstream iss(token);
        iss.imbue(std::locale::classic());
        double val = 0.0;
        iss >> val;
        if (iss.fail() || !std::isfinite(val)) {
            setError("Failed to parse floating-point number");
            return false;
        }
        out = val;
        return true;
    }

    bool parseFloat(float& out)
    {
        double v = 0.0;
        if (!parseDouble(v))
            return false;
        out = static_cast<float>(v);
        return true;
    }

    bool parseUint8(std::uint8_t& out)
    {
        double v = 0.0;
        if (!parseDouble(v))
            return false;
        const double rounded = std::round(v);
        if (v < 0.0 || v > 255.0 || std::abs(v - rounded) > 1.0e-9) {
            setError("Expected integer in range [0, 255]");
            return false;
        }
        out = static_cast<std::uint8_t>(rounded);
        return true;
    }

    bool parseBool(bool& out)
    {
        skipWhitespace();
        if (input_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out = true;
            return true;
        }
        if (input_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out = false;
            return true;
        }
        setError("Expected boolean");
        return false;
    }

    bool parseDoubleArray(std::vector<double>& out)
    {
        if (!consume('['))
            return false;
        out.clear();
        skipWhitespace();
        if (peek() == ']') {
            ++pos_;
            return true;
        }
        while (true) {
            double v = 0.0;
            if (!parseDouble(v))
                return false;
            out.push_back(v);
            skipWhitespace();
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == ']') {
                ++pos_;
                return true;
            }
            setError("Expected ',' or ']' in number array");
            return false;
        }
    }

    bool skipValue(int depth = 0)
    {
        if (depth > kMaxDepth) {
            setError("Maximum JSON nesting depth exceeded");
            return false;
        }
        skipWhitespace();
        const char c = peek();
        if (c == '"') {
            std::string dummy;
            return parseString(dummy);
        }
        if (c == '{') {
            ++pos_;
            skipWhitespace();
            if (peek() == '}') {
                ++pos_;
                return true;
            }
            while (true) {
                std::string key;
                if (!parseString(key) || !consume(':') || !skipValue(depth + 1))
                    return false;
                skipWhitespace();
                if (peek() == ',') {
                    ++pos_;
                    continue;
                }
                if (peek() == '}') {
                    ++pos_;
                    return true;
                }
                setError("Expected ',' or '}' in object");
                return false;
            }
        }
        if (c == '[') {
            ++pos_;
            skipWhitespace();
            if (peek() == ']') {
                ++pos_;
                return true;
            }
            while (true) {
                if (!skipValue(depth + 1))
                    return false;
                skipWhitespace();
                if (peek() == ',') {
                    ++pos_;
                    continue;
                }
                if (peek() == ']') {
                    ++pos_;
                    return true;
                }
                setError("Expected ',' or ']' in array");
                return false;
            }
        }
        if (c == 't' || c == 'f') {
            bool b = false;
            return parseBool(b);
        }
        if (c == 'n') {
            if (input_.substr(pos_, 4) == "null") {
                pos_ += 4;
                return true;
            }
            setError("Invalid literal");
            return false;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            double num = 0.0;
            return parseDouble(num);
        }
        setError("Unexpected token");
        return false;
    }

    template <typename FieldHandler>
    bool parseObject(FieldHandler&& onField)
    {
        if (!consume('{'))
            return false;
        skipWhitespace();
        if (peek() == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            std::string key;
            if (!parseString(key) || !consume(':'))
                return false;
            if (!onField(key))
                return false;
            skipWhitespace();
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == '}') {
                ++pos_;
                return true;
            }
            setError("Expected ',' or '}' in object");
            return false;
        }
    }

    void setError(const std::string& msg)
    {
        if (error_.empty()) {
            std::ostringstream oss;
            oss.imbue(std::locale::classic());
            oss << msg << " at byte offset " << pos_;
            error_ = oss.str();
        }
    }

private:
    static constexpr int kMaxDepth = 64;

    bool parseHex4(std::uint32_t& out)
    {
        if (pos_ + 4 > input_.size()) {
            setError("Truncated \\u escape");
            return false;
        }
        std::uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = input_[pos_++];
            val <<= 4U;
            if (c >= '0' && c <= '9')
                val |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f')
                val |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                val |= static_cast<std::uint32_t>(c - 'A' + 10);
            else {
                setError("Invalid hex digit in \\u escape");
                return false;
            }
        }
        out = val;
        return true;
    }

    static void appendUtf8(std::string& out, std::uint32_t cp)
    {
        if (cp <= 0x7FU) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFU) {
            out.push_back(static_cast<char>(0xC0U | ((cp >> 6U) & 0x1FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp <= 0xFFFFU) {
            out.push_back(static_cast<char>(0xE0U | ((cp >> 12U) & 0x0FU)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else {
            out.push_back(static_cast<char>(0xF0U | ((cp >> 18U) & 0x07U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    }

    std::string_view input_;
    std::size_t pos_ = 0;
    std::string error_;
};

} // namespace

// -----------------------------------------------------------------------------
// GuitarProfile methods
// -----------------------------------------------------------------------------

const StringCalibrationProfile* GuitarProfile::findString(std::uint8_t stringIndex) const noexcept
{
    for (const auto& s : strings) {
        if (s.stringIndex == stringIndex)
            return &s;
    }
    return nullptr;
}

StringCalibrationProfile* GuitarProfile::findString(std::uint8_t stringIndex) noexcept
{
    for (auto& s : strings) {
        if (s.stringIndex == stringIndex)
            return &s;
    }
    return nullptr;
}

double GuitarProfile::predictFletcherB(std::uint8_t stringIndex, int fret) const noexcept
{
    const StringCalibrationProfile* s = findString(stringIndex);
    if (s == nullptr || s->fletcherB0 <= 0.0)
        return 0.0;
    const int k = std::max(0, fret);
    return s->fletcherB0 * std::exp2((s->fretScalingGamma * static_cast<double>(k)) / 12.0);
}

double GuitarProfile::predictPartialHz(std::uint8_t stringIndex, int fret, int partialN) const noexcept
{
    const StringCalibrationProfile* s = findString(stringIndex);
    if (s == nullptr || partialN <= 0 || s->f0Hz <= 0.0)
        return 0.0;
    const int k = std::max(0, fret);
    const double bPred = predictFletcherB(stringIndex, k);
    const double n = static_cast<double>(partialN);
    const double f0Fretted = s->f0Hz * std::exp2(static_cast<double>(k) / 12.0);
    return n * f0Fretted * std::sqrt(std::max(0.0, 1.0 + bPred * n * n));
}

bool GuitarProfile::isFullyCalibrated() const noexcept
{
    if (strings.empty() || strings.size() < instrument.stringCount)
        return false;
    return std::all_of(strings.begin(), strings.end(),
                       [](const StringCalibrationProfile& s) { return s.calibrated; });
}

// -----------------------------------------------------------------------------
// Free functions
// -----------------------------------------------------------------------------

std::string midiNoteToLabel(std::uint8_t midiNote)
{
    const int octave = static_cast<int>(midiNote / 12U) - 1;
    const std::size_t semitone = static_cast<std::size_t>(midiNote % 12U);
    return std::string(kNoteNames[semitone]) + std::to_string(octave);
}

GuitarProfile makeDefaultGuitarProfile(
    const Tuning& tuning,
    std::string instrumentName,
    double scaleLengthMm,
    std::string pickupLabel)
{
    GuitarProfile profile;
    profile.schemaVersion = "1.0.0";
    profile.createdUtc = currentUtcIso8601();

    profile.instrument.name = instrumentName.empty() ? "Electric Guitar" : std::move(instrumentName);
    profile.instrument.type = "electric_di";
    profile.instrument.stringCount = tuning.stringCount();
    profile.instrument.scaleLengthMm =
        (std::isfinite(scaleLengthMm) && scaleLengthMm > 100.0) ? scaleLengthMm : 635.0;
    profile.instrument.pickupPositionLabel =
        pickupLabel.empty() ? "Bridge" : std::move(pickupLabel);
    profile.instrument.estimatedPickupRatioXpL0 =
        priorPickupRatioFromLabel(profile.instrument.pickupPositionLabel);
    profile.instrument.referenceA4Hz = tuning.referenceA4Hz();
    profile.instrument.tuningPresetId = std::string(tuning.presetId());

    const std::string nameSlug = slugify(profile.instrument.name);
    const std::string tuningSlug = slugify(profile.instrument.tuningPresetId);
    const std::string pickupSlug = slugify(profile.instrument.pickupPositionLabel);
    profile.profileId = (nameSlug.empty() ? "guitar" : nameSlug)
        + "-" + (tuningSlug.empty() ? "custom" : tuningSlug)
        + "-" + (pickupSlug.empty() ? "bridge" : pickupSlug);

    profile.strings.reserve(tuning.stringCount());
    for (std::uint8_t idx = 1; idx <= tuning.stringCount(); ++idx) {
        const StringSpec spec = tuning.stringSpec(idx);
        StringCalibrationProfile sp;
        sp.stringIndex = idx;
        sp.midiNote = spec.midiNote;
        sp.label = midiNoteToLabel(spec.midiNote);
        sp.targetHz = spec.targetHz;
        sp.f0Hz = spec.targetHz;
        sp.constructionInferred = (spec.targetHz < 175.0) ? "wound" : "plain";
        sp.fletcherB0 = priorFletcherB0FromF0(spec.targetHz);
        sp.logB0Std = 0.15;
        sp.fretScalingGamma = 2.0;
        sp.spectralTiltDbPerOct = -6.0;
        sp.spectralCentroidHz = std::clamp(spec.targetHz * 4.0, 400.0, 2200.0);
        sp.attackHfRatioDb = (sp.constructionInferred == "wound") ? -7.5 : -11.0;
        sp.attackRiseMs = 3.5;
        sp.frettedDampingDeltaDbPerS = 2.5;
        sp.calibrated = false;
        profile.strings.push_back(std::move(sp));
    }

    return profile;
}

bool validateGuitarProfile(const GuitarProfile& profile, std::string* errorOut)
{
    auto fail = [errorOut](std::string msg) {
        if (errorOut != nullptr)
            *errorOut = std::move(msg);
        return false;
    };
    auto positiveFinite = [](double v) { return std::isfinite(v) && v > 0.0; };

    const unsigned int count = profile.instrument.stringCount;
    if (count < 6 || count > 7)
        return fail("Invalid string_count " + std::to_string(count) + " (expected 6 or 7)");
    if (profile.strings.size() != count)
        return fail("strings array has " + std::to_string(profile.strings.size()) +
                    " entries but string_count is " + std::to_string(count));
    if (!positiveFinite(profile.instrument.referenceA4Hz))
        return fail("reference_a4_hz must be a positive finite number");
    if (!positiveFinite(profile.instrument.scaleLengthMm))
        return fail("scale_length_mm must be a positive finite number");

    std::array<bool, 8> seen{};
    for (const StringCalibrationProfile& sp : profile.strings) {
        const unsigned int idx = sp.stringIndex;
        const std::string where = "string_index " + std::to_string(idx);
        if (idx < 1 || idx > count)
            return fail("Invalid " + where + " (expected 1.." + std::to_string(count) + ")");
        if (seen[idx])
            return fail("Duplicate " + where);
        seen[idx] = true;
        if (sp.midiNote > 127)
            return fail(where + ": midi_note out of range");
        if (!positiveFinite(sp.f0Hz))
            return fail(where + ": f0_hz must be a positive finite number");
        if (!positiveFinite(sp.targetHz))
            return fail(where + ": target_hz must be a positive finite number");
        if (!std::isfinite(sp.fletcherB0) || sp.fletcherB0 < 0.0)
            return fail(where + ": fletcher_B0 must be a finite non-negative number");
    }
    return true;
}

std::string guitarProfileToJson(const GuitarProfile& profile)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());

    out << "{\n";
    out << "  \"schema_version\": ";
    writeJsonString(out, profile.schemaVersion);
    out << ",\n";

    out << "  \"profile_id\": ";
    writeJsonString(out, profile.profileId);
    out << ",\n";

    out << "  \"created_utc\": ";
    writeJsonString(out, profile.createdUtc);
    out << ",\n";

    // instrument
    out << "  \"instrument\": {\n";
    out << "    \"name\": ";
    writeJsonString(out, profile.instrument.name);
    out << ",\n";
    out << "    \"type\": ";
    writeJsonString(out, profile.instrument.type);
    out << ",\n";
    out << "    \"string_count\": " << static_cast<unsigned int>(profile.instrument.stringCount) << ",\n";
    out << "    \"scale_length_mm\": ";
    writeJsonNumber(out, profile.instrument.scaleLengthMm);
    out << ",\n";
    out << "    \"pickup_position_label\": ";
    writeJsonString(out, profile.instrument.pickupPositionLabel);
    out << ",\n";
    out << "    \"estimated_pickup_ratio_xp_L0\": ";
    writeJsonNumber(out, profile.instrument.estimatedPickupRatioXpL0);
    out << ",\n";
    out << "    \"reference_a4_hz\": ";
    writeJsonNumber(out, profile.instrument.referenceA4Hz);
    out << ",\n";
    out << "    \"tuning_preset_id\": ";
    writeJsonString(out, profile.instrument.tuningPresetId);
    out << "\n  },\n";

    // input_environment
    out << "  \"input_environment\": {\n";
    out << "    \"sample_rate_hz\": ";
    writeJsonNumber(out, profile.inputEnvironment.sampleRateHz);
    out << ",\n";
    out << "    \"noise_floor_dbfs\": ";
    writeJsonNumber(out, static_cast<double>(profile.inputEnvironment.noiseFloorDbfs));
    out << ",\n";
    out << "    \"mains_hum_hz\": ";
    writeJsonNumber(out, profile.inputEnvironment.mainsHumHz);
    out << ",\n";
    out << "    \"mains_hum_dbfs\": ";
    writeJsonNumber(out, static_cast<double>(profile.inputEnvironment.mainsHumDbfs));
    out << ",\n";
    out << "    \"input_trim_db\": ";
    writeJsonNumber(out, static_cast<double>(profile.inputEnvironment.inputTrimDb));
    out << "\n  },\n";

    // strings
    out << "  \"strings\": [";
    if (!profile.strings.empty())
        out << '\n';
    for (std::size_t i = 0; i < profile.strings.size(); ++i) {
        const StringCalibrationProfile& s = profile.strings[i];
        out << "    {\n";
        out << "      \"string_index\": " << static_cast<unsigned int>(s.stringIndex) << ",\n";
        out << "      \"label\": ";
        writeJsonString(out, s.label);
        out << ",\n";
        out << "      \"midi_note\": " << static_cast<unsigned int>(s.midiNote) << ",\n";
        out << "      \"target_hz\": ";
        writeJsonNumber(out, s.targetHz);
        out << ",\n";
        out << "      \"f0_hz\": ";
        writeJsonNumber(out, s.f0Hz);
        out << ",\n";
        out << "      \"construction_inferred\": ";
        writeJsonString(out, s.constructionInferred);
        out << ",\n";
        out << "      \"fletcher_B0\": ";
        writeJsonNumber(out, s.fletcherB0);
        out << ",\n";
        out << "      \"log_B0_std\": ";
        writeJsonNumber(out, s.logB0Std);
        out << ",\n";
        out << "      \"fret_scaling_gamma\": ";
        writeJsonNumber(out, s.fretScalingGamma);
        out << ",\n";
        out << "      \"spectral_tilt_db_per_oct\": ";
        writeJsonNumber(out, s.spectralTiltDbPerOct);
        out << ",\n";
        out << "      \"spectral_centroid_hz\": ";
        writeJsonNumber(out, s.spectralCentroidHz);
        out << ",\n";
        out << "      \"attack_hf_ratio_db\": ";
        writeJsonNumber(out, s.attackHfRatioDb);
        out << ",\n";
        out << "      \"attack_rise_ms\": ";
        writeJsonNumber(out, s.attackRiseMs);
        out << ",\n";
        out << "      \"partial_frequencies_hz\": ";
        writeJsonNumberArray(out, s.partialFrequenciesHz);
        out << ",\n";
        out << "      \"partial_amplitudes_rel_db\": ";
        writeJsonNumberArray(out, s.partialAmplitudesRelDb);
        out << ",\n";
        out << "      \"partial_decay_db_per_s\": ";
        writeJsonNumberArray(out, s.partialDecayDbPerS);
        out << ",\n";
        out << "      \"fretted_damping_delta_db_per_s\": ";
        writeJsonNumber(out, s.frettedDampingDeltaDbPerS);
        out << ",\n";
        out << "      \"calibrated\": " << (s.calibrated ? "true" : "false") << "\n";
        out << "    }" << (i + 1 < profile.strings.size() ? ",\n" : "\n");
    }
    out << (profile.strings.empty() ? "]\n" : "  ]\n");
    out << "}\n";

    return out.str();
}

std::optional<GuitarProfile> guitarProfileFromJson(
    std::string_view jsonText,
    std::string* errorOut)
{
    auto fail = [errorOut](const std::string& msg) -> std::optional<GuitarProfile> {
        if (errorOut != nullptr)
            *errorOut = msg;
        return std::nullopt;
    };

    JsonParser parser(jsonText);
    GuitarProfile profile;
    bool hasStringCount = false;
    std::vector<bool> stringHasTargetHz;

    const bool parsedRoot = parser.parseObject([&](const std::string& key) -> bool {
        if (key == "schema_version")
            return parser.parseString(profile.schemaVersion);
        if (key == "profile_id")
            return parser.parseString(profile.profileId);
        if (key == "created_utc")
            return parser.parseString(profile.createdUtc);

        if (key == "instrument") {
            return parser.parseObject([&](const std::string& ik) -> bool {
                if (ik == "name")
                    return parser.parseString(profile.instrument.name);
                if (ik == "type")
                    return parser.parseString(profile.instrument.type);
                if (ik == "string_count") {
                    hasStringCount = true;
                    return parser.parseUint8(profile.instrument.stringCount);
                }
                if (ik == "scale_length_mm")
                    return parser.parseDouble(profile.instrument.scaleLengthMm);
                if (ik == "pickup_position_label")
                    return parser.parseString(profile.instrument.pickupPositionLabel);
                if (ik == "estimated_pickup_ratio_xp_L0")
                    return parser.parseDouble(profile.instrument.estimatedPickupRatioXpL0);
                if (ik == "reference_a4_hz")
                    return parser.parseDouble(profile.instrument.referenceA4Hz);
                if (ik == "tuning_preset_id")
                    return parser.parseString(profile.instrument.tuningPresetId);
                return parser.skipValue();
            });
        }

        if (key == "input_environment") {
            return parser.parseObject([&](const std::string& ek) -> bool {
                if (ek == "sample_rate_hz")
                    return parser.parseDouble(profile.inputEnvironment.sampleRateHz);
                if (ek == "noise_floor_dbfs")
                    return parser.parseFloat(profile.inputEnvironment.noiseFloorDbfs);
                if (ek == "mains_hum_hz")
                    return parser.parseDouble(profile.inputEnvironment.mainsHumHz);
                if (ek == "mains_hum_dbfs")
                    return parser.parseFloat(profile.inputEnvironment.mainsHumDbfs);
                if (ek == "input_trim_db")
                    return parser.parseFloat(profile.inputEnvironment.inputTrimDb);
                return parser.skipValue();
            });
        }

        if (key == "strings") {
            if (!parser.consume('['))
                return false;
            profile.strings.clear();
            stringHasTargetHz.clear();
            parser.skipWhitespace();
            if (parser.peek() == ']') {
                parser.consume(']');
                return true;
            }
            while (true) {
                StringCalibrationProfile sp;
                bool hasTargetHz = false;
                const bool parsedString = parser.parseObject([&](const std::string& sk) -> bool {
                    if (sk == "string_index")
                        return parser.parseUint8(sp.stringIndex);
                    if (sk == "label")
                        return parser.parseString(sp.label);
                    if (sk == "midi_note")
                        return parser.parseUint8(sp.midiNote);
                    if (sk == "target_hz") {
                        hasTargetHz = true;
                        return parser.parseDouble(sp.targetHz);
                    }
                    if (sk == "f0_hz")
                        return parser.parseDouble(sp.f0Hz);
                    if (sk == "construction_inferred")
                        return parser.parseString(sp.constructionInferred);
                    if (sk == "fletcher_B0")
                        return parser.parseDouble(sp.fletcherB0);
                    if (sk == "log_B0_std")
                        return parser.parseDouble(sp.logB0Std);
                    if (sk == "fret_scaling_gamma")
                        return parser.parseDouble(sp.fretScalingGamma);
                    if (sk == "spectral_tilt_db_per_oct")
                        return parser.parseDouble(sp.spectralTiltDbPerOct);
                    if (sk == "spectral_centroid_hz")
                        return parser.parseDouble(sp.spectralCentroidHz);
                    if (sk == "attack_hf_ratio_db")
                        return parser.parseDouble(sp.attackHfRatioDb);
                    if (sk == "attack_rise_ms")
                        return parser.parseDouble(sp.attackRiseMs);
                    if (sk == "partial_frequencies_hz")
                        return parser.parseDoubleArray(sp.partialFrequenciesHz);
                    if (sk == "partial_amplitudes_rel_db")
                        return parser.parseDoubleArray(sp.partialAmplitudesRelDb);
                    if (sk == "partial_decay_db_per_s")
                        return parser.parseDoubleArray(sp.partialDecayDbPerS);
                    if (sk == "fretted_damping_delta_db_per_s")
                        return parser.parseDouble(sp.frettedDampingDeltaDbPerS);
                    if (sk == "calibrated")
                        return parser.parseBool(sp.calibrated);
                    return parser.skipValue();
                });
                if (!parsedString)
                    return false;
                profile.strings.push_back(std::move(sp));
                stringHasTargetHz.push_back(hasTargetHz);

                parser.skipWhitespace();
                if (parser.peek() == ',') {
                    parser.consume(',');
                    continue;
                }
                if (parser.peek() == ']') {
                    parser.consume(']');
                    return true;
                }
                parser.setError("Expected ',' or ']' in strings array");
                return false;
            }
        }

        return parser.skipValue();
    });

    if (!parsedRoot)
        return fail(parser.error());

    parser.skipWhitespace();
    if (!parser.atEnd()) {
        parser.setError("Unexpected trailing content after JSON root object");
        return fail(parser.error());
    }

    if (!hasStringCount && !profile.strings.empty())
        profile.instrument.stringCount = static_cast<std::uint8_t>(
            std::min<std::size_t>(profile.strings.size(), 255));

    // Backwards compatibility: pre-"target_hz" profiles target 12-TET.
    for (std::size_t i = 0; i < profile.strings.size(); ++i) {
        if (!stringHasTargetHz[i]) {
            StringCalibrationProfile& sp = profile.strings[i];
            sp.targetHz = Tuning::midiToHz(static_cast<double>(sp.midiNote), profile.instrument.referenceA4Hz);
        }
    }

    std::string validationError;
    if (!validateGuitarProfile(profile, &validationError))
        return fail(validationError);

    return profile;
}

} // namespace choralim::core
