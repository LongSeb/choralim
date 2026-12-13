// SPDX-License-Identifier: Apache-2.0
//
// Monophonic pitch tracker covering the full per-string target range accepted
// by Tuning::setStringHz() ([20.0 Hz, 1400.0 Hz]; 6- and 7-string guitar):
//   1. Newest-anchored YIN (CMND + parabolic interpolation + octave-down guard)
//      for fast onset pickup and a robust, octave-safe period on DI and
//      acoustic microphone signals.
//   2. Phase-reassigned Blackman-Harris refinement on the fundamental partial
//      (automatically focusing on the newest half-frame during fresh onsets
//      when resolved, so live tuning locks quickly without attack-edge bias).
//
// Stage 2 matters for stiff strings: YIN's period minimum weights partial n by
// ~n^2 * A_n^2, so the Fletcher-stretched upper partials of a plain G3/B3
// string pull a raw YIN estimate sharp by 5-12 cents. The reassigned spectral
// peak of partial 1 is unbiased (exact for damped sinusoids) whenever the
// frame resolves it from partial 2 (f0 >= kMinRefineSeparationBins FFT bins).
//
// Frame-length bounds (n = frame samples, fs = sample rate):
//   * Lowest detectable f0 = fs / (0.75 * n - 2)     (YIN needs >= n/4 overlap)
//     e.g. 2048 @ 48 kHz -> 31.3 Hz, 4096 @ 48 kHz -> 15.6 Hz (range-capped
//     at 20 Hz), 2048 @ 96 kHz -> 62.6 Hz, 8192 @ 96 kHz -> 15.6 Hz.
//   * Unbiased refinement needs f0 >= 4.5 * fs / nextPow2(n); below that the
//     YIN estimate is reported (e.g. E2/B1/A1 in 2048 @ 48 kHz frames).
//   Use minFrameSizeFor() to size frames for a given lowest target.
#pragma once

#include "choralim/core/fft.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <span>
#include <vector>

namespace choralim::core {

struct PitchEstimate {
    double frequencyHz = 0.0;
    double midiNote = 0.0;
    double centsOffset = 0.0;
    float clarity = 0.0f;
    float rmsDb = -120.0f;
    bool valid = false;
};

class PitchTracker {
public:
    /// Matches Tuning::kMinStringHz / kMaxStringHz (static_assert in the .cpp).
    static constexpr double kMinFrequencyHz = 20.0;
    static constexpr double kMaxFrequencyHz = 1400.0;
    static constexpr float kSilenceThresholdDb = -58.0f;
    static constexpr float kMinClarity = 0.72f;
    static constexpr double kMinRefineSeparationBins = 4.5;

    explicit PitchTracker(double sampleRate = 48000.0, double referenceA4Hz = 440.0);

    void prepare(double sampleRate, double referenceA4Hz = 440.0);
    void setReferenceA4Hz(double referenceA4Hz) noexcept;

    /// Smallest power-of-two frame (>= 2048) whose YIN lag range reaches
    /// lowestF0Hz (clamped to [kMinFrequencyHz, kMaxFrequencyHz]) at sampleRate.
    static std::size_t minFrameSizeFor(double lowestF0Hz, double sampleRate) noexcept;

    /// Estimates fundamental frequency using YIN cumulative mean normalized
    /// difference (CMND) over [kMinFrequencyHz, kMaxFrequencyHz] (bounded by
    /// the frame length, see header comment) with parabolic lag refinement,
    /// then refines it on the fundamental partial with a phase-reassigned
    /// Blackman-Harris spectrum when the frame resolves it.
    /// clarity is always the YIN periodicity (1 - CMND) at the chosen lag.
    ///
    /// If targetF0Hz > 0.0, centsOffset is computed relative to targetF0Hz;
    /// otherwise relative to the nearest 12-TET semitone.
    ///
    /// Power-of-two frames of 2048..16384 samples reuse precomputed FFT plans
    /// and windows; other sizes build temporary plans. Not for the RT thread.
    PitchEstimate analyzeFrame(std::span<const float> monoFrame, double targetF0Hz = 0.0) const;

private:
    struct FramePlan {
        explicit FramePlan(std::size_t size);
        Radix2Fft fft;
        std::vector<double> window;
        std::vector<double> derivativeWindow;
    };

    static constexpr std::size_t kMinCachedLog2 = 11; // 2048
    static constexpr std::size_t kMaxCachedLog2 = 14; // 16384

    const FramePlan* cachedPlan(std::size_t size) const noexcept;
    void buildPlansForSampleRate();
    double refineFundamentalHz(std::span<const double> x, double coarseHz) const;

    double sampleRate_ = 48000.0;
    double referenceA4Hz_ = 440.0;
    std::array<std::shared_ptr<const FramePlan>, kMaxCachedLog2 - kMinCachedLog2 + 1> plans_{};
};

} // namespace choralim::core
