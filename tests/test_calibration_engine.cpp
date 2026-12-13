// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// Milestone 1.2 — Per-string acoustic calibration engine verification suite:
//   * Radix2Fft impulse, Parseval energy conservation, Blackman-Harris windows,
//     and strict zero-allocation forward() execution under RTAllocGuard.
//   * PitchTracker accuracy (< 2.0 cents) across 6-string standard and 7-string
//     extended-range fundamentals (A1 = 55 Hz .. E4 = 329.63 Hz) + silence.
//   * CalibrationAnalyzer noise-floor dBFS and 50/60 Hz mains hum detection.
//   * CalibrationAnalyzer stiff-string pluck analysis (f0 < 0.2 Hz, Fletcher B
//     < 15% relative error even under magnetic pickup comb-filter notches) and
//     quality gates (clipping, too_quiet, out_of_tune).
//   * GuitarProfile Fletcher B unison-fret separation (DSP_AND_ML_ARCHITECTURE
//     section 3.1), partial prediction, and JSON serialization round-trips.
//   * CalibrationSession end-to-end 6-string calibration workflow and controls.

#include <choralim/core/calibration_analyzer.hpp>
#include <choralim/core/calibration_session.hpp>
#include <choralim/core/fft.hpp>
#include <choralim/core/guitar_profile.hpp>
#include <choralim/core/pitch_tracker.hpp>
#include <choralim/core/rt_safety.hpp>
#include <choralim/core/tuning.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cc = choralim::core;
using Catch::Approx;

namespace
{

constexpr double kSampleRate = 48000.0;
constexpr double kTwoPi = 2.0 * std::numbers::pi;

// Silent (non-aborting, non-allocating) violation handler so RTAllocGuard
// counts remain observable and fail Catch2 assertions cleanly.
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
// Portable, bit-deterministic PRNG helpers (avoid STL distribution variance
// across MSVC / libc++ / libstdc++ so synthetic fixtures are 100% identical).
// ---------------------------------------------------------------------------
double nextUnitDouble(std::mt19937& rng)
{
    return (static_cast<double>(rng()) + 0.5) / 4294967296.0;
}

double nextGaussian(std::mt19937& rng)
{
    const double u1 = nextUnitDouble(rng);
    const double u2 = nextUnitDouble(rng);
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(kTwoPi * u2);
}

double dbToLinear(double db)
{
    return std::pow(10.0, db / 20.0);
}

std::vector<float> synthesizeNoiseFloor(double sampleRate,
                                        double durationSec,
                                        double noiseRms,
                                        double humHz = 0.0,
                                        double humRms = 0.0,
                                        std::uint32_t seed = 0x51A0E501u)
{
    const auto numSamples = static_cast<std::size_t>(std::llround(sampleRate * durationSec));
    std::vector<float> out(numSamples, 0.0f);
    std::mt19937 rng(seed);
    const double humPeak = std::numbers::sqrt2 * humRms;

    for (std::size_t i = 0; i < numSamples; ++i)
    {
        const double t = static_cast<double>(i) / sampleRate;
        double sample = noiseRms * nextGaussian(rng);
        if (humHz > 0.0 && humPeak > 0.0)
            sample += humPeak * std::sin(kTwoPi * humHz * t + 0.37);
        out[i] = static_cast<float>(sample);
    }
    return out;
}

// Deterministic synthetic stiff-string generator:
//   s(t) = env(t) * sum_{n=1}^{14} A_n |sin(n*pi*xp/L0)| exp(-alpha_n*t)
//                                  * sin(2*pi*n*f0*sqrt(1 + B*n^2)*t + phi_n)
// with ~3 ms exponential attack, -6 dB/oct spectral tilt (A_n = 1/n),
// realistic partial-dependent decay, peak normalization to `amplitude`, and a
// deterministic zero-mean Gaussian noise floor of RMS `noiseRms`.
std::vector<float> synthesizeStiffPluck(double sampleRate,
                                        double durationSec,
                                        double f0Hz,
                                        double fletcherB,
                                        double pickupRatioXpL0,
                                        double amplitude,
                                        double noiseRms,
                                        std::uint32_t seed = 0xC40A11Fu)
{
    constexpr int kMaxPartials = 14;
    constexpr double kAttackTauSec = 0.003;

    const auto numSamples = static_cast<std::size_t>(std::llround(sampleRate * durationSec));
    std::vector<double> body(numSamples, 0.0);

    std::mt19937 rng(seed);

    std::array<double, kMaxPartials> freq{};
    std::array<double, kMaxPartials> weight{};
    std::array<double, kMaxPartials> alpha{};
    std::array<double, kMaxPartials> phase{};

    for (int idx = 0; idx < kMaxPartials; ++idx)
    {
        const int n = idx + 1;
        const double nd = static_cast<double>(n);
        const double fn = nd * f0Hz * std::sqrt(1.0 + fletcherB * nd * nd);
        if (fn >= 0.48 * sampleRate)
        {
            weight[static_cast<std::size_t>(idx)] = 0.0;
            continue;
        }
        const double spectralTilt = 1.0 / nd; // -6.02 dB/octave
        const double pickupComb = std::abs(std::sin(nd * std::numbers::pi * pickupRatioXpL0));

        freq[static_cast<std::size_t>(idx)] = fn;
        weight[static_cast<std::size_t>(idx)] = spectralTilt * pickupComb;
        alpha[static_cast<std::size_t>(idx)] = 0.6 + 0.14 * nd + 0.015 * nd * nd;
        phase[static_cast<std::size_t>(idx)] = kTwoPi * nextUnitDouble(rng);
    }

    double peakAbs = 0.0;
    for (std::size_t i = 0; i < numSamples; ++i)
    {
        const double t = static_cast<double>(i) / sampleRate;
        const double env = 1.0 - std::exp(-t / kAttackTauSec);

        double sum = 0.0;
        for (int idx = 0; idx < kMaxPartials; ++idx)
        {
            const auto u = static_cast<std::size_t>(idx);
            if (weight[u] <= 0.0)
                continue;
            sum += weight[u] * std::exp(-alpha[u] * t) * std::sin(kTwoPi * freq[u] * t + phase[u]);
        }
        const double val = env * sum;
        body[i] = val;
        peakAbs = std::max(peakAbs, std::abs(val));
    }

    const double scale = (peakAbs > 1e-12) ? (amplitude / peakAbs) : 0.0;
    std::vector<float> out(numSamples, 0.0f);
    for (std::size_t i = 0; i < numSamples; ++i)
    {
        const double noise = (noiseRms > 0.0) ? (noiseRms * nextGaussian(rng)) : 0.0;
        out[i] = static_cast<float>(body[i] * scale + noise);
    }
    return out;
}

void applyTailFadeOut(std::vector<float>& samples, double sampleRate, double fadeSec)
{
    const auto fadeSamples = std::min<std::size_t>(
        samples.size(), static_cast<std::size_t>(std::llround(sampleRate * fadeSec)));
    if (fadeSamples == 0)
        return;

    const std::size_t start = samples.size() - fadeSamples;
    for (std::size_t i = 0; i < fadeSamples; ++i)
    {
        const double progress = static_cast<double>(i) / static_cast<double>(fadeSamples);
        const double gain = 0.5 * (1.0 + std::cos(std::numbers::pi * progress));
        samples[start + i] = static_cast<float>(static_cast<double>(samples[start + i]) * gain);
    }
}

// ---------------------------------------------------------------------------
// Templated C++20 adapters for analyzer/session structs.
// ---------------------------------------------------------------------------
template <typename NoiseRes>
double noiseFloorDbfsOf(const NoiseRes& res)
{
    if constexpr (requires { res.noiseFloorDbfs; })
        return static_cast<double>(res.noiseFloorDbfs);
    else
        return static_cast<double>(res.rmsDbfs);
}

template <typename NoiseRes>
double mainsHumDbfsOf(const NoiseRes& res)
{
    if constexpr (requires { res.mainsHumDbfs; })
        return static_cast<double>(res.mainsHumDbfs);
    else
        return static_cast<double>(res.humDbfs);
}

template <typename NoiseRes>
void checkOptionalDcOffset(const NoiseRes& res)
{
    if constexpr (requires { res.dcOffset; })
        CHECK(std::abs(static_cast<double>(res.dcOffset)) < 1e-3);
}

template <typename PluckRes>
bool isPluckAccepted(const PluckRes& res)
{
    if constexpr (requires { res.accepted; })
        return res.accepted;
    else
        return res.valid;
}

template <typename PluckRes>
double pluckFletcherB(const PluckRes& res)
{
    if constexpr (requires { res.fletcherB; })
        return static_cast<double>(res.fletcherB);
    else
        return static_cast<double>(res.fletcherB0);
}

template <typename PluckRes>
void checkOptionalPartialsCount(const PluckRes& res)
{
    if constexpr (requires { res.partials.size(); })
        CHECK(res.partials.size() >= 4);
}

template <typename Config>
void configureSessionPreset(Config& cfg, std::string_view presetId)
{
    if constexpr (requires { cfg.tuning = cc::Tuning::fromPreset(presetId); })
        cfg.tuning = cc::Tuning::fromPreset(presetId);
    else if constexpr (requires { cfg.tuningPresetId = std::string(presetId); })
        cfg.tuningPresetId = std::string(presetId);
    else if constexpr (requires { cfg.presetId = std::string(presetId); })
        cfg.presetId = std::string(presetId);

    if constexpr (requires { cfg.includeFret12Pass = false; })
        cfg.includeFret12Pass = false;
    else if constexpr (requires { cfg.enableFret12Pass = false; })
        cfg.enableFret12Pass = false;
    else if constexpr (requires { cfg.runFret12Pass = false; })
        cfg.runFret12Pass = false;
}

template <typename Snapshot>
int activeStringOf(const Snapshot& snap)
{
    if constexpr (requires { snap.activeStringNumber; })
        return static_cast<int>(snap.activeStringNumber);
    else if constexpr (requires { snap.activeStringIndex; })
        return static_cast<int>(snap.activeStringIndex);
    else if constexpr (requires { snap.currentStringIndex; })
        return static_cast<int>(snap.currentStringIndex);
    else
        return static_cast<int>(snap.activeString);
}

template <typename Session>
void feedInBlocks(Session& session, std::span<const float> audio, std::size_t blockSize = 256)
{
    std::size_t offset = 0;
    while (offset < audio.size())
    {
        const std::size_t n = std::min(blockSize, audio.size() - offset);
        const auto chunk = audio.subspan(offset, n);
        if constexpr (requires { session.processSamples(chunk, kSampleRate); })
            session.processSamples(chunk, kSampleRate);
        else if constexpr (requires { session.processSamples(chunk); })
            session.processSamples(chunk);
        else
            session.processSamples(chunk.data(), chunk.size());
        offset += n;
    }
}

} // namespace

