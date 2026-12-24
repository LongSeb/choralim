// SPDX-License-Identifier: Apache-2.0
//
// Deterministic unit & stress tests for Choralim audio routing policy, lock-free
// AsyncAudioBridge drift compensation, and SplitAudioIODevice integration.
// Zero hardware audio devices are opened or started by any test in this file.

#include "AsyncAudioBridge.h"
#include "AudioRoutingPolicy.h"

#include <choralim/core/rt_safety.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

#if defined(CHORALIM_ROUTING_TESTS_WITH_JUCE)
#  include "SplitAudioIODevice.h"
#  include "FakeAudioIODevice.h"
#  if JUCE_MAC
#    include <CoreFoundation/CoreFoundation.h>
#    include <chrono>
#  endif
#endif

namespace {

constexpr double kTwoPi = 6.28318530717958647692;

struct DriftSimConfig {
    double nominalInRate = 48000.0;
    double nominalOutRate = 48000.0;
    double driftPpm = 0.0;          // positive => input hardware clock faster than output
    int inBlockSize = 64;
    int outBlockSize = 64;
    double durationSec = 20.0;
    double inputStartDelaySec = 0.0;
    double outputStartDelaySec = 0.0;
    double jitterHalfRangeSec = 0.0;
    double toneHz = 440.0;
    bool checkRtAllocations = false;
    std::uint32_t seed = 42;
};

struct DriftSimResult {
    choralim::app::AsyncAudioBridge::Stats stats;
    double measuredSnrDb = 0.0;      // 2-second rigid crystal-frequency phase-locked SNR
    double shortWindowSnrDb = 0.0;   // 100 ms audio purity (THD+N / resampling fidelity)
    double maxStepAfterLock = 0.0;
    double maxFillDeviationAfterLock = 0.0;
    std::uint64_t rtAllocations = 0;
    std::size_t outputSamplesCollected = 0;
};

// Discrete-event dual-clock simulator driving pushInputBlock() and pullOutputBlock()
// in strict chronological order with optional startup skew and callback jitter.
DriftSimResult runDriftSimulation(const DriftSimConfig& cfg)
{
    choralim::app::AsyncAudioBridge bridge;
    bridge.prepare(cfg.nominalInRate, cfg.nominalOutRate, cfg.inBlockSize, cfg.outBlockSize, 2);

    const double actualInRate = cfg.nominalInRate * (1.0 + cfg.driftPpm * 1.0e-6);
    const double actualOutRate = cfg.nominalOutRate;
    const double inPeriodSec = static_cast<double>(cfg.inBlockSize) / actualInRate;
    const double outPeriodSec = static_cast<double>(cfg.outBlockSize) / actualOutRate;

    std::mt19937 rng(cfg.seed);
    std::uniform_real_distribution<double> jitterDist(-cfg.jitterHalfRangeSec, cfg.jitterHalfRangeSec);

    std::vector<float> inL(static_cast<std::size_t>(cfg.inBlockSize), 0.0f);
    std::vector<float> inR(static_cast<std::size_t>(cfg.inBlockSize), 0.0f);
    std::vector<float> outL(static_cast<std::size_t>(cfg.outBlockSize), 0.0f);
    std::vector<float> outR(static_cast<std::size_t>(cfg.outBlockSize), 0.0f);

    const float* inPtrs[2] = { inL.data(), inR.data() };
    float* outPtrs[2] = { outL.data(), outR.data() };

    // Collect the final 2 seconds of output for sinusoidal SNR measurement.
    const double analyzeStartSec = std::max(0.0, cfg.durationSec - 2.0);
    std::vector<double> tailL;
    tailL.reserve(static_cast<std::size_t>(actualOutRate * 2.1));

    double nextInNominal = cfg.inputStartDelaySec + inPeriodSec;
    double nextOutNominal = cfg.outputStartDelaySec + outPeriodSec;
    double nextInTime = nextInNominal;
    double nextOutTime = nextOutNominal;

    std::uint64_t inSampleIndex = 0;
    std::size_t outSamplesTotal = 0;

    // Expected max per-sample step for a 0.5-amplitude sine at toneHz (plus generous margin).
    double prevOutL = 0.0;
    bool havePrevOut = false;
    double maxStepAfterLock = 0.0;
    double maxFillDevAfterLock = 0.0;
    const double lockCheckSec = std::max(cfg.inputStartDelaySec, cfg.outputStartDelaySec) + 3.0;

    // Warm TLS before entering RT section if checking allocations.
    if (cfg.checkRtAllocations) {
        choralim::core::enterRealTimeSection();
        choralim::core::exitRealTimeSection();
        choralim::core::resetRealTimeAllocationCount();
    }

    const std::int64_t baseNs = 1'000'000'000LL;

    while (std::min(nextInTime, nextOutTime) <= cfg.durationSec) {
        if (nextInTime <= nextOutTime) {
            const double tSec = nextInTime;
            const auto nowNs = baseNs + static_cast<std::int64_t>(std::llround(tSec * 1.0e9));

            for (int i = 0; i < cfg.inBlockSize; ++i) {
                const double phase = kTwoPi * cfg.toneHz * (static_cast<double>(inSampleIndex + static_cast<std::uint64_t>(i)) / actualInRate);
                inL[static_cast<std::size_t>(i)] = static_cast<float>(0.5 * std::sin(phase));
                inR[static_cast<std::size_t>(i)] = static_cast<float>(0.5 * std::cos(phase));
            }
            inSampleIndex += static_cast<std::uint64_t>(cfg.inBlockSize);

            if (cfg.checkRtAllocations) {
                const choralim::core::RTAllocGuard guard;
                bridge.pushInputBlock(inPtrs, 2, cfg.inBlockSize, nowNs, false);
            } else {
                bridge.pushInputBlock(inPtrs, 2, cfg.inBlockSize, nowNs, false);
            }

            nextInNominal += inPeriodSec;
            const double jitter = cfg.jitterHalfRangeSec > 0.0 ? jitterDist(rng) : 0.0;
            nextInTime = std::max(tSec + 1.0e-6, nextInNominal + jitter);
        } else {
            const double tSec = nextOutTime;
            const auto nowNs = baseNs + static_cast<std::int64_t>(std::llround(tSec * 1.0e9));

            if (cfg.checkRtAllocations) {
                const choralim::core::RTAllocGuard guard;
                bridge.pullOutputBlock(outPtrs, 2, cfg.outBlockSize, nowNs, false);
            } else {
                bridge.pullOutputBlock(outPtrs, 2, cfg.outBlockSize, nowNs, false);
            }

            const auto stats = bridge.getStats();
            if (tSec >= lockCheckSec) {
                const double fillDev = std::abs(stats.estimatedFillFrames - stats.targetContinuousFillFrames);
                maxFillDevAfterLock = std::max(maxFillDevAfterLock, fillDev);
            }

            for (int i = 0; i < cfg.outBlockSize; ++i) {
                const double s = static_cast<double>(outL[static_cast<std::size_t>(i)]);
                if (havePrevOut && tSec >= lockCheckSec)
                    maxStepAfterLock = std::max(maxStepAfterLock, std::abs(s - prevOutL));
                prevOutL = s;
                havePrevOut = true;

                if (tSec >= analyzeStartSec)
                    tailL.push_back(s);
            }

            outSamplesTotal += static_cast<std::size_t>(cfg.outBlockSize);
            nextOutNominal += outPeriodSec;
            const double jitter = cfg.jitterHalfRangeSec > 0.0 ? jitterDist(rng) : 0.0;
            nextOutTime = std::max(tSec + 1.0e-6, nextOutNominal + jitter);
        }
    }

    DriftSimResult result;
    result.stats = bridge.getStats();
    result.maxStepAfterLock = maxStepAfterLock;
    result.maxFillDeviationAfterLock = maxFillDevAfterLock;
    result.rtAllocations = cfg.checkRtAllocations ? choralim::core::getRealTimeAllocationCount() : 0;
    result.outputSamplesCollected = outSamplesTotal;

    auto computeToneSnrDb = [&](const double* samples, std::size_t N) -> double {
        const double w = kTwoPi * cfg.toneHz / actualOutRate;
        double sumSin = 0.0, sumCos = 0.0, sumSin2 = 0.0, sumCos2 = 0.0, sumSinCos = 0.0;
        for (std::size_t i = 0; i < N; ++i) {
            const double c = std::cos(w * static_cast<double>(i));
            const double s = std::sin(w * static_cast<double>(i));
            sumCos += samples[i] * c;
            sumSin += samples[i] * s;
            sumCos2 += c * c;
            sumSin2 += s * s;
            sumSinCos += s * c;
        }
        const double det = sumCos2 * sumSin2 - sumSinCos * sumSinCos;
        const double a = (sumSin2 * sumCos - sumSinCos * sumSin) / det;
        const double b = (-sumSinCos * sumCos + sumCos2 * sumSin) / det;

        double sigPower = 0.0;
        double errPower = 0.0;
        for (std::size_t i = 0; i < N; ++i) {
            const double ref = a * std::cos(w * static_cast<double>(i))
                             + b * std::sin(w * static_cast<double>(i));
            const double diff = samples[i] - ref;
            sigPower += ref * ref;
            errPower += diff * diff;
        }
        return 10.0 * std::log10(std::max(sigPower, 1.0e-18) / std::max(errPower, 1.0e-18));
    };

    if (tailL.size() >= 1024) {
        result.measuredSnrDb = computeToneSnrDb(tailL.data(), tailL.size());
        const std::size_t shortN = std::min<std::size_t>(tailL.size(), static_cast<std::size_t>(actualOutRate * 0.1));
        result.shortWindowSnrDb = computeToneSnrDb(tailL.data() + (tailL.size() - shortN), shortN);
    }

    return result;
}

} // namespace

