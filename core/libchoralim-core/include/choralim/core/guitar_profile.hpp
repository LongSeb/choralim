// SPDX-License-Identifier: Apache-2.0
//
// Persistent per-guitar, per-string acoustic calibration profile
// (*.choralim-profile.json) and self-contained RFC 8259 JSON codec.
#pragma once

#include "choralim/core/tuning.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace choralim::core {

struct InstrumentInfo {
    std::string name = "Electric Guitar";
    std::string type = "electric_di";
    std::uint8_t stringCount = 6;
    double scaleLengthMm = 635.0; // 25.0" PRS default
    std::string pickupPositionLabel = "Bridge";
    double estimatedPickupRatioXpL0 = 0.14;
    double referenceA4Hz = 440.0;
    std::string tuningPresetId = "e-standard";
};

struct InputEnvironment {
    double sampleRateHz = 48000.0;
    float noiseFloorDbfs = -80.0f;
    double mainsHumHz = 60.0;
    float mainsHumDbfs = -80.0f;
    float inputTrimDb = 0.0f;
};

struct StringCalibrationProfile {
    std::uint8_t stringIndex = 1; // 1 = highest string (e.g. E4), 6/7 = lowest (e.g. E2/B1)
    std::string label = "E4";
    std::uint8_t midiNote = 64;
    /// Requested tuning target (exact Hz, may be non-12-TET). Distinct from the
    /// measured f0Hz. JSON key "target_hz"; profiles written before it existed
    /// default to the 12-TET frequency of midiNote at instrument.referenceA4Hz.
    double targetHz = 329.6275569128699;
    /// Measured Fletcher f0 of the open string (equals targetHz until calibrated).
    double f0Hz = 329.6275569128699;
    std::string constructionInferred = "plain"; // "plain" | "wound"
    double fletcherB0 = 4.0e-5;
    double logB0Std = 0.15;
    double fretScalingGamma = 2.0;
    double spectralTiltDbPerOct = -6.0;
    double spectralCentroidHz = 1000.0;
    double attackHfRatioDb = -10.0;
    double attackRiseMs = 3.5;
    std::vector<double> partialFrequenciesHz;
    std::vector<double> partialAmplitudesRelDb;
    std::vector<double> partialDecayDbPerS;
    double frettedDampingDeltaDbPerS = 2.5;
    bool calibrated = false;
};

struct GuitarProfile {
    std::string schemaVersion = "1.0.0";
    std::string profileId;
    std::string createdUtc;
    InstrumentInfo instrument;
    InputEnvironment inputEnvironment;
    std::vector<StringCalibrationProfile> strings;

    const StringCalibrationProfile* findString(std::uint8_t stringIndex) const noexcept;
    StringCalibrationProfile* findString(std::uint8_t stringIndex) noexcept;

    /// Predicts Fletcher inharmonicity B_pred(s, k) = B_{s,0} * 2^(gamma_s * k / 12).
    double predictFletcherB(std::uint8_t stringIndex, int fret) const noexcept;

    /// Predicts stiff-string partial frequency:
    ///   f_n(s, k) = n * f_0 * 2^(k/12) * sqrt(1 + B_pred(s, k) * n^2).
    double predictPartialHz(std::uint8_t stringIndex, int fret, int partialN) const noexcept;

    /// True iff all strings belonging to the instrument are calibrated.
    bool isFullyCalibrated() const noexcept;
};

/// Formats a MIDI note number using scientific pitch notation (e.g. 40 -> "E2", 64 -> "E4").
std::string midiNoteToLabel(std::uint8_t midiNote);

/// Constructs an uncalibrated default profile matching the given tuning and instrument metadata.
GuitarProfile makeDefaultGuitarProfile(
    const Tuning& tuning,
    std::string instrumentName = "Electric Guitar",
    double scaleLengthMm = 635.0,
    std::string pickupLabel = "Bridge");

/// Structural validation used by guitarProfileFromJson() and
/// CalibrationSession::loadProfile(). Rejects: instrument.stringCount outside
/// [6, 7]; strings.size() != stringCount; stringIndex outside [1, stringCount]
/// or duplicated; midiNote > 127; non-finite or non-positive f0Hz / targetHz /
/// referenceA4Hz / scaleLengthMm; non-finite or negative fletcherB0.
bool validateGuitarProfile(const GuitarProfile& profile, std::string* errorOut = nullptr);

/// Serializes a GuitarProfile to pretty-printed RFC 8259 JSON.
std::string guitarProfileToJson(const GuitarProfile& profile);

/// Parses a GuitarProfile from JSON text. On syntax errors or a profile failing
/// validateGuitarProfile() returns std::nullopt and optionally writes a
/// human-readable diagnostic to errorOut.
std::optional<GuitarProfile> guitarProfileFromJson(
    std::string_view jsonText,
    std::string* errorOut = nullptr);

} // namespace choralim::core
