// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// choralim::core::DualPathRouter — Tap A (Dry DI -> analysis ring) and Tap B
// (monitor passthrough) correctness, DC-blocking HPF response, input trim
// smoothing, clip detection, ring overrun accounting, denormal safety and the
// STRICT real-time allocation gate (RTAllocGuard + rt_alloc_hook.cpp).

#include <choralim/core/audio_block_metadata.hpp>
#include <choralim/core/dual_path_router.hpp>
#include <choralim/core/rt_safety.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <numbers>
#include <span>
#include <thread>
#include <vector>

namespace cc = choralim::core;
using Catch::Approx;

namespace
{

constexpr double kSampleRate = 48000.0;
constexpr int kBlockSize = 128;

bool clipFlagOf(const cc::TelemetrySnapshot& s)
{
    return s.clipped;
}

std::uint64_t droppedOf(const cc::TelemetrySnapshot& s)
{
    return s.tapADroppedSamples;
}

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

// ---------------------------------------------------------------------------
// Router / buffer helpers
// ---------------------------------------------------------------------------
std::unique_ptr<cc::DualPathRouter> makeRouter(bool dcFilter = false)
{
    auto router = std::make_unique<cc::DualPathRouter>();
    router->prepare(kSampleRate, kBlockSize);
    router->setInputTrimDb(0.0f);
    router->setDcFilterEnabled(dcFilter);
    router->setMonitorPassthroughEnabled(true);
    router->clearClipFlag();
    return router;
}

cc::AudioBlockMetadata makeMeta(std::uint64_t hostSamplePosition, std::uint32_t numSamples = kBlockSize)
{
    cc::AudioBlockMetadata m{};
    m.samplePosition = hostSamplePosition; // DualPathRouter re-stamps this with the Tap A stream position
    m.sampleRate = kSampleRate;
    m.numSamples = numSamples;
    m.pdcSamples = 0;
    m.bpm = 120.0;
    m.ppqPosition = static_cast<double>(hostSamplePosition) / kSampleRate * 2.0;
    m.timeSigNumerator = 4;
    m.timeSigDenominator = 4;
    m.isPlaying = true;
    m.isRecording = false;
    return m;
}

std::size_t drainTapA(cc::DualPathRouter& router, std::vector<float>& sink)
{
    std::array<float, 512> chunk{};
    std::size_t total = 0;
    for (;;)
    {
        const auto got = static_cast<std::size_t>(router.popTapASamples(std::span<float>(chunk)));
        if (got == 0)
            break;
        sink.insert(sink.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(got));
        total += got;
    }
    return total;
}

void drainMetadata(cc::DualPathRouter& router)
{
    cc::AudioBlockMetadata m{};
    while (router.popTapAMetadata(m))
    {
    }
}

bool bitEqual(const float* a, const float* b, std::size_t n)
{
    return std::memcmp(a, b, n * sizeof(float)) == 0;
}

bool allFinite(std::span<const float> s)
{
    return std::all_of(s.begin(), s.end(), [](float v) { return std::isfinite(v); });
}

double rms(std::span<const float> s)
{
    double acc = 0.0;
    for (const float v : s)
        acc += static_cast<double>(v) * static_cast<double>(v);
    return std::sqrt(acc / static_cast<double>(std::max<std::size_t>(1, s.size())));
}

double meanOf(std::span<const float> s)
{
    double acc = 0.0;
    for (const float v : s)
        acc += static_cast<double>(v);
    return acc / static_cast<double>(std::max<std::size_t>(1, s.size()));
}

// Deterministic guitar-like DI test signal: several partials + a decaying pluck.
std::vector<float> makeProgramMaterial(std::size_t n)
{
    std::vector<float> v(n);
    constexpr double twoPi = 2.0 * std::numbers::pi;
    for (std::size_t i = 0; i < n; ++i)
    {
        const double t = static_cast<double>(i) / kSampleRate;
        const double env = 0.2 + 0.6 * std::exp(-3.0 * t);
        const double x = 0.50 * std::sin(twoPi * 82.4069 * t)
                       + 0.25 * std::sin(twoPi * 164.9 * t + 0.3)
                       + 0.12 * std::sin(twoPi * 247.6 * t + 1.1)
                       + 0.05 * std::sin(twoPi * 3300.0 * t);
        v[i] = static_cast<float>(env * x * 0.9);
    }
    return v;
}

} // namespace