// =============================================================================
// 1. Radix2Fft — impulse, tone bin, Parseval energy, windows & zero-alloc RT
// =============================================================================
TEST_CASE("Radix2Fft satisfies impulse, Parseval energy, windowing and zero-alloc RT gates",
          "[calibration][fft][rt]")
{
    SECTION("unit impulse and shifted impulse match analytic DFT")
    {
        constexpr std::size_t kN = 1024;
        cc::Radix2Fft fft(kN);
        CHECK(fft.size() == kN);

        // Delta[0] -> flat all-ones spectrum.
        std::vector<std::complex<double>> buf(kN, { 0.0, 0.0 });
        buf[0] = { 1.0, 0.0 };
        fft.forward(std::span<std::complex<double>>(buf));

        double maxErr = 0.0;
        for (std::size_t k = 0; k < kN; ++k)
        {
            const std::complex<double> diff = buf[k] - std::complex<double>(1.0, 0.0);
            maxErr = std::max(maxErr, std::abs(diff));
        }
        CHECK(maxErr < 1e-12);

        // Delta[m] -> linear phase ramp exp(-j * 2*pi * k * m / N).
        constexpr std::size_t kShift = 11;
        std::fill(buf.begin(), buf.end(), std::complex<double>(0.0, 0.0));
        buf[kShift] = { 1.0, 0.0 };
        fft.forward(std::span<std::complex<double>>(buf));

        double maxShiftErr = 0.0;
        for (std::size_t k = 0; k < kN; ++k)
        {
            const double angle = -kTwoPi * static_cast<double>(k * kShift) / static_cast<double>(kN);
            const std::complex<double> expected(std::cos(angle), std::sin(angle));
            maxShiftErr = std::max(maxShiftErr, std::abs(buf[k] - expected));
        }
        CHECK(maxShiftErr < 1e-11);
    }

    SECTION("pure cosine concentrates energy in exact conjugate bins")
    {
        constexpr std::size_t kN = 1024;
        constexpr std::size_t kBin = 17;
        cc::Radix2Fft fft(kN);

        std::vector<std::complex<double>> buf(kN);
        for (std::size_t n = 0; n < kN; ++n)
        {
            const double angle = kTwoPi * static_cast<double>(kBin * n) / static_cast<double>(kN);
            buf[n] = { std::cos(angle), 0.0 };
        }
        fft.forward(std::span<std::complex<double>>(buf));

        CHECK(std::abs(buf[kBin]) == Approx(static_cast<double>(kN) * 0.5).margin(1e-10));
        CHECK(std::abs(buf[kN - kBin]) == Approx(static_cast<double>(kN) * 0.5).margin(1e-10));

        double maxLeakage = 0.0;
        for (std::size_t k = 0; k < kN; ++k)
        {
            if (k == kBin || k == kN - kBin)
                continue;
            maxLeakage = std::max(maxLeakage, std::abs(buf[k]));
        }
        CHECK(maxLeakage < 1e-10);
    }

    SECTION("Parseval theorem holds to machine precision on broadband complex input")
    {
        constexpr std::size_t kN = 4096;
        cc::Radix2Fft fft(kN);

        std::mt19937 rng(0xFF704096u);
        std::vector<std::complex<double>> buf(kN);
        double timeEnergy = 0.0;
        for (std::size_t n = 0; n < kN; ++n)
        {
            const double re = nextGaussian(rng)
                + 0.5 * std::cos(kTwoPi * 23.0 * static_cast<double>(n) / static_cast<double>(kN));
            const double im = 0.25 * nextGaussian(rng);
            buf[n] = { re, im };
            timeEnergy += std::norm(buf[n]);
        }

        fft.forward(std::span<std::complex<double>>(buf));

        double freqEnergy = 0.0;
        for (const auto& c : buf)
            freqEnergy += std::norm(c);
        freqEnergy /= static_cast<double>(kN);

        CHECK(freqEnergy == Approx(timeEnergy).epsilon(1e-10));
    }

    SECTION("Blackman-Harris window and derivative window have expected shape")
    {
        constexpr std::size_t kLen = 1024;
        const auto win = cc::makeBlackmanHarrisWindow(kLen);
        const auto dwin = cc::makeBlackmanHarrisDerivativeWindow(kLen);

        REQUIRE(win.size() == kLen);
        REQUIRE(dwin.size() == kLen);

        for (std::size_t i = 0; i < kLen; ++i)
        {
            REQUIRE(std::isfinite(win[i]));
            REQUIRE(std::isfinite(dwin[i]));
            CHECK(win[i] >= -1e-9);
            CHECK(win[i] <= 1.0 + 1e-9);
        }

        CHECK(win.front() < 1e-3);
        CHECK(win.back() < 1e-3);
        CHECK(win[kLen / 2] == Approx(1.0).margin(1e-3));

        // Derivative rises on the left half, falls on the right half, crosses zero near center.
        CHECK(dwin[kLen / 4] > 0.0);
        CHECK(dwin[(3 * kLen) / 4] < 0.0);
        CHECK(std::abs(dwin[kLen / 2]) < 1e-2);
    }

    SECTION("STRICT: Radix2Fft::forward performs zero heap allocations under RTAllocGuard")
    {
        const ScopedSilentViolationHandler silent;

        constexpr std::size_t kN = 4096;
        cc::Radix2Fft fft(kN);
        std::vector<std::complex<double>> buf(kN);
        std::vector<std::complex<double>> seedBuf(kN);

        std::mt19937 rng(0xA110C001u);
        double expectedEnergy = 0.0;
        for (std::size_t n = 0; n < kN; ++n)
        {
            seedBuf[n] = { nextGaussian(rng), 0.0 };
            expectedEnergy += std::norm(seedBuf[n]);
        }

        std::uint64_t allocations = 0;
        bool inSection = false;
        double observedEnergy = 0.0;
        {
            const cc::RTAllocGuard guard;
            cc::resetRealTimeAllocationCount();
            inSection = cc::isInRealTimeSection();

            for (int iter = 0; iter < 8; ++iter)
            {
                std::copy(seedBuf.begin(), seedBuf.end(), buf.begin());
                fft.forward(std::span<std::complex<double>>(buf));
            }

            for (const auto& c : buf)
                observedEnergy += std::norm(c);
            observedEnergy /= static_cast<double>(kN);

            allocations = cc::getRealTimeAllocationCount();
        }

        INFO("heap allocations inside Radix2Fft::forward(): " << allocations);
        CHECK(inSection);
        REQUIRE(allocations == 0);
        CHECK(observedEnergy == Approx(expectedEnergy).epsilon(1e-10));
    }
}

// =============================================================================
// 2. PitchTracker — 6-string standard + 7-string B1 / Drop A1 + silence
// =============================================================================
TEST_CASE("PitchTracker tracks 6-string standard and 7-string low B1/A1 within < 2.0 cents",
          "[calibration][pitch]")
{
    struct StringFixture
    {
        const char* label;
        int midi;
        double f0Hz;
        double fletcherB;
    };

    const std::array<StringFixture, 8> fixtures = {{
        { "A1 (Drop A 7-Str)", 33,  55.00000000000000, 9.50e-5 },
        { "B1 (B Std 7-Str)",  35,  61.73541265701280, 9.00e-5 },
        { "E2 (Str 6)",        40,  82.40688922821750, 7.85e-5 },
        { "A2 (Str 5)",        45, 110.00000000000000, 9.20e-5 },
        { "D3 (Str 4)",        50, 146.83238395870380, 1.05e-4 },
        { "G3 (Str 3)",        55, 195.99771799087460, 2.68e-4 },
        { "B3 (Str 2)",        59, 246.94165062806210, 1.01e-4 },
        { "E4 (Str 1)",        64, 329.62755691286990, 3.80e-5 },
    }};

    cc::PitchTracker tracker(kSampleRate, cc::Tuning::kDefaultReferenceA4Hz);
    constexpr std::size_t kFrameSize = 4096;
    constexpr std::size_t kStartOffset = 1920; // 40 ms post-onset (past 3 ms attack)

    for (std::size_t idx = 0; idx < fixtures.size(); ++idx)
    {
        const auto& fx = fixtures[idx];
        const auto pluck = synthesizeStiffPluck(
            kSampleRate, 0.35, fx.f0Hz, fx.fletcherB, 0.14, 0.45, dbToLinear(-80.0),
            static_cast<std::uint32_t>(0x1000u + idx));

        const auto frame = std::span<const float>(pluck).subspan(kStartOffset, kFrameSize);
        const cc::PitchEstimate est = tracker.analyzeFrame(frame);

        INFO("string=" << fx.label
             << " targetHz=" << fx.f0Hz
             << " measuredHz=" << est.frequencyHz
             << " midiNote=" << est.midiNote
             << " centsOffset=" << est.centsOffset
             << " clarity=" << est.clarity
             << " rmsDb=" << est.rmsDb);

        REQUIRE(est.valid);
        const double centsError = 1200.0 * std::log2(est.frequencyHz / fx.f0Hz);
        CHECK(std::abs(centsError) < 2.0);
        CHECK(std::lround(est.midiNote) == fx.midi);
        CHECK(est.midiNote == Approx(static_cast<double>(fx.midi)).margin(0.02));
        CHECK(std::abs(est.centsOffset) < 2.0);
        CHECK(est.clarity >= cc::PitchTracker::kMinClarity);
        CHECK(est.rmsDb > -40.0f);
    }

    SECTION("detuned string reports accurate centsOffset relative to targetF0Hz")
    {
        constexpr double kTargetE2 = 82.40688922821750;
        constexpr double kDetuneCents = 18.0;
        const double detunedHz = kTargetE2 * std::pow(2.0, kDetuneCents / 1200.0);

        const auto pluck = synthesizeStiffPluck(
            kSampleRate, 0.35, detunedHz, 7.85e-5, 0.14, 0.45, dbToLinear(-80.0), 0x2001u);
        const auto frame = std::span<const float>(pluck).subspan(kStartOffset, kFrameSize);

        const cc::PitchEstimate est = tracker.analyzeFrame(frame, kTargetE2);
        REQUIRE(est.valid);
        const double centsError = 1200.0 * std::log2(est.frequencyHz / detunedHz);
        CHECK(std::abs(centsError) < 2.0);
        CHECK(est.centsOffset == Approx(kDetuneCents).margin(2.0));
    }

    SECTION("digital silence returns valid == false")
    {
        const std::vector<float> silence(kFrameSize, 0.0f);
        const cc::PitchEstimate est = tracker.analyzeFrame(std::span<const float>(silence));
        CHECK_FALSE(est.valid);
        CHECK(est.rmsDb <= -90.0f);
    }
}

// =============================================================================
// 3. CalibrationAnalyzer::analyzeNoiseFloor — -72 dBFS noise & 60/50 Hz hum
// =============================================================================
TEST_CASE("CalibrationAnalyzer::analyzeNoiseFloor measures -72 dBFS noise and 60 Hz vs 50 Hz hum",
          "[calibration][noise]")
{
    constexpr double kDurationSec = 2.0;
    const double noiseRms = dbToLinear(-72.0);
    const double humRms = dbToLinear(-60.0);

    SECTION("pure -72 dBFS deterministic white noise within +/-2.5 dB")
    {
        const auto samples = synthesizeNoiseFloor(kSampleRate, kDurationSec, noiseRms, 0.0, 0.0, 0x3001u);
        const cc::NoiseFloorAnalysis res = cc::CalibrationAnalyzer::analyzeNoiseFloor(
            std::span<const float>(samples), kSampleRate);

        INFO("measured noiseFloorDbfs=" << noiseFloorDbfsOf(res));
        CHECK(noiseFloorDbfsOf(res) == Approx(-72.0).margin(2.5));
        checkOptionalDcOffset(res);
    }

    SECTION("identifies 60 Hz mains hum injected at -60 dBFS")
    {
        const auto samples = synthesizeNoiseFloor(kSampleRate, kDurationSec, noiseRms, 60.0, humRms, 0x3002u);
        const cc::NoiseFloorAnalysis res = cc::CalibrationAnalyzer::analyzeNoiseFloor(
            std::span<const float>(samples), kSampleRate);

        INFO("measured mainsHumHz=" << res.mainsHumHz << " mainsHumDbfs=" << mainsHumDbfsOf(res));
        CHECK(static_cast<double>(res.mainsHumHz) == Approx(60.0).margin(1.5));
        CHECK(mainsHumDbfsOf(res) == Approx(-60.0).margin(6.0));
    }

    SECTION("identifies 50 Hz mains hum injected at -60 dBFS")
    {
        const auto samples = synthesizeNoiseFloor(kSampleRate, kDurationSec, noiseRms, 50.0, humRms, 0x3003u);
        const cc::NoiseFloorAnalysis res = cc::CalibrationAnalyzer::analyzeNoiseFloor(
            std::span<const float>(samples), kSampleRate);

        INFO("measured mainsHumHz=" << res.mainsHumHz << " mainsHumDbfs=" << mainsHumDbfsOf(res));
        CHECK(static_cast<double>(res.mainsHumHz) == Approx(50.0).margin(1.5));
        CHECK(mainsHumDbfsOf(res) == Approx(-60.0).margin(6.0));
    }
}

