// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// Deterministic unit tests for choralim::app::TakeTransport:
//   * bounded mono Dry DI capture (48 kHz and non-48 kHz) and exact stop handoff,
//   * explicit-only playback, pause, seek, end-of-take stop, and additive monitor mixing,
//   * device-rate playback, independent audition layers and strict capture rate guards,
//   * bounded 300-second capture limit auto-stop exposing captured audio,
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
#include <string>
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
    CHECK(transport.maxDurationSeconds() == Approx(300.0));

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

TEST_CASE("TakeTransport follows the output clock while enforcing one sample rate per capture",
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

    // A changed device clock affects playback only, including output-only devices.
    transport.onDeviceAboutToStart(kWrongRate, false);
    REQUIRE(transport.play());
    CHECK(transport.error().empty());
    std::vector<float> outL(256), outR(256);
    transport.processPlayback(outL.data(), outR.data(), outL.size(), kWrongRate);
    CHECK(vectorsBitIdentical(outL, outR));
    CHECK(transport.positionSeconds() == Approx(256.0 / kWrongRate));
    for (std::size_t i = 16; i < outL.size(); ++i)
        REQUIRE(outL[i] == Approx(synthDrySample(i, kWrongRate)).margin(2e-5f));

    // Device restart pauses at a fractional source frame. Resume without snapping.
    transport.onDeviceAboutToStart(kCaptureRate, true);
    REQUIRE_FALSE(transport.isPlaying());
    CHECK(transport.error().empty());
    REQUIRE(transport.play(transport.positionSeconds()));
    transport.processPlayback(nullptr, nullptr, 17, kCaptureRate);
    CHECK(transport.positionSeconds() == Approx(256.0 / kWrongRate + 17.0 / kCaptureRate).margin(1e-13));
    transport.setDeviceSampleRate(kWrongRate);
    CHECK(transport.isPlaying());
    transport.processPlayback(nullptr, nullptr, 13, kWrongRate);
    CHECK(transport.positionSeconds() == Approx(269.0 / kWrongRate + 17.0 / kCaptureRate).margin(1e-13));
    REQUIRE(vectorsBitIdentical(transport.copySamples(), input));
    transport.setDeviceSampleRate(kCaptureRate);

    // Invalid callback clocks still fail closed, leaving the live monitor alone.
    outL.assign(256, 0.2f);
    transport.processPlayback(outL.data(), nullptr, outL.size(), std::numeric_limits<double>::quiet_NaN());
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(transport.error().empty());
    CHECK(std::all_of(outL.begin(), outL.end(), [](float s) { return s == 0.2f; }));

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

TEST_CASE("TakeTransport stops cleanly at the 300-second bounded limit and exposes captured audio",
          "[take][transport][limit]")
{
    constexpr double kRate = 48000.0;
    constexpr std::size_t kExpectedMaxSamples = 300 * 48000; // 14,400,000 samples

    ca::TakeTransport transport;
    REQUIRE(transport.maxDurationSeconds() == Approx(300.0));
    REQUIRE(transport.startRecording(kRate));

    // Feed 4096-sample blocks until straddling and exceeding the 300 s limit.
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
    CHECK(transport.durationSeconds() == Approx(300.0));
    CHECK(transport.positionSeconds() == Approx(0.0));

    const std::vector<float> captured = transport.copySamples();
    REQUIRE(captured.size() == kExpectedMaxSamples);
    CHECK(captured.front() == Approx(0.0005f));
    CHECK(captured.back() == Approx(0.777f));

    // Exposed take can be played immediately from near the end.
    REQUIRE(transport.play(299.999));
    CHECK(transport.isPlaying());
    std::vector<float> outL(128, 0.0f);
    std::vector<float> outR(128, 0.0f);
    transport.processPlayback(outL.data(), outR.data(), outL.size(), kRate);
    CHECK_FALSE(transport.isPlaying()); // reached 300.0 s end inside the 128-sample block
    CHECK(outL[47] == Approx(0.777f));  // 0.001 s = 48 samples -> index 47 is final sample
    CHECK(outL[48] == 0.0f);            // tail untouched

    // A five-minute take must end on the final device frame, even when
    // the ratio is fractional and the device uses small callbacks.
    REQUIRE(transport.play());
    constexpr std::size_t outputFrames = 300 * 44100;
    for (std::size_t i = 0; i < outputFrames; i += 64)
        transport.processPlayback(nullptr, nullptr, std::min<std::size_t>(64, outputFrames - i), 44100);
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.positionSeconds() == 300.0);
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

namespace {
struct Segment {
    std::size_t sourceStart = 0;
    std::size_t length = 0;
};
} // namespace

TEST_CASE("TakeTransport renders a non-destructive timeline and restores the original capture bit-identically",
          "[take][transport][timeline]")
{
    constexpr double kRate = 48000.0;
    const std::size_t total = 4800;
    const std::vector<float> input = makeSignal(total, kRate);
    ca::TakeTransport transport(0.15); // 7200-sample cap

    CHECK_FALSE(transport.setTimeline(std::vector<Segment>{{0, 10}}, 0)); // no take
    REQUIRE(transport.startRecording(kRate));
    transport.processCapture(input.data(), input.size(), kRate, true);
    CHECK_FALSE(transport.setTimeline(std::vector<Segment>{{0, 10}}, 0)); // still recording
    transport.stopRecording();
    REQUIRE(transport.sourceSampleCount() == total);
    REQUIRE(transport.capacitySamples() == 7200);

    // Invalid timelines change nothing.
    for (const auto& bad : {std::vector<Segment>{}, std::vector<Segment>{{0, 0}},
                            std::vector<Segment>{{4000, 1000}}, std::vector<Segment>{{4800, 1}},
                            std::vector<Segment>{{0, 4800}, {0, 2401}}}) {
        CHECK_FALSE(transport.setTimeline(bad, 0));
        CHECK_FALSE(transport.timelineEdited());
        CHECK(vectorsBitIdentical(transport.copySamples(), input));
    }

    // Contiguous clips (splits only) are the original capture and keep playback running.
    REQUIRE(transport.play(0.0));
    REQUIRE(transport.setTimeline(std::vector<Segment>{{0, 1000}, {1000, 3800}}, 0));
    CHECK(transport.isPlaying());
    CHECK_FALSE(transport.timelineEdited());

    // Delete [1000, 2000): playback pauses, playhead moves to the requested sample.
    REQUIRE(transport.setTimeline(std::vector<Segment>{{0, 1000}, {2000, 2800}}, 1500));
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.timelineEdited());
    CHECK(transport.sampleCount() == 3800);
    CHECK(transport.sourceSampleCount() == total);
    CHECK(transport.positionSample() == 1500);
    CHECK(transport.durationSeconds() == Approx(3800.0 / kRate));
    const auto edited = transport.copySamples();
    REQUIRE(edited.size() == 3800);
    const std::size_t fade = 144; // kJoinFadeSeconds at 48 kHz
    CHECK(std::equal(input.begin(), input.begin() + 1000, edited.begin()));
    CHECK(std::equal(input.begin() + 2000 + fade, input.end(), edited.begin() + 1000 + fade));
    // The join crossfades from the audio that followed the outgoing clip to the incoming clip.
    CHECK(edited[1000] == Approx(input[1000] * (1.0f - 0.5f / fade) + input[2000] * (0.5f / fade)).margin(1e-6));
    for (std::size_t k = 0; k < fade; ++k)
        CHECK(std::fabs(edited[1000 + k]) <= 0.81f);

    // Playback reads the rendered timeline without allocating.
    REQUIRE(transport.play(0.0));
    std::vector<float> played(4096, 0.0f);
    {
        const ScopedSilentViolationHandler silent;
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        transport.processPlayback(played.data(), nullptr, played.size(), kRate);
        CHECK(cc::getRealTimeAllocationCount() == 0);
    }
    CHECK(std::equal(edited.begin(), edited.end(), played.begin()));
    CHECK(std::all_of(played.begin() + 3800, played.end(), [](float s) { return s == 0.0f; }));
    CHECK_FALSE(transport.isPlaying());

    // Paste-style growth up to the cap is allowed; beyond it is refused without change.
    REQUIRE(transport.setTimeline(std::vector<Segment>{{0, 4800}, {0, 2400}}, 99999));
    CHECK(transport.sampleCount() == 7200);
    CHECK(transport.positionSample() == 7200);
    CHECK_FALSE(transport.setTimeline(std::vector<Segment>{{0, 4800}, {0, 2401}}, 0));
    CHECK(transport.sampleCount() == 7200);

    // A trimmed take fades in and out from silence at its new edges.
    REQUIRE(transport.setTimeline(std::vector<Segment>{{1000, 2000}}, 0));
    const auto trimmed = transport.copySamples();
    REQUIRE(trimmed.size() == 2000);
    CHECK(trimmed.front() == Approx(input[1000] * (0.5f / fade)).margin(1e-6));
    CHECK(trimmed.back() == Approx(input[2999] * (0.5f / fade)).margin(1e-6));
    CHECK(std::equal(input.begin() + 1000 + fade, input.begin() + 3000 - fade, trimmed.begin() + fade));

    // Returning to the original timeline restores the capture bit for bit.
    REQUIRE(transport.setTimeline(std::vector<Segment>{{0, 2000}, {2000, 2800}}, 10));
    CHECK_FALSE(transport.timelineEdited());
    CHECK(vectorsBitIdentical(transport.copySamples(), input));
    CHECK(transport.positionSample() == 10);
    CHECK(transport.peakEnvelope(16).size() == 16);

    transport.clear();
    CHECK_FALSE(transport.timelineEdited());
    CHECK(transport.sourceSampleCount() == 0);
    CHECK(transport.peakEnvelope(16).empty());
}

