// SPDX-License-Identifier: GPL-3.0-or-later
//
// AudioEngine — owns the hardware audio device and the Dry DI split.
//
//   ADC ──► audioDeviceIOCallbackWithContext (RT thread)
//             ├─► choralim::core::DualPathRouter::processBlock
//             │     ├─► Tap A capture hook ──► conditioned mono DI scratch
//             │     ├─► Tap A: lock-free SPSC ring ──► shell::TapAWorker (calibration worker)
//             │     └─► Tap B: direct monitor to output channels 0/1 (opt-in, default off)
//             ├─► Tap B live monitor (CHORALIM_WITH_MONITOR): conditioned DI ──► MonitorHostClient
//             │     ──► crash-isolated choralim-plugin-host (VST3) ──► wet stereo replaces the
//             │     dry passthrough on outputs 0/1. Only while monitoring is enabled; any worker
//             │     failure, bypass or reconfigure falls back to the dry passthrough.
//             ├─► TakeTransport::processCapture (dry DI plus optional aligned stereo return)
//             └─► TakeTransport::processPlayback (additive take playback and metronome)
//
// Threading contract
//  * audioDeviceIOCallbackWithContext : RT audio thread. Zero allocations, locks, I/O, exceptions.
//  * start / stop / getDeviceStatus / createDeviceStateXml / setInputChannelIndex /
//    applyAudioConfig / getAudioDevicesJson : message thread.
//  * loadMonitorPlugin / unloadMonitorPlugin / bypassMonitorPlugin / showMonitorPluginEditor /
//    monitorPluginState : message thread.
//  * other parameter setters / getters / telemetry : any thread (atomics).
//
// Selected input: the user picks a 0-based *hardware* input channel. JUCE hands the RT callback
// only the active channels, compacted, so the engine maps hardware index -> callback slot on the
// message thread (and in audioDeviceAboutToStart) and publishes the slot through an atomic.
#pragma once

#include "TakeTransport.h"

#include <choralim/core/audio_block_metadata.hpp>
#include <choralim/core/calibration_session.hpp>
#include <choralim/core/dual_path_router.hpp>
#include <choralim/shell/TapAWorker.h>

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>
#include <cstdint>
#include <memory>

namespace choralim::app {

class MonitorHostClient;
struct MonitorCapture;

/// Snapshot of the open audio device, queried on the message thread.
struct DeviceStatus {
    juce::String deviceName;
    juce::String deviceType;
    juce::String inputDeviceName;
    juce::String outputDeviceName;
    int inputChannelIndex = 0;
    juce::String inputChannelName;
    int numInputChannels = 0;
    /// False when the selected hardware channel is not streaming (Tap A then receives silence).
    bool inputChannelActive = false;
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

    /// 0-based hardware Hi-Z / DI input channel index. Message thread only.
    void setInputChannelIndex(int channelIndex);
    [[nodiscard]] int getInputChannelIndex() const noexcept;

    // ---- Calibration --------------------------------------------------------------------------
    [[nodiscard]] core::CalibrationSession& getCalibrationSession() noexcept { return *calibrationSession_; }
    [[nodiscard]] const core::CalibrationSession& getCalibrationSession() const noexcept { return *calibrationSession_; }

    // ---- Take transport -----------------------------------------------------------------------
    [[nodiscard]] TakeTransport& takeTransport() noexcept { return *takeTransport_; }
    [[nodiscard]] const TakeTransport& takeTransport() const noexcept { return *takeTransport_; }

    // ---- Telemetry ----------------------------------------------------------------------------
    [[nodiscard]] core::TelemetrySnapshot getTelemetrySnapshot() const noexcept;
    [[nodiscard]] std::uint64_t getTapAConsumedSamples() const noexcept;
    [[nodiscard]] std::uint64_t getTapAConsumedBlocks() const noexcept;
    [[nodiscard]] shell::TapAWorker::Stats getWorkerStats() const noexcept;

    /// Message thread only.
    [[nodiscard]] DeviceStatus getDeviceStatus() const;

    /// Message thread only. Enumerates available audio device types, devices, input channels,
    /// sample rates and buffer sizes as a JSON-serializable juce::var object. When queryDeviceType
    /// names an available driver other than the active one, its input/output device lists are
    /// returned instead (without switching), so the UI can offer devices before applying a driver.
    [[nodiscard]] juce::var getAudioDevicesJson(const juce::String& queryDeviceType = {});

