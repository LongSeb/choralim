// SPDX-License-Identifier: Apache-2.0
//
// Guitar tuning model: 6 / 7-string presets, per-string manual overrides and a
// configurable A4 reference pitch.
//
// String numbering is 1-based and follows guitar convention: String 1 is the
// highest-pitched string (E4 in standard tuning), String 6 / 7 the lowest.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace choralim::core {

struct StringSpec {
    std::uint8_t stringNumber = 1;
    std::uint8_t midiNote = 64;
    double targetHz = 329.6275569128699;
};

struct TuningPreset {
    std::string_view id;
    std::string_view name;
    std::uint8_t stringCount;
    /// midiNotes[0] = String 1 (highest) ... midiNotes[stringCount - 1] = lowest.
    /// Unused slots are 0.
    std::array<std::uint8_t, 7> midiNotes;
};

class Tuning {
public:
    static constexpr double kDefaultReferenceA4Hz = 440.0;
    static constexpr double kMinReferenceA4Hz = 415.0;
    static constexpr double kMaxReferenceA4Hz = 466.0;

    /// E Standard, A4 = 440 Hz.
    Tuning() noexcept;

    /// 12-TET conversion. Invalid references fall back to 440 Hz.
    static double midiToHz(double midiNote, double referenceA4Hz = kDefaultReferenceA4Hz) noexcept;
    /// 12-TET conversion. Returns 0.0 for non-positive / non-finite frequencies.
    static double hzToMidi(double hz, double referenceA4Hz = kDefaultReferenceA4Hz) noexcept;

    static std::span<const TuningPreset> presets() noexcept;

    /// Unknown ids fall back to "e-standard".
    static Tuning fromPreset(std::string_view presetId, double referenceA4Hz = kDefaultReferenceA4Hz);

    std::uint8_t stringCount() const noexcept;

    double referenceA4Hz() const noexcept;
    /// Clamped to [415, 466] Hz; NaN is ignored.
    void setReferenceA4Hz(double hz) noexcept;

    /// 1-based string number; out-of-range strings are ignored and notes are
    /// clamped to the MIDI range [0, 127].
    void setStringMidi(std::uint8_t stringNumber, std::uint8_t midiNote) noexcept;

    /// 1-based string number. Out-of-range strings yield midiNote 0 and
    /// targetHz 0.0.
    StringSpec stringSpec(std::uint8_t stringNumber) const noexcept;

    /// True when any string differs from the originating preset.
    bool isCustom() const noexcept;

    /// The originating preset id (unchanged by per-string edits).
    std::string_view presetId() const noexcept;

private:
    explicit Tuning(std::size_t presetIndex, double referenceA4Hz) noexcept;

    std::size_t presetIndex_ = 0;
    std::array<std::uint8_t, 7> midiNotes_{};
    std::uint8_t stringCount_ = 6;
    double referenceA4Hz_ = kDefaultReferenceA4Hz;
};

} // namespace choralim::core
