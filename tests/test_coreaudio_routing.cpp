// SPDX-License-Identifier: GPL-3.0-or-later
#include "FakeAudioIODevice.h"
#include "SplitAudioIODevice.h"
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <catch2/catch_test_macros.hpp>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>

namespace {
namespace hal {
// "Pair" is one duplex device. "Twin" is an input and an independent output
// sharing a display name. The last device disappears during enumeration.
constexpr AudioDeviceID pair = 101, input = 102, output = 103;
constexpr std::array<AudioDeviceID, 4> ids{pair, input, output, 104};

struct Driver {
    AudioObjectPropertySelector absent{}, badSize{}, unreadable{};
    bool unavailable = false;
    int scans = 0;
    juce::AudioIODeviceType* type = nullptr;
};
thread_local Driver driver;

Boolean has(AudioObjectID id, const AudioObjectPropertyAddress* addr)
{
    if (addr->mSelector == driver.absent) return false;
    if (addr->mSelector == kAudioDevicePropertyStreamConfiguration)
        return id == pair || id == (addr->mScope == kAudioDevicePropertyScopeInput ? input : output);
    return true;
}

OSStatus sizeOf(AudioObjectID, const AudioObjectPropertyAddress* addr, UInt32, const void*, UInt32* n)
{
    if (addr->mSelector == driver.badSize) return kAudioHardwareBadObjectError;
    switch (addr->mSelector) {
        case kAudioHardwarePropertyDevices: *n = sizeof(ids); break;
        case kAudioDevicePropertyStreamConfiguration: *n = sizeof(AudioBufferList); break;
        case kAudioDevicePropertyStreams: *n = sizeof(AudioStreamID); break;
        default: return kAudioHardwareUnknownPropertyError;
    }
    return noErr;
}

OSStatus read(AudioObjectID id, const AudioObjectPropertyAddress* addr, UInt32, const void*, UInt32* n, void* out)
{
    const auto copy = [&](const auto& value) -> OSStatus {
        if (*n < sizeof(value)) return kAudioHardwareBadPropertySizeError;
        *n = sizeof(value);
        std::memcpy(out, &value, *n);
        return noErr;
    };
    if (addr->mSelector == driver.unreadable) return kAudioHardwareBadObjectError;
    const bool in = addr->mScope == kAudioDevicePropertyScopeInput;
    switch (addr->mSelector) {
        case kAudioHardwarePropertyDevices: return copy(ids);
        case kAudioDevicePropertyDeviceNameCFString: {
            if (id == ids.back()) return kAudioHardwareBadObjectError;
            CFStringRef name = id == pair ? CFSTR("Pair") : CFSTR("Twin");
            CFRetain(name);
            return copy(name);
        }
        case kAudioDevicePropertyStreamConfiguration: {
            AudioBufferList channels{};
            channels.mNumberBuffers = 1;
            channels.mBuffers[0].mNumberChannels = 2;
            return copy(channels);
        }
        case kAudioDevicePropertySafetyOffset: return copy(in ? 4u : 5u);
        case kAudioDevicePropertyStreams: return copy(in ? 201u : 202u);
        case kAudioDevicePropertyLatency: // Stream and device latency have the same selector.
            if (id >= 201) return copy(id == 201 ? 6u : 8u);
            return copy(in ? 10u : 20u);
        default: return kAudioHardwareUnknownPropertyError;
    }
}
} // namespace hal
} // namespace

// Use the production router with a test factory and HAL readers scoped to
// this translation unit. No global symbol interposition or physical devices.
namespace juce {
class FixtureDeviceType : public AudioIODeviceType {
public:
    using AudioIODeviceType::AudioIODeviceType;
    static FixtureDeviceType* createAudioIODeviceType_CoreAudio();
};
} // namespace juce

namespace {
class DriverType final : public juce::FixtureDeviceType {
public:
    DriverType() : FixtureDeviceType("CoreAudio") { hal::driver.type = this; }
    void scanForDevices() override { ++hal::driver.scans; }
    void notify() { callDeviceChangeListeners(); }
    juce::StringArray getDeviceNames(bool) const override { return {"Pair", "Twin"}; }
    int getDefaultDeviceIndex(bool in) const override { return in ? 0 : 1; }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    int getIndexOfDevice(juce::AudioIODevice* device, bool in) const override
    {
        return getDeviceNames(in).indexOf(device->getName());
    }
    juce::AudioIODevice* createDevice(const juce::String& out, const juce::String& in) override
    {
        if (out == "Gone" || in == "Gone" || (out.isEmpty() && in.isEmpty())) return nullptr;
        auto device = std::make_unique<FakeAudioIODevice>(in.isEmpty() ? out : in, in.isNotEmpty(), out.isNotEmpty(), 2, 99);
        if (in == "Twin") device->rates = {44100.};
        if (out == "Twin") device->rates = {48000.};
        return device.release();
    }
};
} // namespace