//==============================================================================================
// AudioRoutingPolicy tests
//==============================================================================================
TEST_CASE("AudioRoutingPolicy prefers low supported buffers <= 64 at 44.1/48 kHz", "[routing][policy]")
{
    using namespace choralim::app;

    const std::array<int, 8> scarlettAndSpeakers { 16, 32, 64, 96, 128, 256, 512, 1024 };
    CHECK(choosePreferredLowLatencyBufferSize(scarlettAndSpeakers, 44100.0) == 64);
    CHECK(choosePreferredLowLatencyBufferSize(scarlettAndSpeakers, 48000.0) == 64);
    CHECK(choosePreferredLowLatencyBufferSize(scarlettAndSpeakers, 88200.0) == 128);
    CHECK(choosePreferredLowLatencyBufferSize(scarlettAndSpeakers, 96000.0) == 128);
    CHECK(choosePreferredLowLatencyBufferSize(scarlettAndSpeakers, 192000.0) == 256);

    // When 64 is absent, still prefers <= 64 (48 or 32) at 48 kHz.
    const std::array<int, 5> no64 { 16, 32, 48, 96, 128 };
    CHECK(choosePreferredLowLatencyBufferSize(no64, 48000.0) == 48);

    const std::array<int, 3> only32And128 { 16, 32, 128 };
    CHECK(choosePreferredLowLatencyBufferSize(only32And128, 48000.0) == 32);

    // When every supported buffer exceeds 64, selects the smallest supported.
    const std::array<int, 3> largeOnly { 128, 256, 512 };
    CHECK(choosePreferredLowLatencyBufferSize(largeOnly, 48000.0) == 128);

    // Empty / invalid input returns 0.
    const std::array<int, 1> invalid { 0 };
    CHECK(choosePreferredLowLatencyBufferSize(invalid, 48000.0) == 0);
}

TEST_CASE("AudioRoutingPolicy round-trip latency accounting is accurate", "[routing][policy]")
{
    using namespace choralim::app;

    // Same-device duplex at 48 kHz, 64 samples: 100 in + 110 out = 210 samples (~4.375 ms).
    CHECK(computeRoundTripLatencySamples(100, 110, 64, true, true) == 210);
    // Floor at 2 * bufferSize when driver reports 0 hardware latency.
    CHECK(computeRoundTripLatencySamples(0, 0, 64, true, true) == 128);
    // Input-only or output-only device does not double-count inactive direction.
    CHECK(computeRoundTripLatencySamples(90, 0, 64, true, false) == 90);
    CHECK(computeRoundTripLatencySamples(0, 100, 64, false, true) == 100);
}

//==============================================================================================
// Deterministic AsyncAudioBridge Drift Stress Tests
//==============================================================================================
TEST_CASE("AsyncAudioBridge tracks positive and negative clock drift with zero xruns", "[routing][drift]")
{
    for (const int blockSize : { 32, 64, 128 }) {
        for (const double driftPpm : { -250.0, -60.0, 60.0, 250.0, 500.0 }) {
            DriftSimConfig cfg;
            cfg.nominalInRate = 48000.0;
            cfg.nominalOutRate = 48000.0;
            cfg.driftPpm = driftPpm;
            cfg.inBlockSize = blockSize;
            cfg.outBlockSize = blockSize;
            cfg.durationSec = 15.0;
            cfg.toneHz = 440.0;

            const auto res = runDriftSimulation(cfg);
            const double expectedRatio = 1.0 + driftPpm * 1.0e-6;

            INFO("blockSize=" << blockSize << " driftPpm=" << driftPpm
                 << " ratio=" << res.stats.currentRatio
                 << " expected=" << expectedRatio
                 << " snrDb=" << res.measuredSnrDb
                 << " maxFillDev=" << res.maxFillDeviationAfterLock);

            REQUIRE(res.stats.running);
            REQUIRE(res.stats.underruns == 0);
            REQUIRE(res.stats.overflows == 0);
            REQUIRE(res.stats.resyncs == 0);
            CHECK(std::abs(res.stats.currentRatio - expectedRatio) < 1.5e-5);
            CHECK(res.maxFillDeviationAfterLock < 6.0);
            CHECK(res.measuredSnrDb > 80.0);

            // Max sample-to-sample step for 0.5-amp 440 Hz sine at 48 kHz is ~0.0288.
            // Any crackle/pop would produce a much larger discontinuity.
            CHECK(res.maxStepAfterLock < 0.045);
        }
    }
}