TEST_CASE("TakeTransport timeline swaps are race-free while the RT thread keeps calling playback",
          "[take][transport][timeline][concurrency]")
{
    constexpr double kRate = 48000.0;
    const std::size_t total = 9600;
    const std::vector<float> input = makeSignal(total, kRate);
    ca::TakeTransport transport(1.0);
    REQUIRE(transport.startRecording(kRate));
    transport.processCapture(input.data(), input.size(), kRate, true);
    transport.stopRecording();

    std::atomic<bool> running{true};
    std::thread rt([&] {
        std::vector<float> out(64);
        while (running.load(std::memory_order_acquire)) {
            transport.processPlayback(out.data(), nullptr, out.size(), kRate);
            for (float s : out)
                if (!(std::fabs(s) <= 1.0f))
                    std::abort();
            std::fill(out.begin(), out.end(), 0.0f);
        }
    });
    for (int i = 0; i < 200; ++i) {
        const std::size_t cut = 100 + static_cast<std::size_t>(i) * 40;
        if (i % 3 == 0)
            REQUIRE(transport.setTimeline(std::vector<Segment>{{0, total}}, 0));
        else
            REQUIRE(transport.setTimeline(std::vector<Segment>{{cut, total - cut}, {0, cut}}, 0));
        (void) transport.play(0.0);
        std::this_thread::yield();
        (void) transport.copySamples();
    }
    running.store(false, std::memory_order_release);
    rt.join();
    transport.clear();
    CHECK(transport.sampleCount() == 0);
}

namespace {

struct ClickBurst {
    std::size_t onset = 0;
    std::size_t end = 0; // exclusive
    float peak = 0.0f;
    double rms = 0.0;
    int zeroCrossings = 0;
};

/// Finds contiguous non-silent bursts in a pure metronome signal (separated by >= `minGap` zeros).
std::vector<ClickBurst> findClickBursts(const std::vector<float>& signal,
                                        std::size_t minGap = 64,
                                        float threshold = 1e-6f)
{
    std::vector<ClickBurst> bursts;
    std::size_t i = 0;
    const std::size_t n = signal.size();
    while (i < n) {
        if (std::fabs(signal[i]) <= threshold) {
            ++i;
            continue;
        }
        const std::size_t onset = i;
        std::size_t lastActive = i;
        std::size_t silentRun = 0;
        ++i;
        while (i < n) {
            if (std::fabs(signal[i]) > threshold) {
                lastActive = i;
                silentRun = 0;
            } else {
                ++silentRun;
                if (silentRun >= minGap)
                    break;
            }
            ++i;
        }
        const std::size_t end = lastActive + 1;
        float peak = 0.0f;
        double sumSq = 0.0;
        int zc = 0;
        for (std::size_t k = onset; k < end; ++k) {
            const float s = signal[k];
            peak = std::max(peak, std::fabs(s));
            sumSq += static_cast<double>(s) * static_cast<double>(s);
            if (k > onset && ((signal[k - 1] <= 0.0f && s > 0.0f) || (signal[k - 1] >= 0.0f && s < 0.0f)))
                ++zc;
        }
        const double rms = std::sqrt(sumSq / static_cast<double>(std::max<std::size_t>(1, end - onset)));
        bursts.push_back({ onset, end, peak, rms, zc });
    }
    return bursts;
}

} // namespace

TEST_CASE("TakeTransport metronome defaults, range clamping, and optional offset",
          "[take][transport][metronome][config]")
{
    ca::TakeTransport transport;

    CHECK_FALSE(transport.metronomeEnabled());
    CHECK(transport.bpm() == 120);
    CHECK(transport.beatsPerBar() == 4);
    CHECK(transport.metronomeOffsetSeconds() == 0.0);

    // Lower bounds clamp to 30 BPM and 2 beats/bar.
    transport.setMetronome(true, 10, 0);
    CHECK(transport.metronomeEnabled());
    CHECK(transport.bpm() == 30);
    CHECK(transport.beatsPerBar() == 2);

    // Upper bounds clamp to 300 BPM and 12 beats/bar.
    transport.setMetronome(true, 999, 99);
    CHECK(transport.metronomeEnabled());
    CHECK(transport.bpm() == 300);
    CHECK(transport.beatsPerBar() == 12);

    // Exact valid extremes and typical values round-trip cleanly.
    transport.setMetronome(false, 30, 2);
    CHECK_FALSE(transport.metronomeEnabled());
    CHECK(transport.bpm() == 30);
    CHECK(transport.beatsPerBar() == 2);

    transport.setMetronome(true, 137, 7);
    CHECK(transport.metronomeEnabled());
    CHECK(transport.bpm() == 137);
    CHECK(transport.beatsPerBar() == 7);

    // Optional offset: finite values accepted and clamped; non-finite ignored.
    transport.setMetronomeOffsetSeconds(0.125);
    CHECK(transport.metronomeOffsetSeconds() == Approx(0.125));
    transport.setMetronomeOffsetSeconds(-0.25);
    CHECK(transport.metronomeOffsetSeconds() == Approx(-0.25));
    transport.setMetronomeOffsetSeconds(std::numeric_limits<double>::quiet_NaN());
    transport.setMetronomeOffsetSeconds(std::numeric_limits<double>::infinity());
    CHECK(transport.metronomeOffsetSeconds() == Approx(-0.25));
    transport.setMetronomeOffsetSeconds(1e9);
    CHECK(transport.metronomeOffsetSeconds() == Approx(ca::TakeTransport::kMaxMetronomeOffsetSeconds));
    transport.setMetronomeOffsetSeconds(-1e9);
    CHECK(transport.metronomeOffsetSeconds() == Approx(-ca::TakeTransport::kMaxMetronomeOffsetSeconds));
    transport.setMetronomeOffsetSeconds(0.0);

    // Clearing a take preserves the user's metronome settings and stays silent while idle.
    transport.clear();
    CHECK(transport.metronomeEnabled());
    CHECK(transport.bpm() == 137);
    CHECK(transport.beatsPerBar() == 7);

    std::vector<float> outL(512, 0.25f);
    std::vector<float> outR(512, -0.25f);
    transport.processPlayback(outL.data(), outR.data(), outL.size(), 48000.0);
    for (std::size_t i = 0; i < outL.size(); ++i) {
        CHECK(outL[i] == 0.25f);
        CHECK(outR[i] == -0.25f);
    }
}

TEST_CASE("TakeTransport metronome clicks accurately during recording and playback with beat 1 accent",
          "[take][transport][metronome][timing]")
{
    constexpr double kRate = 48000.0;
    constexpr int kBpm = 120;         // exact 24000 samples / beat
    constexpr int kBeatsPerBar = 4;
    constexpr std::size_t kTotal = 120000; // 2.5 s -> 5 beats at 0, 24000, 48000, 72000, 96000
    constexpr std::array<std::size_t, 5> kBlockPattern { 64, 128, 256, 513, 575 };

    const std::vector<float> dryInput = makeSignal(kTotal, kRate);
    std::vector<float> recOutL(kTotal, 0.0f);
    std::vector<float> recOutR(kTotal, 0.0f);

    ca::TakeTransport transport;
    transport.setMetronome(true, kBpm, kBeatsPerBar);
    REQUIRE(transport.startRecording(kRate));

    std::size_t offset = 0;
    std::size_t blockIdx = 0;
    while (offset < kTotal) {
        const std::size_t n = std::min(kBlockPattern[blockIdx % kBlockPattern.size()], kTotal - offset);
        transport.processAudioBlock(dryInput.data() + offset,
                                    recOutL.data() + offset,
                                    recOutR.data() + offset,
                                    n,
                                    kRate,
                                    true);
        offset += n;
        ++blockIdx;
    }
    transport.stopRecording();

    // Dry capture must be bit-identical to input (never contains click).
    REQUIRE(vectorsBitIdentical(transport.copySamples(), dryInput));
    // L and R receive the exact same mono click.
    REQUIRE(vectorsBitIdentical(recOutL, recOutR));

    const auto recBursts = findClickBursts(recOutL);
    REQUIRE(recBursts.size() == 5);
    for (std::size_t b = 0; b < 5; ++b) {
        CHECK(recBursts[b].onset == b * 24000);
        // Tasteful, safe non-clipping level.
        CHECK(recBursts[b].peak > 0.05f);
        CHECK(recBursts[b].peak <= 0.30f);
    }

    // Beat 1 (index 0 and index 4) is accented: louder peak, higher RMS, higher pitch than beats 2..4.
    CHECK(recBursts[0].peak == Approx(recBursts[4].peak).margin(1e-5f));
    CHECK(recBursts[1].peak == Approx(recBursts[2].peak).margin(1e-5f));
    CHECK(recBursts[1].peak == Approx(recBursts[3].peak).margin(1e-5f));
    CHECK(recBursts[0].peak > recBursts[1].peak * 1.4f);
    CHECK(recBursts[0].rms > recBursts[1].rms * 1.3f);
    const double accentRate =
        static_cast<double>(recBursts[0].zeroCrossings) / static_cast<double>(recBursts[0].end - recBursts[0].onset);
    const double regularRate =
        static_cast<double>(recBursts[1].zeroCrossings) / static_cast<double>(recBursts[1].end - recBursts[1].onset);
    CHECK(accentRate > regularRate * 1.3);

    // Playback produces the exact same clicks additively over the dry take.
    REQUIRE(transport.play(0.0));
    std::vector<float> playOutL(kTotal, 0.0f);
    std::vector<float> playOutR(kTotal, 0.0f);
    offset = 0;
    blockIdx = 0;
    while (offset < kTotal) {
        const std::size_t n = std::min(kBlockPattern[(blockIdx + 2) % kBlockPattern.size()], kTotal - offset);
        transport.processPlayback(playOutL.data() + offset, playOutR.data() + offset, n, kRate);
        offset += n;
        ++blockIdx;
    }
    CHECK_FALSE(transport.isPlaying());
    REQUIRE(vectorsBitIdentical(playOutL, playOutR));

    for (std::size_t i = 0; i < kTotal; ++i) {
        CHECK(playOutL[i] == Approx(dryInput[i] + recOutL[i]).margin(1e-6f));
    }
}

