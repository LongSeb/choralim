// SPDX-License-Identifier: GPL-3.0-or-later

#include "AudioEngine.h"

#include <choralim/core/rt_safety.hpp>

#include <algorithm>
#include <array>
#include <span>

namespace choralim::app {

namespace {

constexpr int kNumInputChannelsNeeded = 1;  // mono Hi-Z / DI input
constexpr int kNumOutputChannelsNeeded = 2; // stereo monitor bus (Tap B)
constexpr int kConsumerStopTimeoutMs = 2000;
constexpr int kConsumerIdleWaitMs = 5;      // 65,536-sample ring = 1.36 s of headroom at 48 kHz
constexpr double kFallbackSampleRate = 48000.0;
constexpr int kFallbackBlockSize = 512;

void clearChannel(float* channel, int numSamples) noexcept
{
    if (channel != nullptr)
        juce::FloatVectorOperations::clear(channel, numSamples);
}

} // namespace

//==============================================================================================
// TapAConsumer — the analysis-worker scaffold. Milestone 1.1 drains Tap A losslessly and keeps
// counters; Milestone 1.2/1.3 hand these samples to calibration and the transcription engine.
//==============================================================================================
class AudioEngine::TapAConsumer final : public juce::Thread {
public:
    explicit TapAConsumer(core::DualPathRouter& router)
        : juce::Thread("Choralim Tap A Consumer"), router_(router)
    {
    }

    ~TapAConsumer() override { stopThread(kConsumerStopTimeoutMs); }

    void run() override
    {
        while (!threadShouldExit()) {
            bool consumedAnything = false;

            core::AudioBlockMetadata metadata;
            while (router_.popTapAMetadata(metadata)) {
                consumedBlocks_.fetch_add(1, std::memory_order_relaxed);
                consumedAnything = true;
            }

            for (;;) {
                const std::size_t popped = router_.popTapASamples(std::span<float>(scratch_));
                if (popped == 0)
                    break;
                consumedSamples_.fetch_add(popped, std::memory_order_relaxed);
                consumedAnything = true;
            }

            if (!consumedAnything)
                wait(kConsumerIdleWaitMs);
        }
    }

