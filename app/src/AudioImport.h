// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "TakeProject.h"
#include "VideoAnalysis.h"
#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace choralim::app {
namespace audio_import_detail {

// JUCE fills unread samples with zeros. A truncated take must not look like
// a successful transcription of silence. Check bounds before decoding.
inline void checkContainerLength(juce::FileInputStream& input, bool requireWav)
{
    const auto size = input.getTotalLength();
    const auto tag = [&input] {
        char bytes[4];
        if (input.read(bytes, 4) != 4)
            throw std::invalid_argument("Truncated audio header");
        return std::string(bytes, 4);
    };
    const auto container = tag();
    if (!requireWav && container != "RIFF" && container != "RF64") {
        if (container == "FORM" && (size < 12 || 8LL + static_cast<juce::uint32>(input.readIntBigEndian()) > size))
            throw std::invalid_argument("Truncated AIFF recording");
        if (!input.setPosition(0))
            throw std::runtime_error("Could not rewind the audio file.");
        return;
    }
    const auto length = [&input] { return static_cast<juce::uint32>(input.readInt()); };
    juce::int64 end = 8LL + length();
    if (tag() != "WAVE" || (container != "RIFF" && container != "RF64"))
        throw std::invalid_argument("Expected a WAV file");
    juce::int64 extendedDataSize = 0;
    if (container == "RF64") {
        if (tag() != "ds64" || length() < 28 || size < 48)
            throw std::invalid_argument("Invalid RF64 length header");
        const auto riffSize = input.readInt64();
        if (riffSize < 40 || riffSize > size - 8)
            throw std::invalid_argument("Truncated RF64 recording");
        end = 8 + riffSize;
        extendedDataSize = input.readInt64();
    }
    if (end > size)
        throw std::invalid_argument("Truncated WAV recording");
    for (juce::int64 pos = 12; pos <= end - 8;) {
        if (!input.setPosition(pos))
            break;
        const auto id = tag();
        juce::int64 bytes = length();
        if (id == "data" && container == "RF64")
            bytes = extendedDataSize;
        if (bytes < 0 || bytes > end - pos - 8)
            throw std::invalid_argument("Truncated WAV chunk");
        if (id == "data" && bytes > 0 && input.setPosition(0))
            return;
        pos += 8 + bytes + (bytes & 1);
    }
    throw std::invalid_argument("Missing or empty WAV data");
}

// AudioFormatReaderSource discards read errors. Propagate them and mix before
// resampling so the optional side signal shares the same filter and clock.
class ImportSource final : public juce::AudioSource {
public:
    explicit ImportSource(juce::AudioFormatReader& reader) : reader_(reader) {}
    void prepareToPlay(int, double) override { position_ = 0; }
    void releaseResources() override {}

    void getNextAudioBlock(const juce::AudioSourceChannelInfo& block) override
    {
        const auto remaining = reader_.lengthInSamples - position_;
        const auto count = static_cast<int>(std::min<juce::int64>(block.numSamples, remaining));
        auto* side = block.buffer->getNumChannels() == 2
            ? block.buffer->getWritePointer(1, block.startSample) : nullptr;
        if (!side && reader_.numChannels == 2 && right_.size() < static_cast<std::size_t>(count))
            right_.resize(static_cast<std::size_t>(count));
        auto* mono = block.buffer->getWritePointer(0, block.startSample);
        float* channels[]{mono, side ? side : right_.data()};
        if (count > 0 && !reader_.read(channels, static_cast<int>(reader_.numChannels), position_, count))
            throw std::runtime_error("Could not decode the audio file.");
        if (reader_.numChannels == 2) {
            for (int i = 0; i < count; ++i) {
                const auto left = 0.5f * mono[i], right = 0.5f * channels[1][i];
                mono[i] = left + right;
                if (side)
                    side[i] = left - right;
            }
        }
        position_ += count;
        if (count < block.numSamples)
            block.buffer->clear(block.startSample + count, block.numSamples - count);
    }

private:
    juce::AudioFormatReader& reader_;
    std::vector<float> right_;
    juce::int64 position_ = 0;
};

inline DecodedAudio decode(juce::AudioFormatReader& reader, double targetRate, double maxSeconds, bool keepSide)
{
    const auto validRate = [](double rate) {
        return rate >= TakeProject::kMinSampleRate && rate <= TakeProject::kMaxSampleRate;
    };
    if (!validRate(targetRate) || !validRate(reader.sampleRate))
        throw std::invalid_argument("Use sample rates between 8 and 384 kHz.");
    if (reader.lengthInSamples <= 0 || (reader.numChannels != 1 && reader.numChannels != 2))
        throw std::invalid_argument("Choose a non-empty mono or stereo recording.");
    const auto frames = static_cast<double>(reader.lengthInSamples);
    const bool sameRate = juce::approximatelyEqual(reader.sampleRate, targetRate);
    const auto length = sameRate ? frames : std::ceil(frames * targetRate / reader.sampleRate);
    const int channels = keepSide && reader.numChannels == 2 ? 2 : 1;
    if (!std::isfinite(maxSeconds) || maxSeconds <= 0 || frames / reader.sampleRate > maxSeconds ||
        length > std::round(maxSeconds * targetRate) || length * channels > TakeSet::kMaxTotalAudioBytes / sizeof(float))
        throw std::invalid_argument("The recording exceeds the take length limit.");

    const auto size = static_cast<int>(length);
    DecodedAudio audio;
    audio.mono.resize(static_cast<std::size_t>(size));
    if (channels == 2)
        audio.side.resize(audio.mono.size());
    float* planes[]{audio.mono.data(), audio.side.data()};
    juce::AudioBuffer<float> output(planes, channels, size);
    constexpr int blockSize = 4096;
    ImportSource source(reader);
    juce::ResamplingAudioSource resampler(&source, false, channels);
    resampler.setResamplingRatio(reader.sampleRate / targetRate);
    juce::AudioSource& input = sameRate ? static_cast<juce::AudioSource&>(source) : resampler;
    input.prepareToPlay(blockSize, targetRate);
    for (int i = 0; i < size; i += blockSize)
        input.getNextAudioBlock({&output, i, std::min(blockSize, size - i)});
    input.releaseResources();
    const auto finite = [](float sample) { return std::isfinite(sample); };
    if (!std::ranges::all_of(audio.mono, finite) || !std::ranges::all_of(audio.side, finite))
        throw std::invalid_argument("The recording contains invalid audio samples.");
    return audio;
}

inline std::vector<float> decode(juce::AudioFormatReader& reader, double targetRate, double maxSeconds)
{
    return decode(reader, targetRate, maxSeconds, false).mono;
}
} // namespace audio_import_detail

/// Offline only. Decode the whole file at the session rate, or throw.
[[nodiscard]] inline DecodedAudio decodeAudioFile(const juce::File& file, double targetRate,
                                                  double maxSeconds, bool keepSide)
{
    auto stream = file.createInputStream();
    if (!stream)
        throw std::invalid_argument("Could not open the audio file.");
    audio_import_detail::checkContainerLength(*stream, false);
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(std::move(stream)));
    if (!reader)
        throw std::invalid_argument("Unsupported or unreadable audio file.");
    return audio_import_detail::decode(*reader, targetRate, maxSeconds, keepSide);
}

[[nodiscard]] inline std::vector<float> decodeAudioFile(const juce::File& file, double targetRate,
                                                       double maxSeconds)
{
    return decodeAudioFile(file, targetRate, maxSeconds, false).mono;
}
} // namespace choralim::app