TEST_CASE("TakeTransport metronome keeps zero cumulative drift at fractional BPM and arbitrary time signatures",
          "[take][transport][metronome][drift]")
{
    constexpr double kRate = 44100.0;
    constexpr int kBpm = 137; // 19313.8686... samples/beat (non-integer)
    constexpr int kBeatsPerBar = 3;
    constexpr std::size_t kTotal = 441000; // 10.0 s -> 23 beats (k = 0..22)

    const std::vector<float> silence(kTotal, 0.0f);
    std::vector<float> outL(kTotal, 0.0f);
    std::vector<float> outR(kTotal, 0.0f);

    ca::TakeTransport transport;
    transport.setMetronome(true, kBpm, kBeatsPerBar);
    REQUIRE(transport.startRecording(kRate));

    for (std::size_t offset = 0; offset < kTotal; offset += 257) {
        const std::size_t n = std::min<std::size_t>(257, kTotal - offset);
        transport.processAudioBlock(silence.data() + offset, outL.data() + offset, outR.data() + offset, n, kRate, true);
    }
    transport.stopRecording();

    const auto bursts = findClickBursts(outL);
    const double samplesPerBeat = (60.0 * kRate) / static_cast<double>(kBpm);
    REQUIRE(bursts.size() == 23);
    for (std::size_t k = 0; k < bursts.size(); ++k) {
        const auto expectedOnset = static_cast<std::size_t>(std::llround(static_cast<double>(k) * samplesPerBeat));
        CHECK(bursts[k].onset == expectedOnset);
        if (k % kBeatsPerBar == 0)
            CHECK(bursts[k].peak > bursts[1].peak * 1.4f);
        else
            CHECK(bursts[k].peak == Approx(bursts[1].peak).margin(1e-5f));
    }

    // Single large block spanning multiple beats at 300 BPM (5 beats in 1 second).
    transport.setMetronome(true, 300, 5);
    REQUIRE(transport.play(0.0));
    std::vector<float> bigL(44100, 0.0f);
    std::vector<float> bigR(44100, 0.0f);
    transport.processPlayback(bigL.data(), bigR.data(), bigL.size(), kRate);
    const auto bigBursts = findClickBursts(bigL);
    REQUIRE(bigBursts.size() == 5);
    for (std::size_t k = 0; k < 5; ++k)
        CHECK(bigBursts[k].onset == static_cast<std::size_t>(std::llround(static_cast<double>(k) * (44100.0 * 60.0 / 300.0))));

    // Optional positive and negative grid offsets preserve bar accents accurately.
    transport.setMetronome(true, 120, 4);
    transport.setMetronomeOffsetSeconds(0.1); // beat 1 at 4410, beat 2 at 26460
    REQUIRE(transport.play(0.0));
    std::fill(bigL.begin(), bigL.end(), 0.0f);
    transport.processPlayback(bigL.data(), nullptr, bigL.size(), kRate);
    const auto posOffsetBursts = findClickBursts(bigL);
    REQUIRE(posOffsetBursts.size() == 2);
    CHECK(posOffsetBursts[0].onset == 4410);
    CHECK(posOffsetBursts[1].onset == 4410 + 22050);
    CHECK(posOffsetBursts[0].peak > posOffsetBursts[1].peak * 1.4f);

    // Negative offset (e.g. 0.1 s trimmed off front): beat 1 was at -0.1 s, so first audible click
    // at +0.4 s is beat 2 (unaccented), and beat 1 of bar 2 lands at +1.9 s (accented).
    transport.setMetronomeOffsetSeconds(-0.1);
    REQUIRE(transport.play(0.0));
    std::vector<float> negL(96000, 0.0f);
    transport.processPlayback(negL.data(), nullptr, negL.size(), kRate);
    const auto negOffsetBursts = findClickBursts(negL);
    REQUIRE(negOffsetBursts.size() == 4);
    CHECK(negOffsetBursts[0].onset == 17640);  // 0.4 s -> beat 2
    CHECK(negOffsetBursts[1].onset == 39690);  // 0.9 s -> beat 3
    CHECK(negOffsetBursts[2].onset == 61740);  // 1.4 s -> beat 4
    CHECK(negOffsetBursts[3].onset == 83790);  // 1.9 s -> bar 2 beat 1 (accented)
    CHECK(negOffsetBursts[3].peak > negOffsetBursts[0].peak * 1.4f);
}

TEST_CASE("TakeTransport metronome survives seek, pause, restart, live toggle, and stops cleanly at boundaries",
          "[take][transport][metronome][boundaries][pause]")
{
    constexpr double kRate = 48000.0;
    constexpr std::size_t kTakeSamples = 72040; // 1.50083 s -> beats at 0, 24000, 48000, 72000 (40 samples left)
    const std::vector<float> silence(kTakeSamples, 0.0f);

    ca::TakeTransport transport(1.5008333333333334); // cap matches kTakeSamples (72040)
    transport.onDeviceAboutToStart(kRate, true);
    transport.setMetronome(true, 120, 4);

    // 1. Capture hitting the bounded limit mid-block stops metronome cleanly at cap sample.
    REQUIRE(transport.startRecording(kRate));
    constexpr std::size_t kBlock = 256;
    std::vector<float> capTailL;
    std::vector<float> capTailR;
    std::size_t fed = 0;
    while (fed < kTakeSamples) {
        std::vector<float> outL(kBlock, 0.5f);
        std::vector<float> outR(kBlock, -0.5f);
        const std::size_t chunkStart = fed;
        std::vector<float> in(kBlock, 0.0f);
        transport.processAudioBlock(in.data(), outL.data(), outR.data(), kBlock, kRate, true);
        if (chunkStart + kBlock > kTakeSamples) {
            capTailL = outL;
            capTailR = outR;
        }
        fed += kBlock;
    }
    CHECK_FALSE(transport.isRecording());
    CHECK(transport.reachedLimit());
    REQUIRE(transport.sampleCount() == kTakeSamples);
    REQUIRE_FALSE(capTailL.empty());
    const std::size_t capOffsetInBlock = kTakeSamples % kBlock; // 104
    // Beat 4 at sample 72000 falls at index 64 inside the final 256-sample block, leaving 40 active samples [64, 104).
    CHECK(std::fabs(capTailL[capOffsetInBlock - 1] - 0.5f) > 1e-4f);
    for (std::size_t i = capOffsetInBlock; i < kBlock; ++i) {
        CHECK(capTailL[i] == 0.5f);
        CHECK(capTailR[i] == -0.5f);
    }
    // Next block after capture limit is strictly silent.
    {
        std::vector<float> postL(kBlock, 0.25f);
        std::vector<float> postR(kBlock, -0.25f);
        transport.processPlayback(postL.data(), postR.data(), kBlock, kRate);
        for (std::size_t i = 0; i < kBlock; ++i) {
            CHECK(postL[i] == 0.25f);
            CHECK(postR[i] == -0.25f);
        }
    }

    // 2. Pause mid-click is strictly silent while paused and resumes cleanly without leaking old tail.
    REQUIRE(transport.play(0.0));
    std::vector<float> bufL(128, 0.0f);
    std::vector<float> bufR(128, 0.0f);
    transport.processPlayback(bufL.data(), bufR.data(), 128, kRate); // beat 1 ringing
    CHECK(std::any_of(bufL.begin(), bufL.end(), [](float s) { return std::fabs(s) > 0.05f; }));

    transport.pause();
    CHECK_FALSE(transport.isPlaying());
    std::fill(bufL.begin(), bufL.end(), 0.2f);
    std::fill(bufR.begin(), bufR.end(), -0.2f);
    transport.processPlayback(bufL.data(), bufR.data(), 128, kRate);
    for (std::size_t i = 0; i < 128; ++i) {
        CHECK(bufL[i] == 0.2f);
        CHECK(bufR[i] == -0.2f);
    }

    // Resume from paused position (sample 128): old beat-1 tail must NOT leak; beat 2 fires at 24000.
    REQUIRE(transport.play(transport.positionSeconds()));
    std::vector<float> resumeL(25000, 0.0f);
    transport.processPlayback(resumeL.data(), nullptr, resumeL.size(), kRate);
    CHECK(resumeL[0] == 0.0f);
    CHECK(resumeL[100] == 0.0f);
    const auto resumeBursts = findClickBursts(resumeL);
    REQUIRE(resumeBursts.size() == 1);
    CHECK(resumeBursts[0].onset == 24000 - 128);

    // 3. Seek mid-playback silences any ringing click and triggers exact beat when seeking onto a beat.
    REQUIRE(transport.play(0.0));
    std::fill(bufL.begin(), bufL.end(), 0.0f);
    transport.processPlayback(bufL.data(), nullptr, 128, kRate); // beat 1 ringing
    transport.seek(0.25); // sample 12000 (mid-beat): must be silent, no stale tail
    std::fill(bufL.begin(), bufL.end(), 0.0f);
    transport.processPlayback(bufL.data(), nullptr, 128, kRate);
    CHECK(std::all_of(bufL.begin(), bufL.end(), [](float s) { return s == 0.0f; }));

    // Seek directly onto beat 3 (1.0 s = sample 48000): beat 3 triggers immediately at sample 0.
    transport.seek(1.0);
    std::fill(bufL.begin(), bufL.end(), 0.0f);
    transport.processPlayback(bufL.data(), nullptr, 128, kRate);
    CHECK(bufL[0] > 0.0f);
    CHECK(std::any_of(bufL.begin(), bufL.end(), [](float s) { return std::fabs(s) > 0.05f; }));

    // 4. Device restart mid-playback pauses cleanly and survives restart when resumed.
    transport.onDeviceAboutToStart(kRate, true);
    CHECK_FALSE(transport.isPlaying());
    std::fill(bufL.begin(), bufL.end(), 0.1f);
    transport.processPlayback(bufL.data(), nullptr, 128, kRate);
    CHECK(std::all_of(bufL.begin(), bufL.end(), [](float s) { return s == 0.1f; }));

    // Restart from 0.0 after device restart -> beat 1 accent fires at sample 0.
    REQUIRE(transport.play(0.0));
    std::vector<float> restartL(1200, 0.0f);
    transport.processPlayback(restartL.data(), nullptr, restartL.size(), kRate);
    const auto restartBursts = findClickBursts(restartL);
    REQUIRE(restartBursts.size() == 1);
    CHECK(restartBursts[0].onset == 0);
    CHECK(restartBursts[0].peak > 0.18f);

    // 5. Playback stops cleanly at the end of the take (tail untouched, subsequent blocks silent).
    transport.seek(71936.0 / kRate); // 104 samples remain; beat 4 at 72000 -> index 64, active [64, 104)
    std::vector<float> endL(256, 0.3f);
    std::vector<float> endR(256, -0.3f);
    transport.processPlayback(endL.data(), endR.data(), 256, kRate);
    CHECK_FALSE(transport.isPlaying());
    CHECK(std::fabs(endL[64] - 0.3f) > 0.0f);
    CHECK(std::fabs(endL[103] - 0.3f) > 1e-4f);
    for (std::size_t i = 104; i < 256; ++i) {
        CHECK(endL[i] == 0.3f);
        CHECK(endR[i] == -0.3f);
    }

    // 6. Toggling metronome off mid-click silences immediately; toggling back on resumes on grid.
    REQUIRE(transport.play(0.0));
    std::fill(bufL.begin(), bufL.end(), 0.0f);
    transport.processPlayback(bufL.data(), nullptr, 128, kRate);
    CHECK(std::any_of(bufL.begin(), bufL.end(), [](float s) { return std::fabs(s) > 0.05f; }));
    transport.setMetronome(false, 120, 4);
    std::fill(bufL.begin(), bufL.end(), 0.0f);
    transport.processPlayback(bufL.data(), nullptr, 128, kRate);
    CHECK(std::all_of(bufL.begin(), bufL.end(), [](float s) { return s == 0.0f; }));
    transport.setMetronome(true, 120, 4);
    std::vector<float> toggledOnL(24000, 0.0f);
    transport.processPlayback(toggledOnL.data(), nullptr, toggledOnL.size(), kRate);
    const auto toggledBursts = findClickBursts(toggledOnL);
    REQUIRE(toggledBursts.size() == 1);
    CHECK(toggledBursts[0].onset == 24000 - 256);
}

