// SPDX-License-Identifier: GPL-3.0-or-later
//
// ChoralimPluginProcessor — DAW insert (Insert Slot 1, before the amp sim).
//
//  * Reports 0 samples of latency and never writes to channels that carry DAW input, so the track
//    passes through bit-identically.
//  * Live calibration uses Tap A only while explicitly open. Recording takes
//    the selected raw input before trim and DC filtering. Neither path is
//    enabled by default. Only the host transport is observed while idle.
//
// Threading contract
//  * processBlock                         : host audio thread.
//  * prepareToPlay / releaseResources     : host (never concurrent with processBlock).
//  * parameter setters / getters / state  : any thread (atomics).
//  * getRouter().popTapA*                 : a single consumer. When running inside a real plugin
//    wrapper (VST3 / AU) the processor owns that consumer (shell::TapAWorker, the calibration
//    worker); when constructed directly (unit tests, wrapperType_Undefined) no worker is started
//    and the caller drains Tap A itself.
//  * CalibrationHost (profile id / options) : message thread or host state thread (locked).
//
// DAW project state (getStateInformation) embeds the active calibrated profile JSON, so a session
// recalls exactly the calibration it was tracked with even if the shared profile file on disk was
// later re-calibrated or deleted. setStateInformation prefers that embedded profile, falls back to
// the saved profile id on disk, and otherwise resets to an uncalibrated session with no id.
#pragma once

#include "PluginTake.h"
#include "TrackGate.h"

#include <choralim/core/audio_block_metadata.hpp>
#include <choralim/core/calibration_session.hpp>
#include <choralim/core/dual_path_router.hpp>
#include <choralim/shell/CalibrationHost.h>

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <cstdint>
#include <memory>

namespace choralim::shell {
class TapAWorker;
}

class ChoralimPluginProcessor final : public juce::AudioProcessor, public choralim::shell::CalibrationHost {
public:
    static constexpr const char* kThemeObsidianAmber = "obsidian-amber";
    static constexpr const char* kThemeRoyalPurple = "royal-purple";

    ChoralimPluginProcessor();
    ~ChoralimPluginProcessor() override;

    // ---- juce::AudioProcessor -------------------------------------------------------------
    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;
    using juce::AudioProcessor::processBlock;
    void processBlockBypassed(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlockBypassed;
    void reset() override;
    void setNonRealtime(bool offline) noexcept override;

    bool armTake(bool requireTrack = true);
    bool requiresTrack() const noexcept { return (consent_.load() & 1u) != 0; }
    void finishTake() noexcept { take_.finish(); }
    void clearTake() { take_.clear(); }
    [[nodiscard]] PluginTake::Snapshot getTake() const { return take_.snapshot(); }
    void setCalibrationListening(bool listen) noexcept { calibrationListening_.store(listen); }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override;
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int /*index*/) override {}
    const juce::String getProgramName(int /*index*/) override { return {}; }
    void changeProgramName(int /*index*/, const juce::String& /*newName*/) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // ---- Choralim ---------------------------------------------------------------------------
    [[nodiscard]] choralim::core::DualPathRouter& getRouter() noexcept { return *router_; }
    [[nodiscard]] const choralim::core::DualPathRouter& getRouter() const noexcept { return *router_; }

    [[nodiscard]] choralim::core::CalibrationSession& getCalibrationSession() noexcept { return *calibrationSession_; }
    [[nodiscard]] const choralim::core::CalibrationSession& getCalibrationSession() const noexcept
    {
        return *calibrationSession_;
    }

    [[nodiscard]] choralim::core::TelemetrySnapshot getTelemetrySnapshot() const noexcept;

    void setInputTrimDb(float trimDb) noexcept;
    [[nodiscard]] float getInputTrimDb() const noexcept;

    /// 20 Hz DC-blocking HPF on Tap A only. Off by default in the plugin so Tap A is the
    /// untouched DAW signal; the DAW track itself is never filtered either way.
    void setDcFilterEnabled(bool enabled) noexcept;
    [[nodiscard]] bool isDcFilterEnabled() const noexcept;

    void clearClipFlag() noexcept;

    /// Accepts "obsidian-amber" or "royal-purple"; anything else is ignored.
    void setTheme(const juce::String& theme) noexcept;
    [[nodiscard]] juce::String getTheme() const;

    /// 0-based DAW input channel. Changing it ends an active take.
    void setTapAInputChannel(int channelIndex) noexcept;
    [[nodiscard]] int getTapAInputChannel() const noexcept;

    // ---- choralim::shell::CalibrationHost (message / state threads) -------------------------
    choralim::core::CalibrationSession& calibrationSession() override { return *calibrationSession_; }

    /// Associated guitar profile ID persisted in DAW project state.
    void setActiveProfileId(const juce::String& profileId) override;
    [[nodiscard]] juce::String getActiveProfileId() const override;

    [[nodiscard]] choralim::shell::CalibrationOptions getCalibrationOptions() const override;
    void setCalibrationOptions(const choralim::shell::CalibrationOptions& options) override;

    /// Total Tap A samples drained by the processor-owned worker (0 when none is running).
    [[nodiscard]] std::uint64_t getTapAConsumedSamples() const noexcept;

    /// True while the processor-owned calibration worker thread is running.
    [[nodiscard]] bool isAnalysisWorkerRunning() const noexcept;

    /// Host transport from the latest callback, independent of the calibration ring.
    struct HostTransport {
        double bpm = 0.0;
        bool isPlaying = false;
        bool isRecording = false;
        bool known = false;
        bool bypassed = false;
    };
    [[nodiscard]] HostTransport getLastHostTransport() const noexcept;

    /// Incremented whenever host state is restored so open editors push a "state" sync.
    [[nodiscard]] std::uint64_t getStateRevision() const noexcept
    {
        return stateRevision_.load(std::memory_order_acquire);
    }

private:
    void startWorkerIfHosted();
    void stopWorker();

    // Heap-held: the router's cache-line-aligned rings would otherwise over-align the processor.
    // Allocated once in the constructor, never on the audio thread.
    std::unique_ptr<choralim::core::DualPathRouter> router_;
    std::unique_ptr<choralim::core::CalibrationSession> calibrationSession_;
    std::atomic<double> sampleRate_ { 48000.0 };
    std::atomic<int> themeIndex_ { 0 }; // 0 = obsidian-amber, 1 = royal-purple
    std::atomic<std::uint64_t> stateRevision_ { 0 };
    std::atomic<int> tapAInputChannel_ { 0 };
    std::atomic<bool> calibrationListening_ { false };
    std::atomic<double> hostBpm_ { 0 };
    enum class Transport { unknown, bypassed, stopped, playing, recording };
    std::atomic<Transport> transport_ { Transport::unknown };
    PluginTake take_;
    juce::AudioParameterFloat* trackSignal_ = nullptr; // owned by AudioProcessor
    TrackGate trackGate_;
    std::atomic<std::uint64_t> consent_{1}; // new generation on each arm, bit 0 requires track pulses

    // Message / state-serialization threads only (never touched from processBlock).
    mutable juce::CriticalSection profileStateLock_;
    juce::String activeProfileId_;
    choralim::shell::CalibrationOptions calibrationOptions_;

    // Declared after router_, calibrationSession_ and sampleRate_ so destruction stops the
    // worker thread before those references go out of scope.
    std::unique_ptr<choralim::shell::TapAWorker> worker_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChoralimPluginProcessor)
};
