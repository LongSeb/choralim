// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/dual_path_router.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <numbers>

namespace choralim::core {

static_assert(std::atomic<float>::is_always_lock_free, "atomic<float> must be lock-free");
static_assert(std::atomic<bool>::is_always_lock_free, "atomic<bool> must be lock-free");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "atomic<uint64_t> must be lock-free");

namespace {

constexpr double kDefaultSampleRate = 48000.0;
constexpr float kMeterFloorLinear = 1.0e-6f; // -120 dBFS
constexpr float kGainSnapEpsilon = 1.0e-6f;

float linearToDb(float linear) noexcept
{
    return 20.0f * std::log10(std::max(linear, kMeterFloorLinear));
}

float dbToGain(float db) noexcept
{
    return db == 0.0f ? 1.0f : std::pow(10.0f, db / 20.0f);
}

} // namespace

DualPathRouter::DualPathRouter()
{
    prepare(kDefaultSampleRate, 512);
}

void DualPathRouter::prepare(double sampleRate, std::uint32_t maxBlockSize) noexcept
{
    sampleRate_ = (std::isfinite(sampleRate) && sampleRate > 0.0) ? sampleRate : kDefaultSampleRate;
    maxBlockSize_ = maxBlockSize;

    // RBJ / bilinear-transform 2nd-order high-pass with Q = 1/sqrt(2)
    // (maximally flat Butterworth response), cutoff 20 Hz.
    const double cutoff = std::min(kDcFilterCutoffHz, 0.45 * sampleRate_);
    const double w0 = 2.0 * std::numbers::pi * cutoff / sampleRate_;
    const double cosW0 = std::cos(w0);
    const double alpha = std::sin(w0) * std::numbers::sqrt2 * 0.5; // sin(w0) / (2Q), Q = 1/sqrt(2)
    const double a0 = 1.0 + alpha;

    hpfB0_ = ((1.0 + cosW0) * 0.5) / a0;
    hpfB1_ = -(1.0 + cosW0) / a0;
    hpfB2_ = hpfB0_;
    hpfA1_ = (-2.0 * cosW0) / a0;
    hpfA2_ = (1.0 - alpha) / a0;

    // One-pole exponential smoother reaching ~63% of a step in 10 ms.
    trimSmoothingCoeff_ =
        static_cast<float>(1.0 - std::exp(-1.0 / (kTrimSmoothingSeconds * sampleRate_)));

    reset();
}

void DualPathRouter::resetAudioState() noexcept
{
    hpfZ1_ = 0.0;
    hpfZ2_ = 0.0;
    hpfWasEnabled_ = dcFilterEnabled_.load(std::memory_order_relaxed);
    currentGain_ = targetGain_.load(std::memory_order_relaxed);
}

void DualPathRouter::reset() noexcept
{
    resetAudioState();

    tapARing_.reset();
    metadataRing_.reset();

    peakLinear_.store(0.0f, std::memory_order_relaxed);
    meanSquare_.store(0.0f, std::memory_order_relaxed);
    clipped_.store(false, std::memory_order_relaxed);
    totalSamplesProcessed_.store(0, std::memory_order_relaxed);
    tapADroppedSamples_.store(0, std::memory_order_relaxed);
    tapAMetadataDropped_.store(0, std::memory_order_relaxed);
}

// ---- Parameters --------------------------------------------------------------

void DualPathRouter::setInputTrimDb(float trimDb) noexcept
{
    const float clamped = !std::isfinite(trimDb) ? 0.0f : std::clamp(trimDb, kMinTrimDb, kMaxTrimDb);
    trimDb_.store(clamped, std::memory_order_relaxed);
    targetGain_.store(dbToGain(clamped), std::memory_order_relaxed);
}

float DualPathRouter::getInputTrimDb() const noexcept
{
    return trimDb_.load(std::memory_order_relaxed);
}

void DualPathRouter::setDcFilterEnabled(bool enabled) noexcept
{
    dcFilterEnabled_.store(enabled, std::memory_order_relaxed);
}

