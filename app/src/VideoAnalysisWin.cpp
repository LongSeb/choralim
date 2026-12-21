// SPDX-License-Identifier: GPL-3.0-or-later
#include "VideoAnalysis.h"
#include "TakeProject.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace choralim::app {
namespace {

using Microsoft::WRL::ComPtr;
constexpr DWORD audioStream = MF_SOURCE_READER_FIRST_AUDIO_STREAM;
constexpr auto tooLong = "Movie audio exceeds the take limit. Trim the movie and try again.";

void check(HRESULT result, const char* message)
{
    if (FAILED(result))
        throw std::runtime_error(message);
}

// Windows N can lack the Media Feature Pack. Load these only during import,
// so the rest of the studio can still run without the decoder installed.
struct MediaFoundation {
    const juce::File system = juce::File::getSpecialLocation(juce::File::windowsSystemDirectory);
    juce::DynamicLibrary platform{system.getChildFile("mfplat.dll").getFullPathName()};
    juce::DynamicLibrary reader{system.getChildFile("mfreadwrite.dll").getFullPathName()};
    decltype(&MFStartup) startup = platform.getFunction<decltype(MFStartup)>("MFStartup");
    decltype(&MFShutdown) shutdown = platform.getFunction<decltype(MFShutdown)>("MFShutdown");
    decltype(&MFCreateMediaType) createType = platform.getFunction<decltype(MFCreateMediaType)>("MFCreateMediaType");
    decltype(&MFCreateSourceReaderFromURL) open =
        reader.getFunction<decltype(MFCreateSourceReaderFromURL)>("MFCreateSourceReaderFromURL");

    MediaFoundation()
    {
        if (!startup || !shutdown || !createType || !open)
            throw std::runtime_error("Windows Media Foundation is unavailable. Install the Media Feature Pack.");
        check(startup(MF_VERSION, MFSTARTUP_LITE), "Could not start Windows Media Foundation.");
    }

    ~MediaFoundation() { shutdown(); }
};

void verifyFormat(IMFSourceReader& reader, UINT32 rate, UINT32 expectedChannels)
{
    ComPtr<IMFMediaType> actual;
    check(reader.GetCurrentMediaType(audioStream, actual.GetAddressOf()), "Could not read the movie audio format.");
    GUID subtype{};
    UINT32 channels = 0, samples = 0, bits = 0, alignment = 0;
    if (FAILED(actual->GetGUID(MF_MT_SUBTYPE, &subtype)) || subtype != MFAudioFormat_Float ||
        FAILED(actual->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels)) || channels != expectedChannels ||
        FAILED(actual->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &samples)) || samples != rate ||
        FAILED(actual->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits)) || bits != 32 ||
        FAILED(actual->GetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, &alignment)) || alignment != channels * sizeof(float))
        throw std::runtime_error("Windows could not convert the movie audio to the requested format.");
}

UINT32 configureAudio(const MediaFoundation& mf, IMFSourceReader& reader, UINT32 rate, bool keepSide)
{
    // Disable every other stream before reading so video frames never queue.
    check(reader.SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE), "Could not select the movie tracks.");
    check(reader.SetStreamSelection(audioStream, TRUE), "The movie has no readable audio track.");

    UINT32 channels = 1;
    if (keepSide) {
        ComPtr<IMFMediaType> native;
        UINT32 sourceChannels = 0;
        if (SUCCEEDED(reader.GetNativeMediaType(audioStream, 0, native.GetAddressOf())) &&
            SUCCEEDED(native->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &sourceChannels)) && sourceChannels == 2)
            channels = 2;
    }
    const UINT32 frameBytes = channels * static_cast<UINT32>(sizeof(float));
    ComPtr<IMFMediaType> type;
    check(mf.createType(type.GetAddressOf()), "Could not create an audio format.");
    constexpr auto error = "Could not configure the movie audio decoder.";
    check(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio), error);
    check(type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float), error);
    check(type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels), error);
    check(type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate), error);
    check(type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32), error);
    check(type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, frameBytes), error);
    check(type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * frameBytes), error);
    check(type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE), error);
    check(reader.SetCurrentMediaType(audioStream, nullptr, type.Get()),
          "Windows could not decode this movie's audio. Try an MP4 with AAC audio.");
    verifyFormat(reader, rate, channels);
    return channels;
}

