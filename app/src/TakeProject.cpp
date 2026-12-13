// SPDX-License-Identifier: GPL-3.0-or-later
#include "TakeProject.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace choralim::app {
namespace {

static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559,
              "TakeProject requires IEEE-754 32-bit float.");
static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559,
              "TakeProject requires IEEE-754 64-bit double.");

constexpr std::array<std::uint8_t, 8> kMagic{'C', 'H', 'R', 'L', 'M', 'P', 'R', 'J'};
constexpr std::uint32_t kHeaderSize = 36u;
constexpr std::uint32_t kSectionsFlag = 1u;
constexpr std::uint32_t kHeaderCrcOffset = 32u;
constexpr std::uint32_t kTrailerSize = 4u;
constexpr std::uint32_t kMinMetadataBytes = 24u;
constexpr std::uint32_t kMaxMetadataBytes = 16u * 1024u * 1024u;
constexpr std::uint32_t kMinProfileBytes = 2u;
constexpr std::uint32_t kMaxProfileBytes = 4u * 1024u * 1024u;
constexpr std::uint32_t kMaxNotes = 131072u;
constexpr std::uint16_t kMaxAlternativesPerNote = 64u;
constexpr std::uint8_t kMaxTechniqueBytes = 16u;
constexpr std::size_t kMinNoteRecordBytes = 60u;
constexpr std::size_t kAlternativeRecordBytes = 16u;
constexpr std::uint64_t kMaxTotalSamples = static_cast<std::uint64_t>(TakeProject::kMaxDurationSeconds * TakeProject::kMaxSampleRate);
constexpr std::uint64_t kMaxProjectFileBytes =
    static_cast<std::uint64_t>(kHeaderSize) +
    static_cast<std::uint64_t>(kMaxMetadataBytes) +
    static_cast<std::uint64_t>(kMaxProfileBytes) +
    kMaxTotalSamples * sizeof(float) +
    static_cast<std::uint64_t>(kTrailerSize);
constexpr std::size_t kAudioChunkSamples = 16384u;
constexpr double kMaxNoteOffsetSec = TakeProject::kMaxDurationSeconds + 10.0;

constexpr std::array<std::string_view, 8> kSupportedTechniques{
    "", "h", "p", "/", "\\", "b", "~", "PM",
};

// Standard IEEE 802.3 CRC-32 (reflected polynomial 0xEDB88320).
constexpr std::array<std::uint32_t, 256> makeCrc32Table() noexcept
{
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256u; ++i) {
        std::uint32_t c = i;
        for (int bit = 0; bit < 8; ++bit)
            c = (c & 1u) != 0u ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
        table[i] = c;
    }
    return table;
}

constexpr auto kCrc32Table = makeCrc32Table();

struct Crc32 {
    std::uint32_t state = 0xFFFFFFFFu;

    void update(const std::uint8_t* data, std::size_t size) noexcept
    {
        std::uint32_t c = state;
        for (std::size_t i = 0; i < size; ++i)
            c = kCrc32Table[(c ^ data[i]) & 0xFFu] ^ (c >> 8u);
        state = c;
    }

    [[nodiscard]] std::uint32_t finish() const noexcept { return state ^ 0xFFFFFFFFu; }
};

std::uint32_t computeCrc32(const std::uint8_t* data, std::size_t size) noexcept
{
    Crc32 crc;
    crc.update(data, size);
    return crc.finish();
}

void appendU8(std::vector<std::uint8_t>& out, std::uint8_t v)
{
    out.push_back(v);
}

void appendU16LE(std::vector<std::uint8_t>& out, std::uint16_t v)
{
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
}

void appendU32LE(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 24u) & 0xFFu));
}

void appendI32LE(std::vector<std::uint8_t>& out, std::int32_t v)
{
    appendU32LE(out, static_cast<std::uint32_t>(v));
}

