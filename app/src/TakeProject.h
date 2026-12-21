// SPDX-License-Identifier: GPL-3.0-or-later
//
// TakeProject — compact, portable, versioned `.choralim` project codec.
// TakeSet     — portable, versioned `.choralimset` multi-take bundle codec.
//
// Stores rendered mono dry audio, optional stereo playback, active edited notes (tombstones stripped on
// write), guitar calibration profile, single-string mode, meter/tempo, and
// optional multi-take names/playheads in bounded, checksummed binary containers
// saved atomically via juce::TemporaryFile.
#pragma once

#include <choralim/core/guitar_profile.hpp>
#include <choralim/core/tab_document.hpp>
#include <choralim/core/take_limits.hpp>
#include <juce_core/juce_core.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace choralim::app {

struct TakeProject {
    static constexpr const char* kFileExtension = ".choralim";
    static constexpr std::uint32_t kFormatVersion = 1;
    static constexpr double kMaxDurationSeconds = core::kDefaultTakeSeconds;
    static constexpr double kMinSampleRate = 8000.0;
    static constexpr double kMaxSampleRate = 384000.0;

    std::vector<float> samples;
    double sampleRate = 0.0;
    core::GuitarProfile profile;
    int singleString = 0;
    int bpm = 120;
    int beatsPerBar = 4;
    std::vector<core::TabNote> notes;
    // Bookmarks belong to the bar grid. Temporarily shortening a take must not
    // destroy a section that will be visible again after undo.
    using Sections = std::map<int, juce::String>;
    static constexpr std::size_t kMaxSections = 64;
    Sections sections;
    // Optional planar stereo after the mono DI, same sample count and clock.
    std::array<std::vector<float>, 2> wet;
    [[nodiscard]] std::size_t audioSampleCount() const noexcept
    {
        return samples.size() + wet[0].size() + wet[1].size();
    }
    static void validateSection(int bar, const juce::String& name);

    juce::Result write(const juce::File& target) const;
    static TakeProject read(const juce::File& file);
};

struct TakeSet {
    static constexpr const char* kFileExtension = ".choralimset";
    static constexpr std::uint32_t kFormatVersion = 1;
    static constexpr std::size_t kMinTakes = 1;
    static constexpr std::size_t kMaxTakes = 6;
    static constexpr std::uint64_t kMaxTotalAudioBytes = 512ull * 1024ull * 1024ull;

    struct Entry {
        TakeProject project;
        juce::String name;
        double positionSeconds = 0.0;
    };

    std::vector<Entry> takes;
    std::size_t activeIndex = 0;

    juce::Result write(const juce::File& target) const;
    static TakeSet read(const juce::File& file);
};

} // namespace choralim::app