// =============================================================================
// 4. CalibrationAnalyzer::analyzePluck — f0 (< 0.2 Hz) & Fletcher B (< 15%)
// =============================================================================
TEST_CASE("CalibrationAnalyzer::analyzePluck recovers f0 and Fletcher B under pickup comb notches",
          "[calibration][analyzer][fletcher]")
{
    struct PluckCase
    {
        const char* name;
        double f0Hz;
        double fletcherB;
        double pickupRatioXpL0;
        std::uint32_t seed;
    };

    const std::array<PluckCase, 3> cases = {{
        { "Plain high E4 (open)",       329.6275569128699, 3.80e-5, 0.14, 0x4001u },
        { "Wound low E2 (open)",         82.4068892282175, 7.85e-5, 0.14, 0x4002u },
        { "Fretted G3 fret 9 (high B)", 329.6275569128699, 7.60e-4, 0.22, 0x4003u },
    }};

    constexpr double kNoiseFloorDbfs = -80.0;
    const double noiseRms = dbToLinear(kNoiseFloorDbfs);

    for (const auto& tc : cases)
    {
        const auto pluck = synthesizeStiffPluck(
            kSampleRate, 1.0, tc.f0Hz, tc.fletcherB, tc.pickupRatioXpL0, 0.50, noiseRms, tc.seed);

        const cc::PluckAnalysisResult res = cc::CalibrationAnalyzer::analyzePluck(
            std::span<const float>(pluck), kSampleRate, tc.f0Hz, kNoiseFloorDbfs);

        const double measuredB = pluckFletcherB(res);
        const double f0ErrorHz = std::abs(res.f0Hz - tc.f0Hz);
        const double relErrorB = std::abs(measuredB - tc.fletcherB) / tc.fletcherB;

        INFO("case=" << tc.name
             << " rejectionReason=\"" << res.rejectionReason << "\""
             << " f0Hz=" << res.f0Hz << " (err=" << f0ErrorHz << " Hz)"
             << " B=" << measuredB << " (target=" << tc.fletcherB << ", relErr=" << (relErrorB * 100.0) << "%)");

        REQUIRE(isPluckAccepted(res));
        CHECK(res.rejectionReason.empty());
        CHECK(f0ErrorHz < 0.2);
        CHECK(relErrorB < 0.15);
        checkOptionalPartialsCount(res);
    }
}

// =============================================================================
// 5. CalibrationAnalyzer::analyzePluck — quality gates
// =============================================================================
TEST_CASE("CalibrationAnalyzer::analyzePluck quality gates reject clipping, too-quiet, and detuned plucks",
          "[calibration][analyzer][gates]")
{
    constexpr double kTargetG3 = 195.9977179908746;

    SECTION("rejects clipped pluck (peak >= -0.5 dBFS)")
    {
        // -0.09 dBFS peak (0.99 linear > 0.9441 linear = -0.5 dBFS).
        const auto pluck = synthesizeStiffPluck(
            kSampleRate, 1.0, kTargetG3, 2.68e-4, 0.14, 0.99, dbToLinear(-80.0), 0x5001u);

        const cc::PluckAnalysisResult res = cc::CalibrationAnalyzer::analyzePluck(
            std::span<const float>(pluck), kSampleRate, kTargetG3, -80.0);

        CHECK_FALSE(isPluckAccepted(res));
        CHECK(res.rejectionReason == "clipping");
    }

    SECTION("rejects too-quiet pluck near noise floor")
    {
        constexpr double kNoiseFloorDbfs = -72.0;
        const auto pluck = synthesizeStiffPluck(
            kSampleRate, 1.0, kTargetG3, 2.68e-4, 0.14, 0.0003, dbToLinear(kNoiseFloorDbfs), 0x5002u);

        const cc::PluckAnalysisResult res = cc::CalibrationAnalyzer::analyzePluck(
            std::span<const float>(pluck), kSampleRate, kTargetG3, kNoiseFloorDbfs);

        CHECK_FALSE(isPluckAccepted(res));
        CHECK(res.rejectionReason == "too_quiet");
    }

    SECTION("rejects severely detuned pluck (+120 cents)")
    {
        const double sharpHz = kTargetG3 * std::pow(2.0, 120.0 / 1200.0);
        const auto pluck = synthesizeStiffPluck(
            kSampleRate, 1.0, sharpHz, 2.68e-4, 0.14, 0.45, dbToLinear(-80.0), 0x5003u);

        const cc::PluckAnalysisResult res = cc::CalibrationAnalyzer::analyzePluck(
            std::span<const float>(pluck), kSampleRate, kTargetG3, -80.0);

        CHECK_FALSE(isPluckAccepted(res));
        CHECK(res.rejectionReason == "out_of_tune");
    }
}

// =============================================================================
// 6. GuitarProfile::predictFletcherB — E4 unison-fret physical separation
// =============================================================================
TEST_CASE("GuitarProfile::predictFletcherB separates E4 unison frets matching DSP spec section 3.1",
          "[calibration][profile][fletcher]")
{
    CHECK(cc::midiNoteToLabel(64) == "E4");
    CHECK(cc::midiNoteToLabel(40) == "E2");
    CHECK(cc::midiNoteToLabel(35) == "B1");
    CHECK(cc::midiNoteToLabel(33) == "A1");
    CHECK(cc::midiNoteToLabel(69) == "A4");

    cc::GuitarProfile profile = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("e-standard"));
    CHECK_FALSE(profile.isFullyCalibrated());
    CHECK(profile.findString(99) == nullptr);

    // Calibrated physical baselines matching DSP_AND_ML_ARCHITECTURE.md §3.1:
    //   Str 1 (E4, 0.010" plain): B_0 = 3.80e-5 -> Fret 0: 3.80e-5 (1.0x)
    //   Str 2 (B3, 0.013" plain): B_0 = 1.01e-4 -> Fret 5: 1.80e-4 (~4.7x)
    //   Str 3 (G3, 0.017" plain): B_0 = 2.68e-4 -> Fret 9: 7.58e-4 (~19.9x)
    //   Str 4 (D3, 0.026" wound): B_0 = 9.70e-5 -> Fret 14: 4.89e-4 (~12.9x)
    struct Baseline
    {
        std::uint8_t stringIndex;
        double f0Hz;
        double b0;
    };
    const std::array<Baseline, 6> baselines = {{
        { 1, 329.6275569128699, 3.80e-5 },
        { 2, 246.9416506280621, 1.01e-4 },
        { 3, 195.9977179908746, 2.68e-4 },
        { 4, 146.8323839587038, 9.70e-5 },
        { 5, 110.0000000000000, 9.20e-5 },
        { 6,  82.4068892282175, 7.85e-5 },
    }};

    for (const auto& base : baselines)
    {
        auto* st = profile.findString(base.stringIndex);
        REQUIRE(st != nullptr);
        st->f0Hz = base.f0Hz;
        st->fletcherB0 = base.b0;
        st->fretScalingGamma = 2.0;
        st->calibrated = true;
    }
    CHECK(profile.isFullyCalibrated());

    const double bStr1Fret0 = profile.predictFletcherB(1, 0);
    const double bStr2Fret5 = profile.predictFletcherB(2, 5);
    const double bStr3Fret9 = profile.predictFletcherB(3, 9);
    const double bStr1Fret12 = profile.predictFletcherB(1, 12);

    INFO("B(1,0)=" << bStr1Fret0
         << " B(2,5)=" << bStr2Fret5 << " (" << (bStr2Fret5 / bStr1Fret0) << "x)"
         << " B(3,9)=" << bStr3Fret9 << " (" << (bStr3Fret9 / bStr1Fret0) << "x)");

    CHECK(bStr1Fret0 == Approx(3.80e-5).epsilon(1e-9));
    // Fretting at the 12th fret halves vibrating length L -> quadruples B when gamma == 2.0.
    CHECK(bStr1Fret12 == Approx(4.0 * bStr1Fret0).epsilon(1e-9));
    // Unison E4 separation targets from §3.1: > 4x for (Str 2, Fret 5) and > 15x for (Str 3, Fret 9).
    CHECK(bStr2Fret5 / bStr1Fret0 > 4.0);
    CHECK(bStr3Fret9 / bStr1Fret0 > 15.0);
    CHECK(bStr3Fret9 > bStr2Fret5);

    // Partial frequency prediction reflects Fletcher stretch at partial n = 10.
    const double f10Str1Fret0 = profile.predictPartialHz(1, 0, 10);
    const double f10Str3Fret9 = profile.predictPartialHz(3, 9, 10);

    const double expectedF10Str3 = 10.0 * 329.6275569128699 * std::sqrt(1.0 + bStr3Fret9 * 100.0);
    CHECK(f10Str3Fret9 == Approx(expectedF10Str3).epsilon(1e-3));

    const double stretchDiffCents = 1200.0 * std::log2(f10Str3Fret9 / f10Str1Fret0);
    INFO("partial-10 stretch delta (Str 3 Fret 9 vs Str 1 Open): +" << stretchDiffCents << " cents");
    CHECK(stretchDiffCents > 50.0);
}

