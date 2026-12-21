// SPDX-License-Identifier: GPL-3.0-or-later

#include "AudioEngine.h"
#include "AudioRoutingPolicy.h"
#include "CoreAudioRouting.h"
#include "MonitorHostClient.h"
#include "TakeProject.h"

#include <choralim/core/rt_safety.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <vector>

namespace choralim::app {

namespace {

constexpr int kMaxInputChannelsNeeded = 32;  // expose all hardware inputs so user can pick any Hi-Z channel
constexpr int kNumOutputChannelsNeeded = 2;  // stereo monitor bus (Tap B)
constexpr double kFallbackSampleRate = 48000.0;
constexpr int kFallbackBlockSize = 512;
/// Matches choralim::host::kMonitorMaxBlockSamples; larger device blocks keep the dry monitor.
constexpr std::size_t kMonitorScratchSamples = 8192;

void clearChannel(float* channel, int numSamples) noexcept
{
    if (channel != nullptr)
        juce::FloatVectorOperations::clear(channel, numSamples);
}

} // namespace

//==============================================================================================
AudioEngine::AudioEngine()
    : router_(std::make_unique<core::DualPathRouter>()),
      calibrationSession_(std::make_unique<core::CalibrationSession>()),
      takeTransport_(std::make_unique<TakeTransport>()),
      worker_(std::make_unique<shell::TapAWorker>("Choralim Calibration Worker",
                                                  *router_,
                                                  *calibrationSession_,
                                                  sampleRate_)),
      monitorScratch_(std::make_unique<float[]>(kMonitorScratchSamples))
{
#if CHORALIM_WITH_MONITOR
    monitor_ = std::make_unique<MonitorHostClient>();
    monitorCapture_ = std::make_unique<MonitorCapture>();
#endif
#if JUCE_MAC
    // Register our project-owned CoreAudio routing type before any AudioDeviceManager scan so
    // split devices (distinct physical AudioDeviceIDs) always get continuous drift compensation
    // and low-latency buffer defaults without modifying JUCE.
    deviceManager_.addAudioDeviceType(createCoreAudioRoutingDeviceType());
#endif
    // Device is not open until start() succeeds and audioDeviceAboutToStart() runs.
    takeTransport_->onDeviceStopped();
    // Tap B direct monitoring is opt-in (see header).
    router_->setMonitorPassthroughEnabled(false);
}

AudioEngine::~AudioEngine()
{
    stop();
    // The RT callback is unregistered; shut the monitor helper down before the scratch buffer.
#if CHORALIM_WITH_MONITOR
    monitor_.reset();
#endif
}

juce::String AudioEngine::start(const juce::XmlElement* savedDeviceState)
{
    stop();

    auto error = deviceManager_.initialise(kMaxInputChannelsNeeded,
                                           kNumOutputChannelsNeeded,
                                           savedDeviceState,
                                           true /* selectDefaultDeviceOnFailure */);

    if (savedDeviceState == nullptr) {
        selectPreferredWindowsDeviceType();
        applyPreferredLowLatencyBuffer(false);
    }

    ensureMultiChannelInputsOpen(savedDeviceState != nullptr);
    updateInputSlot(deviceManager_.getCurrentAudioDevice());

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

    if (takeTransport_ != nullptr)
        takeTransport_->onDeviceStopped();

    if (worker_ != nullptr)
        worker_->stop();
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

void AudioEngine::applyPreferredLowLatencyBuffer(bool treatAsChosenDevice)
{
    auto* device = deviceManager_.getCurrentAudioDevice();
    if (device == nullptr)
        return;

    const auto sizes = device->getAvailableBufferSizes();
    if (sizes.isEmpty())
        return;

    std::vector<int> available;
    available.reserve(static_cast<std::size_t>(sizes.size()));
    for (const int s : sizes)
        available.push_back(s);

    const int preferred = choosePreferredLowLatencyBufferSize(available, device->getCurrentSampleRate());
    if (preferred <= 0 || preferred == device->getCurrentBufferSizeSamples())
        return;

    auto setup = deviceManager_.getAudioDeviceSetup();
    setup.bufferSize = preferred;
    (void) deviceManager_.setAudioDeviceSetup(setup, treatAsChosenDevice);
}

void AudioEngine::ensureMultiChannelInputsOpen(bool treatAsChosenDevice)
{
    auto* device = deviceManager_.getCurrentAudioDevice();
    if (device == nullptr)
        return;

    const int totalInputs = device->getInputChannelNames().size();
    const int desiredInputs = std::min(totalInputs, kMaxInputChannelsNeeded);
    if (desiredInputs <= 1)
        return;

    const auto active = device->getActiveInputChannels();
    bool allContiguousActive = true;
    for (int ch = 0; ch < desiredInputs; ++ch) {
        if (!active[ch]) {
            allContiguousActive = false;
            break;
        }
    }

    if (!allContiguousActive) {
        auto setup = deviceManager_.getAudioDeviceSetup();
        setup.useDefaultInputChannels = false;
        setup.inputChannels.clear();
        setup.inputChannels.setRange(0, desiredInputs, true);
        (void) deviceManager_.setAudioDeviceSetup(setup, treatAsChosenDevice);
    }
}

void AudioEngine::updateInputSlot(juce::AudioIODevice* device, bool notifyTransport) noexcept
{
    if (device == nullptr) {
        inputSlot_.store(-1, std::memory_order_relaxed);
        if (notifyTransport && takeTransport_ != nullptr)
            takeTransport_->setInputConnected(false);
        return;
    }

    // The RT callback receives only the active input channels, in ascending hardware order.
    const auto active = device->getActiveInputChannels();
    const int selected = inputChannelIndex_.load(std::memory_order_relaxed);
    if (!active[selected]) {
        inputSlot_.store(-1, std::memory_order_relaxed);
        if (notifyTransport && takeTransport_ != nullptr)
            takeTransport_->setInputConnected(false);
        return;
    }

    int slot = 0;
    for (int ch = 0; ch < selected; ++ch) {
        if (active[ch])
            ++slot;
    }
    inputSlot_.store(slot, std::memory_order_relaxed);
    if (notifyTransport && takeTransport_ != nullptr)
        takeTransport_->setInputConnected(true);
}

//==============================================================================================
// Parameters & telemetry
//==============================================================================================
void AudioEngine::setInputTrimDb(float trimDb) noexcept { router_->setInputTrimDb(trimDb); }
float AudioEngine::getInputTrimDb() const noexcept { return router_->getInputTrimDb(); }

void AudioEngine::setDcFilterEnabled(bool enabled) noexcept { router_->setDcFilterEnabled(enabled); }
bool AudioEngine::isDcFilterEnabled() const noexcept { return router_->isDcFilterEnabled(); }

void AudioEngine::setMonitorEnabled(bool enabled) noexcept
{
    router_->setMonitorPassthroughEnabled(enabled);
#if CHORALIM_WITH_MONITOR
    takeTransport_->setWetCaptureLimit(enabled ? TakeSet::kMaxTotalAudioBytes / (3 * sizeof(float)) : 0);
    if (!enabled) monitor_->resetPipeline();
#endif
}
bool AudioEngine::isMonitorEnabled() const noexcept { return router_->isMonitorPassthroughEnabled(); }

void AudioEngine::clearClipFlag() noexcept { router_->clearClipFlag(); }

void AudioEngine::setInputChannelIndex(int channelIndex)
{
    inputChannelIndex_.store(std::max(0, channelIndex), std::memory_order_relaxed);
    updateInputSlot(deviceManager_.getCurrentAudioDevice());
}

int AudioEngine::getInputChannelIndex() const noexcept
{
    return inputChannelIndex_.load(std::memory_order_relaxed);
}

core::TelemetrySnapshot AudioEngine::getTelemetrySnapshot() const noexcept
{
    return router_->getTelemetrySnapshot();
}

shell::TapAWorker::Stats AudioEngine::getWorkerStats() const noexcept
{
    return worker_ != nullptr ? worker_->getStats() : shell::TapAWorker::Stats {};
}

//==============================================================================================
// Tap B live monitor effect chain (message thread)
//==============================================================================================
void AudioEngine::loadMonitorPlugin(const juce::File& path)
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        monitor_->load(path);
#else
    juce::ignoreUnused(path);
#endif
}

void AudioEngine::unloadMonitorPlugin()
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        monitor_->unload();
#endif
}

