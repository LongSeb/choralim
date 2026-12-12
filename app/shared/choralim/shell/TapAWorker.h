// SPDX-License-Identifier: GPL-3.0-or-later
//
// TapAWorker — the calibration / analysis worker thread shared by the standalone app and the DAW
// plugin. It is the single consumer of DualPathRouter's Tap A SPSC rings: it drains the Dry DI
// losslessly and feeds every chunk to choralim::core::CalibrationSession, entirely off the RT
// audio thread (CalibrationSession takes a mutex and may allocate, so it must never be driven
// from the audio callback).
//
// Lifecycle contract (enforced by the owners, see AudioEngine / ChoralimPluginProcessor):
//  * stop() before DualPathRouter::prepare(), start() afterwards (prepare() resets the rings and
//    must not race the consumer).
//  * Destroy the worker before the router / session it references.
//
// Telemetry accessors are lock-free and may be called from any thread.
#pragma once

#include <choralim/core/audio_block_metadata.hpp>
#include <choralim/core/calibration_session.hpp>
#include <choralim/core/dual_path_router.hpp>

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <span>

namespace choralim::shell {

class TapAWorker final : public juce::Thread {
public:
    static constexpr int kStopTimeoutMs = 2000;
    static constexpr int kIdleWaitMs = 5; // 65,536-sample ring = 1.36 s of headroom at 48 kHz
    static constexpr double kFallbackSampleRate = 48000.0;

    struct Stats {
        std::uint64_t consumedSamples = 0;
        std::uint64_t consumedBlocks = 0;
        double sampleRate = 0.0;
        bool running = false;
        /// Host transport captured with the most recent Tap A block (plugin only; standalone
        /// blocks carry no transport, so bpm stays 0 and isPlaying false).
        double hostBpm = 0.0;
        bool hostIsPlaying = false;
        bool hostIsRecording = false;
    };

    TapAWorker(const juce::String& threadName,
               core::DualPathRouter& router,
               core::CalibrationSession& calibrationSession,
               const std::atomic<double>& fallbackSampleRate)
        : juce::Thread(threadName),
          router_(router),
          calibrationSession_(calibrationSession),
          fallbackSampleRate_(fallbackSampleRate)
    {
    }

    ~TapAWorker() override { stop(); }

    TapAWorker(const TapAWorker&) = delete;
    TapAWorker& operator=(const TapAWorker&) = delete;

    void start(juce::Thread::Priority priority) { startThread(priority); }

    /// Blocks until the worker has exited (bounded by kStopTimeoutMs). Never call from the RT thread.
    void stop() { stopThread(kStopTimeoutMs); }

    [[nodiscard]] Stats getStats() const noexcept
    {
        Stats stats;
        stats.consumedSamples = consumedSamples_.load(std::memory_order_relaxed);
        stats.consumedBlocks = consumedBlocks_.load(std::memory_order_relaxed);
        stats.sampleRate = lastSampleRate_.load(std::memory_order_relaxed);
        stats.running = isThreadRunning();
        stats.hostBpm = hostBpm_.load(std::memory_order_relaxed);
        stats.hostIsPlaying = hostIsPlaying_.load(std::memory_order_relaxed);
        stats.hostIsRecording = hostIsRecording_.load(std::memory_order_relaxed);
        return stats;
    }

    void run() override
    {
        while (!threadShouldExit()) {
            bool consumedAnything = false;

            double activeSampleRate = fallbackSampleRate_.load(std::memory_order_relaxed);
            core::AudioBlockMetadata metadata;
            while (router_.popTapAMetadata(metadata)) {
                if (std::isfinite(metadata.sampleRate) && metadata.sampleRate > 0.0)
                    activeSampleRate = metadata.sampleRate;
                hostBpm_.store(metadata.bpm, std::memory_order_relaxed);
                hostIsPlaying_.store(metadata.isPlaying, std::memory_order_relaxed);
                hostIsRecording_.store(metadata.isRecording, std::memory_order_relaxed);
                consumedBlocks_.fetch_add(1, std::memory_order_relaxed);
                consumedAnything = true;
            }

            if (!(activeSampleRate > 0.0))
                activeSampleRate = kFallbackSampleRate;
            lastSampleRate_.store(activeSampleRate, std::memory_order_relaxed);

            for (;;) {
                const std::size_t popped = router_.popTapASamples(std::span<float>(scratch_));
                if (popped == 0)
                    break;

                calibrationSession_.processSamples(std::span<const float>(scratch_.data(), popped),
                                                   activeSampleRate);

                consumedSamples_.fetch_add(popped, std::memory_order_relaxed);
                consumedAnything = true;

                if (threadShouldExit())
                    return;
            }

            if (!consumedAnything)
                wait(kIdleWaitMs);
        }
    }

private:
    core::DualPathRouter& router_;
    core::CalibrationSession& calibrationSession_;
    const std::atomic<double>& fallbackSampleRate_;
    std::array<float, 4096> scratch_ {};

    std::atomic<std::uint64_t> consumedSamples_ { 0 };
    std::atomic<std::uint64_t> consumedBlocks_ { 0 };
    std::atomic<double> lastSampleRate_ { 0.0 };
    std::atomic<double> hostBpm_ { 0.0 };
    std::atomic<bool> hostIsPlaying_ { false };
    std::atomic<bool> hostIsRecording_ { false };
};

} // namespace choralim::shell