juce::FixtureDeviceType* juce::FixtureDeviceType::createAudioIODeviceType_CoreAudio()
{
    return hal::driver.unavailable ? nullptr : new DriverType;
}

#define AudioIODeviceType FixtureDeviceType
#define AudioObjectHasProperty hal::has
#define AudioObjectGetPropertyDataSize hal::sizeOf
#define AudioObjectGetPropertyData hal::read
#include "../app/src/CoreAudioRouting.cpp"
#undef AudioObjectGetPropertyData
#undef AudioObjectGetPropertyDataSize
#undef AudioObjectHasProperty
#undef AudioIODeviceType

namespace {
namespace ca = choralim::app;
using Device = std::unique_ptr<juce::AudioIODevice>;

struct CoreAudioFixture {
    std::unique_ptr<juce::AudioIODeviceType> type;
    CoreAudioFixture()
    {
        hal::driver = {};
        type = ca::createCoreAudioRoutingDeviceType();
    }
};

TEST_CASE_METHOD(CoreAudioFixture, "CoreAudio duplex latency follows live buffers and direction-specific offsets", "[coreaudio]")
{
    type->scanForDevices();
    CHECK(hal::driver.scans == 1);
    CHECK(type->getDeviceNames(true).size() == 2);
    CHECK(type->getDefaultDeviceIndex(true) == 0);
    CHECK(type->getDefaultDeviceIndex(false) == 1);
    CHECK(type->hasSeparateInputsAndOutputs());
    CHECK(type->getIndexOfDevice(nullptr, true) == -1);
    Device device(type->createDevice("Pair", "Pair"));
    REQUIRE(device);
    auto* wrapper = dynamic_cast<ca::LowLatencyCoreAudioDevice*>(device.get());
    REQUIRE(wrapper);
    auto* raw = dynamic_cast<FakeAudioIODevice*>(wrapper->innerDevice());
    REQUIRE(raw);
    CHECK(type->getIndexOfDevice(device.get(), false) == 0);
    CHECK(type->getIndexOfDevice(raw, true) == 0);
    CHECK(device->getAvailableBufferSizes() == raw->sizes);
    CHECK(device->getAvailableSampleRates() == raw->rates);
    CHECK(device->getDefaultBufferSize() == 64);
    CHECK(device->getDefaultInputChannels() == raw->getDefaultInputChannels());
    CHECK(device->getDefaultOutputChannels() == raw->getDefaultOutputChannels());
    CHECK(device->getCurrentBitDepth() == raw->bitDepth);
    CHECK(device->getXRunCount() == raw->xruns);
    CHECK(device->getWorkgroup() == raw->getWorkgroup());
    CHECK_FALSE(device->hasControlPanel());
    CHECK_FALSE(device->showControlPanel());
    CHECK(device->setAudioPreprocessingEnabled(false) == raw->setAudioPreprocessingEnabled(false));
    CHECK(device->getLastError().isEmpty());
    CHECK_FALSE(device->isPlaying());
    struct Observer final : juce::AudioIODeviceCallback {
        int starts = 0, stops = 0;
        void audioDeviceAboutToStart(juce::AudioIODevice*) override { ++starts; }
        void audioDeviceStopped() override { ++stops; }
    } observer;
    for (const int buffer : {512, 32}) {
        CAPTURE(buffer);
        REQUIRE(device->open(3, 3, 48000., buffer).isEmpty());
        CHECK(device->isOpen());
        device->start(&observer);
        CHECK(device->isPlaying());
        CHECK(raw->callback() == &observer);
        CHECK(device->getCurrentBufferSizeSamples() == buffer);
        CHECK(device->getInputLatencyInSamples() == buffer + 10 + 4 + 6);
        CHECK(device->getOutputLatencyInSamples() == buffer + 20 + 5 + 8);
        device->stop();
        CHECK(raw->callback() == nullptr);
        device->close();
    }
    CHECK(observer.starts == 2);
    CHECK(observer.stops == 2);
    REQUIRE(device->open(1, 0, 96000., 128).isEmpty());
    CHECK(device->getDefaultBufferSize() == 128);
    CHECK(device->getOutputLatencyInSamples() == raw->getOutputLatencyInSamples());
    raw->sizes.clear();
    CHECK(device->getDefaultBufferSize() == raw->getDefaultBufferSize());
    raw->reportFormat = false;
    CHECK(device->getInputLatencyInSamples() == raw->getInputLatencyInSamples());
}

TEST_CASE_METHOD(CoreAudioFixture, "Same-name CoreAudio endpoints with distinct IDs keep separate clocks", "[coreaudio]")
{
    Device device(type->createDevice("Twin", "Twin"));
    auto* split = dynamic_cast<ca::SplitAudioIODevice*>(device.get());
    REQUIRE(split);
    CHECK(type->getIndexOfDevice(split, true) == 1);
    CHECK(type->getIndexOfDevice(split, false) == 1);
    REQUIRE(split->open(3, 3, 44100., 64).isEmpty());
    CHECK(split->getCurrentSampleRate() == 44100.);
    CHECK(split->getInputLatencyInSamples() == 64 + 20);
    const auto outputFrames = std::lround((64 + 33) * 44100. / 48000.);
    CHECK(split->getOutputLatencyInSamples() == outputFrames + split->getBridgeTargetLatencySamples());
    split->close();
}

TEST_CASE_METHOD(CoreAudioFixture, "CoreAudio handles a missing endpoint and unavailable properties", "[coreaudio]")
{
    CHECK_FALSE(Device(type->createDevice({}, "Gone")));
    CHECK_FALSE(Device(type->createDevice("Gone", "Gone")));
    Device input(type->createDevice("Gone", "Pair"));
    Device output(type->createDevice("Pair", "Gone"));
    REQUIRE(input);
    REQUIRE(output);
    CHECK(input->getOutputChannelNames().isEmpty());
    CHECK(output->getInputChannelNames().isEmpty());
    REQUIRE(input->open(1, 0, 48000., 64).isEmpty());
    REQUIRE(output->open(0, 1, 48000., 64).isEmpty());
    CHECK(input->getOutputLatencyInSamples() == 0);
    CHECK(output->getInputLatencyInSamples() == 0);
    hal::driver.absent = kAudioDevicePropertySafetyOffset;
    CHECK(input->getInputLatencyInSamples() == 64 + 10 + 6);
    hal::driver.unreadable = kAudioDevicePropertyLatency;
    CHECK(output->getOutputLatencyInSamples() == 64);
    CHECK(ca::queryCoreAudioFixedLatencySamples(kAudioObjectUnknown, true) == -1);
    hal::driver.unavailable = true;
    auto empty = ca::createCoreAudioRoutingDeviceType();
    empty->scanForDevices();
    CHECK(empty->getDeviceNames(true).isEmpty());
    CHECK_FALSE(Device(empty->createDevice("Pair", "Pair")));
}

TEST_CASE_METHOD(CoreAudioFixture, "CoreAudio loses stale device IDs on a failed rescan and recovers on notification", "[coreaudio]")
{
    struct Changes final : juce::AudioIODeviceType::Listener {
        int count = 0;
        void audioDeviceListChanged() override { ++count; }
    } changes;
    type->addListener(&changes);
    type->scanForDevices();
    auto& driver = dynamic_cast<DriverType&>(*hal::driver.type);
    constexpr std::array<AudioObjectPropertySelector, 2> properties{
        kAudioHardwarePropertyDevices, kAudioDevicePropertyStreamConfiguration};
    for (const auto property : properties) {
        hal::driver.badSize = property;
        driver.notify();
        Device unknown(type->createDevice("Pair", "Pair"));
        CHECK(dynamic_cast<ca::SplitAudioIODevice*>(unknown.get()) != nullptr);
        hal::driver.badSize = 0;
        hal::driver.unreadable = property;
        driver.notify();
        Device vanished(type->createDevice("Pair", "Pair"));
        CHECK(dynamic_cast<ca::SplitAudioIODevice*>(vanished.get()) != nullptr);
        hal::driver.unreadable = 0;
        driver.notify();
        Device restored(type->createDevice("Pair", "Pair"));
        CHECK(dynamic_cast<ca::LowLatencyCoreAudioDevice*>(restored.get()) != nullptr);
    }
    CHECK(changes.count == 6);
    type->removeListener(&changes);
}
} // namespace