// =============================================================================
// 7. GuitarProfile JSON serialization round-trip & invalid JSON handling
// =============================================================================
TEST_CASE("GuitarProfile JSON serialization preserves every field and rejects invalid/truncated JSON",
          "[calibration][profile][json]")
{
    SECTION("6-string profile full round-trip")
    {
        const cc::Tuning tuning442 = cc::Tuning::fromPreset("e-standard", 442.0);
        cc::GuitarProfile orig = cc::makeDefaultGuitarProfile(
            tuning442, "PRS Custom 24 (Royal Purple)", 635.0, "Bridge Humbucker");
        orig.schemaVersion = "1.0.0";
        orig.profileId = "prs-custom24-bridge-estd-20261212";
        orig.createdUtc = "2026-12-12T18:30:00Z";

        orig.instrument.type = "electric_di";
        orig.instrument.estimatedPickupRatioXpL0 = 0.142;
        orig.instrument.tuningPresetId = "e-standard";

        orig.inputEnvironment.sampleRateHz = 48000.0;
        orig.inputEnvironment.noiseFloorDbfs = -84.2f;
        orig.inputEnvironment.mainsHumHz = 60.0;
        orig.inputEnvironment.mainsHumDbfs = -76.5f;
        orig.inputEnvironment.inputTrimDb = 1.5f;

        for (std::uint8_t s = 1; s <= 6; ++s)
        {
            auto* st = orig.findString(s);
            REQUIRE(st != nullptr);
            st->f0Hz = tuning442.stringSpec(s).targetHz;
            st->constructionInferred = (s >= 4) ? "wound" : "plain";
            st->fletcherB0 = 3.5e-5 * static_cast<double>(s);
            st->logB0Std = 0.05 + 0.01 * static_cast<double>(s);
            st->fretScalingGamma = 1.96 + 0.02 * static_cast<double>(s);
            st->spectralTiltDbPerOct = -5.5 - 0.4 * static_cast<double>(s);
            st->spectralCentroidHz = 650.0 + 120.0 * static_cast<double>(7 - s);
            st->attackHfRatioDb = -11.5 + 0.8 * static_cast<double>(s);
            st->attackRiseMs = 2.6 + 0.3 * static_cast<double>(s);
            st->partialFrequenciesHz = {
                st->f0Hz,
                2.0 * st->f0Hz * std::sqrt(1.0 + 4.0 * st->fletcherB0),
                3.0 * st->f0Hz * std::sqrt(1.0 + 9.0 * st->fletcherB0),
                4.0 * st->f0Hz * std::sqrt(1.0 + 16.0 * st->fletcherB0),
            };
            st->partialAmplitudesRelDb = {
                0.0, -2.5 - 0.1 * static_cast<double>(s), -6.2, -11.4, -15.8, -19.1
            };
            st->partialDecayDbPerS = {
                3.1 + 0.2 * static_cast<double>(s), 4.5, 6.8, 9.4, 13.2
            };
            st->frettedDampingDeltaDbPerS = 2.1 + 0.25 * static_cast<double>(s);
            st->calibrated = (s != 6); // verify both true and false flags survive
        }

        const std::string json = cc::guitarProfileToJson(orig);
        REQUIRE_FALSE(json.empty());

        std::string parseError;
        const std::optional<cc::GuitarProfile> parsed = cc::guitarProfileFromJson(json, &parseError);
        INFO("parseError=\"" << parseError << "\"");
        REQUIRE(parsed.has_value());

        CHECK(parsed->schemaVersion == orig.schemaVersion);
        CHECK(parsed->profileId == orig.profileId);
        CHECK(parsed->createdUtc == orig.createdUtc);

        CHECK(parsed->instrument.name == orig.instrument.name);
        CHECK(parsed->instrument.type == orig.instrument.type);
        CHECK(parsed->instrument.stringCount == orig.instrument.stringCount);
        CHECK(parsed->instrument.scaleLengthMm == Approx(orig.instrument.scaleLengthMm).epsilon(1e-6));
        CHECK(parsed->instrument.pickupPositionLabel == orig.instrument.pickupPositionLabel);
        CHECK(parsed->instrument.estimatedPickupRatioXpL0
              == Approx(orig.instrument.estimatedPickupRatioXpL0).epsilon(1e-6));
        CHECK(parsed->instrument.referenceA4Hz == Approx(orig.instrument.referenceA4Hz).epsilon(1e-6));
        CHECK(parsed->instrument.tuningPresetId == orig.instrument.tuningPresetId);

        CHECK(parsed->inputEnvironment.sampleRateHz == Approx(orig.inputEnvironment.sampleRateHz).epsilon(1e-6));
        CHECK(parsed->inputEnvironment.noiseFloorDbfs == Approx(orig.inputEnvironment.noiseFloorDbfs).epsilon(1e-4));
        CHECK(parsed->inputEnvironment.mainsHumHz == Approx(orig.inputEnvironment.mainsHumHz).epsilon(1e-5));
        CHECK(parsed->inputEnvironment.mainsHumDbfs == Approx(orig.inputEnvironment.mainsHumDbfs).epsilon(1e-4));
        CHECK(parsed->inputEnvironment.inputTrimDb == Approx(orig.inputEnvironment.inputTrimDb).epsilon(1e-4));

        REQUIRE(parsed->strings.size() == 6);
        CHECK_FALSE(parsed->isFullyCalibrated());

        for (std::uint8_t s = 1; s <= 6; ++s)
        {
            const auto* a = orig.findString(s);
            const auto* b = parsed->findString(s);
            REQUIRE(a != nullptr);
            REQUIRE(b != nullptr);

            CHECK(b->stringIndex == a->stringIndex);
            CHECK(b->label == a->label);
            CHECK(b->midiNote == a->midiNote);
            CHECK(b->f0Hz == Approx(a->f0Hz).epsilon(1e-5));
            CHECK(b->constructionInferred == a->constructionInferred);
            CHECK(b->fletcherB0 == Approx(a->fletcherB0).epsilon(1e-5));
            CHECK(b->logB0Std == Approx(a->logB0Std).epsilon(1e-5));
            CHECK(b->fretScalingGamma == Approx(a->fretScalingGamma).epsilon(1e-5));
            CHECK(b->spectralTiltDbPerOct == Approx(a->spectralTiltDbPerOct).epsilon(1e-5));
            CHECK(b->spectralCentroidHz == Approx(a->spectralCentroidHz).epsilon(1e-5));
            CHECK(b->attackHfRatioDb == Approx(a->attackHfRatioDb).epsilon(1e-5));
            CHECK(b->attackRiseMs == Approx(a->attackRiseMs).epsilon(1e-5));
            CHECK(b->frettedDampingDeltaDbPerS == Approx(a->frettedDampingDeltaDbPerS).epsilon(1e-5));
            CHECK(b->calibrated == a->calibrated);

            REQUIRE(b->partialFrequenciesHz.size() == a->partialFrequenciesHz.size());
            for (std::size_t k = 0; k < a->partialFrequenciesHz.size(); ++k)
                CHECK(b->partialFrequenciesHz[k] == Approx(a->partialFrequenciesHz[k]).epsilon(1e-5));

            REQUIRE(b->partialAmplitudesRelDb.size() == a->partialAmplitudesRelDb.size());
            for (std::size_t k = 0; k < a->partialAmplitudesRelDb.size(); ++k)
                CHECK(b->partialAmplitudesRelDb[k] == Approx(a->partialAmplitudesRelDb[k]).epsilon(1e-5));

            REQUIRE(b->partialDecayDbPerS.size() == a->partialDecayDbPerS.size());
            for (std::size_t k = 0; k < a->partialDecayDbPerS.size(); ++k)
                CHECK(b->partialDecayDbPerS[k] == Approx(a->partialDecayDbPerS[k]).epsilon(1e-5));
        }
    }

    SECTION("7-string Drop A profile round-trips all 7 strings cleanly")
    {
        cc::GuitarProfile orig = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7"));
        REQUIRE(orig.strings.size() == 7);
        for (std::uint8_t s = 1; s <= 7; ++s)
        {
            auto* st = orig.findString(s);
            REQUIRE(st != nullptr);
            st->fletcherB0 = 4.0e-5 + 1.1e-5 * static_cast<double>(s);
            st->fretScalingGamma = 2.02;
            st->calibrated = true;
        }
        REQUIRE(orig.isFullyCalibrated());

        const std::string json = cc::guitarProfileToJson(orig);
        const auto parsed = cc::guitarProfileFromJson(json);
        REQUIRE(parsed.has_value());
        CHECK(parsed->instrument.stringCount == 7);
        REQUIRE(parsed->strings.size() == 7);
        CHECK(parsed->isFullyCalibrated());

        const auto* lowA = parsed->findString(7);
        REQUIRE(lowA != nullptr);
        CHECK(lowA->midiNote == 33);
        CHECK(lowA->f0Hz == Approx(55.0).margin(0.05));
        CHECK(lowA->fletcherB0 == Approx(orig.findString(7)->fletcherB0).epsilon(1e-5));
    }

    SECTION("invalid and truncated JSON return std::nullopt")
    {
        const cc::GuitarProfile valid = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("e-standard"));
        const std::string validJson = cc::guitarProfileToJson(valid);
        REQUIRE(validJson.size() > 32);

        std::string err;
        CHECK_FALSE(cc::guitarProfileFromJson("", &err).has_value());
        CHECK_FALSE(err.empty());

        CHECK_FALSE(cc::guitarProfileFromJson("   \n\t  ").has_value());
        CHECK_FALSE(cc::guitarProfileFromJson("{not valid json").has_value());
        CHECK_FALSE(cc::guitarProfileFromJson("[1, 2, 3]").has_value());
        CHECK_FALSE(cc::guitarProfileFromJson(validJson.substr(0, validJson.size() / 2)).has_value());
        CHECK_FALSE(cc::guitarProfileFromJson(validJson.substr(0, validJson.size() - 2)).has_value());
    }
}

// =============================================================================
// 8. CalibrationSession — end-to-end 6-string calibration workflow & controls
// =============================================================================
TEST_CASE("CalibrationSession completes an end-to-end 6-string calibration workflow",
          "[calibration][session][e2e]")
{
    cc::CalibrationSession session;
    session.setSampleRate(kSampleRate);

    cc::CalibrationConfig cfg{};
    configureSessionPreset(cfg, "e-standard");
    cfg.plucksPerString = static_cast<decltype(cfg.plucksPerString)>(2);
    session.configure(cfg);

    CHECK(session.getSnapshot().phase == cc::CalibrationPhase::Idle);

    session.startSession();
    CHECK(session.getSnapshot().phase == cc::CalibrationPhase::NoiseFloor);

    // 1. Feed 2.2 seconds of quiet -78 dBFS noise floor -> transitions to OpenPluck on String 6 (E2).
    const double noiseRms = dbToLinear(-78.0);
    const auto quietNoise = synthesizeNoiseFloor(kSampleRate, 2.2, noiseRms, 60.0, dbToLinear(-68.0), 0x8000u);
    feedInBlocks(session, std::span<const float>(quietNoise));

    const cc::CalibrationSnapshot afterNoise = session.getSnapshot();
    REQUIRE(afterNoise.phase == cc::CalibrationPhase::OpenPluck);
    CHECK(activeStringOf(afterNoise) == 6);

    // 2. Feed 2 synthetic plucks + brief silence gaps for each string 6 -> 5 -> 4 -> 3 -> 2 -> 1.
    struct TargetString
    {
        std::uint8_t stringIndex;
        const char* label;
        double f0Hz;
        double fletcherB;
    };

    const std::array<TargetString, 6> targets = {{
        { 6, "E2",  82.40688922821750, 7.85e-5 },
        { 5, "A2", 110.00000000000000, 9.20e-5 },
        { 4, "D3", 146.83238395870380, 1.05e-4 },
        { 3, "G3", 195.99771799087460, 2.68e-4 },
        { 2, "B3", 246.94165062806210, 1.01e-4 },
        { 1, "E4", 329.62755691286990, 3.80e-5 },
    }};

    const auto gap = synthesizeNoiseFloor(kSampleRate, 0.50, noiseRms, 0.0, 0.0, 0x8050u);

    std::uint32_t seed = 0x8100u;
    for (const auto& t : targets)
    {
        const auto preSnap = session.getSnapshot();
        INFO("calibrating string " << static_cast<int>(t.stringIndex) << " (" << t.label << ")");
        REQUIRE(preSnap.phase == cc::CalibrationPhase::OpenPluck);
        CHECK(activeStringOf(preSnap) == static_cast<int>(t.stringIndex));

        for (int p = 0; p < 2; ++p)
        {
            auto pluck = synthesizeStiffPluck(
                kSampleRate, 1.10, t.f0Hz, t.fletcherB, 0.14, 0.48, noiseRms, seed++);
            applyTailFadeOut(pluck, kSampleRate, 0.03);

            feedInBlocks(session, std::span<const float>(pluck));
            feedInBlocks(session, std::span<const float>(gap));

            const auto takeSnap = session.getSnapshot();
            UNSCOPED_INFO("string " << static_cast<int>(t.stringIndex) << " take " << (p + 1)
                          << ": phase=" << static_cast<int>(takeSnap.phase)
                          << " active=" << activeStringOf(takeSnap)
                          << " plucks=" << takeSnap.plucksCompletedForString
                          << " rejection=\"" << takeSnap.lastRejectionReason << "\""
                          << " status=\"" << takeSnap.statusMessage << "\""
                          << " noiseFloorDbfs=" << takeSnap.profile.inputEnvironment.noiseFloorDbfs);
        }
    }

    // 3. Verify completion and calibrated accuracy across all 6 strings.
    const cc::CalibrationSnapshot done = session.getSnapshot();
    REQUIRE(done.phase == cc::CalibrationPhase::Completed);
    REQUIRE(done.profile.isFullyCalibrated());

    for (const auto& t : targets)
    {
        const auto* st = done.profile.findString(t.stringIndex);
        REQUIRE(st != nullptr);

        const double f0ErrHz = std::abs(st->f0Hz - t.f0Hz);
        const double relErrB = std::abs(st->fletcherB0 - t.fletcherB) / t.fletcherB;

        INFO("string " << static_cast<int>(t.stringIndex) << " (" << t.label << ")"
             << " f0Hz=" << st->f0Hz << " (err=" << f0ErrHz << " Hz)"
             << " B0=" << st->fletcherB0 << " (target=" << t.fletcherB
             << ", relErr=" << (relErrB * 100.0) << "%)");

        CHECK(st->calibrated);
        CHECK(f0ErrHz < 0.25);
        CHECK(relErrB < 0.15);
    }
}

TEST_CASE("CalibrationSession control commands handle skip, string selection, retry, cancel and loadProfile",
          "[calibration][session]")
{
    cc::CalibrationSession session;
    session.setSampleRate(kSampleRate);

    cc::CalibrationConfig cfg{};
    configureSessionPreset(cfg, "e-standard");
    cfg.plucksPerString = static_cast<decltype(cfg.plucksPerString)>(2);
    session.configure(cfg);

    session.startSession();
    REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::NoiseFloor);

    session.skipNoiseFloor();
    CHECK(session.getSnapshot().phase == cc::CalibrationPhase::OpenPluck);

    session.selectString(static_cast<std::uint8_t>(3));
    CHECK(activeStringOf(session.getSnapshot()) == 3);

    session.retryActiveString();
    CHECK(activeStringOf(session.getSnapshot()) == 3);

    session.cancelSession();
    CHECK(session.getSnapshot().phase == cc::CalibrationPhase::Idle);

    cc::GuitarProfile saved = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("e-standard"));
    for (std::uint8_t s = 1; s <= 6; ++s)
    {
        auto* st = saved.findString(s);
        REQUIRE(st != nullptr);
        st->calibrated = true;
    }
    REQUIRE(saved.isFullyCalibrated());

    CHECK(session.loadProfile(saved));
    CHECK(session.getSnapshot().profile.isFullyCalibrated());
}