void appendU64LE(std::vector<std::uint8_t>& out, std::uint64_t v)
{
    for (unsigned shift = 0; shift < 64u; shift += 8u)
        out.push_back(static_cast<std::uint8_t>((v >> shift) & 0xFFu));
}

void appendF64LE(std::vector<std::uint8_t>& out, double v)
{
    appendU64LE(out, std::bit_cast<std::uint64_t>(v));
}

std::uint16_t loadU16LE(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) |
        (static_cast<std::uint16_t>(p[1]) << 8u));
}

std::uint32_t loadU32LE(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8u) |
           (static_cast<std::uint32_t>(p[2]) << 16u) |
           (static_cast<std::uint32_t>(p[3]) << 24u);
}

std::uint64_t loadU64LE(const std::uint8_t* p) noexcept
{
    std::uint64_t v = 0;
    for (unsigned i = 0; i < 8u; ++i)
        v |= static_cast<std::uint64_t>(p[i]) << (i * 8u);
    return v;
}

class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size)
    {
    }

    [[nodiscard]] std::size_t remaining() const noexcept { return size_ - pos_; }

    std::uint8_t readU8()
    {
        require(1u);
        return data_[pos_++];
    }

    std::uint16_t readU16LE()
    {
        require(2u);
        const auto v = loadU16LE(data_ + pos_);
        pos_ += 2u;
        return v;
    }

    std::uint32_t readU32LE()
    {
        require(4u);
        const auto v = loadU32LE(data_ + pos_);
        pos_ += 4u;
        return v;
    }

    std::int32_t readI32LE()
    {
        return static_cast<std::int32_t>(readU32LE());
    }

    std::uint64_t readU64LE()
    {
        require(8u);
        const auto v = loadU64LE(data_ + pos_);
        pos_ += 8u;
        return v;
    }

    double readF64LE()
    {
        return std::bit_cast<double>(readU64LE());
    }

    std::string readString(std::size_t len)
    {
        require(len);
        std::string s(reinterpret_cast<const char*>(data_ + pos_), len);
        pos_ += len;
        return s;
    }

private:
    void require(std::size_t n) const
    {
        if (n > size_ - pos_)
            throw std::runtime_error("Project file metadata is truncated.");
    }

    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t pos_ = 0;
};

std::uint64_t maxSamplesForRate(double sampleRate) noexcept
{
    const double raw = std::round(sampleRate * TakeProject::kMaxDurationSeconds);
    if (!std::isfinite(raw) || raw < 1.0)
        return 0;
    return static_cast<std::uint64_t>(raw);
}

bool isValidTechnique(std::string_view technique) noexcept
{
    return std::find(kSupportedTechniques.begin(), kSupportedTechniques.end(), technique) !=
           kSupportedTechniques.end();
}

bool isValidUnitInterval(double value) noexcept
{
    return std::isfinite(value) && value >= 0.0 && value <= 1.0;
}

void validateFingeringPosition(int stringNumber, int fret, int stringCount, const char* context)
{
    if (stringNumber < 1 || stringNumber > stringCount)
        throw std::runtime_error(std::string(context) + " string number is out of range for this tuning.");
    if (fret < 0 || fret > 24)
        throw std::runtime_error(std::string(context) + " fret must be between 0 and 24.");
}