TEST_CASE("TakeTransport metronome handles mono/aliased/null outputs, all sample rates, and invalid device clocks",
          "[take][transport][metronome][mono][rate]")
{
    for (const double rate : { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 }) {
        DYNAMIC_SECTION("sample rate " << rate)
        {
            const std::size_t oneBeat = static_cast<std::size_t>(std::llround(rate * 0.5)); // 120 BPM
            const std::size_t total = oneBeat * 2 + 256;
            const std::vector<float> silence(total, 0.0f);

            ca::TakeTransport transport;
            transport.onDeviceAboutToStart(rate, true);
            transport.setMetronome(true, 120, 4);
            REQUIRE(transport.startRecording(rate));
            transport.processCapture(silence.data(), silence.size(), rate, true);
            transport.stopRecording();

            // Stereo L/R reference.
            REQUIRE(transport.play(0.0));
            std::vector<float> stereoL(total, 0.0f);
            std::vector<float> stereoR(total, 0.0f);
            transport.processPlayback(stereoL.data(), stereoR.data(), total, rate);
            REQUIRE(vectorsBitIdentical(stereoL, stereoR));

            const auto bursts = findClickBursts(stereoL);
            REQUIRE(bursts.size() == 3);
            CHECK(bursts[0].onset == 0);
            CHECK(bursts[1].onset == oneBeat);
            CHECK(bursts[2].onset == oneBeat * 2);
            CHECK(bursts[0].peak > bursts[1].peak * 1.4f);
            CHECK(bursts[0].peak <= 0.30f);

            // Aliased mono pointer (outL == outR) must NOT double-sum the click.
            REQUIRE(transport.play(0.0));
            std::vector<float> aliased(total, 0.0f);
            transport.processPlayback(aliased.data(), aliased.data(), total, rate);
            REQUIRE(vectorsBitIdentical(aliased, stereoL));

            // Left-only and right-only mono outputs.
            REQUIRE(transport.play(0.0));
            std::vector<float> leftOnly(total, 0.0f);
            transport.processPlayback(leftOnly.data(), nullptr, total, rate);
            REQUIRE(vectorsBitIdentical(leftOnly, stereoL));

            REQUIRE(transport.play(0.0));
            std::vector<float> rightOnly(total, 0.0f);
            transport.processPlayback(nullptr, rightOnly.data(), total, rate);
            REQUIRE(vectorsBitIdentical(rightOnly, stereoL));

            // Both null is safe and still finishes playback cleanly.
            REQUIRE(transport.play(0.0));
            transport.processPlayback(nullptr, nullptr, total, rate);
            CHECK_FALSE(transport.isPlaying());

            // An invalid output clock never emits clicks.
            REQUIRE(transport.play(0.0));
            std::vector<float> badL(512, 0.25f);
            std::vector<float> badR(512, -0.25f);
            transport.processPlayback(badL.data(), badR.data(), badL.size(), 0.0);
            CHECK_FALSE(transport.isPlaying());
            for (std::size_t i = 0; i < badL.size(); ++i) {
                CHECK(badL[i] == 0.25f);
                CHECK(badR[i] == -0.25f);
            }
        }
    }
}

TEST_CASE("TakeTransport metronome is independent of monitor mute and never enters dry capture or Tap A",
          "[take][transport][metronome][dry][router]")
{
    constexpr double kRate = 48000.0;
    constexpr std::size_t kBlock = 512;
    constexpr std::size_t kTotal = kBlock * 60; // 30720 samples (> 0.64 s -> beat 1 at 0, beat 2 at 24000)
    const std::vector<float> rawInput = makeSignal(kTotal, kRate);

    for (const bool monitorUnmuted : { false, true }) {
        DYNAMIC_SECTION("monitor passthrough " << (monitorUnmuted ? "unmuted" : "muted"))
        {
            cc::DualPathRouter router;
            router.prepare(kRate, static_cast<std::uint32_t>(kBlock));
            router.setInputTrimDb(2.0f);
            router.setDcFilterEnabled(true);
            router.setMonitorPassthroughEnabled(monitorUnmuted);

            ca::TakeTransport transport;
            transport.onDeviceAboutToStart(kRate, true);
            transport.setMetronome(true, 120, 4);
            REQUIRE(transport.startRecording(kRate));

            struct CaptureCtx {
                ca::TakeTransport* transport;
                double sampleRate;
                bool inputConnected;
            };

            std::vector<float> outL(kTotal, 0.0f);
            std::vector<float> outR(kTotal, 0.0f);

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
                                    outL.data() + offset,
                                    outR.data() + offset,
                                    static_cast<std::uint32_t>(kBlock),
                                    meta,
                                    &capture);
                transport.processPlayback(outL.data() + offset, outR.data() + offset, kBlock, kRate);
            }

            transport.stopRecording();

            // Tap A ring buffer and TakeTransport dry capture must be bit-identical (zero click!).
            std::vector<float> tapA(kTotal, 0.0f);
            REQUIRE(router.popTapASamples(std::span<float>(tapA)) == kTotal);
            const std::vector<float> captured = transport.copySamples();
            REQUIRE(vectorsBitIdentical(captured, tapA));

            // L/R outputs match each other and contain clicks regardless of monitor mute state.
            REQUIRE(vectorsBitIdentical(outL, outR));
            std::vector<float> clickOnly(kTotal, 0.0f);
            for (std::size_t i = 0; i < kTotal; ++i)
                clickOnly[i] = monitorUnmuted ? (outL[i] - tapA[i]) : outL[i];

            const auto bursts = findClickBursts(clickOnly);
            REQUIRE(bursts.size() == 2);
            CHECK(bursts[0].onset == 0);
            CHECK(bursts[1].onset == 24000);
            CHECK(bursts[0].peak > bursts[1].peak * 1.4f);
        }
    }
}