// =============================================================================
// 9. Exact per-string Hz targets (Tuning::setStringHz) & profile target_hz
// =============================================================================
namespace
{

struct SessionString
{
    std::uint8_t stringIndex;
    double targetHz;
    double playedHz;
    double fletcherB;
};

// One synthetic 1.10 s stiff pluck (30 ms tail fade) + 0.50 s noise gap.
void pluckIntoSession(cc::CalibrationSession& session, double f0Hz, double fletcherB, std::uint32_t seed)
{
    const double noiseRms = dbToLinear(-78.0);
    auto pluck = synthesizeStiffPluck(kSampleRate, 1.10, f0Hz, fletcherB, 0.14, 0.48, noiseRms, seed);
    applyTailFadeOut(pluck, kSampleRate, 0.03);
    const auto gap = synthesizeNoiseFloor(kSampleRate, 0.50, noiseRms, 0.0, 0.0, seed ^ 0x5A5Au);
    feedInBlocks(session, std::span<const float>(pluck));
    feedInBlocks(session, std::span<const float>(gap));
}

std::string describeSnapshot(const cc::CalibrationSnapshot& snap)
{
    return "phase=" + std::to_string(static_cast<int>(snap.phase))
        + " active=" + std::to_string(static_cast<int>(snap.activeStringNumber))
        + " plucks=" + std::to_string(snap.plucksCompletedForString)
        + " rejection=\"" + snap.lastRejectionReason + "\" status=\"" + snap.statusMessage + "\"";
}

} // namespace

TEST_CASE("Tuning::setStringHz applies exact per-string Hz overrides on 6- and 7-string tunings",
          "[calibration][tuning][custom]")
{
    cc::Tuning t = cc::Tuning::fromPreset("e-standard");
    REQUIRE_FALSE(t.isCustom());

    // +17.6 cents above E4: exact Hz is kept, label snaps to the nearest note.
    REQUIRE(t.setStringHz(1, 333.0));
    CHECK(t.hasStringHzOverride(1));
    CHECK(t.isCustom());
    CHECK(t.stringSpec(1).targetHz == Approx(333.0).epsilon(1e-12));
    CHECK(t.stringSpec(1).midiNote == 64);
    CHECK_FALSE(t.hasStringHzOverride(2));
    CHECK(t.stringSpec(2).targetHz == Approx(246.9416506280621).epsilon(1e-12));

    // Range bounds shared with the UI / native bridge: [20, 1400] Hz inclusive.
    CHECK(t.setStringHz(6, cc::Tuning::kMinStringHz));
    CHECK(t.stringSpec(6).targetHz == Approx(20.0).epsilon(1e-12));
    CHECK(t.setStringHz(2, cc::Tuning::kMaxStringHz));
    CHECK(t.stringSpec(2).targetHz == Approx(1400.0).epsilon(1e-12));
    t.setStringMidi(6, 40);
    t.setStringMidi(2, 59);

    // A4 reference changes move 12-TET strings but never exact-Hz targets.
    t.setReferenceA4Hz(442.0);
    CHECK(t.stringSpec(1).targetHz == Approx(333.0).epsilon(1e-12));
    CHECK(t.stringSpec(2).targetHz == Approx(246.9416506280621 * 442.0 / 440.0).epsilon(1e-12));

    // setStringMidi clears the override; back to the preset layout is not custom.
    t.setStringMidi(1, 64);
    CHECK_FALSE(t.hasStringHzOverride(1));
    CHECK(t.stringSpec(1).targetHz == Approx(329.6275569128699 * 442.0 / 440.0).epsilon(1e-12));
    CHECK_FALSE(t.isCustom());

    // Invalid strings / frequencies are rejected without side effects.
    CHECK_FALSE(t.setStringHz(0, 100.0));
    CHECK_FALSE(t.setStringHz(7, 100.0)); // 6-string tuning
    CHECK_FALSE(t.setStringHz(1, 0.0));
    CHECK_FALSE(t.setStringHz(1, -82.0));
    CHECK_FALSE(t.setStringHz(1, 19.99));
    CHECK_FALSE(t.setStringHz(1, 1400.01));
    CHECK_FALSE(t.setStringHz(1, std::numeric_limits<double>::quiet_NaN()));
    CHECK_FALSE(t.setStringHz(1, std::numeric_limits<double>::infinity()));
    CHECK_FALSE(t.hasStringHzOverride(1));
    CHECK_FALSE(t.isCustom());

    // 7-string: exact Hz on the low A string (54 Hz, -32 cents from A1).
    cc::Tuning t7 = cc::Tuning::fromPreset("drop-a-7");
    REQUIRE(t7.stringCount() == 7);
    REQUIRE(t7.setStringHz(7, 54.0));
    CHECK(t7.stringSpec(7).midiNote == 33);
    CHECK(t7.stringSpec(7).targetHz == Approx(54.0).epsilon(1e-12));
    CHECK(t7.isCustom());
}

TEST_CASE("PitchTracker covers the full exact-target range [20, 1400] Hz when frames are sized for it",
          "[calibration][pitch][custom]")
{
    static_assert(cc::PitchTracker::kMinFrequencyHz == cc::Tuning::kMinStringHz);
    static_assert(cc::PitchTracker::kMaxFrequencyHz == cc::Tuning::kMaxStringHz);

    // Frame sizing helper: 2048 @ 48 kHz reaches 31.3 Hz only; A1 @ 96 kHz needs 4096+.
    CHECK(cc::PitchTracker::minFrameSizeFor(82.4, 48000.0) == 2048);
    CHECK(cc::PitchTracker::minFrameSizeFor(20.0, 48000.0) == 4096);
    CHECK(cc::PitchTracker::minFrameSizeFor(55.0, 96000.0) == 4096);
    CHECK(cc::PitchTracker::minFrameSizeFor(27.5, 96000.0) == 8192);
    CHECK(cc::PitchTracker::minFrameSizeFor(20.0, 192000.0) == 16384);

    struct RangeCase
    {
        double sampleRate;
        double f0Hz;
        double fletcherB;
        std::size_t frame;
        double maxCents;
    };
    const std::array<RangeCase, 5> cases = {{
        { 48000.0,   20.0, 6.0e-5,  4096, 5.0 },  // lower bound (YIN-only, 1.7 bins)
        { 48000.0, 1400.0, 2.0e-5,  2048, 2.0 },  // upper bound
        { 96000.0,   55.0, 9.5e-5,  8192, 2.0 },  // 7-string A1 @ 96 kHz (tuner frame)
        { 96000.0,   61.7354126570128, 9.0e-5, 8192, 2.0 }, // 7-string B1 @ 96 kHz
        { 96000.0,  329.6275569128699, 3.8e-5, 4096, 2.0 },
    }};

    for (const auto& c : cases)
    {
        cc::PitchTracker tracker(c.sampleRate);
        const auto start = static_cast<std::size_t>(std::llround(0.040 * c.sampleRate));
        const double durationSec = (static_cast<double>(start + c.frame) / c.sampleRate) + 0.05;
        const auto pluck = synthesizeStiffPluck(
            c.sampleRate, durationSec, c.f0Hz, c.fletcherB, 0.14, 0.45, dbToLinear(-80.0), 0x7100u);
        const auto est = tracker.analyzeFrame(std::span<const float>(pluck).subspan(start, c.frame), c.f0Hz);

        const double centsError = 1200.0 * std::log2(est.frequencyHz / c.f0Hz);
        INFO("fs=" << c.sampleRate << " f0=" << c.f0Hz << " frame=" << c.frame
             << " measured=" << est.frequencyHz << " cents=" << centsError << " clarity=" << est.clarity);
        REQUIRE(est.valid);
        CHECK(std::abs(centsError) < c.maxCents);
        CHECK(std::abs(est.centsOffset - centsError) < 1e-6);
    }
}

TEST_CASE("GuitarProfile keeps exact targetHz distinct from measured f0Hz and validates structure",
          "[calibration][profile][json][custom]")
{
    SECTION("target_hz round-trips on a custom 7-string profile")
    {
        cc::Tuning tuning = cc::Tuning::fromPreset("b-standard-7");
        REQUIRE(tuning.setStringHz(1, 333.0));
        REQUIRE(tuning.setStringHz(7, 61.0));

        cc::GuitarProfile orig = cc::makeDefaultGuitarProfile(tuning, "Custom 7", 648.0, "Bridge");
        REQUIRE(orig.strings.size() == 7);
        REQUIRE(orig.findString(1)->targetHz == Approx(333.0).epsilon(1e-12));
        REQUIRE(orig.findString(7)->targetHz == Approx(61.0).epsilon(1e-12));
        CHECK(orig.findString(7)->midiNote == 35);
        CHECK(orig.findString(4)->targetHz == Approx(146.8323839587038).epsilon(1e-12));

        // Measured f0 differs from the requested target.
        orig.findString(1)->f0Hz = 332.1;
        orig.findString(7)->f0Hz = 61.2;

        const std::string json = cc::guitarProfileToJson(orig);
        CHECK(json.find("\"target_hz\"") != std::string::npos);
        std::string err;
        const auto parsed = cc::guitarProfileFromJson(json, &err);
        INFO("parseError=\"" << err << "\"");
        REQUIRE(parsed.has_value());
        for (std::uint8_t s = 1; s <= 7; ++s)
        {
            CHECK(parsed->findString(s)->targetHz == Approx(orig.findString(s)->targetHz).epsilon(1e-12));
            CHECK(parsed->findString(s)->f0Hz == Approx(orig.findString(s)->f0Hz).epsilon(1e-12));
        }
        CHECK(parsed->findString(1)->targetHz != Approx(parsed->findString(1)->f0Hz).margin(0.5));
    }

    SECTION("legacy profiles without target_hz default to 12-TET of midi_note at reference_a4_hz")
    {
        const cc::GuitarProfile orig = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-d", 442.0));
        std::string json = cc::guitarProfileToJson(orig);

        // Strip every "target_hz" line to emulate a pre-target_hz profile.
        std::string legacy;
        std::size_t pos = 0;
        while (pos < json.size())
        {
            const std::size_t eol = json.find('\n', pos);
            const std::size_t end = (eol == std::string::npos) ? json.size() : eol + 1;
            const std::string_view line(json.data() + pos, end - pos);
            if (line.find("\"target_hz\"") == std::string_view::npos)
                legacy.append(line);
            pos = end;
        }
        REQUIRE(legacy.find("target_hz") == std::string::npos);

        const auto parsed = cc::guitarProfileFromJson(legacy);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->strings.size() == 6);
        for (const auto& sp : parsed->strings)
        {
            CHECK(sp.targetHz == Approx(cc::Tuning::midiToHz(sp.midiNote, 442.0)).epsilon(1e-12));
        }
        CHECK(parsed->findString(6)->midiNote == 38);
    }

    SECTION("invalid string counts, indices, duplicates and non-positive Hz are rejected")
    {
        const cc::GuitarProfile base = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("e-standard"));
        std::string baseErr;
        REQUIRE(cc::validateGuitarProfile(base, &baseErr));
        REQUIRE(cc::validateGuitarProfile(cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7"))));

        struct InvalidCase
        {
            const char* name;
            void (*mutate)(cc::GuitarProfile&);
        };
        const std::array<InvalidCase, 11> invalid = {{
            { "string_count 5",        [](cc::GuitarProfile& p) { p.instrument.stringCount = 5; } },
            { "string_count 8",        [](cc::GuitarProfile& p) { p.instrument.stringCount = 8; } },
            { "missing string",        [](cc::GuitarProfile& p) { p.strings.pop_back(); } },
            { "string_index 0",        [](cc::GuitarProfile& p) { p.strings[0].stringIndex = 0; } },
            { "string_index 7 on 6",   [](cc::GuitarProfile& p) { p.strings[0].stringIndex = 7; } },
            { "duplicate index",       [](cc::GuitarProfile& p) { p.strings[1].stringIndex = p.strings[0].stringIndex; } },
            { "f0_hz 0",               [](cc::GuitarProfile& p) { p.strings[2].f0Hz = 0.0; } },
            { "f0_hz negative",        [](cc::GuitarProfile& p) { p.strings[2].f0Hz = -110.0; } },
            { "target_hz 0",           [](cc::GuitarProfile& p) { p.strings[3].targetHz = 0.0; } },
            { "fletcher_B0 negative",  [](cc::GuitarProfile& p) { p.strings[4].fletcherB0 = -1.0e-5; } },
            { "reference_a4_hz 0",     [](cc::GuitarProfile& p) { p.instrument.referenceA4Hz = 0.0; } },
        }};

        for (const auto& c : invalid)
        {
            cc::GuitarProfile p = base;
            c.mutate(p);
            std::string err;
            INFO("case=" << c.name);
            CHECK_FALSE(cc::validateGuitarProfile(p, &err));
            CHECK_FALSE(err.empty());

            std::string jsonErr;
            CHECK_FALSE(cc::guitarProfileFromJson(cc::guitarProfileToJson(p), &jsonErr).has_value());
            CHECK_FALSE(jsonErr.empty());

            cc::CalibrationSession session;
            std::string loadErr;
            CHECK_FALSE(session.loadProfile(p, &loadErr));
            CHECK_FALSE(loadErr.empty());
            const auto snap = session.getSnapshot();
            CHECK(snap.phase == cc::CalibrationPhase::Idle);
            CHECK(snap.profile.strings.size() == 6);
            CHECK(snap.profile.findString(1)->targetHz == Approx(329.6275569128699).epsilon(1e-12));
        }
    }
}

