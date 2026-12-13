// SPDX-License-Identifier: GPL-3.0-or-later
#include "TakeProject.h"

#include <choralim/core/tuning.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <string>
#include <vector>

namespace ca = choralim::app;
namespace cc = choralim::core;

namespace {

constexpr std::uint32_t kHeaderSize = 36u;
constexpr std::uint32_t kHeaderCrcOffset = 32u;
constexpr std::uint32_t kTrailerSize = 4u;

struct TempDirGuard {
    juce::File dir;

    TempDirGuard()
        : dir(juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile("choralim-take-project-test-" + juce::Uuid().toString()))
    {
        REQUIRE(dir.createDirectory().wasOk());
    }

    ~TempDirGuard() { dir.deleteRecursively(); }

    juce::File child(const juce::String& name) const { return dir.getChildFile(name); }
};

std::uint32_t crc32(const std::uint8_t* data, std::size_t size)
{
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i) {
        c ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
            c = (c & 1u) != 0u ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
    }
    return c ^ 0xFFFFFFFFu;
}

void writeU16LE(std::uint8_t* dst, std::uint16_t v)
{
    dst[0] = static_cast<std::uint8_t>(v & 0xFFu);
    dst[1] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
}

void writeU32LE(std::uint8_t* dst, std::uint32_t v)
{
    dst[0] = static_cast<std::uint8_t>(v & 0xFFu);
    dst[1] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
    dst[2] = static_cast<std::uint8_t>((v >> 16u) & 0xFFu);
    dst[3] = static_cast<std::uint8_t>((v >> 24u) & 0xFFu);
}

void writeU64LE(std::uint8_t* dst, std::uint64_t v)
{
    for (unsigned i = 0; i < 8u; ++i)
        dst[i] = static_cast<std::uint8_t>((v >> (i * 8u)) & 0xFFu);
}

std::uint32_t readU32LE(const std::uint8_t* src)
{
    return static_cast<std::uint32_t>(src[0]) |
           (static_cast<std::uint32_t>(src[1]) << 8u) |
           (static_cast<std::uint32_t>(src[2]) << 16u) |
           (static_cast<std::uint32_t>(src[3]) << 24u);
}

std::vector<std::uint8_t> loadBytes(const juce::File& file)
{
    juce::MemoryBlock block;
    REQUIRE(file.loadFileAsData(block));
    const auto* begin = static_cast<const std::uint8_t*>(block.getData());
    return {begin, begin + block.getSize()};
}

void saveBytes(const juce::File& file, const std::vector<std::uint8_t>& bytes)
{
    REQUIRE(file.replaceWithData(bytes.data(), bytes.size()));
}

void fixHeaderAndPayloadCrcs(std::vector<std::uint8_t>& bytes)
{
    REQUIRE(bytes.size() >= kHeaderSize + kTrailerSize);
    writeU32LE(bytes.data() + kHeaderCrcOffset, crc32(bytes.data(), kHeaderCrcOffset));
    const std::size_t payloadSize = bytes.size() - kHeaderSize - kTrailerSize;
    writeU32LE(bytes.data() + bytes.size() - kTrailerSize,
               crc32(bytes.data() + kHeaderSize, payloadSize));
}

cc::GuitarProfile makeCalibratedSixStringProfile()
{
    cc::Tuning tuning = cc::Tuning::fromPreset("drop-d", 442.0);
    REQUIRE(tuning.setStringHz(1, 333.0));
    auto profile = cc::makeDefaultGuitarProfile(tuning, "PRS Custom 24", 635.0, "Bridge");
    profile.profileId = "prs-custom-24-drop-d-bridge";
    profile.createdUtc = "2026-04-01T12:00:00Z";
    profile.inputEnvironment.sampleRateHz = 48000.0;
    profile.inputEnvironment.noiseFloorDbfs = -82.5f;
    for (auto& s : profile.strings) {
        s.calibrated = true;
        s.f0Hz = s.targetHz * 1.0005;
        s.fletcherB0 = 5.2e-5;
        s.partialFrequenciesHz = {s.f0Hz, s.f0Hz * 2.001, s.f0Hz * 3.004};
        s.partialAmplitudesRelDb = {0.0, -4.5, -9.2};
        s.partialDecayDbPerS = {1.2, 2.4, 4.1};
    }
    return profile;
}