void AudioEngine::unloadMonitorPlugin(int slotIndex)
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        monitor_->unloadSlot(slotIndex);
#else
    juce::ignoreUnused(slotIndex);
#endif
}

void AudioEngine::bypassMonitorPlugin(bool bypassed)
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        monitor_->setBypassed(bypassed);
#else
    juce::ignoreUnused(bypassed);
#endif
}

void AudioEngine::bypassMonitorPluginSlot(int slotIndex, bool bypassed)
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        monitor_->setSlotBypassed(slotIndex, bypassed);
#else
    juce::ignoreUnused(slotIndex, bypassed);
#endif
}

void AudioEngine::showMonitorPluginEditor(int slotIndex)
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        monitor_->showEditor(slotIndex);
#else
    juce::ignoreUnused(slotIndex);
#endif
}

void AudioEngine::moveMonitorPlugin(int fromIndex, int toIndex)
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        monitor_->moveSlot(fromIndex, toIndex);
#else
    juce::ignoreUnused(fromIndex, toIndex);
#endif
}

void AudioEngine::resetMonitorEffects()
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        monitor_->resetEffects();
#endif
}

void AudioEngine::clearMonitorError()
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        monitor_->clearError();
#endif
}

int AudioEngine::monitorPluginSlotCount() const noexcept
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        return monitor_->slotCount();
#endif
    return 0;
}