void validateCommonFields(double sampleRate,
                          std::uint64_t sampleCount,
                          const core::GuitarProfile& profile,
                          int singleString,
                          int bpm,
                          int beatsPerBar)
{
    if (!std::isfinite(sampleRate) ||
        sampleRate < TakeProject::kMinSampleRate ||
        sampleRate > TakeProject::kMaxSampleRate)
        throw std::runtime_error("Project sample rate must be between 8000 and 384000 Hz.");

    if (sampleCount == 0u)
        throw std::runtime_error("Project audio cannot be empty.");

    const std::uint64_t limit = maxSamplesForRate(sampleRate);
    if (limit == 0u || sampleCount > limit || sampleCount > kMaxTotalSamples)
        throw std::runtime_error("Project audio exceeds the five-minute limit.");

    std::string profileError;
    if (!core::validateGuitarProfile(profile, &profileError))
        throw std::runtime_error("Invalid guitar profile: " + profileError);

    const int stringCount = static_cast<int>(profile.instrument.stringCount);
    if (singleString < 0 || singleString > stringCount)
        throw std::runtime_error("Project singleString is out of range for the guitar profile.");

    if (bpm < core::TabDocument::kMinBpm || bpm > core::TabDocument::kMaxBpm)
        throw std::runtime_error("Project BPM must be between 30 and 300.");

    if (beatsPerBar < core::TabDocument::kMinBeatsPerBar ||
        beatsPerBar > core::TabDocument::kMaxBeatsPerBar)
        throw std::runtime_error("Project beatsPerBar must be between 2 and 12.");
}

struct ActiveNoteValidator {
    int stringCount = 6;
    double durationSec;
    double lastOnsetSec = -1.0;
    std::unordered_set<int> seenPositiveIds;
    std::map<int, unsigned> chordOccupied;

    ActiveNoteValidator(int strings, double duration) : stringCount(strings), durationSec(duration) {}

    void validate(const core::TabNote& note)
    {
        if (!note.position.has_value())
            throw std::runtime_error("Project contains an inactive tombstone note.");

        if (note.id < 1 || note.id == std::numeric_limits<int>::max())
            throw std::runtime_error("Invalid project note ID.");
        if (!seenPositiveIds.insert(note.id).second)
            throw std::runtime_error("Project contains duplicate note ids.");

        if (note.chord < 0)
            throw std::runtime_error("Project note chord index cannot be negative.");

        if (!std::isfinite(note.onsetSec) || !std::isfinite(note.offsetSec) ||
            note.onsetSec < 0.0 || note.onsetSec >= durationSec ||
            note.offsetSec <= note.onsetSec || note.offsetSec > kMaxNoteOffsetSec)
            throw std::runtime_error("Project note has invalid onset/offset timing.");

        if (lastOnsetSec >= 0.0 && note.onsetSec < lastOnsetSec)
            throw std::runtime_error("Project notes must be ordered by non-decreasing onsetSec.");
        lastOnsetSec = note.onsetSec;

        if (!isValidUnitInterval(note.velocity))
            throw std::runtime_error("Project note velocity must be finite and in [0, 1].");

        validateFingeringPosition(note.position->stringNumber, note.position->fret, stringCount, "Note");

        if (note.chord > 0) {
            const unsigned bit = 1u << static_cast<unsigned>(note.position->stringNumber);
            unsigned& mask = chordOccupied[note.chord];
            if ((mask & bit) != 0u)
                throw std::runtime_error("Project chord assigns two active notes to the same string.");
            mask |= bit;
        }

        if (!isValidTechnique(note.technique))
            throw std::runtime_error("Project note has an unsupported technique marker.");

        if (note.inserted) {
            if (!note.alternatives.empty())
                throw std::runtime_error("Inserted notes cannot have inferred fingerings.");
            if (note.original.stringNumber != 0 || note.original.fret != 0 || note.original.confidence != 0.0)
                throw std::runtime_error("Inserted project note must have empty original fingering (stringNumber == 0).");
        } else {
            validateFingeringPosition(note.original.stringNumber, note.original.fret, stringCount,
                                      "Original note");
            if (!isValidUnitInterval(note.original.confidence))
                throw std::runtime_error("Original note confidence must be finite and in [0, 1].");
        }

        if (note.alternatives.size() > kMaxAlternativesPerNote)
            throw std::runtime_error("Project note has too many alternate voicings.");

        for (const auto& alt : note.alternatives) {
            validateFingeringPosition(alt.stringNumber, alt.fret, stringCount, "Alternative note");
            if (!isValidUnitInterval(alt.confidence))
                throw std::runtime_error("Alternative note confidence must be finite and in [0, 1].");
        }
    }
};