ca::TakeProject makeSampleProject()
{
    ca::TakeProject project;
    project.sampleRate = 48000.0;
    project.samples.resize(20000); // > 16384 to exercise multi-chunk audio streaming
    for (std::size_t i = 0; i < project.samples.size(); ++i)
        project.samples[i] = static_cast<float>(0.35 * std::sin(0.02 * static_cast<double>(i)));
    project.samples[0] = -0.0f;
    project.samples[1] = 1.25f;
    project.samples[2] = -1.25f;
    project.profile = makeCalibratedSixStringProfile();
    project.singleString = 0;
    project.bpm = 138;
    project.beatsPerBar = 3;

    // 1) Transcribed note edited to an alternate string, with alternatives + technique.
    cc::TabNote edited;
    edited.id = 1;
    edited.chord = 1;
    edited.onsetSec = 0.10;
    edited.offsetSec = 0.35;
    edited.velocity = 0.87;
    edited.original = {1, 0, 0.72};
    edited.alternatives = {{2, 5, 0.21}, {3, 9, 0.07}};
    edited.position = cc::TabPosition{2, 5};
    edited.technique = "h";
    edited.inserted = false;

    // 2) Second voice in the same chord (unedited, palm mute).
    cc::TabNote chordVoice;
    chordVoice.id = 2;
    chordVoice.chord = 1;
    chordVoice.onsetSec = 0.105;
    chordVoice.offsetSec = 0.32;
    chordVoice.velocity = 0.64;
    chordVoice.original = {6, 0, 0.96};
    chordVoice.position = cc::TabPosition{6, 0};
    chordVoice.technique = "PM";
    chordVoice.inserted = false;

    // 3) Tombstone (removed note for undo) — must be stripped on write.
    cc::TabNote tombstone;
    tombstone.id = 3;
    tombstone.chord = 2;
    tombstone.onsetSec = 0.20;
    tombstone.offsetSec = 0.25;
    tombstone.velocity = 0.5;
    tombstone.original = {3, 7, 0.8};
    tombstone.position = std::nullopt;
    tombstone.technique = "b";
    tombstone.inserted = false;

    // 4) Manually inserted note (original.stringNumber == 0).
    cc::TabNote inserted;
    inserted.id = 4;
    inserted.chord = 3;
    inserted.onsetSec = 0.30;
    inserted.offsetSec = 0.41;
    inserted.velocity = 0.8;
    inserted.original = cc::Fingering{};
    REQUIRE(inserted.original.stringNumber == 0);
    inserted.position = cc::TabPosition{4, 12};
    inserted.technique = "/";
    inserted.inserted = true;

    project.notes = {edited, chordVoice, tombstone, inserted};
    return project;
}

} // namespace