// =============================================================================
// Tap A / Tap B passthrough
// =============================================================================
TEST_CASE("DualPathRouter is bit-exact on Tap A and Tap B with DC filter off and 0 dB trim",
          "[router][passthrough]")
{
    auto router = makeRouter(/*dcFilter*/ false);
    REQUIRE(router->getInputTrimDb() == Approx(0.0f));
    REQUIRE_FALSE(router->isDcFilterEnabled());
    REQUIRE(router->isMonitorPassthroughEnabled());

    constexpr int kBlocks = 64;
    const auto input = makeProgramMaterial(static_cast<std::size_t>(kBlocks * kBlockSize));

    SECTION("separate output buffers")
    {
        std::vector<float> dry(kBlockSize), monL(kBlockSize, 7.0f), monR(kBlockSize, 7.0f);
        std::vector<float> tapA;
        tapA.reserve(input.size());

        bool monitorExact = true;
        bool dryUntouched = true;
        for (int b = 0; b < kBlocks; ++b)
        {
            const float* src = input.data() + static_cast<std::ptrdiff_t>(b) * kBlockSize;
            std::copy_n(src, kBlockSize, dry.begin());
            const auto meta = makeMeta(static_cast<std::uint64_t>(b) * kBlockSize);

            router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize, meta);

            monitorExact = monitorExact && bitEqual(monL.data(), src, kBlockSize)
                                        && bitEqual(monR.data(), src, kBlockSize);
            dryUntouched = dryUntouched && bitEqual(dry.data(), src, kBlockSize);
            drainTapA(*router, tapA);
        }

        CHECK(monitorExact);
        CHECK(dryUntouched);
        REQUIRE(tapA.size() == input.size());
        CHECK(bitEqual(tapA.data(), input.data(), input.size()));
    }

    SECTION("aliased in-place processing (monL == dryInput)")
    {
        std::vector<float> io(kBlockSize), monR(kBlockSize, 7.0f);
        std::vector<float> tapA;
        tapA.reserve(input.size());

        bool monitorExact = true;
        for (int b = 0; b < kBlocks; ++b)
        {
            const float* src = input.data() + static_cast<std::ptrdiff_t>(b) * kBlockSize;
            std::copy_n(src, kBlockSize, io.begin());
            const auto meta = makeMeta(static_cast<std::uint64_t>(b) * kBlockSize);

            router->processBlock(io.data(), io.data(), monR.data(), kBlockSize, meta);

            monitorExact = monitorExact && bitEqual(io.data(), src, kBlockSize)
                                        && bitEqual(monR.data(), src, kBlockSize);
            drainTapA(*router, tapA);
        }

        CHECK(monitorExact);
        REQUIRE(tapA.size() == input.size());
        CHECK(bitEqual(tapA.data(), input.data(), input.size()));
    }
}

TEST_CASE("DualPathRouter forwards one metadata record per block, stamped with the Tap A position",
          "[router][metadata]")
{
    auto router = makeRouter();
    std::vector<float> dry(kBlockSize, 0.1f), monL(kBlockSize), monR(kBlockSize);

    constexpr int kBlocks = 16;
    constexpr std::uint64_t kHostOrigin = 1'000'000; // arbitrary DAW timeline position
    for (int b = 0; b < kBlocks; ++b)
    {
        auto meta = makeMeta(kHostOrigin + static_cast<std::uint64_t>(b) * kBlockSize);
        meta.isRecording = (b % 2) == 1;
        meta.pdcSamples = static_cast<std::uint32_t>(b);
        router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize, meta);
    }

    for (int b = 0; b < kBlocks; ++b)
    {
        INFO("block " << b);
        cc::AudioBlockMetadata m{};
        REQUIRE(router->popTapAMetadata(m));
        const auto expected = makeMeta(kHostOrigin + static_cast<std::uint64_t>(b) * kBlockSize);

        // samplePosition indexes the first sample of the block in the Tap A stream.
        CHECK(m.samplePosition == static_cast<std::uint64_t>(b) * kBlockSize);
        CHECK(m.numSamples == static_cast<std::uint32_t>(kBlockSize));
        // Everything else is forwarded from the host unchanged.
        CHECK(m.sampleRate == kSampleRate);
        CHECK(m.bpm == 120.0);
        CHECK(m.ppqPosition == expected.ppqPosition);
        CHECK(m.timeSigNumerator == 4);
        CHECK(m.timeSigDenominator == 4);
        CHECK(m.pdcSamples == static_cast<std::uint32_t>(b));
        CHECK(m.isPlaying);
        CHECK(m.isRecording == ((b % 2) == 1));
    }

    cc::AudioBlockMetadata extra{};
    CHECK_FALSE(router->popTapAMetadata(extra));
    CHECK(router->getTelemetrySnapshot().tapAMetadataDropped == 0);
}

