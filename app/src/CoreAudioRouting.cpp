// SPDX-License-Identifier: GPL-3.0-or-later

#include "CoreAudioRouting.h"

#if JUCE_MAC

#include "AudioRoutingPolicy.h"
#include "SplitAudioIODevice.h"

#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace choralim::app {

namespace {

constexpr AudioObjectPropertyElement kMainElement =
#if defined(MAC_OS_VERSION_12_0)
    kAudioObjectPropertyElementMain;
#else
    kAudioObjectPropertyElementMaster;
#endif

int countCoreAudioChannels(AudioDeviceID deviceID, bool isInput) noexcept
{
    const AudioObjectPropertyAddress addr {
        kAudioDevicePropertyStreamConfiguration,
        isInput ? kAudioDevicePropertyScopeInput : kAudioDevicePropertyScopeOutput,
        kMainElement
    };

    if (!AudioObjectHasProperty(deviceID, &addr))
        return 0;

    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(deviceID, &addr, 0, nullptr, &size) != noErr || size == 0)
        return 0;

    std::vector<std::byte> storage(size);
    auto* list = reinterpret_cast<AudioBufferList*>(storage.data());
    if (AudioObjectGetPropertyData(deviceID, &addr, 0, nullptr, &size, list) != noErr)
        return 0;

    int total = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i)
        total += static_cast<int>(list->mBuffers[i].mNumberChannels);
    return total;
}

/// Queries live fixed CoreAudio latency components (device latency + safety offset + stream
/// latency), excluding buffer frame size so callers can add the actual configured buffer size
/// without risking a stale kAudioDevicePropertyBufferFrameSize value right after reopen().
int queryCoreAudioFixedLatencySamples(AudioDeviceID deviceID, bool isInput) noexcept
{
    if (deviceID == kAudioObjectUnknown)
        return -1;

    const AudioObjectPropertyScope scope =
        isInput ? kAudioDevicePropertyScopeInput : kAudioDevicePropertyScopeOutput;

    auto readUInt32 = [](AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope sc) noexcept -> UInt32 {
        const AudioObjectPropertyAddress addr { sel, sc, kMainElement };
        if (!AudioObjectHasProperty(obj, &addr))
            return 0;
        UInt32 value = 0;
        UInt32 size = sizeof(value);
        if (AudioObjectGetPropertyData(obj, &addr, 0, nullptr, &size, &value) != noErr)
            return 0;
        return value;
    };

    const UInt32 deviceLatency = readUInt32(deviceID, kAudioDevicePropertyLatency, scope);
    const UInt32 safetyOffset = readUInt32(deviceID, kAudioDevicePropertySafetyOffset, scope);

    UInt32 streamLatency = 0;
    const AudioObjectPropertyAddress streamsAddr { kAudioDevicePropertyStreams, scope, kMainElement };
    if (AudioObjectHasProperty(deviceID, &streamsAddr)) {
        UInt32 size = 0;
        if (AudioObjectGetPropertyDataSize(deviceID, &streamsAddr, 0, nullptr, &size) == noErr
            && size >= sizeof(AudioStreamID)) {
            std::vector<AudioStreamID> streams(size / sizeof(AudioStreamID));
            if (AudioObjectGetPropertyData(deviceID, &streamsAddr, 0, nullptr, &size, streams.data()) == noErr
                && !streams.empty()) {
                streamLatency = readUInt32(streams.front(), kAudioStreamPropertyLatency, scope);
            }
        }
    }

    return static_cast<int>(deviceLatency + safetyOffset + streamLatency);
}

//==============================================================================================
// LowLatencyCoreAudioDevice — thin wrapper around a single JUCE CoreAudioIODevice that:
//   1. Prefers low supported buffer sizes (<= 64 @ 44.1/48 kHz) as default when no explicit
//      user buffer size was requested.
//   2. Computes input/output latency from live HAL fixed latency + actual buffer size so
//      switching from 512 -> 32 reports accurate latency immediately.
//==============================================================================================
class LowLatencyCoreAudioDevice final : public juce::AudioIODevice {
public:
    LowLatencyCoreAudioDevice(std::unique_ptr<juce::AudioIODevice> inner,
                              AudioDeviceID inputDeviceID,
                              AudioDeviceID outputDeviceID)
        : juce::AudioIODevice(inner->getName(), inner->getTypeName()),
          inner_(std::move(inner)),
          inputDeviceID_(inputDeviceID),
          outputDeviceID_(outputDeviceID)
    {
    }