double AudioEngine::monitorInsertDelayMs() const noexcept
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ && isMonitorEnabled())
        return monitor_->insertDelayMs();
#endif
    return 0.0;
}

juce::var AudioEngine::monitorPluginState() const
{
#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        return monitor_->state();
#endif
    auto* obj = new juce::DynamicObject();
    const juce::var result(obj);
    obj->setProperty("status", "error");
    obj->setProperty("name", juce::String {});
    obj->setProperty("path", juce::String {});
    obj->setProperty("bypassed", false);
    obj->setProperty("pipelineSamples", 0);
    obj->setProperty("latencySamples", 0);
    obj->setProperty("editorVisible", false);
    obj->setProperty("maxSlots", 6);
    obj->setProperty("slots", juce::Array<juce::var> {});
    obj->setProperty("error", "This build of Choralim does not include the monitor effect host.");
    return result;
}

std::uint64_t AudioEngine::getTapAConsumedSamples() const noexcept
{
    return getWorkerStats().consumedSamples;
}

std::uint64_t AudioEngine::getTapAConsumedBlocks() const noexcept
{
    return getWorkerStats().consumedBlocks;
}

DeviceStatus AudioEngine::getDeviceStatus() const
{
    DeviceStatus status;
    const auto setup = deviceManager_.getAudioDeviceSetup();
    status.inputDeviceName = setup.inputDeviceName;
    status.outputDeviceName = setup.outputDeviceName;

    if (auto* device = deviceManager_.getCurrentAudioDevice()) {
        status.isOpen = device->isOpen();
        status.deviceName = device->getName();
        status.deviceType = device->getTypeName();
        status.sampleRate = device->getCurrentSampleRate();
        status.bufferSize = device->getCurrentBufferSizeSamples();
        status.inputLatencySamples = device->getInputLatencyInSamples();
        status.outputLatencySamples = device->getOutputLatencyInSamples();

        const auto inputChannelNames = device->getInputChannelNames();
        status.numInputChannels = inputChannelNames.size();
        status.inputChannelIndex = inputChannelIndex_.load(std::memory_order_relaxed);
        if (juce::isPositiveAndBelow(status.inputChannelIndex, inputChannelNames.size()))
            status.inputChannelName = inputChannelNames[status.inputChannelIndex];
        status.inputChannelActive = status.isOpen && inputSlot_.load(std::memory_order_relaxed) >= 0;

        if (status.inputDeviceName.isEmpty() && !inputChannelNames.isEmpty())
            status.inputDeviceName = device->getName();
        if (status.outputDeviceName.isEmpty() && !device->getOutputChannelNames().isEmpty())
            status.outputDeviceName = device->getName();

        if (status.sampleRate > 0.0) {
            const bool hasInput = !device->getActiveInputChannels().isZero();
            const bool hasOutput = !device->getActiveOutputChannels().isZero();
            const int roundTripSamples = computeRoundTripLatencySamples(
                status.inputLatencySamples,
                status.outputLatencySamples,
                status.bufferSize,
                hasInput,
                hasOutput);
            status.latencyMs = 1000.0 * static_cast<double>(roundTripSamples) / status.sampleRate;
        }
    }

    return status;
}