TEST_CASE("DualPathRouter monitor passthrough can be muted without starving Tap A",
          "[router][passthrough]")
{
    auto router = makeRouter();
    router->setMonitorPassthroughEnabled(false);
    REQUIRE_FALSE(router->isMonitorPassthroughEnabled());

    const auto input = makeProgramMaterial(kBlockSize * 8);
    std::vector<float> dry(kBlockSize), monL(kBlockSize, 9.0f), monR(kBlockSize, 9.0f);
    std::vector<float> tapA;

    // Let any mute ramp settle, then the monitor must be silent.
    for (int b = 0; b < 8; ++b)
    {
        std::copy_n(input.data() + static_cast<std::ptrdiff_t>(b) * kBlockSize, kBlockSize, dry.begin());
        router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize,
                             makeMeta(static_cast<std::uint64_t>(b) * kBlockSize));
        drainTapA(*router, tapA);
    }

    CHECK(std::all_of(monL.begin(), monL.end(), [](float v) { return v == 0.0f; }));
    CHECK(std::all_of(monR.begin(), monR.end(), [](float v) { return v == 0.0f; }));
    REQUIRE(tapA.size() == input.size());
    CHECK(bitEqual(tapA.data(), input.data(), input.size()));
}

// =============================================================================
// DC-blocking HPF (20 Hz, 2nd-order Butterworth)
// =============================================================================
TEST_CASE("DualPathRouter DC filter removes DC by > 40 dB and passes 440 Hz within 0.1 dB",
          "[router][dsp][dc]")
{
    constexpr int kBlocks = static_cast<int>(2.0 * kSampleRate) / kBlockSize; // 2 seconds
    constexpr double twoPi = 2.0 * std::numbers::pi;

    SECTION("DC offset is rejected")
    {
        auto router = makeRouter(/*dcFilter*/ true);
        REQUIRE(router->isDcFilterEnabled());

        constexpr float kDc = 0.5f;
        std::vector<float> dry(kBlockSize, kDc), monL(kBlockSize), monR(kBlockSize);
        std::vector<float> tapA;
        tapA.reserve(static_cast<std::size_t>(kBlocks * kBlockSize));

        for (int b = 0; b < kBlocks; ++b)
        {
            router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize,
                                 makeMeta(static_cast<std::uint64_t>(b) * kBlockSize));
            drainTapA(*router, tapA);
        }

        REQUIRE(tapA.size() == static_cast<std::size_t>(kBlocks * kBlockSize));
        REQUIRE(allFinite(tapA));

        // Steady state: last 100 ms.
        const std::size_t win = static_cast<std::size_t>(kSampleRate / 10.0);
        const std::span<const float> tail(tapA.data() + tapA.size() - win, win);
        const double residual = std::max(std::abs(meanOf(tail)), rms(tail));
        const double attenuationDb = 20.0 * std::log10(static_cast<double>(kDc) / std::max(residual, 1e-30));

        INFO("DC residual " << residual << " -> attenuation " << attenuationDb << " dB");
        CHECK(attenuationDb > 40.0);
    }

    SECTION("440 Hz passes essentially untouched")
    {
        auto router = makeRouter(/*dcFilter*/ true);

        const std::size_t total = static_cast<std::size_t>(kBlocks * kBlockSize);
        std::vector<float> input(total);
        for (std::size_t i = 0; i < total; ++i)
            input[i] = static_cast<float>(0.5 * std::sin(twoPi * 440.0 * static_cast<double>(i) / kSampleRate));

        std::vector<float> dry(kBlockSize), monL(kBlockSize), monR(kBlockSize);
        std::vector<float> tapA;
        tapA.reserve(total);

        for (int b = 0; b < kBlocks; ++b)
        {
            std::copy_n(input.data() + static_cast<std::ptrdiff_t>(b) * kBlockSize, kBlockSize, dry.begin());
            router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize,
                                 makeMeta(static_cast<std::uint64_t>(b) * kBlockSize));
            drainTapA(*router, tapA);
        }

        REQUIRE(tapA.size() == total);
        REQUIRE(allFinite(tapA));

        // Measure over the final second (transient long gone; 440 full cycles).
        const std::size_t win = static_cast<std::size_t>(kSampleRate);
        const std::span<const float> out(tapA.data() + total - win, win);
        const std::span<const float> in(input.data() + total - win, win);
        const double gainDb = 20.0 * std::log10(rms(out) / rms(in));

        INFO("440 Hz passband gain " << gainDb << " dB");
        CHECK(std::abs(gainDb) < 0.1);
    }
}

