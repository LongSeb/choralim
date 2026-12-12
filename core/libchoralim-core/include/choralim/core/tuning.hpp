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

    /// Lowest / highest exact per-string target accepted by setStringHz().
    static constexpr double kMinStringHz = 20.0;
    static constexpr double kMaxStringHz = 1400.0;

    /// 1-based string number; out-of-range strings are ignored and notes are
    /// clamped to the MIDI range [0, 127]. Clears any exact-Hz override on
    /// that string (target returns to 12-TET at the current A4 reference).
    void setStringMidi(std::uint8_t stringNumber, std::uint8_t midiNote) noexcept;

    /// Sets an exact per-string target frequency (e.g. 333.0 Hz, or a
    /// non-12-TET / sweetened tuning). The string's midiNote becomes the nearest
    /// 12-TET note at the current A4 reference (used for labels only); the exact
    /// Hz is what stringSpec().targetHz reports. Returns false (and changes
    /// nothing) for out-of-range strings or non-finite / out-of-range Hz
    /// (valid range [kMinStringHz, kMaxStringHz]).
    bool setStringHz(std::uint8_t stringNumber, double targetHz) noexcept;

    /// True when the string carries an exact-Hz override from setStringHz().
    bool hasStringHzOverride(std::uint8_t stringNumber) const noexcept;

    /// 1-based string number. Out-of-range strings yield midiNote 0 and
    /// targetHz 0.0. targetHz is the exact-Hz override when present, otherwise
    /// the 12-TET frequency of midiNote at referenceA4Hz().
    StringSpec stringSpec(std::uint8_t stringNumber) const noexcept;

    /// True when any string differs from the originating preset (MIDI note or
    /// exact-Hz override).
    bool isCustom() const noexcept;

    /// The originating preset id (unchanged by per-string edits).
    std::string_view presetId() const noexcept;

private:
    explicit Tuning(std::size_t presetIndex, double referenceA4Hz) noexcept;

    std::size_t presetIndex_ = 0;
    std::array<std::uint8_t, 7> midiNotes_{};
    /// Exact per-string Hz overrides; 0.0 = none (12-TET from midiNotes_).
    std::array<double, 7> hzOverrides_{};
    std::uint8_t stringCount_ = 6;
    double referenceA4Hz_ = kDefaultReferenceA4Hz;
};

} // namespace choralim::core