TEST_CASE("TakeProject roundtrips audio, calibrated profile, edited notes, inserted notes, and strips tombstones")
{
    TempDirGuard tmp;
    const auto file = tmp.child("session.choralim");

    const auto input = makeSampleProject();
    const auto writeResult = input.write(file);
    INFO(writeResult.getErrorMessage().toStdString());
    REQUIRE(writeResult.wasOk());
    REQUIRE(file.existsAsFile());

    const auto loaded = ca::TakeProject::read(file);

    CHECK(loaded.sampleRate == input.sampleRate);
    CHECK(loaded.singleString == input.singleString);
    CHECK(loaded.bpm == input.bpm);
    CHECK(loaded.beatsPerBar == input.beatsPerBar);

    REQUIRE(loaded.samples.size() == input.samples.size());
    CHECK(std::memcmp(loaded.samples.data(), input.samples.data(),
                      input.samples.size() * sizeof(float)) == 0);

    // Profile fidelity including exact-Hz override and calibrated partials.
    CHECK(loaded.profile.profileId == input.profile.profileId);
    CHECK(loaded.profile.instrument.name == "PRS Custom 24");
    CHECK(loaded.profile.instrument.stringCount == 6);
    CHECK(loaded.profile.instrument.referenceA4Hz == 442.0);
    CHECK(loaded.profile.instrument.tuningPresetId == "drop-d");
    CHECK(loaded.profile.isFullyCalibrated());
    REQUIRE(loaded.profile.findString(1) != nullptr);
    CHECK(loaded.profile.findString(1)->targetHz == 333.0);
    CHECK(loaded.profile.findString(1)->partialFrequenciesHz.size() == 3);

    // Tombstone (id == 3) must not be stored; remaining 3 active notes roundtrip verbatim.
    REQUIRE(loaded.notes.size() == 3);

    const auto& n0 = loaded.notes[0];
    CHECK(n0.id == 1);
    CHECK(n0.chord == 1);
    CHECK(n0.onsetSec == 0.10);
    CHECK(n0.offsetSec == 0.35);
    CHECK(n0.velocity == 0.87);
    CHECK(n0.original.stringNumber == 1);
    CHECK(n0.original.fret == 0);
    CHECK(n0.original.confidence == 0.72);
    REQUIRE(n0.alternatives.size() == 2);
    CHECK(n0.alternatives[0].stringNumber == 2);
    CHECK(n0.alternatives[0].fret == 5);
    CHECK(n0.alternatives[0].confidence == 0.21);
    CHECK(n0.alternatives[1].stringNumber == 3);
    CHECK(n0.alternatives[1].fret == 9);
    CHECK(n0.alternatives[1].confidence == 0.07);
    REQUIRE(n0.position.has_value());
    CHECK(*n0.position == cc::TabPosition{2, 5});
    CHECK(n0.technique == "h");
    CHECK_FALSE(n0.inserted);
    CHECK(n0.edited());

    const auto& n1 = loaded.notes[1];
    CHECK(n1.id == 2);
    CHECK(n1.chord == 1);
    REQUIRE(n1.position.has_value());
    CHECK(*n1.position == cc::TabPosition{6, 0});
    CHECK(n1.technique == "PM");
    CHECK_FALSE(n1.inserted);

    const auto& n2 = loaded.notes[2];
    CHECK(n2.id == 4);
    CHECK(n2.chord == 3);
    CHECK(n2.onsetSec == 0.30);
    CHECK(n2.offsetSec == 0.41);
    CHECK(n2.velocity == 0.8);
    CHECK(n2.inserted);
    CHECK(n2.original.stringNumber == 0);
    CHECK(n2.original.fret == 0);
    CHECK(n2.original.confidence == 0.0);
    CHECK(n2.alternatives.empty());
    REQUIRE(n2.position.has_value());
    CHECK(*n2.position == cc::TabPosition{4, 12});
    CHECK(n2.technique == "/");
    CHECK(n2.edited());
}