// =============================================================================
// Input trim smoothing
// =============================================================================
TEST_CASE("DualPathRouter +6 dB input trim converges smoothly without zipper steps",
          "[router][trim]")
{
    auto router = makeRouter(/*dcFilter*/ false);

    constexpr float kLevel = 0.25f;
    constexpr int kSettleBlocks = 16;
    constexpr int kRampBlocks = 400; // ~1.07 s: far beyond any sane smoothing time

    std::vector<float> dry(kBlockSize, kLevel), monL(kBlockSize), monR(kBlockSize);
    std::vector<float> tapA;

    for (int b = 0; b < kSettleBlocks; ++b)
    {
        router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize,
                             makeMeta(static_cast<std::uint64_t>(b) * kBlockSize));
    }
    drainTapA(*router, tapA);
    REQUIRE_FALSE(tapA.empty());
    CHECK(tapA.back() == kLevel);
    tapA.clear();

    router->setInputTrimDb(6.0f);
    CHECK(router->getInputTrimDb() == Approx(6.0f));

    for (int b = 0; b < kRampBlocks; ++b)
    {
        router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize,
                             makeMeta(static_cast<std::uint64_t>(kSettleBlocks + b) * kBlockSize));
        drainTapA(*router, tapA);
    }

    REQUIRE(tapA.size() == static_cast<std::size_t>(kRampBlocks * kBlockSize));
    REQUIRE(allFinite(tapA));

    const double target = static_cast<double>(kLevel) * std::pow(10.0, 6.0 / 20.0); // 0.49881
    const double totalRise = target - static_cast<double>(kLevel);

    // 1. Converges to the +6 dB target.
    CHECK(static_cast<double>(tapA.back()) == Approx(target).epsilon(1e-3));

    // 2. Not an instantaneous jump: the first output sample must still be near
    //    the old level, and no single-sample step may exceed 10% of the move.
    CHECK(static_cast<double>(tapA.front()) < static_cast<double>(kLevel) + 0.5 * totalRise);

    double maxStep = std::abs(static_cast<double>(tapA.front()) - static_cast<double>(kLevel));
    bool monotonic = true;
    for (std::size_t i = 1; i < tapA.size(); ++i)
    {
        const double step = static_cast<double>(tapA[i]) - static_cast<double>(tapA[i - 1]);
        maxStep = std::max(maxStep, std::abs(step));
        if (step < -1e-6)
            monotonic = false;
    }
    INFO("largest per-sample step " << maxStep << " of total rise " << totalRise);
    CHECK(maxStep < 0.10 * totalRise);
    CHECK(monotonic);

    // 3. Never overshoots the target by more than float rounding.
    const float peak = *std::max_element(tapA.begin(), tapA.end());
    CHECK(static_cast<double>(peak) <= target * (1.0 + 1e-4));
}

// =============================================================================
// Clip detection (>= -0.3 dBFS) and clearClipFlag()
// =============================================================================
TEST_CASE("DualPathRouter latches clip at >= -0.3 dBFS until clearClipFlag()", "[router][clip]")
{
    const double thresholdLinear = static_cast<double>(cc::DualPathRouter::kClipThresholdLinear);
    CHECK(thresholdLinear == Approx(std::pow(10.0, -0.3 / 20.0)).epsilon(1e-4)); // 0.96605

    auto router = makeRouter();
    std::vector<float> dry(kBlockSize, 0.5f), monL(kBlockSize), monR(kBlockSize);
    std::uint64_t pos = 0;
    auto run = [&]
    {
        router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize, makeMeta(pos));
        pos += kBlockSize;
        std::vector<float> discard;
        drainTapA(*router, discard);
    };

    const float thrF = static_cast<float>(thresholdLinear);
    // Smallest float that is >= the threshold regardless of float/double compare.
    const float atThreshold = (static_cast<double>(thrF) >= thresholdLinear) ? thrF : std::nextafter(thrF, 2.0f);
    const float belowThreshold = static_cast<float>(thresholdLinear * 0.99); // ~ -0.39 dBFS

    run();
    CHECK_FALSE(clipFlagOf(router->getTelemetrySnapshot()));

    SECTION("just below threshold does not clip")
    {
        dry[17] = belowThreshold;
        dry[90] = -belowThreshold;
        run();
        CHECK_FALSE(clipFlagOf(router->getTelemetrySnapshot()));
    }

    SECTION("positive peak at threshold clips, latches, and clears")
    {
        dry[63] = atThreshold;
        run();
        CHECK(clipFlagOf(router->getTelemetrySnapshot()));

        dry[63] = 0.5f;
        for (int i = 0; i < 4; ++i)
            run();
        CHECK(clipFlagOf(router->getTelemetrySnapshot())); // latched (held) until cleared

        router->clearClipFlag();
        CHECK_FALSE(clipFlagOf(router->getTelemetrySnapshot()));

        run();
        CHECK_FALSE(clipFlagOf(router->getTelemetrySnapshot()));
    }

    SECTION("negative full-scale peak clips")
    {
        dry[5] = -1.0f;
        run();
        CHECK(clipFlagOf(router->getTelemetrySnapshot()));
        router->clearClipFlag();
        dry[5] = 0.5f;
        run();
        CHECK_FALSE(clipFlagOf(router->getTelemetrySnapshot()));
    }
}

