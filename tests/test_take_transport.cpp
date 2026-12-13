// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// Deterministic unit tests for choralim::app::TakeTransport:
//   * bounded mono Dry DI capture (48 kHz and non-48 kHz) and exact stop handoff,
//   * explicit-only playback, pause, seek, end-of-take stop, and additive monitor mixing,
//   * wrong-rate playback and capture rejection (both message-thread and RT-thread guards),
//   * bounded 120-second capture limit auto-stop exposing captured audio,
//   * device restarts, device stops, device errors, and disconnected input handling,
//   * zero heap allocations in RT audio callbacks under RTAllocGuard,
//   * multi-threaded stop/copy/play/clear handoff stress without races.

#include "TakeTransport.h"

#include <choralim/core/audio_block_metadata.hpp>
#include <choralim/core/dual_path_router.hpp>
#include <choralim/core/rt_safety.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numbers>
#include <thread>
#include <vector>

namespace ca = choralim::app;
namespace cc = choralim::core;
using Catch::Approx;

namespace {

void silentViolationHandler() noexcept {}

class ScopedSilentViolationHandler {
public:
    ScopedSilentViolationHandler() noexcept { cc::setRTAllocViolationHandler(&silentViolationHandler); }
    ~ScopedSilentViolationHandler() { cc::setRTAllocViolationHandler(nullptr); }

    ScopedSilentViolationHandler(const ScopedSilentViolationHandler&) = delete;
    ScopedSilentViolationHandler& operator=(const ScopedSilentViolationHandler&) = delete;
};

float synthDrySample(std::size_t index, double sampleRate) noexcept
{
    constexpr double twoPi = 2.0 * std::numbers::pi;
    const double t = static_cast<double>(index) / sampleRate;
    return static_cast<float>(0.55 * std::sin(twoPi * 110.0 * t)
                              + 0.25 * std::sin(twoPi * 329.6276 * t + 0.3));
}

std::vector<float> makeSignal(std::size_t count, double sampleRate)
{
    std::vector<float> signal(count);
    for (std::size_t i = 0; i < count; ++i)
        signal[i] = synthDrySample(i, sampleRate);
    return signal;
}

bool vectorsBitIdentical(const std::vector<float>& a, const std::vector<float>& b) noexcept
{
    if (a.size() != b.size())
        return false;
    if (a.empty())
        return true;
    return std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

} // namespace

TEST_CASE("TakeTransport starts idle and rejects invalid operations cleanly", "[take][transport][idle]")
{
    ca::TakeTransport transport;

    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.durationSeconds() == 0.0);
    CHECK(transport.positionSeconds() == 0.0);
    CHECK(transport.sampleRate() == 0.0);
    CHECK(transport.copySamples().empty());
    CHECK(transport.error().empty());
    CHECK(transport.maxDurationSeconds() == Approx(120.0));

    // Safe no-ops while idle.
    transport.stopRecording();
    transport.pause();
    transport.seek(1.0);
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.isPlaying());

    // Playing an empty transport fails cleanly with an error.
    CHECK_FALSE(transport.play(0.0));
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(transport.error().empty());

    // Invalid capture sample rates are rejected.
    CHECK_FALSE(transport.startRecording(0.0));
    CHECK_FALSE(transport.error().empty());
    CHECK_FALSE(transport.startRecording(-48000.0));
    CHECK_FALSE(transport.startRecording(std::numeric_limits<double>::quiet_NaN()));
    CHECK_FALSE(transport.startRecording(std::numeric_limits<double>::infinity()));
    CHECK_FALSE(transport.startRecording(1.0e9));
    CHECK_FALSE(transport.isRecording());

    transport.clear();
    CHECK(transport.error().empty());
}

