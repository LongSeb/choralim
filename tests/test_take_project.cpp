// SPDX-License-Identifier: GPL-3.0-or-later
#include "TakeProject.h"
#include "TakeSession.h"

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

        const std::array<const char*, 9> techniques{"", "h", "p", "/", "\\", "b", "~", "PM", "x"};
        for (int i = 0; i < static_cast<int>(techniques.size()); ++i) {
            cc::TabNote n;
            n.id = i + 1;
            n.chord = i + 1;
            n.onsetSec = 0.05 * i;
            n.offsetSec = 0.05 * i + 0.04;
            n.velocity = (i == 0) ? 0.0 : (i == 8 ? 1.0 : 0.5);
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
        REQUIRE(loaded.notes.size() == 9);
        for (std::size_t i = 0; i < techniques.size(); ++i)
            CHECK(loaded.notes[i].technique == techniques[i]);
        CHECK(loaded.notes[8].position->fret == 0);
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
        checkNoteRejected([](auto& n) { n[0].technique = "X"; });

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

        // Unsupported technique ("z" and uppercase "X")
        testMutatedPayload([&](auto& b) { b[note0 + 58u] = 'z'; });
        testMutatedPayload([&](auto& b) { b[note0 + 58u] = 'X'; });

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

namespace {

constexpr std::uint32_t kSetHeaderSize = 32u;
constexpr std::uint32_t kSetHeaderCrcOffset = 28u;
constexpr std::uint32_t kSetTrailerSize = 4u;

void fixSetHeaderAndPayloadCrcs(std::vector<std::uint8_t>& bytes)
{
    REQUIRE(bytes.size() >= kSetHeaderSize + kSetTrailerSize);
    writeU32LE(bytes.data() + kSetHeaderCrcOffset, crc32(bytes.data(), kSetHeaderCrcOffset));
    const std::size_t payloadSize = bytes.size() - kSetHeaderSize - kSetTrailerSize;
    writeU32LE(bytes.data() + bytes.size() - kSetTrailerSize,
               crc32(bytes.data() + kSetHeaderSize, payloadSize));
}

std::uint64_t readU64LE(const std::uint8_t* src)
{
    std::uint64_t v = 0;
    for (unsigned i = 0; i < 8u; ++i)
        v |= static_cast<std::uint64_t>(src[i]) << (i * 8u);
    return v;
}

ca::TakeProject makeCompactTake(double sampleRate, std::size_t sampleCount, int bpm, int beatsPerBar,
                                bool sevenString = false)
{
    ca::TakeProject project;
    project.sampleRate = sampleRate;
    project.samples.resize(sampleCount);
    for (std::size_t i = 0; i < sampleCount; ++i)
        project.samples[i] = static_cast<float>(0.25 * std::cos(0.03 * static_cast<double>(i)));
    project.profile = cc::makeDefaultGuitarProfile(
        sevenString ? cc::Tuning::fromPreset("drop-a-7") : cc::Tuning::fromPreset("standard"));
    project.singleString = sevenString ? 7 : 0;
    project.bpm = bpm;
    project.beatsPerBar = beatsPerBar;

    cc::TabNote n;
    n.id = 1;
    n.chord = 1;
    n.onsetSec = 0.02;
    n.offsetSec = 0.08;
    n.velocity = 0.75;
    n.original = {sevenString ? 7 : 1, 3, 0.91};
    n.position = cc::TabPosition{sevenString ? 7 : 1, 3};
    n.technique = "b";
    project.notes.push_back(n);
    return project;
}

ca::TakeSet makeSampleTakeSet()
{
    ca::TakeSet set;
    auto take0 = makeSampleProject();
    take0.sections = {{1, "Intro"}, {8, "Chorus"}};
    const double dur0 = static_cast<double>(take0.samples.size()) / take0.sampleRate;

    auto take1 = makeCompactTake(44100.0, 22050u, 96, 4, true);
    const double dur1 = static_cast<double>(take1.samples.size()) / take1.sampleRate;

    set.takes.push_back({std::move(take0), {}, 0.125});
    set.takes.push_back({std::move(take1), juce::String::fromUTF8("Pr\xc3\xa9-refrain"), dur1});
    REQUIRE(dur0 > 0.125);
    set.activeIndex = 1u;
    return set;
}

} // namespace

TEST_CASE("TakeSet roundtrips 1..6 takes, empty and UTF-8 names, playheads, activeIndex, and embedded v1 takes")
{
    TempDirGuard tmp;

    SECTION("Full 6-take set with mixed profiles, sections, tombstones, and boundary playheads")
    {
        ca::TakeSet input;
        auto t0 = makeSampleProject();
        t0.sections = {{1, "Verse"}, {12, juce::String::fromUTF8("Pont \xc3\xa9lectrique")}};
        input.takes.push_back({std::move(t0), {}, 0.0});

        auto t1 = makeCompactTake(44100.0, 22050u, 110, 4, true);
        const double t1Dur = static_cast<double>(t1.samples.size()) / t1.sampleRate;
        input.takes.push_back({std::move(t1), juce::String::fromUTF8("Pr\xc3\xa9-refrain"), t1Dur});

        input.takes.push_back({makeCompactTake(8000.0, 4000u, 30, 2), "Low rate take", 0.25});
        input.takes.push_back({makeCompactTake(96000.0, 19200u, 180, 7), "Odd meter 7/4", 0.1});
        input.takes.push_back({makeCompactTake(48000.0, 24000u, 120, 4), {}, 0.5});
        input.takes.push_back({makeCompactTake(48000.0, 12000u, 240, 12), "Final pass.choralim", 0.05});
        input.activeIndex = 4u;

        const auto file = tmp.child("session.choralimset");
        const auto res = input.write(file);
        INFO(res.getErrorMessage().toStdString());
        REQUIRE(res.wasOk());

        // Single-take reader must reject a multi-take .choralimset file.
        CHECK_THROWS_AS(ca::TakeProject::read(file), std::exception);

        const auto loaded = ca::TakeSet::read(file);
        REQUIRE(loaded.takes.size() == 6u);
        CHECK(loaded.activeIndex == 4u);

        for (std::size_t i = 0; i < input.takes.size(); ++i) {
            CHECK(loaded.takes[i].name == input.takes[i].name);
            CHECK(loaded.takes[i].positionSeconds == input.takes[i].positionSeconds);
            CHECK(loaded.takes[i].project.sampleRate == input.takes[i].project.sampleRate);
            CHECK(loaded.takes[i].project.singleString == input.takes[i].project.singleString);
            CHECK(loaded.takes[i].project.bpm == input.takes[i].project.bpm);
            CHECK(loaded.takes[i].project.beatsPerBar == input.takes[i].project.beatsPerBar);
            CHECK(loaded.takes[i].project.sections == input.takes[i].project.sections);
            REQUIRE(loaded.takes[i].project.samples.size() == input.takes[i].project.samples.size());
            CHECK(std::memcmp(loaded.takes[i].project.samples.data(),
                              input.takes[i].project.samples.data(),
                              input.takes[i].project.samples.size() * sizeof(float)) == 0);
        }

        // Tombstone in take 0 was stripped; 3 active notes remain.
        CHECK(loaded.takes[0].project.notes.size() == 3u);
        CHECK(loaded.takes[1].project.profile.instrument.stringCount == 7u);

        // Verify the embedded take 0 slice is a self-contained valid .choralim v1 stream.
        const auto raw = loadBytes(file);
        const std::uint32_t manifestBytes = readU32LE(raw.data() + 24u);
        const std::uint64_t take0Bytes = readU64LE(raw.data() + kSetHeaderSize);
        const std::size_t take0Offset = kSetHeaderSize + manifestBytes;
        REQUIRE(take0Offset + take0Bytes <= raw.size() - kSetTrailerSize);
        const auto extracted = tmp.child("extracted-take0.choralim");
        saveBytes(extracted, {raw.begin() + static_cast<std::ptrdiff_t>(take0Offset),
                              raw.begin() + static_cast<std::ptrdiff_t>(take0Offset + take0Bytes)});
        const auto standalone = ca::TakeProject::read(extracted);
        CHECK(standalone.samples == loaded.takes[0].project.samples);
        CHECK(standalone.sections == loaded.takes[0].project.sections);
        CHECK(standalone.notes.size() == 3u);
    }

    SECTION("Single-take .choralimset with empty name and non-zero cursor")
    {
        ca::TakeSet single;
        single.takes.push_back({makeCompactTake(48000.0, 12000u, 125, 4), {}, 0.125});
        single.activeIndex = 0u;

        const auto file = tmp.child("single.choralimset");
        REQUIRE(single.write(file).wasOk());

        const auto loaded = ca::TakeSet::read(file);
        REQUIRE(loaded.takes.size() == 1u);
        CHECK(loaded.activeIndex == 0u);
        CHECK(loaded.takes[0].name.isEmpty());
        CHECK(loaded.takes[0].positionSeconds == 0.125);
        CHECK(loaded.takes[0].project.bpm == 125);
    }
}

TEST_CASE("TakeSet::read loads a single regular .choralim as one entry named file.getFileName() with cursor 0")
{
    TempDirGuard tmp;
    const auto file = tmp.child("Blues Riff 01.choralim");

    auto project = makeSampleProject();
    project.sections = {{1, "Intro"}, {4, "Turnaround"}};
    REQUIRE(project.write(file).wasOk());

    const auto loaded = ca::TakeSet::read(file);
    REQUIRE(loaded.takes.size() == 1u);
    CHECK(loaded.activeIndex == 0u);
    CHECK(loaded.takes[0].name == "Blues Riff 01.choralim");
    CHECK(loaded.takes[0].positionSeconds == 0.0);
    CHECK(loaded.takes[0].project.sampleRate == project.sampleRate);
    CHECK(loaded.takes[0].project.bpm == project.bpm);
    CHECK(loaded.takes[0].project.beatsPerBar == project.beatsPerBar);
    CHECK(loaded.takes[0].project.sections == project.sections);
    CHECK(loaded.takes[0].project.notes.size() == 3u);
    REQUIRE(loaded.takes[0].project.samples.size() == project.samples.size());
    CHECK(std::memcmp(loaded.takes[0].project.samples.data(), project.samples.data(),
                      project.samples.size() * sizeof(float)) == 0);

    // Corrupted .choralim must also be rejected by TakeSet::read.
    auto bytes = loadBytes(file);
    bytes.back() ^= 0x01u;
    saveBytes(file, bytes);
    CHECK_THROWS_AS(ca::TakeSet::read(file), std::exception);
}

TEST_CASE("TakeSet writes atomically and preserves existing files when a subsequent write fails")
{
    TempDirGuard tmp;
    const auto file = tmp.child("atomic.choralimset");

    const auto valid = makeSampleTakeSet();
    REQUIRE(valid.write(file).wasOk());
    const auto originalBytes = loadBytes(file);

    auto invalid = valid;
    invalid.activeIndex = invalid.takes.size();
    CHECK(invalid.write(file).failed());
    CHECK(loadBytes(file) == originalBytes);

    auto invalidTake = valid;
    invalidTake.takes[1].positionSeconds = std::numeric_limits<double>::quiet_NaN();
    CHECK(invalidTake.write(file).failed());
    CHECK(loadBytes(file) == originalBytes);

    auto updated = valid;
    updated.activeIndex = 0u;
    updated.takes[0].name = "Updated Take 1";
    REQUIRE(updated.write(file).wasOk());
    const auto reloaded = ca::TakeSet::read(file);
    CHECK(reloaded.activeIndex == 0u);
    CHECK(reloaded.takes[0].name == "Updated Take 1");
}

TEST_CASE("TakeSet::write rejects invalid target paths, bounds, metadata, and >512 MiB audio")
{
    TempDirGuard tmp;
    const auto out = tmp.child("rejected.choralimset");
    const auto base = makeSampleTakeSet();

    SECTION("Bad target paths")
    {
        CHECK(base.write(juce::File{}).failed());
        CHECK(base.write(tmp.dir).failed());
        CHECK(base.write(tmp.dir.getChildFile("missing-dir").getChildFile("s.choralimset")).failed());
    }

    SECTION("Take count and activeIndex bounds")
    {
        ca::TakeSet empty;
        CHECK(empty.write(out).failed());

        ca::TakeSet tooMany;
        for (int i = 0; i < 7; ++i)
            tooMany.takes.push_back({makeCompactTake(48000.0, 4800u, 120, 4), "T", 0.0});
        CHECK(tooMany.write(out).failed());

        auto badActive = base;
        badActive.activeIndex = badActive.takes.size();
        CHECK(badActive.write(out).failed());

        badActive.activeIndex = 99u;
        CHECK(badActive.write(out).failed());
    }

    SECTION("Invalid take names, playheads, and inner take fields")
    {
        for (const auto& badName : {juce::String("line\nbreak"), juce::String("ret\rchar"),
                                    juce::String("has\ttab"), juce::String::repeatedString("a", 1025)}) {
            auto s = base;
            s.takes[0].name = badName;
            CHECK(s.write(out).failed());
        }

        const double dur0 =
            static_cast<double>(base.takes[0].project.samples.size()) / base.takes[0].project.sampleRate;
        for (double badPos : {-0.001, dur0 + 0.001,
                              std::numeric_limits<double>::quiet_NaN(),
                              std::numeric_limits<double>::infinity(),
                              -std::numeric_limits<double>::infinity()}) {
            auto s = base;
            s.takes[0].positionSeconds = badPos;
            CHECK(s.write(out).failed());
        }

        auto badInner = base;
        badInner.takes[1].project.bpm = 999;
        CHECK(badInner.write(out).failed());
    }

    SECTION("Total rendered mono audio exceeding 512 MiB across set")
    {
        constexpr std::size_t kHalfLimitSamples =
            static_cast<std::size_t>(ca::TakeSet::kMaxTotalAudioBytes / sizeof(float) / 2u);
        ca::TakeSet oversized;
        ca::TakeProject p0;
        p0.sampleRate = 384000.0;
        p0.samples.assign(kHalfLimitSamples, 0.0f);
        p0.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});

        ca::TakeProject p1;
        p1.sampleRate = 384000.0;
        p1.samples.assign(kHalfLimitSamples + 1u, 0.0f); // 512 MiB + 4 bytes total
        p1.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});

        oversized.takes.push_back({std::move(p0), "A", 0.0});
        oversized.takes.push_back({std::move(p1), "B", 0.0});
        CHECK(oversized.write(out).failed());
    }

    CHECK_FALSE(out.exists());
}