// =============================================================================
// Tap A ring overrun accounting
// =============================================================================
TEST_CASE("DualPathRouter counts Tap A overruns without crashing or disturbing Tap B",
          "[router][overrun]")
{
    auto router = makeRouter();
    REQUIRE(cc::DualPathRouter::kTapARingCapacity == 65536);
    REQUIRE(cc::DualPathRouter::kMetadataRingCapacity == 1024);

    const std::uint64_t droppedBefore = droppedOf(router->getTelemetrySnapshot());
    CHECK(droppedBefore == 0);

    // Enough blocks to overflow the 65,536-sample ring by 100 blocks, while
    // staying under the 1,024-entry metadata ring.
    constexpr int kBlocks = static_cast<int>(cc::DualPathRouter::kTapARingCapacity / kBlockSize) + 100;
    static_assert(kBlocks < static_cast<int>(cc::DualPathRouter::kMetadataRingCapacity));

    const auto input = makeProgramMaterial(kBlockSize);
    std::vector<float> dry(input), monL(kBlockSize), monR(kBlockSize);

    bool monitorExact = true;
    for (int b = 0; b < kBlocks; ++b)
    {
        router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize,
                             makeMeta(static_cast<std::uint64_t>(b) * kBlockSize));
        monitorExact = monitorExact && bitEqual(monL.data(), input.data(), kBlockSize)
                                    && bitEqual(monR.data(), input.data(), kBlockSize);
    }

    constexpr auto kRingCap = static_cast<std::uint64_t>(cc::DualPathRouter::kTapARingCapacity);
    constexpr auto kBlockU64 = static_cast<std::uint64_t>(kBlockSize);
    const std::uint64_t pushedTotal = static_cast<std::uint64_t>(kBlocks) * kBlockU64;
    const std::uint64_t available = static_cast<std::uint64_t>(router->tapAAvailableSamples());
    const std::uint64_t dropped = droppedOf(router->getTelemetrySnapshot()) - droppedBefore;

    INFO("pushed " << pushedTotal << ", buffered " << available << ", dropped " << dropped);
    CHECK(monitorExact); // the monitor path must never suffer from a slow consumer
    CHECK(available <= kRingCap);
    // Ring is (nearly) full: at most one block of slack for all-or-nothing block pushes.
    CHECK(available + kBlockU64 >= kRingCap - 1);
    CHECK(dropped > 0);
    CHECK(dropped + available == pushedTotal); // every sample is either buffered or accounted for
    CHECK(available == kRingCap);               // all 65,536 slots are usable
    CHECK(router->getTelemetrySnapshot().totalSamplesProcessed == pushedTotal);
    CHECK(router->getTelemetrySnapshot().tapAMetadataDropped == 0);

    // Metadata keeps counting stream positions across the dropped samples.
    cc::AudioBlockMetadata lastMeta{};
    int metaCount = 0;
    for (cc::AudioBlockMetadata m{}; router->popTapAMetadata(m);)
    {
        lastMeta = m;
        ++metaCount;
    }
    CHECK(metaCount == kBlocks);
    CHECK(lastMeta.samplePosition == pushedTotal - kBlockU64);

    // Recovery: the consumer catches up and new audio flows again.
    std::vector<float> sink;
    sink.reserve(static_cast<std::size_t>(cc::DualPathRouter::kTapARingCapacity));
    CHECK(drainTapA(*router, sink) == available);
    CHECK(router->tapAAvailableSamples() == 0);

    router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize,
                         makeMeta(pushedTotal));
    sink.clear();
    REQUIRE(drainTapA(*router, sink) == static_cast<std::size_t>(kBlockSize));
    CHECK(bitEqual(sink.data(), input.data(), kBlockSize));
    CHECK(droppedOf(router->getTelemetrySnapshot()) - droppedBefore == dropped); // no new drops
}

