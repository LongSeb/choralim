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
#include <optional>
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
constexpr std::uint32_t kWetStereoFlag = 2u;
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
constexpr std::uint64_t kMaxTakeOverheadBytes =
    static_cast<std::uint64_t>(kHeaderSize) +
    static_cast<std::uint64_t>(kMaxMetadataBytes) +
    static_cast<std::uint64_t>(kMaxProfileBytes) +
    static_cast<std::uint64_t>(kTrailerSize);
constexpr std::uint64_t kMaxProjectFileBytes =
    kMaxTakeOverheadBytes + TakeSet::kMaxTotalAudioBytes;
constexpr std::size_t kAudioChunkSamples = 16384u;
constexpr double kMaxNoteOffsetSec = TakeProject::kMaxDurationSeconds + 10.0;

// Portable `.choralimset` multi-take container constants.
constexpr std::array<std::uint8_t, 8> kSetMagic{'C', 'H', 'R', 'L', 'M', 'S', 'E', 'T'};
constexpr std::uint32_t kSetHeaderSize = 32u;
constexpr std::uint32_t kSetHeaderCrcOffset = 28u;
constexpr std::uint32_t kSetTrailerSize = 4u;
constexpr std::uint32_t kMinSetManifestEntryBytes = 18u; // payloadBytes(8) + positionSeconds(8) + nameLen(2)
constexpr std::uint16_t kMaxTakeNameBytes = 1024u;
constexpr std::uint32_t kMaxSetManifestBytes =
    static_cast<std::uint32_t>(TakeSet::kMaxTakes) * (kMinSetManifestEntryBytes + kMaxTakeNameBytes);
constexpr std::uint64_t kMinSetFileBytes =
    static_cast<std::uint64_t>(kSetHeaderSize) +
    static_cast<std::uint64_t>(kMinSetManifestEntryBytes) +
    static_cast<std::uint64_t>(kHeaderSize) +
    static_cast<std::uint64_t>(kTrailerSize) +
    static_cast<std::uint64_t>(kSetTrailerSize);
constexpr std::uint64_t kMaxSetFileBytes =
    static_cast<std::uint64_t>(kSetHeaderSize) +
    static_cast<std::uint64_t>(kMaxSetManifestBytes) +
    static_cast<std::uint64_t>(TakeSet::kMaxTakes) * kMaxTakeOverheadBytes +
    TakeSet::kMaxTotalAudioBytes +
    static_cast<std::uint64_t>(kSetTrailerSize);