TEST_CASE("TakeProject supports 7-string profiles, empty/tombstone-only notes, all techniques, and boundary limits")
{
    TempDirGuard tmp;

    SECTION("7-string singleString mode with all supported techniques")
    {
        ca::TakeProject project;
        project.sampleRate = 384000.0;
        project.samples.resize(192000); // half a second at 384 kHz covers all eight notes
        project.profile = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7"));
        project.singleString = 7;
        project.bpm = 300;
        project.beatsPerBar = 12;

        const std::array<const char*, 8> techniques{"", "h", "p", "/", "\\", "b", "~", "PM"};
        for (int i = 0; i < static_cast<int>(techniques.size()); ++i) {
            cc::TabNote n;
            n.id = i + 1;
            n.chord = i + 1;
            n.onsetSec = 0.05 * i;
            n.offsetSec = 0.05 * i + 0.04;
            n.velocity = (i == 0) ? 0.0 : (i == 7 ? 1.0 : 0.5);
            n.original = {7, (i % 2 == 0) ? 0 : 24, 1.0};
            n.position = cc::TabPosition{7, (i % 2 == 0) ? 0 : 24};
            n.technique = techniques[static_cast<std::size_t>(i)];
            project.notes.push_back(n);
        }

        const auto file = tmp.child("seven-string.choralim");
        REQUIRE(project.write(file).wasOk());
        const auto loaded = ca::TakeProject::read(file);
        CHECK(loaded.sampleRate == 384000.0);
        CHECK(loaded.profile.instrument.stringCount == 7);
        CHECK(loaded.singleString == 7);
        CHECK(loaded.bpm == 300);
        CHECK(loaded.beatsPerBar == 12);
        REQUIRE(loaded.notes.size() == 8);
        for (std::size_t i = 0; i < techniques.size(); ++i)
            CHECK(loaded.notes[i].technique == techniques[i]);
    }

    SECTION("Exact 300s duration at 8 kHz with tombstone-only note list")
    {
        ca::TakeProject project;
        project.sampleRate = 8000.0;
        project.samples.assign(8000u * 300u, 0.125f);
        project.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
        project.singleString = 0;
        project.bpm = 30;
        project.beatsPerBar = 2;

        cc::TabNote removed;
        removed.id = 1;
        removed.chord = 1;
        removed.onsetSec = 1.0;
        removed.offsetSec = 2.0;
        removed.original = {1, 0, 0.9};
        removed.position = std::nullopt;
        project.notes.push_back(removed);

        const auto file = tmp.child("max-300s-8k.choralim");
        REQUIRE(project.write(file).wasOk());
        const auto loaded = ca::TakeProject::read(file);
        CHECK(loaded.sampleRate == 8000.0);
        CHECK(loaded.samples.size() == 8000u * 300u);
        CHECK(loaded.bpm == 30);
        CHECK(loaded.beatsPerBar == 2);
        CHECK(loaded.notes.empty());
    }
}

TEST_CASE("TakeProject writes atomically and preserves existing files when a subsequent write fails")
{
    TempDirGuard tmp;
    const auto file = tmp.child("atomic.choralim");

    const auto valid = makeSampleProject();
    REQUIRE(valid.write(file).wasOk());
    const auto originalBytes = loadBytes(file);

    // Failed write due to invalid BPM must not touch the existing file.
    auto invalid = valid;
    invalid.bpm = 999;
    CHECK(invalid.write(file).failed());
    CHECK(loadBytes(file) == originalBytes);

    // Valid overwrite replaces the file cleanly.
    auto updated = valid;
    updated.bpm = 95;
    REQUIRE(updated.write(file).wasOk());
    CHECK(ca::TakeProject::read(file).bpm == 95);
}