TEST_CASE("TakeTransport captures dry mono signal bit-identically and never auto-plays on stop",
          "[take][transport][capture]")
{
    constexpr double kRate = 48000.0;
    const std::vector<float> input = makeSignal(2048, kRate);
    constexpr std::array<std::size_t, 6> kBlocks { 64, 128, 256, 513, 575, 512 };

    ca::TakeTransport transport;
    REQUIRE(transport.startRecording(kRate));
    CHECK(transport.isRecording());
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.sampleRate() == Approx(kRate));
    CHECK(transport.error().empty());

    // Double startRecording does not clobber the active recording.
    CHECK_FALSE(transport.startRecording(kRate));
    CHECK(transport.isRecording());

    std::size_t offset = 0;
    for (const std::size_t n : kBlocks) {
        std::vector<float> outL(n, 0.25f);
        std::vector<float> outR(n, -0.25f);
        transport.processAudioBlock(input.data() + offset, outL.data(), outR.data(), n, kRate, true);

        // Recording must never disturb monitor outputs.
        for (std::size_t i = 0; i < n; ++i) {
            CHECK(outL[i] == 0.25f);
            CHECK(outR[i] == -0.25f);
        }

        offset += n;
        CHECK(transport.durationSeconds() == Approx(static_cast<double>(offset) / kRate));
        CHECK(transport.positionSeconds() == Approx(static_cast<double>(offset) / kRate));
        // copySamples() exposes stopped audio only.
        CHECK(transport.copySamples().empty());
    }
    REQUIRE(offset == input.size());

    // Cannot start playback while recording.
    CHECK_FALSE(transport.play(0.0));
    CHECK(transport.isRecording());
    CHECK_FALSE(transport.isPlaying());

    transport.stopRecording();
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.durationSeconds() == Approx(static_cast<double>(input.size()) / kRate));
    CHECK(transport.positionSeconds() == Approx(0.0));

    // Confirm playback does NOT start automatically after stopRecording().
    std::vector<float> quietL(256, 0.125f);
    std::vector<float> quietR(256, -0.125f);
    transport.processPlayback(quietL.data(), quietR.data(), 256, kRate);
    for (std::size_t i = 0; i < 256; ++i) {
        CHECK(quietL[i] == 0.125f);
        CHECK(quietR[i] == -0.125f);
    }

    const std::vector<float> captured = transport.copySamples();
    REQUIRE(vectorsBitIdentical(captured, input));
}

TEST_CASE("TakeTransport supports non-48k capture and explicit additive playback with seek/pause",
          "[take][transport][playback][non48k]")
{
    for (const double rate : { 44100.0, 96000.0 }) {
        DYNAMIC_SECTION("sample rate " << rate)
        {
            const std::size_t total = static_cast<std::size_t>(rate / 20.0); // 50 ms
            const std::vector<float> input = makeSignal(total, rate);

            ca::TakeTransport transport;
            REQUIRE(transport.startRecording(rate));
            transport.processCapture(input.data(), input.size(), rate, true);
            transport.stopRecording();

            REQUIRE(transport.sampleRate() == Approx(rate));
            REQUIRE(transport.durationSeconds() == Approx(static_cast<double>(total) / rate));
            REQUIRE(vectorsBitIdentical(transport.copySamples(), input));

            // Play first 128 samples additively over an existing live monitor signal.
            REQUIRE(transport.play(0.0));
            CHECK(transport.isPlaying());
            CHECK(transport.error().empty());

            constexpr std::size_t kChunk = 128;
            std::vector<float> outL(kChunk, 0.1f);
            std::vector<float> outR(kChunk, -0.2f);
            transport.processPlayback(outL.data(), outR.data(), kChunk, rate);

            for (std::size_t i = 0; i < kChunk; ++i) {
                CHECK(outL[i] == Approx(0.1f + input[i]).margin(1e-6f));
                CHECK(outR[i] == Approx(-0.2f + input[i]).margin(1e-6f));
            }
            CHECK(transport.positionSeconds() == Approx(static_cast<double>(kChunk) / rate));

            // Pause preserves position and stops adding to outputs.
            transport.pause();
            CHECK_FALSE(transport.isPlaying());
            const double pausedPos = transport.positionSeconds();
            CHECK(pausedPos == Approx(static_cast<double>(kChunk) / rate));

            std::fill(outL.begin(), outL.end(), 0.5f);
            std::fill(outR.begin(), outR.end(), 0.5f);
            transport.processPlayback(outL.data(), outR.data(), kChunk, rate);
            for (std::size_t i = 0; i < kChunk; ++i) {
                CHECK(outL[i] == 0.5f);
                CHECK(outR[i] == 0.5f);
            }

            // Seek while stopped clamps negative and overshoot positions.
            transport.seek(-5.0);
            CHECK(transport.positionSeconds() == Approx(0.0));
            transport.seek(999.0);
            CHECK(transport.positionSeconds() == Approx(transport.durationSeconds()));

            // Play from midpoint, then seek while playing and run past end of take.
            const std::size_t midSample = total / 2;
            const double midSec = static_cast<double>(midSample) / rate;
            REQUIRE(transport.play(midSec));
            CHECK(transport.isPlaying());

            const std::size_t seekSample = total - 60;
            const double seekSec = static_cast<double>(seekSample) / rate;
            transport.seek(seekSec);
            CHECK(transport.positionSeconds() == Approx(seekSec));

            // Request more samples than remain (128 > 60): tail must stay untouched and stop cleanly.
            std::vector<float> tailL(kChunk, 0.3f);
            std::vector<float> tailR(kChunk, -0.3f);
            transport.processPlayback(tailL.data(), tailR.data(), kChunk, rate);

            for (std::size_t i = 0; i < 60; ++i) {
                CHECK(tailL[i] == Approx(0.3f + input[seekSample + i]).margin(1e-6f));
                CHECK(tailR[i] == Approx(-0.3f + input[seekSample + i]).margin(1e-6f));
            }
            for (std::size_t i = 60; i < kChunk; ++i) {
                CHECK(tailL[i] == 0.3f);
                CHECK(tailR[i] == -0.3f);
            }

            CHECK_FALSE(transport.isPlaying());
            CHECK(transport.positionSeconds() == Approx(transport.durationSeconds()));
            CHECK(transport.error().empty());

            // Playing with aliased mono pointers does not double-sum.
            REQUIRE(transport.play(0.0));
            std::vector<float> mono(64, 0.0f);
            transport.processPlayback(mono.data(), mono.data(), mono.size(), rate);
            for (std::size_t i = 0; i < mono.size(); ++i)
                CHECK(mono[i] == Approx(input[i]).margin(1e-6f));

            // Playing with null left or null right is safe.
            std::vector<float> rightOnly(64, 0.0f);
            transport.processPlayback(nullptr, rightOnly.data(), rightOnly.size(), rate);
            for (std::size_t i = 0; i < rightOnly.size(); ++i)
                CHECK(rightOnly[i] == Approx(input[64 + i]).margin(1e-6f));
        }
    }
}