    [[nodiscard]] std::uint64_t consumedSamples() const noexcept
    {
        return consumedSamples_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint64_t consumedBlocks() const noexcept
    {
        return consumedBlocks_.load(std::memory_order_relaxed);
    }

private:
    core::DualPathRouter& router_;
    std::array<float, 4096> scratch_ {};
    std::atomic<std::uint64_t> consumedSamples_ { 0 };
    std::atomic<std::uint64_t> consumedBlocks_ { 0 };
};

//==============================================================================================
AudioEngine::AudioEngine()
    : router_(std::make_unique<core::DualPathRouter>()),
      consumer_(std::make_unique<TapAConsumer>(*router_))
{
    // Tap B direct monitoring is opt-in (see header).
    router_->setMonitorPassthroughEnabled(false);
}

AudioEngine::~AudioEngine()
{
    stop();
}

juce::String AudioEngine::start(const juce::XmlElement* savedDeviceState)
{
    stop();

    auto error = deviceManager_.initialise(kNumInputChannelsNeeded,
                                           kNumOutputChannelsNeeded,
                                           savedDeviceState,
                                           true /* selectDefaultDeviceOnFailure */);

    if (savedDeviceState == nullptr)
        selectPreferredWindowsDeviceType();

    // Registering the callback triggers audioDeviceAboutToStart() for an already-open device,
    // which prepares the router and launches the Tap A consumer.
    deviceManager_.addAudioCallback(this);
    callbackRegistered_ = true;

    if (deviceManager_.getCurrentAudioDevice() != nullptr)
        error.clear();
    else if (error.isEmpty())
        error = "No audio device could be opened.";

    return error;
}

void AudioEngine::stop()
{
    if (callbackRegistered_) {
        deviceManager_.removeAudioCallback(this);
        callbackRegistered_ = false;
    }

    deviceManager_.closeAudioDevice();

    if (consumer_ != nullptr)
        consumer_->stopThread(kConsumerStopTimeoutMs);
}

std::unique_ptr<juce::XmlElement> AudioEngine::createDeviceStateXml() const
{
    return deviceManager_.createStateXml();
}

void AudioEngine::selectPreferredWindowsDeviceType()
{
#if JUCE_WINDOWS
    // WASAPI Exclusive is the low-latency default on Windows. If the device refuses exclusive
    // access (another app holds it, unsupported format), fall back to shared-mode WASAPI.
    const juce::String exclusiveType { "Windows Audio (Exclusive Mode)" };
    const juce::String sharedType { "Windows Audio" };

    for (const auto* type : deviceManager_.getAvailableDeviceTypes()) {
        if (type != nullptr && type->getTypeName() == exclusiveType) {
            deviceManager_.setCurrentAudioDeviceType(exclusiveType, true);

            if (deviceManager_.getCurrentAudioDevice() == nullptr)
                deviceManager_.setCurrentAudioDeviceType(sharedType, true);

            return;
        }
    }
#endif
}

//==============================================================================================
// Parameters & telemetry
//==============================================================================================
void AudioEngine::setInputTrimDb(float trimDb) noexcept { router_->setInputTrimDb(trimDb); }
float AudioEngine::getInputTrimDb() const noexcept { return router_->getInputTrimDb(); }

void AudioEngine::setDcFilterEnabled(bool enabled) noexcept { router_->setDcFilterEnabled(enabled); }
bool AudioEngine::isDcFilterEnabled() const noexcept { return router_->isDcFilterEnabled(); }

void AudioEngine::setMonitorEnabled(bool enabled) noexcept { router_->setMonitorPassthroughEnabled(enabled); }
bool AudioEngine::isMonitorEnabled() const noexcept { return router_->isMonitorPassthroughEnabled(); }

void AudioEngine::clearClipFlag() noexcept { router_->clearClipFlag(); }

core::TelemetrySnapshot AudioEngine::getTelemetrySnapshot() const noexcept
{
    return router_->getTelemetrySnapshot();
}

std::uint64_t AudioEngine::getTapAConsumedSamples() const noexcept
{
    return consumer_ != nullptr ? consumer_->consumedSamples() : 0;
}

std::uint64_t AudioEngine::getTapAConsumedBlocks() const noexcept
{
    return consumer_ != nullptr ? consumer_->consumedBlocks() : 0;
}

DeviceStatus AudioEngine::getDeviceStatus() const
{
    DeviceStatus status;

    if (auto* device = deviceManager_.getCurrentAudioDevice()) {
        status.isOpen = device->isOpen();
        status.deviceName = device->getName();
        status.deviceType = device->getTypeName();
        status.sampleRate = device->getCurrentSampleRate();
        status.bufferSize = device->getCurrentBufferSizeSamples();
        status.inputLatencySamples = device->getInputLatencyInSamples();
        status.outputLatencySamples = device->getOutputLatencyInSamples();

        if (status.sampleRate > 0.0) {
            const int roundTripSamples = std::max(status.inputLatencySamples + status.outputLatencySamples,
                                                  2 * status.bufferSize);
            status.latencyMs = 1000.0 * static_cast<double>(roundTripSamples) / status.sampleRate;
        }
    }

    return status;
}

//==============================================================================================
// juce::AudioIODeviceCallback
//==============================================================================================
void AudioEngine::audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                                   int numInputChannels,
                                                   float* const* outputChannelData,
                                                   int numOutputChannels,
                                                   int numSamples,
                                                   const juce::AudioIODeviceCallbackContext& /*context*/)
{
    // RT thread: no allocations, locks, I/O or exceptions past this point.
    // DualPathRouter::processBlock() installs ScopedNoDenormals for the block.
#if defined(CHORALIM_ENABLE_RT_ALLOC_GUARD)
    const core::RTAllocGuard rtAllocGuard;
#endif

    if (numSamples <= 0)
        return;

    const float* dryInput =
        (inputChannelData != nullptr && numInputChannels > 0) ? inputChannelData[0] : nullptr;
    float* monitorLeft =
        (outputChannelData != nullptr && numOutputChannels > 0) ? outputChannelData[0] : nullptr;
    float* monitorRight =
        (outputChannelData != nullptr && numOutputChannels > 1) ? outputChannelData[1] : nullptr;

    core::AudioBlockMetadata metadata; // trivially copyable, stack only
    metadata.sampleRate = sampleRate_.load(std::memory_order_relaxed);
    metadata.numSamples = static_cast<std::uint32_t>(numSamples);

    // A null dryInput is treated as digital silence by the router, so Tap A timing stays
    // continuous and the monitor outputs are always fully written.
    router_->processBlock(dryInput, monitorLeft, monitorRight, static_cast<std::uint32_t>(numSamples), metadata);

    if (outputChannelData != nullptr) {
        for (int channel = 2; channel < numOutputChannels; ++channel)
            clearChannel(outputChannelData[channel], numSamples);
    }
}

void AudioEngine::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    // DualPathRouter::prepare() requires both the audio callback and the consumer to be stopped.
    // The device is not yet running here; park the consumer, prepare, then resume.
    consumer_->stopThread(kConsumerStopTimeoutMs);

    double sampleRate = device != nullptr ? device->getCurrentSampleRate() : kFallbackSampleRate;
    if (!(sampleRate > 0.0))
        sampleRate = kFallbackSampleRate;

    int blockSize = device != nullptr ? device->getCurrentBufferSizeSamples() : kFallbackBlockSize;
    if (blockSize <= 0)
        blockSize = kFallbackBlockSize;

    sampleRate_.store(sampleRate, std::memory_order_relaxed);
    router_->prepare(sampleRate, static_cast<std::uint32_t>(blockSize));

    consumer_->startThread(juce::Thread::Priority::high);
}

void AudioEngine::audioDeviceStopped()
{
    // The consumer keeps idling so already-queued Tap A samples are still drained; it is parked
    // again in audioDeviceAboutToStart() before the router is re-prepared.
}

void AudioEngine::audioDeviceError(const juce::String& errorMessage)
{
    DBG("Choralim audio device error: " << errorMessage);
    juce::ignoreUnused(errorMessage);
}

} // namespace choralim::app