TEST_CASE("TakeSet::read throws std::exception on bad, corrupted, truncated, and adversarial files")
{
    TempDirGuard tmp;
    const auto validFile = tmp.child("valid.choralimset");
    const auto base = makeSampleTakeSet();
    REQUIRE(base.write(validFile).wasOk());
    const auto validBytes = loadBytes(validFile);
    const std::uint32_t manifestBytes = readU32LE(validBytes.data() + 24u);
    const std::size_t take0Offset = kSetHeaderSize + manifestBytes;
    const std::uint64_t take0Bytes = readU64LE(validBytes.data() + kSetHeaderSize);

    SECTION("Missing, directory, empty, and short files")
    {
        CHECK_THROWS_AS(ca::TakeSet::read(juce::File{}), std::exception);
        CHECK_THROWS_AS(ca::TakeSet::read(tmp.child("missing.choralimset")), std::exception);
        CHECK_THROWS_AS(ca::TakeSet::read(tmp.dir), std::exception);

        const auto emptyFile = tmp.child("empty.choralimset");
        saveBytes(emptyFile, {});
        CHECK_THROWS_AS(ca::TakeSet::read(emptyFile), std::exception);

        const auto shortFile = tmp.child("short.choralimset");
        saveBytes(shortFile, std::vector<std::uint8_t>(validBytes.begin(), validBytes.begin() + 50));
        CHECK_THROWS_AS(ca::TakeSet::read(shortFile), std::exception);
    }

    SECTION("Wrong magic, set header corruption, unsupported version, flags, and oversized header claims")
    {
        const auto bad = tmp.child("bad-set-header.choralimset");

        auto bytes = validBytes;
        bytes[0] = 'X';
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);

        // Header bit flip (header CRC mismatch)
        bytes = validBytes;
        bytes[10] ^= 0x01u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);

        auto testHeaderMut = [&](auto mutate) {
            auto b = validBytes;
            mutate(b);
            writeU32LE(b.data() + kSetHeaderCrcOffset, crc32(b.data(), kSetHeaderCrcOffset));
            saveBytes(bad, b);
            CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);
        };

        for (std::uint32_t ver : {0u, 2u, 99u})
            testHeaderMut([&](auto& b) { writeU32LE(b.data() + 8u, ver); });

        testHeaderMut([](auto& b) { writeU32LE(b.data() + 12u, 1u); });         // non-zero flags
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 16u, 0u); });         // takeCount == 0
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 16u, 7u); });         // takeCount > 6
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 16u, 100000u); });    // huge takeCount
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 20u, 2u); });         // activeIndex == takeCount
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 24u, 0u); });         // manifestBytes == 0
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 24u, 10u); });        // manifestBytes < min
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 24u, 100000u); });    // manifestBytes > max
        testHeaderMut([](auto& b) { writeU32LE(b.data() + 24u, 0xFFFFFFFFu); });
    }

    SECTION("Payload corruption, truncation, and trailing bytes")
    {
        const auto bad = tmp.child("bad-set-payload.choralimset");

        // Flip 1 bit in manifest playhead (valid float change, invalid set payload CRC)
        auto bytes = validBytes;
        bytes[kSetHeaderSize + 8u] ^= 0x01u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);

        // Flip 1 bit in manifest take name
        bytes = validBytes;
        bytes[kSetHeaderSize + manifestBytes - 1u] ^= 0x01u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);

        // Flip 1 bit in embedded take header
        bytes = validBytes;
        bytes[take0Offset + 8u] ^= 0x01u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);

        // Flip 1 bit in embedded take payload
        bytes = validBytes;
        bytes[take0Offset + kHeaderSize + 12u] ^= 0x01u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);

        // Flip 1 bit in embedded take trailer CRC
        bytes = validBytes;
        bytes[take0Offset + static_cast<std::size_t>(take0Bytes) - 1u] ^= 0x01u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);

        // Flip 1 bit in outer set trailer CRC
        bytes = validBytes;
        bytes.back() ^= 0x80u;
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);

        // Truncated by 1 byte
        bytes = validBytes;
        bytes.pop_back();
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);

        // Trailing garbage byte
        bytes = validBytes;
        bytes.push_back(0x00u);
        saveBytes(bad, bytes);
        CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);
    }

    SECTION("Crafted valid-CRC sets with invalid manifest or embedded take fields are rejected")
    {
        const auto bad = tmp.child("bad-set-fields.choralimset");

        auto testMutatedSet = [&](auto mutate) {
            auto b = validBytes;
            mutate(b);
            fixSetHeaderAndPayloadCrcs(b);
            saveBytes(bad, b);
            CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);
        };

        // Non-finite, negative, and past-end playhead in manifest
        for (double badPos : {-0.1, 10.0, 500.0,
                              std::numeric_limits<double>::quiet_NaN(),
                              std::numeric_limits<double>::infinity(),
                              -std::numeric_limits<double>::infinity()}) {
            testMutatedSet([&](auto& b) {
                writeU64LE(b.data() + kSetHeaderSize + 8u, std::bit_cast<std::uint64_t>(badPos));
            });
        }

        // Manifest entry payloadBytes out of bounds or mismatched with file/take length
        testMutatedSet([](auto& b) { writeU64LE(b.data() + kSetHeaderSize, 10ull); });
        testMutatedSet([](auto& b) { writeU64LE(b.data() + kSetHeaderSize, (std::numeric_limits<std::uint64_t>::max)()); });
        testMutatedSet([&](auto& b) {
            // Shift 4 bytes from take0 to take1 so total file length still matches, but each take header mismatches.
            const std::size_t entry1Offset = kSetHeaderSize + 18u; // entry 0 has empty name
            const std::uint64_t take1Bytes = readU64LE(b.data() + entry1Offset);
            writeU64LE(b.data() + kSetHeaderSize, take0Bytes - 4u);
            writeU64LE(b.data() + entry1Offset, take1Bytes + 4u);
        });

        // Oversized nameLen claiming more bytes than remain in manifest
        testMutatedSet([](auto& b) { writeU16LE(b.data() + kSetHeaderSize + 16u, 500u); });
        testMutatedSet([](auto& b) { writeU16LE(b.data() + kSetHeaderSize + 16u, 1025u); });

        // Invalid UTF-8, embedded NUL, and control character inside entry 1 name
        const std::size_t entry1NameOffset = kSetHeaderSize + 18u + 18u;
        testMutatedSet([&](auto& b) { b[entry1NameOffset] = 0xFFu; });
        testMutatedSet([&](auto& b) { b[entry1NameOffset] = 0x00u; });
        testMutatedSet([&](auto& b) { b[entry1NameOffset] = '\n'; });

        // Trailing unconsumed byte inside manifest section
        {
            auto b = validBytes;
            b.insert(b.begin() + static_cast<std::ptrdiff_t>(take0Offset), 0x55u);
            writeU32LE(b.data() + 24u, manifestBytes + 1u);
            fixSetHeaderAndPayloadCrcs(b);
            saveBytes(bad, b);
            CHECK_THROWS_AS(ca::TakeSet::read(bad), std::exception);
        }

        // Embedded take header claiming huge sampleCount (valid inner header CRC and outer CRCs)
        testMutatedSet([&](auto& b) {
            writeU64LE(b.data() + take0Offset + 24u, 300ull * 384000ull + 1ull);
            writeU32LE(b.data() + take0Offset + kHeaderCrcOffset,
                       crc32(b.data() + take0Offset, kHeaderCrcOffset));
        });

        // Embedded take with valid inner and outer CRCs, but invalid BPM (20)
        testMutatedSet([&](auto& b) {
            writeU32LE(b.data() + take0Offset + kHeaderSize + 12u, 20u);
            const std::size_t innerPayload = static_cast<std::size_t>(take0Bytes) - kHeaderSize - kTrailerSize;
            writeU32LE(b.data() + take0Offset + static_cast<std::size_t>(take0Bytes) - kTrailerSize,
                       crc32(b.data() + take0Offset + kHeaderSize, innerPayload));
        });
    }
}

