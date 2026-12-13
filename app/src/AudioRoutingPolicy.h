// SPDX-License-Identifier: GPL-3.0-or-later
//
// AudioRoutingPolicy — pure C++20 low-latency buffer selection and round-trip latency math.
//
// Zero JUCE dependency so the policy can be unit-tested standalone and reused across
// AudioEngine, CoreAudioRouting, and SplitAudioIODevice.
#pragma once

#include <algorithm>
#include <cmath>
#include <span>

namespace choralim::app {

/// Target automatic buffer size in samples when the user has not requested an explicit size
/// (initial setup or device route change). Targets ~1.33 ms per buffer:
///   * <= 50 kHz  (44.1 / 48 kHz)  -> 64 samples
///   * <= 100 kHz (88.2 / 96 kHz)  -> 128 samples
///   * > 100 kHz  (176.4 / 192 kHz)-> 256 samples
[[nodiscard]] inline int preferredAutoBufferTarget(double sampleRate) noexcept
{
    if (!(sampleRate > 0.0) || !std::isfinite(sampleRate))
        return 64;
    if (sampleRate > 100000.0)
        return 256;
    if (sampleRate > 50000.0)
        return 128;
    return 64;
}

/// Chooses a low supported buffer size for initial setup or route changes when no explicit
/// user buffer size was provided.
///
/// Prefers the largest supported buffer size in [target / 2, target] (so <= 64 at 44.1/48 kHz,
/// typically 64, or 48/32 if 64 is unavailable). If every supported size is larger than target,
/// picks the smallest supported size; if every supported size is smaller than target / 2, picks
/// the largest supported size. Returns 0 when availableSizes contains no positive entries.
[[nodiscard]] inline int choosePreferredLowLatencyBufferSize(std::span<const int> availableSizes,
                                                             double sampleRate) noexcept
{
    const int target = preferredAutoBufferTarget(sampleRate);
    const int minAuto = std::max(16, target / 2);

    int bestInWindow = 0;
    int smallestAboveTarget = 0;
    int largestBelowMin = 0;

    for (const int size : availableSizes) {
        if (size <= 0)
            continue;

        if (size >= minAuto && size <= target) {
            if (size > bestInWindow)
                bestInWindow = size;
        } else if (size > target) {
            if (smallestAboveTarget == 0 || size < smallestAboveTarget)
                smallestAboveTarget = size;
        } else {
            if (size > largestBelowMin)
                largestBelowMin = size;
        }
    }

    if (bestInWindow > 0)
        return bestInWindow;
    if (smallestAboveTarget > 0)
        return smallestAboveTarget;
    return largestBelowMin;
}

/// Bounded jitter cushion (in input samples) for the split-device asynchronous bridge.
/// Scales gently for 16/32-sample ultra-low-latency buffers and holds ~0.75 ms for >= 64 samples.
[[nodiscard]] inline int computeSplitBridgeJitterMarginSamples(double sampleRate,
                                                               int outputBlockSize) noexcept
{
    const double sr = (sampleRate > 0.0 && std::isfinite(sampleRate)) ? sampleRate : 48000.0;
    const int bs = std::max(16, outputBlockSize);
    const int rateMargin = static_cast<int>(std::lround(sr * 0.00075));
    const int blockCapped = bs / 2 + 8;
    return std::clamp(std::min(rateMargin, blockCapped), 16, std::max(36, bs));
}

/// Steady-state mean latency (in input-clock samples) added by the split-device async bridge
/// between input callback completion and output callback consumption.
[[nodiscard]] inline int computeSplitBridgeTargetLatencySamples(double inputSampleRate,
                                                                double outputSampleRate,
                                                                int outputBlockSize,
                                                                int interpAheadSamples) noexcept
{
    const double inSr = (inputSampleRate > 0.0 && std::isfinite(inputSampleRate)) ? inputSampleRate : 48000.0;
    const double outSr = (outputSampleRate > 0.0 && std::isfinite(outputSampleRate)) ? outputSampleRate : inSr;
    const int outBs = std::max(16, outputBlockSize);
    const double nominalRatio = inSr / outSr;
    const int outBlockInInputSamples = std::max(16, static_cast<int>(std::ceil(static_cast<double>(outBs) * nominalRatio)));
    const int jitterMargin = computeSplitBridgeJitterMarginSamples(inSr, outBlockInInputSamples);
    return outBlockInInputSamples + std::max(0, interpAheadSamples) + jitterMargin;
}

/// Computes total estimated monitoring round-trip latency in samples from reported device
/// latencies and active direction flags. Never under-reports below the active buffer count.
[[nodiscard]] inline int computeRoundTripLatencySamples(int inputLatencySamples,
                                                        int outputLatencySamples,
                                                        int bufferSize,
                                                        bool hasInput,
                                                        bool hasOutput) noexcept
{
    const int inLat = hasInput ? std::max(0, inputLatencySamples) : 0;
    const int outLat = hasOutput ? std::max(0, outputLatencySamples) : 0;
    const int buf = std::max(0, bufferSize);

    const int minBuffers = (hasInput ? 1 : 0) + (hasOutput ? 1 : 0);
    return std::max(inLat + outLat, minBuffers * buf);
}

} // namespace choralim::app
