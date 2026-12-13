// SPDX-License-Identifier: GPL-3.0-or-later
//
// AsyncAudioBridge — lock-free SPSC bounded adaptive asynchronous resampler for split audio
// devices with independent hardware clocks.
//
// Signal flow:
//   Input device RT thread (Clock A — DI interface, untouched Tap A dry clock)
//     ──► AudioEngine callback writes Tap B monitor/insert/playback into scratch
//     ──► AsyncAudioBridge::pushInputBlock()   [wait-free, zero alloc, zero locks]
//           │
//           │  Power-of-two planar SPSC ring + atomic producer timestamp
//           ▼
//   Output device RT thread (Clock B — built-in speakers / separate DAC)
//     ──► AsyncAudioBridge::pullOutputBlock()  [wait-free, zero alloc, zero locks]
//           ├─► Sawtooth-cancelled continuous fill measurement
//           ├─► 2nd-order critically damped PI/PLL drift controller (bounded ±5000 ppm)
//           ├─► 16-tap Kaiser-windowed sinc polyphase fractional resampler (512 phases)
//           └─► Click-free raised-cosine fade-in / fade-out on startup, underrun, overflow,
//               or clock discontinuity.
#pragma once

#include "AudioRoutingPolicy.h"

#include <choralim/core/rt_safety.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__APPLE__)
#  include <mach/mach_time.h>
#endif

namespace choralim::app {

/// Monotonic wall-clock timestamp in nanoseconds. On macOS, uses mach_absolute_time() with a
/// cached timebase factor (user-space hardware counter read, lock-free, syscall-free, RT-safe).
class MonotonicClock {
public:
    MonotonicClock() noexcept
    {
#if defined(__APPLE__)
        mach_timebase_info_data_t info {};
        if (mach_timebase_info(&info) == KERN_SUCCESS && info.denom != 0)
            nsPerTick_ = static_cast<double>(info.numer) / static_cast<double>(info.denom);
#endif
    }

    [[nodiscard]] std::int64_t nowNs() const noexcept
    {
#if defined(__APPLE__)
        const std::uint64_t ticks = mach_absolute_time();
        return static_cast<std::int64_t>(static_cast<double>(ticks) * nsPerTick_);
#else
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
#endif
    }

private:
#if defined(__APPLE__)
    double nsPerTick_ = 1.0;
#endif
};

#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4324) // Deliberate cache-line padding between the two clocks.
#endif
class AsyncAudioBridge {
public:
    static constexpr int kMaxChannels = 16;
    static constexpr int kInterpTaps = 16;
    static constexpr int kInterpBack = 7;   // reads [idx - 7 .. idx + 8]
    static constexpr int kInterpAhead = 8;
    static constexpr int kNumPhases = 512;
    static constexpr double kKaiserBeta = 8.0;
    /// Maximum continuous clock skew tracked by the adaptive loop (±5000 ppm = ±0.5%).
    static constexpr double kMaxSkew = 0.005;
    static constexpr double kAcqBandwidthHz = 0.75;
    static constexpr double kTrackBandwidthHz = 0.04;
    static constexpr double kAcqHoldSec = 2.0;
    static constexpr double kAcqRampSec = 2.0;
    static constexpr double kDllAcqBandwidthHz = 1.5;
    static constexpr double kDllTrackBandwidthHz = 0.15;
    static constexpr double kDampingRatio = 1.0; // critically damped
    static constexpr int kDefaultFadeSamples = 64;

    struct Stats {
        double currentRatio = 1.0;
        double nominalRatio = 1.0;
        double estimatedFillFrames = 0.0;
        double targetContinuousFillFrames = 0.0;
        int targetBridgeLatencySamples = 0;
        std::uint64_t underruns = 0;
        std::uint64_t overflows = 0;
        std::uint64_t resyncs = 0;
        bool running = false;
    };

    AsyncAudioBridge() = default;

    AsyncAudioBridge(const AsyncAudioBridge&) = delete;
    AsyncAudioBridge& operator=(const AsyncAudioBridge&) = delete;