TEST_CASE("CalibrationSession::loadProfile restores exact per-string Hz targets for the live tuner",
          "[calibration][session][custom]")
{
    cc::Tuning tuning = cc::Tuning::fromPreset("drop-a-7");
    REQUIRE(tuning.setStringHz(1, 333.0));

    cc::GuitarProfile saved = cc::makeDefaultGuitarProfile(tuning);
    for (auto& sp : saved.strings)
        sp.calibrated = true;

    // Survive a JSON round trip first, as the app/plugin bridges do.
    const auto parsed = cc::guitarProfileFromJson(cc::guitarProfileToJson(saved));
    REQUIRE(parsed.has_value());

    cc::CalibrationSession session;
    session.setSampleRate(kSampleRate);
    std::string err;
    REQUIRE(session.loadProfile(*parsed, &err));
    auto snap = session.getSnapshot();
    CHECK(snap.phase == cc::CalibrationPhase::Completed);
    REQUIRE(snap.profile.strings.size() == 7);
    CHECK(snap.profile.findString(1)->targetHz == Approx(333.0).epsilon(1e-12));

    // Re-calibrating String 1: a string ringing exactly at 333.0 Hz must read
    // ~0 cents (a 12-TET E4 target would report +17.6 cents).
    session.selectString(1);
    snap = session.getSnapshot();
    REQUIRE(snap.phase == cc::CalibrationPhase::OpenPluck);
    REQUIRE(activeStringOf(snap) == 1);

    const auto pluck = synthesizeStiffPluck(kSampleRate, 0.30, 333.0, 3.8e-5, 0.14, 0.45, dbToLinear(-80.0), 0x7200u);
    feedInBlocks(session, std::span<const float>(pluck));
    snap = session.getSnapshot();
    INFO("liveTuner hz=" << snap.liveTuner.frequencyHz << " cents=" << snap.liveTuner.centsOffset);
    REQUIRE(snap.liveTuner.valid);
    CHECK(std::abs(snap.liveTuner.centsOffset) < 1.0);
}

// =============================================================================
// 10. CalibrationSession pass ordering, 7-string custom tuning & 12th-fret pass
// =============================================================================
TEST_CASE("CalibrationSession visits every remaining string after out-of-order selection",
          "[calibration][session][order]")
{
    const std::array<SessionString, 6> strings = {{
        { 1, 329.62755691286990, 329.62755691286990, 3.80e-5 },
        { 2, 246.94165062806210, 246.94165062806210, 1.01e-4 },
        { 3, 195.99771799087460, 195.99771799087460, 2.68e-4 },
        { 4, 146.83238395870380, 146.83238395870380, 1.05e-4 },
        { 5, 110.00000000000000, 110.00000000000000, 9.20e-5 },
        { 6,  82.40688922821750,  82.40688922821750, 7.85e-5 },
    }};

    cc::CalibrationSession session;
    session.setSampleRate(kSampleRate);
    cc::CalibrationConfig cfg{};
    cfg.tuning = cc::Tuning::fromPreset("e-standard");
    cfg.plucksPerString = 1;
    session.configure(cfg);
    session.startSession();
    session.skipNoiseFloor();
    REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::OpenPluck);

    int firstString = 0;
    std::vector<int> expectedOrder;
    SECTION("selecting String 1 first wraps to the lowest string instead of completing")
    {
        firstString = 1;
        expectedOrder = { 1, 6, 5, 4, 3, 2 };
    }
    SECTION("skipping lower strings revisits them after String 1")
    {
        firstString = 4;
        expectedOrder = { 4, 3, 2, 1, 6, 5 };
    }

    session.selectString(static_cast<std::uint8_t>(firstString));
    std::uint32_t seed = 0x9100u + static_cast<std::uint32_t>(firstString);
    for (std::size_t step = 0; step < expectedOrder.size(); ++step)
    {
        const auto pre = session.getSnapshot();
        INFO("step " << step << " expects String " << expectedOrder[step] << "; " << describeSnapshot(pre));
        REQUIRE(pre.phase == cc::CalibrationPhase::OpenPluck);
        REQUIRE(activeStringOf(pre) == expectedOrder[step]);
        const auto& st = strings[static_cast<std::size_t>(expectedOrder[step] - 1)];
        pluckIntoSession(session, st.playedHz, st.fletcherB, seed++);
    }

    const auto done = session.getSnapshot();
    INFO(describeSnapshot(done));
    REQUIRE(done.phase == cc::CalibrationPhase::Completed);
    REQUIRE(done.profile.isFullyCalibrated());
    for (const auto& st : strings)
    {
        const auto* sp = done.profile.findString(st.stringIndex);
        REQUIRE(sp != nullptr);
        INFO("String " << static_cast<int>(st.stringIndex) << " f0=" << sp->f0Hz << " B0=" << sp->fletcherB0);
        CHECK(std::abs(sp->f0Hz - st.playedHz) < 0.25);
        CHECK(std::abs(sp->fletcherB0 - st.fletcherB) / st.fletcherB < 0.15);
    }
}

TEST_CASE("CalibrationSession calibrates a custom-tuned 7-string including the 12th-fret pass",
          "[calibration][session][e2e][7string][custom]")
{
    cc::Tuning tuning = cc::Tuning::fromPreset("drop-a-7");
    REQUIRE(tuning.stringCount() == 7);
    tuning.setStringMidi(6, 38);           // custom MIDI: String 6 E2 -> D2
    REQUIRE(tuning.setStringHz(1, 333.0)); // custom exact Hz (non-12-TET) high string
    REQUIRE(tuning.isCustom());

    // The player leaves String 1 four cents flat of its exact target so the
    // measured f0 and requested targetHz must stay distinct.
    const double s1Played = 333.0 * std::pow(2.0, -4.0 / 1200.0);
    const std::array<SessionString, 7> strings = {{
        { 1, 333.0,              s1Played,           3.80e-5 },
        { 2, 246.94165062806210, 246.94165062806210, 1.01e-4 },
        { 3, 195.99771799087460, 195.99771799087460, 2.68e-4 },
        { 4, 146.83238395870380, 146.83238395870380, 1.05e-4 },
        { 5, 110.00000000000000, 110.00000000000000, 9.20e-5 },
        { 6,  73.41619197935188,  73.41619197935188, 8.10e-5 },
        { 7,  55.00000000000000,  55.00000000000000, 9.50e-5 },
    }};

    cc::CalibrationSession session;
    session.setSampleRate(kSampleRate);
    cc::CalibrationConfig cfg{};
    cfg.tuning = tuning;
    cfg.plucksPerString = 1;
    cfg.includeFret12Pass = true;
    session.configure(cfg);

    {
        const auto idle = session.getSnapshot();
        REQUIRE(idle.profile.strings.size() == 7);
        CHECK(idle.profile.findString(1)->targetHz == Approx(333.0).epsilon(1e-12));
        CHECK(idle.profile.findString(6)->midiNote == 38);
        CHECK(idle.profile.findString(6)->label == "D2");
        CHECK(idle.profile.findString(7)->midiNote == 33);
    }

    session.startSession();
    session.skipNoiseFloor();

    std::uint32_t seed = 0xA700u;

    // Open pass: String 7 (A1) -> String 1.
    for (int s = 7; s >= 1; --s)
    {
        const auto pre = session.getSnapshot();
        INFO("open pass expects String " << s << "; " << describeSnapshot(pre));
        REQUIRE(pre.phase == cc::CalibrationPhase::OpenPluck);
        REQUIRE(activeStringOf(pre) == s);
        const auto& st = strings[static_cast<std::size_t>(s - 1)];
        pluckIntoSession(session, st.playedHz, st.fletcherB, seed++);
    }

    // 12th-fret pass (gamma = 2: B quadruples at half length) starting at String 7,
    // then an out-of-order jump to String 2 that must wrap back to 6..3.
    auto pluckFret12 = [&](int s) {
        const auto pre = session.getSnapshot();
        INFO("fret-12 pass expects String " << s << "; " << describeSnapshot(pre));
        REQUIRE(pre.phase == cc::CalibrationPhase::Fret12Pluck);
        REQUIRE(activeStringOf(pre) == s);
        const auto& st = strings[static_cast<std::size_t>(s - 1)];
        pluckIntoSession(session, 2.0 * st.playedHz, 4.0 * st.fletcherB, seed++);
    };

    pluckFret12(7);
    session.selectString(2);
    for (int s : { 2, 1, 6, 5, 4, 3 })
        pluckFret12(s);

    const auto done = session.getSnapshot();
    INFO(describeSnapshot(done));
    REQUIRE(done.phase == cc::CalibrationPhase::Completed);
    REQUIRE(done.profile.isFullyCalibrated());
    CHECK(done.profile.instrument.stringCount == 7);

    for (const auto& st : strings)
    {
        const auto* sp = done.profile.findString(st.stringIndex);
        REQUIRE(sp != nullptr);
        const double f0Err = std::abs(sp->f0Hz - st.playedHz);
        const double relErrB = std::abs(sp->fletcherB0 - st.fletcherB) / st.fletcherB;
        INFO("String " << static_cast<int>(st.stringIndex) << " target=" << sp->targetHz
             << " f0=" << sp->f0Hz << " (err " << f0Err << " Hz) B0=" << sp->fletcherB0
             << " (relErr " << relErrB * 100.0 << "%) gamma=" << sp->fretScalingGamma);
        CHECK(sp->calibrated);
        CHECK(sp->targetHz == Approx(st.targetHz).epsilon(1e-9));
        CHECK(f0Err < 0.25);
        CHECK(relErrB < 0.15);
        CHECK(sp->fretScalingGamma == Approx(2.0).margin(0.35));
    }

    // Exact target and measured f0 remain distinct for String 1 and persist.
    const auto* s1 = done.profile.findString(1);
    CHECK(std::abs(s1->targetHz - s1->f0Hz) > 0.5);
    const auto parsed = cc::guitarProfileFromJson(cc::guitarProfileToJson(done.profile));
    REQUIRE(parsed.has_value());
    CHECK(parsed->findString(1)->targetHz == Approx(333.0).epsilon(1e-12));
    CHECK(parsed->findString(1)->f0Hz == Approx(s1->f0Hz).epsilon(1e-12));
    cc::CalibrationSession reloaded;
    CHECK(reloaded.loadProfile(*parsed));
}

