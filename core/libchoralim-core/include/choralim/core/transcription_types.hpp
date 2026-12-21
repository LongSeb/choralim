// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace choralim::core {

inline constexpr int kAnalysisRate = 48000;
inline constexpr int kAnalysisHop = 256;
inline constexpr int kVqtBins = 288;
inline constexpr int kContourBins = 216;
inline constexpr int kFretSlots = 7 * 25;

struct SpectralPeak {
    double hz = 0;
    double magnitude = 0; // linear amplitude
};

struct FeatureFrame {
    std::int64_t sample = 0; // centre in the 48 kHz analysis timeline
    std::array<float, kVqtBins> raw{}, harmonic{}, percussive{}; // log1p magnitudes
    std::vector<SpectralPeak> peaks;
};

// Probabilities in [0,1]. Fret slots are indexed by (string - 1) * 25 + fret.
struct ModelFrame {
    std::array<float, kContourBins> contour{}; // MIDI 28 + index/3
    std::array<float, kFretSlots> onset{}, frame{}, offset{};
    float velocity = 0;
    std::array<float, 6> articulation{};
};

/// Fractional estimate of the playable fret under one fingertip. Zero confidence
/// means absent. A string estimate is optional (1 = highest, 0 = unknown).
struct FretContact {
    double fret = 0;
    double confidence = 0;
    double stringNumber = 0;
    double stringConfidence = 0;
};

using FretContacts = std::array<FretContact, 4>; // index, middle, ring, little

struct NoteObservation {
    double onsetSec = 0;
    double offsetSec = 0;
    double pitchHz = 0;
    double velocity = 0;
    std::optional<double> fletcherB;
    int cleanPartials = 0;
    double snrDb = 0;
    std::optional<double> spectralTiltDbPerOct, attackHfRatioDb, decayDbPerS;
    std::optional<std::array<float, kFretSlots>> fretPrior;
    bool legato = false;
    // Local hand estimate at this attack, independent of neural slot probabilities.
    struct FretRegion {
        double centre = 0;
        double confidence = 0;
        FretContacts contacts{};
    } hand;
};

struct Fingering {
    int stringNumber = 0; // 1 = highest string
    int fret = 0;
    double confidence = 0;
};

struct TranscribedNote {
    NoteObservation note;
    Fingering position;
    std::vector<Fingering> alternatives;
};

} // namespace choralim::core
