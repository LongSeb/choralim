// SPDX-License-Identifier: GPL-3.0-or-later
//
// SplitAudioIODevice — project-owned JUCE AudioIODevice combining an independent input device
// and output device across separate hardware clocks with continuous drift compensation.
//
// Threading & RT guarantees
//  * Input RT callback (input hardware clock): lock-free, allocation-free, wait-free push into
//    AsyncAudioBridge. Preserves the dry input clock bit-for-bit for Tap A capture & calibration.
//  * Output RT callback (output hardware clock): lock-free, allocation-free, wait-free pull from
//    AsyncAudioBridge through the bounded adaptive windowed-sinc resampler.
//  * Message thread: open / close / start / stop / external subdevice rate-change reconciliation.
#pragma once

#include "AsyncAudioBridge.h"
#include "AudioRoutingPolicy.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_events/juce_events.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace choralim::app {

#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4324) // Separate cache lines for input and output callback guards.
#endif
class SplitAudioIODevice final : public juce::AudioIODevice,
                                 private juce::AsyncUpdater,
                                 private juce::Timer {
public:
    using ClockFn = std::int64_t (*)(void*) noexcept;

    SplitAudioIODevice(const juce::String& deviceName,
                       const juce::String& deviceTypeName,
                       std::unique_ptr<juce::AudioIODevice> inputDevice,
                       std::unique_ptr<juce::AudioIODevice> outputDevice,
                       std::function<void()> onExternalReconfigure = {});
    ~SplitAudioIODevice() override;

    SplitAudioIODevice(const SplitAudioIODevice&) = delete;
    SplitAudioIODevice& operator=(const SplitAudioIODevice&) = delete;

    // ---- juce::AudioIODevice ----------------------------------------------------------------
    juce::StringArray getOutputChannelNames() override;
    juce::StringArray getInputChannelNames() override;
    juce::Array<double> getAvailableSampleRates() override;
    juce::Array<int> getAvailableBufferSizes() override;
    int getDefaultBufferSize() override;

    juce::String open(const juce::BigInteger& inputChannels,
                      const juce::BigInteger& outputChannels,
                      double sampleRate,
                      int bufferSizeSamples) override;
    void close() override;
    bool isOpen() override;

    void start(juce::AudioIODeviceCallback* callback) override;
    void stop() override;
    bool isPlaying() override;
    juce::String getLastError() override;

    int getCurrentBufferSizeSamples() override;
    double getCurrentSampleRate() override;
    int getCurrentBitDepth() override;
    juce::BigInteger getActiveOutputChannels() const override;
    juce::BigInteger getActiveInputChannels() const override;
    int getOutputLatencyInSamples() override;
    int getInputLatencyInSamples() override;
    juce::AudioWorkgroup getWorkgroup() const override;
    int getXRunCount() const noexcept override;

    // ---- Routing / diagnostics helpers ------------------------------------------------------
    [[nodiscard]] juce::String inputDeviceName() const;
    [[nodiscard]] juce::String outputDeviceName() const;
    [[nodiscard]] AsyncAudioBridge::Stats getBridgeStats() const noexcept { return bridge_.getStats(); }
    [[nodiscard]] int getBridgeTargetLatencySamples() const noexcept { return bridge_.getTargetBridgeLatencySamples(); }

    /// Test-only hook: injects a deterministic monotonic nanosecond clock for unit/stress tests.
    /// Must be called on the message thread while stopped.
    void setClockSourceForTesting(ClockFn fn, void* ctx) noexcept;

private:
    class InputCallbackProxy final : public juce::AudioIODeviceCallback {
    public:
        explicit InputCallbackProxy(SplitAudioIODevice& owner) noexcept : owner_(owner) {}
        void audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                              int numInputChannels,
                                              float* const* outputChannelData,
                                              int numOutputChannels,
                                              int numSamples,
                                              const juce::AudioIODeviceCallbackContext& context) override;
        void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
        void audioDeviceStopped() override;
        void audioDeviceError(const juce::String& errorMessage) override;

    private:
        SplitAudioIODevice& owner_;
    };

    class OutputCallbackProxy final : public juce::AudioIODeviceCallback {
    public:
        explicit OutputCallbackProxy(SplitAudioIODevice& owner) noexcept : owner_(owner) {}
        void audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                              int numInputChannels,
                                              float* const* outputChannelData,
                                              int numOutputChannels,
                                              int numSamples,
                                              const juce::AudioIODeviceCallbackContext& context) override;
        void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
        void audioDeviceStopped() override;
        void audioDeviceError(const juce::String& errorMessage) override;

    private:
        SplitAudioIODevice& owner_;
    };

    struct ScopedTransition {
        bool& flag;
        bool previous;
        explicit ScopedTransition(bool& f) noexcept : flag(f), previous(f) { flag = true; }
        ~ScopedTransition() noexcept { flag = previous; }
    };

    void handleInputCallback(const float* const* inputChannelData,
                             int numInputChannels,
                             int numSamples,
                             const juce::AudioIODeviceCallbackContext& context) noexcept;
    void handleOutputCallback(float* const* outputChannelData,
                              int numOutputChannels,
                              int numSamples,
                              const juce::AudioIODeviceCallbackContext& context) noexcept;

    void handleSubdeviceAboutToStart(bool isInput);
    void handleSubdeviceStopped(bool isInput);
    void handleSubdeviceError(bool isInput, const juce::String& errorMessage);

    void handleAsyncUpdate() override;
    void timerCallback() override;
    void reconcileExternalChange();

    void quiesceRtCallbacks() noexcept;
    [[nodiscard]] double pickInitialSampleRate() const;
    [[nodiscard]] static double pickClosestRate(const juce::Array<double>& rates, double target);
    [[nodiscard]] static int pickClosestBufferSize(const juce::Array<int>& sizes, int target);
    [[nodiscard]] static std::int64_t defaultClockNowNs(void* ctx) noexcept;

    std::unique_ptr<juce::AudioIODevice> inputDevice_;
    std::unique_ptr<juce::AudioIODevice> outputDevice_;
    std::function<void()> onExternalReconfigure_;

    InputCallbackProxy inputProxy_;
    OutputCallbackProxy outputProxy_;

    MonotonicClock defaultClock_;
    ClockFn clockFn_ = &SplitAudioIODevice::defaultClockNowNs;
    void* clockCtx_ = nullptr;

    AsyncAudioBridge bridge_;

    // Message-thread configuration state.
    bool isOpen_ = false;
    bool isTransitioning_ = false;
    double currentSampleRate_ = 48000.0;
    double currentOutputSampleRate_ = 48000.0;
    int currentBufferSize_ = 64;
    int currentOutputBufferSize_ = 64;
    int activeOutputChannelCount_ = 0;
    int scratchBlockSize_ = 0;
    juce::BigInteger requestedInputChannels_;
    juce::BigInteger requestedOutputChannels_;
    double requestedSampleRate_ = 0.0;
    int requestedBufferSize_ = 0;
    juce::String lastError_;
    juce::AudioIODeviceCallback* lastActiveCallback_ = nullptr;

    // Pre-allocated RT scratch storage (allocated only in open() on message thread).
    std::vector<float> scratchStorage_;
    std::vector<float*> scratchPtrs_;
    std::vector<const float*> inputSlicePtrs_;

    // Lock-free RT dispatch & quiescing state.
    alignas(core::kCacheLineSize) std::atomic<juce::AudioIODeviceCallback*> activeCallback_ { nullptr };
    alignas(core::kCacheLineSize) std::atomic<int> inputRtInFlight_ { 0 };
    alignas(core::kCacheLineSize) std::atomic<int> outputRtInFlight_ { 0 };

    // Per-stream hardware timestamp discontinuity trackers (single-thread owned by each RT thread).
    std::uint64_t lastInputHostTimeNs_ = 0;
    int lastInputNumSamples_ = 0;
    std::uint64_t lastOutputHostTimeNs_ = 0;
    int lastOutputNumSamples_ = 0;
};

#if defined(_MSC_VER)
#  pragma warning(pop)
#endif
} // namespace choralim::app