TEST_CASE("AsyncAudioBridge long soak at 32 samples 48 kHz (+120 ppm) never crackles or drifts", "[routing][drift][soak]")
{
    // 10 minutes (600 s = 28.8M samples) at +120 ppm: uncompensated FIFO would drift by
    // 3,456 samples (~108 blocks!) and crackle repeatedly. With drift compensation: 0 xruns.
    DriftSimConfig cfg;
    cfg.nominalInRate = 48000.0;
    cfg.nominalOutRate = 48000.0;
    cfg.driftPpm = 120.0;
    cfg.inBlockSize = 32;
    cfg.outBlockSize = 32;
    cfg.durationSec = 600.0;
    cfg.toneHz = 329.63; // E4 open high-E guitar string
    cfg.checkRtAllocations = true;

    const auto res = runDriftSimulation(cfg);
    const double expectedRatio = 1.0 + 120.0e-6;

    REQUIRE(res.rtAllocations == 0);
    REQUIRE(res.stats.underruns == 0);
    REQUIRE(res.stats.overflows == 0);
    REQUIRE(res.stats.resyncs == 0);
    CHECK(std::abs(res.stats.currentRatio - expectedRatio) < 5.0e-6);
    CHECK(res.maxFillDeviationAfterLock < 4.0);
    CHECK(res.measuredSnrDb > 85.0);
    CHECK(res.maxStepAfterLock < 0.035);
}

TEST_CASE("AsyncAudioBridge handles startup skew and callback jitter cleanly", "[routing][drift][jitter]")
{
    SECTION("Input starts 80 ms before output with +/-0.25 ms jitter")
    {
        DriftSimConfig cfg;
        cfg.driftPpm = -85.0;
        cfg.inBlockSize = 64;
        cfg.outBlockSize = 64;
        cfg.durationSec = 15.0;
        cfg.inputStartDelaySec = 0.0;
        cfg.outputStartDelaySec = 0.080;
        cfg.jitterHalfRangeSec = 0.00025;
        cfg.checkRtAllocations = true;

        const auto res = runDriftSimulation(cfg);
        const double expectedRatio = 1.0 + cfg.driftPpm * 1.0e-6;
        INFO("skew-in-first snr2s=" << res.measuredSnrDb << " snr100ms=" << res.shortWindowSnrDb
             << " ratioErrPpm=" << (res.stats.currentRatio - expectedRatio) * 1.0e6);
        REQUIRE(res.rtAllocations == 0);
        REQUIRE(res.stats.underruns == 0);
        REQUIRE(res.stats.overflows == 0);
        REQUIRE(res.stats.resyncs == 0);
        CHECK(std::abs(res.stats.currentRatio - expectedRatio) < 1.0e-5);
        CHECK(res.maxStepAfterLock < 0.045);
        CHECK(res.shortWindowSnrDb > 65.0);
        CHECK(res.measuredSnrDb > 45.0);
    }

    SECTION("Output starts 80 ms before input with +/-0.25 ms jitter")
    {
        DriftSimConfig cfg;
        cfg.driftPpm = 95.0;
        cfg.inBlockSize = 64;
        cfg.outBlockSize = 64;
        cfg.durationSec = 15.0;
        cfg.inputStartDelaySec = 0.080;
        cfg.outputStartDelaySec = 0.0;
        cfg.jitterHalfRangeSec = 0.00025;
        cfg.checkRtAllocations = true;

        const auto res = runDriftSimulation(cfg);
        const double expectedRatio = 1.0 + cfg.driftPpm * 1.0e-6;
        INFO("skew-out-first snr2s=" << res.measuredSnrDb << " snr100ms=" << res.shortWindowSnrDb
             << " ratioErrPpm=" << (res.stats.currentRatio - expectedRatio) * 1.0e6);
        REQUIRE(res.rtAllocations == 0);
        REQUIRE(res.stats.underruns == 0);
        REQUIRE(res.stats.overflows == 0);
        REQUIRE(res.stats.resyncs == 0);
        CHECK(std::abs(res.stats.currentRatio - expectedRatio) < 1.0e-5);
        CHECK(res.maxStepAfterLock < 0.045);
        CHECK(res.shortWindowSnrDb > 65.0);
        CHECK(res.measuredSnrDb > 45.0);
    }
}

TEST_CASE("AsyncAudioBridge supports mismatched nominal rates and asymmetric block sizes", "[routing][drift]")
{
    DriftSimConfig cfg;
    cfg.nominalInRate = 44100.0;
    cfg.nominalOutRate = 48000.0;
    cfg.driftPpm = 75.0;
    cfg.inBlockSize = 64;
    cfg.outBlockSize = 128;
    cfg.durationSec = 12.0;
    cfg.toneHz = 440.0;

    const auto res = runDriftSimulation(cfg);
    const double expectedRatio = (44100.0 * (1.0 + 75.0e-6)) / 48000.0;

    REQUIRE(res.stats.running);
    REQUIRE(res.stats.underruns == 0);
    REQUIRE(res.stats.overflows == 0);
    REQUIRE(res.stats.resyncs == 0);
    CHECK(std::abs(res.stats.currentRatio - expectedRatio) < 2.0e-5);
    CHECK(res.measuredSnrDb > 80.0);
}

TEST_CASE("A suspended speaker discards a full ring and never replays pre-stall audio", "[routing][drift]")
{
    choralim::app::AsyncAudioBridge bridge;
    constexpr int frames = 32;
    bridge.prepare(48000, 48000, frames, frames, 1);
    std::array<float, frames> input {}, output {};
    const float* src[] = { input.data() };
    float* dest[] = { output.data() };
    input.fill(0.75f);
    for (std::size_t pos = 0; pos < bridge.getCapacityFrames() * 3; pos += frames)
        bridge.pushInputBlock(src, 1, frames, 0);
    bridge.pullOutputBlock(dest, 1, frames, 0);
    REQUIRE(bridge.getStats().overflows == 1);
    input.fill(-0.25f);
    for (int b = 0; b < 32; ++b) {
        bridge.pushInputBlock(src, 1, frames, 0);
        bridge.pullOutputBlock(dest, 1, frames, 0);
        CHECK(*std::max_element(output.begin(), output.end()) <= 0.0f);
    }
    CHECK(bridge.getStats().running);
    CHECK(std::abs(output.back() + 0.25f) < 1e-5f);
}