TEST_CASE("TakeProject::write rejects invalid target paths and invalid project fields")
{
    TempDirGuard tmp;
    const auto out = tmp.child("rejected.choralim");
    const auto base = makeSampleProject();

    SECTION("Bad target paths")
    {
        CHECK(base.write(juce::File{}).failed());
        CHECK(base.write(tmp.dir).failed());
        CHECK(base.write(tmp.dir.getChildFile("no-such-subdir").getChildFile("p.choralim")).failed());
    }

    SECTION("Invalid audio and sample rate")
    {
        auto emptyAudio = base;
        emptyAudio.samples.clear();
        CHECK(emptyAudio.write(out).failed());

        auto tooLong = base;
        tooLong.sampleRate = 8000.0;
        tooLong.samples.assign(8000u * 300u + 1u, 0.0f);
        CHECK(tooLong.write(out).failed());

        for (float bad : {std::numeric_limits<float>::quiet_NaN(),
                          std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity()}) {
            auto badSample = base;
            badSample.samples[5] = bad;
            CHECK(badSample.write(out).failed());
        }

        for (double rate : {0.0, -48000.0, 7999.9, 384000.1,
                            std::numeric_limits<double>::quiet_NaN(),
                            std::numeric_limits<double>::infinity()}) {
            auto badRate = base;
            badRate.sampleRate = rate;
            CHECK(badRate.write(out).failed());
        }
    }

    SECTION("Invalid profile, singleString, bpm, and beatsPerBar")
    {
        auto badProfile = base;
        badProfile.profile.instrument.stringCount = 5;
        CHECK(badProfile.write(out).failed());

        auto missingString = base;
        missingString.profile.strings.pop_back();
        CHECK(missingString.write(out).failed());

        auto badF0 = base;
        badF0.profile.strings[0].f0Hz = 0.0;
        CHECK(badF0.write(out).failed());

        for (int ss : {-1, 7}) {
            auto p = base;
            p.singleString = ss;
            CHECK(p.write(out).failed());
        }

        for (int bpm : {0, 29, 301, -120}) {
            auto p = base;
            p.bpm = bpm;
            CHECK(p.write(out).failed());
        }

        for (int meter : {0, 1, 13, -4}) {
            auto p = base;
            p.beatsPerBar = meter;
            CHECK(p.write(out).failed());
        }
    }

    SECTION("Invalid active note fields")
    {
        const auto checkNoteRejected = [&](auto mutator) {
            auto p = base;
            mutator(p.notes);
            CHECK(p.write(out).failed());
        };

        // Position out of bounds
        checkNoteRejected([](auto& n) { n[0].position = cc::TabPosition{0, 0}; });
        checkNoteRejected([](auto& n) { n[0].position = cc::TabPosition{7, 0}; });
        checkNoteRejected([](auto& n) { n[0].position = cc::TabPosition{1, -1}; });
        checkNoteRejected([](auto& n) { n[0].position = cc::TabPosition{1, 25}; });

        // Timing & ordering
        checkNoteRejected([](auto& n) { n[0].onsetSec = -0.01; });
        checkNoteRejected([](auto& n) { n[0].offsetSec = n[0].onsetSec; });
        checkNoteRejected([](auto& n) { n[0].offsetSec = n[0].onsetSec - 0.05; });
        checkNoteRejected([](auto& n) { n[0].onsetSec = std::numeric_limits<double>::quiet_NaN(); });
        checkNoteRejected([](auto& n) { n[0].offsetSec = std::numeric_limits<double>::infinity(); });
        checkNoteRejected([](auto& n) {
            n[3].onsetSec = 121.0;
            n[3].offsetSec = 121.5;
        });
        checkNoteRejected([](auto& n) {
            n[3].onsetSec = 0.01; // earlier than n[1].onsetSec (0.105)
            n[3].offsetSec = 0.2;
        });

        // Velocity & technique
        checkNoteRejected([](auto& n) { n[0].velocity = -0.1; });
        checkNoteRejected([](auto& n) { n[0].velocity = 1.1; });
        checkNoteRejected([](auto& n) { n[0].velocity = std::numeric_limits<double>::quiet_NaN(); });
        checkNoteRejected([](auto& n) { n[0].technique = "invalid"; });

        // Original fingering vs inserted flag
        checkNoteRejected([](auto& n) { n[0].original.stringNumber = 0; }); // non-inserted with string 0
        checkNoteRejected([](auto& n) { n[0].original.stringNumber = 7; });
        checkNoteRejected([](auto& n) { n[0].original.fret = 25; });
        checkNoteRejected([](auto& n) { n[0].original.confidence = 1.5; });
        checkNoteRejected([](auto& n) { n[0].original.confidence = std::numeric_limits<double>::quiet_NaN(); });
        checkNoteRejected([](auto& n) { n[3].original.stringNumber = 4; }); // inserted with non-zero original
        checkNoteRejected([](auto& n) { n[3].original.fret = 1; });
        checkNoteRejected([](auto& n) { n[3].original.confidence = 0.5; });

        // Alternatives
        checkNoteRejected([](auto& n) { n[0].alternatives[0].stringNumber = 0; });
        checkNoteRejected([](auto& n) { n[0].alternatives[0].fret = 25; });
        checkNoteRejected([](auto& n) { n[0].alternatives[0].confidence = -0.01; });

        // IDs & chord string collisions
        checkNoteRejected([](auto& n) { n[0].id = -1; });
        checkNoteRejected([](auto& n) { n[0].id = 0; });
        checkNoteRejected([](auto& n) { n[3].onsetSec = 0.5; n[3].offsetSec = 0.6; });
        checkNoteRejected([](auto& n) { n[3].alternatives = {{3, 1, 0.2}}; });
        checkNoteRejected([](auto& n) { n[0].chord = -1; });
        checkNoteRejected([](auto& n) { n[1].id = n[0].id; }); // duplicate positive id
        checkNoteRejected([](auto& n) { n[1].position = cc::TabPosition{2, 0}; }); // shares string 2 in chord 1
    }

    CHECK_FALSE(out.exists());
}