    ~LowLatencyCoreAudioDevice() override = default;

    [[nodiscard]] juce::AudioIODevice* innerDevice() const noexcept { return inner_.get(); }

    juce::StringArray getOutputChannelNames() override { return inner_->getOutputChannelNames(); }
    juce::StringArray getInputChannelNames() override { return inner_->getInputChannelNames(); }
    std::optional<juce::BigInteger> getDefaultOutputChannels() const override { return inner_->getDefaultOutputChannels(); }
    std::optional<juce::BigInteger> getDefaultInputChannels() const override { return inner_->getDefaultInputChannels(); }
    juce::Array<double> getAvailableSampleRates() override { return inner_->getAvailableSampleRates(); }
    juce::Array<int> getAvailableBufferSizes() override { return inner_->getAvailableBufferSizes(); }

    int getDefaultBufferSize() override
    {
        const auto sizes = inner_->getAvailableBufferSizes();
        std::vector<int> vec;
        vec.reserve(static_cast<std::size_t>(sizes.size()));
        for (const int s : sizes)
            vec.push_back(s);

        const int chosen = choosePreferredLowLatencyBufferSize(vec, inner_->getCurrentSampleRate());
        return chosen > 0 ? chosen : inner_->getDefaultBufferSize();
    }

    juce::String open(const juce::BigInteger& inputChannels,
                      const juce::BigInteger& outputChannels,
                      double sampleRate,
                      int bufferSizeSamples) override
    {
        return inner_->open(inputChannels, outputChannels, sampleRate, bufferSizeSamples);
    }

    void close() override { inner_->close(); }
    bool isOpen() override { return inner_->isOpen(); }
    void start(juce::AudioIODeviceCallback* callback) override { inner_->start(callback); }
    void stop() override { inner_->stop(); }
    bool isPlaying() override { return inner_->isPlaying(); }
    juce::String getLastError() override { return inner_->getLastError(); }
    int getCurrentBufferSizeSamples() override { return inner_->getCurrentBufferSizeSamples(); }
    double getCurrentSampleRate() override { return inner_->getCurrentSampleRate(); }
    int getCurrentBitDepth() override { return inner_->getCurrentBitDepth(); }
    juce::BigInteger getActiveOutputChannels() const override { return inner_->getActiveOutputChannels(); }
    juce::BigInteger getActiveInputChannels() const override { return inner_->getActiveInputChannels(); }
    juce::AudioWorkgroup getWorkgroup() const override { return inner_->getWorkgroup(); }
    bool hasControlPanel() const override { return inner_->hasControlPanel(); }
    bool showControlPanel() override { return inner_->showControlPanel(); }
    bool setAudioPreprocessingEnabled(bool shouldBeEnabled) override { return inner_->setAudioPreprocessingEnabled(shouldBeEnabled); }
    int getXRunCount() const noexcept override { return inner_->getXRunCount(); }

    int getInputLatencyInSamples() override
    {
        if (inputDeviceID_ != kAudioObjectUnknown && !inner_->getActiveInputChannels().isZero()) {
            const int fixed = queryCoreAudioFixedLatencySamples(inputDeviceID_, true);
            const int buf = inner_->getCurrentBufferSizeSamples();
            if (fixed >= 0 && buf > 0)
                return fixed + buf;
        }
        return inner_->getInputLatencyInSamples();
    }

    int getOutputLatencyInSamples() override
    {
        if (outputDeviceID_ != kAudioObjectUnknown && !inner_->getActiveOutputChannels().isZero()) {
            const int fixed = queryCoreAudioFixedLatencySamples(outputDeviceID_, false);
            const int buf = inner_->getCurrentBufferSizeSamples();
            if (fixed >= 0 && buf > 0)
                return fixed + buf;
        }
        return inner_->getOutputLatencyInSamples();
    }

private:
    std::unique_ptr<juce::AudioIODevice> inner_;
    AudioDeviceID inputDeviceID_ = kAudioObjectUnknown;
    AudioDeviceID outputDeviceID_ = kAudioObjectUnknown;
};