TEST_CASE("AsyncAudioBridge recovers click-free from stalls and clock discontinuities", "[routing][drift][discontinuity]")
{
    choralim::app::AsyncAudioBridge bridge;
    constexpr double sr = 48000.0;
    constexpr int bs = 64;
    bridge.prepare(sr, sr, bs, bs, 2);

    std::vector<float> inL(bs, 0.0f), inR(bs, 0.0f), outL(bs, 0.0f), outR(bs, 0.0f);
    const float* inPtrs[2] = { inL.data(), inR.data() };
    float* outPtrs[2] = { outL.data(), outR.data() };

    const std::int64_t blockNs = static_cast<std::int64_t>(std::llround(bs * 1.0e9 / sr));
    std::int64_t nowNs = 1'000'000'000LL;
    std::uint64_t sampleIdx = 0;

    auto fillInput = [&]() {
        for (int i = 0; i < bs; ++i) {
            const double p = kTwoPi * 440.0 * static_cast<double>(sampleIdx + static_cast<std::uint64_t>(i)) / sr;
            inL[static_cast<std::size_t>(i)] = static_cast<float>(0.5 * std::sin(p));
            inR[static_cast<std::size_t>(i)] = static_cast<float>(0.5 * std::sin(p));
        }
        sampleIdx += bs;
    };

    choralim::core::enterRealTimeSection();
    choralim::core::exitRealTimeSection();
    choralim::core::resetRealTimeAllocationCount();

    // Prime and run steadily for 200 blocks.
    for (int b = 0; b < 200; ++b) {
        fillInput();
        {
            const choralim::core::RTAllocGuard guard;
            bridge.pushInputBlock(inPtrs, 2, bs, nowNs, false);
            bridge.pullOutputBlock(outPtrs, 2, bs, nowNs + blockNs / 2, false);
        }
        nowNs += blockNs;
    }
    REQUIRE(bridge.getStats().running);
    REQUIRE(bridge.getStats().resyncs == 0);

    // 1. Simulate input stall (consumer runs 20 blocks without producer) -> underrun + smooth fade-out.
    float prevSample = outL.back();
    float maxUnderrunStep = 0.0f;
    for (int b = 0; b < 20; ++b) {
        const choralim::core::RTAllocGuard guard;
        bridge.pullOutputBlock(outPtrs, 2, bs, nowNs + blockNs / 2, false);
        for (int i = 0; i < bs; ++i) {
            maxUnderrunStep = std::max(maxUnderrunStep, std::abs(outL[static_cast<std::size_t>(i)] - prevSample));
            prevSample = outL[static_cast<std::size_t>(i)];
        }
        nowNs += blockNs;
    }
    CHECK(bridge.getStats().underruns >= 1);
    CHECK(maxUnderrunStep < 0.06f); // smooth fade-out, no full-scale click

    // Resume steady streaming -> recovers cleanly.
    for (int b = 0; b < 100; ++b) {
        fillInput();
        const choralim::core::RTAllocGuard guard;
        bridge.pushInputBlock(inPtrs, 2, bs, nowNs, false);
        bridge.pullOutputBlock(outPtrs, 2, bs, nowNs + blockNs / 2, false);
        nowNs += blockNs;
    }
    CHECK(bridge.getStats().running);

    // 2. Simulate output stall (producer runs 30 blocks without consumer) -> overflow + resync.
    for (int b = 0; b < 30; ++b) {
        fillInput();
        const choralim::core::RTAllocGuard guard;
        bridge.pushInputBlock(inPtrs, 2, bs, nowNs, false);
        nowNs += blockNs;
    }
    {
        const choralim::core::RTAllocGuard guard;
        bridge.pullOutputBlock(outPtrs, 2, bs, nowNs + blockNs / 2, true);
    }
    CHECK(bridge.getStats().overflows >= 1);

    // Resume steady streaming -> recovers cleanly with zero RT allocations throughout.
    for (int b = 0; b < 100; ++b) {
        fillInput();
        const choralim::core::RTAllocGuard guard;
        bridge.pushInputBlock(inPtrs, 2, bs, nowNs, false);
        bridge.pullOutputBlock(outPtrs, 2, bs, nowNs + blockNs / 2, false);
        nowNs += blockNs;
    }
    CHECK(bridge.getStats().running);
    CHECK(choralim::core::getRealTimeAllocationCount() == 0);
}

#if defined(CHORALIM_ROUTING_TESTS_WITH_JUCE)
//==============================================================================================
// Mock SplitAudioIODevice integration tests (zero hardware audio opened or started)
//==============================================================================================
namespace {

struct RouteObserver : juce::AudioIODeviceCallback {
    int starts = 0, stops = 0, errors = 0;
    juce::String lastError;
    void audioDeviceAboutToStart(juce::AudioIODevice*) override { ++starts; }
    void audioDeviceStopped() override { ++stops; }
    void audioDeviceError(const juce::String& error) override { ++errors; lastError = error; }
};

struct SplitRoute {
    SplitRoute()
        : SplitRoute(std::make_unique<FakeAudioIODevice>("DI", true, false, 2, 30),
                     std::make_unique<FakeAudioIODevice>("Monitor", false, true, 2, 40)) {}

    SplitRoute(std::unique_ptr<FakeAudioIODevice> source, std::unique_ptr<FakeAudioIODevice> sink)
        : input(*source), output(*sink),
          device(std::make_unique<choralim::app::SplitAudioIODevice>(
              "Route", "Fake", std::move(source), std::move(sink), [this] { ++changes; })) {}

    RouteObserver observer;
    int changes = 0;
    FakeAudioIODevice& input;
    FakeAudioIODevice& output;
    const std::unique_ptr<choralim::app::SplitAudioIODevice> device;
    choralim::app::SplitAudioIODevice& split = *device;

    juce::String open(double rate = 48000, int size = 64)
    {
        return split.open(juce::BigInteger(3), juce::BigInteger(3), rate, size);
    }
};

} // namespace

TEST_CASE("Split routes reject missing hardware without publishing a callback", "[routing][split]")
{
    RouteObserver cb;
    choralim::app::SplitAudioIODevice split("Route", "Fake", nullptr, nullptr);
    CHECK(split.getAvailableSampleRates().isEmpty());
    CHECK(split.getAvailableBufferSizes().isEmpty());
    CHECK(split.getDefaultBufferSize() == 64);
    CHECK(split.getCurrentSampleRate() == 48000.0);
    CHECK(split.getCurrentBitDepth() == 32);
    CHECK(split.getInputLatencyInSamples() == 0);
    CHECK(split.getOutputLatencyInSamples() == 0);
    CHECK_FALSE(static_cast<bool>(split.getWorkgroup()));
    CHECK(split.open({}, {}, 0, 0).isNotEmpty());
    CHECK(split.getLastError().contains("requires both"));
    split.start(&cb);
    CHECK_FALSE(split.isPlaying());
    CHECK(cb.starts == 0);
}