TEST_CASE("TakeTransport metronome RT callbacks perform zero heap allocations",
          "[take][transport][metronome][rt][alloc]")
{
    const ScopedSilentViolationHandler silent;

    constexpr double kRate = 48000.0;
    constexpr std::size_t kBlock = 512;
    const std::vector<float> input = makeSignal(kBlock, kRate);
    std::vector<float> outL(kBlock, 0.0f);
    std::vector<float> outR(kBlock, 0.0f);

    // 0.6 s capture cap (28800 samples) -> crosses beats at 0 and 24000 and hits cap mid-block.
    ca::TakeTransport transport(0.6);
    transport.setMetronome(true, 120, 4);
    REQUIRE(transport.startRecording(kRate));

    std::uint64_t recordAllocs = 0;
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        for (int i = 0; i < 60; ++i) {
            if (i == 10)
                transport.setMetronome(true, 150, 3);
            if (i == 20)
                transport.setMetronomeOffsetSeconds(0.05);
            if (i == 30) {
                transport.setMetronome(true, 120, 4);
                transport.setMetronomeOffsetSeconds(0.0);
            }
            std::fill(outL.begin(), outL.end(), 0.0f);
            std::fill(outR.begin(), outR.end(), 0.0f);
            transport.processAudioBlock(input.data(), outL.data(), outR.data(), kBlock, kRate, true);
        }
        recordAllocs = cc::getRealTimeAllocationCount();
    }
    REQUIRE(recordAllocs == 0);
    CHECK_FALSE(transport.isRecording());
    CHECK(transport.reachedLimit());

    REQUIRE(transport.play(0.0));
    std::uint64_t playbackAllocs = 0;
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        for (int i = 0; i < 65; ++i) {
            if (i == 15)
                transport.seek(0.49);
            std::fill(outL.begin(), outL.end(), 0.0f);
            std::fill(outR.begin(), outR.end(), 0.0f);
            transport.processPlayback(outL.data(), outR.data(), kBlock, kRate);
        }
        playbackAllocs = cc::getRealTimeAllocationCount();
    }
    REQUIRE(playbackAllocs == 0);
    CHECK_FALSE(transport.isPlaying());
}

TEST_CASE("TakeTransport::loadTake installs exact mono audio without input or matching device and never auto-plays",
          "[take][transport][load]")
{
    constexpr double kTakeRate = 44100.0;
    constexpr double kOtherRate = 48000.0;
    const std::size_t total = 22050; // 0.5 s at 44.1 kHz
    const std::vector<float> saved = makeSignal(total, kTakeRate);

    // 1. Missing/closed device and disconnected input still allow loading a saved take.
    ca::TakeTransport transport(1.0); // 44100-sample cap at 44.1 kHz
    transport.onDeviceStopped();
    REQUIRE(transport.loadTake(saved, kTakeRate));
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(transport.reachedLimit());
    CHECK_FALSE(transport.timelineEdited());
    CHECK(transport.error().empty());
    CHECK(transport.sampleRate() == Approx(kTakeRate));
    CHECK(transport.sampleCount() == total);
    CHECK(transport.sourceSampleCount() == total);
    CHECK(transport.capacitySamples() == 44100);
    CHECK(transport.durationSeconds() == Approx(0.5));
    CHECK(transport.positionSeconds() == Approx(0.0));
    CHECK(transport.positionSample() == 0);
    REQUIRE(vectorsBitIdentical(transport.copySamples(), saved));
    CHECK(transport.peakEnvelope(32).size() == 32);

    // No playback until play() is called.
    {
        std::vector<float> outL(256, 0.25f);
        std::vector<float> outR(256, -0.25f);
        transport.processPlayback(outL.data(), outR.data(), outL.size(), kTakeRate);
        for (std::size_t i = 0; i < outL.size(); ++i) {
            CHECK(outL[i] == 0.25f);
            CHECK(outR[i] == -0.25f);
        }
    }

    // Opening any output clock permits playback while preserving the loaded take rate.
    CHECK_FALSE(transport.play(0.0));
    CHECK(transport.sampleRate() == Approx(kTakeRate));
    transport.onDeviceAboutToStart(kOtherRate, false);
    REQUIRE(transport.play(0.0));
    CHECK(transport.sampleRate() == Approx(kTakeRate));
    REQUIRE(vectorsBitIdentical(transport.copySamples(), saved));

    // Once output opens at matching rate (even with input disconnected), play() and metronome work with 0 RT allocs.
    transport.onDeviceAboutToStart(kTakeRate, false);
    transport.setMetronome(true, 120, 4);
    REQUIRE(transport.play(0.0));
    CHECK(transport.isPlaying());
    std::vector<float> outL(512, 0.0f);
    std::vector<float> outR(512, 0.0f);
    {
        const ScopedSilentViolationHandler silent;
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        transport.processPlayback(outL.data(), outR.data(), outL.size(), kTakeRate);
        CHECK(cc::getRealTimeAllocationCount() == 0);
    }
    // Audio + beat 1 metronome click rendered into stereo output.
    CHECK(vectorsBitIdentical(outL, outR));
    CHECK(std::fabs(outL[16] - saved[16]) > 0.01f); // click present over dry signal
    transport.pause();

    // Disable metronome and verify bit-identical playback of the loaded audio.
    transport.setMetronome(false, 120, 4);
    REQUIRE(transport.play(0.0));
    std::vector<float> pureL(256, 0.0f);
    transport.processPlayback(pureL.data(), nullptr, pureL.size(), kTakeRate);
    CHECK(std::equal(saved.begin(), saved.begin() + 256, pureL.begin()));
    transport.pause();

    // 2. Loading while device is mismatched from the start preserves the take rate directly.
    transport.clear();
    transport.onDeviceAboutToStart(kOtherRate, false);
    REQUIRE(transport.loadTake(saved, kTakeRate));
    CHECK(transport.sampleRate() == Approx(kTakeRate));
    REQUIRE(transport.play(0.0));
    CHECK(transport.sampleRate() == Approx(kTakeRate));
}

TEST_CASE("TakeTransport::loadTake enforces empty-only precondition, validation, capacity and future edits",
          "[take][transport][load][timeline]")
{
    constexpr double kRate = 48000.0;
    const std::size_t total = 4800; // 0.1 s
    const std::vector<float> saved = makeSignal(total, kRate);
    ca::TakeTransport transport(0.15); // 7200-sample cap

    // Reject invalid inputs while idle without leaving partial state.
    CHECK_FALSE(transport.loadTake({}, kRate));
    CHECK_FALSE(transport.error().empty());
    CHECK_FALSE(transport.loadTake(saved, 0.0));
    CHECK_FALSE(transport.loadTake(saved, -kRate));
    CHECK_FALSE(transport.loadTake(saved, std::numeric_limits<double>::quiet_NaN()));
    CHECK_FALSE(transport.loadTake(saved, std::numeric_limits<double>::infinity()));
    CHECK_FALSE(transport.loadTake(saved, 1.0e9));
    CHECK_FALSE(transport.loadTake(std::vector<float>(7201, 0.1f), kRate)); // exceeds cap
    {
        auto withNan = saved;
        withNan[100] = std::numeric_limits<float>::quiet_NaN();
        CHECK_FALSE(transport.loadTake(withNan, kRate));
        auto withInf = saved;
        withInf[100] = std::numeric_limits<float>::infinity();
        CHECK_FALSE(transport.loadTake(withInf, kRate));
    }
    CHECK(transport.sampleCount() == 0);
    CHECK(transport.sampleRate() == 0.0);
    CHECK(transport.copySamples().empty());

    // Valid load succeeds; subsequent loads while stopped, playing, or recording are rejected without clobbering.
    REQUIRE(transport.loadTake(saved, kRate));
    const std::vector<float> other(1024, 0.5f);
    CHECK_FALSE(transport.loadTake(other, kRate));
    CHECK(vectorsBitIdentical(transport.copySamples(), saved));

    REQUIRE(transport.play(0.0));
    CHECK_FALSE(transport.loadTake(other, kRate));
    CHECK(transport.isPlaying());
    CHECK(vectorsBitIdentical(transport.copySamples(), saved));
    transport.pause();

    // Future timeline edits and pastes up to capacity work, and identity restores exact loaded samples.
    REQUIRE(transport.capacitySamples() == 7200);
    REQUIRE(transport.setTimeline(std::vector<Segment>{{0, total}, {0, 2400}}, 1200));
    CHECK(transport.timelineEdited());
    CHECK(transport.sampleCount() == 7200);
    CHECK(transport.sourceSampleCount() == total);
    CHECK(transport.positionSample() == 1200);
    CHECK_FALSE(transport.setTimeline(std::vector<Segment>{{0, total}, {0, 2401}}, 0));
    CHECK(transport.sampleCount() == 7200);
    REQUIRE(transport.setTimeline(std::vector<Segment>{{0, total}}, 0));
    CHECK_FALSE(transport.timelineEdited());
    CHECK(vectorsBitIdentical(transport.copySamples(), saved));

    // Reject loadTake during active recording without interrupting capture.
    transport.clear();
    transport.onDeviceAboutToStart(kRate, true);
    REQUIRE(transport.startRecording(kRate));
    transport.processCapture(saved.data(), 512, kRate, true);
    CHECK_FALSE(transport.loadTake(other, kRate));
    CHECK(transport.isRecording());
    transport.stopRecording();
    CHECK(transport.sampleCount() == 512);
    CHECK_FALSE(transport.loadTake(other, kRate)); // still non-empty after stopRecording

    // Clear returns to empty so loadTake succeeds again.
    transport.clear();
    REQUIRE(transport.loadTake(other, kRate));
    CHECK(vectorsBitIdentical(transport.copySamples(), other));
}