TEST_CASE("TakeProject and TakeSet preserve dead notes ('x'), underlying frets, alternatives, and edited durations")
{
    TempDirGuard tmp;

    auto makeDeadNoteTake = [](double sampleRate, std::size_t sampleCount) {
        ca::TakeProject project;
        project.sampleRate = sampleRate;
        project.samples.assign(sampleCount, 0.1f);
        project.profile = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("standard"));
        project.bpm = 120;
        project.beatsPerBar = 4;

        cc::TabNote transcribedDead;
        transcribedDead.id = 1;
        transcribedDead.chord = 1;
        transcribedDead.onsetSec = 0.10;
        transcribedDead.offsetSec = 0.625;
        transcribedDead.velocity = 0.7;
        transcribedDead.original = {2, 5, 0.42};
        transcribedDead.alternatives = {{1, 0, 0.31}, {3, 9, 0.27}};
        transcribedDead.position = cc::TabPosition{2, 5};
        transcribedDead.technique = "x";
        transcribedDead.inserted = false;

        cc::TabNote insertedDead;
        insertedDead.id = 2;
        insertedDead.chord = 2;
        insertedDead.onsetSec = 0.25;
        insertedDead.offsetSec = 0.3125;
        insertedDead.velocity = 0.8;
        insertedDead.original = cc::Fingering{};
        insertedDead.position = cc::TabPosition{4, 7};
        insertedDead.technique = "x";
        insertedDead.inserted = true;

        project.notes = {transcribedDead, insertedDead};
        return project;
    };

    const auto input = makeDeadNoteTake(48000.0, 48000u);
    const auto projectFile = tmp.child("dead-notes.choralim");
    REQUIRE(input.write(projectFile).wasOk());

    const auto loaded = ca::TakeProject::read(projectFile);
    REQUIRE(loaded.notes.size() == 2u);
    CHECK(loaded.notes[0].technique == "x");
    REQUIRE(loaded.notes[0].position.has_value());
    CHECK(*loaded.notes[0].position == cc::TabPosition{2, 5});
    CHECK(loaded.notes[0].original.stringNumber == 2);
    CHECK(loaded.notes[0].original.fret == 5);
    CHECK(loaded.notes[0].original.confidence == 0.42);
    REQUIRE(loaded.notes[0].alternatives.size() == 2u);
    CHECK(loaded.notes[0].offsetSec == 0.625);
    CHECK(loaded.notes[1].technique == "x");
    REQUIRE(loaded.notes[1].position.has_value());
    CHECK(*loaded.notes[1].position == cc::TabPosition{4, 7});
    CHECK(loaded.notes[1].inserted);
    CHECK(loaded.notes[1].offsetSec == 0.3125);

    ca::TakeSet set;
    set.takes.push_back({input, "Dead note pass", 0.25});
    auto second = makeDeadNoteTake(44100.0, 44100u);
    second.notes[0].offsetSec = 0.875;
    second.notes[1].position = cc::TabPosition{5, 12};
    set.takes.push_back({std::move(second), "Alternate pass", 0.5});
    set.activeIndex = 1u;

    const auto setFile = tmp.child("dead-notes.choralimset");
    REQUIRE(set.write(setFile).wasOk());
    const auto loadedSet = ca::TakeSet::read(setFile);
    REQUIRE(loadedSet.takes.size() == 2u);
    CHECK(loadedSet.takes[0].project.notes[0].technique == "x");
    CHECK(loadedSet.takes[0].project.notes[0].position->fret == 5);
    CHECK(loadedSet.takes[0].project.notes[0].original.confidence == 0.42);
    CHECK(loadedSet.takes[0].project.notes[0].offsetSec == 0.625);
    CHECK(loadedSet.takes[1].project.notes[0].technique == "x");
    CHECK(loadedSet.takes[1].project.notes[0].offsetSec == 0.875);
    CHECK(loadedSet.takes[1].project.notes[1].technique == "x");
    CHECK(loadedSet.takes[1].project.notes[1].position->fret == 12);
}