TEST_CASE_METHOD(SplitRoute, "Split routes negotiate clocks and report latency in input frames", "[routing][split]")
{
    CHECK(split.inputDeviceName() == "DI");
    CHECK(split.outputDeviceName() == "Monitor");
    CHECK(split.getInputChannelNames()[1] == "In 2");
    CHECK(split.getOutputChannelNames()[0] == "Out 1");
    input.bitDepth = 24;
    input.xruns = 3;
    CHECK(split.getCurrentBitDepth() == 24);
    CHECK(split.getXRunCount() == 3);
    output.xruns = 7;
    CHECK(split.getXRunCount() == 10);
    CHECK_FALSE(static_cast<bool>(split.getWorkgroup()));

    SECTION("Disjoint formats preserve the input choices and select the nearest output")
    {
        input.rates = { 96000.0, 44100.0 };
        input.sizes = { 256, 64 };
        output.rates = { 88200.0, 48000.0 };
        output.sizes = { 512, 96 };
        CHECK(split.getAvailableSampleRates().getFirst() == 44100.0);
        CHECK(split.getAvailableBufferSizes().getFirst() == 64);
        REQUIRE(open(46000, 70).isEmpty());
        CHECK(input.getCurrentSampleRate() == 44100.0);
        CHECK(input.getCurrentBufferSizeSamples() == 64);
        CHECK(output.getCurrentSampleRate() == 48000.0);
        CHECK(output.getCurrentBufferSizeSamples() == 96);
        const auto latency = std::lround((40 + 96) * 44100.0 / 48000.0);
        CHECK(split.getOutputLatencyInSamples() == latency + split.getBridgeTargetLatencySamples());
    }
    SECTION("Auto selection follows shared capabilities as devices change")
    {
        output.rates = { 96000.0, 44100.0 };
        REQUIRE(open(0, 0).isEmpty());
        CHECK(split.getCurrentSampleRate() == 44100.0);
        output.rates = { 96000.0 };
        REQUIRE(open(0, 0).isEmpty());
        CHECK(split.getCurrentSampleRate() == 96000.0);
        output.rates = { 44100.0, 48000.0 };
        REQUIRE(open(0, 0).isEmpty());
        CHECK(split.getCurrentSampleRate() == 48000.0);
    }
    SECTION("Unknown driver formats retain safe defaults or the explicit request")
    {
        input.rates.clear();
        output.rates.clear();
        input.sizes.clear();
        output.sizes.clear();
        input.reportFormat = output.reportFormat = false;
        REQUIRE(open(0, 0).isEmpty());
        CHECK(split.getCurrentSampleRate() == 48000.0);
        CHECK(split.getCurrentBufferSizeSamples() == 64);
        REQUIRE(open(96000, 128).isEmpty());
        CHECK(split.getCurrentSampleRate() == 96000.0);
        CHECK(split.getCurrentBufferSizeSamples() == 128);
        CHECK(split.getOutputLatencyInSamples() == 168 + split.getBridgeTargetLatencySamples());
    }
}

TEST_CASE_METHOD(SplitRoute, "Split open failure rolls back both devices and allows a clean retry", "[routing][split]")
{
    input.openError = "Input unavailable";
    CHECK(open() == input.openError);
    CHECK(output.openCount == 0);
    input.openError.clear();
    output.openError = "Output unavailable";
    CHECK(open() == output.openError);
    CHECK_FALSE(input.isOpen());
    CHECK_FALSE(output.isOpen());
    CHECK_FALSE(split.isOpen());
    output.openError.clear();
    REQUIRE(open().isEmpty());
    CHECK(split.getLastError().isEmpty());
    CHECK(split.isOpen());
}

TEST_CASE_METHOD(SplitRoute, "Split startup failure shuts down both streams and reports the driver error once", "[routing][split]")
{
    REQUIRE(open().isEmpty());
    juce::String expected;
    SECTION("Capture failed") {
        input.failStart = true;
        expected = input.startError = "Input busy";
    }
    SECTION("Monitor failed") {
        output.failStart = true;
        expected = output.startError = "Output busy";
    }
    SECTION("No driver diagnostics") {
        output.failStart = true;
        expected = "Failed to start both split audio devices.";
    }
    split.start(&observer);
    CHECK_FALSE(input.isPlaying());
    CHECK_FALSE(output.isPlaying());
    CHECK_FALSE(split.isPlaying());
    CHECK(observer.errors == 1);
    CHECK(observer.lastError == expected);
    CHECK(split.getLastError() == expected);

    input.failStart = output.failStart = false;
    split.start(&observer);
    REQUIRE(split.isPlaying());
    CHECK(split.getLastError().isEmpty());
    input.callback()->audioDeviceError({});
    CHECK(observer.lastError == "Split audio device error.");
    output.callback()->audioDeviceError("Disconnected");
    CHECK(observer.lastError == "Disconnected");
    CHECK(observer.errors == 3);
    split.start(nullptr);
    CHECK_FALSE(split.isPlaying());
    CHECK(observer.stops == 1);
    split.close();
    CHECK(observer.stops == 1);
}

TEST_CASE_METHOD(SplitRoute, "Oversized callbacks preserve dry slices and late output is silenced", "[routing][split]")
{
    struct Slices final : RouteObserver {
        int calls = 0;
        std::array<int, 3> sizes {};
        std::array<float, 3> first {};
        std::array<std::uint64_t, 3> times {};
        bool channelsValid = true;
        void audioDeviceIOCallbackWithContext(const float* const* in, int ins, float* const* out, int outs,
                                               int n, const juce::AudioIODeviceCallbackContext& ctx) override
        {
            const auto i = static_cast<std::size_t>(calls++);
            if (i >= sizes.size() || in == nullptr || ins != 2 || in[0] == nullptr || in[1] != nullptr ||
                outs != 2 || out == nullptr) {
                channelsValid = false;
                return;
            }
            sizes[i] = n;
            first[i] = in[0][0];
            times[i] = ctx.hostTimeNs != nullptr ? *ctx.hostTimeNs : 0;
            for (int ch = 0; ch < outs; ++ch)
                std::fill_n(out[ch], n, 0.0f);
        }
    } cb;
    REQUIRE(open().isEmpty());
    split.setClockSourceForTesting(nullptr, nullptr);
    split.start(&cb);
    auto* const capture = input.callback();
    auto* const monitor = output.callback();
    std::array<float, 147> dry {};
    dry[64] = 0.25f;
    dry[128] = -0.5f;
    const float* ins[] { dry.data(), nullptr, nullptr };
    std::array<float, 64> dirty;
    dirty.fill(1.0f);
    float* outs[] { dirty.data(), nullptr };
    choralim::core::resetRealTimeAllocationCount();
    {
        const choralim::core::RTAllocGuard guard;
        input.fireInputBlock(ins, 3, 0, 20);
        input.fireInputBlock(ins, 3, 147, 32);
        output.fireOutputBlock(nullptr, 2, 64, 12);
    }
    split.stop();
    REQUIRE(capture != nullptr);
    REQUIRE(monitor != nullptr);
    // Simulate driver calls already enqueued before stop() unregistered the proxies.
    {
        const choralim::core::RTAllocGuard guard;
        capture->audioDeviceIOCallbackWithContext(ins, 3, nullptr, 0, 64, {});
        monitor->audioDeviceIOCallbackWithContext(nullptr, 0, outs, 2, 64, {});
    }
    CHECK(choralim::core::getRealTimeAllocationCount() == 0);
    CHECK(cb.calls == 3);
    CHECK(cb.channelsValid);
    CHECK(cb.sizes == std::array<int, 3>{64, 64, 19});
    CHECK(cb.first == std::array<float, 3>{0.0f, 0.25f, -0.5f});
    CHECK(cb.times == std::array<std::uint64_t, 3>{32, 0, 0});
    CHECK(std::all_of(dirty.begin(), dirty.end(), [](float v) { return v == 0.0f; }));
}