constexpr std::array<std::string_view, 9> kSupportedTechniques{
    "", "h", "p", "/", "\\", "b", "~", "PM", "x",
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

void storeU32LE(std::uint8_t* dst, std::uint32_t v) noexcept
{
    dst[0] = static_cast<std::uint8_t>(v & 0xFFu);
    dst[1] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
    dst[2] = static_cast<std::uint8_t>((v >> 16u) & 0xFFu);
    dst[3] = static_cast<std::uint8_t>((v >> 24u) & 0xFFu);
}

void storeU64LE(std::uint8_t* dst, std::uint64_t v) noexcept
{
    for (unsigned i = 0; i < 8u; ++i)
        dst[i] = static_cast<std::uint8_t>((v >> (i * 8u)) & 0xFFu);
}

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

bool writeChunk(juce::OutputStream& stream,
                const void* data,
                std::size_t bytes,
                Crc32* crc1 = nullptr,
                Crc32* crc2 = nullptr)
{
    const auto* ptr = static_cast<const std::uint8_t*>(data);
    if (crc1 != nullptr)
        crc1->update(ptr, bytes);
    if (crc2 != nullptr)
        crc2->update(ptr, bytes);
    return writeExact(stream, ptr, bytes);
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

void readChunk(juce::InputStream& stream,
               void* dst,
               std::size_t bytes,
               const char* context,
               Crc32* crc1 = nullptr,
               Crc32* crc2 = nullptr)
{
    readExact(stream, dst, bytes, context);
    const auto* ptr = static_cast<const std::uint8_t*>(dst);
    if (crc1 != nullptr)
        crc1->update(ptr, bytes);
    if (crc2 != nullptr)
        crc2->update(ptr, bytes);
}

void encodeFloatChunkLE(const float* src, std::size_t count, std::uint8_t* dst) noexcept
{
    if constexpr (std::endian::native == std::endian::little) {
        std::memcpy(dst, src, count * sizeof(float));
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            const auto bits = std::bit_cast<std::uint32_t>(src[i]);
            storeU32LE(dst + i * 4u, bits);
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

void validateTakeNameUtf8(std::string_view utf8)
{
    if (utf8.size() > kMaxTakeNameBytes)
        throw std::runtime_error("Take name exceeds maximum length.");
    for (unsigned char ch : utf8) {
        if (ch < 0x20u || ch == 0x7Fu)
            throw std::runtime_error("Take name contains unsupported control characters.");
    }
    if (!utf8.empty() &&
        !juce::CharPointer_UTF8::isValidString(utf8.data(), static_cast<int>(utf8.size())))
        throw std::runtime_error("Take name is not valid UTF-8.");
}

void validatePlayheadPosition(double positionSeconds, std::uint64_t sampleCount, double sampleRate)
{
    const double durationSec = static_cast<double>(sampleCount) / sampleRate;
    if (!std::isfinite(positionSeconds) || positionSeconds < 0.0 || positionSeconds > durationSec)
        throw std::runtime_error("Take playhead position must be finite and within take duration.");
}

template <typename WriteBody>
juce::Result writeAtomic(const juce::File& target, WriteBody&& writeBody)
{
    juce::TemporaryFile temporary(target);
    auto stream = temporary.getFile().createOutputStream();
    if (!stream || !stream->openedOk())
        return juce::Result::fail("Could not write to the selected folder.");

    if (const auto result = writeBody(*stream); result.failed())
        return result;

    stream->flush();
    if (stream->getStatus().failed())
        return stream->getStatus();
    stream.reset();

    if (!temporary.overwriteTargetFileWithTemporary())
        return juce::Result::fail("Could not replace the selected project file.");

    return juce::Result::ok();
}

struct PreparedTakeProject {
    std::array<std::uint8_t, kHeaderSize> header{};
    std::vector<std::uint8_t> meta;
    std::string profileJson;
    std::uint64_t totalBytes = 0;
};

PreparedTakeProject prepareTakeProject(const TakeProject& project)
{
    validateCommonFields(project.sampleRate,
                         static_cast<std::uint64_t>(project.samples.size()),
                         project.profile,
                         project.singleString,
                         project.bpm,
                         project.beatsPerBar);

    const bool stereo = !project.wet[0].empty() || !project.wet[1].empty();
    if (stereo && (project.wet[0].size() != project.samples.size()
                   || project.wet[1].size() != project.samples.size()))
        throw std::runtime_error("Stereo playback must match the dry recording length.");
    if (project.audioSampleCount() > TakeSet::kMaxTotalAudioBytes / sizeof(float))
        throw std::runtime_error("Project audio exceeds the 512 MiB limit.");
    for (const auto* channel : {&project.samples, &project.wet[0], &project.wet[1]})
        for (float s : *channel)
            if (!std::isfinite(s))
                throw std::runtime_error("Project audio contains non-finite samples.");

    const int stringCount = static_cast<int>(project.profile.instrument.stringCount);
    std::vector<const core::TabNote*> activeNotes;
    activeNotes.reserve(project.notes.size());
    ActiveNoteValidator noteValidator(stringCount,
                                      static_cast<double>(project.samples.size()) / project.sampleRate);
    for (const auto& note : project.notes) {
        if (!note.position.has_value())
            continue; // Strip undo tombstones.
        if (activeNotes.size() >= kMaxNotes)
            throw std::runtime_error("Project exceeds maximum note count.");
        noteValidator.validate(note);
        activeNotes.push_back(&note);
    }

    PreparedTakeProject prepared;
    prepared.profileJson = core::guitarProfileToJson(project.profile);
    if (prepared.profileJson.size() < kMinProfileBytes || prepared.profileJson.size() > kMaxProfileBytes)
        throw std::runtime_error("Serialized guitar profile exceeds size limits.");
    if (prepared.profileJson.find('\0') != std::string::npos ||
        !juce::CharPointer_UTF8::isValidString(prepared.profileJson.data(),
                                               static_cast<int>(prepared.profileJson.size())))
        throw std::runtime_error("Serialized guitar profile is not valid UTF-8.");

    // Serialize project metadata (little-endian binary).
    auto& meta = prepared.meta;
    meta.reserve(kMinMetadataBytes + activeNotes.size() * 80u);
    appendF64LE(meta, project.sampleRate);
    appendI32LE(meta, static_cast<std::int32_t>(project.singleString));
    appendI32LE(meta, static_cast<std::int32_t>(project.bpm));
    appendI32LE(meta, static_cast<std::int32_t>(project.beatsPerBar));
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
    if (!project.sections.empty()) {
        if (project.sections.size() > TakeProject::kMaxSections)
            throw std::invalid_argument("Too many song sections.");
        appendU16LE(meta, static_cast<std::uint16_t>(project.sections.size()));
        for (const auto& [bar, name] : project.sections) {
            TakeProject::validateSection(bar, name);
            const auto utf8 = name.toStdString();
            appendU16LE(meta, static_cast<std::uint16_t>(bar));
            appendU16LE(meta, static_cast<std::uint16_t>(utf8.size()));
            meta.insert(meta.end(), utf8.begin(), utf8.end());
        }
    }

    if (meta.size() < kMinMetadataBytes || meta.size() > kMaxMetadataBytes)
        throw std::runtime_error("Serialized project metadata exceeds size limits.");

    // Build 36-byte checksummed header.
    std::copy(kMagic.begin(), kMagic.end(), prepared.header.begin());
    storeU32LE(prepared.header.data() + 8u, TakeProject::kFormatVersion);
    storeU32LE(prepared.header.data() + 12u, (project.sections.empty() ? 0u : kSectionsFlag)
                                              | (stereo ? kWetStereoFlag : 0u));
    storeU32LE(prepared.header.data() + 16u, static_cast<std::uint32_t>(meta.size()));
    storeU32LE(prepared.header.data() + 20u, static_cast<std::uint32_t>(prepared.profileJson.size()));
    storeU64LE(prepared.header.data() + 24u, static_cast<std::uint64_t>(project.samples.size()));
    storeU32LE(prepared.header.data() + kHeaderCrcOffset,
               computeCrc32(prepared.header.data(), kHeaderCrcOffset));

    prepared.totalBytes =
        static_cast<std::uint64_t>(kHeaderSize) +
        static_cast<std::uint64_t>(meta.size()) +
        static_cast<std::uint64_t>(prepared.profileJson.size()) +
        static_cast<std::uint64_t>(project.audioSampleCount()) * sizeof(float) +
        static_cast<std::uint64_t>(kTrailerSize);

    return prepared;
}

juce::Result writePreparedTakeProject(juce::OutputStream& stream,
                                      const PreparedTakeProject& prepared,
                                      const TakeProject& project,
                                      Crc32* outerCrc)
{
    if (!writeChunk(stream, prepared.header.data(), prepared.header.size(), outerCrc))
        return juce::Result::fail("Could not write project file header.");

    Crc32 payloadCrc;
    if (!writeChunk(stream, prepared.meta.data(), prepared.meta.size(), &payloadCrc, outerCrc))
        return juce::Result::fail("Could not write project metadata.");

    const auto* profileBytes = reinterpret_cast<const std::uint8_t*>(prepared.profileJson.data());
    if (!writeChunk(stream, profileBytes, prepared.profileJson.size(), &payloadCrc, outerCrc))
        return juce::Result::fail("Could not write guitar profile.");

    std::vector<std::uint8_t> chunkBuf(kAudioChunkSamples * sizeof(float));
    for (const auto* channel : {&project.samples, &project.wet[0], &project.wet[1]}) {
        for (std::size_t offset = 0; offset < channel->size(); offset += kAudioChunkSamples) {
            const auto count = std::min(kAudioChunkSamples, channel->size() - offset);
            encodeFloatChunkLE(channel->data() + offset, count, chunkBuf.data());
            if (!writeChunk(stream, chunkBuf.data(), count * sizeof(float), &payloadCrc, outerCrc))
                return juce::Result::fail("Could not write project audio.");
        }
    }

    std::array<std::uint8_t, kTrailerSize> trailer{};
    storeU32LE(trailer.data(), payloadCrc.finish());
    if (!writeChunk(stream, trailer.data(), trailer.size(), outerCrc))
        return juce::Result::fail("Could not write project checksum.");

    return juce::Result::ok();
}

TakeProject readTakeProjectBody(juce::InputStream& stream,
                                const std::array<std::uint8_t, kHeaderSize>& header,
                                std::uint64_t expectedTotalBytes,
                                std::uint64_t maxAudioBytes,
                                Crc32* outerCrc,
                                std::optional<double> requiredPositionSec)
{
    if (!std::equal(kMagic.begin(), kMagic.end(), header.begin()))
        throw std::runtime_error("Not a Choralim project file.");

    const std::uint32_t expectedHeaderCrc = loadU32LE(header.data() + kHeaderCrcOffset);
    const std::uint32_t actualHeaderCrc = computeCrc32(header.data(), kHeaderCrcOffset);
    if (expectedHeaderCrc != actualHeaderCrc)
        throw std::runtime_error("Project file header is corrupted (checksum mismatch).");

    const std::uint32_t version = loadU32LE(header.data() + 8u);
    if (version != TakeProject::kFormatVersion)
        throw std::runtime_error("Unsupported Choralim project version " + std::to_string(version) + ".");

    const std::uint32_t flags = loadU32LE(header.data() + 12u);
    if ((flags & ~(kSectionsFlag | kWetStereoFlag)) != 0u)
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

    const bool stereo = (flags & kWetStereoFlag) != 0u;
    const std::uint64_t audioBytes = sampleCount * sizeof(float) * (stereo ? 3u : 1u);
    if (audioBytes > maxAudioBytes)
        throw std::runtime_error("Take set audio exceeds the 512 MiB limit.");

    const std::uint64_t expectedSize =
        static_cast<std::uint64_t>(kHeaderSize) +
        static_cast<std::uint64_t>(metaBytes) +
        static_cast<std::uint64_t>(profileBytes) +
        audioBytes +
        static_cast<std::uint64_t>(kTrailerSize);

    if (expectedSize != expectedTotalBytes)
        throw std::runtime_error("Project file length does not match header (truncated or trailing data).");

    Crc32 payloadCrc;

    std::vector<std::uint8_t> metaBuf(metaBytes);
    readChunk(stream, metaBuf.data(), metaBuf.size(), "metadata", &payloadCrc, outerCrc);

    std::string profileJson(profileBytes, '\0');
    readChunk(stream, profileJson.data(), profileJson.size(), "guitar profile", &payloadCrc, outerCrc);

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

    if (requiredPositionSec.has_value())
        validatePlayheadPosition(*requiredPositionSec, sampleCount, project.sampleRate);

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
        if (count == 0 || count > TakeProject::kMaxSections)
            throw std::runtime_error("Invalid song section count.");
        for (unsigned i = 0; i < count; ++i) {
            const int bar = reader.readU16LE();
            const auto textLen = reader.readU16LE();
            if (textLen > 160u)
                throw std::runtime_error("Invalid UTF-8 in song section.");
            const auto text = reader.readString(textLen);
            if (text.find('\0') != std::string::npos ||
                !juce::CharPointer_UTF8::isValidString(text.data(), static_cast<int>(text.size())))
                throw std::runtime_error("Invalid UTF-8 in song section.");
            const auto name = juce::String::fromUTF8(text.data(), static_cast<int>(text.size()));
            TakeProject::validateSection(bar, name);
            if (!project.sections.emplace(bar, name).second)
                throw std::runtime_error("Duplicate song section bar.");
        }
    }
    if (reader.remaining() != 0u)
        throw std::runtime_error("Project metadata contains unexpected trailing bytes.");

    project.samples.resize(static_cast<std::size_t>(sampleCount));
    if (stereo)
        for (auto& channel : project.wet)
            channel.resize(project.samples.size());
    std::vector<std::uint8_t> chunkBuf(kAudioChunkSamples * sizeof(float));
    for (auto* channel : {&project.samples, &project.wet[0], &project.wet[1]}) {
        for (std::size_t offset = 0; offset < channel->size(); offset += kAudioChunkSamples) {
            const auto count = std::min(kAudioChunkSamples, channel->size() - offset);
            readChunk(stream, chunkBuf.data(), count * sizeof(float), "audio samples", &payloadCrc, outerCrc);
            decodeFloatChunkLE(chunkBuf.data(), count, channel->data() + offset);
        }
    }

    std::array<std::uint8_t, kTrailerSize> trailer{};
    readChunk(stream, trailer.data(), trailer.size(), "checksum trailer", outerCrc);

    const std::uint32_t expectedPayloadCrc = loadU32LE(trailer.data());
    if (expectedPayloadCrc != payloadCrc.finish())
        throw std::runtime_error("Project file is corrupted (checksum mismatch).");

    return project;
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
        const auto prepared = prepareTakeProject(*this);
        return writeAtomic(target, [&](juce::OutputStream& stream) {
            return writePreparedTakeProject(stream, prepared, *this, nullptr);
        });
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

    auto project = readTakeProjectBody(*stream,
                                       header,
                                       fileSize,
                                       TakeSet::kMaxTotalAudioBytes,
                                       nullptr,
                                       std::nullopt);
    if (!stream->isExhausted())
        throw std::runtime_error("Project file contains unexpected trailing bytes.");

    return project;
}

juce::Result TakeSet::write(const juce::File& target) const
{
    if (target == juce::File{} || target.isDirectory())
        return juce::Result::fail("Choose a valid take set file path.");

    try {
        if (takes.size() < kMinTakes || takes.size() > kMaxTakes)
            return juce::Result::fail("Take set must contain between 1 and 6 takes.");
        if (activeIndex >= takes.size())
            return juce::Result::fail("Take set activeIndex is out of range.");

        std::vector<PreparedTakeProject> preparedTakes;
        preparedTakes.reserve(takes.size());
        std::vector<std::uint8_t> manifest;
        manifest.reserve(takes.size() * (kMinSetManifestEntryBytes + 32u));

        std::uint64_t totalAudioBytes = 0u;
        for (const auto& entry : takes) {
            const std::string nameUtf8 = entry.name.toStdString();
            validateTakeNameUtf8(nameUtf8);

            auto prepared = prepareTakeProject(entry.project);
            validatePlayheadPosition(entry.positionSeconds,
                                     static_cast<std::uint64_t>(entry.project.samples.size()),
                                     entry.project.sampleRate);

            const std::uint64_t takeAudioBytes =
                static_cast<std::uint64_t>(entry.project.audioSampleCount()) * sizeof(float);
            if (takeAudioBytes > kMaxTotalAudioBytes - totalAudioBytes)
                return juce::Result::fail("Take set audio exceeds the 512 MiB limit.");
            totalAudioBytes += takeAudioBytes;

            appendU64LE(manifest, prepared.totalBytes);
            appendF64LE(manifest, entry.positionSeconds);
            appendU16LE(manifest, static_cast<std::uint16_t>(nameUtf8.size()));
            manifest.insert(manifest.end(), nameUtf8.begin(), nameUtf8.end());

            preparedTakes.push_back(std::move(prepared));
        }

        if (manifest.size() > kMaxSetManifestBytes)
            return juce::Result::fail("Take set manifest exceeds size limits.");

        std::array<std::uint8_t, kSetHeaderSize> header{};
        std::copy(kSetMagic.begin(), kSetMagic.end(), header.begin());
        storeU32LE(header.data() + 8u, kFormatVersion);
        storeU32LE(header.data() + 12u, 0u);
        storeU32LE(header.data() + 16u, static_cast<std::uint32_t>(takes.size()));
        storeU32LE(header.data() + 20u, static_cast<std::uint32_t>(activeIndex));
        storeU32LE(header.data() + 24u, static_cast<std::uint32_t>(manifest.size()));
        storeU32LE(header.data() + kSetHeaderCrcOffset,
                   computeCrc32(header.data(), kSetHeaderCrcOffset));

        return writeAtomic(target, [&](juce::OutputStream& stream) -> juce::Result {
            if (!writeExact(stream, header.data(), header.size()))
                return juce::Result::fail("Could not write take set header.");

            Crc32 setPayloadCrc;
            if (!writeChunk(stream, manifest.data(), manifest.size(), &setPayloadCrc))
                return juce::Result::fail("Could not write take set manifest.");

            for (std::size_t i = 0; i < takes.size(); ++i) {
                if (const auto r = writePreparedTakeProject(stream, preparedTakes[i],
                                                            takes[i].project, &setPayloadCrc);
                    r.failed())
                    return r;
            }

            std::array<std::uint8_t, kSetTrailerSize> trailer{};
            storeU32LE(trailer.data(), setPayloadCrc.finish());
            if (!writeExact(stream, trailer.data(), trailer.size()))
                return juce::Result::fail("Could not write take set checksum.");

            return juce::Result::ok();
        });
    } catch (const std::exception& e) {
        return juce::Result::fail(juce::String::fromUTF8(e.what()));
    }
}

TakeSet TakeSet::read(const juce::File& file)
{
    if (file == juce::File{} || !file.existsAsFile())
        throw std::runtime_error("Project file does not exist.");

    const juce::int64 rawSize = file.getSize();
    if (rawSize < static_cast<juce::int64>(kHeaderSize + kTrailerSize))
        throw std::runtime_error("Project file is too small or truncated.");
    if (static_cast<std::uint64_t>(rawSize) > kMaxSetFileBytes)
        throw std::runtime_error("Take set file exceeds maximum supported size.");

    const auto fileSize = static_cast<std::uint64_t>(rawSize);

    auto stream = file.createInputStream();
    if (!stream || !stream->openedOk())
        throw std::runtime_error("Could not open project file.");
    if (stream->getTotalLength() != rawSize)
        throw std::runtime_error("Project file size could not be verified.");

    std::array<std::uint8_t, 8> magic{};
    readExact(*stream, magic.data(), magic.size(), "magic");

    if (magic == kMagic) {
        if (fileSize > kMaxProjectFileBytes)
            throw std::runtime_error("Project file exceeds maximum supported size.");

        std::array<std::uint8_t, kHeaderSize> header{};
        std::copy(magic.begin(), magic.end(), header.begin());
        readExact(*stream, header.data() + magic.size(), header.size() - magic.size(), "header");

        auto project = readTakeProjectBody(*stream,
                                           header,
                                           fileSize,
                                           kMaxTotalAudioBytes,
                                           nullptr,
                                           std::nullopt);
        if (!stream->isExhausted())
            throw std::runtime_error("Project file contains unexpected trailing bytes.");

        TakeSet set;
        set.activeIndex = 0u;
        set.takes.push_back(Entry{std::move(project), file.getFileName(), 0.0});
        return set;
    }

    if (magic != kSetMagic)
        throw std::runtime_error("Not a Choralim project or take set file.");

    if (fileSize < kMinSetFileBytes)
        throw std::runtime_error("Take set file is too small or truncated.");

    std::array<std::uint8_t, kSetHeaderSize> header{};
    std::copy(magic.begin(), magic.end(), header.begin());
    readExact(*stream, header.data() + magic.size(), header.size() - magic.size(), "take set header");

    const std::uint32_t expectedHeaderCrc = loadU32LE(header.data() + kSetHeaderCrcOffset);
    const std::uint32_t actualHeaderCrc = computeCrc32(header.data(), kSetHeaderCrcOffset);
    if (expectedHeaderCrc != actualHeaderCrc)
        throw std::runtime_error("Take set header is corrupted (checksum mismatch).");

    const std::uint32_t version = loadU32LE(header.data() + 8u);
    if (version != kFormatVersion)
        throw std::runtime_error("Unsupported Choralim take set version " + std::to_string(version) + ".");

    const std::uint32_t flags = loadU32LE(header.data() + 12u);
    if (flags != 0u)
        throw std::runtime_error("Unsupported Choralim take set flags.");

    const std::uint32_t takeCount = loadU32LE(header.data() + 16u);
    const std::uint32_t activeIndex = loadU32LE(header.data() + 20u);
    const std::uint32_t manifestBytes = loadU32LE(header.data() + 24u);

    if (takeCount < kMinTakes || takeCount > kMaxTakes)
        throw std::runtime_error("Take set must contain between 1 and 6 takes.");
    if (activeIndex >= takeCount)
        throw std::runtime_error("Take set activeIndex is out of range.");

    const std::uint64_t minManifestBytes =
        static_cast<std::uint64_t>(takeCount) * kMinSetManifestEntryBytes;
    const std::uint64_t maxManifestBytes =
        static_cast<std::uint64_t>(takeCount) * (kMinSetManifestEntryBytes + kMaxTakeNameBytes);
    if (manifestBytes < minManifestBytes || manifestBytes > maxManifestBytes)
        throw std::runtime_error("Take set manifest length is out of bounds.");

    const std::uint64_t fixedBytes =
        static_cast<std::uint64_t>(kSetHeaderSize) +
        static_cast<std::uint64_t>(manifestBytes) +
        static_cast<std::uint64_t>(kSetTrailerSize);
    if (fixedBytes > fileSize)
        throw std::runtime_error("Take set file length does not match header (truncated or trailing data).");

    Crc32 setPayloadCrc;
    std::vector<std::uint8_t> manifestBuf(manifestBytes);
    readChunk(*stream, manifestBuf.data(), manifestBuf.size(), "take set manifest", &setPayloadCrc);

    struct ManifestEntry {
        std::uint64_t payloadBytes = 0;
        double positionSeconds = 0.0;
        juce::String name;
    };

    ByteReader reader(manifestBuf.data(), manifestBuf.size());
    std::vector<ManifestEntry> manifest;
    manifest.reserve(takeCount);
    std::uint64_t totalTakeBytes = 0u;

    for (std::uint32_t i = 0; i < takeCount; ++i) {
        ManifestEntry entry;
        entry.payloadBytes = reader.readU64LE();
        if (entry.payloadBytes < static_cast<std::uint64_t>(kHeaderSize + kTrailerSize) ||
            entry.payloadBytes > kMaxProjectFileBytes)
            throw std::runtime_error("Take set entry payload length is out of bounds.");

        entry.positionSeconds = reader.readF64LE();
        if (!std::isfinite(entry.positionSeconds) ||
            entry.positionSeconds < 0.0 ||
            entry.positionSeconds > TakeProject::kMaxDurationSeconds)
            throw std::runtime_error("Take playhead position must be finite and within take duration.");

        const std::uint16_t nameLen = reader.readU16LE();
        if (nameLen > kMaxTakeNameBytes)
            throw std::runtime_error("Take name exceeds maximum length.");
        const std::string nameUtf8 = reader.readString(nameLen);
        validateTakeNameUtf8(nameUtf8);
        entry.name = nameUtf8.empty()
                         ? juce::String{}
                         : juce::String::fromUTF8(nameUtf8.data(), static_cast<int>(nameUtf8.size()));

        totalTakeBytes += entry.payloadBytes;
        manifest.push_back(std::move(entry));
    }

    if (reader.remaining() != 0u)
        throw std::runtime_error("Take set manifest contains unexpected trailing bytes.");

    if (fixedBytes + totalTakeBytes != fileSize)
        throw std::runtime_error("Take set file length does not match header (truncated or trailing data).");

    TakeSet set;
    set.activeIndex = static_cast<std::size_t>(activeIndex);
    set.takes.reserve(takeCount);
    std::uint64_t remainingAudioBytes = kMaxTotalAudioBytes;

    for (const auto& entry : manifest) {
        std::array<std::uint8_t, kHeaderSize> takeHeader{};
        readChunk(*stream, takeHeader.data(), takeHeader.size(), "take header", &setPayloadCrc);

        auto project = readTakeProjectBody(*stream,
                                           takeHeader,
                                           entry.payloadBytes,
                                           remainingAudioBytes,
                                           &setPayloadCrc,
                                           entry.positionSeconds);
        const std::uint64_t takeAudioBytes =
            static_cast<std::uint64_t>(project.audioSampleCount()) * sizeof(float);
        if (takeAudioBytes > remainingAudioBytes)
            throw std::runtime_error("Take set audio exceeds the 512 MiB limit.");
        remainingAudioBytes -= takeAudioBytes;

        set.takes.push_back(Entry{std::move(project), entry.name, entry.positionSeconds});
    }

    std::array<std::uint8_t, kSetTrailerSize> trailer{};
    readExact(*stream, trailer.data(), trailer.size(), "take set checksum trailer");

    if (!stream->isExhausted())
        throw std::runtime_error("Take set file contains unexpected trailing bytes.");

    const std::uint32_t expectedPayloadCrc = loadU32LE(trailer.data());
    if (expectedPayloadCrc != setPayloadCrc.finish())
        throw std::runtime_error("Take set file is corrupted (checksum mismatch).");

    return set;
}

} // namespace choralim::app