TEST_CASE("Stereo playback survives single projects and mixed dry and wet sets", "[take][project][wet]")
{
    TempDirGuard temp;
    const auto file = temp.child("tone.choralim");
    auto project = makeSampleProject();
    project.sections.emplace(1, "Intro");
    REQUIRE(project.write(file).wasOk());
    const auto dryBytes = loadBytes(file);
    const auto dry = ca::TakeProject::read(file);
    REQUIRE(dry.wet[0].empty());
    REQUIRE(dry.wet[1].empty());
    project.wet[0].assign(project.samples.size(), -.25f);
    project.wet[1].assign(project.samples.size(), .125f);
    project.wet[1].back() = .75f;
    REQUIRE(project.write(file).wasOk());
    auto bytes = loadBytes(file);
    REQUIRE(bytes.size() == dryBytes.size() + 2 * project.samples.size() * sizeof(float));
    const auto reopened = ca::TakeProject::read(file);
    CHECK(reopened.sections == project.sections);
    CHECK(reopened.samples == project.samples);
    CHECK(reopened.wet == project.wet);
    ca::TakeSet set;
    set.takes.push_back({dry, "Dry", 0.0});
    set.takes.push_back({reopened, "Amp", 0.125});
    set.activeIndex = 1;
    const auto bundle = temp.child("mixed.choralimset");
    REQUIRE(set.write(bundle).wasOk());
    const auto loaded = ca::TakeSet::read(bundle);
    REQUIRE(loaded.takes.size() == 2);
    CHECK(loaded.activeIndex == 1);
    CHECK(loaded.takes.front().project.wet[0].empty());
    CHECK(loaded.takes.back().project.wet == project.wet);
    CHECK(loaded.takes.back().project.samples == dry.samples);
    CHECK(loaded.takes.back().positionSeconds == 0.125);

    SECTION("Malformed stereo cannot replace the valid file") {
        project.wet[1].back() = std::numeric_limits<float>::infinity();
        CHECK(project.write(file).failed());
        project.wet[1].pop_back();
        CHECK(project.write(file).failed());
        project.wet[1].clear();
        CHECK(project.write(file).failed());
        CHECK(loadBytes(file) == bytes);
    }
    SECTION("The right channel is checksummed and validated even with a repaired checksum") {
        bytes[bytes.size() - kTrailerSize - 1] ^= 1;
        saveBytes(file, bytes);
        CHECK_THROWS(ca::TakeProject::read(file));
        writeU32LE(bytes.data() + bytes.size() - kTrailerSize - sizeof(float), 0x7fc00000u);
        fixHeaderAndPayloadCrcs(bytes);
        saveBytes(file, bytes);
        CHECK_THROWS(ca::TakeProject::read(file));
    }
    SECTION("A stereo flag alone cannot claim audio outside the file") {
        bytes = dryBytes;
        writeU32LE(bytes.data() + 12u, 3u);
        fixHeaderAndPayloadCrcs(bytes);
        saveBytes(file, bytes);
        CHECK_THROWS(ca::TakeProject::read(file));
    }
}