#if JUCE_MAC
TEST_CASE("Split route reconciles external format changes through the macOS event loop", "[routing][split]")
{
    juce::ScopedJuceInitialiser_GUI events;
    SplitRoute route;
    REQUIRE(route.open().isEmpty());
    route.split.start(&route.observer);
    REQUIRE(route.split.isPlaying());

    // The production AsyncUpdater coalesces driver notifications, then debounces
    // them with an 80 ms timer. Dispatch until the actual notification arrives.
    const auto waitForChange = [&](int count) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (route.changes < count && std::chrono::steady_clock::now() < deadline)
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true);
        REQUIRE(route.changes == count);
    };

    route.input.changeFormat(96000, 128);
    route.output.changeFormat(44100, 256);
    waitForChange(1);
    CHECK(route.output.getCurrentSampleRate() == 96000);
    CHECK(route.output.getCurrentBufferSizeSamples() == 128);
    CHECK(route.observer.starts == 2);
    CHECK(route.observer.stops == 1);

    route.output.changeFormat(44100, 256);
    waitForChange(2);
    CHECK(route.input.getCurrentSampleRate() == 44100);
    CHECK(route.input.getCurrentBufferSizeSamples() == 256);

    // The old mode disappeared while the monitor was disconnected.
    route.output.rates = { 48000.0 };
    route.output.sizes = { 64 };
    route.output.stop();
    waitForChange(3);
    CHECK(route.split.getCurrentSampleRate() == 48000);
    CHECK(route.split.getCurrentBufferSizeSamples() == 64);
    CHECK(route.split.getActiveInputChannels() == juce::BigInteger(3));
    CHECK(route.split.getActiveOutputChannels() == juce::BigInteger(3));
    CHECK(route.split.isPlaying());
    CHECK(route.observer.errors == 0);

    route.input.openError = "Device removed";
    route.input.stop();
    waitForChange(4);
    CHECK_FALSE(route.split.isOpen());
    CHECK_FALSE(route.output.isPlaying());
    CHECK(route.observer.errors == 1);
    CHECK(route.observer.lastError == route.input.openError);
}
#endif

