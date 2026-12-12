// SPDX-License-Identifier: GPL-3.0-or-later
//
// ChoralimPluginProcessor — DAW insert (Insert Slot 1, before the amp sim).
//
//  * Reports 0 samples of latency and never writes to channels that carry DAW input, so the track
//    passes through bit-identically.
//  * Channel 0 is tapped as the pristine Dry DI into choralim::core::DualPathRouter (Tap A), with
//    the host's AudioPlayHead (tempo, PPQ, time signature, transport) captured per block in an
//    AudioBlockMetadata record — all without heap allocation, locks, I/O or exceptions.
//
// Threading contract
//  * processBlock                         : host audio thread.
//  * prepareToPlay / releaseResources     : host (never concurrent with processBlock).
//  * parameter setters / getters / state  : any thread (atomics).
//  * getRouter().popTapA*                 : a single consumer. When running inside a real plugin
//    wrapper (VST3 / AU) the processor owns that consumer thread; when constructed directly (unit
//    tests, wrapperType_Undefined) no consumer is started and the caller drains Tap A itself.
#pragma once

#include <choralim/core/audio_block_metadata.hpp>
#include <choralim/core/dual_path_router.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <cstdint>
#include <memory>

class ChoralimPluginProcessor final : public juce::AudioProcessor {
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

    /// Total Tap A samples drained by the processor-owned consumer (0 when none is running).
    [[nodiscard]] std::uint64_t getTapAConsumedSamples() const noexcept;

    /// Incremented whenever host state is restored so open editors push a "state" sync.
    [[nodiscard]] std::uint64_t getStateRevision() const noexcept
    {
        return stateRevision_.load(std::memory_order_acquire);
    }

private:
    class TapAConsumer;

    void startConsumerIfHosted();
    void stopConsumer();

    // Heap-held: the router's cache-line-aligned rings would otherwise over-align the processor.
    // Allocated once in the constructor, never on the audio thread.
    std::unique_ptr<choralim::core::DualPathRouter> router_;
    std::unique_ptr<TapAConsumer> consumer_;
    std::atomic<int> themeIndex_ { 0 }; // 0 = obsidian-amber, 1 = royal-purple
    std::atomic<std::uint64_t> stateRevision_ { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChoralimPluginProcessor)
};
