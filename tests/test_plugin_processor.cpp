// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// ChoralimPluginProcessor (JUCE 8 DAW insert) smoke tests:
//   * reports 0 samples of latency (Insert Slot 1 before an amp sim),
//   * passes audio through bit-identically,
//   * performs zero heap allocations inside processBlock(),
//   * forwards channel 0 (Dry DI) to the DualPathRouter Tap A ring exactly.
//
// Headless-safe: no editor is created and no audio device is opened; the JUCE
// message system is initialised only for the lifetime of each test case.

#include "PluginProcessor.h"

#include <choralim/core/rt_safety.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

namespace cc = choralim::core;

namespace
{

constexpr double kSampleRate = 48000.0;
constexpr int kBlockSize = 128;
constexpr int kBlocks = 64;

// Silent (non-aborting, non-allocating) violation handler: violations stay
// observable through getRealTimeAllocationCount() and fail the test cleanly.
void silentViolationHandler() noexcept {}

class ScopedSilentViolationHandler
{
public:
    ScopedSilentViolationHandler() noexcept { cc::setRTAllocViolationHandler(&silentViolationHandler); }
    ~ScopedSilentViolationHandler() { cc::setRTAllocViolationHandler(nullptr); }

    ScopedSilentViolationHandler(const ScopedSilentViolationHandler&) = delete;
    ScopedSilentViolationHandler& operator=(const ScopedSilentViolationHandler&) = delete;
};

// Deterministic, distinct content per channel (no subnormals, no -0.0f).
float sampleFor(int channel, int index)
{
    constexpr double twoPi = 2.0 * std::numbers::pi;
    const double t = static_cast<double>(index) / kSampleRate;
    const double f = 82.4069 * static_cast<double>(channel + 1);
    const double env = 0.3 + 0.5 * std::exp(-2.0 * t);
    return static_cast<float>(env * (0.7 * std::sin(twoPi * f * t + 0.25 * channel)
                                     + 0.2 * std::sin(twoPi * 3.0 * f * t)));
}

struct ProcessorFixture
{
    // Headless JUCE initialisation (MessageManager etc.) scoped to the test.
    juce::ScopedJuceInitialiser_GUI juceInit;
    std::unique_ptr<ChoralimPluginProcessor> processor = std::make_unique<ChoralimPluginProcessor>();

    void prepare()
    {
        processor->setRateAndBufferSizeDetails(kSampleRate, kBlockSize);
        processor->prepareToPlay(kSampleRate, kBlockSize);
    }

    int inputs() const { return processor->getTotalNumInputChannels(); }
    int outputs() const { return processor->getTotalNumOutputChannels(); }
    int bufferChannels() const { return std::max(inputs(), outputs()); }

    void drainTapA(std::vector<float>* sink = nullptr)
    {
        std::array<float, 512> chunk{};
        auto& router = processor->getRouter();
        for (;;)
        {
            const auto got = static_cast<std::size_t>(router.popTapASamples(std::span<float>(chunk)));
            if (got == 0)
                break;
            if (sink != nullptr)
                sink->insert(sink->end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(got));
        }
        cc::AudioBlockMetadata meta{};
        while (router.popTapAMetadata(meta))
        {
        }
    }