juce::var AudioEngine::getAudioDevicesJson(const juce::String& queryDeviceType)
{
    juce::DynamicObject::Ptr obj { new juce::DynamicObject() };

    juce::Array<juce::var> deviceTypes;
    for (const auto* type : deviceManager_.getAvailableDeviceTypes()) {
        if (type != nullptr)
            deviceTypes.add(type->getTypeName());
    }

    juce::AudioIODeviceType* listedType = deviceManager_.getCurrentDeviceTypeObject();
    if (queryDeviceType.isNotEmpty()) {
        for (auto* type : deviceManager_.getAvailableDeviceTypes()) {
            if (type != nullptr && type->getTypeName() == queryDeviceType) {
                listedType = type;
                break;
            }
        }
    }

    juce::Array<juce::var> inputDevices;
    juce::Array<juce::var> outputDevices;
    if (listedType != nullptr) {
        listedType->scanForDevices();
        for (const auto& name : listedType->getDeviceNames(true))
            inputDevices.add(name);
        for (const auto& name : listedType->getDeviceNames(false))
            outputDevices.add(name);
    }

    const auto setup = deviceManager_.getAudioDeviceSetup();
    auto* device = deviceManager_.getCurrentAudioDevice();

    juce::String currentDeviceType = deviceManager_.getCurrentAudioDeviceType();
    if (currentDeviceType.isEmpty() && device != nullptr)
        currentDeviceType = device->getTypeName();

    juce::String currentInputDevice = setup.inputDeviceName;
    juce::String currentOutputDevice = setup.outputDeviceName;
    if (device != nullptr) {
        if (currentInputDevice.isEmpty() && !device->getInputChannelNames().isEmpty())
            currentInputDevice = device->getName();
        if (currentOutputDevice.isEmpty() && !device->getOutputChannelNames().isEmpty())
            currentOutputDevice = device->getName();
    }

    juce::Array<juce::var> inputChannels;
    juce::Array<juce::var> sampleRates;
    juce::Array<juce::var> bufferSizes;
    double currentSampleRate = setup.sampleRate;
    int currentBufferSize = setup.bufferSize;

    if (device != nullptr) {
        for (const auto& chName : device->getInputChannelNames())
            inputChannels.add(chName);
        for (const double sr : device->getAvailableSampleRates())
            sampleRates.add(sr);
        for (const int bs : device->getAvailableBufferSizes())
            bufferSizes.add(bs);

        currentSampleRate = device->getCurrentSampleRate();
        currentBufferSize = device->getCurrentBufferSizeSamples();
    }

    const int selectedChannel = inputChannelIndex_.load(std::memory_order_relaxed);

    obj->setProperty("deviceTypes", deviceTypes);
    obj->setProperty("currentDeviceType", currentDeviceType);
    obj->setProperty("inputDevices", inputDevices);
    obj->setProperty("outputDevices", outputDevices);
    obj->setProperty("currentInputDevice", currentInputDevice);
    obj->setProperty("currentOutputDevice", currentOutputDevice);
    obj->setProperty("inputChannels", inputChannels);
    obj->setProperty("currentInputChannel", selectedChannel);
    obj->setProperty("inputChannelActive", device != nullptr && inputSlot_.load(std::memory_order_relaxed) >= 0);
    obj->setProperty("sampleRates", sampleRates);
    obj->setProperty("currentSampleRate", currentSampleRate);
    obj->setProperty("bufferSizes", bufferSizes);
    obj->setProperty("currentBufferSize", currentBufferSize);
    obj->setProperty("queriedDeviceType", listedType != nullptr ? listedType->getTypeName() : juce::String {});
    obj->setProperty("mode", "standalone");

    return juce::var { obj.get() };
}