TEST_CASE("DualPathRouter reset() keeps passthrough bit-exact", "[router][passthrough]")
{
    auto router = makeRouter();
    const auto input = makeProgramMaterial(kBlockSize);
    std::vector<float> dry(input), monL(kBlockSize), monR(kBlockSize);

    router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize, makeMeta(0));
    std::vector<float> sink;
    drainTapA(*router, sink);
    drainMetadata(*router);

    router->reset();
    CHECK(router->tapAAvailableSamples() == 0);

    router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize, makeMeta(kBlockSize));
    CHECK(bitEqual(monL.data(), input.data(), kBlockSize));
    sink.clear();
    REQUIRE(drainTapA(*router, sink) == static_cast<std::size_t>(kBlockSize));
    CHECK(bitEqual(sink.data(), input.data(), kBlockSize));
}

// =============================================================================
// STRICT real-time safety: zero heap allocations on the audio thread
// =============================================================================
namespace
{
// Volatile sinks force intentional allocations to escape so the optimiser may
// not elide the new/delete pair ([expr.new]/10 permits eliding unescaped ones).
int* volatile gSinkInt = nullptr;
int* volatile gSinkArray = nullptr;
void* volatile gSinkAligned = nullptr;
int* volatile gSinkNothrow = nullptr;
const int* volatile gSinkVector = nullptr;

struct alignas(64) CacheLineBlock
{
    float data[16];
};
} // namespace

TEST_CASE("RTAllocGuard is not a no-op: intentional allocations inside it are counted",
          "[rt][alloc]")
{
    const ScopedSilentViolationHandler silent;

    // Outside a real-time section allocations are legal and are not counted.
    cc::resetRealTimeAllocationCount();
    REQUIRE_FALSE(cc::isInRealTimeSection());
    gSinkInt = new int(1);
    delete gSinkInt;
    gSinkInt = nullptr;
    CHECK(cc::getRealTimeAllocationCount() == 0);

    std::uint64_t afterNew = 0, afterArray = 0, afterAligned = 0, afterNothrow = 0, afterVector = 0;
    bool inSection = false;
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        inSection = cc::isInRealTimeSection();

        gSinkInt = new int(42);
        afterNew = static_cast<std::uint64_t>(cc::getRealTimeAllocationCount());

        gSinkArray = new int[8];
        afterArray = static_cast<std::uint64_t>(cc::getRealTimeAllocationCount());

        gSinkAligned = new CacheLineBlock{};
        afterAligned = static_cast<std::uint64_t>(cc::getRealTimeAllocationCount());

        gSinkNothrow = new (std::nothrow) int(7);
        afterNothrow = static_cast<std::uint64_t>(cc::getRealTimeAllocationCount());

        std::vector<int> v;
        v.push_back(1); // the classic forbidden audio-thread operation
        gSinkVector = v.data();
        afterVector = static_cast<std::uint64_t>(cc::getRealTimeAllocationCount());
    }
    const bool inSectionAfter = cc::isInRealTimeSection();

    delete gSinkInt;
    delete[] gSinkArray;
    delete static_cast<CacheLineBlock*>(gSinkAligned);
    delete gSinkNothrow;
    gSinkInt = nullptr;
    gSinkArray = nullptr;
    gSinkAligned = nullptr;
    gSinkNothrow = nullptr;
    gSinkVector = nullptr;

    CHECK(inSection);
    CHECK_FALSE(inSectionAfter);
    CHECK(afterNew == 1);     // operator new
    CHECK(afterArray == 2);   // operator new[]
    CHECK(afterAligned == 3); // operator new(size_t, align_val_t)
    CHECK(afterNothrow == 4); // operator new(size_t, nothrow_t)
    CHECK(afterVector >= 5);  // std::vector::push_back

    // Manual enter/exit API behaves like the guard.
    cc::resetRealTimeAllocationCount();
    cc::enterRealTimeSection();
    const bool manualIn = cc::isInRealTimeSection();
    gSinkInt = new int(3);
    const auto manualCount = static_cast<std::uint64_t>(cc::getRealTimeAllocationCount());
    cc::exitRealTimeSection();
    delete gSinkInt;
    gSinkInt = nullptr;

    CHECK(manualIn);
    CHECK_FALSE(cc::isInRealTimeSection());
    CHECK(manualCount == 1);
    cc::resetRealTimeAllocationCount();
}