TEST_CASE("TakeProject::read throws std::exception on bad, corrupted, truncated, and adversarial files")
{
    TempDirGuard tmp;
    const auto validFile = tmp.child("valid.choralim");
    const auto base = makeSampleProject();
    REQUIRE(base.write(validFile).wasOk());
    const auto validBytes = loadBytes(validFile);
    const auto metaBytes = readU32LE(validBytes.data() + 16u);
    const auto profileBytes = readU32LE(validBytes.data() + 20u);

    SECTION("Missing, directory, empty, and short files")
    {
        CHECK_THROWS_AS(ca::TakeProject::read(juce::File{}), std::exception);
        CHECK_THROWS_AS(ca::TakeProject::read(tmp.child("does-not-exist.choralim")), std::exception);
        CHECK_THROWS_AS(ca::TakeProject::read(tmp.dir), std::exception);

        const auto emptyFile = tmp.child("empty.choralim");
        saveBytes(emptyFile, {});
        CHECK_THROWS_AS(ca::TakeProject::read(emptyFile), std::exception);

        const auto shortFile = tmp.child("short.choralim");
        saveBytes(shortFile, std::vector<std::uint8_t>(validBytes.begin(), validBytes.begin() + 20));
        CHECK_THROWS_AS(ca::TakeProject::read(shortFile), std::exception);
    }

    SECTION("Wrong magic, header corruption, unsupported version, and non-zero flags")
    {
        const auto bad = tmp.child("bad-header.choralim");

        // Wrong magic
        auto bytes = validBytes;
        bytes[0] = 'X';
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);

        // Header bit flip (checksum mismatch)
        bytes = validBytes;
        bytes[10] ^= 0x01u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);

        // Unsupported version (0 and 2) with valid header CRC
        for (std::uint32_t ver : {0u, 2u, 99u}) {
            bytes = validBytes;
            writeU32LE(bytes.data() + 8u, ver);
            fixHeaderAndPayloadCrcs(bytes);
            saveBytes(bad, bytes);
            CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);
        }

        // Non-zero flags with valid header CRC
        bytes = validBytes;
        writeU32LE(bytes.data() + 12u, 1u);
        fixHeaderAndPayloadCrcs(bytes);
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);
    }

    SECTION("Payload corruption, truncation, and trailing bytes")
    {
        const auto bad = tmp.child("bad-payload.choralim");

        // Flip 1 bit in metadata (changes bpm from 138 to 139 — valid field, invalid payload CRC)
        auto bytes = validBytes;
        bytes[kHeaderSize + 12u] ^= 0x01u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);

        // Flip 1 bit in profile JSON (still valid JSON string char, invalid payload CRC)
        bytes = validBytes;
        const std::size_t profileOffset = kHeaderSize + metaBytes;
        bytes[profileOffset + profileBytes / 2u] ^= 0x01u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);

        // Flip 1 bit in audio sample
        bytes = validBytes;
        const std::size_t audioOffset = profileOffset + profileBytes;
        bytes[audioOffset + 16u] ^= 0x01u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);

        // Flip 1 bit in trailer CRC
        bytes = validBytes;
        bytes.back() ^= 0x80u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);

        // Truncated by 1 byte
        bytes = validBytes;
        bytes.pop_back();
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);

        // Trailing garbage byte
        bytes = validBytes;
        bytes.push_back(0x00u);
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);
    }

    SECTION("Bounded length validation prevents oversized header claims")
    {
        const auto bad = tmp.child("bad-lengths.choralim");

        auto testHeaderMut = [&](auto mutate) {
            auto bytes = validBytes;
            mutate(bytes);
            writeU32LE(bytes.data() + kHeaderCrcOffset, crc32(bytes.data(), kHeaderCrcOffset));
            saveBytes(bad, bytes);
            CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);
        };

        testHeaderMut([](auto& b) { writeU32LE(b.data() + 16u, 0u); });                  // metaBytes == 0
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 16u, 100u * 1024u * 1024u); }); // metaBytes > max
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 20u, 1u); });                  // profileBytes < min
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 20u, 10u * 1024u * 1024u); }); // profileBytes > max
        testHeaderMut([](auto& b) { writeU64LE(b.data() + 24u, 0ull); });                // sampleCount == 0
        testHeaderMut([](auto& b) { writeU64LE(b.data() + 24u, 300ull * 384000ull + 1ull); }); // sampleCount > max
        testHeaderMut([](auto& b) { writeU64LE(b.data() + 24u, (std::numeric_limits<std::uint64_t>::max)()); });
    }

    SECTION("Crafted valid-CRC files with invalid fields are rejected on read")
    {
        const auto bad = tmp.child("bad-fields.choralim");
        const std::size_t profileOffset = kHeaderSize + metaBytes;
        const std::size_t audioOffset = profileOffset + profileBytes;

        auto testMutatedPayload = [&](auto mutate) {
            auto bytes = validBytes;
            mutate(bytes);
            fixHeaderAndPayloadCrcs(bytes);
            saveBytes(bad, bytes);
            CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);
        };

        // Invalid sampleRate (4000 Hz, 500000 Hz, NaN)
        for (double badRate : {4000.0, 500000.0, std::numeric_limits<double>::quiet_NaN()}) {
            testMutatedPayload([&](auto& b) {
                writeU64LE(b.data() + kHeaderSize, std::bit_cast<std::uint64_t>(badRate));
            });
        }

        // Invalid singleString (9)
        testMutatedPayload([](auto& b) { writeU32LE(b.data() + kHeaderSize + 8u, 9u); });

        // Invalid bpm (20)
        testMutatedPayload([](auto& b) { writeU32LE(b.data() + kHeaderSize + 12u, 20u); });

        // Invalid beatsPerBar (1)
        testMutatedPayload([](auto& b) { writeU32LE(b.data() + kHeaderSize + 16u, 1u); });

        // Huge noteCount inside small metadata buffer
        testMutatedPayload([](auto& b) { writeU32LE(b.data() + kHeaderSize + 20u, 1000u); });

        // First note starts at kHeaderSize + 24:
        // id(4), chord(4), onset(8), offset(8), vel(8), origStr(4), origFret(4), origConf(8),
        // posStr(4), posFret(4), inserted(1), techLen(1), tech("h", 1), altCount(2)
        const std::size_t note0 = kHeaderSize + 24u;

        // Non-inserted note with original.stringNumber == 0
        testMutatedPayload([&](auto& b) { writeU32LE(b.data() + note0 + 32u, 0u); });

        // Out-of-range fret (25)
        testMutatedPayload([&](auto& b) { writeU32LE(b.data() + note0 + 52u, 25u); });

        // Invalid inserted byte (2)
        testMutatedPayload([&](auto& b) { b[note0 + 56u] = 2u; });

        // Unsupported technique ("x")
        testMutatedPayload([&](auto& b) { b[note0 + 58u] = 'x'; });

        // Excessive alternative count claiming more bytes than remain in metadata
        testMutatedPayload([&](auto& b) { writeU16LE(b.data() + note0 + 59u, 64u); });

        // NaN audio sample
        testMutatedPayload([&](auto& b) {
            const auto nanBits = std::bit_cast<std::uint32_t>(std::numeric_limits<float>::quiet_NaN());
            writeU32LE(b.data() + audioOffset, nanBits);
        });

        // Malformed profile JSON
        testMutatedPayload([&](auto& b) { b[profileOffset] = 'X'; });

        // Embedded NUL inside profile JSON
        testMutatedPayload([&](auto& b) { b[profileOffset + 1u] = 0u; });

        // Trailing unconsumed byte inside metadata section
        {
            auto bytes = validBytes;
            bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(kHeaderSize + metaBytes), 0xAAu);
            writeU32LE(bytes.data() + 16u, metaBytes + 1u);
            fixHeaderAndPayloadCrcs(bytes);
            saveBytes(bad, bytes);
            CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);
        }

        // Valid-CRC file whose sampleCount exceeds 300s for its declared sampleRate (8000 Hz -> max 2,400,000)
        {
            ca::TakeProject longAtHighRate;
            longAtHighRate.sampleRate = 48000.0;
            longAtHighRate.samples.assign(2400001u, 0.0f); // ~50s at 48kHz, but >300s at 8kHz
            longAtHighRate.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
            const auto highRateFile = tmp.child("high-rate.choralim");
            REQUIRE(longAtHighRate.write(highRateFile).wasOk());

            auto bytes = loadBytes(highRateFile);
            writeU64LE(bytes.data() + kHeaderSize, std::bit_cast<std::uint64_t>(8000.0));
            fixHeaderAndPayloadCrcs(bytes);
            saveBytes(bad, bytes);
            CHECK_THROWS_AS(ca::TakeProject::read(bad), std::exception);
        }
    }
}