juce::String AudioEngine::applyAudioConfig(const juce::String& deviceType,
                                           const juce::String& inputDevice,
                                           const juce::String& outputDevice,
                                           int inputChannelIndex,
                                           double sampleRate,
                                           int bufferSize)
{
    const int sanitizedChannel = std::max(0, inputChannelIndex);
    bool typeChanged = false;

    if (deviceType.isNotEmpty() && deviceType != deviceManager_.getCurrentAudioDeviceType()) {
        bool foundType = false;
        for (const auto* type : deviceManager_.getAvailableDeviceTypes()) {
            if (type != nullptr && type->getTypeName() == deviceType) {
                foundType = true;
                break;
            }
        }
        if (!foundType)
            return "Audio device type not available: " + deviceType;

        deviceManager_.setCurrentAudioDeviceType(deviceType, true);
        typeChanged = true;
    }

    auto* currentType = deviceManager_.getCurrentDeviceTypeObject();
    juce::StringArray availableInputs;
    juce::StringArray availableOutputs;
    if (currentType != nullptr) {
        currentType->scanForDevices();
        availableInputs = currentType->getDeviceNames(true);
        availableOutputs = currentType->getDeviceNames(false);
    }

    const auto currentSetup = deviceManager_.getAudioDeviceSetup();
    auto nextSetup = currentSetup;

    if (inputDevice.isNotEmpty()) {
        if (availableInputs.isEmpty() || availableInputs.contains(inputDevice))
            nextSetup.inputDeviceName = inputDevice;
        else if (!typeChanged)
            return "Input device not available: " + inputDevice;
    }

    if (outputDevice.isNotEmpty()) {
        if (availableOutputs.isEmpty() || availableOutputs.contains(outputDevice))
            nextSetup.outputDeviceName = outputDevice;
        else if (!typeChanged)
            return "Output device not available: " + outputDevice;
    }

    const bool routeChanged =
        typeChanged
        || nextSetup.inputDeviceName != currentSetup.inputDeviceName
        || nextSetup.outputDeviceName != currentSetup.outputDeviceName;

    if (std::isfinite(sampleRate) && sampleRate > 0.0)
        nextSetup.sampleRate = sampleRate;
    else if (routeChanged)
        nextSetup.sampleRate = 0.0;

    if (bufferSize > 0)
        nextSetup.bufferSize = bufferSize;
    else if (routeChanged)
        nextSetup.bufferSize = 0;

    // Fast path: if only the mono Hi-Z input channel index changed and the active hardware
    // device already streams that channel contiguously, switch lock-free without restarting I/O.
    auto* currentDevice = deviceManager_.getCurrentAudioDevice();
    const bool deviceOrClockChanged =
        routeChanged
        || (nextSetup.sampleRate > 0.0 && currentDevice != nullptr
            && std::abs(nextSetup.sampleRate - currentDevice->getCurrentSampleRate()) > 0.5)
        || (nextSetup.bufferSize > 0 && currentDevice != nullptr
            && nextSetup.bufferSize != currentDevice->getCurrentBufferSizeSamples());

    if (!deviceOrClockChanged && currentDevice != nullptr && currentDevice->isOpen()) {
        const int totalInputs = currentDevice->getInputChannelNames().size();
        if (totalInputs > 0 && sanitizedChannel >= totalInputs)
            return "Input channel " + juce::String(sanitizedChannel + 1) + " is not available on "
                   + currentDevice->getName() + ".";

        // Lock-free switch: the RT callback picks up the new slot on its next block.
        if (currentDevice->getActiveInputChannels()[sanitizedChannel]) {
            setInputChannelIndex(sanitizedChannel);
            return {};
        }
    }

    // Open every hardware input (up to kMaxInputChannelsNeeded) plus the selected one, so channel
    // switches stay lock-free afterwards.
    nextSetup.useDefaultInputChannels = false;
    nextSetup.inputChannels.clear();
    nextSetup.inputChannels.setRange(0, kMaxInputChannelsNeeded, true);
    nextSetup.inputChannels.setBit(sanitizedChannel);
    nextSetup.useDefaultOutputChannels = true;

    // Publish the selection before reopening so audioDeviceAboutToStart maps the right slot.
    inputChannelIndex_.store(sanitizedChannel, std::memory_order_relaxed);
    auto error = deviceManager_.setAudioDeviceSetup(nextSetup, true);

    if (error.isEmpty() && routeChanged && bufferSize <= 0)
        applyPreferredLowLatencyBuffer(true);

    auto* opened = deviceManager_.getCurrentAudioDevice();
    if (error.isEmpty() && opened != nullptr) {
        const int totalInputs = opened->getInputChannelNames().size();
        if (totalInputs > 0 && sanitizedChannel >= totalInputs)
            inputChannelIndex_.store(0, std::memory_order_relaxed);
    }
    updateInputSlot(opened);

    return error;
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

    // inputSlot_ is the selected hardware channel's position among the active inputs; -1 (or a
    // slot the device is not delivering) means "not streaming" and feeds Tap A silence rather
    // than silently analysing a different string/instrument on another channel.
    const float* dryInput = nullptr;
    const int slot = inputSlot_.load(std::memory_order_relaxed);
    if (inputChannelData != nullptr && slot >= 0 && slot < numInputChannels)
        dryInput = inputChannelData[slot];
    const bool inputConnected = (dryInput != nullptr);

    float* monitorLeft =
        (outputChannelData != nullptr && numOutputChannels > 0) ? outputChannelData[0] : nullptr;
    float* monitorRight =
        (outputChannelData != nullptr && numOutputChannels > 1) ? outputChannelData[1] : nullptr;

    const double currentSampleRate = sampleRate_.load(std::memory_order_relaxed);

    core::AudioBlockMetadata metadata; // trivially copyable, stack only
    metadata.sampleRate = currentSampleRate;
    metadata.numSamples = static_cast<std::uint32_t>(numSamples);

    struct TakeCaptureContext {
        TakeTransport* transport;
        double sampleRate;
        bool inputConnected;
        bool oversized;
        float* monitorScratch;      // conditioned DI for the hosted monitor effect
        std::size_t monitorFill;
    };

    TakeCaptureContext captureCtx { takeTransport_.get(), currentSampleRate, inputConnected,
                                    static_cast<std::size_t>(numSamples) > kMonitorScratchSamples,
                                    monitorScratch_.get(), 0 };
    const core::TapACapture tapACapture {
        &captureCtx,
        [](void* ctx, std::span<const float> chunk) noexcept {
            auto* c = static_cast<TakeCaptureContext*>(ctx);
            if (c->oversized) {
                // No monitor processing for oversized callbacks, but keep every dry chunk.
                c->transport->processCapture(chunk.data(), chunk.size(), c->sampleRate, c->inputConnected);
                return;
            }
            // The router delivers the block in order as consecutive chunks.
            const std::size_t room = kMonitorScratchSamples - std::min(c->monitorFill, kMonitorScratchSamples);
            const std::size_t n = std::min(room, chunk.size());
            if (n > 0)
                std::memcpy(c->monitorScratch + c->monitorFill, chunk.data(), n * sizeof(float));
            c->monitorFill += chunk.size();
        }
    };

    // A null dryInput is treated as digital silence by the router, so Tap A timing stays
    // continuous and the monitor outputs are always fully written.
    router_->processBlock(dryInput,
                          monitorLeft,
                          monitorRight,
                          static_cast<std::uint32_t>(numSamples),
                          metadata,
                          &tapACapture);

    TakeTransport::WetInput wet {};
#if CHORALIM_WITH_MONITOR
    // Tap B live monitor: replace the dry passthrough with the hosted effect's wet output. Skipped
    // entirely while the monitor is muted (the router has already written silence), and falls back
    // to the dry passthrough whenever the effect is not engaged.
    if (monitor_ != nullptr && router_->isMonitorPassthroughEnabled()
        && captureCtx.monitorFill == static_cast<std::size_t>(numSamples)
        && static_cast<std::size_t>(numSamples) <= kMonitorScratchSamples) {
        auto* capture = takeTransport_->isRecording() ? monitorCapture_.get() : nullptr;
        (void) monitor_->processRt(monitorScratch_.get(), monitorLeft, monitorRight, numSamples, capture);
        if (capture && capture->delay != 0)
            wet = {capture->left.data(), capture->right.data(), capture->delay, capture->valid.data()};
    }
#endif

    // Both paths belong to one RT transaction. Never print playback or the click.
    if (!captureCtx.oversized)
        takeTransport_->processCapture(monitorScratch_.get(), captureCtx.monitorFill, currentSampleRate,
                                       inputConnected, wet);

    // Mix recorded take playback and standalone metronome clicks additively onto outputs 0/1
    // (preserving monitor passthrough when unmuted, and audible even while monitor is muted).
    takeTransport_->processPlayback(monitorLeft,
                                    monitorRight,
                                    static_cast<std::size_t>(numSamples),
                                    currentSampleRate);

    if (outputChannelData != nullptr) {
        for (int channel = 2; channel < numOutputChannels; ++channel)
            clearChannel(outputChannelData[channel], numSamples);
    }
}