    /// Message thread only. Switches audio device type/devices/input channel/sample rate/buffer
    /// size. Returns an empty string on success or a human-readable error message on failure.
    juce::String applyAudioConfig(const juce::String& deviceType,
                                  const juce::String& inputDevice,
                                  const juce::String& outputDevice,
                                  int inputChannelIndex,
                                  double sampleRate,
                                  int bufferSize);

    [[nodiscard]] juce::AudioDeviceManager& getDeviceManager() noexcept { return deviceManager_; }

    // ---- Tap B live monitor effect chain (message thread) -------------------------------------
    /// Appends an explicit VST3 path to the crash-isolated choralim-plugin-host chain (up to 6
    /// serial slots). The wet signal is heard only while setMonitorEnabled(true); the monitor mute
    /// always wins.
    void loadMonitorPlugin(const juce::File& path);
    /// Removes all loaded effects from the chain.
    void unloadMonitorPlugin();
    /// Removes a single effect by zero-based slot index without resetting other slots.
    void unloadMonitorPlugin(int slotIndex);
    /// Sets global monitor chain bypass (Ctrl+Shift+B), preserving per-slot bypass states.
    void bypassMonitorPlugin(bool bypassed);
    /// Sets per-slot bypass for a single zero-based slot index.
    void bypassMonitorPluginSlot(int slotIndex, bool bypassed);
    /// Opens the native editor window for zero-based `slotIndex` (defaults to 0).
    void showMonitorPluginEditor(int slotIndex = 0);
    /// Moves the effect at zero-based `fromIndex` to `toIndex` without losing plugin state.
    void moveMonitorPlugin(int fromIndex, int toIndex);
    /// Clears any non-fatal monitor error without unloading loaded slots.
    void clearMonitorError();
    void resetMonitorEffects();
    [[nodiscard]] int monitorPluginSlotCount() const noexcept;
    /// {status:'empty'|'loading'|'active'|'error', name, path, bypassed, pipelineSamples,
    ///  latencySamples, error, editorVisible, lateBlocks, processedBlocks,
    ///  maxSlots:6, slots:[{name, path, bypassed, latencySamples, editorVisible}]}
    [[nodiscard]] juce::var monitorPluginState() const;
    [[nodiscard]] double monitorInsertDelayMs() const noexcept;

private:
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
    void applyPreferredLowLatencyBuffer(bool treatAsChosenDevice);
    void ensureMultiChannelInputsOpen(bool treatAsChosenDevice);
    /// Recomputes inputSlot_ from the device's active input channels.
    void updateInputSlot(juce::AudioIODevice* device, bool notifyTransport = true) noexcept;

    juce::AudioDeviceManager deviceManager_;
    // Heap-held: the router's cache-line-aligned rings (and TakeTransport's padded atomics)
    // would otherwise over-align (and pad) every class that embeds the engine. Allocated once,
    // before any audio callback.
    std::unique_ptr<core::DualPathRouter> router_;
    std::unique_ptr<core::CalibrationSession> calibrationSession_;
    std::unique_ptr<TakeTransport> takeTransport_;

    // Written on the message thread / audioDeviceAboutToStart, read on the RT & consumer threads.
    std::atomic<double> sampleRate_ { 48000.0 };
    std::atomic<int> inputChannelIndex_ { 0 };  // hardware channel chosen by the user
    std::atomic<int> inputSlot_ { 0 };          // its index in the RT callback's array, -1 = inactive

    // Declared after router_, calibrationSession_ and sampleRate_ so destruction stops the
    // worker thread before those references go out of scope.
    std::unique_ptr<shell::TapAWorker> worker_;

    // Tap B live monitor. monitorScratch_ receives the conditioned DI from the Tap A capture hook
    // (allocated once, kMonitorScratchSamples floats) so the effect hears exactly what Tap A
    // records, independent of the monitor passthrough mute.
#if CHORALIM_WITH_MONITOR
    std::unique_ptr<MonitorHostClient> monitor_;
    std::unique_ptr<MonitorCapture> monitorCapture_;
#endif
    std::unique_ptr<float[]> monitorScratch_;
    bool callbackRegistered_ = false;
};

} // namespace choralim::app