TEST_CASE("RTAllocGuard only flags allocations on the guarded thread", "[rt][alloc][concurrency]")
{
    const ScopedSilentViolationHandler silent;

    std::atomic<int> stage{ 0 };
    std::thread worker([&]
    {
        while (stage.load(std::memory_order_acquire) != 1)
            std::this_thread::yield();
        // Non-RT thread allocating while the main thread is inside a guard.
        auto* p = new std::vector<int>(1024, 3);
        gSinkVector = p->data();
        delete p;
        gSinkVector = nullptr;
        stage.store(2, std::memory_order_release);
    });

    std::uint64_t count = 0;
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        stage.store(1, std::memory_order_release);
        while (stage.load(std::memory_order_acquire) != 2)
            std::this_thread::yield();
        count = static_cast<std::uint64_t>(cc::getRealTimeAllocationCount());
    }
    worker.join();

    CHECK(count == 0);
}

TEST_CASE("A take receives the exact conditioned Tap A stream even when the analysis ring fills",
          "[rt][router][take]")
{
    auto router = makeRouter(true);
    router->setMonitorPassthroughEnabled(false);
    router->setInputTrimDb(-4.5f);
    const auto input = makeProgramMaterial(cc::DualPathRouter::kTapARingCapacity + 39);
    std::vector<float> copy(input.size()), popped(input.size()), muted(input.size());
    std::span<float> remaining(copy);
    const cc::TapACapture capture{&remaining, [](void* context, std::span<const float> block) noexcept {
        auto& dst = *static_cast<std::span<float>*>(context);
        std::copy(block.begin(), block.end(), dst.begin());
        dst = dst.subspan(block.size());
    }};
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        router->processBlock(input.data(), muted.data(), nullptr,
                             static_cast<std::uint32_t>(input.size()), {}, &capture);
    }
    CHECK(cc::getRealTimeAllocationCount() == 0);
    CHECK(remaining.empty());
    CHECK(copy != input);
    CHECK(std::ranges::all_of(muted, [](float value) { return value == 0.0f; }));
    const auto read = router->popTapASamples(popped);
    REQUIRE(read == cc::DualPathRouter::kTapARingCapacity);
    CHECK(std::equal(popped.begin(), popped.begin() + static_cast<std::ptrdiff_t>(read), copy.begin()));
    CHECK(router->getTelemetrySnapshot().tapADroppedSamples == 39);
}

TEST_CASE("STRICT: DualPathRouter::processBlock performs zero heap allocations over 1,000 blocks",
          "[rt][alloc][router]")
{
    const ScopedSilentViolationHandler silent;

    constexpr int kBlocks = 1000;
    auto router = makeRouter(/*dcFilter*/ true);

    // Everything the audio thread touches is allocated up front.
    const auto program = makeProgramMaterial(static_cast<std::size_t>(kBlocks * kBlockSize));
    std::vector<float> dry(kBlockSize), monL(kBlockSize), monR(kBlockSize);
    std::vector<float> consumer(kBlockSize * 2);
    std::vector<float> finalMonitor(kBlockSize);
    cc::AudioBlockMetadata popped{};

    std::uint64_t allocations = 0;
    bool inSection = false;
    bool outputsFinite = true;
    std::size_t tapASamplesSeen = 0;
    int metadataSeen = 0;
    bool clipObserved = false;

    {
        const cc::ScopedNoDenormals noDenormals;
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        inSection = cc::isInRealTimeSection();

        for (int b = 0; b < kBlocks; ++b)
        {
            // Parameter automation from a "UI thread" (same thread here: the
            // setters are atomics and must be RT-safe too).
            router->setInputTrimDb(static_cast<float>((b % 25) - 12));
            router->setDcFilterEnabled((b % 3) != 0);
            router->setMonitorPassthroughEnabled((b % 11) != 0);
            if ((b % 7) == 0)
                router->clearClipFlag();

            const float* src = program.data() + static_cast<std::ptrdiff_t>(b) * kBlockSize;
            std::memcpy(dry.data(), src, sizeof(float) * kBlockSize);
            if ((b % 50) == 25)
                dry[3] = 1.0f; // occasional full-scale transient -> clip path

            router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize,
                                 makeMeta(static_cast<std::uint64_t>(b) * kBlockSize));

            const auto snapshot = router->getTelemetrySnapshot();
            clipObserved = clipObserved || clipFlagOf(snapshot);
            (void) droppedOf(snapshot);
            (void) router->tapAAvailableSamples();
            (void) router->getInputTrimDb();

            // Consumer side drained on the same thread (also must not allocate).
            tapASamplesSeen += static_cast<std::size_t>(router->popTapASamples(std::span<float>(consumer)));
            while (router->popTapAMetadata(popped))
                ++metadataSeen;

            for (int i = 0; i < kBlockSize; ++i)
            {
                if (!std::isfinite(monL[static_cast<std::size_t>(i)]) || !std::isfinite(monR[static_cast<std::size_t>(i)]))
                    outputsFinite = false;
            }
        }

        std::memcpy(finalMonitor.data(), monL.data(), sizeof(float) * kBlockSize);
        allocations = static_cast<std::uint64_t>(cc::getRealTimeAllocationCount());
    }

    INFO("heap allocations on the audio thread: " << allocations);
    CHECK(inSection);
    REQUIRE(allocations == 0);
    CHECK(outputsFinite);
    CHECK(clipObserved);
    CHECK(tapASamplesSeen == static_cast<std::size_t>(kBlocks * kBlockSize));
    CHECK(metadataSeen == kBlocks);
    CHECK(allFinite(finalMonitor));
}

