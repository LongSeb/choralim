// SPDX-License-Identifier: Apache-2.0
//
// Thread-safe guided per-string calibration state machine coordinating live
// tuning, noise-floor profiling, pluck onset detection, multi-take aggregation,
// optional 12th-fret verification, and GuitarProfile assembly.
//
// Threading contract:
//  * NEVER call any method of CalibrationSession from the real-time audio
//    thread. processSamples() runs on the DSP/analysis worker thread; control
//    methods and getSnapshot() may be called from the UI/message thread.
#pragma once

#include "choralim/core/calibration_analyzer.hpp"
#include "choralim/core/guitar_profile.hpp"
#include "choralim/core/pitch_tracker.hpp"
#include "choralim/core/tuning.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace choralim::core {

enum class CalibrationPhase {
    Idle,
    NoiseFloor,
    OpenPluck,
    Fret12Pluck,
    Completed
};

struct CalibrationConfig {
    Tuning tuning;
    std::string instrumentName = "Electric Guitar";
    double scaleLengthMm = 635.0;
    std::string pickupLabel = "Bridge";
    int plucksPerString = 2; // clamped to [1, 3]
    bool includeFret12Pass = false;
};

struct CalibrationSnapshot {
    CalibrationPhase phase = CalibrationPhase::Idle;
    bool active = false;
    double noiseFloorProgress = 0.0;
    double captureProgress = 0.0;
    std::uint8_t activeStringNumber = 6;
    int plucksCompletedForString = 0;
    int plucksRequiredForString = 2;
    std::string statusMessage;
    std::string lastRejectionReason;
    PitchEstimate liveTuner;
    std::vector<PartialMeasurement> lastPartials;
    GuitarProfile profile;
};

class CalibrationSession {
public:
    CalibrationSession();

    CalibrationSession(const CalibrationSession&) = delete;
    CalibrationSession& operator=(const CalibrationSession&) = delete;
    CalibrationSession(CalibrationSession&&) = delete;
    CalibrationSession& operator=(CalibrationSession&&) = delete;

    void configure(const CalibrationConfig& config);
    void startSession();
    void cancelSession();
    void skipNoiseFloor();
    void selectString(std::uint8_t stringNumber);
    void retryActiveString();

    /// Validates (validateGuitarProfile) and installs a saved profile, rebuilding
    /// the tuning from its per-string MIDI notes and exact target Hz. Returns
    /// false and leaves the session untouched when the profile is invalid
    /// (bad string count / indices, duplicate strings, non-positive Hz, ...).
    bool loadProfile(const GuitarProfile& profile, std::string* errorOut = nullptr);
    void setSampleRate(double sampleRate);

    /// Feeds mono Dry DI audio from the analysis worker thread.
    /// Continuously updates liveTuner even while Idle.
    void processSamples(std::span<const float> monoSamples, double sampleRate);

    CalibrationSnapshot getSnapshot() const;

private:
    enum class CaptureState {
        Armed,
        Capturing,
        WaitingForRearm
    };

    // Live tuner ring. The analysed frame is the smallest power of two (>= 2048)
    // that (a) lets YIN reach half the active target and (b) resolves the
    // target by >= PitchTracker::kMinRefineSeparationBins FFT bins; untargeted
    // frames reach PitchTracker::kMinFrequencyHz. Examples @ 48 kHz: E4..A2 ->
    // 2048 (43 ms), E2/B1/A1 -> 4096 (85 ms); @ 96 kHz A1 -> 8192; @ 192 kHz
    // A1 -> 16384. Capped at kTunerWindowSize: above 192 kHz the lowest
    // trackable tuner pitch rises (384 kHz -> 31.3 Hz) and E2/B1/A1 report
    // the YIN estimate without spectral refinement.
    static constexpr std::size_t kTunerWindowSize = 16384;
    static constexpr std::size_t kAnalysisHopSize = 256;
    static constexpr std::size_t kPreRollMaxSize = 512;
    static constexpr std::size_t kMaxFluxHistoryBlocks = 64;

    void applySampleRateLocked(double sampleRate);
    void resetCaptureStateLocked(CaptureState nextState);
    void updateStatusMessageLocked();
    double currentTargetF0Locked() const noexcept;
    std::size_t tunerFrameSizeLocked(double targetF0Hz) const noexcept;
    std::uint8_t nextPendingStringLocked(bool fret12Pass) const noexcept;
    std::uint8_t firstPendingFret12StringLocked() const noexcept;
    void pushFluxHistoryLocked(double blockRmsDb) noexcept;
    double fluxReferenceDbLocked() const noexcept;
    void seedFluxHistoryFromCaptureLocked();
    void pushTunerSamplesLocked(std::span<const float> chunk);
    void handlePluckSampleBlockLocked(std::span<const float> block);
    void finalizeCapturedPluckLocked();
    void commitOpenTakesLocked();
    void commitFret12TakesLocked();
    void advanceAfterStringCompleteLocked();
    void updateInstrumentPickupRatioLocked();

    mutable std::mutex mutex_;

    CalibrationConfig config_;
    GuitarProfile profile_;
    PitchTracker pitchTracker_;

    double sampleRate_ = 48000.0;
    CalibrationPhase phase_ = CalibrationPhase::Idle;
    bool active_ = false;
    double noiseFloorProgress_ = 0.0;
    double captureProgress_ = 0.0;
    std::uint8_t activeStringNumber_ = 6;
    std::string statusMessage_;
    std::string lastRejectionReason_;
    PitchEstimate liveTuner_;
    std::vector<PartialMeasurement> lastPartials_;

    // Rolling tuner ring updated every 256 samples.
    std::vector<float> tunerRing_;
    std::vector<float> tunerWork_;
    std::size_t tunerWritePos_ = 0;
    std::size_t tunerFilled_ = 0;
    std::size_t tunerHopCounter_ = 0;

    // Noise floor capture buffer (2.0 s).
    std::vector<float> noiseBuffer_;

    // Pluck onset detector & 0.75 s ring capture buffer.
    CaptureState captureState_ = CaptureState::Armed;
    std::array<float, kAnalysisHopSize> onsetAccum_{};
    std::size_t onsetAccumCount_ = 0;
    std::array<float, kPreRollMaxSize> preRollRing_{};
    std::size_t preRollWritePos_ = 0;
    std::size_t preRollFilled_ = 0;
    // Re-pluck flux detection compares each 256-sample block against the
    // peak-hold of the preceding >= 45 ms (>= 2 periods of A1 = 55 Hz). A
    // block shorter than one string period has strongly phase-dependent RMS,
    // so block-to-block deltas alone false-trigger in low-string tails.
    std::array<double, kMaxFluxHistoryBlocks> fluxHistoryDb_{};
    std::size_t fluxHistoryPos_ = 0;
    std::size_t fluxHistoryCount_ = 0;
    std::size_t fluxHoldBlocks_ = 9;
    int quietRearmBlocks_ = 0;
    int refractoryBlocks_ = 0;
    std::vector<float> pluckBuffer_;

    // Multi-take accumulators for the active string.
    std::vector<PluckAnalysisResult> acceptedOpenTakes_;
    std::vector<PluckAnalysisResult> acceptedFret12Takes_;

    // Per-session pass bookkeeping (indexed 1..7).
    std::array<bool, 8> openDoneThisSession_{};
    std::array<bool, 8> fret12Done_{};

    // Per-string estimated pickup ratios (indexed 1..7) for median aggregation.
    std::array<double, 8> stringPickupRatios_{};
    std::array<bool, 8> hasStringPickupRatio_{};
};

} // namespace choralim::core