bool DualPathRouter::isDcFilterEnabled() const noexcept
{
    return dcFilterEnabled_.load(std::memory_order_relaxed);
}

void DualPathRouter::setMonitorPassthroughEnabled(bool enabled) noexcept
{
    monitorPassthroughEnabled_.store(enabled, std::memory_order_relaxed);
}

bool DualPathRouter::isMonitorPassthroughEnabled() const noexcept
{
    return monitorPassthroughEnabled_.load(std::memory_order_relaxed);
}

void DualPathRouter::clearClipFlag() noexcept
{
    clipped_.store(false, std::memory_order_relaxed);
}

// ---- Audio thread ------------------------------------------------------------

void DualPathRouter::processBlock(const float* dryInput,
                                  float* monitorOutLeft,
                                  float* monitorOutRight,
                                  std::uint32_t numSamples,
                                  const AudioBlockMetadata& metadata,
                                  const TapACapture* capture) noexcept CHORALIM_NONBLOCKING
{
    if (numSamples == 0)
        return;

    const ScopedNoDenormals noDenormals;

    const float targetGain = targetGain_.load(std::memory_order_relaxed);
    const bool filterEnabled = dcFilterEnabled_.load(std::memory_order_relaxed);
    const bool monitorEnabled = monitorPassthroughEnabled_.load(std::memory_order_relaxed);

    // Re-engaging the HPF starts from a clean state instead of stale history.
    if (filterEnabled && !hpfWasEnabled_) {
        hpfZ1_ = 0.0;
        hpfZ2_ = 0.0;
    }
    hpfWasEnabled_ = filterEnabled;

    const std::uint64_t blockStartPosition = totalSamplesProcessed_.load(std::memory_order_relaxed);
    std::uint64_t droppedThisBlock = 0;
    float blockPeak = 0.0f;
    double blockSumSquares = 0.0;
    bool blockClipped = false;

    std::array<float, kProcessChunkSize> chunk; // NOLINT: fully written before read

    for (std::uint32_t offset = 0; offset < numSamples;) {
        const std::uint32_t n = std::min(kProcessChunkSize, numSamples - offset);

        // 1. Read the input chunk (before any monitor write, so in-place
        //    aliasing of dryInput by an output buffer is safe) and apply trim.
        if (dryInput == nullptr) {
            std::fill_n(chunk.data(), n, 0.0f);
        } else {
            const float* const in = dryInput + offset;

            for (std::uint32_t i = 0; i < n; ++i)
                blockClipped = blockClipped || std::fabs(in[i]) >= kClipThresholdLinear;

            if (currentGain_ == targetGain) {
                if (targetGain == 1.0f) {
                    std::memcpy(chunk.data(), in, n * sizeof(float));
                } else {
                    for (std::uint32_t i = 0; i < n; ++i)
                        chunk[i] = in[i] * targetGain;
                }
            } else {
                float gain = currentGain_;
                for (std::uint32_t i = 0; i < n; ++i) {
                    gain += trimSmoothingCoeff_ * (targetGain - gain);
                    if (std::fabs(targetGain - gain) <= kGainSnapEpsilon)
                        gain = targetGain;
                    chunk[i] = in[i] * gain;
                }
                currentGain_ = gain;
            }
        }

        // 2. 20 Hz Butterworth high-pass (DF-II Transposed, double state).
        if (filterEnabled) {
            double z1 = hpfZ1_;
            double z2 = hpfZ2_;
            for (std::uint32_t i = 0; i < n; ++i) {
                const double x = static_cast<double>(chunk[i]);
                const double y = hpfB0_ * x + z1;
                z1 = hpfB1_ * x - hpfA1_ * y + z2;
                z2 = hpfB2_ * x - hpfA2_ * y;
                chunk[i] = static_cast<float>(y);
            }
            // Never let a NaN/Inf burst poison the filter forever.
            if (!std::isfinite(z1) || !std::isfinite(z2)) {
                z1 = 0.0;
                z2 = 0.0;
            }
            hpfZ1_ = z1;
            hpfZ2_ = z2;
        }

        // 3. Metering on the conditioned Tap A signal.
        for (std::uint32_t i = 0; i < n; ++i) {
            const float magnitude = std::fabs(chunk[i]);
            blockPeak = std::max(blockPeak, magnitude);
            blockSumSquares += static_cast<double>(chunk[i]) * static_cast<double>(chunk[i]);
        }

        // 4. Tap A: lossless Dry DI to the analysis ring.
        const std::span<const float> dry(chunk.data(), n);
        if (capture != nullptr && capture->push != nullptr)
            capture->push(capture->context, dry);
        const std::size_t pushed = tapARing_.pushBatch(dry);
        droppedThisBlock += n - pushed;

        // 5. Tap B: monitor passthrough (or silence).
        for (float* const out : {monitorOutLeft, monitorOutRight}) {
            if (out == nullptr)
                continue;
            if (monitorEnabled)
                std::memcpy(out + offset, chunk.data(), n * sizeof(float));
            else
                std::fill_n(out + offset, n, 0.0f);
        }

        offset += n;
    }

    // Per-block metadata, stamped with the Tap A stream position.
    AudioBlockMetadata stamped = metadata;
    stamped.samplePosition = blockStartPosition;
    stamped.numSamples = numSamples;
    stamped.samplesDropped = static_cast<std::uint32_t>(droppedThisBlock);
    if (!metadataRing_.tryPush(stamped)) {
        tapAMetadataDropped_.store(tapAMetadataDropped_.load(std::memory_order_relaxed) + 1,
                                   std::memory_order_relaxed);
    }

    // Telemetry (single writer: plain load + store, no RMW or libm sqrt on RT thread).
    blockClipped = blockClipped || blockPeak >= kClipThresholdLinear;
    peakLinear_.store(blockPeak, std::memory_order_relaxed);
    meanSquare_.store(static_cast<float>(blockSumSquares / static_cast<double>(numSamples)),
                      std::memory_order_relaxed);
    if (blockClipped)
        clipped_.store(true, std::memory_order_relaxed);
    if (droppedThisBlock != 0) {
        tapADroppedSamples_.store(tapADroppedSamples_.load(std::memory_order_relaxed) + droppedThisBlock,
                                  std::memory_order_relaxed);
    }
    totalSamplesProcessed_.store(blockStartPosition + numSamples, std::memory_order_relaxed);
}