TEST_CASE("TakeTransport prevents wrong-rate playback and wrong-rate capture",
          "[take][transport][samplerate]")
{
    constexpr double kCaptureRate = 44100.0;
    constexpr double kWrongRate = 48000.0;
    const std::vector<float> input = makeSignal(1024, kCaptureRate);

    ca::TakeTransport transport;
    transport.onDeviceAboutToStart(kCaptureRate, true);

    // Capturing at a rate different from the active audio device is rejected.
    CHECK_FALSE(transport.startRecording(kWrongRate));
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.error().empty());

    // Capture at matching 44.1 kHz succeeds.
    REQUIRE(transport.startRecording(kCaptureRate));
    transport.processCapture(input.data(), input.size(), kCaptureRate, true);
    transport.stopRecording();
    REQUIRE(vectorsBitIdentical(transport.copySamples(), input));

    // Device switches to 48 kHz -> play() must refuse wrong-rate playback.
    transport.onDeviceAboutToStart(kWrongRate, true);
    CHECK_FALSE(transport.play(0.0));
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(transport.error().empty());

    std::vector<float> outL(256, 0.0f);
    std::vector<float> outR(256, 0.0f);
    transport.processPlayback(outL.data(), outR.data(), outL.size(), kWrongRate);
    for (std::size_t i = 0; i < outL.size(); ++i) {
        CHECK(outL[i] == 0.0f);
        CHECK(outR[i] == 0.0f);
    }

    // Switching back to 44.1 kHz restores valid playback.
    transport.onDeviceAboutToStart(kCaptureRate, true);
    REQUIRE(transport.play(0.0));
    CHECK(transport.isPlaying());
    CHECK(transport.error().empty());

    // RT guard: even if an RT playback block arrives with a mismatched sample rate,
    // playback stops immediately without emitting pitched/corrupted samples.
    std::fill(outL.begin(), outL.end(), 0.2f);
    std::fill(outR.begin(), outR.end(), 0.2f);
    transport.processPlayback(outL.data(), outR.data(), outL.size(), kWrongRate);
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(transport.error().empty());
    for (std::size_t i = 0; i < outL.size(); ++i) {
        CHECK(outL[i] == 0.2f);
        CHECK(outR[i] == 0.2f);
    }

    // RT guard during recording: mismatched block rate stops recording and preserves prior samples.
    REQUIRE(transport.startRecording(kCaptureRate));
    transport.processCapture(input.data(), 512, kCaptureRate, true);
    CHECK(transport.isRecording());
    transport.processCapture(input.data() + 512, 512, kWrongRate, true);
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.error().empty());
    const auto partial = transport.copySamples();
    REQUIRE(partial.size() == 512);
    CHECK(std::memcmp(partial.data(), input.data(), 512 * sizeof(float)) == 0);
}