TEST_CASE("Session switching, editing, saving and reopening retain the recorded tone and dry export",
          "[take][project][wet]")
{
    TempDirGuard temp;
    ca::TakeTransport transport;
    ca::TakeSession session(transport);
    auto project = makeSampleProject();
    project.notes.clear();
    project.wet[0].assign(project.samples.size(), .25f);
    project.wet[1].assign(project.samples.size(), -.125f);
    session.openProject(project, "Amp");
    const auto edit = session.command(juce::JSON::parse(R"({"action":"trim","startSec":0.1,"endSec":0.4})"),
                                      {}, 48000, true);
    REQUIRE(edit["error"].toString().isEmpty());
    REQUIRE(static_cast<bool>(edit["wetPlayback"]));
    const auto rendered = session.snapshotForProject();
    REQUIRE(rendered.samples.size() == 14400);
    CHECK(rendered.wet[0][4000] == .25f);
    CHECK(rendered.wet[1][4000] == -.125f);
    CHECK(session.snapshotForExport("wav").audio == rendered.samples);
    project.wet = {};
    session.openProject(std::move(project), "Clean");
    REQUIRE_FALSE(transport.hasWetPlayback());
    const auto bundle = temp.child("takes.choralimset");
    REQUIRE(session.snapshotForSet().write(bundle).wasOk());
    ca::TakeTransport restored;
    ca::TakeSession reopened(restored);
    reopened.openSet(ca::TakeSet::read(bundle));
    REQUIRE_FALSE(restored.hasWetPlayback());
    const auto active = reopened.command(juce::JSON::parse(R"({"action":"selectTake","takeId":1})"),
                                          {}, 48000, true);
    REQUIRE(static_cast<bool>(active["wetPlayback"]));
    CHECK(restored.copySamples() == rendered.samples);
    CHECK(restored.copyWetSamples() == rendered.wet);
    REQUIRE(restored.play(.1));
    float l = 0, r = 0;
    restored.processPlayback(&l, &r, 1, 48000);
    CHECK(l == .25f);
    CHECK(r == -.125f);
}