//==============================================================================================
// CoreAudioRoutingDeviceType
//==============================================================================================
class CoreAudioRoutingDeviceType final : public juce::AudioIODeviceType,
                                         private juce::AudioIODeviceType::Listener {
public:
    CoreAudioRoutingDeviceType()
        : juce::AudioIODeviceType("CoreAudio"),
          inner_(juce::AudioIODeviceType::createAudioIODeviceType_CoreAudio())
    {
        if (inner_ != nullptr)
            inner_->addListener(this);
    }

    ~CoreAudioRoutingDeviceType() override
    {
        if (inner_ != nullptr)
            inner_->removeListener(this);
    }

    void scanForDevices() override
    {
        if (inner_ != nullptr)
            inner_->scanForDevices();
        scanCoreAudioDeviceIds();
    }

    juce::StringArray getDeviceNames(bool wantInputNames) const override
    {
        return inner_ != nullptr ? inner_->getDeviceNames(wantInputNames) : juce::StringArray {};
    }

    int getDefaultDeviceIndex(bool forInput) const override
    {
        return inner_ != nullptr ? inner_->getDefaultDeviceIndex(forInput) : 0;
    }

    int getIndexOfDevice(juce::AudioIODevice* device, bool asInput) const override
    {
        if (inner_ == nullptr || device == nullptr)
            return -1;

        if (auto* wrapped = dynamic_cast<LowLatencyCoreAudioDevice*>(device))
            return inner_->getIndexOfDevice(wrapped->innerDevice(), asInput);

        if (auto* split = dynamic_cast<SplitAudioIODevice*>(device)) {
            const auto targetName = asInput ? split->inputDeviceName() : split->outputDeviceName();
            return getDeviceNames(asInput).indexOf(targetName);
        }

        return inner_->getIndexOfDevice(device, asInput);
    }

    bool hasSeparateInputsAndOutputs() const override
    {
        return inner_ != nullptr ? inner_->hasSeparateInputsAndOutputs() : true;
    }

    juce::AudioIODevice* createDevice(const juce::String& outputDeviceName,
                                      const juce::String& inputDeviceName) override
    {
        if (inner_ == nullptr)
            return nullptr;

        if (inputDeviceNames_.isEmpty() && outputDeviceNames_.isEmpty())
            scanCoreAudioDeviceIds();

        const AudioDeviceID inputID = findDeviceID(inputDeviceName, true);
        const AudioDeviceID outputID = findDeviceID(outputDeviceName, false);

        const bool hasIn = inputDeviceName.isNotEmpty();
        const bool hasOut = outputDeviceName.isNotEmpty();

        // Use a single duplex CoreAudio device ONLY when both directions map to the exact same
        // physical CoreAudio AudioDeviceID (never rely on clock-domain string equality, because
        // separate USB and built-in devices commonly both report clock domain "main").
        const bool samePhysicalDevice =
            !hasIn || !hasOut || (inputID != kAudioObjectUnknown && inputID == outputID);

        if (samePhysicalDevice) {
            std::unique_ptr<juce::AudioIODevice> dev(inner_->createDevice(outputDeviceName, inputDeviceName));
            if (dev == nullptr)
                return nullptr;
            return std::make_unique<LowLatencyCoreAudioDevice>(
                std::move(dev), hasIn ? inputID : kAudioObjectUnknown,
                hasOut ? outputID : kAudioObjectUnknown).release();
        }

        std::unique_ptr<juce::AudioIODevice> rawIn(inner_->createDevice({}, inputDeviceName));
        std::unique_ptr<juce::AudioIODevice> rawOut(inner_->createDevice(outputDeviceName, {}));

        if (rawIn == nullptr && rawOut == nullptr)
            return nullptr;
        if (rawIn == nullptr) {
            return std::make_unique<LowLatencyCoreAudioDevice>(
                std::move(rawOut), kAudioObjectUnknown, outputID).release();
        }
        if (rawOut == nullptr) {
            return std::make_unique<LowLatencyCoreAudioDevice>(
                std::move(rawIn), inputID, kAudioObjectUnknown).release();
        }

        auto wrappedIn = std::make_unique<LowLatencyCoreAudioDevice>(
            std::move(rawIn), inputID, kAudioObjectUnknown);
        auto wrappedOut = std::make_unique<LowLatencyCoreAudioDevice>(
            std::move(rawOut), kAudioObjectUnknown, outputID);

        const juce::String combinedName = outputDeviceName.isEmpty() ? inputDeviceName : outputDeviceName;
        juce::WeakReference<CoreAudioRoutingDeviceType> weakSelf(this);
        return std::make_unique<SplitAudioIODevice>(
            combinedName,
            getTypeName(),
            std::move(wrappedIn),
            std::move(wrappedOut),
            [weakSelf]() {
                if (auto* self = weakSelf.get())
                    self->callDeviceChangeListeners();
            }).release();
    }

private:
    void audioDeviceListChanged() override
    {
        scanCoreAudioDeviceIds();
        callDeviceChangeListeners();
    }

    void scanCoreAudioDeviceIds()
    {
        inputDeviceNames_.clear();
        outputDeviceNames_.clear();
        inputDeviceIDs_.clear();
        outputDeviceIDs_.clear();

        const AudioObjectPropertyAddress devicesAddr {
            kAudioHardwarePropertyDevices,
            kAudioObjectPropertyScopeWildcard,
            kMainElement
        };

        UInt32 size = 0;
        if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &devicesAddr, 0, nullptr, &size) != noErr
            || size == 0)
            return;

        std::vector<AudioDeviceID> devices(size / sizeof(AudioDeviceID));
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &devicesAddr, 0, nullptr, &size, devices.data()) != noErr)
            return;

        for (const AudioDeviceID devID : devices) {
            const AudioObjectPropertyAddress nameAddr {
                kAudioDevicePropertyDeviceNameCFString,
                kAudioObjectPropertyScopeWildcard,
                kMainElement
            };
            CFStringRef cfName = nullptr;
            UInt32 nameSize = sizeof(cfName);
            if (AudioObjectGetPropertyData(devID, &nameAddr, 0, nullptr, &nameSize, &cfName) != noErr
                || cfName == nullptr)
                continue;

            const juce::String name = juce::String::fromCFString(cfName);
            CFRelease(cfName);

            if (countCoreAudioChannels(devID, true) > 0) {
                inputDeviceNames_.add(name);
                inputDeviceIDs_.add(devID);
            }
            if (countCoreAudioChannels(devID, false) > 0) {
                outputDeviceNames_.add(name);
                outputDeviceIDs_.add(devID);
            }
        }

        inputDeviceNames_.appendNumbersToDuplicates(false, true);
        outputDeviceNames_.appendNumbersToDuplicates(false, true);
    }

    [[nodiscard]] AudioDeviceID findDeviceID(const juce::String& name, bool isInput) const noexcept
    {
        if (name.isEmpty())
            return kAudioObjectUnknown;
        const auto& names = isInput ? inputDeviceNames_ : outputDeviceNames_;
        const auto& ids = isInput ? inputDeviceIDs_ : outputDeviceIDs_;
        const int idx = names.indexOf(name);
        return juce::isPositiveAndBelow(idx, ids.size()) ? ids.getUnchecked(idx) : kAudioObjectUnknown;
    }

    std::unique_ptr<juce::AudioIODeviceType> inner_;
    juce::StringArray inputDeviceNames_;
    juce::StringArray outputDeviceNames_;
    juce::Array<AudioDeviceID> inputDeviceIDs_;
    juce::Array<AudioDeviceID> outputDeviceIDs_;

    JUCE_DECLARE_WEAK_REFERENCEABLE(CoreAudioRoutingDeviceType)
};

} // namespace

std::unique_ptr<juce::AudioIODeviceType> createCoreAudioRoutingDeviceType()
{
    return std::make_unique<CoreAudioRoutingDeviceType>();
}

} // namespace choralim::app

#endif // JUCE_MAC
