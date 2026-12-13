// SPDX-License-Identifier: Apache-2.0
//
// DualPathRouter — the RT-thread split point directly after the ADC.
//
//   dryInput ──► input trim (smoothed) ──► 20 Hz Butterworth HPF (optional)
//                                             │
//                       ┌─────────────────────┴─────────────────────┐
//                       ▼                                           ▼
//          Tap A: lossless Dry DI SPSC ring               Tap B: monitor passthrough
//          (+ per-block metadata ring)                    (to hosted amp-sim chain)
//
// Threading contract
//  * processBlock()                          : audio thread only (wait-free).
//  * popTapASamples() / popTapAMetadata()    : one analysis consumer thread.
//  * set*/get*/clearClipFlag/tapAAvailable…/
//    getTelemetrySnapshot()                  : any thread (atomics).
//  * prepare() / reset()                     : only while audio and the
//                                              consumer are stopped.
#pragma once

#include "choralim/core/audio_block_metadata.hpp"
#include "choralim/core/rt_safety.hpp"
#include "choralim/core/spsc_ring_buffer.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace choralim::core {

struct TelemetrySnapshot {
    float inputPeakLinear = 0.0f;
    float inputRmsLinear = 0.0f;
    float inputPeakDb = -120.0f;
    float inputRmsDb = -120.0f;
    bool clipped = false;
    std::uint64_t totalSamplesProcessed = 0;
    std::uint64_t tapADroppedSamples = 0;
    std::uint64_t tapAMetadataDropped = 0;
};

#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4324) // structure was padded due to alignment specifier (intended)
#endif

/// Optional synchronous observer of conditioned dry samples, independent of
/// analysis ring capacity. The callback must be real-time safe. Neither the
/// context nor the span is retained after the call.
struct TapACapture {
    void* context = nullptr;
    void (*push)(void*, std::span<const float>) noexcept = nullptr;
};

class DualPathRouter {
public:
    static constexpr std::size_t kTapARingCapacity = 65536;
    static constexpr std::size_t kMetadataRingCapacity = 1024;
    /// ~ -0.3 dBFS (DESIGN_SYSTEM.md clip lamp threshold).
    static constexpr float kClipThresholdLinear = 0.96605088f;

    /// Allocates the Tap A rings and prepares for 48 kHz / 512 samples.
    DualPathRouter();

    DualPathRouter(const DualPathRouter&) = delete;
    DualPathRouter& operator=(const DualPathRouter&) = delete;
    DualPathRouter(DualPathRouter&&) = delete;
    DualPathRouter& operator=(DualPathRouter&&) = delete;

    /// Computes filter / smoother coefficients and resets all state.
    /// Invalid sample rates fall back to 48 kHz. Never allocates.
    void prepare(double sampleRate, std::uint32_t maxBlockSize) noexcept;

    /// Clears filter, smoother, rings, counters and telemetry.
    void reset() noexcept;

    /// Input trim in dB, clamped to [-24, +24]. Changes are smoothed (~10 ms).
    void setInputTrimDb(float trimDb) noexcept;
    float getInputTrimDb() const noexcept;

    void setDcFilterEnabled(bool enabled) noexcept;
    bool isDcFilterEnabled() const noexcept;

    void setMonitorPassthroughEnabled(bool enabled) noexcept;
    bool isMonitorPassthroughEnabled() const noexcept;

    void clearClipFlag() noexcept;

    /// Audio-thread entry point. Zero allocations, locks, I/O or exceptions.
    ///
    ///  * dryInput may be nullptr (treated as digital silence).
    ///  * monitorOutLeft / monitorOutRight may each be nullptr, and either may
    ///    alias dryInput exactly (in-place processing). Partial overlaps are
    ///    not supported.
    ///  * With the DC filter disabled and the trim settled at 0 dB, Tap A and
    ///    Tap B are bit-identical to the input.
    void processBlock(const float* dryInput,
                      float* monitorOutLeft,
                      float* monitorOutRight,
                      std::uint32_t numSamples,
                      const AudioBlockMetadata& metadata,
                      const TapACapture* capture = nullptr) noexcept CHORALIM_NONBLOCKING;

    // ---- Analysis-consumer side ---------------------------------------------

    std::size_t popTapASamples(std::span<float> dst) noexcept;
    bool popTapAMetadata(AudioBlockMetadata& out) noexcept;
    std::size_t tapAAvailableSamples() const noexcept;

    /// Peak / RMS describe the most recently processed block of the
    /// conditioned (post-trim, post-HPF) Tap A signal. The clip flag latches
    /// when either the raw input or the conditioned signal reaches
    /// kClipThresholdLinear, until clearClipFlag() or reset().
    TelemetrySnapshot getTelemetrySnapshot() const noexcept;

private:
    static constexpr std::uint32_t kProcessChunkSize = 256;
    static constexpr double kDcFilterCutoffHz = 20.0;
    static constexpr double kTrimSmoothingSeconds = 0.010;
    static constexpr float kMinTrimDb = -24.0f;
    static constexpr float kMaxTrimDb = 24.0f;

    void resetAudioState() noexcept;

    // ---- Rings (heap storage allocated once in the constructor) -------------
    SpscRingBuffer<float, kTapARingCapacity> tapARing_;
    SpscRingBuffer<AudioBlockMetadata, kMetadataRingCapacity> metadataRing_;

    // ---- Audio-thread-owned state (touched elsewhere only when stopped) -----
    double sampleRate_ = 48000.0;
    std::uint32_t maxBlockSize_ = 512;

    // 2nd-order Butterworth high-pass, normalised (a0 == 1), DF-II Transposed.
    double hpfB0_ = 1.0;
    double hpfB1_ = 0.0;
    double hpfB2_ = 0.0;
    double hpfA1_ = 0.0;
    double hpfA2_ = 0.0;
    double hpfZ1_ = 0.0;
    double hpfZ2_ = 0.0;
    bool hpfWasEnabled_ = true;

    float trimSmoothingCoeff_ = 1.0f;
    float currentGain_ = 1.0f;

    // ---- Control parameters (written by UI/message thread) ------------------
    alignas(kCacheLineSize) std::atomic<float> trimDb_{0.0f};
    std::atomic<float> targetGain_{1.0f};
    std::atomic<bool> dcFilterEnabled_{true};
    std::atomic<bool> monitorPassthroughEnabled_{true};

    // ---- Telemetry (written by audio thread, read by anyone) ----------------
    alignas(kCacheLineSize) std::atomic<float> peakLinear_{0.0f};
    std::atomic<float> meanSquare_{0.0f};
    std::atomic<bool> clipped_{false};
    std::atomic<std::uint64_t> totalSamplesProcessed_{0};
    std::atomic<std::uint64_t> tapADroppedSamples_{0};
    std::atomic<std::uint64_t> tapAMetadataDropped_{0};
};

#if defined(_MSC_VER)
#  pragma warning(pop)
#endif

} // namespace choralim::core
