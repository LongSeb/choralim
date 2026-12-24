// SPDX-License-Identifier: GPL-3.0-or-later
#include "AudioEngine.h"
#include "CoreAudioRouting.h"
#include "FakeAudioIODevice.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <thread>

namespace {
namespace ca = choralim::app;

// Register a deterministic type before JUCE scans. The test binary does not
// link CoreAudioRouting.cpp and cannot open the user's physical audio device.
class TestInterface final : public juce::AudioIODeviceType {
public:
    TestInterface() : AudioIODeviceType("CoreAudio") {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames(bool) const override { return {"Test A", "Test B"}; }
    int getDefaultDeviceIndex(bool) const override { return 0; }
    int getIndexOfDevice(juce::AudioIODevice* d, bool) const override
    {
        return d == nullptr ? -1 : getDeviceNames(false).indexOf(d->getName());
    }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice(const juce::String& out, const juce::String& in) override
    {
        return new FakeAudioIODevice(in.isEmpty() ? out : in, in.isNotEmpty(), out.isNotEmpty(), 2, 13);
    }
};
} // namespace

namespace choralim::app {
std::unique_ptr<juce::AudioIODeviceType> createCoreAudioRoutingDeviceType()
{
    return std::make_unique<TestInterface>();
}
}

TEST_CASE("Engine restores the simulated device clock and rejects unavailable routes", "[engine]")
{
    juce::ScopedJuceInitialiser_GUI init;
    ca::AudioEngine engine;
    CHECK_FALSE(engine.getDeviceStatus().isOpen);
    REQUIRE(engine.start(nullptr).isEmpty());
    const auto status = engine.getDeviceStatus();
    REQUIRE(status.isOpen);
    CHECK(status.deviceName == "Test A");
    CHECK(status.numInputChannels == 2);
    CHECK(status.inputChannelActive);
    CHECK(status.latencyMs > 0.);
    const auto routes = engine.getAudioDevicesJson("CoreAudio");
    CHECK(routes["deviceTypes"].size() == 1);
    CHECK(routes["inputDevices"].size() == 2);
    CHECK(routes["outputDevices"].size() == 2);
    CHECK(routes["inputChannels"].size() == 2);
    CHECK(routes["sampleRates"].size() == 3);
    CHECK(static_cast<bool>(routes["inputChannelActive"]));
    CHECK(engine.applyAudioConfig("missing", {}, {}, 0, 0, 0).isNotEmpty());
    CHECK(engine.applyAudioConfig("CoreAudio", "missing", "Test A", 0, 0, 0).isNotEmpty());
    CHECK(engine.applyAudioConfig("CoreAudio", "Test A", "missing", 0, 0, 0).isNotEmpty());
    CHECK(engine.applyAudioConfig("CoreAudio", "Test A", "Test A", 2, 0, 0).isNotEmpty());
    REQUIRE(engine.applyAudioConfig("CoreAudio", "Test B", "Test B", 1, 96000, 128).isEmpty());
    CHECK(engine.getDeviceStatus().sampleRate == 96000.);
    CHECK(engine.getDeviceStatus().bufferSize == 128);
    CHECK(engine.getDeviceStatus().inputChannelName == "In 2");
    const auto state = engine.createDeviceStateXml();
    REQUIRE(state != nullptr);
    engine.stop();
    CHECK_FALSE(engine.getWorkerStats().running);
    CHECK_FALSE(engine.getDeviceStatus().isOpen);
    REQUIRE(engine.start(state.get()).isEmpty());
    CHECK(engine.getDeviceStatus().deviceName == "Test B");
    CHECK(engine.getDeviceStatus().sampleRate == 96000.);
    engine.stop();
}

TEST_CASE("Engine switches simulated inputs without restarting or printing the monitor mix", "[engine]")
{
    juce::ScopedJuceInitialiser_GUI init;
    ca::AudioEngine engine;
    REQUIRE(engine.start(nullptr).isEmpty());
    REQUIRE(engine.applyAudioConfig("CoreAudio", "Test A", "Test A", 0, 48000, 64).isEmpty());
    auto* io = dynamic_cast<FakeAudioIODevice*>(engine.getDeviceManager().getCurrentAudioDevice());
    REQUIRE(io != nullptr);
    const auto opens = io->openCount;
    REQUIRE(engine.applyAudioConfig("CoreAudio", "Test A", "Test A", 1, 48000, 64).isEmpty());
    REQUIRE(io == engine.getDeviceManager().getCurrentAudioDevice());
    CHECK(io->openCount == opens);
    CHECK(engine.getInputChannelIndex() == 1);
    engine.setDcFilterEnabled(false);
    engine.setInputTrimDb(0);
    CHECK_FALSE(engine.isDcFilterEnabled());
    CHECK(engine.getInputTrimDb() == 0);
    REQUIRE_FALSE(engine.isMonitorEnabled());
    std::array<float, 64> a{}, b{}, l{}, r{};
    a[17] = .5f;
    b[24] = -.25f;
    const float* inputs[]{a.data(), b.data()};
    float* outputs[]{l.data(), r.data()};
    REQUIRE(io->callback() != nullptr);
    auto block = [&] {
        io->callback()->audioDeviceIOCallbackWithContext(inputs, 2, outputs, 2, 64, {});
    };
    REQUIRE(engine.takeTransport().startRecording(48000));
    block();
    CHECK(l[24] == 0.f);
    engine.setMonitorEnabled(true);
    block();
    CHECK(l[24] == b[24]);
    CHECK(r == l);
    engine.setInputChannelIndex(-1);
    CHECK(engine.getInputChannelIndex() == 0);
    block();
    CHECK(l[17] == a[17]);
    CHECK(r == l);
    engine.takeTransport().stopRecording();
    const auto samples = engine.takeTransport().copySamples();
    REQUIRE(samples.size() == 192);
    CHECK(samples[24] == b[24]);
    CHECK(samples[64 + 24] == b[24]);
    CHECK(samples[128 + 17] == a[17]);
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (engine.getTapAConsumedBlocks() < 3 && std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(engine.getTapAConsumedSamples() == 192);
    CHECK(engine.getWorkerStats().sampleRate == 48000.);
    engine.clearClipFlag();
    CHECK(engine.monitorPluginSlotCount() == 0);
    CHECK(engine.monitorInsertDelayMs() == 0.);
    engine.setMonitorEnabled(false);
    CHECK(engine.monitorPluginState()["slots"].size() == 0);
    engine.stop();
}