TEST_CASE("Project section bookmarks roundtrip separately from audio and reject invalid names and bars")
{
    TempDirGuard tmp;
    const auto file = tmp.child("sections.choralim");
    auto song = makeSampleProject();
    const auto title = juce::String::fromUTF8("Pr\xc3\xa9-refrain");
    song.sections = {{1, "Intro"}, {14, title}, {89, "Outro"}};
    REQUIRE(song.write(file).wasOk());
    auto restored = ca::TakeProject::read(file);
    CHECK(restored.sections == song.sections);
    CHECK(restored.samples == song.samples);
    for (const auto& invalid : {juce::String{}, juce::String("  "), juce::String("line\nbreak"),
                               juce::String::repeatedString("m", 41)}) {
        restored.sections[1] = invalid;
        CHECK(restored.write(file).failed());
    }
    restored.sections = {{0, "Invalid bar"}};
    CHECK(restored.write(file).failed());
    restored.sections.clear();
    for (int i = 1; i <= 65; ++i)
        restored.sections[i] = "Section";
    CHECK(restored.write(file).failed());
    CHECK(ca::TakeProject::read(file).sections == song.sections);
    song.sections.clear();
    REQUIRE(song.write(file).wasOk());
    CHECK(ca::TakeProject::read(file).sections.empty());
}