TEST_CASE("Project validation rejects unsupported flags and malformed section tables with valid checksums",
          "[take-edge]")
{
    TempDirGuard tmp;
    const auto file = tmp.child("sections.choralim");
    ca::TakeProject project;
    project.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    project.sampleRate = 8000;
    project.samples.resize(800);
    project.sections = {{1, "A"}, {2, "B"}};
    REQUIRE(project.write(file).wasOk());
    const auto valid = loadBytes(file);
    // A v1 project with no notes stores its section count immediately after
    // the 24-byte metadata prefix. Each of these one-byte names uses five bytes.
    constexpr std::size_t sections = kHeaderSize + 24;
    REQUIRE(readU32LE(valid.data() + 16) == 24 + 2 + 5 + 5);
    const auto reject = [&](auto change) {
        auto bytes = valid;
        change(bytes);
        fixHeaderAndPayloadCrcs(bytes);
        saveBytes(file, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(file), std::runtime_error);
        CHECK_THROWS_AS(ca::TakeSet::read(file), std::runtime_error);
    };
    reject([](auto& b) { writeU32LE(b.data() + 12, 4); });
    reject([](auto& b) { writeU32LE(b.data() + kHeaderSize + 20, 131073); });
    reject([](auto& b) {
        writeU32LE(b.data() + 12, 3); // stereo plus sections
        writeU64LE(b.data() + 24, 48000000); // over the combined limit before any allocation
    });
    reject([](auto& b) { writeU16LE(b.data() + sections, 0); });
    reject([](auto& b) { writeU16LE(b.data() + sections, 65); });
    reject([](auto& b) { writeU16LE(b.data() + sections + 4, 161); });
    reject([](auto& b) { b[sections + 6] = 0; });
    reject([](auto& b) { b[sections + 6] = 0xff; });
    reject([](auto& b) { writeU16LE(b.data() + sections + 7, 1); });
}

