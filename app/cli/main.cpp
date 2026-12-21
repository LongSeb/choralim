// SPDX-License-Identifier: GPL-3.0-or-later
// Offline benchmark entry point. Standard output is reserved for a single JSON document.
#include "../src/AudioImport.h"
#include "../src/BendData.h"
#include "../src/HandAnnotations.h"

#include <choralim/core/transcription.hpp>
#include <choralim/core/guitar_isolation.hpp>
#include <choralim/core/tuning.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace cc = choralim::core;

namespace {
constexpr auto usage = "Usage: choralim-cli transcribe --input take.wav "
                       "[--profile guitar.json | --preset e-standard] [--model file.onnx] [--string 1..7] "
                       "[--fret-hints hints.json] [--isolate guitar.onnx] [--part lead]";

struct Options {
    juce::String input, profile, preset, model, singleString, fretHints, isolate, part;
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
                   : key == "--fret-hints" ? &options.fretHints
                   : key == "--isolate" ? &options.isolate
                   : key == "--part" ? &options.part
                   : key == "--model" ? &options.model : nullptr;
        if (!dest || dest->isNotEmpty() || value.isEmpty() || value.startsWith("--"))
            throw std::invalid_argument(usage);
        *dest = value;
    }
    if ((options.part.isNotEmpty() && options.part != "lead")
        || (options.part.isNotEmpty() && options.model.isNotEmpty())
        || (options.singleString.isNotEmpty() && (options.part.isNotEmpty() || options.isolate.isNotEmpty())))
        throw std::invalid_argument(usage);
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

std::vector<cc::FretHint> loadFretHints(const juce::String& path)
{
    if (path.isEmpty())
        return {};
    const auto file = resolve(path);
    if (!file.existsAsFile())
        throw std::invalid_argument("Fret hints file not found");
    if (file.getSize() > 8 * 1024 * 1024)
        throw std::invalid_argument("Fret hints file exceeds 8 MiB");
    return choralim::app::parseHandAnnotations(juce::JSON::parse(file), true);
}

choralim::app::DecodedAudio readInput(const juce::File& file, bool stereo)
{
    auto stream = file.createInputStream();
    if (!stream)
        throw std::invalid_argument("Cannot open input WAV");
    choralim::app::audio_import_detail::checkContainerLength(*stream, true);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(stream.release(), true));
    if (!reader || (reader->numChannels != 1 && !(stereo && reader->numChannels == 2)) || reader->lengthInSamples <= 0
        || !(reader->sampleRate >= 44100 && reader->sampleRate <= 192000))
        throw std::invalid_argument("Expected mono WAV (stereo allowed for isolation) at 44.1 to 192 kHz");

    // The offline analysis retains the full spectrogram in memory.
    return choralim::app::audio_import_detail::decode(*reader, cc::kAnalysisRate, 600.0, stereo);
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
        if (entry.finger > 0)
            note.setProperty("finger", entry.finger);
        if (entry.note.bendSemitones > 0)
            choralim::app::addBendData(note, entry.note.bendSemitones, entry.note.bendTrace);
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
        const auto hints = loadFretHints(options.fretHints);
        auto [samples, side] = readInput(resolve(options.input), options.isolate.isNotEmpty());
       #if JUCE_WINDOWS
        const std::filesystem::path model(options.model.toWideCharPointer());
       #else
        const std::filesystem::path model(options.model.toStdString());
       #endif
        if (options.isolate.isNotEmpty()) {
           #if JUCE_WINDOWS
            const std::filesystem::path isolation(options.isolate.toWideCharPointer());
           #else
            const std::filesystem::path isolation(options.isolate.toStdString());
           #endif
            if (side.empty()) {
                samples = cc::isolateGuitar(samples, isolation);
            } else {
                for (std::size_t i = 0; i < samples.size(); ++i) {
                    const float difference = side[i];
                    side[i] = samples[i] - difference;
                    samples[i] += difference;
                }
                samples = cc::isolateGuitar(samples, side, isolation);
            }
        }
        const auto take = cc::transcribeGuitar(samples, profile, model,
            options.singleString.getIntValue(), hints, options.part == "lead");
        std::cout << serialize(take) << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