// ---- Analysis-consumer side --------------------------------------------------

std::size_t DualPathRouter::popTapASamples(std::span<float> dst) noexcept
{
    return tapARing_.popBatch(dst);
}

bool DualPathRouter::popTapAMetadata(AudioBlockMetadata& out) noexcept
{
    return metadataRing_.tryPop(out);
}

std::size_t DualPathRouter::tapAAvailableSamples() const noexcept
{
    return tapARing_.availableToRead();
}

TelemetrySnapshot DualPathRouter::getTelemetrySnapshot() const noexcept
{
    TelemetrySnapshot snapshot;
    snapshot.inputPeakLinear = peakLinear_.load(std::memory_order_relaxed);
    const float meanSq = std::max(0.0f, meanSquare_.load(std::memory_order_relaxed));
    snapshot.inputRmsLinear = std::sqrt(meanSq);
    snapshot.inputPeakDb = linearToDb(snapshot.inputPeakLinear);
    snapshot.inputRmsDb = linearToDb(snapshot.inputRmsLinear);
    snapshot.clipped = clipped_.load(std::memory_order_relaxed);
    snapshot.totalSamplesProcessed = totalSamplesProcessed_.load(std::memory_order_relaxed);
    snapshot.tapADroppedSamples = tapADroppedSamples_.load(std::memory_order_relaxed);
    snapshot.tapAMetadataDropped = tapAMetadataDropped_.load(std::memory_order_relaxed);
    return snapshot;
}

} // namespace choralim::core