// =============================================================================
// Denormal safety
// =============================================================================
TEST_CASE("ScopedNoDenormals flushes subnormals and restores the previous FP mode",
          "[rt][denormal]")
{
    volatile float smallestNormal = std::numeric_limits<float>::min();
    volatile float half = 0.5f;

    volatile float baseline = smallestNormal * half;
    const bool baselineSubnormal = std::fpclassify(baseline) == FP_SUBNORMAL;

    volatile float flushed = 1.0f;
    volatile float flushedInput = 1.0f;
    {
        const cc::ScopedNoDenormals guard;
        flushed = smallestNormal * half; // FTZ: subnormal result -> 0
        volatile float subnormalInput = std::numeric_limits<float>::denorm_min();
        volatile float one = 1.0f;
        flushedInput = subnormalInput * one; // DAZ: subnormal operand -> 0
    }
    volatile float after = smallestNormal * half;

    CHECK(flushed == 0.0f);
    CHECK(flushedInput == 0.0f);
    CHECK((std::fpclassify(after) == FP_SUBNORMAL) == baselineSubnormal);
}

TEST_CASE("DualPathRouter emits no subnormals while its DC filter decays into silence",
          "[rt][denormal][router]")
{
    auto router = makeRouter(/*dcFilter*/ true);

    constexpr int kBlocks = static_cast<int>(3.0 * kSampleRate) / kBlockSize; // 3 s of decay
    std::vector<float> dry(kBlockSize, 0.0f), monL(kBlockSize), monR(kBlockSize);
    std::vector<float> chunk(kBlockSize * 2);

    std::size_t subnormals = 0;
    std::size_t nonFinite = 0;
    float tailPeak = 0.0f;

    {
        const cc::ScopedNoDenormals noDenormals;
        for (int b = 0; b < kBlocks; ++b)
        {
            std::fill(dry.begin(), dry.end(), 0.0f);
            if (b == 0)
            {
                dry[0] = 1.0f; // impulse + DC step excite the IIR state
                std::fill(dry.begin() + 1, dry.end(), 0.8f);
            }

            router->processBlock(dry.data(), monL.data(), monR.data(), kBlockSize,
                                 makeMeta(static_cast<std::uint64_t>(b) * kBlockSize));
            const auto got = static_cast<std::size_t>(router->popTapASamples(std::span<float>(chunk)));
            drainMetadata(*router); // 3 s of blocks exceeds the 1,024-entry metadata ring

            auto inspect = [&](float v)
            {
                if (std::fpclassify(v) == FP_SUBNORMAL)
                    ++subnormals;
                if (!std::isfinite(v))
                    ++nonFinite;
            };
            for (std::size_t i = 0; i < got; ++i)
                inspect(chunk[i]);
            for (const float v : monL)
                inspect(v);
            for (const float v : monR)
                inspect(v);

            if (b >= kBlocks - 10)
            {
                for (std::size_t i = 0; i < got; ++i)
                    tailPeak = std::max(tailPeak, std::abs(chunk[i]));
            }
        }
    }

    CHECK(subnormals == 0);
    CHECK(nonFinite == 0);
    CHECK(tailPeak < 1.0e-6f);
}