TEST_CASE("TakeTransport::loadTake and timeline swaps are race-free under a concurrent RT thread",
          "[take][transport][load][concurrency]")
{
    constexpr double kRate = 48000.0;
    const std::size_t total = 4800;
    const std::vector<float> saved = makeSignal(total, kRate);
    ca::TakeTransport transport(0.2); // 9600-sample cap
    transport.onDeviceAboutToStart(kRate, false);

    std::atomic<bool> running{true};
    std::thread rt([&] {
        std::vector<float> outL(64, 0.0f);
        std::vector<float> outR(64, 0.0f);
        while (running.load(std::memory_order_acquire)) {
            std::fill(outL.begin(), outL.end(), 0.0f);
            std::fill(outR.begin(), outR.end(), 0.0f);
            transport.processPlayback(outL.data(), outR.data(), outL.size(), kRate);
            for (float s : outL)
                if (!std::isfinite(s) || std::fabs(s) > 1.5f)
                    std::abort();
        }
    });

    for (int i = 0; i < 60; ++i) {
        REQUIRE(transport.loadTake(saved, kRate));
        REQUIRE(transport.setPlaybackLoop(0.01, 0.09));
        REQUIRE(transport.play(0.0));
        transport.setPlaybackMix(0.5f, 0.5f, i % 2 ? 1.25 : 0.75);
        REQUIRE(transport.setTabPlayback({saved, saved}));
        REQUIRE(transport.setPracticePlayback({saved, saved}));
        std::this_thread::yield();
        REQUIRE(transport.setTabPlayback({}));
        REQUIRE(transport.setTimeline(std::vector<Segment>{{0, total}, {0, 1200}}, 0));
        REQUIRE(transport.play(0.0));
        std::this_thread::yield();
        transport.clear();
    }

    running.store(false, std::memory_order_release);
    rt.join();
    CHECK(transport.sampleCount() == 0);
}

TEST_CASE("Stereo monitor returns align to dry DI, skip pre-roll and never print the click",
          "[take][transport][wet]")
{
    constexpr double rate = 48000;
    ca::TakeTransport transport(0.01);
    transport.setWetCaptureLimit(480);
    transport.setMetronome(true, 120, 4);
    REQUIRE(transport.startRecording(rate));
    const std::array<float, 8> dry { .125f, .25f, .375f, .5f, .625f, .75f, .875f, 1.f };
    std::array<float, 8> left { 1.f, 1.f, -.5f, 0.f, -.25f, -.125f, -.5f, -.25f };
    std::array<float, 8> right { 1.f, 1.f, .25f, 0.f, .125f, .25f, .5f, .125f };
    const std::array<std::uint8_t, 8> valid { 1, 1, 1, 1, 0, 1, 1, 1 };
    cc::resetRealTimeAllocationCount();
    {
        const cc::RTAllocGuard guard;
        transport.processCapture(dry.data(), dry.size(), rate, true, {left.data(), right.data(), 2, valid.data()});
        transport.processPlayback(left.data(), right.data(), dry.size(), rate);
    }
    CHECK(cc::getRealTimeAllocationCount() == 0);
    CHECK(left[3] != 0.f); // audible click in the device mix
    CHECK(transport.copyWetSamples()[0].empty());
    transport.stopRecording();
    CHECK(transport.hasWetPlayback());
    CHECK(transport.copySamples() == std::vector<float>(dry.begin(), dry.end()));
    const auto wet = transport.copyWetSamples();
    // A real zero is a gate, an invalid reply and the undrained two-frame tail use dry.
    CHECK(wet[0] == std::vector<float>{-.5f, 0.f, dry[2], -.125f, -.5f, -.25f, dry[6], dry[7]});
    CHECK(wet[1] == std::vector<float>{.25f, 0.f, dry[2], .25f, .5f, .125f, dry[6], dry[7]});
    transport.setMetronome(false, 120, 4);
    REQUIRE(transport.play());
    left.fill(.125f);
    right.fill(-.125f);
    {
        const cc::RTAllocGuard guard;
        transport.processPlayback(left.data(), right.data(), left.size(), rate);
    }
    CHECK(cc::getRealTimeAllocationCount() == 0);
    for (std::size_t i = 0; i < left.size(); ++i) {
        CHECK(left[i] == wet[0][i] + .125f);
        CHECK(right[i] == wet[1][i] - .125f);
    }
    REQUIRE(transport.play());
    left.fill(0.f);
    transport.processPlayback(left.data(), left.data(), left.size(), rate);
    CHECK(left[0] == -.125f);
    transport.clear();
    CHECK_FALSE(transport.hasWetPlayback());
}

TEST_CASE("Stereo edits and parked takes share the dry timeline, fades and playhead", "[take][transport][wet]")
{
    constexpr double rate = 48000;
    ca::TakeTransport transport(0.1);
    const auto dry = makeSignal(2400, rate);
    ca::TakeTransport::Stereo stereo {dry, dry};
    for (auto& s : stereo[0]) s *= -.5f;
    for (auto& s : stereo[1]) s *= .25f;
    REQUIRE_FALSE(transport.loadTake(dry, rate, {dry, {}}));
    REQUIRE(transport.loadTake(dry, rate, stereo));
    struct Segment { std::size_t sourceStart, length; };
    REQUIRE(transport.setTimeline(std::vector<Segment>{{1200, 900}, {0, 800}, {0, 800}}, 400));
    const auto edited = transport.copySamples();
    const auto wet = transport.copyWetSamples();
    REQUIRE(edited.size() == 2500);
    REQUIRE(wet[0].size() == edited.size());
    REQUIRE(wet[1].size() == edited.size());
    for (std::size_t i = 0; i < edited.size(); ++i) {
        REQUIRE(wet[0][i] == -.5f * edited[i]);
        REQUIRE(wet[1][i] == .25f * edited[i]);
    }
    ca::TakeTransport::StoredTake parked;
    REQUIRE(transport.exchangeStoppedTake(parked));
    CHECK_FALSE(transport.hasWetPlayback());
    CHECK(parked.renderedWet() == wet);
    CHECK(parked.bytes() >= 3 * (dry.size() + edited.size()) * sizeof(float));
    REQUIRE(transport.loadTake(dry, rate));
    REQUIRE(transport.exchangeStoppedTake(parked));
    REQUIRE(transport.hasWetPlayback());
    CHECK(transport.positionSample() == 400);
    REQUIRE(transport.play(transport.positionSeconds()));
    float l = 0, r = 0;
    transport.processPlayback(&l, &r, 1, rate);
    CHECK(l == wet[0][400]);
    CHECK(r == wet[1][400]);
    REQUIRE(transport.setTimeline(std::vector<Segment>{{0, dry.size()}}, 0));
    CHECK(transport.copyWetSamples() == stereo);
    CHECK(transport.copySamples() == dry);
    REQUIRE(transport.exchangeStoppedTake(parked));
    CHECK_FALSE(transport.hasWetPlayback());
    CHECK(transport.copyWetSamples()[0].empty());
}

TEST_CASE("Unavailable and over-budget monitor returns preserve the entire dry take", "[take][transport][wet]")
{
    ca::TakeTransport transport(0.01);
    transport.setWetCaptureLimit(4);
    const std::array<float, 4> dry { .25f, .5f, .25f, .5f };
    const std::array<std::uint8_t, 4> valid {1, 1, 1, 1};
    REQUIRE(transport.startRecording(48000));
    transport.processCapture(dry.data(), dry.size(), 48000);
    transport.stopRecording();
    CHECK_FALSE(transport.hasWetPlayback());
    REQUIRE(transport.startRecording(48000));
    for (int block = 0; block < 2; ++block)
        transport.processCapture(dry.data(), dry.size(), 48000, true, {dry.data(), dry.data(), 1, valid.data()});
    transport.stopRecording();
    CHECK_FALSE(transport.hasWetPlayback());
    CHECK(transport.copySamples().size() == 8);
    CHECK(transport.copyWetSamples()[0].empty());
}

TEST_CASE("Explicit stop collects delayed stereo without extending dry capture", "[take][transport][wet]")
{
    ca::TakeTransport transport(1.0);
    transport.setWetCaptureLimit(48000);
    REQUIRE(transport.startRecording(48000));
    std::array<float, 64> dry{}, left{}, right{};
    std::array<std::uint8_t, 64> valid{};
    left.fill(-.25f);
    right.fill(.125f);
    valid.fill(1);
    const auto callback = [&] {
        transport.processCapture(dry.data(), dry.size(), 48000, true,
                                 {left.data(), right.data(), 81, valid.data()});
    };
    callback();
    callback();
    std::atomic<bool> ready{false};
    std::thread audio([&] {
        ready.store(true);
        while (transport.isRecording()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            callback();
        }
    });
    while (!ready.load())
        std::this_thread::yield();
    transport.stopRecording(true);
    audio.join();
    const auto wet = transport.copyWetSamples();
    REQUIRE(wet[0].size() == transport.sampleCount());
    REQUIRE(wet[1].size() == transport.sampleCount());
    CHECK(std::all_of(wet[0].begin(), wet[0].end(), [](float s) { return s == -.25f; }));
    CHECK(std::all_of(wet[1].begin(), wet[1].end(), [](float s) { return s == .125f; }));
    CHECK(transport.copySamples() == std::vector<float>(wet[0].size(), 0.f));
}