bool writeExact(juce::OutputStream& stream, const void* data, std::size_t bytes)
{
    const auto* ptr = static_cast<const std::uint8_t*>(data);
    std::size_t remaining = bytes;
    while (remaining > 0u) {
        const std::size_t chunk = std::min<std::size_t>(remaining, 1u << 24u);
        if (!stream.write(ptr, chunk))
            return false;
        ptr += chunk;
        remaining -= chunk;
    }
    return true;
}

void readExact(juce::InputStream& stream, void* dst, std::size_t bytes, const char* context)
{
    auto* ptr = static_cast<std::uint8_t*>(dst);
    std::size_t remaining = bytes;
    while (remaining > 0u) {
        const int chunk = static_cast<int>(std::min<std::size_t>(remaining, 1u << 24u));
        const int got = stream.read(ptr, chunk);
        if (got != chunk)
            throw std::runtime_error(std::string("Unexpected end of file while reading ") + context + ".");
        ptr += static_cast<std::size_t>(got);
        remaining -= static_cast<std::size_t>(got);
    }
}

void encodeFloatChunkLE(const float* src, std::size_t count, std::uint8_t* dst) noexcept
{
    if constexpr (std::endian::native == std::endian::little) {
        std::memcpy(dst, src, count * sizeof(float));
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            const auto bits = std::bit_cast<std::uint32_t>(src[i]);
            dst[i * 4u + 0u] = static_cast<std::uint8_t>(bits & 0xFFu);
            dst[i * 4u + 1u] = static_cast<std::uint8_t>((bits >> 8u) & 0xFFu);
            dst[i * 4u + 2u] = static_cast<std::uint8_t>((bits >> 16u) & 0xFFu);
            dst[i * 4u + 3u] = static_cast<std::uint8_t>((bits >> 24u) & 0xFFu);
        }
    }
}

void decodeFloatChunkLE(const std::uint8_t* src, std::size_t count, float* dst)
{
    for (std::size_t i = 0; i < count; ++i) {
        const float value = std::bit_cast<float>(loadU32LE(src + i * 4u));
        if (!std::isfinite(value))
            throw std::runtime_error("Project audio contains non-finite samples.");
        dst[i] = value;
    }
}

} // namespace

void TakeProject::validateSection(int bar, const juce::String& name)
{
    constexpr int lastBar = static_cast<int>(kMaxDurationSeconds * core::TabDocument::kMaxBpm /
                                              (60 * core::TabDocument::kMinBeatsPerBar));
    if (bar < 1 || bar > lastBar || name.trim().isEmpty() || name.length() > 40 ||
        name.containsAnyOf("\r\n\t"))
        throw std::invalid_argument("Use a valid bar and a section name of up to 40 characters.");
}

