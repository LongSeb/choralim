// SPDX-License-Identifier: GPL-3.0-or-later
#include "AudioImport.h"

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>

namespace ca = choralim::app;

namespace {
void writeAudio(const juce::File& file, const juce::AudioBuffer<float>& audio, double rate)
{
    using Options = juce::AudioFormatWriterOptions;
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    REQUIRE(stream != nullptr);
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    auto* format = formats.findFormatForFileExtension(file.getFileExtension());
    REQUIRE(format != nullptr);
    const auto options = Options{}.withSampleRate(rate).withNumChannels(audio.getNumChannels());
    const auto encoding = file.hasFileExtension("wav")
        ? options.withBitsPerSample(32).withSampleFormat(Options::SampleFormat::floatingPoint)
        : options.withBitsPerSample(16);
    auto writer = format->createWriterFor(stream, encoding);
    REQUIRE(writer != nullptr);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
}
}

TEST_CASE("Audio import preserves mono samples and averages stereo through the final block", "[import]")
{
    for (const int channels : {1, 2}) {
        CAPTURE(channels);
        juce::TemporaryFile temp(".wav");
        juce::AudioBuffer<float> audio(channels, 4101);
        audio.clear();
        audio.setSample(0, 0, 1.25f);
        audio.setSample(0, 4100, -0.5f);
        if (channels == 2) {
            audio.setSample(1, 4095, 0.5f);
            audio.setSample(1, 4100, 0.5f);
        }
        writeAudio(temp.getFile(), audio, 48000);
        const auto mono = ca::decodeAudioFile(temp.getFile(), 48000, 1.0);
        REQUIRE(mono.size() == 4101);
        const auto separated = ca::decodeAudioFile(temp.getFile(), 48000, 1.0, true);
        REQUIRE(separated.mono == mono);
        if (channels == 2) {
            REQUIRE(separated.side.size() == mono.size());
            CHECK(separated.side.front() == 0.625f);
            CHECK(separated.side[4095] == -0.25f);
            CHECK(separated.side.back() == -0.5f);
        } else {
            CHECK(separated.side.empty());
        }
        CHECK(mono.front() == (channels == 1 ? 1.25f : 0.625f));
        CHECK(mono[4095] == (channels == 1 ? 0.0f : 0.25f));
        CHECK(mono.back() == (channels == 1 ? -0.5f : 0.0f));
    }
}

TEST_CASE("AIFF import preserves stereo balance, frequency and duration across rates", "[import]")
{
    constexpr double omega = 2.0 * std::numbers::pi * 220.0;
    for (const int rate : {44100, 96000}) {
        CAPTURE(rate);
        juce::TemporaryFile temp(".aiff");
        juce::AudioBuffer<float> audio(2, rate / 4);
        audio.clear();
        for (int i = 0; i < audio.getNumSamples(); ++i)
            audio.setSample(1, i, static_cast<float>(0.8 * std::sin(omega * i / rate)));
        writeAudio(temp.getFile(), audio, rate);
        const auto mono = ca::decodeAudioFile(temp.getFile(), 48000, 0.25);
        REQUIRE(mono.size() == 12000);
        const auto separated = ca::decodeAudioFile(temp.getFile(), 48000, 0.25, true);
        REQUIRE(separated.mono == mono);
        REQUIRE(separated.side.size() == mono.size());
        for (std::size_t i = 0; i < mono.size(); i += 271)
            CHECK(std::abs(mono[i] + separated.side[i]) < 1e-6f);
        double error = 0.0;
        for (std::size_t i = 0; i < mono.size(); ++i)
            error = std::max(error, std::abs(mono[i] - 0.4 * std::sin(omega * static_cast<double>(i) / 48000)));
        CHECK(error < 0.02);
    }
}

TEST_CASE("Audio import rejects invalid limits and overlong audio without trimming", "[import]")
{
    juce::TemporaryFile temp(".wav");
    juce::AudioBuffer<float> audio(1, 4801);
    audio.clear();
    writeAudio(temp.getFile(), audio, 48000);
    CHECK_THROWS(ca::decodeAudioFile(temp.getFile(), 8000, 0.1));
    for (const double invalid : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::quiet_NaN()}) {
        CHECK_THROWS(ca::decodeAudioFile(temp.getFile(), invalid, 1.0));
        CHECK_THROWS(ca::decodeAudioFile(temp.getFile(), 48000, invalid));
    }
    CHECK_THROWS(ca::decodeAudioFile(temp.getFile(), 384001, 1.0));
}

#if JUCE_USE_FLAC
TEST_CASE("FLAC import preserves the full take", "[import]")
{
    juce::TemporaryFile temp(".flac");
    juce::AudioBuffer<float> audio(1, 8193);
    audio.clear();
    audio.setSample(0, 8192, -0.5f);
    writeAudio(temp.getFile(), audio, 48000);
    const auto mono = ca::decodeAudioFile(temp.getFile(), 48000, 1.0);
    REQUIRE(mono.size() == 8193);
    CHECK(std::abs(mono.back() + 0.5f) < 0.0001f);
}
#endif

TEST_CASE("Audio import rejects unreadable, truncated and invalid recordings", "[import]")
{
    juce::TemporaryFile temp(".wav");
    const auto& file = temp.getFile();
    juce::AudioBuffer<float> audio(1, 128);
    audio.clear();
    SECTION("missing or unknown format") {
        CHECK_THROWS(ca::decodeAudioFile(file, 48000, 1.0));
        REQUIRE(file.replaceWithText("invalid audio"));
    }
    SECTION("non-finite float") {
        audio.setSample(0, 5, std::numeric_limits<float>::quiet_NaN());
        writeAudio(file, audio, 48000);
    }
    SECTION("multichannel") {
        audio.setSize(4, 128);
        audio.clear();
        writeAudio(file, audio, 48000);
    }
    CHECK_THROWS(ca::decodeAudioFile(file, 48000, 1.0));
}

TEST_CASE("Truncated WAV and AIFF imports fail before JUCE can pad missing samples", "[import]")
{
    juce::AudioBuffer<float> audio(1, 128);
    audio.clear();
    for (const auto* suffix : {".wav", ".aiff"}) {
        CAPTURE(suffix);
        juce::TemporaryFile temp(suffix);
        const auto& file = temp.getFile();
        writeAudio(file, audio, 48000);
        juce::MemoryBlock bytes;
        REQUIRE(file.loadFileAsData(bytes));
        REQUIRE(file.replaceWithData(bytes.getData(), bytes.getSize() - 16));
        CHECK_THROWS(ca::decodeAudioFile(file, 48000, 1.0));
    }
}
