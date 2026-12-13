// SPDX-License-Identifier: GPL-3.0-or-later
// Offline benchmark entry point. Standard output is reserved for a single JSON document.
#include <choralim/core/transcription.hpp>
#include <choralim/core/tuning.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace cc = choralim::core;

namespace {
constexpr auto usage = "Usage: choralim-cli transcribe --input take.wav "
                       "[--profile guitar.json | --preset e-standard] [--model file.onnx] [--string 1..7]";

struct Options {
    juce::String input, profile, preset, model, singleString;
};

Options parse(const juce::StringArray& args)
{
    if (args[1] != "transcribe" || args.size() % 2 != 0)
        throw std::invalid_argument(usage);
    Options options;
    for (int i = 2; i < args.size(); i += 2) {
        const auto& key = args[i];
        const auto& value = args[i + 1];
        auto* dest = key == "--input" ? &options.input
                   : key == "--profile" ? &options.profile
                   : key == "--preset" ? &options.preset
                   : key == "--string" ? &options.singleString
                   : key == "--model" ? &options.model : nullptr;
        if (!dest || dest->isNotEmpty() || value.isEmpty() || value.startsWith("--"))
            throw std::invalid_argument(usage);
        *dest = value;
    }
    if (options.input.isEmpty() || (options.profile.isNotEmpty() && options.preset.isNotEmpty()))
        throw std::invalid_argument(usage);
    if (options.singleString.isNotEmpty() && (options.singleString.length() != 1 ||
        !options.singleString.containsOnly("1234567")))
        throw std::invalid_argument(usage);
    return options;
}

juce::File resolve(const juce::String& name)
{
    return juce::File::getCurrentWorkingDirectory().getChildFile(name);
}

cc::GuitarProfile loadProfile(const Options& options)
{
    if (options.profile.isNotEmpty()) {
        const auto file = resolve(options.profile);
        if (!file.existsAsFile())
            throw std::invalid_argument("Profile file not found");
        std::string error;
        const auto profile = cc::guitarProfileFromJson(file.loadFileAsString().toStdString(), &error);
        if (!profile)
            throw std::invalid_argument("Invalid profile: " + error);
        return *profile;
    }
    const auto preset = options.preset.isEmpty() ? "e-standard" : options.preset.toStdString();
    for (const auto& known : cc::Tuning::presets())
        if (preset == known.id)
            return cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset(preset));
    throw std::invalid_argument("Unknown tuning preset: " + preset);
}

// JUCE fills unread samples with zeros. A truncated take must not look like
// a successful transcription of silence. Check bounds before decoding.
void checkWavLength(juce::FileInputStream& input)
{
    const auto size = input.getTotalLength();
    const auto tag = [&input] {
        char bytes[4];
        if (input.read(bytes, 4) != 4)
            throw std::invalid_argument("Truncated WAV header");
        return std::string(bytes, 4);
    };
    const auto container = tag();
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

juce::AudioBuffer<float> readInput(const juce::File& file)
{
    auto stream = file.createInputStream();
    if (!stream)
        throw std::invalid_argument("Cannot open input WAV");
    checkWavLength(*stream);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(stream.release(), true));
    if (!reader || reader->numChannels != 1 || reader->lengthInSamples <= 0
        || !(reader->sampleRate >= 44100 && reader->sampleRate <= 192000))
        throw std::invalid_argument("Expected a non-empty mono WAV at 44.1 to 192 kHz");

    const double ratio = reader->sampleRate / cc::kAnalysisRate;
    const auto length = std::ceil(static_cast<double>(reader->lengthInSamples) / ratio);
    // This offline implementation retains the full spectrogram in memory.
    if (length > 600 * cc::kAnalysisRate)
        throw std::invalid_argument("Split recordings longer than 10 minutes before analysis");
    juce::AudioBuffer<float> output(1, static_cast<int>(length));
    if (ratio == 1.0) {
        if (!reader->read(&output, 0, output.getNumSamples(), 0, true, false))
            throw std::runtime_error("Failed to decode WAV");
    } else {
        constexpr int block = 4096;
        juce::AudioFormatReaderSource source(reader.get(), false);
        juce::ResamplingAudioSource converter(&source, false, 1);
        converter.setResamplingRatio(ratio);
        converter.prepareToPlay(block, cc::kAnalysisRate);
        for (int i = 0; i < output.getNumSamples(); i += block)
            converter.getNextAudioBlock({&output, i, std::min(block, output.getNumSamples() - i)});
        converter.releaseResources();
    }
    return output;
}

juce::var position(const cc::Fingering& pos)
{
    juce::var value(new juce::DynamicObject());
    auto& object = *value.getDynamicObject();
    object.setProperty("stringNumber", pos.stringNumber);
    object.setProperty("fret", pos.fret);
    object.setProperty("confidence", pos.confidence);
    return value;
}

juce::String serialize(const cc::Transcription& take)
{
    juce::Array<juce::var> notes;
    for (const auto& entry : take.notes) {
        auto value = position(entry.position);
        auto& note = *value.getDynamicObject();
        note.setProperty("onsetSec", entry.note.onsetSec);
        note.setProperty("offsetSec", entry.note.offsetSec);
        note.setProperty("pitchHz", entry.note.pitchHz);
        note.setProperty("velocity", entry.note.velocity);
        juce::Array<juce::var> alternatives;
        for (const auto& other : entry.alternatives)
            alternatives.add(position(other));
        note.setProperty("alternatives", alternatives);
        notes.add(value);
    }
    juce::var result(new juce::DynamicObject());
    result.getDynamicObject()->setProperty("provider", juce::String(take.provider));
    result.getDynamicObject()->setProperty("rejectedCandidates", static_cast<juce::int64>(take.rejectedCandidates));
    result.getDynamicObject()->setProperty("notes", notes);
    return juce::JSON::toString(result, true);
}
} // namespace

#if JUCE_WINDOWS
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    try {
       #if JUCE_WINDOWS
        const juce::StringArray args(argv, argc);
       #else
        juce::StringArray args;
        for (int i = 0; i < argc; ++i)
            args.add(juce::String::fromUTF8(argv[i]));
       #endif
        if (argc == 2 && args[1] == "--help") {
            std::cout << usage << '\n';
            return 0;
        }
        const auto options = parse(args);
        const auto profile = loadProfile(options);
        const auto audio = readInput(resolve(options.input));
        const std::span<const float> samples(audio.getReadPointer(0),
                                             static_cast<std::size_t>(audio.getNumSamples()));
       #if JUCE_WINDOWS
        const std::filesystem::path model(options.model.toWideCharPointer());
       #else
        const std::filesystem::path model(options.model.toStdString());
       #endif
        std::cout << serialize(cc::transcribeGuitar(samples, profile, model, options.singleString.getIntValue())) << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