juce::Result TakeProject::write(const juce::File& target) const
{
    if (target == juce::File{} || target.isDirectory())
        return juce::Result::fail("Choose a valid project file path.");

    try {
        validateCommonFields(sampleRate,
                             static_cast<std::uint64_t>(samples.size()),
                             profile,
                             singleString,
                             bpm,
                             beatsPerBar);

        for (float s : samples) {
            if (!std::isfinite(s))
                return juce::Result::fail("Project audio contains non-finite samples.");
        }

        const int stringCount = static_cast<int>(profile.instrument.stringCount);
        std::vector<const core::TabNote*> activeNotes;
        activeNotes.reserve(notes.size());
        ActiveNoteValidator noteValidator(stringCount, static_cast<double>(samples.size()) / sampleRate);
        for (const auto& note : notes) {
            if (!note.position.has_value())
                continue; // Strip undo tombstones.
            if (activeNotes.size() >= kMaxNotes)
                return juce::Result::fail("Project exceeds maximum note count.");
            noteValidator.validate(note);
            activeNotes.push_back(&note);
        }

        const std::string profileJson = core::guitarProfileToJson(profile);
        if (profileJson.size() < kMinProfileBytes || profileJson.size() > kMaxProfileBytes)
            return juce::Result::fail("Serialized guitar profile exceeds size limits.");
        if (profileJson.find('\0') != std::string::npos ||
            !juce::CharPointer_UTF8::isValidString(profileJson.data(), static_cast<int>(profileJson.size())))
            return juce::Result::fail("Serialized guitar profile is not valid UTF-8.");

        // Serialize project metadata (little-endian binary).
        std::vector<std::uint8_t> meta;
        meta.reserve(kMinMetadataBytes + activeNotes.size() * 80u);
        appendF64LE(meta, sampleRate);
        appendI32LE(meta, static_cast<std::int32_t>(singleString));
        appendI32LE(meta, static_cast<std::int32_t>(bpm));
        appendI32LE(meta, static_cast<std::int32_t>(beatsPerBar));
        appendU32LE(meta, static_cast<std::uint32_t>(activeNotes.size()));

        for (const core::TabNote* notePtr : activeNotes) {
            const auto& note = *notePtr;
            appendI32LE(meta, static_cast<std::int32_t>(note.id));
            appendI32LE(meta, static_cast<std::int32_t>(note.chord));
            appendF64LE(meta, note.onsetSec);
            appendF64LE(meta, note.offsetSec);
            appendF64LE(meta, note.velocity);
            appendI32LE(meta, static_cast<std::int32_t>(note.original.stringNumber));
            appendI32LE(meta, static_cast<std::int32_t>(note.original.fret));
            appendF64LE(meta, note.original.confidence);
            appendI32LE(meta, static_cast<std::int32_t>(note.position->stringNumber));
            appendI32LE(meta, static_cast<std::int32_t>(note.position->fret));
            appendU8(meta, note.inserted ? 1u : 0u);
            appendU8(meta, static_cast<std::uint8_t>(note.technique.size()));
            meta.insert(meta.end(),
                        reinterpret_cast<const std::uint8_t*>(note.technique.data()),
                        reinterpret_cast<const std::uint8_t*>(note.technique.data() + note.technique.size()));
            appendU16LE(meta, static_cast<std::uint16_t>(note.alternatives.size()));
            for (const auto& alt : note.alternatives) {
                appendI32LE(meta, static_cast<std::int32_t>(alt.stringNumber));
                appendI32LE(meta, static_cast<std::int32_t>(alt.fret));
                appendF64LE(meta, alt.confidence);
            }
        }

        // Keep unmarked files byte-compatible with the first project reader.
        if (!sections.empty()) {
            if (sections.size() > kMaxSections)
                throw std::invalid_argument("Too many song sections.");
            appendU16LE(meta, static_cast<std::uint16_t>(sections.size()));
            for (const auto& [bar, name] : sections) {
                validateSection(bar, name);
                const auto utf8 = name.toStdString();
                appendU16LE(meta, static_cast<std::uint16_t>(bar));
                appendU16LE(meta, static_cast<std::uint16_t>(utf8.size()));
                meta.insert(meta.end(), utf8.begin(), utf8.end());
            }
        }

        if (meta.size() < kMinMetadataBytes || meta.size() > kMaxMetadataBytes)
            return juce::Result::fail("Serialized project metadata exceeds size limits.");

        // Build 36-byte checksummed header.
        std::vector<std::uint8_t> header;
        header.reserve(kHeaderSize);
        header.insert(header.end(), kMagic.begin(), kMagic.end());
        appendU32LE(header, kFormatVersion);
        appendU32LE(header, sections.empty() ? 0u : kSectionsFlag);
        appendU32LE(header, static_cast<std::uint32_t>(meta.size()));
        appendU32LE(header, static_cast<std::uint32_t>(profileJson.size()));
        appendU64LE(header, static_cast<std::uint64_t>(samples.size()));
        appendU32LE(header, computeCrc32(header.data(), kHeaderCrcOffset));

        // Atomic write via juce::TemporaryFile.
        juce::TemporaryFile temporary(target);
        auto stream = temporary.getFile().createOutputStream();
        if (!stream || !stream->openedOk())
            return juce::Result::fail("Could not write to the selected folder.");

        if (!writeExact(*stream, header.data(), header.size()))
            return juce::Result::fail("Could not write project file header.");

        Crc32 payloadCrc;
        payloadCrc.update(meta.data(), meta.size());
        if (!writeExact(*stream, meta.data(), meta.size()))
            return juce::Result::fail("Could not write project metadata.");

        const auto* profileBytes = reinterpret_cast<const std::uint8_t*>(profileJson.data());
        payloadCrc.update(profileBytes, profileJson.size());
        if (!writeExact(*stream, profileBytes, profileJson.size()))
            return juce::Result::fail("Could not write guitar profile.");

        std::vector<std::uint8_t> chunkBuf(kAudioChunkSamples * sizeof(float));
        std::size_t offset = 0u;
        while (offset < samples.size()) {
            const std::size_t count = std::min(kAudioChunkSamples, samples.size() - offset);
            const std::size_t byteCount = count * sizeof(float);
            encodeFloatChunkLE(samples.data() + offset, count, chunkBuf.data());
            payloadCrc.update(chunkBuf.data(), byteCount);
            if (!writeExact(*stream, chunkBuf.data(), byteCount))
                return juce::Result::fail("Could not write project audio.");
            offset += count;
        }

        std::vector<std::uint8_t> trailer;
        trailer.reserve(kTrailerSize);
        appendU32LE(trailer, payloadCrc.finish());
        if (!writeExact(*stream, trailer.data(), trailer.size()))
            return juce::Result::fail("Could not write project checksum.");

        stream->flush();
        if (stream->getStatus().failed())
            return stream->getStatus();
        stream.reset();

        if (!temporary.overwriteTargetFileWithTemporary())
            return juce::Result::fail("Could not replace the selected project file.");

        return juce::Result::ok();
    } catch (const std::exception& e) {
        return juce::Result::fail(juce::String::fromUTF8(e.what()));
    }
}