void AudioEngine::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    // DualPathRouter::prepare() requires both the audio callback and the worker to be stopped.
    // The device is not yet running here; park the worker, prepare, then resume.
    worker_->stop();

    double sampleRate = device != nullptr ? device->getCurrentSampleRate() : kFallbackSampleRate;
    if (!(sampleRate > 0.0))
        sampleRate = kFallbackSampleRate;

    int blockSize = device != nullptr ? device->getCurrentBufferSizeSamples() : kFallbackBlockSize;
    if (blockSize <= 0)
        blockSize = kFallbackBlockSize;

    const double previousSampleRate = sampleRate_.exchange(sampleRate, std::memory_order_relaxed);
    router_->prepare(sampleRate, static_cast<std::uint32_t>(blockSize));

    // A clock change mid-pluck would mix two sample rates inside one capture; abandon the guided
    // session (the user re-starts it) rather than commit a corrupted measurement.
    if (std::abs(previousSampleRate - sampleRate) > 0.5 && calibrationSession_->getSnapshot().active)
        calibrationSession_->cancelSession();
    calibrationSession_->setSampleRate(sampleRate);

#if CHORALIM_WITH_MONITOR
    if (monitor_ != nullptr)
        monitor_->setStreamFormat(sampleRate, blockSize);
#endif

    updateInputSlot(device, false /* notifyTransport */);
    if (takeTransport_ != nullptr) {
        if (device != nullptr) {
            takeTransport_->onDeviceAboutToStart(sampleRate,
                                                 inputSlot_.load(std::memory_order_relaxed) >= 0);
        } else {
            takeTransport_->onDeviceStopped();
        }
    }

    worker_->start(juce::Thread::Priority::high);
}

void AudioEngine::audioDeviceStopped()
{
    if (takeTransport_ != nullptr)
        takeTransport_->onDeviceStopped();

    // The worker keeps idling so already-queued Tap A samples are still drained; it is parked
    // again in audioDeviceAboutToStart() before the router is re-prepared.
}

void AudioEngine::audioDeviceError(const juce::String& errorMessage)
{
    if (takeTransport_ != nullptr)
        takeTransport_->onDeviceError();

    DBG("Choralim audio device error: " << errorMessage);
    juce::ignoreUnused(errorMessage);
}

} // namespace choralim::app
