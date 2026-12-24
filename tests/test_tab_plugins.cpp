// SPDX-License-Identifier: GPL-3.0-or-later
#include "TabPluginRender.h"
#include "../host/worker/TabRenderIpc.h"
#include "MonitorPaths.h"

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

// Probe fixture emits a +/- 0.5 impulse for MIDI on/off on the left and
// sampleRate / 96000 on the right, with 29 samples of reported latency.
TEST_CASE("Instrument events retain timeline position through speed, latency and gain", "[tab-plugins][fixture]")
{
    const auto probe = juce::SystemStats::getEnvironmentVariable("CHORALIM_TEST_EVENT_VST3", {});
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