TEST_CASE("Playback converts sample rates across uneven blocks without drift or printing the mix",
          "[take][transport][samplerate]")
{
    for (const int rate : {44100, 48000}) {
        const int output = rate == 44100 ? 48000 : 44100;
        CAPTURE(rate, output);
        const auto dry = makeSignal(rate, rate);
        ca::TakeTransport transport;
        transport.onDeviceAboutToStart(output, false);
        REQUIRE(transport.loadTake(dry, rate));
        REQUIRE(transport.play());
        std::vector<float> rendered(output + 8, 0.f);
        std::size_t n = 0;
        while (n < static_cast<std::size_t>(output)) {
            const auto count = std::min<std::size_t>(137, output - n);
            transport.processPlayback(rendered.data() + n, nullptr, count, output);
            n += count;
        }
        CHECK_FALSE(transport.isPlaying());
        CHECK(transport.positionSeconds() == 1.0);
        CHECK(transport.sampleRate() == rate);
        CHECK(transport.copySamples() == dry);
        double worst = 0.0;
        for (std::size_t i = 20; i + 20 < n; ++i)
            worst = std::max(worst, std::abs(static_cast<double>(rendered[i]) - synthDrySample(i, output)));
        CHECK(worst < 2e-5);

        // A seek during playback replaces fractional phase and stops at the
        // original take boundary without writing into the monitor tail.
        REQUIRE(transport.play());
        transport.processPlayback(nullptr, nullptr, 113, output);
        transport.seek(0.99);
        std::fill(rendered.begin(), rendered.end(), -0.25f);
        transport.processPlayback(nullptr, rendered.data(), output / 100 + 8, output);
        CHECK_FALSE(transport.isPlaying());
        CHECK(rendered[0] == Approx(dry[rate * 99 / 100] - 0.25f).margin(2e-5f));
        CHECK(rendered[output / 100 - 1] != -0.25f);
        CHECK(rendered[output / 100] == -0.25f);
    }
}

TEST_CASE("Downsampling rejects content above the output Nyquist frequency", "[take][transport][samplerate]")
{
    ca::TakeTransport transport;
    std::vector<float> alternating(4800);
    for (std::size_t i = 0; i < alternating.size(); ++i)
        alternating[i] = (i & 1) ? -0.5f : 0.5f;
    REQUIRE(transport.loadTake(alternating, 96000));
    REQUIRE(transport.play());
    std::vector<float> output(2400);
    transport.processPlayback(output.data(), nullptr, output.size(), 48000);
    REQUIRE_FALSE(transport.isPlaying());
    CHECK(std::all_of(output.begin() + 20, output.end() - 20, [](float s) { return std::abs(s) < 1e-4f; }));
}

TEST_CASE("Playback mixes independent stereo layers and discards stale renders on edits and take swaps",
          "[take][transport][playback][wet]")
{
    using Stereo = ca::TakeTransport::Stereo;
    constexpr auto frames = 4410;
    const std::vector<float> dry(frames, 0.125f);
    const Stereo wet{std::vector<float>(frames, -0.25f), std::vector<float>(frames, 0.5f)};
    const Stereo tab{std::vector<float>(frames, 0.75f), std::vector<float>(frames, -0.5f)};
    ca::TakeTransport transport;
    REQUIRE_FALSE(transport.setTabPlayback(tab));
    REQUIRE(transport.loadTake(dry, 44100, wet));
    REQUIRE(transport.setTabPlayback(tab));
    REQUIRE_FALSE(transport.setTabPlayback({dry, {}}));
    auto invalid = tab;
    invalid[1].back() = std::numeric_limits<float>::infinity();
    REQUIRE_FALSE(transport.setPracticePlayback(invalid));
    REQUIRE_FALSE(transport.setTabPlayback(invalid));
    transport.setPlaybackMix(0.5f, 0.25f, 0.75);
    REQUIRE(transport.play());
    std::array<float, 127> left{}, right{};
    left.fill(0.125f);
    {
        const ScopedSilentViolationHandler silent;
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        transport.processPlayback(left.data(), right.data(), left.size(), 48000);
    }
    CHECK(cc::getRealTimeAllocationCount() == 0);
    CHECK(left.back() == 0.1875f);
    CHECK(right.back() == 0.125f);
    CHECK(transport.positionSeconds() == Approx(127 * 0.75 / 48000));
    REQUIRE(transport.setPracticePlayback({dry, dry}));
    CHECK(transport.copyPlaybackStereo() == wet);
    CHECK(transport.isPlaying());
    transport.setPlaybackMix(1, 0, 1);
    float mono = 0;
    transport.processPlayback(&mono, &mono, 1, 48000);
    CHECK(mono == 0.125f);
    REQUIRE(transport.setPracticePlayback({}));
    transport.setPlaybackMix(0, 1, 1);
    mono = 0;
    transport.processPlayback(nullptr, &mono, 1, 48000);
    CHECK(mono == 0.125f);
    REQUIRE(transport.setTabPlayback({}));
    mono = 0;
    transport.processPlayback(&mono, nullptr, 1, 48000);
    CHECK(mono == 0.f);
    REQUIRE(transport.setTabPlayback(tab));
    REQUIRE(transport.setPracticePlayback({dry, dry}));
    transport.setPlaybackMix(1, 1, 1);
    REQUIRE(transport.setTimeline(std::vector<Segment>{{0, 2205}}, 100));
    REQUIRE(transport.play(transport.positionSeconds()));
    left.fill(0);
    right.fill(0);
    transport.processPlayback(left.data(), right.data(), left.size(), 44100);
    CHECK(left.front() == -0.25f);
    CHECK(right.front() == 0.5f);
    CHECK(transport.copyPlaybackStereo() == transport.copyWetSamples());
    REQUIRE(transport.setTimeline(std::vector<Segment>{{0, frames}}, 0));
    REQUIRE(transport.setTabPlayback(tab));
    REQUIRE(transport.setPracticePlayback({dry, dry}));
    REQUIRE(transport.play());
    transport.processPlayback(nullptr, nullptr, 113, 48000);
    const auto seconds = transport.positionSeconds();
    ca::TakeTransport::StoredTake parked;
    REQUIRE(transport.exchangeStoppedTake(parked));
    CHECK(parked.positionSeconds() == seconds);
    REQUIRE(transport.loadTake(dry, 44100));
    CHECK(transport.copyPlaybackStereo() == Stereo{dry, dry});
    REQUIRE(transport.exchangeStoppedTake(parked));
    CHECK(transport.positionSeconds() == seconds);
    REQUIRE(transport.play(seconds));
    float l = 0, r = 0;
    transport.processPlayback(&l, &r, 1, 48000);
    CHECK(l == -0.25f);
    CHECK(r == 0.5f);
    CHECK(transport.copySamples() == dry);
    CHECK(transport.copyWetSamples() == wet);
}

TEST_CASE("Fractional loops preserve overshoot, isolate selected frames and leave no stale loop after editing",
          "[take][transport][loop]")
{
    ca::TakeTransport transport;
    std::vector<float> input(48000, 0.5f);
    std::fill(input.begin() + 100, input.begin() + 105, -0.25f);
    REQUIRE(transport.loadTake(input, 48000));
    REQUIRE(transport.setPlaybackLoop(100.0 / 48000, 105.0 / 48000));
    CHECK_FALSE(transport.setPlaybackLoop(0.4, 0.4));
    CHECK_FALSE(transport.setPlaybackLoop(-0.5, 0.5));
    CHECK_FALSE(transport.setPlaybackLoop(0, 2));
    CHECK_FALSE(transport.setPlaybackLoop(0, std::numeric_limits<double>::quiet_NaN()));
    CHECK_FALSE(transport.setPlaybackLoop(0, 0.01 / 48000));
    transport.setPlaybackMix(2, -1, 2); // clamp to 1, 0, 1.5x
    REQUIRE(transport.play());
    std::array<float, 13> out{};
    transport.processPlayback(out.data(), nullptr, out.size(), 48000);
    CHECK(std::all_of(out.begin(), out.end(), [](float s) { return s == -0.25f; }));
    CHECK(transport.positionSeconds() * 48000 == Approx(104.5));
    transport.setPlaybackMix(1, 0, 0); // clamp to 0.5x
    transport.processPlayback(nullptr, nullptr, 1, 48000);
    CHECK(transport.positionSeconds() * 48000 == Approx(100));
    transport.setPlaybackMix(1, 0, 1);
    REQUIRE(transport.setPlaybackLoop(100.0 / 48000, 101.0 / 48000));
    transport.processPlayback(nullptr, nullptr, 11, 8000);
    CHECK(transport.positionSample() == 100);
    REQUIRE(transport.setPlaybackLoop(0, 0));
    transport.processPlayback(nullptr, nullptr, 11, 48000);
    CHECK(transport.positionSample() == 111);
    REQUIRE(transport.setPlaybackLoop(0.5, 0.75));
    REQUIRE(transport.setTimeline(std::vector<Segment>{{100, 12}}, 0));
    REQUIRE(transport.play());
    transport.processPlayback(nullptr, nullptr, 20, 48000);
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.positionSample() == 12);
}