TakeProject TakeProject::read(const juce::File& file)
{
    if (file == juce::File{} || !file.existsAsFile())
        throw std::runtime_error("Project file does not exist.");

    const juce::int64 rawSize = file.getSize();
    if (rawSize < static_cast<juce::int64>(kHeaderSize + kTrailerSize))
        throw std::runtime_error("Project file is too small or truncated.");
    if (static_cast<std::uint64_t>(rawSize) > kMaxProjectFileBytes)
        throw std::runtime_error("Project file exceeds maximum supported size.");

    const auto fileSize = static_cast<std::uint64_t>(rawSize);

    auto stream = file.createInputStream();
    if (!stream || !stream->openedOk())
        throw std::runtime_error("Could not open project file.");
    if (stream->getTotalLength() != rawSize)
        throw std::runtime_error("Project file size could not be verified.");

    std::array<std::uint8_t, kHeaderSize> header{};
    readExact(*stream, header.data(), header.size(), "header");

    if (!std::equal(kMagic.begin(), kMagic.end(), header.begin()))
        throw std::runtime_error("Not a Choralim project file.");

    const std::uint32_t expectedHeaderCrc = loadU32LE(header.data() + kHeaderCrcOffset);
    const std::uint32_t actualHeaderCrc = computeCrc32(header.data(), kHeaderCrcOffset);
    if (expectedHeaderCrc != actualHeaderCrc)
        throw std::runtime_error("Project file header is corrupted (checksum mismatch).");

    const std::uint32_t version = loadU32LE(header.data() + 8u);
    if (version != kFormatVersion)
        throw std::runtime_error("Unsupported Choralim project version " + std::to_string(version) + ".");

    const std::uint32_t flags = loadU32LE(header.data() + 12u);
    if ((flags & ~kSectionsFlag) != 0u)
        throw std::runtime_error("Unsupported Choralim project flags.");

    const std::uint32_t metaBytes = loadU32LE(header.data() + 16u);
    const std::uint32_t profileBytes = loadU32LE(header.data() + 20u);
    const std::uint64_t sampleCount = loadU64LE(header.data() + 24u);

    if (metaBytes < kMinMetadataBytes || metaBytes > kMaxMetadataBytes)
        throw std::runtime_error("Project file metadata length is out of bounds.");
    if (profileBytes < kMinProfileBytes || profileBytes > kMaxProfileBytes)
        throw std::runtime_error("Project file profile length is out of bounds.");
    if (sampleCount == 0u || sampleCount > kMaxTotalSamples)
        throw std::runtime_error("Project file sample count is out of bounds.");

    const std::uint64_t expectedFileSize =
        static_cast<std::uint64_t>(kHeaderSize) +
        static_cast<std::uint64_t>(metaBytes) +
        static_cast<std::uint64_t>(profileBytes) +
        sampleCount * sizeof(float) +
        static_cast<std::uint64_t>(kTrailerSize);

    if (expectedFileSize != fileSize)
        throw std::runtime_error("Project file length does not match header (truncated or trailing data).");

    Crc32 payloadCrc;

    std::vector<std::uint8_t> metaBuf(metaBytes);
    readExact(*stream, metaBuf.data(), metaBuf.size(), "metadata");
    payloadCrc.update(metaBuf.data(), metaBuf.size());

    std::string profileJson(profileBytes, '\0');
    readExact(*stream, profileJson.data(), profileJson.size(), "guitar profile");
    payloadCrc.update(reinterpret_cast<const std::uint8_t*>(profileJson.data()), profileJson.size());

    if (profileJson.find('\0') != std::string::npos ||
        !juce::CharPointer_UTF8::isValidString(profileJson.data(), static_cast<int>(profileJson.size())))
        throw std::runtime_error("Project guitar profile is not valid UTF-8.");

    std::string profileError;
    auto parsedProfile = core::guitarProfileFromJson(profileJson, &profileError);
    if (!parsedProfile.has_value())
        throw std::runtime_error("Invalid guitar profile in project file: " + profileError);

    TakeProject project;
    project.profile = std::move(*parsedProfile);

    ByteReader reader(metaBuf.data(), metaBuf.size());
    project.sampleRate = reader.readF64LE();
    project.singleString = static_cast<int>(reader.readI32LE());
    project.bpm = static_cast<int>(reader.readI32LE());
    project.beatsPerBar = static_cast<int>(reader.readI32LE());
    const std::uint32_t noteCount = reader.readU32LE();

    validateCommonFields(project.sampleRate,
                         sampleCount,
                         project.profile,
                         project.singleString,
                         project.bpm,
                         project.beatsPerBar);

    if (noteCount > kMaxNotes)
        throw std::runtime_error("Project file note count exceeds maximum supported limit.");
    if (static_cast<std::uint64_t>(noteCount) * kMinNoteRecordBytes > reader.remaining())
        throw std::runtime_error("Project file note count exceeds available metadata bytes.");

    const int stringCount = static_cast<int>(project.profile.instrument.stringCount);
    project.notes.reserve(noteCount);
    ActiveNoteValidator noteValidator(stringCount, static_cast<double>(sampleCount) / project.sampleRate);

    for (std::uint32_t i = 0; i < noteCount; ++i) {
        core::TabNote note;
        note.id = static_cast<int>(reader.readI32LE());
        note.chord = static_cast<int>(reader.readI32LE());
        note.onsetSec = reader.readF64LE();
        note.offsetSec = reader.readF64LE();
        note.velocity = reader.readF64LE();
        note.original.stringNumber = static_cast<int>(reader.readI32LE());
        note.original.fret = static_cast<int>(reader.readI32LE());
        note.original.confidence = reader.readF64LE();
        const int posString = static_cast<int>(reader.readI32LE());
        const int posFret = static_cast<int>(reader.readI32LE());
        note.position = core::TabPosition{posString, posFret};

        const std::uint8_t insertedByte = reader.readU8();
        if (insertedByte != 0u && insertedByte != 1u)
            throw std::runtime_error("Project note has invalid inserted flag.");
        note.inserted = (insertedByte == 1u);

        const std::uint8_t techLen = reader.readU8();
        if (techLen > kMaxTechniqueBytes)
            throw std::runtime_error("Project note technique exceeds maximum length.");
        note.technique = reader.readString(techLen);

        const std::uint16_t altCount = reader.readU16LE();
        if (altCount > kMaxAlternativesPerNote)
            throw std::runtime_error("Project note alternative count exceeds maximum limit.");
        if (static_cast<std::uint64_t>(altCount) * kAlternativeRecordBytes > reader.remaining())
            throw std::runtime_error("Project note alternative count exceeds available metadata bytes.");
        note.alternatives.reserve(altCount);
        for (std::uint16_t a = 0; a < altCount; ++a) {
            core::Fingering alt;
            alt.stringNumber = static_cast<int>(reader.readI32LE());
            alt.fret = static_cast<int>(reader.readI32LE());
            alt.confidence = reader.readF64LE();
            note.alternatives.push_back(alt);
        }

        noteValidator.validate(note);
        project.notes.push_back(std::move(note));
    }

    if ((flags & kSectionsFlag) != 0u) {
        const auto count = reader.readU16LE();
        if (count == 0 || count > kMaxSections)
            throw std::runtime_error("Invalid song section count.");
        for (unsigned i = 0; i < count; ++i) {
            const int bar = reader.readU16LE();
            const auto text = reader.readString(reader.readU16LE());
            if (text.size() > 160 || text.find('\0') != std::string::npos ||
                !juce::CharPointer_UTF8::isValidString(text.data(), static_cast<int>(text.size())))
                throw std::runtime_error("Invalid UTF-8 in song section.");
            const auto name = juce::String::fromUTF8(text.data(), static_cast<int>(text.size()));
            validateSection(bar, name);
            if (!project.sections.emplace(bar, name).second)
                throw std::runtime_error("Duplicate song section bar.");
        }
    }
    if (reader.remaining() != 0u)
        throw std::runtime_error("Project metadata contains unexpected trailing bytes.");

    project.samples.resize(static_cast<std::size_t>(sampleCount));
    std::vector<std::uint8_t> chunkBuf(kAudioChunkSamples * sizeof(float));
    std::size_t offset = 0u;
    const auto totalSamples = static_cast<std::size_t>(sampleCount);
    while (offset < totalSamples) {
        const std::size_t count = std::min(kAudioChunkSamples, totalSamples - offset);
        const std::size_t byteCount = count * sizeof(float);
        readExact(*stream, chunkBuf.data(), byteCount, "audio samples");
        payloadCrc.update(chunkBuf.data(), byteCount);
        decodeFloatChunkLE(chunkBuf.data(), count, project.samples.data() + offset);
        offset += count;
    }

    std::array<std::uint8_t, kTrailerSize> trailer{};
    readExact(*stream, trailer.data(), trailer.size(), "checksum trailer");

    if (!stream->isExhausted())
        throw std::runtime_error("Project file contains unexpected trailing bytes.");

    const std::uint32_t expectedPayloadCrc = loadU32LE(trailer.data());
    if (expectedPayloadCrc != payloadCrc.finish())
        throw std::runtime_error("Project file is corrupted (checksum mismatch).");

    return project;
}

} // namespace choralim::app