    ~ProcessorFixture()
    {
        if (processor != nullptr)
            processor->releaseResources();
        processor.reset(); // destroy before the JUCE initialiser shuts down
    }
};

struct RunResult
{
    std::uint64_t allocations = 0;
    bool inRealTimeSection = false;
    bool outputBitIdentical = true;
    int firstMismatchBlock = -1;
    int firstMismatchChannel = -1;
};

// Runs kBlocks blocks through processBlock() under an RTAllocGuard. All buffers
// are allocated before the guard; assertions happen after it.
RunResult runGuardedBlocks(ChoralimPluginProcessor& processor, int numChannels, int channelsToCompare)
{
    const auto totalSamples = static_cast<std::size_t>(kBlocks * kBlockSize);

    std::vector<std::vector<float>> source(static_cast<std::size_t>(numChannels), std::vector<float>(totalSamples));
    for (int ch = 0; ch < numChannels; ++ch)
        for (std::size_t i = 0; i < totalSamples; ++i)
            source[static_cast<std::size_t>(ch)][i] = sampleFor(ch, static_cast<int>(i));

    juce::AudioBuffer<float> buffer(numChannels, kBlockSize);
    juce::MidiBuffer midi;
    midi.ensureSize(256);

    RunResult result;
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        result.inRealTimeSection = cc::isInRealTimeSection();

        for (int b = 0; b < kBlocks; ++b)
        {
            const std::size_t offset = static_cast<std::size_t>(b) * static_cast<std::size_t>(kBlockSize);
            for (int ch = 0; ch < numChannels; ++ch)
                std::memcpy(buffer.getWritePointer(ch), source[static_cast<std::size_t>(ch)].data() + offset,
                            sizeof(float) * static_cast<std::size_t>(kBlockSize));

            midi.clear();
            processor.processBlock(buffer, midi);

            for (int ch = 0; ch < channelsToCompare; ++ch)
            {
                const bool same = std::memcmp(buffer.getReadPointer(ch),
                                              source[static_cast<std::size_t>(ch)].data() + offset,
                                              sizeof(float) * static_cast<std::size_t>(kBlockSize)) == 0;
                if (!same && result.outputBitIdentical)
                {
                    result.outputBitIdentical = false;
                    result.firstMismatchBlock = b;
                    result.firstMismatchChannel = ch;
                }
            }
        }

        result.allocations = static_cast<std::uint64_t>(cc::getRealTimeAllocationCount());
    }
    return result;
}

} // namespace

TEST_CASE("ChoralimPluginProcessor reports zero latency", "[plugin][latency]")
{
    ProcessorFixture fx;
    fx.prepare();

    CHECK(fx.processor->getLatencySamples() == 0);
    CHECK(fx.inputs() >= 1);
    CHECK(fx.outputs() >= 1);
}

TEST_CASE("ChoralimPluginProcessor passes audio bit-identically with zero RT allocations",
          "[plugin][passthrough][rt][alloc]")
{
    const ScopedSilentViolationHandler silent;
    ProcessorFixture fx;
    fx.prepare();
    REQUIRE(fx.processor->getLatencySamples() == 0);

    const int numChannels = fx.bufferChannels();
    const int compared = std::min(fx.inputs(), fx.outputs());
    REQUIRE(numChannels >= 1);
    REQUIRE(compared >= 1);

    fx.drainTapA();
    const RunResult r = runGuardedBlocks(*fx.processor, numChannels, compared);
    fx.drainTapA();

    INFO("channels in buffer " << numChannels << ", compared " << compared
         << ", first mismatch block " << r.firstMismatchBlock << " channel " << r.firstMismatchChannel);
    CHECK(r.inRealTimeSection);
    REQUIRE(r.allocations == 0);
    CHECK(r.outputBitIdentical);
}

TEST_CASE("ChoralimPluginProcessor forwards exact channel-0 Dry DI to Tap A", "[plugin][tapA]")
{
    const ScopedSilentViolationHandler silent;
    ProcessorFixture fx;
    fx.prepare();

    // The plugin ships with a lossless Tap A (0 dB trim, DC filter off), so the
    // DAW's channel 0 must arrive sample-for-sample with no configuration.
    const auto& router = fx.processor->getRouter();
    REQUIRE(router.getInputTrimDb() == 0.0f);
    REQUIRE_FALSE(router.isDcFilterEnabled());

    const int numChannels = fx.bufferChannels();
    const int compared = std::min(fx.inputs(), fx.outputs());
    REQUIRE(numChannels >= 1);

    fx.drainTapA();
    const RunResult r = runGuardedBlocks(*fx.processor, numChannels, compared);

    std::vector<float> tapA;
    tapA.reserve(static_cast<std::size_t>(kBlocks * kBlockSize));
    fx.drainTapA(&tapA);

    CHECK(r.allocations == 0);
    CHECK(r.outputBitIdentical);

    REQUIRE(tapA.size() == static_cast<std::size_t>(kBlocks * kBlockSize));
    std::size_t firstMismatch = tapA.size();
    for (std::size_t i = 0; i < tapA.size(); ++i)
    {
        const float expected = sampleFor(0, static_cast<int>(i));
        if (std::memcmp(&tapA[i], &expected, sizeof(float)) != 0)
        {
            firstMismatch = i;
            break;
        }
    }
    INFO("first Tap A mismatch at sample " << firstMismatch);
    CHECK(firstMismatch == tapA.size());
}