TEST_CASE("SplitAudioIODevice preserves dry input clock, compensates drift, and reports accurate latency", "[routing][split]")
{
    auto inDev = std::make_unique<FakeAudioIODevice>("Scarlett 2i2 4th Gen", true, false, 4, 44);
    auto outDev = std::make_unique<FakeAudioIODevice>("MacBook Pro Speakers", false, true, 2, 52);
    auto* inPtr = inDev.get();
    auto* outPtr = outDev.get();

    choralim::app::SplitAudioIODevice split("MacBook Pro Speakers", "CoreAudio",
                                            std::move(inDev), std::move(outDev));

    // Default buffer size prefers <= 64 at 48 kHz (not JUCE's 512).
    CHECK(split.getDefaultBufferSize() == 64);

    juce::BigInteger inChans;
    inChans.setRange(0, 4, true);
    juce::BigInteger outChans;
    outChans.setRange(0, 2, true);

    // Explicit 512 (e.g. saved state) is respected.
    REQUIRE(split.open(inChans, outChans, 48000.0, 512).isEmpty());
    CHECK(split.getCurrentBufferSizeSamples() == 512);
    CHECK(split.getCurrentSampleRate() == Catch::Approx(48000.0));

    // Explicit 32 (e.g. Low Latency button) applies cleanly and reports accurate ~5 ms split latency.
    REQUIRE(split.open(inChans, outChans, 48000.0, 32).isEmpty());
    CHECK(split.getCurrentBufferSizeSamples() == 32);
    CHECK(split.getActiveInputChannels().countNumberOfSetBits() == 4);
    CHECK(split.getActiveOutputChannels().countNumberOfSetBits() == 2);

    const int expectedInLat = 44 + 32;
    const int expectedOutLat = 52 + 32 + split.getBridgeTargetLatencySamples();
    CHECK(split.getInputLatencyInSamples() == expectedInLat);
    CHECK(split.getOutputLatencyInSamples() == expectedOutLat);

    const double splitLatencyMs = 1000.0 * static_cast<double>(expectedInLat + expectedOutLat) / 48000.0;
    CHECK(splitLatencyMs >= 4.0);
    CHECK(splitLatencyMs <= 6.0);

    // Inject deterministic clock for zero-flakiness simulation.
    std::int64_t simClockNs = 1'000'000'000LL;
    split.setClockSourceForTesting([](void* ctx) noexcept {
        return *static_cast<std::int64_t*>(ctx);
    }, &simClockNs);

    struct CaptureCallback final : public juce::AudioIODeviceCallback {
        int aboutToStartCalls = 0;
        int stoppedCalls = 0;
        int selectedInputSlot = 1; // simulate Hi-Z on CH 2 (index 1)
        std::vector<float> capturedDry;

        void audioDeviceAboutToStart(juce::AudioIODevice* d) override
        {
            ++aboutToStartCalls;
            CHECK(d != nullptr);
            CHECK(d->getCurrentBufferSizeSamples() == 32);
        }

        void audioDeviceStopped() override { ++stoppedCalls; }

        void audioDeviceIOCallbackWithContext(const float* const* inData,
                                              int numIn,
                                              float* const* outData,
                                              int numOut,
                                              int numSamples,
                                              const juce::AudioIODeviceCallbackContext&) override
        {
            // Tap A: capture dry input directly on input clock (channel slot 1).
            const float* dry = (inData != nullptr && selectedInputSlot < numIn) ? inData[selectedInputSlot] : nullptr;
            for (int i = 0; i < numSamples; ++i) {
                const float s = dry != nullptr ? dry[i] : 0.0f;
                // Record into pre-reserved buffer without allocating.
                if (capturedDry.size() < capturedDry.capacity())
                    capturedDry.push_back(s);
                // Tap B: monitor/insert signal sent to stereo outputs 0/1.
                if (outData != nullptr && numOut > 0 && outData[0] != nullptr)
                    outData[0][i] = s;
                if (outData != nullptr && numOut > 1 && outData[1] != nullptr)
                    outData[1][i] = -s;
            }
        }
    };

    CaptureCallback cb;
    constexpr double sr = 48000.0;
    constexpr int bs = 32;
    constexpr double durationSec = 12.0;
    constexpr double driftPpm = 150.0;
    const double actualInRate = sr * (1.0 + driftPpm * 1.0e-6);
    const std::size_t expectedDrySamples = static_cast<std::size_t>(std::ceil(durationSec * actualInRate)) + 1024;
    cb.capturedDry.reserve(expectedDrySamples);

    split.start(&cb);
    REQUIRE(cb.aboutToStartCalls == 1);
    REQUIRE(split.isPlaying());

    std::array<std::vector<float>, 4> inBufs;
    for (auto& v : inBufs)
        v.assign(bs, 0.0f);
    const float* inRaw[4] = { inBufs[0].data(), inBufs[1].data(), inBufs[2].data(), inBufs[3].data() };

    std::array<std::vector<float>, 2> outBufs;
    for (auto& v : outBufs)
        v.assign(bs, 0.0f);
    float* outRaw[2] = { outBufs[0].data(), outBufs[1].data() };

    std::vector<float> referenceDry;
    referenceDry.reserve(expectedDrySamples);

    const double inPeriod = static_cast<double>(bs) / actualInRate;
    const double outPeriod = static_cast<double>(bs) / sr;
    double nextIn = inPeriod;
    double nextOut = outPeriod * 1.3;
    std::uint64_t inIdx = 0;

    choralim::core::enterRealTimeSection();
    choralim::core::exitRealTimeSection();
    choralim::core::resetRealTimeAllocationCount();

    double lastOutPeak = 0.0;
    while (std::min(nextIn, nextOut) <= durationSec) {
        if (nextIn <= nextOut) {
            simClockNs = 1'000'000'000LL + static_cast<std::int64_t>(std::llround(nextIn * 1.0e9));
            for (int i = 0; i < bs; ++i) {
                const float val = static_cast<float>(
                    0.5 * std::sin(kTwoPi * 329.63 * static_cast<double>(inIdx + static_cast<std::uint64_t>(i)) / actualInRate));
                inBufs[0][static_cast<std::size_t>(i)] = 0.0f;
                inBufs[1][static_cast<std::size_t>(i)] = val; // CH 2 Hi-Z guitar input
                inBufs[2][static_cast<std::size_t>(i)] = 0.0f;
                inBufs[3][static_cast<std::size_t>(i)] = 0.0f;
                referenceDry.push_back(val);
            }
            inIdx += bs;

            const choralim::core::RTAllocGuard guard;
            inPtr->fireInputBlock(inRaw, 4, bs, static_cast<std::uint64_t>(simClockNs));
            nextIn += inPeriod;
        } else {
            simClockNs = 1'000'000'000LL + static_cast<std::int64_t>(std::llround(nextOut * 1.0e9));
            const choralim::core::RTAllocGuard guard;
            outPtr->fireOutputBlock(outRaw, 2, bs, static_cast<std::uint64_t>(simClockNs));
            if (nextOut > durationSec - 1.0) {
                for (int i = 0; i < bs; ++i)
                    lastOutPeak = std::max(lastOutPeak, static_cast<double>(std::abs(outBufs[0][static_cast<std::size_t>(i)])));
            }
            nextOut += outPeriod;
        }
    }

    CHECK(choralim::core::getRealTimeAllocationCount() == 0);

    // Dry input clock preserved bit-for-bit on Tap A!
    REQUIRE(cb.capturedDry.size() == referenceDry.size());
    std::size_t mismatchCount = 0;
    for (std::size_t i = 0; i < referenceDry.size(); ++i) {
        if (cb.capturedDry[i] != referenceDry[i])
            ++mismatchCount;
    }
    REQUIRE(mismatchCount == 0);

    // Output stream compensated drift with zero xruns and healthy signal level.
    const auto stats = split.getBridgeStats();
    CHECK(stats.running);
    CHECK(stats.underruns == 0);
    CHECK(stats.overflows == 0);
    CHECK(stats.resyncs == 0);
    CHECK(split.getXRunCount() == 0);
    CHECK(std::abs(stats.currentRatio - (1.0 + driftPpm * 1.0e-6)) < 1.5e-5);
    CHECK(lastOutPeak > 0.45);
    CHECK(lastOutPeak < 0.55);

    // A short output stall with a backward input timestamp and a large output
    // timestamp jump needs one resync, even though the FIFO has not overflowed.
    for (int i = 0; i < 6; ++i) {
        simClockNs += 666667;
        inPtr->fireInputBlock(inRaw, 4, bs, 1 + static_cast<std::uint64_t>(i) * 666667);
    }
    outPtr->fireOutputBlock(outRaw, 2, bs, static_cast<std::uint64_t>(simClockNs) + 100'000'000);
    CHECK(split.getBridgeStats().resyncs == 1);
    CHECK(split.getBridgeStats().overflows == 0);
    CHECK(split.getXRunCount() == 1);

    // Rate change to 96 kHz / 128 samples reopens cleanly.
    split.stop();
    CHECK(cb.stoppedCalls == 1);
    REQUIRE(split.open(inChans, outChans, 96000.0, 128).isEmpty());
    CHECK(split.getCurrentSampleRate() == Catch::Approx(96000.0));
    CHECK(split.getCurrentBufferSizeSamples() == 128);

    // Auto buffer selection (0) on route open prefers <= 64 at 48 kHz.
    REQUIRE(split.open(inChans, outChans, 48000.0, 0).isEmpty());
    CHECK(split.getCurrentBufferSizeSamples() == 64);

    split.close();
    CHECK_FALSE(split.isOpen());
}

