// SPDX-License-Identifier: GPL-3.0-or-later
#include "TabPluginRender.h"
#include "../host/worker/TabRenderIpc.h"
#include "MonitorPaths.h"
#include <limits>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

namespace {
using choralim::app::renderTabPlugins;
using choralim::app::TabVoice;
using Stereo = std::array<std::vector<float>, 2>;
namespace tab = choralim::host::tab;

juce::String gainFixture()
{
   #if defined(CHORALIM_BUILTIN_GAIN_VST3)
    const juce::String bundled = CHORALIM_BUILTIN_GAIN_VST3;
   #else
    const juce::String bundled;
   #endif
    return juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_GAIN_VST3", bundled);
}

Stereo impulses()
{
    Stereo samples;
    for (auto& channel : samples) channel.resize(1103);
    samples[0][3] = 0.25f;
    samples[1][512] = -0.75f;
    samples[0].back() = -0.5f;
    return samples;
}

TEST_CASE("Tab playback bypass and failed requests leave both source channels intact", "[tab-plugins]")
{
    auto audio = impulses();
    const auto original = audio;
    renderTabPlugins({}, audio, 48000, 1, {}, {});
    CHECK(audio == original);
    const juce::TemporaryFile missing(".vst3");
    const auto path = missing.getFile().getFullPathName();
    CHECK_THROWS_AS(renderTabPlugins({}, audio, 48000, 1, path, {}), std::runtime_error);
    CHECK_THROWS_AS(renderTabPlugins({}, audio, 48000, 1, {}, path), std::runtime_error);
    CHECK_THROWS_AS(renderTabPlugins({}, audio, 48000, 0, {}, path), std::runtime_error);
    CHECK_THROWS_AS(renderTabPlugins({}, audio, NAN, 1, path, {}), std::runtime_error);
    CHECK(audio == original);
    audio[1].pop_back();
    CHECK_THROWS_AS(renderTabPlugins({}, audio, 48000, 1, {}, path), std::runtime_error);
}

TEST_CASE("An invalid VST3 fails in the isolated tab worker", "[tab-plugins]")
{
    const juce::TemporaryFile invalid(".vst3");
    REQUIRE(invalid.getFile().create().wasOk());
    auto audio = impulses();
    CHECK_THROWS_WITH(renderTabPlugins({}, audio, 48000, 1, {}, invalid.getFile().getFullPathName()),
                      "Could not open this VST3 as an audio effect.");
    CHECK(audio == impulses());
}

TEST_CASE("Tab worker rejects inconsistent shared dimensions and cleans up its session", "[tab-plugins]")
{
    const auto bytes = tab::mappingSize(32, 0);
    const auto token = juce::Uuid().toString().substring(0, 24) + "_" + juce::String(static_cast<int>(bytes));
    {
        tab::Mapping session;
        session.attach(token.toStdString(), true);
        auto& header = *session.header;
        header.frames = 33;
        header.rate = 48000;
        header.result.store(tab::Result::ready, std::memory_order_release);
        juce::ChildProcess worker;
        REQUIRE(worker.start(juce::StringArray{workerPath, "--render-tab", token}, 0));
        const bool done = worker.waitForProcessToFinish(10000);
        if (!done) worker.kill();
        REQUIRE(done);
        CHECK(worker.getExitCode() != 0);
        CHECK(header.result.load(std::memory_order_acquire) == tab::Result::invalid);
    }
    tab::Mapping expired;
    CHECK_THROWS_AS(expired.attach(token.toStdString(), false), std::runtime_error);
}

TEST_CASE("Tab effect preserves stereo ordering and handles partial blocks", "[tab-plugins][fixture]")
{
    const auto gain = gainFixture();
    if (gain.isEmpty()) SKIP("Set CHORALIM_TEST_GAIN_VST3 to the half-gain VST3 fixture.");
    auto audio = impulses();
    CHECK_THROWS_AS(renderTabPlugins({}, audio, 48000, 1, gain, {}), std::runtime_error);
    REQUIRE(audio == impulses());
    renderTabPlugins({}, audio, 48000, 0.5, {}, gain);
    auto expected = impulses();
    for (auto& channel : expected)
        for (auto& value : channel) value *= 0.5f;
    CHECK(audio == expected);
}

TEST_CASE("Offline rendering refuses malformed, oversized, and duplicate sessions", "[tab-plugins][host-edge]")
{
    CHECK_THROWS_AS(tab::mappingSize(0, 1), std::runtime_error);
    CHECK_THROWS_AS(tab::mappingSize(tab::maxFrames + 1, 0), std::runtime_error);
    CHECK_THROWS_AS(tab::mappingSize(1, tab::maxEvents + 1), std::runtime_error);
    const auto prefix = juce::Uuid().toString().substring(0, 24).toStdString() + "_";
    for (const auto& token : std::array<std::string, 6>{
            "bad", prefix + "0", prefix + "a", prefix + "10000_", prefix + "999999999999999999999",
            prefix + std::to_string(tab::mappingSize(tab::maxFrames, tab::maxEvents) + 1)}) {
        tab::Mapping bad;
        CHECK_THROWS_AS(bad.attach(token, true), std::runtime_error);
        CHECK(bad.header == nullptr);
    }

    tab::Mapping owner;
    const auto token = prefix + std::to_string(tab::mappingSize(1, 0));
    owner.attach(token, true);
    owner.header->frames = 1;
    {
        tab::Mapping duplicate;
        CHECK_THROWS_AS(duplicate.attach(token, true), std::runtime_error);
    }
    tab::Mapping reader;
    reader.attach(token, false);
    CHECK(reader.header->frames == 1);
    CHECK(reader.header->magic == tab::protocolMagic);
    CHECK(reader.header->result.load() == tab::Result::waiting);
}

TEST_CASE("Tab worker validates ordered event data before loading a plug-in", "[tab-plugins][host-edge]")
{
    auto invoke = [](const juce::String& token) {
        juce::ChildProcess worker;
        REQUIRE(worker.start(juce::StringArray{workerPath, "--render-tab", token}, 0));
        const bool done = worker.waitForProcessToFinish(10000);
        if (!done) worker.kill();
        REQUIRE(done);
        REQUIRE(worker.getExitCode() == 1);
    };
    invoke("missing");
    const juce::TemporaryFile absent(".vst3");
    auto submit = [&](tab::Event second) {
        constexpr std::uint32_t frames = 32;
        const auto bytes = tab::mappingSize(frames, 2);
        const auto token = juce::Uuid().toString().substring(0, 24) + "_" + juce::String(static_cast<int>(bytes));
        tab::Mapping request;
        request.attach(token.toStdString(), true);
        auto& job = *request.header;
        job.frames = frames;
        job.rate = 48000;
        job.eventCount = 2;
        absent.getFile().getFullPathName().copyToUTF8(job.instrument, sizeof(job.instrument));
        request.events()[0] = {1, {0xe0, 0, 64}};
        request.events()[1] = second;
        job.result.store(tab::Result::ready, std::memory_order_release);
        invoke(token);
        return job.result.load(std::memory_order_acquire);
    };
    CHECK(submit({0, {0xe0, 0, 64}}) == tab::Result::invalid);
    CHECK(submit({33, {0x80, 0, 0}}) == tab::Result::invalid);
    CHECK(submit({1, {0xb0, 0, 0}}) == tab::Result::invalid);
    CHECK(submit({1, {0x90, 128, 0}}) == tab::Result::invalid);
    CHECK(submit({1, {0xe0, 0, 128}}) == tab::Result::invalid);
    // An end-of-buffer release on channel 16 is legal. The missing plug-in
    // must be reported only after validating the entire event stream.
    CHECK(submit({32, {0x8f, 127, 0}}) == tab::Result::instrument);
}

TEST_CASE("A rejected instrument leaves stereo intact after scheduling overlapping events", "[tab-plugins][host-edge]")
{
    const auto gain = gainFixture();
    if (gain.isEmpty()) SKIP("Set CHORALIM_TEST_GAIN_VST3 to the half-gain VST3 fixture.");
    // A non-instrument fixture rejects every request after event validation.
    // Probe a re-strike, fractional pitch, independent bend channels, a
    // clipped end time and invalid inputs without synthesizing any audio.
    const std::array voices{
        TabVoice{.010, .030, 60, 1, 0, 1},
        TabVoice{0, .020, 60.25, .5, 2, 1},
        TabVoice{0, .010, 60, .5, 0, 0},
        TabVoice{0, .012, 60, .5, 0, 0, {0.f, 300.f, -300.f}, .004},
        TabVoice{-1., .010, 60, .5},
        TabVoice{0, NAN, 60, .5},
        TabVoice{0, .010, 128, .5},
        TabVoice{0, .010, 60, 0}
    };
    auto audio = impulses();
    CHECK_THROWS_WITH(renderTabPlugins(voices, audio, 48000, 1, gain, {}),
                      "Could not open this VST3 as a MIDI instrument.");
    CHECK(audio == impulses());
}

TEST_CASE("Offline effects bound overloads and discard both channels on nonfinite output", "[tab-plugins][host-edge]")
{
    const auto gain = gainFixture();
    if (gain.isEmpty()) SKIP("Set CHORALIM_TEST_GAIN_VST3 to the half-gain VST3 fixture.");
    auto audio = impulses();
    audio[0][0] = -4;
    audio[1][0] = 4;
    renderTabPlugins({}, audio, 48000, 1, {}, gain);
    CHECK(audio[0][0] == -1.f);
    CHECK(audio[1][0] == 1.f);
    audio[1].back() = std::numeric_limits<float>::infinity();
    const auto prior = audio;
    CHECK_THROWS_WITH(renderTabPlugins({}, audio, 48000, 1, {}, gain),
                      "The plug-in returned invalid audio.");
    CHECK(audio == prior);
}

// Probe fixture emits a +/- 0.5 impulse for MIDI on/off on the left and
// sampleRate / 96000 on the right, with 29 samples of reported latency.
TEST_CASE("Instrument events retain timeline position through speed, latency and gain", "[tab-plugins][fixture]")
{
    auto probe = juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_EVENT_VST3", {});
#ifdef CHORALIM_BUILTIN_EVENT_VST3
    if (probe.isEmpty()) probe = CHORALIM_BUILTIN_EVENT_VST3;
#endif
    if (probe.isEmpty()) SKIP("Set CHORALIM_TEST_EVENT_VST3 to the MIDI event probe fixture.");
    const auto gain = gainFixture();
    const std::array voices{ TabVoice{ 0.01, 0.0225, 60, 0.75, 0, 1 } };
    for (double speed : {0.5, 1.0, 1.5}) {
        auto audio = impulses();
        const bool withFx = speed == 1.5 && gain.isNotEmpty();
        renderTabPlugins(voices, audio, 48000, speed, probe, withFx ? gain : juce::String{});
        const auto scale = withFx ? 0.5f : 1.0f;
        Stereo expected;
        for (auto& channel : expected) channel.resize(1103);
        expected[0][480] = 0.5f * scale;
        expected[0][1080] = -0.5f * scale;
        expected[1][480] = expected[1][1080] = static_cast<float>(speed * 0.5) * scale;
        CHECK(audio == expected);
    }
}
} // namespace
