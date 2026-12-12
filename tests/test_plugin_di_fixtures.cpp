// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// Opt-in: external dry-DI guitar WAVs (PRS, Strat, 7-string, ...) -> juce::WavAudioFormat ->
// choralim::core::CalibrationAnalyzer. Recordings never live in Git.
//
// Convention
//   CHORALIM_DI_FIXTURE_DIR = flat directory outside the repo. Unset/empty -> SKIPPED.
//   Files: <guitar>_<tuning>_s<N>.wav, all lowercase (e.g. prs_e-standard_s6.wav,
//          strat_e-standard_s1.wav, seven_b-standard-7_s7.wav)
//     <guitar> [a-z0-9]+, <tuning> a Choralim preset ID, <N> 1 = highest string.
//   Audio: mono WAV, 44.1-192 kHz, raw dry DI (no processing), tuned at A4 = 440 Hz
//          within +/-45 cents; the first 0.20 s is noise only, ONE open-string pluck
//          starts between 0.20 s and 0.45 s and rings >= 0.75 s; peak < -0.5 dBFS.
//   Set but unusable (missing dir, no fixtures, any .wav not matching the name) -> FAIL.

#include <choralim/core/calibration_analyzer.hpp>
#include <choralim/core/tuning.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <regex>
#include <span>
#include <string>

namespace cc = choralim::core;

namespace
{
bool isKnownPreset(const std::string& id)
{
    const auto presets = cc::Tuning::presets();
    return std::any_of(presets.begin(), presets.end(), [&](const cc::TuningPreset& p) { return p.id == id; });
}
} // namespace

TEST_CASE("External dry DI WAV fixtures calibrate through CalibrationAnalyzer (opt-in)",
          "[plugin][di-fixtures][external]")
{
    const auto dirPath = juce::SystemStats::getEnvironmentVariable("CHORALIM_DI_FIXTURE_DIR", {}).trim();
    if (dirPath.isEmpty())
        SKIP("CHORALIM_DI_FIXTURE_DIR not set; see tests/test_plugin_di_fixtures.cpp for the convention");

    const juce::File dir(dirPath);
    REQUIRE(dir.isDirectory());

    const std::regex pattern(R"(^([a-z0-9]+)_([a-z0-9-]+)_s([1-7])\.wav$)");
    juce::WavAudioFormat wav;
    int analysed = 0;

    for (const auto& file : dir.findChildFiles(juce::File::findFiles, false, "*"))
    {
        if (!file.getFileExtension().equalsIgnoreCase(".wav"))
            continue;

        const std::string name = file.getFileName().toStdString();
        INFO(name);
        std::smatch m;
        REQUIRE(std::regex_match(name, m, pattern)); // misnamed fixtures fail, never vanish
        const std::string tuning = m[2].str();
        const int stringNumber = std::stoi(m[3].str());
        REQUIRE(isKnownPreset(tuning)); // Tuning::fromPreset would silently fall back to e-standard

        const auto preset = cc::Tuning::fromPreset(tuning);
        REQUIRE(stringNumber <= static_cast<int>(preset.stringCount()));
        const double targetHz = preset.stringSpec(static_cast<std::uint8_t>(stringNumber)).targetHz;

        std::unique_ptr<juce::AudioFormatReader> reader(
            wav.createReaderFor(new juce::FileInputStream(file), true));
        REQUIRE(reader != nullptr);
        REQUIRE(reader->numChannels == 1);
        const double sr = reader->sampleRate;
        REQUIRE((sr >= 44100.0 && sr <= 192000.0));

        const auto numSamples = static_cast<int>(std::min<juce::int64>(reader->lengthInSamples,
                                                                       static_cast<juce::int64>(3.0 * sr)));
        REQUIRE(numSamples >= static_cast<int>(1.25 * sr)); // 0.5 s pluck window + 0.75 s ring
        juce::AudioBuffer<float> buffer(1, numSamples);
        REQUIRE(reader->read(&buffer, 0, numSamples, 0, true, false));
        const std::span<const float> audio(buffer.getReadPointer(0), static_cast<std::size_t>(numSamples));

        const auto noise = cc::CalibrationAnalyzer::analyzeNoiseFloor(
            audio.first(static_cast<std::size_t>(0.20 * sr)), sr);
        const auto pluck = cc::CalibrationAnalyzer::analyzePluck(audio, sr, targetHz, noise.noiseFloorDbfs);

        INFO("noise " << noise.noiseFloorDbfs << " dBFS | target " << targetHz << " Hz -> f0 " << pluck.f0Hz
                      << " Hz (" << pluck.centsFromTarget << " c) | B " << pluck.fletcherB << " | "
                      << pluck.constructionInferred << " | partials " << pluck.partials.size()
                      << " | rejection \"" << pluck.rejectionReason << "\"");
        CHECK(noise.noiseFloorDbfs < -45.0f);
        REQUIRE(pluck.valid);
        CHECK(std::abs(pluck.centsFromTarget) <= 45.0);
        CHECK(pluck.fletcherB > 5.0e-6); // plausible steel-string range (plain E4 ~3e-5,
        CHECK(pluck.fletcherB < 2.0e-3); // wound E2 ~8e-5, plain G3 ~3e-4)
        CHECK(pluck.partials.size() >= 4);
        ++analysed;
    }

    REQUIRE(analysed > 0); // a set-but-empty directory must not pass
}