TEST_CASE("CalibrationSession live tuner tracks 7-string A1/B1 at 96 kHz",
          "[calibration][session][tuner][7string]")
{
    constexpr double kRate96k = 96000.0;

    struct TunerCase
    {
        const char* presetId;
        double f0Hz;
        double fletcherB;
    };
    const std::array<TunerCase, 2> cases = {{
        { "drop-a-7",     55.0,             9.5e-5 },
        { "b-standard-7", 61.7354126570128, 9.0e-5 },
    }};

    for (const auto& c : cases)
    {
        cc::CalibrationSession session;
        session.setSampleRate(kRate96k);
        cc::CalibrationConfig cfg{};
        cfg.tuning = cc::Tuning::fromPreset(c.presetId);
        session.configure(cfg);
        session.startSession();
        session.skipNoiseFloor();
        REQUIRE(activeStringOf(session.getSnapshot()) == 7);

        const auto pluck = synthesizeStiffPluck(kRate96k, 0.30, c.f0Hz, c.fletcherB, 0.14, 0.45, dbToLinear(-80.0), 0x9600u);
        const std::span<const float> audio(pluck);
        for (std::size_t off = 0; off < audio.size(); off += 512)
            session.processSamples(audio.subspan(off, std::min<std::size_t>(512, audio.size() - off)), kRate96k);

        const auto snap = session.getSnapshot();
        const double centsError = 1200.0 * std::log2(snap.liveTuner.frequencyHz / c.f0Hz);
        INFO("preset=" << c.presetId << " liveTuner hz=" << snap.liveTuner.frequencyHz
             << " cents=" << centsError << " centsOffset=" << snap.liveTuner.centsOffset);
        REQUIRE(snap.liveTuner.valid);
        CHECK(std::abs(centsError) < 2.0);
        CHECK(std::abs(snap.liveTuner.centsOffset) < 2.0);
    }
}

// =============================================================================
// 11. Free chromatic liveTuner (Idle / Completed / Cancelled), A4 ref & no bias
// =============================================================================
TEST_CASE("CalibrationSession free chromatic liveTuner tracks arbitrary pitches without target bias",
          "[calibration][session][tuner][chromatic]")
{
    cc::CalibrationSession session;
    session.setSampleRate(kSampleRate);

    cc::Tuning tuning = cc::Tuning::fromPreset("e-standard", 440.0);
    REQUIRE(tuning.setStringHz(1, 333.0)); // +17.62 cents above E4

    cc::CalibrationConfig cfg{};
    cfg.tuning = tuning;
    cfg.plucksPerString = 1;
    session.configure(cfg);

    const double noiseRms = dbToLinear(-80.0);
    const double fs3Hz = cc::Tuning::midiToHz(54, 440.0); // F#3 = 184.997 Hz
    const double cs4Hz = cc::Tuning::midiToHz(61, 440.0); // C#4 = 277.183 Hz
    const double expected333Cents = 1200.0 * std::log2(333.0 / cc::Tuning::midiToHz(64, 440.0));

    SECTION("Idle before calibration tracks F#3 and 333 Hz chromatically with no target bias")
    {
        REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::Idle);
        CHECK(session.getSnapshot().captureHint.empty());

        const auto fs3 = synthesizeStiffPluck(kSampleRate, 0.25, fs3Hz, 2.4e-4, 0.14, 0.40, noiseRms, 0xB101u);
        feedInBlocks(session, std::span<const float>(fs3));
        auto snap = session.getSnapshot();
        REQUIRE(snap.phase == cc::CalibrationPhase::Idle);
        REQUIRE(snap.liveTuner.valid);
        CHECK(snap.captureHint.empty());
        CHECK(std::lround(snap.liveTuner.midiNote) == 54);
        CHECK(std::abs(1200.0 * std::log2(snap.liveTuner.frequencyHz / fs3Hz)) < 2.0);
        CHECK(std::abs(snap.liveTuner.centsOffset) < 2.0);

        const auto s333 = synthesizeStiffPluck(kSampleRate, 0.25, 333.0, 3.8e-5, 0.14, 0.40, noiseRms, 0xB102u);
        feedInBlocks(session, std::span<const float>(s333));
        snap = session.getSnapshot();
        REQUIRE(snap.liveTuner.valid);
        CHECK(std::lround(snap.liveTuner.midiNote) == 64);
        CHECK(snap.liveTuner.centsOffset == Approx(expected333Cents).margin(2.0));
    }

    SECTION("Idle honors custom A4 reference pitch")
    {
        cc::CalibrationConfig cfg432 = cfg;
        cfg432.tuning = cc::Tuning::fromPreset("e-standard", 432.0);
        session.configure(cfg432);

        const double fs3At432 = cc::Tuning::midiToHz(54, 432.0);
        const auto pluck = synthesizeStiffPluck(kSampleRate, 0.25, fs3At432, 2.4e-4, 0.14, 0.40, noiseRms, 0xB103u);
        feedInBlocks(session, std::span<const float>(pluck));
        auto snap = session.getSnapshot();
        REQUIRE(snap.liveTuner.valid);
        CHECK(std::lround(snap.liveTuner.midiNote) == 54);
        CHECK(std::abs(snap.liveTuner.centsOffset) < 2.0);

        // A 440 Hz tone reads ~+31.77 cents sharp of A4 when A4 reference is 432 Hz.
        const auto a440 = synthesizeStiffPluck(kSampleRate, 0.25, 440.0, 3.5e-5, 0.14, 0.40, noiseRms, 0xB104u);
        feedInBlocks(session, std::span<const float>(a440));
        snap = session.getSnapshot();
        REQUIRE(snap.liveTuner.valid);
        CHECK(std::lround(snap.liveTuner.midiNote) == 69);
        CHECK(snap.liveTuner.centsOffset == Approx(1200.0 * std::log2(440.0 / 432.0)).margin(2.0));
    }

    SECTION("Guided calibration keeps exact target Hz, and cancel/completed return to unbiased chromatic")
    {
        session.selectString(1);
        REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::OpenPluck);

        const auto s333 = synthesizeStiffPluck(kSampleRate, 0.25, 333.0, 3.8e-5, 0.14, 0.40, noiseRms, 0xB105u);
        feedInBlocks(session, std::span<const float>(s333));
        auto snap = session.getSnapshot();
        REQUIRE(snap.liveTuner.valid);
        CHECK(std::abs(snap.liveTuner.centsOffset) < 1.5);

        // Cancel immediately drops target bias on the existing reading and subsequent frames.
        session.cancelSession();
        snap = session.getSnapshot();
        REQUIRE(snap.phase == cc::CalibrationPhase::Idle);
        CHECK(snap.captureHint.empty());
        CHECK(snap.liveTuner.centsOffset == Approx(expected333Cents).margin(2.0));

        const auto fs3 = synthesizeStiffPluck(kSampleRate, 0.25, fs3Hz, 2.4e-4, 0.14, 0.40, noiseRms, 0xB106u);
        feedInBlocks(session, std::span<const float>(fs3));
        snap = session.getSnapshot();
        REQUIRE(snap.liveTuner.valid);
        CHECK(std::lround(snap.liveTuner.midiNote) == 54);
        CHECK(std::abs(snap.liveTuner.centsOffset) < 2.0);

        // Completed state also tracks arbitrary chromatic notes with no target bias.
        cc::GuitarProfile saved = cc::makeDefaultGuitarProfile(tuning);
        for (auto& sp : saved.strings)
            sp.calibrated = true;
        REQUIRE(session.loadProfile(saved));
        REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::Completed);

        const auto cs4 = synthesizeStiffPluck(kSampleRate, 0.25, cs4Hz, 1.0e-4, 0.14, 0.40, noiseRms, 0xB107u);
        feedInBlocks(session, std::span<const float>(cs4));
        snap = session.getSnapshot();
        REQUIRE(snap.phase == cc::CalibrationPhase::Completed);
        REQUIRE(snap.liveTuner.valid);
        CHECK(snap.captureHint.empty());
        CHECK(std::lround(snap.liveTuner.midiNote) == 61);
        CHECK(std::abs(snap.liveTuner.centsOffset) < 2.0);

        feedInBlocks(session, std::span<const float>(s333));
        snap = session.getSnapshot();
        REQUIRE(snap.liveTuner.valid);
        CHECK(snap.liveTuner.centsOffset == Approx(expected333Cents).margin(2.0));
    }
}

// =============================================================================
// 12. Acoustic mic responsiveness, quiet pickup & ramped re-pluck reliability
// =============================================================================
TEST_CASE("Acoustic mic pickup tracks quickly, accepts quiet plucks, and retriggers ramped re-plucks",
          "[calibration][session][acoustic]")
{
    SECTION("newest-anchored tuner locks onto F#3 within 55 ms after silence")
    {
        cc::CalibrationSession session;
        session.setSampleRate(kSampleRate);

        const double noiseRms = dbToLinear(-78.0);
        const auto leadSilence = synthesizeNoiseFloor(kSampleRate, 0.12, noiseRms, 0.0, 0.0, 0xC101u);
        feedInBlocks(session, std::span<const float>(leadSilence));
        CHECK_FALSE(session.getSnapshot().liveTuner.valid);

        const double fs3Hz = cc::Tuning::midiToHz(54, 440.0);
        const auto pluck = synthesizeStiffPluck(kSampleRate, 0.055, fs3Hz, 2.4e-4, 0.14, 0.35, noiseRms, 0xC102u);
        feedInBlocks(session, std::span<const float>(pluck));

        const auto snap = session.getSnapshot();
        INFO("fast lock hz=" << snap.liveTuner.frequencyHz << " clarity=" << snap.liveTuner.clarity);
        REQUIRE(snap.liveTuner.valid);
        CHECK(std::lround(snap.liveTuner.midiNote) == 54);
        CHECK(std::abs(1200.0 * std::log2(snap.liveTuner.frequencyHz / fs3Hz)) < 3.0);
    }

    SECTION("PitchTracker stays octave-accurate on noisy acoustic-like plucks")
    {
        cc::PitchTracker tracker(kSampleRate, 440.0);
        const double fs3Hz = cc::Tuning::midiToHz(54, 440.0);
        // Simulate acoustic room noise (~16 dB SNR) and modest level.
        const auto noisyPluck = synthesizeStiffPluck(
            kSampleRate, 0.30, fs3Hz, 2.5e-4, 0.14, 0.08, dbToLinear(-44.0), 0xC103u);
        const auto est = tracker.analyzeFrame(std::span<const float>(noisyPluck).subspan(1920, 4096));
        INFO("noisy acoustic hz=" << est.frequencyHz << " clarity=" << est.clarity << " rmsDb=" << est.rmsDb);
        REQUIRE(est.valid);
        CHECK(std::lround(est.midiNote) == 54);
        CHECK(std::abs(1200.0 * std::log2(est.frequencyHz / fs3Hz)) < 4.0);
    }

    SECTION("quiet acoustic mic pluck (-46 dBFS RMS over -68 dBFS room) triggers and calibrates")
    {
        cc::CalibrationSession session;
        session.setSampleRate(kSampleRate);
        cc::CalibrationConfig cfg{};
        cfg.tuning = cc::Tuning::fromPreset("e-standard");
        cfg.plucksPerString = 1;
        session.configure(cfg);
        session.startSession();

        const double roomNoiseRms = dbToLinear(-68.0);
        const auto roomNoise = synthesizeNoiseFloor(kSampleRate, 2.1, roomNoiseRms, 60.0, dbToLinear(-72.0), 0xC104u);
        feedInBlocks(session, std::span<const float>(roomNoise));
        REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::OpenPluck);
        REQUIRE(session.getSnapshot().activeStringNumber == 6);

        // Peak amplitude 0.025 yields ~-44..-46 dBFS RMS (below the legacy -42 dBFS onset gate
        // but still > 20 dB SNR above the -68 dBFS room floor).
        auto quietAcousticPluck = synthesizeStiffPluck(
            kSampleRate, 1.0, 82.40688922821750, 7.85e-5, 0.14, 0.025, roomNoiseRms, 0xC105u);
        applyTailFadeOut(quietAcousticPluck, kSampleRate, 0.03);
        feedInBlocks(session, std::span<const float>(quietAcousticPluck));

        const auto snap = session.getSnapshot();
        INFO(describeSnapshot(snap) << " hint=\"" << snap.captureHint << "\"");
        CHECK(snap.lastRejectionReason.empty());
        CHECK(snap.activeStringNumber == 5);
        REQUIRE(snap.profile.findString(6) != nullptr);
        CHECK(snap.profile.findString(6)->calibrated);
    }

    SECTION("ramped acoustic re-pluck over a ringing tail retriggers take 2 while a decaying low tail does not")
    {
        cc::CalibrationSession session;
        session.setSampleRate(kSampleRate);
        cc::CalibrationConfig cfg{};
        cfg.tuning = cc::Tuning::fromPreset("drop-a-7");
        cfg.plucksPerString = 2;
        session.configure(cfg);
        session.startSession();
        session.skipNoiseFloor();
        REQUIRE(session.getSnapshot().activeStringNumber == 7);

        const double noiseRms = dbToLinear(-78.0);
        // Long ringing A1 (55 Hz) pluck: take 1 finishes at 0.75 s, remaining 0.55 s tail must not false-trigger.
        const auto longTail = synthesizeStiffPluck(
            kSampleRate, 1.30, 55.0, 9.5e-5, 0.14, 0.32, noiseRms, 0xC106u);
        feedInBlocks(session, std::span<const float>(longTail));

        auto snap = session.getSnapshot();
        INFO(describeSnapshot(snap) << " hint=\"" << snap.captureHint << "\"");
        REQUIRE(snap.phase == cc::CalibrationPhase::OpenPluck);
        REQUIRE(snap.activeStringNumber == 7);
        REQUIRE(snap.plucksCompletedForString == 1);
        CHECK_FALSE(snap.captureHint.empty());

        // Now overlap a ramped acoustic re-pluck (18 ms attack ramp) directly on top of the ringing tail.
        auto tailCont = synthesizeStiffPluck(
            kSampleRate, 0.90, 55.0, 9.5e-5, 0.14, 0.11, noiseRms, 0xC107u);
        auto repluck = synthesizeStiffPluck(
            kSampleRate, 0.90, 55.0, 9.5e-5, 0.14, 0.42, 0.0, 0xC108u);
        const auto rampSamples = static_cast<std::size_t>(std::llround(0.018 * kSampleRate));
        for (std::size_t i = 0; i < repluck.size(); ++i)
        {
            const double ramp = (i < rampSamples)
                ? (static_cast<double>(i) / static_cast<double>(rampSamples))
                : 1.0;
            tailCont[i] = static_cast<float>(static_cast<double>(tailCont[i]) + ramp * static_cast<double>(repluck[i]));
        }

        feedInBlocks(session, std::span<const float>(tailCont));
        snap = session.getSnapshot();
        INFO(describeSnapshot(snap) << " hint=\"" << snap.captureHint << "\"");
        CHECK(snap.lastRejectionReason.empty());
        CHECK(snap.activeStringNumber == 6);
        CHECK(snap.profile.findString(7)->calibrated);
    }
}