    /// Message thread only (must be called while both RT callbacks are stopped).
    /// Allocates all ring storage and builds the polyphase sinc table once.
    void prepare(double inputSampleRate,
                 double outputSampleRate,
                 int inputBlockSize,
                 int outputBlockSize,
                 int numChannels)
    {
        inputSampleRate_ = (inputSampleRate > 0.0 && std::isfinite(inputSampleRate)) ? inputSampleRate : 48000.0;
        outputSampleRate_ = (outputSampleRate > 0.0 && std::isfinite(outputSampleRate)) ? outputSampleRate : inputSampleRate_;
        inputBlockSize_ = std::max(1, inputBlockSize);
        outputBlockSize_ = std::max(1, outputBlockSize);
        numChannels_ = std::clamp(numChannels, 1, kMaxChannels);

        nominalRatio_ = inputSampleRate_ / outputSampleRate_;
        inputBlockDurationSec_ = static_cast<double>(inputBlockSize_) / inputSampleRate_;

        targetBridgeLatencySamples_ = computeSplitBridgeTargetLatencySamples(
            inputSampleRate_, outputSampleRate_, outputBlockSize_, kInterpAhead);
        targetContinuousFill_ = static_cast<double>(inputBlockSize_ + targetBridgeLatencySamples_);

        const int maxBlock = std::max(inputBlockSize_, outputBlockSize_);
        maxBlockSize_ = maxBlock;
        const std::size_t minCap = static_cast<std::size_t>(
            std::max<int>(4096, std::max(16 * maxBlock, 4 * static_cast<int>(std::ceil(targetContinuousFill_)))));
        capacity_ = nextPowerOfTwo(minCap);
        mask_ = capacity_ - 1;

        ringStorage_.assign(static_cast<std::size_t>(numChannels_) * capacity_, 0.0f);
        for (int ch = 0; ch < kMaxChannels; ++ch) {
            ringPtrs_[static_cast<std::size_t>(ch)] = (ch < numChannels_)
                ? (ringStorage_.data() + static_cast<std::size_t>(ch) * capacity_)
                : nullptr;
        }

        const double cutoff = 0.45 / std::max(1.0, nominalRatio_);
        buildSincTable(cutoff);

        inputDll_.configure(inputSampleRate_, inputBlockSize_, kDllAcqBandwidthHz, kDllTrackBandwidthHz);
        outputDll_.configure(outputSampleRate_, outputBlockSize_, kDllAcqBandwidthHz, kDllTrackBandwidthHz);

        prepared_ = true;
        reset();
    }

    /// Message thread only (call while both RT threads are stopped).
    void reset() noexcept
    {
        if (!ringStorage_.empty())
            std::fill(ringStorage_.begin(), ringStorage_.end(), 0.0f);

        writePos_.store(0, std::memory_order_relaxed);
        readPos_.store(0, std::memory_order_relaxed);
        stampSeq_.store(0, std::memory_order_relaxed);
        stampTimeNs_.store(0, std::memory_order_relaxed);
        discardThrough_.store(0, std::memory_order_relaxed);
        freshStart_ = 0;
        discontinuityCount_.store(0, std::memory_order_relaxed);

        inputDll_.reset();
        outputDll_.reset();

        state_ = State::Priming;
        readInt_ = 0;
        readFrac_ = 0.0;
        integrator_ = 0.0;
        filteredError_ = 0.0;
        prevRatio_ = nominalRatio_;
        lockElapsedSec_ = 0.0;
        seenDiscontinuity_ = 0;
        fadeSamplesRemaining_ = 0;
        fadeLength_ = kDefaultFadeSamples;
        lastOutputSample_.fill(0.0f);

        currentRatioStat_.store(nominalRatio_, std::memory_order_relaxed);
        estimatedFillStat_.store(0.0, std::memory_order_relaxed);
        underruns_.store(0, std::memory_order_relaxed);
        overflows_.store(0, std::memory_order_relaxed);
        resyncs_.store(0, std::memory_order_relaxed);
        runningStat_.store(false, std::memory_order_relaxed);
    }

