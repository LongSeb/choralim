// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <choralim/core/score_pdf.hpp>

#include <cstdint>
#include <optional>
#include <vector>

namespace choralim::app {

// Immutable snapshot for a background file write. Exactly one payload is set.
struct TakeExport {
    std::vector<float> audio;
    double sampleRate = 0;
    std::vector<std::uint8_t> midi;
    std::optional<core::PrintedScore> score{};

    juce::Result write(const juce::File& target) const
    {
        if ((!audio.empty() + !midi.empty() + score.has_value()) != 1 || target.isDirectory())
            return juce::Result::fail("Choose a file and a take to export.");
        juce::TemporaryFile temporary(target);
        auto stream = temporary.getFile().createOutputStream();
        if (!stream || !stream->openedOk())
            return juce::Result::fail("Could not write to the selected folder.");
        auto* file = stream.get();
        if (!midi.empty() || score) {
            const auto pdf = score ? score->pdf() : std::vector<std::uint8_t>{};
            const auto& bytes = score ? pdf : midi;
            if (!stream->write(bytes.data(), bytes.size()))
                return juce::Result::fail("Could not write the exported file.");
            stream->flush();
            if (stream->getStatus().failed())
                return stream->getStatus();
            stream.reset();
        } else {
            using Options = juce::AudioFormatWriterOptions;
            std::unique_ptr<juce::OutputStream> output = std::move(stream);
            auto writer = juce::WavAudioFormat{}.createWriterFor(output, Options{}
                .withSampleRate(sampleRate).withNumChannels(1).withBitsPerSample(32)
                .withSampleFormat(Options::SampleFormat::floatingPoint));
            const float* samples = audio.data();
            if (!writer || !writer->writeFromFloatArrays(&samples, 1, static_cast<int>(audio.size()))
                || !writer->flush())
                return juce::Result::fail("Could not write the recorded audio.");
            file->flush();
            if (file->getStatus().failed())
                return file->getStatus();
        }
        if (!temporary.overwriteTargetFileWithTemporary())
            return juce::Result::fail("Could not replace the selected file.");
        return juce::Result::ok();
    }
};

} // namespace choralim::app