// =============================================================================
// 13. Actionable, timely captureHint guidance & clearing between captures
// =============================================================================
TEST_CASE("CalibrationSession provides actionable captureHint guidance and clears it between captures",
          "[calibration][session][hints]")
{
    const double noiseRms = dbToLinear(-78.0);
    const auto quietGap = synthesizeNoiseFloor(kSampleRate, 0.35, noiseRms, 0.0, 0.0, 0xD100u);

    SECTION("noise floor hints warn on ringing, noise, and clipping, and clear when quiet")
    {
        cc::CalibrationSession session;
        session.setSampleRate(kSampleRate);
        session.startSession();
        REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::NoiseFloor);
        CHECK(session.getSnapshot().captureHint.empty());

        const auto quietBit = synthesizeNoiseFloor(kSampleRate, 0.25, noiseRms, 0.0, 0.0, 0xD101u);
        feedInBlocks(session, std::span<const float>(quietBit));
        CHECK(session.getSnapshot().captureHint.empty());

        const auto ringing = synthesizeStiffPluck(kSampleRate, 0.25, 196.0, 2.6e-4, 0.14, 0.25, noiseRms, 0xD102u);
        feedInBlocks(session, std::span<const float>(ringing));
        CHECK_FALSE(session.getSnapshot().captureHint.empty());

        feedInBlocks(session, std::span<const float>(quietBit));
        CHECK(session.getSnapshot().captureHint.empty());

        const auto loudNoise = synthesizeNoiseFloor(kSampleRate, 0.25, dbToLinear(-35.0), 0.0, 0.0, 0xD103u);
        feedInBlocks(session, std::span<const float>(loudNoise));
        CHECK_FALSE(session.getSnapshot().captureHint.empty());

        feedInBlocks(session, std::span<const float>(quietBit));
        CHECK(session.getSnapshot().captureHint.empty());

        std::vector<float> clipChunk(512, 0.99f);
        feedInBlocks(session, std::span<const float>(clipChunk));
        CHECK_FALSE(session.getSnapshot().captureHint.empty());
    }

    SECTION("low level below trigger emits quiet hint and clears when a valid capture begins")
    {
        cc::CalibrationSession session;
        session.setSampleRate(kSampleRate);
        cc::CalibrationConfig cfg{};
        cfg.tuning = cc::Tuning::fromPreset("e-standard");
        cfg.plucksPerString = 2;
        session.configure(cfg);
        session.startSession();
        session.skipNoiseFloor();

        // Quiet E2 (~-55 dBFS RMS): tracked by liveTuner (> -58 dBFS) but below -50 dBFS onset threshold.
        const auto tooSoft = synthesizeStiffPluck(
            kSampleRate, 0.35, 82.40688922821750, 7.85e-5, 0.14, 0.005, noiseRms, 0xD104u);
        feedInBlocks(session, std::span<const float>(tooSoft));

        auto snap = session.getSnapshot();
        INFO("low-level hint=\"" << snap.captureHint << "\" rmsDb=" << snap.liveTuner.rmsDb);
        CHECK(snap.plucksCompletedForString == 0);
        CHECK(snap.captureProgress == Approx(0.0));
        CHECK(snap.captureHint.find("quiet") != std::string::npos);

        // Starting a clean capture immediately clears the hint.
        const auto goodStart = synthesizeStiffPluck(
            kSampleRate, 0.25, 82.40688922821750, 7.85e-5, 0.14, 0.45, noiseRms, 0xD105u);
        feedInBlocks(session, std::span<const float>(goodStart));
        snap = session.getSnapshot();
        CHECK(snap.captureProgress > 0.1);
        CHECK(snap.captureHint.empty());
    }

    SECTION("persistent ringing emits mute hint and clears immediately on mute")
    {
        cc::CalibrationSession session;
        session.setSampleRate(kSampleRate);
        cc::CalibrationConfig cfg{};
        cfg.tuning = cc::Tuning::fromPreset("e-standard");
        cfg.plucksPerString = 2;
        session.configure(cfg);
        session.startSession();
        session.skipNoiseFloor();

        const auto longRing = synthesizeStiffPluck(
            kSampleRate, 1.15, 82.40688922821750, 7.85e-5, 0.14, 0.45, noiseRms, 0xD106u);
        feedInBlocks(session, std::span<const float>(longRing));

        auto snap = session.getSnapshot();
        INFO("ringing hint=\"" << snap.captureHint << "\"");
        REQUIRE(snap.plucksCompletedForString == 1);
        CHECK(snap.captureHint.find("Mute") != std::string::npos);

        // Brief mute re-arms and clears the ringing hint immediately.
        feedInBlocks(session, std::span<const float>(quietGap));
        snap = session.getSnapshot();
        CHECK(snap.captureHint.empty());
    }

    SECTION("wrong string, sharp tuning, fret-12 open mistake, clipping, and noise preserve rejection and set clear hints")
    {
        cc::CalibrationSession session;
        session.setSampleRate(kSampleRate);
        cc::CalibrationConfig cfg{};
        cfg.tuning = cc::Tuning::fromPreset("e-standard");
        cfg.plucksPerString = 1;
        cfg.includeFret12Pass = true;
        session.configure(cfg);
        session.startSession();
        session.skipNoiseFloor();
        REQUIRE(session.getSnapshot().activeStringNumber == 6);

        // 1. Pluck String 5 (A2 = 110 Hz) while calibrating String 6 (E2).
        auto wrongString = synthesizeStiffPluck(kSampleRate, 0.85, 110.0, 9.2e-5, 0.14, 0.45, noiseRms, 0xD107u);
        applyTailFadeOut(wrongString, kSampleRate, 0.03);
        feedInBlocks(session, std::span<const float>(wrongString));
        feedInBlocks(session, std::span<const float>(quietGap));

        auto snap = session.getSnapshot();
        INFO("wrong-string hint=\"" << snap.captureHint << "\" status=\"" << snap.statusMessage << "\"");
        CHECK(snap.lastRejectionReason == "out_of_tune");
        CHECK(snap.statusMessage.find("out of tune") != std::string::npos);
        CHECK(snap.captureHint.find("string 5") != std::string::npos);
        CHECK(snap.captureHint.find("string 6") != std::string::npos);

        // 2. Pluck String 6 sharp (+80 cents).
        const double sharpE2 = 82.40688922821750 * std::pow(2.0, 80.0 / 1200.0);
        auto sharpPluck = synthesizeStiffPluck(kSampleRate, 0.85, sharpE2, 7.85e-5, 0.14, 0.45, noiseRms, 0xD108u);
        applyTailFadeOut(sharpPluck, kSampleRate, 0.03);
        feedInBlocks(session, std::span<const float>(sharpPluck));
        feedInBlocks(session, std::span<const float>(quietGap));

        snap = session.getSnapshot();
        INFO("sharp hint=\"" << snap.captureHint << "\"");
        CHECK(snap.lastRejectionReason == "out_of_tune");
        CHECK(snap.captureHint.find("sharp") != std::string::npos);

        // 3. Clipped pluck preserves clipping rejection and sets clipping hint.
        auto clipped = synthesizeStiffPluck(kSampleRate, 0.85, 82.40688922821750, 7.85e-5, 0.14, 0.99, noiseRms, 0xD109u);
        applyTailFadeOut(clipped, kSampleRate, 0.03);
        feedInBlocks(session, std::span<const float>(clipped));
        feedInBlocks(session, std::span<const float>(quietGap));

        snap = session.getSnapshot();
        INFO("clipping hint=\"" << snap.captureHint << "\"");
        CHECK(snap.lastRejectionReason == "clipping");
        CHECK(snap.captureHint.find("clipping") != std::string::npos);

        // 4. Clean String 6 pluck clears clipping hint and advances to String 5.
        pluckIntoSession(session, 82.40688922821750, 7.85e-5, 0xD10Au);
        snap = session.getSnapshot();
        CHECK(snap.lastRejectionReason.empty());
        CHECK(snap.captureHint.empty());
        CHECK(snap.activeStringNumber == 5);

        // 5. High unpitched room noise after a capture triggers background noise hint and clears on quiet.
        const auto goodS5 = synthesizeStiffPluck(kSampleRate, 0.78, 110.0, 9.2e-5, 0.14, 0.45, noiseRms, 0xD10Bu);
        feedInBlocks(session, std::span<const float>(goodS5));
        const auto roomFan = synthesizeNoiseFloor(kSampleRate, 0.50, dbToLinear(-44.0), 0.0, 0.0, 0xD10Cu);
        feedInBlocks(session, std::span<const float>(roomFan));
        snap = session.getSnapshot();
        INFO("noise-block hint=\"" << snap.captureHint << "\"");
        CHECK(snap.captureHint.find("background noise") != std::string::npos);

        feedInBlocks(session, std::span<const float>(quietGap));
        CHECK(session.getSnapshot().captureHint.empty());

        // 6. Complete remaining open strings (4..1) to enter Fret12Pluck, then play open String 6 by mistake.
        pluckIntoSession(session, 146.83238395870380, 1.05e-4, 0xD10Du);
        pluckIntoSession(session, 195.99771799087460, 2.68e-4, 0xD10Eu);
        pluckIntoSession(session, 246.94165062806210, 1.01e-4, 0xD10Fu);
        pluckIntoSession(session, 329.62755691286990, 3.80e-5, 0xD110u);
        REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::Fret12Pluck);
        REQUIRE(session.getSnapshot().activeStringNumber == 6);

        pluckIntoSession(session, 82.40688922821750, 7.85e-5, 0xD111u);
        snap = session.getSnapshot();
        INFO("fret12 open-mistake hint=\"" << snap.captureHint << "\"");
        CHECK(snap.lastRejectionReason == "out_of_tune");
        CHECK(snap.captureHint.find("fret 12") != std::string::npos);

        session.cancelSession();
        CHECK(session.getSnapshot().captureHint.empty());
    }
}