    /// Input RT thread only. Wait-free, zero heap allocations, zero locks, zero I/O.
    void pushInputBlock(const float* const* channels,
                        int numChannels,
                        int numFrames,
                        std::int64_t timestampNs,
                        bool discontinuity = false) noexcept
    {
        if (!prepared_ || numFrames <= 0)
            return;

        if (discontinuity)
            discontinuityCount_.fetch_add(1, std::memory_order_release);

        const std::uint64_t w = writePos_.load(std::memory_order_relaxed);
        const std::size_t startIdx = static_cast<std::size_t>(w) & mask_;
        const std::size_t frames = static_cast<std::size_t>(numFrames);
        // The speaker thread can be suspended mid-interpolation. Keep its unread samples
        // and left-hand sinc history intact until it explicitly releases them.
        const auto r = readPos_.load(std::memory_order_acquire);
        if (w - r + frames + kInterpBack > capacity_) {
            discardThrough_.store(w, std::memory_order_release);
            inputDll_.reset();
            return;
        }
        const std::size_t firstPart = std::min(frames, capacity_ - startIdx);
        const std::size_t secondPart = frames - firstPart;

        for (int ch = 0; ch < numChannels_; ++ch) {
            float* dst = ringPtrs_[static_cast<std::size_t>(ch)];
            const float* src = (channels != nullptr && ch < numChannels) ? channels[ch] : nullptr;
            if (src != nullptr) {
                const float* s = src;
                std::memcpy(dst + startIdx, s, firstPart * sizeof(float));
                if (secondPart > 0)
                    std::memcpy(dst, s + firstPart, secondPart * sizeof(float));
            } else {
                std::memset(dst + startIdx, 0, firstPart * sizeof(float));
                if (secondPart > 0)
                    std::memset(dst, 0, secondPart * sizeof(float));
            }
        }

        const std::uint64_t newW = w + frames;
        const std::int64_t smoothedTimeNs =
            (timestampNs > 0) ? inputDll_.update(timestampNs, numFrames, discontinuity) : 0;

        // A suspended consumer must never race a non-atomic timestamp slot on wrap.
        const std::uint64_t seq = stampSeq_.load(std::memory_order_relaxed);
        stampSeq_.store(seq + 1, std::memory_order_release);
        stampTimeNs_.store(smoothedTimeNs, std::memory_order_release);
        writePos_.store(newW, std::memory_order_release);
        stampSeq_.store(seq + 2, std::memory_order_release);
    }