TEST_CASE("SplitAudioIODevice routes both direct monitor and wet stereo insert through drift compensation", "[routing][split][monitor]")
{
    auto inDev = std::make_unique<FakeAudioIODevice>("Scarlett 2i2 4th Gen", true, false, 2, 44);
    auto outDev = std::make_unique<FakeAudioIODevice>("MacBook Pro Speakers", false, true, 2, 52);
    auto* inPtr = inDev.get();
    auto* outPtr = outDev.get();

    choralim::app::SplitAudioIODevice split("MacBook Pro Speakers", "CoreAudio",
                                            std::move(inDev), std::move(outDev));

    juce::BigInteger inChans, outChans;
    inChans.setRange(0, 2, true);
    outChans.setRange(0, 2, true);

    REQUIRE(split.open(inChans, outChans, 48000.0, 32).isEmpty());

    std::int64_t simClockNs = 1'000'000'000LL;
    split.setClockSourceForTesting([](void* ctx) noexcept {
        return *static_cast<std::int64_t*>(ctx);
    }, &simClockNs);

    // Simulates AudioEngine callback toggling from direct monitor passthrough to wet stereo
    // insert replacement (e.g. Neural DSP amp sim with 1-block pipeline delay).
    struct MonitorInsertCallback final : public juce::AudioIODeviceCallback {
        bool insertActive = false;
        std::array<float, 32> prevWetL {};
        std::array<float, 32> prevWetR {};

        void audioDeviceAboutToStart(juce::AudioIODevice*) override
        {
            prevWetL.fill(0.0f);
            prevWetR.fill(0.0f);
        }
        void audioDeviceStopped() override {}

        void audioDeviceIOCallbackWithContext(const float* const* inData,
                                              int numIn,
                                              float* const* outData,
                                              int numOut,
                                              int numSamples,
                                              const juce::AudioIODeviceCallbackContext&) override
        {
            const float* dry = (inData != nullptr && numIn > 0) ? inData[0] : nullptr;
            if (outData == nullptr || numOut < 2)
                return;
            for (int i = 0; i < numSamples; ++i) {
                const float d = dry != nullptr ? dry[i] : 0.0f;
                if (!insertActive) {
                    // Direct monitor passthrough (mono DI copied to stereo L/R).
                    outData[0][i] = d;
                    outData[1][i] = d;
                } else {
                    // Simulated wet stereo insert (1-block pipelined asymmetric stereo tone).
                    const int idx = std::min(i, 31);
                    outData[0][i] = prevWetL[static_cast<std::size_t>(idx)];
                    outData[1][i] = prevWetR[static_cast<std::size_t>(idx)];
                    prevWetL[static_cast<std::size_t>(idx)] = 0.7f * d;
                    prevWetR[static_cast<std::size_t>(idx)] = -0.35f * d;
                }
            }
        }
    };

    MonitorInsertCallback cb;
    split.start(&cb);

    constexpr double sr = 48000.0;
    constexpr int bs = 32;
    constexpr double driftPpm = -130.0;
    const double actualInRate = sr * (1.0 + driftPpm * 1.0e-6);
    const double inPeriod = static_cast<double>(bs) / actualInRate;
    const double outPeriod = static_cast<double>(bs) / sr;

    std::array<std::vector<float>, 2> inBufs { std::vector<float>(bs, 0.0f), std::vector<float>(bs, 0.0f) };
    std::array<std::vector<float>, 2> outBufs { std::vector<float>(bs, 0.0f), std::vector<float>(bs, 0.0f) };
    const float* inRaw[2] = { inBufs[0].data(), inBufs[1].data() };
    float* outRaw[2] = { outBufs[0].data(), outBufs[1].data() };

    double nextIn = inPeriod;
    double nextOut = outPeriod * 0.7;
    std::uint64_t inIdx = 0;

    double directPeakL = 0.0, directPeakR = 0.0;
    double wetPeakL = 0.0, wetPeakR = 0.0;

    while (std::min(nextIn, nextOut) <= 8.0) {
        cb.insertActive = (std::min(nextIn, nextOut) >= 4.0);
        if (nextIn <= nextOut) {
            simClockNs = 1'000'000'000LL + static_cast<std::int64_t>(std::llround(nextIn * 1.0e9));
            for (int i = 0; i < bs; ++i) {
                const float val = static_cast<float>(
                    0.5 * std::sin(kTwoPi * 440.0 * static_cast<double>(inIdx + static_cast<std::uint64_t>(i)) / actualInRate));
                inBufs[0][static_cast<std::size_t>(i)] = val;
            }
            inIdx += bs;
            inPtr->fireInputBlock(inRaw, 2, bs, static_cast<std::uint64_t>(simClockNs));
            nextIn += inPeriod;
        } else {
            simClockNs = 1'000'000'000LL + static_cast<std::int64_t>(std::llround(nextOut * 1.0e9));
            outPtr->fireOutputBlock(outRaw, 2, bs, static_cast<std::uint64_t>(simClockNs));
            if (nextOut >= 2.5 && nextOut <= 3.5) {
                for (int i = 0; i < bs; ++i) {
                    directPeakL = std::max(directPeakL, static_cast<double>(std::abs(outBufs[0][static_cast<std::size_t>(i)])));
                    directPeakR = std::max(directPeakR, static_cast<double>(std::abs(outBufs[1][static_cast<std::size_t>(i)])));
                }
            } else if (nextOut >= 6.5 && nextOut <= 7.5) {
                for (int i = 0; i < bs; ++i) {
                    wetPeakL = std::max(wetPeakL, static_cast<double>(std::abs(outBufs[0][static_cast<std::size_t>(i)])));
                    wetPeakR = std::max(wetPeakR, static_cast<double>(std::abs(outBufs[1][static_cast<std::size_t>(i)])));
                }
            }
            nextOut += outPeriod;
        }
    }

    const auto stats = split.getBridgeStats();
    CHECK(stats.running);
    CHECK(stats.underruns == 0);
    CHECK(stats.overflows == 0);
    CHECK(stats.resyncs == 0);
    // Direct monitor passed cleanly (~0.5 peak L & R).
    CHECK(directPeakL == Catch::Approx(0.5).margin(0.03));
    CHECK(directPeakR == Catch::Approx(0.5).margin(0.03));
    // Wet stereo insert passed cleanly (~0.35 peak L, ~0.175 peak R).
    CHECK(wetPeakL == Catch::Approx(0.35).margin(0.03));
    CHECK(wetPeakR == Catch::Approx(0.175).margin(0.02));

    split.close();
}
#endif

TEST_CASE("Odd-sized bridge blocks wrap without copying a missing input into spare outputs", "[routing][drift]")
{
    choralim::app::AsyncAudioBridge bridge;
    constexpr int frames = 127;
    std::array<float, frames> input{}, left{}, right{}, spare{};
    input.fill(.25f);
    spare.fill(.8f);
    const float* source[] = {input.data(), nullptr};
    float* destination[] = {left.data(), right.data(), spare.data()};
    bridge.pushInputBlock(source, 2, frames, 0);
    bridge.pullOutputBlock(nullptr, 0, frames, 0);
    bridge.pullOutputBlock(destination, 3, frames, 0);
    CHECK(spare.back() == 0.f);
    bridge.prepare(48000, 48000, frames, frames, 2);
    CHECK(bridge.getNumChannels() == 2);
    CHECK(bridge.getTargetContinuousFillFrames() > 0);
    for (std::size_t i = 0; i < 3 * bridge.getCapacityFrames(); i += frames) {
        right.fill(.9f);
        spare.fill(.9f);
        bridge.pushInputBlock(source, 2, frames, 0);
        bridge.pullOutputBlock(destination, 3, frames, 0);
        CHECK(std::all_of(right.begin(), right.end(), [](float v) { return v == 0.f; }));
        CHECK(std::all_of(spare.begin(), spare.end(), [](float v) { return v == 0.f; }));
    }
    REQUIRE(bridge.getStats().running);
    CHECK(std::abs(left.back() - .25f) < 1e-4f);
    destination[1] = nullptr;
    for (int i = 0; i < 12; ++i)
        bridge.pullOutputBlock(destination, 3, frames, 0);
    CHECK(bridge.getStats().underruns > 0);
    CHECK(left.back() == 0.f);
}
