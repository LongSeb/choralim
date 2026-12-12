// SPDX-License-Identifier: GPL-3.0-or-later
//
// AudioEngine — owns the hardware audio device and the Dry DI split.
//
//   ADC ──► audioDeviceIOCallbackWithContext (RT thread)
//             └─► choralim::core::DualPathRouter::processBlock
//                   ├─► Tap A: lock-free SPSC ring ──► TapAConsumer thread (analysis worker)
//                   └─► Tap B: direct monitor to output channels 0/1 (opt-in, default off)
//
// Threading contract
//  * audioDeviceIOCallbackWithContext : RT audio thread. Zero allocations, locks, I/O, exceptions.
//  * start / stop / getDeviceStatus / createDeviceStateXml : message thread.
//  * parameter setters / getters / telemetry : any thread (atomics inside DualPathRouter).
#pragma once

#include <choralim/core/audio_block_metadata.hpp>
#include <choralim/core/dual_path_router.hpp>

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>
#include <cstdint>
#include <memory>

namespace choralim::app {

/// Snapshot of the open audio device, queried on the message thread.
struct DeviceStatus {
    juce::String deviceName;
    juce::String deviceType;
    double sampleRate = 0.0;
    int bufferSize = 0;
    int inputLatencySamples = 0;
    int outputLatencySamples = 0;
    /// Estimated monitoring round trip: reported device latencies, never less than
    /// one input plus one output buffer.
    double latencyMs = 0.0;
    bool isOpen = false;
};

class AudioEngine final : private juce::AudioIODeviceCallback {
public:
    AudioEngine();
    ~AudioEngine() override;

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    /// Opens the audio device (restoring savedDeviceState when provided) and registers the RT
    /// callback. On Windows the first launch prefers WASAPI Exclusive and falls back to shared
    /// WASAPI. Returns an empty string on success, otherwise a human-readable error.
    juce::String start(const juce::XmlElement* savedDeviceState);

    /// Unregisters the RT callback, closes the device and stops the Tap A consumer.
    void stop();

    [[nodiscard]] std::unique_ptr<juce::XmlElement> createDeviceStateXml() const;

    // ---- Parameters (any thread) ------------------------------------------------------------
    void setInputTrimDb(float trimDb) noexcept;
    [[nodiscard]] float getInputTrimDb() const noexcept;

    void setDcFilterEnabled(bool enabled) noexcept;
    [[nodiscard]] bool isDcFilterEnabled() const noexcept;

    /// Tap B direct monitor of the conditioned DI on output channels 0/1. Off by default so a
    /// laptop's built-in mic and speakers can never form a feedback loop on first launch.
    void setMonitorEnabled(bool enabled) noexcept;
    [[nodiscard]] bool isMonitorEnabled() const noexcept;

    void clearClipFlag() noexcept;

    // ---- Telemetry ----------------------------------------------------------------------------
    [[nodiscard]] core::TelemetrySnapshot getTelemetrySnapshot() const noexcept;
    [[nodiscard]] std::uint64_t getTapAConsumedSamples() const noexcept;
    [[nodiscard]] std::uint64_t getTapAConsumedBlocks() const noexcept;

    /// Message thread only.
    [[nodiscard]] DeviceStatus getDeviceStatus() const;

    [[nodiscard]] juce::AudioDeviceManager& getDeviceManager() noexcept { return deviceManager_; }

private:
    class TapAConsumer;

    // juce::AudioIODeviceCallback
    void audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                          int numInputChannels,
                                          float* const* outputChannelData,
                                          int numOutputChannels,
                                          int numSamples,
                                          const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;
    void audioDeviceError(const juce::String& errorMessage) override;

    void selectPreferredWindowsDeviceType();

    juce::AudioDeviceManager deviceManager_;
    // Heap-held: the router's cache-line-aligned rings would otherwise over-align (and pad)
    // every class that embeds the engine. Allocated once, before any audio callback.
    std::unique_ptr<core::DualPathRouter> router_;
    std::unique_ptr<TapAConsumer> consumer_;

    // Written in audioDeviceAboutToStart, read on the RT thread.
    std::atomic<double> sampleRate_ { 48000.0 };
    bool callbackRegistered_ = false;
};

} // namespace choralim::app