TEST_CASE("TakeTransport stops cleanly at the 120-second bounded limit and exposes captured audio",
          "[take][transport][limit]")
{
    constexpr double kRate = 48000.0;
    constexpr std::size_t kExpectedMaxSamples = 120 * 48000; // 5,760,000 samples

    ca::TakeTransport transport;
    REQUIRE(transport.maxDurationSeconds() == Approx(120.0));
    REQUIRE(transport.startRecording(kRate));

    // Feed 4096-sample blocks until straddling and exceeding the 120 s limit.
    constexpr std::size_t kBlock = 4096;
    std::vector<float> block(kBlock);
    std::size_t totalFed = 0;
    int blockIndex = 0;
    while (totalFed < kExpectedMaxSamples + kBlock * 2) {
        // Unique deterministic marker per block so boundary accuracy is verifiable.
        const float marker = static_cast<float>((blockIndex % 1000) + 1) * 0.0005f;
        std::fill(block.begin(), block.end(), marker);
        if (totalFed <= kExpectedMaxSamples && totalFed + kBlock > kExpectedMaxSamples) {
            const std::size_t lastIdx = kExpectedMaxSamples - totalFed - 1;
            block[lastIdx] = 0.777f;
            block[lastIdx + 1] = -0.999f; // must be dropped past limit
        }

        transport.processCapture(block.data(), block.size(), kRate, true);
        totalFed += kBlock;
        ++blockIndex;
    }

    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.reachedLimit());
    CHECK(transport.error().empty());
    CHECK(transport.durationSeconds() == Approx(120.0));
    CHECK(transport.positionSeconds() == Approx(0.0));

    const std::vector<float> captured = transport.copySamples();
    REQUIRE(captured.size() == kExpectedMaxSamples);
    CHECK(captured.front() == Approx(0.0005f));
    CHECK(captured.back() == Approx(0.777f));

    // Exposed take can be played immediately from near the end.
    REQUIRE(transport.play(119.999));
    CHECK(transport.isPlaying());
    std::vector<float> outL(128, 0.0f);
    std::vector<float> outR(128, 0.0f);
    transport.processPlayback(outL.data(), outR.data(), outL.size(), kRate);
    CHECK_FALSE(transport.isPlaying()); // reached 120.0 s end inside the 128-sample block
    CHECK(outL[47] == Approx(0.777f));  // 0.001 s = 48 samples -> index 47 is final sample
    CHECK(outL[48] == 0.0f);            // tail untouched
}

TEST_CASE("TakeTransport handles device restarts, stops, errors, and disconnected input cleanly",
          "[take][transport][device]")
{
    constexpr double kRate = 48000.0;
    const std::vector<float> input = makeSignal(1024, kRate);

    ca::TakeTransport transport;
    transport.onDeviceAboutToStart(kRate, true);

    // 1. Disconnected input mid-recording via RT callback stops cleanly and preserves prior audio.
    REQUIRE(transport.startRecording(kRate));
    transport.processCapture(input.data(), 400, kRate, true);
    transport.processCapture(nullptr, 256, kRate, false);
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(transport.error().empty());
    {
        const auto partial = transport.copySamples();
        REQUIRE(partial.size() == 400);
        CHECK(std::memcmp(partial.data(), input.data(), 400 * sizeof(float)) == 0);
    }

    // 2. Disconnected input before startRecording fails cleanly without destroying previous take.
    transport.setInputConnected(false);
    CHECK_FALSE(transport.startRecording(kRate));
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.error().empty());
    CHECK(transport.copySamples().size() == 400);

    // Disconnected input does NOT prevent playback of an already-recorded take.
    REQUIRE(transport.play(0.0));
    CHECK(transport.isPlaying());
    std::vector<float> outL(100, 0.0f);
    std::vector<float> outR(100, 0.0f);
    transport.processPlayback(outL.data(), outR.data(), outL.size(), kRate);
    CHECK(outL[0] == Approx(input[0]).margin(1e-6f));

    // 3. Device restart mid-playback pauses cleanly and does NOT auto-resume.
    transport.onDeviceAboutToStart(kRate, true);
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.positionSeconds() == Approx(100.0 / kRate));

    // 4. Device restart mid-recording stops cleanly and preserves samples captured before restart.
    REQUIRE(transport.startRecording(kRate));
    transport.processCapture(input.data(), 512, kRate, true);
    transport.onDeviceAboutToStart(kRate, true);
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(transport.error().empty());
    CHECK(transport.copySamples().size() == 512);

    // 5. Message-thread input disconnect mid-recording stops cleanly.
    REQUIRE(transport.startRecording(kRate));
    transport.processCapture(input.data(), 256, kRate, true);
    transport.setInputConnected(false);
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.error().empty());
    CHECK(transport.copySamples().size() == 256);

    // 6. Device error mid-recording stops cleanly.
    transport.setInputConnected(true);
    REQUIRE(transport.startRecording(kRate));
    transport.processCapture(input.data(), 300, kRate, true);
    transport.onDeviceError();
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.error().empty());
    CHECK(transport.copySamples().size() == 300);

    // 7. Device stop closes transport cleanly; recording and playback fail until reopened.
    REQUIRE(transport.play(0.0));
    transport.onDeviceStopped();
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(transport.startRecording(kRate));
    CHECK_FALSE(transport.play(0.0));
    CHECK(transport.copySamples().size() == 300);

    // Clear resets everything cleanly.
    transport.clear();
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.durationSeconds() == 0.0);
    CHECK(transport.positionSeconds() == 0.0);
    CHECK(transport.sampleRate() == 0.0);
    CHECK(transport.copySamples().empty());
    CHECK(transport.error().empty());
}

