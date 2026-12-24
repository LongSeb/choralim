// SPDX-License-Identifier: GPL-3.0-or-later
#include "AudioEngine.h"
#include "CoreAudioRouting.h"
#include "FakeAudioIODevice.h"

#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <chrono>
#include <thread>
#include <vector>

namespace {
namespace ca = choralim::app;

// Register a deterministic type before JUCE scans. The test binary does not
// link CoreAudioRouting.cpp and cannot open the user's physical audio device.
class TestInterface final : public juce::AudioIODeviceType {
public:
    explicit TestInterface(const juce::String& name = "CoreAudio") : AudioIODeviceType(name) {}
    bool attached = true;
    bool duplex = false;
    int channels = 2;
    juce::Array<int> sizes{16, 32, 64, 96, 128, 256, 512};
    void scanForDevices() override {}
    juce::StringArray getDeviceNames(bool) const override
    {
        return attached ? juce::StringArray{"Test A", "Test B"} : juce::StringArray{};
    }
    int getDefaultDeviceIndex(bool) const override { return 0; }
    int getIndexOfDevice(juce::AudioIODevice* d, bool) const override
    {
        return d == nullptr ? -1 : getDeviceNames(false).indexOf(d->getName());
    }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice(const juce::String& out, const juce::String& in) override
    {
        if (!attached) return nullptr;
        auto device = std::make_unique<FakeAudioIODevice>(in.isEmpty() ? out : in,
            duplex || in.isNotEmpty(), duplex || out.isNotEmpty(), channels, 13);
        device->sizes = sizes;
        return device.release();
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

TEST_CASE("Engine recovers a sparse saved input configuration and abandons calibration on clock change", "[engine]")
{
    juce::ScopedJuceInitialiser_GUI init;
    ca::AudioEngine engine;
    REQUIRE(engine.start(nullptr).isEmpty());
    auto& manager = engine.getDeviceManager();
    auto setup = manager.getAudioDeviceSetup();
    setup.useDefaultInputChannels = false;
    setup.inputChannels.clear();
    setup.inputChannels.setBit(0);
    setup.sampleRate = 48000;
    REQUIRE(manager.setAudioDeviceSetup(setup, true).isEmpty());
    engine.setInputChannelIndex(1);
    CHECK_FALSE(engine.getDeviceStatus().inputChannelActive);
    const auto saved = engine.createDeviceStateXml();
    REQUIRE(saved != nullptr);
    engine.stop();
    REQUIRE(engine.start(saved.get()).isEmpty());
    REQUIRE(engine.getDeviceStatus().inputChannelActive);
    engine.getCalibrationSession().startSession();
    REQUIRE(engine.getCalibrationSession().getSnapshot().active);
    REQUIRE(engine.applyAudioConfig("CoreAudio", "Test A", "Test A", 0, 44100, 64).isEmpty());
    CHECK_FALSE(engine.getCalibrationSession().getSnapshot().active);
    REQUIRE(engine.applyAudioConfig("CoreAudio", "Test B", "Test B", 99, 0, 0).isEmpty());
    CHECK(engine.getInputChannelIndex() == 0);
    auto* io = dynamic_cast<FakeAudioIODevice*>(manager.getCurrentAudioDevice());
    REQUIRE(io != nullptr);
    REQUIRE(io->callback() != nullptr);
    REQUIRE(engine.takeTransport().startRecording(io->getCurrentSampleRate()));
    io->stop();
    CHECK_FALSE(engine.takeTransport().isRecording());
    engine.stop();
}

TEST_CASE("Engine tolerates no interfaces and recovers a fixed-buffer mono device", "[engine]")
{
    juce::ScopedJuceInitialiser_GUI init;
    ca::AudioEngine engine;
    auto* type = dynamic_cast<TestInterface*>(engine.getDeviceManager().getCurrentDeviceTypeObject());
    REQUIRE(type != nullptr);
    type->attached = false;
    CHECK(engine.start(nullptr).isNotEmpty());
    CHECK_FALSE(engine.getDeviceStatus().isOpen);
    CHECK_FALSE(engine.getWorkerStats().running);
    CHECK_FALSE(engine.takeTransport().startRecording(48000));
    engine.stop();

    type->attached = true;
    type->channels = 1;
    type->sizes.clear();
    REQUIRE(engine.start(nullptr).isEmpty());
    CHECK(engine.getDeviceStatus().numInputChannels == 1);
    CHECK(engine.getDeviceStatus().inputChannelActive);
    CHECK(engine.getDeviceStatus().bufferSize == 512);
    CHECK(engine.getAudioDevicesJson()["bufferSizes"].size() == 0);
    engine.stop();

    // A new backend can expose the same hardware with only one permitted size.
    auto alternate = std::make_unique<TestInterface>("Other backend");
    alternate->sizes = {512};
    engine.getDeviceManager().addAudioDeviceType(std::move(alternate));
    REQUIRE(engine.applyAudioConfig("Other backend", "Test B", "Test B", 0, 48000, 0).isEmpty());
    CHECK(engine.getDeviceStatus().bufferSize == 512);
    CHECK(engine.getDeviceStatus().deviceName == "Test B");
}

TEST_CASE("Oversized callbacks keep every dry sample and leave extra monitor buses silent", "[engine]")
{
    juce::ScopedJuceInitialiser_GUI init;
    ca::AudioEngine engine;
    auto* type = dynamic_cast<TestInterface*>(engine.getDeviceManager().getCurrentDeviceTypeObject());
    REQUIRE(type != nullptr);
    type->channels = 4;
    type->sizes.add(16384);
    REQUIRE(engine.start(nullptr).isEmpty());
    auto& manager = engine.getDeviceManager();
    auto setup = manager.getAudioDeviceSetup();
    setup.useDefaultOutputChannels = false;
    setup.outputChannels.setRange(0, 4, true);
    setup.bufferSize = 16384;
    setup.sampleRate = 48000.;
    REQUIRE(manager.setAudioDeviceSetup(setup, true).isEmpty());
    auto* io = dynamic_cast<FakeAudioIODevice*>(manager.getCurrentAudioDevice());
    REQUIRE(io != nullptr);
    REQUIRE(io->callback() != nullptr);
    REQUIRE(io->getActiveOutputChannels().countNumberOfSetBits() == 4);

    engine.setMonitorEnabled(true);
    engine.setDcFilterEnabled(false);
    engine.setInputTrimDb(0);
    constexpr int count = 8192 + 37;
    std::vector<float> dry(count), left(count), right(count), auxA(count, .5f), auxB(count, -.5f);
    dry[0] = .25f;
    dry[8191] = -.5f;
    dry[8192] = .125f;
    dry.back() = -.25f;
    const float* inputs[]{dry.data(), dry.data(), dry.data(), dry.data()};
    float* outputs[]{left.data(), right.data(), auxA.data(), auxB.data()};
    auto& take = engine.takeTransport();
    REQUIRE(take.startRecording(48000));
    io->callback()->audioDeviceIOCallbackWithContext(inputs, 4, outputs, 4, 0, {});
    CHECK(take.sampleCount() == 0);
    CHECK(auxA.front() == .5f);
    io->callback()->audioDeviceIOCallbackWithContext(inputs, 4, outputs, 4, count, {});
    take.stopRecording();
    CHECK(take.copySamples() == dry);
    CHECK(left == dry);
    CHECK(right == dry);
    CHECK(std::ranges::all_of(auxA, [](float x) { return x == 0; }));
    CHECK(std::ranges::all_of(auxB, [](float x) { return x == 0; }));
}

TEST_CASE("Device disconnects interrupt capture and playback without losing the buffered take", "[engine]")
{
    juce::ScopedJuceInitialiser_GUI init;
    ca::AudioEngine engine;
    REQUIRE(engine.start(nullptr).isEmpty());
    auto* io = dynamic_cast<FakeAudioIODevice*>(engine.getDeviceManager().getCurrentAudioDevice());
    REQUIRE(io != nullptr);
    REQUIRE(io->callback() != nullptr);
    engine.setDcFilterEnabled(false);
    engine.setInputTrimDb(0);
    // A not-yet-configured interface has no clock. The engine falls back to
    // 48 kHz, but JUCE cannot dispatch buffers until the driver reports a size.
    io->changeFormat(0, 0);
    auto& take = engine.takeTransport();
    REQUIRE(take.startRecording(48000));
    take.stopRecording();
    io->changeFormat(48000, 64);
    REQUIRE(take.startRecording(48000));
    std::array<float, 64> dry{};
    dry.back() = .25f;
    const float* inputs[]{dry.data(), dry.data()};
    std::array<float, 64> left{}, right{};
    float* outputs[]{left.data(), right.data()};
    auto* callbacks = io->callback();
    callbacks->audioDeviceIOCallbackWithContext(inputs, 2, outputs, 2, 64, {});
    io->stop();
    CHECK_FALSE(take.isRecording());
    CHECK(take.error().find("device stopped") != std::string::npos);
    REQUIRE(take.sampleCount() == 64);
    CHECK(take.copySamples().back() == dry.back());
    io->start(callbacks);
    REQUIRE(take.play());
    io->stop();
    CHECK_FALSE(take.isPlaying());
    CHECK(take.sampleCount() == 64);
    io->changeFormat(44100, 128);
    io->start(callbacks);
    CHECK(take.play());
    CHECK(take.error().empty());
    CHECK(take.sampleRate() == 48000);
}

TEST_CASE("Duplex device names stay visible for one-sided streams without inventing a live input", "[engine]")
{
    juce::ScopedJuceInitialiser_GUI init;
    ca::AudioEngine engine;
    auto& manager = engine.getDeviceManager();
    auto* type = dynamic_cast<TestInterface*>(manager.getCurrentDeviceTypeObject());
    REQUIRE(type != nullptr);
    type->duplex = true;
    REQUIRE(engine.start(nullptr).isEmpty());
    for (const bool input : {false, true}) {
        auto setup = manager.getAudioDeviceSetup();
        setup.inputDeviceName = input ? "Test A" : "";
        setup.outputDeviceName = input ? "" : "Test B";
        REQUIRE(manager.setAudioDeviceSetup(setup, true).isEmpty());
        const auto status = engine.getDeviceStatus();
        const auto devices = engine.getAudioDevicesJson();
        REQUIRE(status.isOpen);
        CHECK(status.inputChannelActive == input);
        CHECK(status.inputDeviceName == status.deviceName);
        CHECK(status.outputDeviceName == status.deviceName);
        CHECK(devices["currentInputDevice"].toString() == status.deviceName);
        CHECK(devices["currentOutputDevice"].toString() == status.deviceName);
        CHECK(static_cast<bool>(devices["inputChannelActive"]) == input);
    }
}