TEST_CASE("Project voicing and technique length limits are enforced during both save and load", "[take-edge]")
{
    TempDirGuard tmp;
    const auto file = tmp.child("limits.choralim");
    ca::TakeProject project;
    project.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    project.sampleRate = 8000;
    project.samples.resize(800);
    auto& note = project.notes.emplace_back();
    note.id = 1;
    note.offsetSec = .08;
    note.position = cc::TabPosition{1, 0};
    note.original = {1, 0, 1.};
    note.alternatives.assign(64, cc::Fingering{2, 5, .25});
    REQUIRE(project.write(file).wasOk());
    const auto valid = loadBytes(file);
    note.alternatives.push_back({3, 9, .1});
    CHECK(project.write(file).failed());
    CHECK(loadBytes(file) == valid);
    CHECK(ca::TakeProject::read(file).notes.at(0).alternatives.size() == 64);

    // The inserted flag precedes the technique length, then the alternative
    // count. This note has an empty technique, so the two fields are adjacent.
    const std::size_t length = kHeaderSize + 24 + 57;
    REQUIRE(valid.at(length) == 0);
    REQUIRE(valid.at(length + 1) == 64);
    for (const auto pos : {length, length + 1}) {
        auto bytes = valid;
        bytes[pos] = pos == length ? 17 : 65;
        fixHeaderAndPayloadCrcs(bytes);
        saveBytes(file, bytes);
        CHECK_THROWS_AS(ca::TakeProject::read(file), std::runtime_error);
    }
}

TEST_CASE("Take set validation rejects a plausible manifest larger than the available payload", "[take-edge]")
{
    TempDirGuard tmp;
    const auto file = tmp.child("truncated.choralimset");
    ca::TakeSet set;
    ca::TakeProject project;
    project.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    project.sampleRate = 8000;
    project.samples.resize(800);
    set.takes.push_back({std::move(project), "One", 0.});
    REQUIRE(set.write(file).wasOk());
    auto bytes = loadBytes(file);
    bytes.resize(128);
    writeU32LE(bytes.data() + 24, 512);
    fixSetHeaderAndPayloadCrcs(bytes);
    saveBytes(file, bytes);
    CHECK_THROWS_AS(ca::TakeSet::read(file), std::runtime_error);
    bytes.resize(39);
    saveBytes(file, bytes);
    CHECK_THROWS_AS(ca::TakeSet::read(file), std::runtime_error);
}