TEST_CASE("TakeTransport RT callbacks perform zero heap allocations", "[take][transport][rt][alloc]")
{
    const ScopedSilentViolationHandler silent;

    constexpr double kRate = 48000.0;
    constexpr std::size_t kBlock = 128;
    const std::vector<float> input = makeSignal(kBlock, kRate);
    std::vector<float> outL(kBlock, 0.0f);
    std::vector<float> outR(kBlock, 0.0f);

    // Use a short bounded duration so hitting the limit is also exercised inside the RT guard.
    ca::TakeTransport transport(0.01); // 480 samples at 48 kHz
    REQUIRE(transport.startRecording(kRate));

    std::uint64_t captureAllocs = 0;
    bool inRt = false;
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        inRt = cc::isInRealTimeSection();

        for (int i = 0; i < 6; ++i)
            transport.processAudioBlock(input.data(), outL.data(), outR.data(), kBlock, kRate, true);

        captureAllocs = cc::getRealTimeAllocationCount();
    }

    CHECK(inRt);
    REQUIRE(captureAllocs == 0);
    CHECK_FALSE(transport.isRecording());
    CHECK(transport.reachedLimit());
    REQUIRE(transport.sampleCount() == 480);

    REQUIRE(transport.play(0.0));
    std::uint64_t playbackAllocs = 0;
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();

        for (int i = 0; i < 6; ++i)
            transport.processAudioBlock(input.data(), outL.data(), outR.data(), kBlock, kRate, true);

        playbackAllocs = cc::getRealTimeAllocationCount();
    }
    REQUIRE(playbackAllocs == 0);
    CHECK_FALSE(transport.isPlaying());

    // RT error transitions (disconnect, rate mismatch, device error) also allocate zero bytes.
    REQUIRE(transport.startRecording(kRate));
    std::uint64_t errorAllocs = 0;
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        transport.processCapture(nullptr, kBlock, kRate, false);
        transport.onDeviceError();
        errorAllocs = cc::getRealTimeAllocationCount();
    }
    REQUIRE(errorAllocs == 0);
    CHECK_FALSE(transport.error().empty());
}