void copySample(IMFSample& sample, LONGLONG timestamp, UINT32 rate, std::size_t limit,
                std::size_t& remainingFrames, DecodedAudio& audio, UINT32 channels)
{
    DWORD bytes = 0;
    check(sample.GetTotalLength(&bytes), "Could not read the movie audio block size.");
    if (bytes == 0)
        return;
    // Check before ConvertToContiguousBuffer, which can allocate a copy.
    const auto frameBytes = channels * sizeof(float);
    if (bytes % frameBytes != 0 || bytes > 16u * 1024u * 1024u)
        throw std::runtime_error("Invalid movie audio block size.");
    const auto frames = bytes / frameBytes;
    if (frames > remainingFrames)
        throw std::runtime_error(tooLong);
    remainingFrames -= frames;

    // Source Reader timestamps use 100 ns units. Preserve leading silence and
    // gaps, but discard any negative-time decoder priming before presentation.
    const auto start = std::llround(static_cast<double>(timestamp) * rate / 10000000.0);
    if (start <= -static_cast<long long>(frames))
        return;
    const auto skip = static_cast<std::size_t>(std::max(0LL, -start));
    const auto offset = static_cast<std::size_t>(std::max(0LL, start));
    const auto count = frames - skip;
    if (offset > limit || count > limit - offset)
        throw std::runtime_error(tooLong);

    ComPtr<IMFMediaBuffer> buffer;
    check(sample.ConvertToContiguousBuffer(buffer.GetAddressOf()), "Could not read the movie audio.");
    BYTE* data = nullptr;
    DWORD length = 0;
    check(buffer->Lock(&data, nullptr, &length), "Could not access the movie audio samples.");
    const juce::ScopeGuard unlock{[&] { buffer->Unlock(); }};
    if (data == nullptr || length != bytes)
        throw std::runtime_error("Incomplete movie audio block.");
    const auto prepare = [&](std::vector<float>& plane) {
        if (offset + count > plane.capacity())
            plane.reserve(std::min(limit, std::max(offset + count, 2 * plane.capacity())));
        if (offset + count > plane.size())
            plane.resize(offset + count);
        return plane.data() + offset;
    };
    auto* mono = prepare(audio.mono);
    auto* side = channels == 2 ? prepare(audio.side) : nullptr;
    if (!side) {
        std::memcpy(mono, data + skip * frameBytes, count * frameBytes);
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            float pair[2];
            std::memcpy(pair, data + (skip + i) * frameBytes, sizeof(pair));
            mono[i] = 0.5f * pair[0] + 0.5f * pair[1];
            side[i] = 0.5f * pair[0] - 0.5f * pair[1];
        }
    }
    const auto finite = [](float value) { return std::isfinite(value); };
    if (!std::all_of(mono, mono + count, finite) || (side && !std::all_of(side, side + count, finite)))
        throw std::runtime_error("The movie contains invalid audio samples.");
}

} // namespace

DecodedAudio decodeMovieAudio(const juce::File& file, double targetRate, double maxSeconds, bool keepSide)
{
    if (!(targetRate >= TakeProject::kMinSampleRate && targetRate <= TakeProject::kMaxSampleRate &&
          std::floor(targetRate) == targetRate))
        throw std::runtime_error("Choose a whole-number audio sample rate between 8 and 384 kHz.");
    if (!(maxSeconds > 0 && std::isfinite(maxSeconds)))
        throw std::runtime_error("Choose a positive, finite movie duration limit.");
    if (!file.existsAsFile())
        throw std::runtime_error("The movie file could not be found.");
    const auto rate = static_cast<UINT32>(targetRate);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
    const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (com != RPC_E_CHANGED_MODE)
        check(com, "Could not initialize Windows audio decoding.");
    const juce::ScopeGuard uninitialize{[com] { if (SUCCEEDED(com)) CoUninitialize(); }};
    const MediaFoundation mf;
    ComPtr<IMFSourceReader> reader;
    check(mf.open(file.getFullPathName().toWideCharPointer(), nullptr, reader.GetAddressOf()),
          "Windows could not open this movie. Try an MP4 with AAC audio.");
    const auto channels = configureAudio(mf, *reader.Get(), rate, keepSide);
    const auto limit = std::min<std::size_t>(TakeSet::kMaxTotalAudioBytes / (channels * sizeof(float)),
        static_cast<std::size_t>(std::round(std::min(maxSeconds, TakeProject::kMaxDurationSeconds) * targetRate)));

    DecodedAudio audio;
    // Bound work independently of timestamps, allowing one second of decoder
    // priming. Empty samples still consume the read and elapsed time budgets.
    auto remainingFrames = limit + rate;
    for (unsigned reads = 0; ; ++reads) {
        if (reads >= 1000000 || std::chrono::steady_clock::now() >= deadline)
            throw std::runtime_error("Movie audio decoding timed out. Try a shorter clip.");
        ComPtr<IMFSample> sample;
        LONGLONG timestamp = 0;
        DWORD flags = 0;
        const auto result = reader->ReadSample(audioStream, 0, nullptr, &flags, &timestamp, sample.GetAddressOf());
        if (FAILED(result) || (flags & MF_SOURCE_READERF_ERROR) != 0)
            throw std::runtime_error("Windows could not decode the movie audio.");
        if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0)
            verifyFormat(*reader.Get(), rate, channels);
        if (sample)
            copySample(*sample.Get(), timestamp, rate, limit, remainingFrames, audio, channels);
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0)
            break;
    }
    if (audio.mono.empty())
        throw std::runtime_error("The movie contains no audio samples.");
    return audio;
}

std::vector<core::FretHint> trackHands(const juce::File&, NeckLine, const std::atomic<bool>&)
{
    // There is no hand landmark detector in the Windows build. Keep audio in control.
    return {};
}

} // namespace choralim::app