    /// Output RT thread only. Wait-free, zero heap allocations, zero locks, zero I/O.
    void pullOutputBlock(float* const* outputChannels,
                         int numOutputChannels,
                         int numFrames,
                         std::int64_t timestampNs,
                         bool discontinuity = false) noexcept
    {
        if (outputChannels == nullptr || numOutputChannels <= 0 || numFrames <= 0)
            return;

        if (!prepared_) {
            zeroOutputs(outputChannels, numOutputChannels, numFrames);
            return;
        }

        // Take one snapshot. If publication overlaps the read, use occupancy alone.
        const std::uint64_t seq1 = stampSeq_.load(std::memory_order_acquire);
        const std::uint64_t latestW = writePos_.load(std::memory_order_acquire);
        const WriteStamp stamp { latestW, stampTimeNs_.load(std::memory_order_acquire) };
        const bool hasStamp = seq1 != 0 && (seq1 & 1u) == 0 && stampSeq_.load(std::memory_order_acquire) == seq1;
        const std::uint64_t prodBlocks = seq1 / 2;
        const std::uint64_t discCount = discontinuityCount_.load(std::memory_order_acquire);
        const bool hadExternalDisc = discontinuity || (discCount != seenDiscontinuity_);
        seenDiscontinuity_ = discCount;

        const std::int64_t smoothedOutTimeNs =
            (timestampNs > 0) ? outputDll_.update(timestampNs, numFrames, discontinuity) : 0;

        bool dtValid = false;
        double dtSec = 0.0;
        if (hasStamp && smoothedOutTimeNs > 0 && stamp.timeNs > 0) {
            const double rawDt = static_cast<double>(smoothedOutTimeNs - stamp.timeNs) * 1e-9;
            if (rawDt >= -0.5 * inputBlockDurationSec_ && rawDt <= 3.0 * inputBlockDurationSec_) {
                dtValid = true;
                dtSec = std::clamp(rawDt, -0.5 * inputBlockDurationSec_, 1.5 * inputBlockDurationSec_);
            }
        }

        const double blockDurationSec = static_cast<double>(numFrames) / outputSampleRate_;
        const int channelsToRender = std::min(numOutputChannels, numChannels_);

        const auto discarded = discardThrough_.load(std::memory_order_acquire);
        if (discarded > freshStart_) {
            fadeOutToSilence(outputChannels, numOutputChannels, channelsToRender, numFrames);
            freshStart_ = discarded;
            readInt_ = discarded;
            readFrac_ = 0.0;
            readPos_.store(readInt_, std::memory_order_release);
            state_ = State::Priming;
            integrator_ = 0.0;
            runningStat_.store(false, std::memory_order_relaxed);
            overflows_.fetch_add(1, std::memory_order_relaxed);
            resyncs_.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        // Startup priming: wait until producer has delivered at least 2 blocks and enough frames
        // to place readPos directly at targetContinuousFill_ without clamping.
        if (state_ == State::Priming) {
            const double neededMin = static_cast<double>(numFrames) * nominalRatio_ * (1.0 + kMaxSkew)
                                     + static_cast<double>(kInterpAhead) + 2.0;
            const double unclampedIdealR = dtValid
                ? (static_cast<double>(stamp.writePos) + dtSec * inputSampleRate_ - targetContinuousFill_)
                : (static_cast<double>(latestW) + 0.5 * static_cast<double>(inputBlockSize_) - targetContinuousFill_);

            if (prodBlocks < 2 || unclampedIdealR < static_cast<double>(freshStart_ + kInterpBack)) {
                zeroOutputs(outputChannels, numOutputChannels, numFrames);
                runningStat_.store(false, std::memory_order_relaxed);
                return;
            }

            const double idealR = computeIdealReadPos(latestW, stamp, dtValid, dtSec, numFrames);
            if (idealR < static_cast<double>(kInterpBack)
                || (static_cast<double>(latestW) - idealR) < neededMin) {
                zeroOutputs(outputChannels, numOutputChannels, numFrames);
                runningStat_.store(false, std::memory_order_relaxed);
                return;
            }

            setReadPosition(idealR);
            readPos_.store(readInt_, std::memory_order_release);
            state_ = State::FadeIn;
            fadeLength_ = std::min(kDefaultFadeSamples, std::max(16, numFrames));
            fadeSamplesRemaining_ = fadeLength_;
            lockElapsedSec_ = 0.0;
            filteredError_ = 0.0;
            prevRatio_ = nominalRatio_ * (1.0 + std::clamp(integrator_, -kMaxSkew, kMaxSkew));
            runningStat_.store(true, std::memory_order_relaxed);
        }

        // Check physical availability against underrun / overflow bounds.
        const double availNow = static_cast<double>(latestW) - (static_cast<double>(readInt_) + readFrac_);
        const double maxStepRatio = nominalRatio_ * (1.0 + kMaxSkew);
        const double minNeeded = static_cast<double>(numFrames) * maxStepRatio
                                 + static_cast<double>(kInterpAhead) + 1.0;

        const double maxRingSafe = static_cast<double>(capacity_)
                                   - static_cast<double>(2 * maxBlockSize_)
                                   - static_cast<double>(kInterpBack + 8);
        const double resyncHigh = std::min(
            maxRingSafe,
            targetContinuousFill_ + static_cast<double>(std::max(4 * maxBlockSize_, 256)));

        // Compute sawtooth-cancelled continuous fill using the tracked input clock rate so
        // dtSec extrapolation introduces zero residual sawtooth even under large clock drift.
        const double trackedInRate = outputSampleRate_ * prevRatio_;
        const double continuousFill = dtValid
            ? ((static_cast<double>(stamp.writePos) - (static_cast<double>(readInt_) + readFrac_))
               + dtSec * trackedInRate)
            : (availNow + 0.5 * static_cast<double>(inputBlockSize_));

        if (latestW <= readInt_ || availNow < minNeeded) {
            underruns_.fetch_add(1, std::memory_order_relaxed);
            resyncs_.fetch_add(1, std::memory_order_relaxed);
            fadeOutToSilence(outputChannels, numOutputChannels, channelsToRender, numFrames);
            state_ = State::Priming;
            lockElapsedSec_ = 0.0;
            filteredError_ = 0.0;
            integrator_ *= 0.5;
            runningStat_.store(false, std::memory_order_relaxed);
            estimatedFillStat_.store(availNow, std::memory_order_relaxed);
            return;
        }

        const bool overflowed = availNow > resyncHigh;
        const bool severeExternalJump = hadExternalDisc
            && std::abs(continuousFill - targetContinuousFill_) > static_cast<double>(std::max(2 * maxBlockSize_, 128));

        if (overflowed || severeExternalJump) {
            if (overflowed)
                overflows_.fetch_add(1, std::memory_order_relaxed);
            resyncs_.fetch_add(1, std::memory_order_relaxed);
            fadeOutToSilence(outputChannels, numOutputChannels, channelsToRender, numFrames);

            const double idealR = computeIdealReadPos(latestW, stamp, dtValid, dtSec, numFrames);
            if (idealR >= static_cast<double>(kInterpBack)
                && (static_cast<double>(latestW) - idealR) >= minNeeded) {
                setReadPosition(idealR);
                readPos_.store(readInt_, std::memory_order_release);
                state_ = State::FadeIn;
                fadeLength_ = std::min(kDefaultFadeSamples, std::max(16, numFrames));
                fadeSamplesRemaining_ = fadeLength_;
            } else {
                state_ = State::Priming;
                runningStat_.store(false, std::memory_order_relaxed);
            }

            lockElapsedSec_ = 0.0;
            filteredError_ = 0.0;
            if (hadExternalDisc)
                integrator_ *= 0.5;
            estimatedFillStat_.store(continuousFill, std::memory_order_relaxed);
            return;
        }

        // 2nd-order critically damped PI/PLL drift controller.
        const double rawError = continuousFill - targetContinuousFill_;

        lockElapsedSec_ += blockDurationSec;
        const double acqBlend = std::clamp((lockElapsedSec_ - kAcqHoldSec) / kAcqRampSec, 0.0, 1.0);
        const double loopBwHz = kAcqBandwidthHz + (kTrackBandwidthHz - kAcqBandwidthHz) * acqBlend;

        // Light 1-pole error pre-filter well above loop bandwidth (rejects single-block jitter).
        const double filterTau = 0.015 + 0.045 * acqBlend;
        const double lpfAlpha = 1.0 - std::exp(-blockDurationSec / filterTau);
        filteredError_ += lpfAlpha * (rawError - filteredError_);

        constexpr double kTwoPi = 6.28318530717958647692;
        const double omega = kTwoPi * loopBwHz;
        const double kp = (2.0 * kDampingRatio * omega) / outputSampleRate_;
        const double ki = (omega * omega) / outputSampleRate_;

        // Anti-windup clamping on the integrator.
        integrator_ = std::clamp(integrator_ + ki * filteredError_ * blockDurationSec,
                                 -kMaxSkew, kMaxSkew);

        const double ratioOffset = std::clamp(kp * filteredError_ + integrator_,
                                              -kMaxSkew, kMaxSkew);
        double nextRatio = nominalRatio_ * (1.0 + ratioOffset);

        // Final safety clamp so we can never read past latestW - kInterpAhead in this block.
        const double maxSafeAdvance = std::max(0.0, availNow - static_cast<double>(kInterpAhead) - 0.5);
        const double maxBlockRatio = maxSafeAdvance / static_cast<double>(numFrames);
        nextRatio = std::min(nextRatio, maxBlockRatio);
        nextRatio = std::max(nextRatio, nominalRatio_ * (1.0 - kMaxSkew));

        // Render output block with smooth linear ratio ramp across the block and 16-tap sinc.
        const double startRatio = prevRatio_;
        const double ratioStep = (nextRatio - startRatio) / static_cast<double>(numFrames);

        constexpr float kPiF = 3.14159265358979323846f;

        for (int i = 0; i < numFrames; ++i) {
            float fadeGain = 1.0f;
            if (state_ == State::FadeIn) {
                const int done = fadeLength_ - fadeSamplesRemaining_;
                const float progress = static_cast<float>(done + 1) / static_cast<float>(fadeLength_);
                fadeGain = 0.5f * (1.0f - std::cos(kPiF * progress));
                if (--fadeSamplesRemaining_ <= 0)
                    state_ = State::Running;
            }

            const double phasePos = readFrac_ * static_cast<double>(kNumPhases);
            int p0 = static_cast<int>(phasePos);
            if (p0 >= kNumPhases)
                p0 = kNumPhases - 1;
            else if (p0 < 0)
                p0 = 0;
            const float alpha = static_cast<float>(phasePos - static_cast<double>(p0));

            const float* t0 = sincTable_.data() + static_cast<std::size_t>(p0) * kInterpTaps;
            const float* t1 = t0 + kInterpTaps;

            const std::uint64_t baseIdx = readInt_ - static_cast<std::uint64_t>(kInterpBack);

            // Precompute interpolated 16-tap weights once for all channels at this frame.
            float w[kInterpTaps];
            for (int k = 0; k < kInterpTaps; ++k)
                w[k] = t0[k] + alpha * (t1[k] - t0[k]);

            for (int ch = 0; ch < channelsToRender; ++ch) {
                float* outPtr = outputChannels[ch];
                if (outPtr == nullptr)
                    continue;

                const float* ring = ringPtrs_[static_cast<std::size_t>(ch)];
                float acc = 0.0f;
                for (int k = 0; k < kInterpTaps; ++k) {
                    const std::size_t idx = static_cast<std::size_t>(baseIdx + static_cast<std::uint64_t>(k)) & mask_;
                    acc += w[k] * ring[idx];
                }
                const float sample = acc * fadeGain;
                outPtr[i] = sample;
                lastOutputSample_[static_cast<std::size_t>(ch)] = sample;
            }

            const double r = startRatio + ratioStep * (static_cast<double>(i) + 0.5);
            readFrac_ += r;
            const auto whole = static_cast<std::uint64_t>(readFrac_);
            readInt_ += whole;
            readFrac_ -= static_cast<double>(whole);
        }

        // Zero any extra output channels beyond bridge channel count.
        for (int ch = channelsToRender; ch < numOutputChannels; ++ch) {
            if (outputChannels[ch] != nullptr)
                std::memset(outputChannels[ch], 0, static_cast<std::size_t>(numFrames) * sizeof(float));
        }

        prevRatio_ = nextRatio;
        readPos_.store(readInt_, std::memory_order_release);

        currentRatioStat_.store(nextRatio, std::memory_order_relaxed);
        estimatedFillStat_.store(continuousFill, std::memory_order_relaxed);
        runningStat_.store(true, std::memory_order_relaxed);
    }

    [[nodiscard]] int getTargetBridgeLatencySamples() const noexcept { return targetBridgeLatencySamples_; }
    [[nodiscard]] double getTargetContinuousFillFrames() const noexcept { return targetContinuousFill_; }
    [[nodiscard]] int getNumChannels() const noexcept { return numChannels_; }
    [[nodiscard]] std::size_t getCapacityFrames() const noexcept { return capacity_; }

    [[nodiscard]] Stats getStats() const noexcept
    {
        Stats s;
        s.currentRatio = currentRatioStat_.load(std::memory_order_relaxed);
        s.nominalRatio = nominalRatio_;
        s.estimatedFillFrames = estimatedFillStat_.load(std::memory_order_relaxed);
        s.targetContinuousFillFrames = targetContinuousFill_;
        s.targetBridgeLatencySamples = targetBridgeLatencySamples_;
        s.underruns = underruns_.load(std::memory_order_relaxed);
        s.overflows = overflows_.load(std::memory_order_relaxed);
        s.resyncs = resyncs_.load(std::memory_order_relaxed);
        s.running = runningStat_.load(std::memory_order_relaxed);
        return s;
    }

private:
    enum class State { Priming, FadeIn, Running };

    struct WriteStamp {
        std::uint64_t writePos = 0;
        std::int64_t timeNs = 0;
    };

    /// 2nd-order critically damped Delay-Locked Loop (Fons Adriaensen) that filters raw OS
    /// callback wakeup jitter into a smooth, zero-steady-state-error hardware clock timestamp.
    class CallbackDll {
    public:
        void configure(double sampleRate, int nominalBlockSize,
                       double acqBandwidthHz, double trackBandwidthHz) noexcept
        {
            sampleRate_ = (sampleRate > 0.0) ? sampleRate : 48000.0;
            nominalBlockSize_ = std::max(1, nominalBlockSize);
            nominalPeriodNs_ = (static_cast<double>(nominalBlockSize_) * 1.0e9) / sampleRate_;
            constexpr double kTwoPi = 6.28318530717958647692;
            const double periodSec = nominalPeriodNs_ * 1.0e-9;
            const double wAcq = kTwoPi * acqBandwidthHz * periodSec;
            const double wTrack = kTwoPi * trackBandwidthHz * periodSec;
            bAcq_ = std::clamp(1.4142135623730951 * wAcq, 1.0e-5, 0.5);
            cAcq_ = std::clamp(wAcq * wAcq, 1.0e-10, 0.25);
            bTrack_ = std::clamp(1.4142135623730951 * wTrack, 1.0e-5, 0.5);
            cTrack_ = std::clamp(wTrack * wTrack, 1.0e-10, 0.25);
            reset();
        }

        void reset() noexcept
        {
            initialized_ = false;
            elapsedSec_ = 0.0;
            t0_ = 0.0;
            t1_ = 0.0;
            periodNs_ = nominalPeriodNs_;
        }

        [[nodiscard]] std::int64_t update(std::int64_t rawTimeNs, int numFrames, bool discontinuity) noexcept
        {
            const double raw = static_cast<double>(rawTimeNs);
            const double scale = static_cast<double>(std::max(1, numFrames)) / static_cast<double>(nominalBlockSize_);
            const double stepNs = periodNs_ * scale;

            if (!initialized_ || discontinuity) {
                t0_ = raw;
                t1_ = raw + stepNs;
                elapsedSec_ = 0.0;
                if (!initialized_)
                    periodNs_ = nominalPeriodNs_;
                initialized_ = true;
                return rawTimeNs;
            }

            const double err = raw - t1_;
            const double resyncThresh = std::max(4.0 * stepNs, 30.0e6);
            if (std::abs(err) > resyncThresh) {
                t0_ = raw;
                t1_ = raw + stepNs;
                elapsedSec_ = 0.0;
                return rawTimeNs;
            }

            elapsedSec_ += stepNs * 1.0e-9;
            const double blend = std::clamp((elapsedSec_ - 0.8) / 1.0, 0.0, 1.0);
            const double b = bAcq_ + (bTrack_ - bAcq_) * blend;
            const double c = cAcq_ + (cTrack_ - cAcq_) * blend;

            t0_ = t1_;
            t1_ += stepNs + b * err;
            periodNs_ += (c * err) / scale;
            const double minPeriod = nominalPeriodNs_ * (1.0 - kMaxSkew * 2.0);
            const double maxPeriod = nominalPeriodNs_ * (1.0 + kMaxSkew * 2.0);
            periodNs_ = std::clamp(periodNs_, minPeriod, maxPeriod);
            return static_cast<std::int64_t>(std::llround(t0_));
        }

    private:
        double sampleRate_ = 48000.0;
        int nominalBlockSize_ = 64;
        double nominalPeriodNs_ = (64.0 * 1.0e9) / 48000.0;
        double bAcq_ = 0.02;
        double cAcq_ = 0.0002;
        double bTrack_ = 0.002;
        double cTrack_ = 0.000002;
        bool initialized_ = false;
        double elapsedSec_ = 0.0;
        double t0_ = 0.0;
        double t1_ = 0.0;
        double periodNs_ = (64.0 * 1.0e9) / 48000.0;
    };

    [[nodiscard]] static std::size_t nextPowerOfTwo(std::size_t v) noexcept
    {
        std::size_t p = 1;
        while (p < v)
            p <<= 1;
        return p;
    }

    [[nodiscard]] static double besselI0(double x) noexcept
    {
        double sum = 1.0;
        double term = 1.0;
        const double halfX = 0.5 * x;
        for (int k = 1; k <= 25; ++k) {
            term *= halfX / static_cast<double>(k);
            const double termSq = term * term;
            sum += termSq;
            if (termSq < 1e-16 * sum)
                break;
        }
        return sum;
    }

    void buildSincTable(double cutoff)
    {
        constexpr double kPi = 3.14159265358979323846;
        const double halfWidth = static_cast<double>(kInterpTaps) * 0.5;
        const double invI0Beta = 1.0 / besselI0(kKaiserBeta);

        for (int p = 0; p <= kNumPhases; ++p) {
            const double frac = static_cast<double>(p) / static_cast<double>(kNumPhases);
            double row[kInterpTaps];
            double sum = 0.0;

            for (int k = 0; k < kInterpTaps; ++k) {
                const double x = static_cast<double>(k - kInterpBack) - frac;
                const double u = x / halfWidth;
                double w = 0.0;
                if (std::abs(u) < 1.0)
                    w = besselI0(kKaiserBeta * std::sqrt(1.0 - u * u)) * invI0Beta;

                const double arg = 2.0 * kPi * cutoff * x;
                const double s = (std::abs(arg) < 1e-12) ? 1.0 : (std::sin(arg) / arg);
                row[k] = w * s;
                sum += row[k];
            }

            const double norm = (std::abs(sum) > 1e-12) ? (1.0 / sum) : 1.0;
            float* dst = sincTable_.data() + static_cast<std::size_t>(p) * kInterpTaps;
            for (int k = 0; k < kInterpTaps; ++k)
                dst[k] = static_cast<float>(row[k] * norm);
        }
    }

    [[nodiscard]] double computeIdealReadPos(std::uint64_t latestW,
                                             const WriteStamp& stamp,
                                             bool dtValid,
                                             double dtSec,
                                             int numFrames) const noexcept
    {
        double idealR = dtValid
            ? (static_cast<double>(stamp.writePos) + dtSec * inputSampleRate_ - targetContinuousFill_)
            : (static_cast<double>(latestW) + 0.5 * static_cast<double>(inputBlockSize_) - targetContinuousFill_);

        const double maxNeeded = static_cast<double>(numFrames) * nominalRatio_ * (1.0 + kMaxSkew)
                                 + static_cast<double>(kInterpAhead) + 2.0;
        const double maxRead = static_cast<double>(latestW) - maxNeeded;
        // Never seek behind the read position already released to the producer.
        const double minRead = static_cast<double>(std::max(readInt_, freshStart_ + kInterpBack));

        if (maxRead < minRead)
            return -1.0;

        idealR = std::clamp(idealR, minRead, maxRead);
        return idealR;
    }

    void setReadPosition(double pos) noexcept
    {
        const double clamped = std::max(0.0, pos);
        const double floored = std::floor(clamped);
        readInt_ = static_cast<std::uint64_t>(floored);
        readFrac_ = clamped - floored;
    }

    static void zeroOutputs(float* const* outputChannels, int numOutputChannels, int numFrames) noexcept
    {
        for (int ch = 0; ch < numOutputChannels; ++ch) {
            if (outputChannels[ch] != nullptr)
                std::memset(outputChannels[ch], 0, static_cast<std::size_t>(numFrames) * sizeof(float));
        }
    }

    void fadeOutToSilence(float* const* outputChannels,
                          int numOutputChannels,
                          int channelsToRender,
                          int numFrames) noexcept
    {
        constexpr float kPiF = 3.14159265358979323846f;
        const int fadeN = std::min(numFrames, kDefaultFadeSamples);
        for (int ch = 0; ch < channelsToRender; ++ch) {
            float* outPtr = outputChannels[ch];
            if (outPtr == nullptr)
                continue;
            const float startVal = lastOutputSample_[static_cast<std::size_t>(ch)];
            for (int i = 0; i < fadeN; ++i) {
                const float progress = static_cast<float>(i + 1) / static_cast<float>(fadeN);
                const float gain = 0.5f * (1.0f + std::cos(kPiF * progress));
                outPtr[i] = startVal * gain;
            }
            if (fadeN < numFrames) {
                std::memset(outPtr + fadeN, 0,
                            static_cast<std::size_t>(numFrames - fadeN) * sizeof(float));
            }
            lastOutputSample_[static_cast<std::size_t>(ch)] = 0.0f;
        }
        for (int ch = channelsToRender; ch < numOutputChannels; ++ch) {
            if (outputChannels[ch] != nullptr)
                std::memset(outputChannels[ch], 0, static_cast<std::size_t>(numFrames) * sizeof(float));
        }
    }

    // Immutable between prepare() calls.
    bool prepared_ = false;
    double inputSampleRate_ = 48000.0;
    double outputSampleRate_ = 48000.0;
    double nominalRatio_ = 1.0;
    double inputBlockDurationSec_ = 64.0 / 48000.0;
    int inputBlockSize_ = 64;
    int outputBlockSize_ = 64;
    int maxBlockSize_ = 64;
    int numChannels_ = 2;
    int targetBridgeLatencySamples_ = 104;
    double targetContinuousFill_ = 168.0;
    std::size_t capacity_ = 0;
    std::size_t mask_ = 0;

    std::vector<float> ringStorage_;
    std::array<float*, kMaxChannels> ringPtrs_ {};
    std::array<float, (kNumPhases + 1) * kInterpTaps> sincTable_ {};

    // Producer-published atomics (isolated on their own cache lines).
    alignas(core::kCacheLineSize) std::atomic<std::uint64_t> writePos_ { 0 };
    std::atomic<std::uint64_t> stampSeq_ { 0 };
    std::atomic<std::int64_t> stampTimeNs_ { 0 };
    std::atomic<std::uint64_t> discontinuityCount_ { 0 };
    std::atomic<std::uint64_t> discardThrough_ { 0 };
    CallbackDll inputDll_;

    // Consumer-owned state (isolated on its own cache line).
    alignas(core::kCacheLineSize) std::atomic<std::uint64_t> readPos_ { 0 };
    CallbackDll outputDll_;
    State state_ = State::Priming;
    std::uint64_t readInt_ = 0;
    std::uint64_t freshStart_ = 0;
    double readFrac_ = 0.0;
    double integrator_ = 0.0;
    double filteredError_ = 0.0;
    double prevRatio_ = 1.0;
    double lockElapsedSec_ = 0.0;
    std::uint64_t seenDiscontinuity_ = 0;
    int fadeSamplesRemaining_ = 0;
    int fadeLength_ = kDefaultFadeSamples;
    std::array<float, kMaxChannels> lastOutputSample_ {};

    // Telemetry (relaxed atomics, read from message/test thread).
    alignas(core::kCacheLineSize) std::atomic<double> currentRatioStat_ { 1.0 };
    std::atomic<double> estimatedFillStat_ { 0.0 };
    std::atomic<std::uint64_t> underruns_ { 0 };
    std::atomic<std::uint64_t> overflows_ { 0 };
    std::atomic<std::uint64_t> resyncs_ { 0 };
    std::atomic<bool> runningStat_ { false };
};

#if defined(_MSC_VER)
#  pragma warning(pop)
#endif
} // namespace choralim::app