TEST_CASE("TakeTransport stop handoff and playback transitions are race-free under concurrent RT thread",
          "[take][transport][concurrency]")
{
    constexpr double kRate = 48000.0;
    constexpr std::size_t kBlock = 128;

    ca::TakeTransport transport(2.0);
    std::atomic<bool> running { true };
    std::atomic<std::uint64_t> rtBlocks { 0 };

    std::thread rtThread([&] {
        std::array<float, kBlock> in {};
        std::array<float, kBlock> outL {};
        std::array<float, kBlock> outR {};
        std::uint32_t counter = 1;
        while (running.load(std::memory_order_acquire)) {
            const float v = static_cast<float>(counter & 0xFFu) * 0.002f + 0.001f;
            in.fill(v);
            outL.fill(0.0f);
            outR.fill(0.0f);
            transport.processAudioBlock(in.data(), outL.data(), outR.data(), kBlock, kRate, true);
            ++counter;
            rtBlocks.fetch_add(1, std::memory_order_release);
        }
    });

    struct JoinOnExit {
        std::atomic<bool>& flag;
        std::thread& worker;
        ~JoinOnExit()
        {
            flag.store(false, std::memory_order_release);
            worker.join();
        }
    } join{running, rtThread};
    const auto waitBlocks = [&](std::uint64_t count) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        const auto target = rtBlocks.load(std::memory_order_acquire) + count;
        while (rtBlocks.load(std::memory_order_acquire) < target) {
            if (std::chrono::steady_clock::now() >= until)
                return false;
            std::this_thread::yield();
        }
        return true;
    };
    for (int cycle = 0; cycle < 40; ++cycle) {
        REQUIRE(transport.startRecording(kRate));

        REQUIRE(waitBlocks(10));

        transport.stopRecording();
        CHECK_FALSE(transport.isRecording());
        CHECK_FALSE(transport.isPlaying());

        const std::vector<float> captured = transport.copySamples();
        REQUIRE_FALSE(captured.empty());
        // Every captured sample must be a valid finite non-zero sample written by the RT thread.
        REQUIRE(std::ranges::all_of(captured, [](float s) { return std::isfinite(s) && s >= 0.0005f; }));

        if (transport.play(0.0)) {
            REQUIRE(waitBlocks(4));
            transport.seek(0.0);
            transport.pause();
            CHECK_FALSE(transport.isPlaying());
        }

        if (cycle % 5 == 0) {
            transport.clear();
            CHECK(transport.copySamples().empty());
        }
    }

}

TEST_CASE("TakeTransport captures bit-identical Tap A audio through DualPathRouter TapACapture hook",
          "[take][transport][router][tapA]")
{
    const ScopedSilentViolationHandler silent;

    constexpr double kRate = 48000.0;
    constexpr std::size_t kBlock = 512; // spans two 256-sample router chunks per block
    constexpr std::size_t kTotal = kBlock * 4;
    const std::vector<float> rawInput = makeSignal(kTotal, kRate);

    cc::DualPathRouter router;
    router.prepare(kRate, static_cast<std::uint32_t>(kBlock));
    router.setInputTrimDb(3.5f);
    router.setDcFilterEnabled(true);
    router.setMonitorPassthroughEnabled(true);

    ca::TakeTransport transport;
    transport.onDeviceAboutToStart(kRate, true);
    REQUIRE(transport.startRecording(kRate));

    struct CaptureCtx {
        ca::TakeTransport* transport;
        double sampleRate;
        bool inputConnected;
    };

    std::vector<float> monL(kBlock, 0.0f);
    std::vector<float> monR(kBlock, 0.0f);

    std::uint64_t allocs = 0;
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();

        for (std::size_t offset = 0; offset < kTotal; offset += kBlock) {
            cc::AudioBlockMetadata meta {};
            meta.sampleRate = kRate;
            meta.numSamples = static_cast<std::uint32_t>(kBlock);

            CaptureCtx ctx { &transport, kRate, true };
            const cc::TapACapture capture {
                &ctx,
                [](void* p, std::span<const float> chunk) noexcept {
                    const auto* c = static_cast<const CaptureCtx*>(p);
                    c->transport->processCapture(chunk.data(), chunk.size(), c->sampleRate, c->inputConnected);
                }
            };

            router.processBlock(rawInput.data() + offset,
                                monL.data(),
                                monR.data(),
                                static_cast<std::uint32_t>(kBlock),
                                meta,
                                &capture);
            transport.processPlayback(monL.data(), monR.data(), kBlock, kRate);
        }

        allocs = cc::getRealTimeAllocationCount();
    }
    REQUIRE(allocs == 0);

    transport.stopRecording();

    std::vector<float> tapARing(kTotal, 0.0f);
    const std::size_t popped = router.popTapASamples(std::span<float>(tapARing));
    REQUIRE(popped == kTotal);

    const std::vector<float> captured = transport.copySamples();
    REQUIRE(vectorsBitIdentical(captured, tapARing));

    // Monitor passthrough on the last block stayed intact and matches Tap A bit-for-bit.
    const std::vector<float> lastTapABlock(tapARing.end() - static_cast<std::ptrdiff_t>(kBlock), tapARing.end());
    CHECK(vectorsBitIdentical(monL, lastTapABlock));
    CHECK(vectorsBitIdentical(monR, lastTapABlock));
}