TEST_CASE("Converted playback keeps the metronome on the project grid at practice speed",
          "[take][transport][metronome][samplerate]")
{
    ca::TakeTransport transport;
    transport.onDeviceAboutToStart(48000, false);
    REQUIRE(transport.loadTake(std::vector<float>(44100), 44100));
    transport.setMetronome(true, 120, 4);
    transport.setPlaybackMix(0, 0, 0.75);
    REQUIRE(transport.play());
    std::vector<float> output(64000);
    for (std::size_t i = 0; i < output.size(); i += 97)
        transport.processPlayback(output.data() + i, nullptr, std::min<std::size_t>(97, output.size() - i), 48000);
    REQUIRE_FALSE(transport.isPlaying());
    const auto bursts = findClickBursts(output);
    REQUIRE(bursts.size() == 2);
    CHECK(bursts[0].onset == 0);
    CHECK(bursts[1].onset == 32000);
}

TEST_CASE("An interrupted recording preserves its dry prefix across a change of device clock",
          "[take][transport][device]")
{
    constexpr double rate = 44100;
    ca::TakeTransport transport(1);
    transport.onDeviceAboutToStart(rate);
    REQUIRE(transport.startRecording(rate));
    const std::vector<float> prefix{0.25f, -0.125f, 0.f, 0.5f};
    transport.processCapture(prefix.data(), prefix.size(), rate);
    transport.setDeviceSampleRate(rate);
    CHECK(transport.isRecording());

    SECTION("The device updates its stream rate without a restart")
    {
        transport.setDeviceSampleRate(48000);
        CHECK(transport.error().find("sample rate") != std::string::npos);
    }
    SECTION("The new device has no input and a different clock")
    {
        transport.onDeviceAboutToStart(48000, false);
        CHECK(transport.error().find("sample rate") != std::string::npos);
    }
    SECTION("The device disappears until another output is selected")
    {
        transport.onDeviceStopped();
        CHECK(transport.error().find("device stopped") != std::string::npos);
        CHECK_FALSE(transport.play());
        transport.onDeviceAboutToStart(48000, false);
    }
    REQUIRE_FALSE(transport.isRecording());
    transport.processCapture(prefix.data(), prefix.size(), 48000);
    CHECK(transport.copySamples() == prefix);
    CHECK(transport.sampleRate() == rate);
    CHECK(transport.positionSample() == 0);
    REQUIRE(transport.play());
    CHECK(transport.error().empty());
    transport.processPlayback(nullptr, nullptr, 2, 48000);
    const auto interrupted = transport.positionSeconds();
    CHECK(interrupted == Approx(2. / 48000));
    transport.onDeviceError();
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.error().find("device error") != std::string::npos);
    transport.processPlayback(nullptr, nullptr, 8, 48000);
    CHECK(transport.positionSeconds() == interrupted);
    transport.onDeviceAboutToStart(rate);
    REQUIRE(transport.play(interrupted));
    CHECK(transport.positionSeconds() == interrupted);
    CHECK(transport.copySamples() == prefix);
}

TEST_CASE("An empty recording cannot be edited, auditioned or exchanged mid-capture",
          "[take][transport][capture]")
{
    ca::TakeTransport transport(1);
    ca::TakeTransport::StoredTake parked;
    const std::vector<float> saved{.125f, .25f};
    REQUIRE(transport.loadTake(saved, 48000));
    REQUIRE(transport.exchangeStoppedTake(parked));
    CHECK(transport.positionSample() == 0);
    REQUIRE(transport.startRecording(48000));
    transport.processCapture(nullptr, 0, 0, false);
    transport.processPlayback(nullptr, nullptr, 0, 0);
    CHECK_FALSE(transport.exchangeStoppedTake(parked));
    CHECK_FALSE(transport.setTabPlayback({}));
    CHECK_FALSE(transport.setPracticePlayback({}));
    CHECK(transport.isRecording());
    CHECK(transport.error().empty());
    transport.stopRecording();
    transport.seek(1);
    CHECK(transport.positionSample() == 0);
    CHECK(transport.copySamples().empty());
    CHECK_FALSE(transport.setTimeline(std::vector<Segment>{{0, 1}}, 0));
    CHECK_FALSE(transport.play());
    std::vector<float> peaks{.75f};
    transport.appendRecordingPeaks(peaks);
    CHECK(peaks == std::vector<float>{.75f});
    REQUIRE(transport.exchangeStoppedTake(parked));
    CHECK(transport.copySamples() == saved);
}

TEST_CASE("An unrepresentable capture length fails before replacing or allocating audio",
          "[take][transport][validation]")
{
    CHECK(ca::TakeTransport(-1).maxDurationSeconds() == ca::TakeTransport::kDefaultMaxDurationSeconds);
    CHECK(ca::TakeTransport(std::numeric_limits<double>::quiet_NaN()).maxDurationSeconds()
          == ca::TakeTransport::kDefaultMaxDurationSeconds);
    // Less than one frame, a finite byte count beyond size_t, and overflow
    // in the duration to frame conversion all fail before any allocation.
    for (double duration : {0.25 / 48000, 1.e20, std::numeric_limits<double>::max()}) {
        CAPTURE(duration);
        ca::TakeTransport transport(duration);
        transport.onDeviceAboutToStart(48000);
        CHECK_FALSE(transport.startRecording(48000));
        CHECK(transport.error().find("buffer duration") != std::string::npos);
        CHECK_FALSE(transport.loadTake({.25f}, 48000));
        CHECK(transport.error().find("buffer duration") != std::string::npos);
        CHECK_FALSE(transport.isRecording());
        CHECK(transport.sampleCount() == 0);
        CHECK(transport.capacitySamples() == 0);
    }
}

TEST_CASE("Loop edits and end seeks resolve pending playback positions in the source clock",
          "[take][transport][loop]")
{
    ca::TakeTransport transport;
    constexpr double rate = 48000;
    const std::vector<float> samples{.5f, .125f, .25f, -.25f, -.5f, 0.f};
    REQUIRE(transport.loadTake(samples, rate));
    REQUIRE(transport.play());
    transport.seek(4 / rate);
    transport.seek(std::numeric_limits<double>::infinity());
    CHECK(transport.positionSample() == 4);
    REQUIRE(transport.setPlaybackLoop(1 / rate, 3 / rate));
    std::array<float, 3> left{};
    transport.processPlayback(left.data(), nullptr, left.size(), rate);
    CHECK(left[0] == samples[1]);
    CHECK(left[1] == samples[2]);
    CHECK(left[2] == samples[1]);
    CHECK(transport.positionSample() == 2);
    REQUIRE(transport.setPlaybackLoop(0, 0));
    transport.seek(1 / rate);
    transport.seek(transport.durationSeconds());
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.positionSample() == samples.size());
    CHECK_FALSE(transport.play(transport.durationSeconds()));
    CHECK(transport.error().find("end of the take") != std::string::npos);
    CHECK_FALSE(transport.play(std::numeric_limits<double>::quiet_NaN()));
    CHECK(transport.error().find("start position") != std::string::npos);
    REQUIRE(transport.play(0));
    CHECK(transport.error().empty());
    CHECK(transport.positionSample() == 0);
}

TEST_CASE("Unpaired recording callbacks do not replay old metronome beats at the capture limit",
          "[take][transport][metronome]")
{
    constexpr double rate = 48000;
    ca::TakeTransport transport(512 / rate);
    transport.setMetronome(true, 120, 4);
    const std::array<float, 256> dry{};
    std::array<float, 64> out{};
    REQUIRE(transport.startRecording(rate));
    transport.processCapture(dry.data(), dry.size(), rate);
    // The wrong output clock cannot advance the recording beat cursor.
    transport.processPlayback(out.data(), nullptr, out.size(), 44100);
    CHECK(transport.isRecording());
    CHECK(out == std::array<float, 64>{});
    // The original beat is now stale. Only the newest 64 frames are due.
    transport.processPlayback(out.data(), nullptr, out.size(), rate);
    CHECK(out == std::array<float, 64>{});
    transport.setMetronomeOffsetSeconds(256 / rate);
    transport.processCapture(dry.data(), dry.size(), rate);
    REQUIRE(transport.reachedLimit());
    // A short output callback arriving after auto-stop discards the tail.
    transport.processPlayback(out.data(), nullptr, out.size(), rate);
    CHECK(out == std::array<float, 64>{});
    CHECK(transport.copySamples() == std::vector<float>(512));
}

TEST_CASE("Recording peaks round fractional bin boundaries without clipping the dry take",
          "[take][transport][peaks]")
{
    // At 22.05 kHz the live display alternates 1103- and 1102-frame bins.
    // A transient on each side of the boundary must stay in the right bin.
    constexpr double rate = 22050;
    ca::TakeTransport transport(1);
    transport.onDeviceAboutToStart(rate);
    REQUIRE(transport.startRecording(rate));
    std::vector<float> input(2205);
    input[1102] = -.375f;
    input[1103] = 1.25f;
    std::vector<float> peaks;
    transport.processCapture(input.data(), 1102, rate);
    transport.appendRecordingPeaks(peaks);
    CHECK(peaks.empty());
    transport.processCapture(input.data() + 1102, 2, rate);
    transport.appendRecordingPeaks(peaks);
    CHECK(peaks == std::vector<float>{.375f});
    transport.processCapture(input.data() + 1104, input.size() - 1104, rate);
    transport.appendRecordingPeaks(peaks);
    transport.appendRecordingPeaks(peaks);
    CHECK(peaks == std::vector<float>{.375f, 1.f});
    transport.stopRecording();
    CHECK(transport.copySamples() == input);
}
