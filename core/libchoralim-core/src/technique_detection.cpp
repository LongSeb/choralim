// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/technique_detection.hpp>

#include <choralim/core/fft.hpp>
#include <choralim/core/fretboard_solver.hpp>
#include <choralim/core/pitch_tracker.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <numeric>
#include <string>
#include <vector>

namespace choralim::core {
namespace {

constexpr double kSampleRate = static_cast<double>(kAnalysisRate);
constexpr double kTwoPi = 2.0 * std::numbers::pi;
constexpr double kFloorLinear = 1.0e-7;
constexpr double kFloorPower = 1.0e-14;
constexpr double kFloorDb = -120.0;

// Structural & monophonic bounds.
constexpr int kMaxHammerPullFrets = 5;
constexpr int kMaxSlideFrets = 14;
constexpr double kPolyChordMarginSec = 0.055;
constexpr double kMinNoteDurationSec = 0.045;
constexpr double kMinElapsedSec = 0.045;
constexpr double kMinGapSec = -0.030;
constexpr double kMaxHammerPullGapSec = 0.035;
constexpr double kMaxSlideGapSec = 0.380;
constexpr double kPitchDirectionToleranceSt = 0.65;

// Pitch contour & purity thresholds.
constexpr std::size_t kContourHopSamples = 128; // 2.67 ms @ 48 kHz
constexpr double kContourHopSec = static_cast<double>(kContourHopSamples) / kSampleRate;
constexpr float kMinEndpointClarity = 0.80f;
constexpr float kMinGlideClarity = 0.68f;
constexpr double kEndpointPitchToleranceSt = 0.55;
constexpr double kMinEndpointRmsDb = -52.0;
constexpr double kMinTransitionRmsDb = -55.0;
constexpr double kMinHarmonicPurity = 0.72;

// Slide thresholds (sustained continuous monotonic intervening pitch).
constexpr double kMinSlideGlideSec = 0.032;
constexpr double kMaxSlideGlideSec = 0.480;
constexpr double kMinSlideInteriorSec = 0.028;
constexpr double kMinSingleSemitoneInteriorSec = 0.034;
constexpr double kMinSlideValidCoverage = 0.75;
constexpr double kMinSlidePearsonR = 0.85;
constexpr double kMinSlideSingleSemitonePearsonR = 0.88;
constexpr double kMinSlideMonotonicRatio = 0.80;
constexpr double kMaxSlideReversalSt = 0.45;
constexpr double kMaxSlideRePickJumpDb = 2.5;
constexpr double kMaxSlideArrivalHfTransientDb = 5.0;

// Hammer-on / pull-off thresholds (strictly excluding re-picked & ambiguous).
constexpr double kMaxDiscreteTransitionSec = 0.018;
constexpr double kMaxDiscreteInteriorSec = 0.012;
constexpr double kMinLegatoBoundaryRatio = 0.50; // <= 6 dB trough
constexpr double kMaxHammerEnergyJumpDb = 1.5;
constexpr double kMaxPullOffEnergyJumpDb = 2.2;
constexpr double kMaxHammerAnchorRatio = 0.92;
constexpr double kMaxPullOffAnchorRatio = 0.96;
constexpr double kMaxHammerStepDb = 1.8;
constexpr double kMaxPullOffStepDb = 2.8;
constexpr double kMaxHammerHfTransientDb = 3.5;
constexpr double kMaxPullOffHfTransientDb = 4.0;
constexpr double kMaxHammerHfRiseDb = 2.5;
constexpr double kMaxPullOffHfRiseDb = 3.0;
constexpr double kMaxLegatoHfFlatness = 0.25;
constexpr double kMaxLegatoNonHarmRatio = 0.12;
constexpr double kMaxLegatoBrightnessRiseDb = 2.5;

// STFT sizes.
constexpr std::size_t kFastWindowSize = 512;  // 10.67 ms
constexpr std::size_t kFastFftSize = 512;
constexpr std::size_t kFastHopSamples = 128;  // 2.67 ms
constexpr std::size_t kSpecWindowSize = 2048; // 42.67 ms

struct ContourPoint {
    double timeSec = 0.0;
    double midi = 0.0;
    float clarity = 0.0f;
    float rmsDb = -120.0f;
    bool pitched = false;
};

struct SpectralSummary {
    double harmonicRatio = 0.0;
    double brightnessDb = 0.0;
    double totalPower = 0.0;
    bool valid = false;
};

struct FastFrameMetrics {
    double timeSec = 0.0;
    double totalPower = 0.0;
    double hfPower = 0.0;
    double hfFlatness = 0.0;
};

struct TransitionAnalysisContext {
    PitchTracker tracker{kSampleRate};
    Radix2Fft fastFft{kFastFftSize};
    Radix2Fft specFft{kSpecWindowSize};
    std::vector<double> fastHann;
    std::vector<double> specHann;
    std::vector<std::complex<double>> fastBuf;
    std::vector<std::complex<double>> specBuf;

    TransitionAnalysisContext()
        : fastHann(makeHannWindow(kFastWindowSize))
        , specHann(makeHannWindow(kSpecWindowSize))
        , fastBuf(kFastFftSize)
        , specBuf(kSpecWindowSize)
    {
    }

    static std::vector<double> makeHannWindow(std::size_t n)
    {
        std::vector<double> w(n, 0.0);
        if (n <= 1)
            return w;
        for (std::size_t i = 0; i < n; ++i) {
            w[i] = 0.5 * (1.0 - std::cos(kTwoPi * static_cast<double>(i) / static_cast<double>(n)));
        }
        return w;
    }
};

double hzToMidi(double hz) noexcept
{
    return 69.0 + 12.0 * std::log2(hz / 440.0);
}

double linearToDb(double linear) noexcept
{
    if (!std::isfinite(linear) || linear <= kFloorLinear)
        return kFloorDb;
    return std::max(kFloorDb, 20.0 * std::log10(linear));
}

double powerRatioToDb(double num, double den) noexcept
{
    const double safeNum = std::max(num, kFloorPower);
    const double safeDen = std::max(den, kFloorPower);
    return 10.0 * std::log10(safeNum / safeDen);
}

std::size_t secToSampleClamped(double sec, std::size_t totalSamples) noexcept
{
    if (!std::isfinite(sec) || sec <= 0.0)
        return 0;
    const double raw = std::round(sec * kSampleRate);
    if (raw >= static_cast<double>(totalSamples))
        return totalSamples;
    return static_cast<std::size_t>(raw);
}

bool isValidNote(const TranscribedNote& tn, double audioDurationSec) noexcept
{
    const auto& n = tn.note;
    if (!std::isfinite(n.onsetSec) || !std::isfinite(n.offsetSec) || !std::isfinite(n.pitchHz))
        return false;
    if (n.onsetSec < 0.0 || n.offsetSec <= n.onsetSec || n.offsetSec > audioDurationSec + 0.020)
        return false;
    if (n.offsetSec - n.onsetSec < kMinNoteDurationSec)
        return false;
    if (n.pitchHz < PitchTracker::kMinFrequencyHz || n.pitchHz > PitchTracker::kMaxFrequencyHz)
        return false;
    if (tn.position.stringNumber <= 0 || tn.position.fret < 0 || tn.position.fret > 24)
        return false;
    return true;
}

bool hasFiniteSamples(std::span<const float> audio, std::size_t start, std::size_t end) noexcept
{
    const std::size_t lo = std::min(start, audio.size());
    const std::size_t hi = std::min(end, audio.size());
    for (std::size_t i = lo; i < hi; ++i) {
        if (!std::isfinite(audio[i]))
            return false;
    }
    return true;
}

double computeRms(std::span<const float> audio, std::size_t start, std::size_t end) noexcept
{
    const std::size_t lo = std::min(start, audio.size());
    const std::size_t hi = std::min(end, audio.size());
    if (hi <= lo)
        return 0.0;
    double sumSq = 0.0;
    for (std::size_t i = lo; i < hi; ++i) {
        const double v = static_cast<double>(audio[i]);
        sumSq += v * v;
    }
    return std::sqrt(sumSq / static_cast<double>(hi - lo));
}

std::size_t periodMatchedRmsWindow(double minPitchHz) noexcept
{
    const double safeHz = std::clamp(minPitchHz, 45.0, 1400.0);
    const auto onePeriod = static_cast<std::size_t>(std::ceil(kSampleRate / safeHz));
    return std::clamp<std::size_t>(onePeriod, 480, 960); // 10..20 ms
}

double medianOf(std::vector<double> values)
{
    if (values.empty())
        return 0.0;
    const auto mid = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), mid, values.end());
    double m = *mid;
    if (values.size() % 2 == 0) {
        const auto lower = std::max_element(values.begin(), mid);
        m = 0.5 * (m + *lower);
    }
    return m;
}

// Checks that no other note in the transcription overlaps the transition
// protection window (chord companions or sustaining neighboring strings).
bool isMonophonicTransition(std::span<const TranscribedNote> notes,
                            std::span<const std::size_t> order,
                            std::size_t pos) noexcept
{
    const std::size_t srcIdx = order[pos];
    const std::size_t dstIdx = order[pos + 1];
    const auto& src = notes[srcIdx].note;
    const auto& dst = notes[dstIdx].note;

    const double protectStart = std::max(0.0, src.onsetSec - kPolyChordMarginSec);
    const double dstBodyEnd = std::min(dst.offsetSec, dst.onsetSec + 0.140);
    const double protectEnd = std::max(dstBodyEnd, dst.onsetSec + kPolyChordMarginSec);

    for (std::size_t k = 0; k < notes.size(); ++k) {
        if (k == srcIdx || k == dstIdx)
            continue;
        const auto& other = notes[k].note;
        if (!std::isfinite(other.onsetSec) || !std::isfinite(other.offsetSec))
            return false;

        // Same chord group as src or dst.
        if (std::abs(other.onsetSec - src.onsetSec) <= kPolyChordMarginSec ||
            std::abs(other.onsetSec - dst.onsetSec) <= kPolyChordMarginSec)
            return false;

        // Overlapping sustain across src, the transition boundary, or dst's settled body.
        if (other.offsetSec > src.onsetSec + 0.015 && other.onsetSec < protectEnd - 0.010)
            return false;

        // An earlier note that rings into src's attack window.
        if (other.onsetSec >= protectStart && other.onsetSec < src.onsetSec &&
            other.offsetSec > src.onsetSec + 0.015)
            return false;
    }
    return true;
}

// Computes monophonic harmonic purity and harmonic-order brightness on a
// 2048-sample Hann frame centered at `centerSec`.
SpectralSummary analyzeSteadySpectrum(TransitionAnalysisContext& ctx,
                                      std::span<const float> audio,
                                      double centerSec,
                                      double fundamentalHz)
{
    SpectralSummary out;
    if (audio.size() < kSpecWindowSize || fundamentalHz <= 0.0)
        return out;

    const auto center = secToSampleClamped(centerSec, audio.size());
    const std::size_t half = kSpecWindowSize / 2;
    const std::size_t start = (center > half)
        ? std::min(center - half, audio.size() - kSpecWindowSize)
        : 0;

    double mean = 0.0;
    for (std::size_t i = 0; i < kSpecWindowSize; ++i)
        mean += static_cast<double>(audio[start + i]);
    mean /= static_cast<double>(kSpecWindowSize);

    for (std::size_t i = 0; i < kSpecWindowSize; ++i) {
        const double s = (static_cast<double>(audio[start + i]) - mean) * ctx.specHann[i];
        ctx.specBuf[i] = {s, 0.0};
    }
    ctx.specFft.forward(ctx.specBuf);

    const double binHz = kSampleRate / static_cast<double>(kSpecWindowSize);
    const std::size_t halfBins = kSpecWindowSize / 2;
    const auto kMin = static_cast<std::size_t>(std::max(1.0, std::floor(60.0 / binHz)));
    const auto kMax = std::min(halfBins - 1, static_cast<std::size_t>(std::ceil(4500.0 / binHz)));
    if (kMax <= kMin)
        return out;

    std::vector<bool> isHarmonicBin(kMax + 1, false);
    double lowHarmPower = 0.0;
    double highHarmPower = 0.0;

    for (int h = 1; h <= 16; ++h) {
        const double nominalHz = fundamentalHz * static_cast<double>(h);
        if (nominalHz > 4600.0)
            break;
        // Allow for Hann main lobe (~47 Hz) plus modest Fletcher stiffness stretch.
        const double loHz = nominalHz * 0.965 - 42.0;
        const double hiHz = nominalHz * (1.035 + 0.00045 * static_cast<double>(h * h)) + 42.0;
        const auto bLo = static_cast<std::size_t>(std::max<double>(static_cast<double>(kMin), std::floor(loHz / binHz)));
        const auto bHi = static_cast<std::size_t>(std::min<double>(static_cast<double>(kMax), std::ceil(hiHz / binHz)));
        double partialPower = 0.0;
        for (std::size_t b = bLo; b <= bHi; ++b) {
            isHarmonicBin[b] = true;
            partialPower += std::norm(ctx.specBuf[b]);
        }
        if (h <= 2)
            lowHarmPower += partialPower;
        else if (h <= 8)
            highHarmPower += partialPower;
    }

    double totalPower = 0.0;
    double harmonicPower = 0.0;
    for (std::size_t b = kMin; b <= kMax; ++b) {
        const double p = std::norm(ctx.specBuf[b]);
        totalPower += p;
        if (isHarmonicBin[b])
            harmonicPower += p;
    }

    if (totalPower <= kFloorPower)
        return out;

    out.totalPower = totalPower;
    out.harmonicRatio = harmonicPower / totalPower;
    out.brightnessDb = powerRatioToDb(highHarmPower, lowHarmPower);
    out.valid = true;
    return out;
}

// Measures broadband non-harmonic energy around `attackSec` (energy in
// [1500 Hz, 10000 Hz] that does not belong to harmonics of either src or dst).
double measureNonHarmonicAttackRatio(TransitionAnalysisContext& ctx,
                                     std::span<const float> audio,
                                     double attackSec,
                                     double srcHz,
                                     double dstHz)
{
    if (audio.size() < kSpecWindowSize)
        return 0.0;

    const double minHz = std::min(srcHz, dstHz);
    // Below ~160 Hz, harmonics of two pitches pack tightly inside a 2048-pt Hann lobe.
    if (minHz < 160.0)
        return 0.0;

    const auto center = secToSampleClamped(attackSec + 0.008, audio.size());
    const std::size_t half = kSpecWindowSize / 2;
    const std::size_t start = (center > half)
        ? std::min(center - half, audio.size() - kSpecWindowSize)
        : 0;

    double mean = 0.0;
    for (std::size_t i = 0; i < kSpecWindowSize; ++i)
        mean += static_cast<double>(audio[start + i]);
    mean /= static_cast<double>(kSpecWindowSize);

    for (std::size_t i = 0; i < kSpecWindowSize; ++i) {
        const double s = (static_cast<double>(audio[start + i]) - mean) * ctx.specHann[i];
        ctx.specBuf[i] = {s, 0.0};
    }
    ctx.specFft.forward(ctx.specBuf);

    const double binHz = kSampleRate / static_cast<double>(kSpecWindowSize);
    const std::size_t halfBins = kSpecWindowSize / 2;
    const auto kAllLo = static_cast<std::size_t>(std::max(1.0, std::floor(80.0 / binHz)));
    const auto kNhLo = static_cast<std::size_t>(std::max(1.0, std::floor(1500.0 / binHz)));
    const auto kAllHi = std::min(halfBins - 1, static_cast<std::size_t>(std::ceil(10000.0 / binHz)));
    if (kAllHi <= kNhLo)
        return 0.0;

    std::vector<bool> masked(kAllHi + 1, false);
    const double halfWidthHz = std::min(55.0, 0.25 * minHz);
    const auto markPitch = [&](double f0) {
        for (int h = 1; h <= 24; ++h) {
            const double hz = f0 * static_cast<double>(h);
            if (hz > 10200.0)
                break;
            const double stretch = 0.00035 * static_cast<double>(h * h) * hz;
            const auto bLo = static_cast<std::size_t>(std::max<double>(
                static_cast<double>(kNhLo), std::floor((hz - halfWidthHz) / binHz)));
            const auto bHi = static_cast<std::size_t>(std::min<double>(
                static_cast<double>(kAllHi), std::ceil((hz + halfWidthHz + stretch) / binHz)));
            for (std::size_t b = bLo; b <= bHi; ++b)
                masked[b] = true;
        }
    };
    markPitch(srcHz);
    markPitch(dstHz);

    double totalPower = 0.0;
    double nonHarmPower = 0.0;
    for (std::size_t b = kAllLo; b <= kAllHi; ++b) {
        const double p = std::norm(ctx.specBuf[b]);
        totalPower += p;
        if (b >= kNhLo && !masked[b])
            nonHarmPower += p;
    }

    if (totalPower <= kFloorPower)
        return 0.0;
    return nonHarmPower / totalPower;
}

std::vector<FastFrameMetrics> analyzeFastHighFreq(TransitionAnalysisContext& ctx,
                                                  std::span<const float> audio,
                                                  double startSec,
                                                  double endSec,
                                                  double maxNoteHz)
{
    std::vector<FastFrameMetrics> frames;
    if (audio.size() < kFastWindowSize || endSec <= startSec)
        return frames;

    const std::size_t sStart = secToSampleClamped(startSec, audio.size());
    const std::size_t sEnd = secToSampleClamped(endSec, audio.size());
    if (sEnd <= sStart)
        return frames;

    const double binHz = kSampleRate / static_cast<double>(kFastFftSize);
    const std::size_t halfBins = kFastFftSize / 2;
    const auto kTotLo = static_cast<std::size_t>(std::max(1.0, std::floor(60.0 / binHz)));
    const double hfLowHz = std::max(2200.0, 4.5 * maxNoteHz);
    const auto kHfLo = static_cast<std::size_t>(std::clamp(
        std::floor(hfLowHz / binHz), 1.0, static_cast<double>(halfBins - 2)));
    const auto kFlatLo = static_cast<std::size_t>(std::clamp(
        std::floor(2000.0 / binHz), 1.0, static_cast<double>(halfBins - 2)));
    const auto kHfHi = std::min(halfBins - 1, static_cast<std::size_t>(std::ceil(12000.0 / binHz)));
    const auto kFlatHi = std::min(halfBins - 1, static_cast<std::size_t>(std::ceil(10000.0 / binHz)));

    const std::size_t half = kFastWindowSize / 2;
    for (std::size_t center = sStart; center <= sEnd; center += kFastHopSamples) {
        if (center < half || center + half > audio.size())
            continue;
        const std::size_t winStart = center - half;
        for (std::size_t i = 0; i < kFastWindowSize; ++i) {
            ctx.fastBuf[i] = {static_cast<double>(audio[winStart + i]) * ctx.fastHann[i], 0.0};
        }
        ctx.fastFft.forward(ctx.fastBuf);

        double totalPower = 0.0;
        for (std::size_t b = kTotLo; b <= kHfHi; ++b)
            totalPower += std::norm(ctx.fastBuf[b]);

        double hfPower = 0.0;
        for (std::size_t b = kHfLo; b <= kHfHi; ++b)
            hfPower += std::norm(ctx.fastBuf[b]);

        double arithSum = 0.0;
        double logSum = 0.0;
        std::size_t count = 0;
        for (std::size_t b = kFlatLo; b <= kFlatHi; ++b) {
            const double p = std::max(std::norm(ctx.fastBuf[b]), kFloorPower);
            arithSum += p;
            logSum += std::log(p);
            ++count;
        }
        // Only score high-band spectral flatness when that band carries real
        // energy relative to the tone (avoids flagging -40 dB leakage tails).
        double flatness = 0.0;
        if (count > 0 && totalPower > kFloorPower && arithSum >= 0.004 * totalPower) {
            const double geomMean = std::exp(logSum / static_cast<double>(count));
            const double arithMean = arithSum / static_cast<double>(count);
            flatness = std::clamp(geomMean / arithMean, 0.0, 1.0);
        }

        frames.push_back(FastFrameMetrics{
            static_cast<double>(center) / kSampleRate,
            totalPower,
            hfPower,
            flatness,
        });
    }
    return frames;
}

// Extracts dense monophonic pitch contour across [scanStartSec, scanEndSec]
// with timestamps aligned to PitchTracker's newest-anchored YIN center.
std::vector<ContourPoint> extractPitchContour(const PitchTracker& tracker,
                                              std::span<const float> audio,
                                              double scanStartSec,
                                              double scanEndSec,
                                              double minPitchHz)
{
    std::vector<ContourPoint> contour;
    const std::size_t frameLen = (minPitchHz < 95.0) ? 4096u : 2048u;
    if (audio.size() < frameLen || scanEndSec <= scanStartSec)
        return contour;

    // Align frameEnd so the YIN integration template center matches the target time.
    const std::size_t minIntegration = std::max<std::size_t>(64, frameLen / 4);
    const std::size_t desiredMaxTau = static_cast<std::size_t>(
        std::ceil(kSampleRate / PitchTracker::kMinFrequencyHz));
    const std::size_t maxTau = std::min(desiredMaxTau, frameLen - minIntegration - 1);
    const std::size_t windowLen = frameLen - (maxTau + 1);
    const double expectedTau = std::clamp(kSampleRate / std::max(minPitchHz, 45.0),
                                          34.0, static_cast<double>(maxTau));
    const auto centerOffset = static_cast<std::size_t>(
        std::round(0.5 * (static_cast<double>(windowLen) + expectedTau)));

    const std::size_t sStart = secToSampleClamped(scanStartSec, audio.size());
    const std::size_t sEnd = secToSampleClamped(scanEndSec, audio.size());
    if (sEnd <= sStart)
        return contour;

    contour.reserve((sEnd - sStart) / kContourHopSamples + 2);
    for (std::size_t targetCenter = sStart; targetCenter <= sEnd; targetCenter += kContourHopSamples) {
        const std::size_t frameEnd = targetCenter + centerOffset;
        if (frameEnd < frameLen || frameEnd > audio.size())
            continue;

        const auto est = tracker.analyzeFrame(audio.subspan(frameEnd - frameLen, frameLen));
        ContourPoint pt;
        pt.timeSec = static_cast<double>(targetCenter) / kSampleRate;
        pt.clarity = est.clarity;
        pt.rmsDb = est.rmsDb;
        if (std::isfinite(est.frequencyHz) && est.frequencyHz > 0.0 &&
            est.rmsDb >= kMinTransitionRmsDb) {
            pt.midi = hzToMidi(est.frequencyHz);
            pt.pitched = (est.clarity >= kMinGlideClarity);
        }
        contour.push_back(pt);
    }
    return contour;
}

double computePearsonR(std::span<const double> xs, std::span<const double> ys) noexcept
{
    if (xs.size() != ys.size() || xs.size() < 3)
        return 0.0;
    const double n = static_cast<double>(xs.size());
    const double meanX = std::accumulate(xs.begin(), xs.end(), 0.0) / n;
    const double meanY = std::accumulate(ys.begin(), ys.end(), 0.0) / n;
    double cov = 0.0;
    double varX = 0.0;
    double varY = 0.0;
    for (std::size_t i = 0; i < xs.size(); ++i) {
        const double dx = xs[i] - meanX;
        const double dy = ys[i] - meanY;
        cov += dx * dy;
        varX += dx * dx;
        varY += dy * dy;
    }
    const double denom = std::sqrt(varX * varY);
    if (denom <= 1.0e-12)
        return 0.0;
    return std::clamp(cov / denom, -1.0, 1.0);
}

// Measures maximum short-time RMS in [startSec, endSec].
double peakWindowRms(std::span<const float> audio,
                     double startSec,
                     double endSec,
                     std::size_t rmsWinSamples) noexcept
{
    const std::size_t s0 = secToSampleClamped(startSec, audio.size());
    const std::size_t s1 = secToSampleClamped(endSec, audio.size());
    if (s1 <= s0)
        return 0.0;
    const std::size_t step = std::max<std::size_t>(64, rmsWinSamples / 4);
    double peak = 0.0;
    if (s1 - s0 <= rmsWinSamples)
        return computeRms(audio, s0, s1);
    for (std::size_t pos = s0; pos + rmsWinSamples <= s1; pos += step)
        peak = std::max(peak, computeRms(audio, pos, pos + rmsWinSamples));
    peak = std::max(peak, computeRms(audio, s1 - rmsWinSamples, s1));
    return peak;
}

// Measures minimum short-time RMS in [startSec, endSec].
double minWindowRms(std::span<const float> audio,
                    double startSec,
                    double endSec,
                    std::size_t rmsWinSamples) noexcept
{
    const std::size_t s0 = secToSampleClamped(startSec, audio.size());
    const std::size_t s1 = secToSampleClamped(endSec, audio.size());
    if (s1 <= s0)
        return 0.0;
    const std::size_t step = std::max<std::size_t>(64, rmsWinSamples / 4);
    if (s1 - s0 <= rmsWinSamples)
        return computeRms(audio, s0, s1);
    double lowest = computeRms(audio, s0, s0 + rmsWinSamples);
    for (std::size_t pos = s0 + step; pos + rmsWinSamples <= s1; pos += step)
        lowest = std::min(lowest, computeRms(audio, pos, pos + rmsWinSamples));
    lowest = std::min(lowest, computeRms(audio, s1 - rmsWinSamples, s1));
    return lowest;
}

// Measures the steepest upward short-time RMS jump across [startSec, endSec].
double maxPositiveRmsStepDb(std::span<const float> audio,
                            double startSec,
                            double endSec,
                            std::size_t rmsWinSamples) noexcept
{
    const std::size_t s0 = secToSampleClamped(startSec, audio.size());
    const std::size_t s1 = secToSampleClamped(endSec, audio.size());
    if (s1 <= s0 + rmsWinSamples)
        return 0.0;
    const std::size_t hop = 128; // 2.67 ms
    const std::size_t stride = std::max<std::size_t>(1, rmsWinSamples / hop);

    std::vector<double> env;
    env.reserve((s1 - s0) / hop + 1);
    for (std::size_t pos = s0; pos + rmsWinSamples <= s1; pos += hop)
        env.push_back(computeRms(audio, pos, pos + rmsWinSamples));

    double maxStepDb = 0.0;
    for (std::size_t i = stride; i < env.size(); ++i) {
        const double prev = std::max(env[i - stride], kFloorLinear);
        const double curr = std::max(env[i], kFloorLinear);
        if (curr > prev)
            maxStepDb = std::max(maxStepDb, 20.0 * std::log10(curr / prev));
    }
    return maxStepDb;
}

struct EndpointCheck {
    bool ok = false;
    std::size_t lastSrcIdx = 0;
    std::size_t firstDstIdx = 0;
    double srcBodySec = 0.0;
    double dstBodySec = 0.0;
};

EndpointCheck verifyEndpoints(std::span<const ContourPoint> contour,
                              const NoteObservation& src,
                              const NoteObservation& dst,
                              double pSrc,
                              double pDst)
{
    EndpointCheck res;
    if (contour.size() < 6)
        return res;

    const double totalSt = std::abs(pDst - pSrc);
    const double dir = (pDst > pSrc) ? 1.0 : -1.0;
    const double uOf = 1.0 / std::max(totalSt, 0.5);

    const double srcSearchEnd = std::max(src.offsetSec, dst.onsetSec) + 0.025;
    const double dstSearchStart = std::min(src.offsetSec, dst.onsetSec) - 0.020;

    std::vector<double> srcClarities;
    std::vector<double> dstClarities;
    std::vector<std::size_t> srcMatchIndices;
    std::vector<std::size_t> dstMatchIndices;

    for (std::size_t i = 0; i < contour.size(); ++i) {
        const auto& c = contour[i];
        if (!c.pitched || c.rmsDb < kMinEndpointRmsDb)
            continue;
        const double errSrc = std::abs(c.midi - pSrc);
        const double errDst = std::abs(c.midi - pDst);

        if (c.timeSec >= src.onsetSec && c.timeSec <= srcSearchEnd &&
            errSrc <= kEndpointPitchToleranceSt && errSrc < errDst) {
            srcClarities.push_back(static_cast<double>(c.clarity));
            srcMatchIndices.push_back(i);
        }
        if (c.timeSec >= dstSearchStart && c.timeSec <= dst.offsetSec &&
            errDst <= kEndpointPitchToleranceSt && errDst < errSrc) {
            dstClarities.push_back(static_cast<double>(c.clarity));
            dstMatchIndices.push_back(i);
        }
    }

    if (srcMatchIndices.size() < 3 || dstMatchIndices.size() < 3)
        return res;
    if (medianOf(srcClarities) < static_cast<double>(kMinEndpointClarity) ||
        medianOf(dstClarities) < static_cast<double>(kMinEndpointClarity))
        return res;

    // Find the first settled destination frame (at least 2 of 3 consecutive frames near dst).
    std::size_t firstDst = contour.size();
    for (std::size_t idx : dstMatchIndices) {
        if (contour[idx].timeSec < dst.onsetSec - 0.025)
            continue;
        int nearbyMatches = 0;
        for (std::size_t j = idx; j < std::min(contour.size(), idx + 4); ++j) {
            if (contour[j].pitched && std::abs(contour[j].midi - pDst) <= kEndpointPitchToleranceSt)
                ++nearbyMatches;
        }
        if (nearbyMatches >= 2) {
            firstDst = idx;
            break;
        }
    }
    if (firstDst == contour.size())
        return res;

    // Walk backward from firstDst to find the last frame still near src (u <= 0.18).
    std::size_t lastSrc = contour.size();
    for (std::size_t i = firstDst; i-- > 0;) {
        const auto& c = contour[i];
        if (!c.pitched || c.rmsDb < kMinEndpointRmsDb)
            continue;
        const double u = dir * (c.midi - pSrc) * uOf;
        if (u <= 0.18 && std::abs(c.midi - pSrc) <= kEndpointPitchToleranceSt &&
            c.timeSec >= src.onsetSec) {
            lastSrc = i;
            break;
        }
    }
    if (lastSrc == contour.size() || lastSrc >= firstDst)
        return res;

    // Choose representative steady body centers for spectral purity & brightness.
    std::size_t srcBodyCount = 0;
    for (std::size_t idx : srcMatchIndices) {
        if (idx <= lastSrc)
            ++srcBodyCount;
    }
    if (srcBodyCount < 2)
        return res;

    const std::size_t srcRepIdx = srcMatchIndices[srcBodyCount / 2];
    const std::size_t dstRepIdx = dstMatchIndices[std::min(dstMatchIndices.size() - 1,
                                                           dstMatchIndices.size() / 2)];

    res.ok = true;
    res.lastSrcIdx = lastSrc;
    res.firstDstIdx = firstDst;
    res.srcBodySec = contour[srcRepIdx].timeSec;
    res.dstBodySec = std::max(contour[dstRepIdx].timeSec, dst.onsetSec + 0.025);
    return res;
}

struct HfWindowStats {
    double preMedian = kFloorPower;
    double atkPeak = kFloorPower;
    double postMedian = kFloorPower;
    double atkMaxFlatness = 0.0;
};

HfWindowStats summarizeFastHf(std::span<const FastFrameMetrics> frames,
                              double boundarySec,
                              double preStartSec,
                              double postEndSec)
{
    HfWindowStats s;
    std::vector<double> preVals;
    std::vector<double> postVals;
    double refTotalPower = 0.0;
    const double preLo = std::min(preStartSec, boundarySec - 0.012);
    const double preHi = boundarySec - 0.010;
    const double atkLo = boundarySec - 0.002;
    const double atkHi = boundarySec + 0.025;
    const double postLo = boundarySec + 0.030;
    const double postHi = std::max(postLo + 0.025, postEndSec);

    for (const auto& f : frames) {
        if (f.timeSec >= preLo && f.timeSec <= preHi) {
            preVals.push_back(f.hfPower);
            refTotalPower = std::max(refTotalPower, f.totalPower);
        }
        if (f.timeSec >= atkLo && f.timeSec <= atkHi) {
            s.atkPeak = std::max(s.atkPeak, f.hfPower);
            s.atkMaxFlatness = std::max(s.atkMaxFlatness, f.hfFlatness);
            refTotalPower = std::max(refTotalPower, f.totalPower);
        }
        if (f.timeSec >= postLo && f.timeSec <= postHi) {
            postVals.push_back(f.hfPower);
            refTotalPower = std::max(refTotalPower, f.totalPower);
        }
    }

    // Floor HF power at -27 dB relative to the note's total power so an empty
    // high band on warm/low strings cannot inflate ratios on negligible leakage.
    const double hfFloor = std::max(kFloorPower, 0.002 * refTotalPower);
    s.atkPeak = std::max(s.atkPeak, hfFloor);
    s.preMedian = preVals.empty() ? hfFloor : std::max(medianOf(std::move(preVals)), hfFloor);
    s.postMedian = postVals.empty() ? hfFloor : std::max(medianOf(std::move(postVals)), hfFloor);
    return s;
}

bool detectSlide(std::span<const float> audio,
                 const TranscribedNote& srcTn,
                 const TranscribedNote& dstTn,
                 std::span<const ContourPoint> contour,
                 const EndpointCheck& ep,
                 std::span<const FastFrameMetrics> fastHf,
                 std::size_t rmsWinSamples,
                 double pSrc,
                 double pDst,
                 double& outGlideSec,
                 double& outInteriorSec)
{
    const int srcFret = srcTn.position.fret;
    const int dstFret = dstTn.position.fret;
    const int absFrets = std::abs(dstFret - srcFret);

    const double tLeave = contour[ep.lastSrcIdx].timeSec;
    const double tArrive = contour[ep.firstDstIdx].timeSec;
    const double glideSec = tArrive - tLeave;
    outGlideSec = glideSec;

    const double totalSt = std::abs(pDst - pSrc);
    const double dir = (pDst > pSrc) ? 1.0 : -1.0;
    const double loCorridor = std::min(pSrc, pDst) - 0.45;
    const double hiCorridor = std::max(pSrc, pDst) + 0.45;

    // Interior band strictly separated from both endpoints.
    const double marginSt = std::min(0.35, 0.22 * totalSt);
    const double uLo = marginSt / totalSt;
    const double uHi = 1.0 - uLo;

    std::size_t spanFrames = 0;
    std::size_t validCorridorFrames = 0;
    std::size_t interiorFrames = 0;
    double minInteriorU = 1.0;
    double maxInteriorU = 0.0;

    std::vector<double> ts;
    std::vector<double> us;
    std::vector<double> interiorClarities;

    for (std::size_t i = ep.lastSrcIdx; i <= ep.firstDstIdx; ++i) {
        const auto& c = contour[i];
        ++spanFrames;
        if (!c.pitched || c.clarity < kMinGlideClarity || c.rmsDb < kMinTransitionRmsDb)
            continue;
        if (c.midi < loCorridor || c.midi > hiCorridor)
            continue;
        ++validCorridorFrames;
        const double u = dir * (c.midi - pSrc) / totalSt;
        ts.push_back(c.timeSec - tLeave);
        us.push_back(u);

        if (u >= uLo && u <= uHi) {
            ++interiorFrames;
            minInteriorU = std::min(minInteriorU, u);
            maxInteriorU = std::max(maxInteriorU, u);
            interiorClarities.push_back(static_cast<double>(c.clarity));
        }
    }

    const double interiorSec = static_cast<double>(interiorFrames) * kContourHopSec;
    outInteriorSec = interiorSec;

    // Physical invariant: a slide requires fretting contact at both ends.
    if (srcFret < 1 || dstFret < 1 || absFrets < 1 || absFrets > kMaxSlideFrets)
        return false;

    if (glideSec < kMinSlideGlideSec || glideSec > kMaxSlideGlideSec)
        return false;

    // Require arrival near the destination note (not deep inside the middle of dst).
    if (tArrive > dstTn.note.onsetSec + 0.220 || tLeave < srcTn.note.onsetSec)
        return false;

    if (spanFrames < 6 || ts.size() < 6)
        return false;

    const double coverage = static_cast<double>(validCorridorFrames) / static_cast<double>(spanFrames);
    if (coverage < kMinSlideValidCoverage)
        return false;

    const double reqInteriorSec = (absFrets == 1) ? kMinSingleSemitoneInteriorSec : kMinSlideInteriorSec;
    if (interiorSec < reqInteriorSec)
        return false;

    // Verify genuine traversal across the intervening pitch space (not static hovering).
    const double interiorUSpan = maxInteriorU - minInteriorU;
    if (absFrets == 1) {
        if (interiorUSpan < 0.28 || medianOf(interiorClarities) < 0.76)
            return false;
    } else {
        if (interiorUSpan < 0.35 || interiorUSpan * totalSt < 0.65)
            return false;
    }

    // Monotonicity & directional progression checks. A 3-point median (~8 ms)
    // suppresses 1-frame spectral-reassignment overshoot at discrete fret-wire
    // steps during staircase slides while preserving genuine pitch reversals.
    std::vector<double> smoothU = us;
    for (std::size_t i = 1; i + 1 < us.size(); ++i) {
        double a = us[i - 1];
        double b = us[i];
        double c = us[i + 1];
        if (a > b)
            std::swap(a, b);
        if (b > c)
            std::swap(b, c);
        if (a > b)
            std::swap(a, b);
        smoothU[i] = b;
    }

    const double pearsonR = computePearsonR(ts, smoothU);
    const double reqR = (absFrets == 1) ? kMinSlideSingleSemitonePearsonR : kMinSlidePearsonR;
    if (pearsonR < reqR)
        return false;

    double forwardMove = 0.0;
    double totalMove = 0.0;
    double peakU = smoothU.front();
    double maxReversalSt = 0.0;
    for (std::size_t i = 1; i < smoothU.size(); ++i) {
        const double step = smoothU[i] - smoothU[i - 1];
        if (step > 0.0)
            forwardMove += step;
        totalMove += std::abs(step);
        if (smoothU[i] > peakU)
            peakU = smoothU[i];
        else
            maxReversalSt = std::max(maxReversalSt, (peakU - smoothU[i]) * totalSt);
    }

    if (totalMove <= 1.0e-6 || (forwardMove / totalMove) < kMinSlideMonotonicRatio)
        return false;
    if (maxReversalSt > kMaxSlideReversalSt)
        return false;

    // Continuous energy across the slide (no silence/mute gap).
    const double preRms = computeRms(
        audio,
        secToSampleClamped(std::max(srcTn.note.onsetSec, tLeave - 0.040), audio.size()),
        secToSampleClamped(tLeave, audio.size()));
    const double postRms = computeRms(
        audio,
        secToSampleClamped(tArrive, audio.size()),
        secToSampleClamped(std::min(dstTn.note.offsetSec, tArrive + 0.060), audio.size()));
    const double minGlideRms = minWindowRms(audio, tLeave, tArrive, rmsWinSamples);
    const double refRms = std::min(preRms, postRms);
    if (refRms <= kFloorLinear || linearToDb(minGlideRms) < kMinTransitionRmsDb)
        return false;
    if (20.0 * std::log10(std::max(minGlideRms, kFloorLinear) / refRms) < -12.0)
        return false;

    // Reject a re-picked arrival at the destination note.
    const double lateGlideStart = std::max(tLeave, tArrive - 0.035);
    const double lateGlideRms = computeRms(
        audio,
        secToSampleClamped(lateGlideStart, audio.size()),
        secToSampleClamped(tArrive, audio.size()));
    const double arrivalPeakRms = peakWindowRms(
        audio,
        tArrive,
        std::min(dstTn.note.offsetSec, tArrive + 0.055),
        rmsWinSamples);
    const double arrivalJumpVsLateDb = 20.0 * std::log10(
        std::max(arrivalPeakRms, kFloorLinear) / std::max(lateGlideRms, kFloorLinear));
    const double arrivalJumpVsPreDb = 20.0 * std::log10(
        std::max(arrivalPeakRms, kFloorLinear) / std::max(preRms, kFloorLinear));
    if (arrivalJumpVsLateDb > kMaxSlideRePickJumpDb || arrivalJumpVsPreDb > kMaxSlideRePickJumpDb)
        return false;

    const auto hfArrival = summarizeFastHf(
        fastHf,
        tArrive,
        std::max(tLeave, tArrive - 0.045),
        std::min(dstTn.note.offsetSec, tArrive + 0.080));
    const double arrivalHfTransientDb = powerRatioToDb(hfArrival.atkPeak, hfArrival.postMedian);
    if (arrivalHfTransientDb > kMaxSlideArrivalHfTransientDb && hfArrival.atkMaxFlatness > 0.25)
        return false;

    return true;
}

bool detectHammerOrPullOff(TransitionAnalysisContext& ctx,
                           std::span<const float> audio,
                           const TranscribedNote& srcTn,
                           const TranscribedNote& dstTn,
                           const NoteObservation& anchorNote,
                           std::span<const ContourPoint> contour,
                           const EndpointCheck& ep,
                           std::span<const FastFrameMetrics> fastHf,
                           std::size_t rmsWinSamples,
                           double glideSec,
                           double interiorSec,
                           const SpectralSummary& srcSpec,
                           const SpectralSummary& dstSpec)
{
    const int fretDelta = dstTn.position.fret - srcTn.position.fret;
    const int absFrets = std::abs(fretDelta);
    if (absFrets < 1 || absFrets > kMaxHammerPullFrets)
        return false;

    const bool isHammer = (fretDelta > 0);
    const double gapSec = dstTn.note.onsetSec - srcTn.note.offsetSec;
    if (gapSec < kMinGapSec || gapSec > kMaxHammerPullGapSec)
        return false;

    // Must be a crisp discrete pitch step — abstain on ambiguous partial glides.
    if (glideSec > kMaxDiscreteTransitionSec || interiorSec > kMaxDiscreteInteriorSec)
        return false;

    // The pitch transition must occur right at dst.onsetSec.
    const double transitionCenterSec = 0.5 * (contour[ep.lastSrcIdx].timeSec + contour[ep.firstDstIdx].timeSec);
    if (std::abs(transitionCenterSec - dstTn.note.onsetSec) > 0.030)
        return false;

    const double boundarySec = dstTn.note.onsetSec;

    // 1. Pre-transition tail & post-transition body RMS + no mute/release trough.
    const double preStartSec = std::max(srcTn.note.onsetSec + 0.015, boundarySec - 0.045);
    const double preEndSec = std::max(preStartSec + 0.010, boundarySec - 0.008);
    const double rmsPre = computeRms(
        audio,
        secToSampleClamped(preStartSec, audio.size()),
        secToSampleClamped(preEndSec, audio.size()));

    const double postStartSec = boundarySec + 0.015;
    const double postEndSec = std::min(dstTn.note.offsetSec, boundarySec + 0.085);
    const double rmsPost = computeRms(
        audio,
        secToSampleClamped(postStartSec, audio.size()),
        secToSampleClamped(postEndSec, audio.size()));

    if (rmsPre <= kFloorLinear || rmsPost <= kFloorLinear)
        return false;

    const double minBoundRms = minWindowRms(
        audio,
        std::max(srcTn.note.onsetSec, boundarySec - 0.028),
        std::min(dstTn.note.offsetSec, boundarySec + 0.016),
        rmsWinSamples);
    if (linearToDb(minBoundRms) < kMinTransitionRmsDb)
        return false;
    if (minBoundRms < kMinLegatoBoundaryRatio * std::min(rmsPre, rmsPost))
        return false;

    // 2. Amplitude continuity: legato notes do not surge above the decaying tail
    //    or reset back to the level of the picked phrase anchor.
    const double rmsPeakPost = peakWindowRms(
        audio,
        boundarySec,
        std::min(dstTn.note.offsetSec, boundarySec + 0.055),
        rmsWinSamples);
    const double energyJumpDb = 20.0 * std::log10(
        std::max(rmsPeakPost, kFloorLinear) / std::max(rmsPre, kFloorLinear));
    const double maxJumpDb = isHammer ? kMaxHammerEnergyJumpDb : kMaxPullOffEnergyJumpDb;
    if (energyJumpDb > maxJumpDb)
        return false;

    const double rmsPeakAnchor = peakWindowRms(
        audio,
        anchorNote.onsetSec,
        std::min(anchorNote.offsetSec, anchorNote.onsetSec + 0.055),
        rmsWinSamples);
    const double maxAnchorRatio = isHammer ? kMaxHammerAnchorRatio : kMaxPullOffAnchorRatio;
    if (rmsPeakAnchor > kFloorLinear && rmsPeakPost > maxAnchorRatio * rmsPeakAnchor)
        return false;

    const double stepDb = maxPositiveRmsStepDb(
        audio,
        std::max(srcTn.note.onsetSec, boundarySec - 0.025),
        std::min(dstTn.note.offsetSec, boundarySec + 0.035),
        rmsWinSamples);
    const double maxStepDb = isHammer ? kMaxHammerStepDb : kMaxPullOffStepDb;
    if (stepDb > maxStepDb)
        return false;

    // 3. Broadband & high-frequency pick-transient rejection.
    //    A decaying string naturally has atk > post, so require peak prominence
    //    above BOTH pre and post (or any upward HF rise over pre) to flag a pick.
    const auto hf = summarizeFastHf(fastHf, boundarySec, preStartSec, postEndSec);
    const double hfTransientDb = powerRatioToDb(hf.atkPeak, hf.postMedian);
    const double hfRiseDb = powerRatioToDb(hf.atkPeak, hf.preMedian);
    const double hfBurstDb = std::min(hfRiseDb, hfTransientDb);
    const double maxHfTransientDb = isHammer ? kMaxHammerHfTransientDb : kMaxPullOffHfTransientDb;
    const double maxHfRiseDb = isHammer ? kMaxHammerHfRiseDb : kMaxPullOffHfRiseDb;
    if (hfRiseDb > maxHfRiseDb || hfBurstDb > maxHfTransientDb)
        return false;
    if (hf.atkMaxFlatness > kMaxLegatoHfFlatness)
        return false;

    const double nonHarmRatio = measureNonHarmonicAttackRatio(
        ctx, audio, boundarySec, srcTn.note.pitchHz, dstTn.note.pitchHz);
    if (nonHarmRatio > kMaxLegatoNonHarmRatio)
        return false;

    // 4. Harmonic-order brightness: reject fresh bright-pluck re-excitation.
    //    Check both the settled body and the immediate attack window.
    const double dstAttackCenterSec = std::min(dstTn.note.offsetSec - 0.015, boundarySec + 0.022);
    const auto dstAttackSpec = analyzeSteadySpectrum(
        ctx, audio, std::max(boundarySec + 0.012, dstAttackCenterSec), dstTn.note.pitchHz);
    const double dstBrightness = dstAttackSpec.valid
        ? std::max(dstSpec.brightnessDb, dstAttackSpec.brightnessDb)
        : dstSpec.brightnessDb;
    if (dstBrightness - srcSpec.brightnessDb > kMaxLegatoBrightnessRiseDb)
        return false;

    return true;
}

} // namespace

std::vector<std::string> detectTechniques(std::span<const float> mono48k,
                                          std::span<const TranscribedNote> notes)
{
    std::vector<std::string> result(notes.size());
    if (notes.size() < 2 || mono48k.size() < kSpecWindowSize)
        return result;

    const double audioDurationSec = static_cast<double>(mono48k.size()) / kSampleRate;

    // Work in chronological onset order while writing results back to original indices.
    std::vector<std::size_t> order(notes.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const double ta = std::isfinite(notes[a].note.onsetSec) ? notes[a].note.onsetSec : 0.0;
        const double tb = std::isfinite(notes[b].note.onsetSec) ? notes[b].note.onsetSec : 0.0;
        return ta < tb;
    });

    TransitionAnalysisContext ctx;
    std::size_t phraseAnchorIdx = order[0];

    for (std::size_t pos = 0; pos + 1 < order.size(); ++pos) {
        const std::size_t srcIdx = order[pos];
        const std::size_t dstIdx = order[pos + 1];
        const auto& srcTn = notes[srcIdx];
        const auto& dstTn = notes[dstIdx];

        const bool prevWasLegato = (pos > 0 && !result[order[pos - 1]].empty());
        if (!prevWasLegato)
            phraseAnchorIdx = srcIdx;

        if (!isValidNote(srcTn, audioDurationSec) || !isValidNote(dstTn, audioDurationSec))
            continue;

        // Same string, distinct fret, monotonic pitch agreement.
        if (srcTn.position.stringNumber != dstTn.position.stringNumber)
            continue;
        const int fretDelta = dstTn.position.fret - srcTn.position.fret;
        if (fretDelta == 0)
            continue;

        const double pSrc = hzToMidi(srcTn.note.pitchHz);
        const double pDst = hzToMidi(dstTn.note.pitchHz);
        const double semitoneDelta = pDst - pSrc;
        if (semitoneDelta * static_cast<double>(fretDelta) <= 0.0)
            continue;
        if (std::abs(semitoneDelta) < 0.70 ||
            std::abs(semitoneDelta - static_cast<double>(fretDelta)) > kPitchDirectionToleranceSt)
            continue;

        const double elapsedSec = dstTn.note.onsetSec - srcTn.note.onsetSec;
        const double gapSec = dstTn.note.onsetSec - srcTn.note.offsetSec;
        if (elapsedSec < kMinElapsedSec || gapSec < kMinGapSec || gapSec > kMaxSlideGapSec)
            continue;

        // Strict monophonic isolation in the solved note stream.
        if (!isMonophonicTransition(notes, order, pos))
            continue;

        // Bound the transition scan window cleanly without crossing outside [src, dst].
        const double scanStartSec = std::max(
            srcTn.note.onsetSec,
            std::min(srcTn.note.offsetSec, dstTn.note.onsetSec) - 0.350);
        const double scanEndSec = std::min(
            dstTn.note.offsetSec,
            std::max(srcTn.note.offsetSec, dstTn.note.onsetSec) + 0.250);
        if (scanEndSec - scanStartSec < 0.060)
            continue;

        const std::size_t checkStart = secToSampleClamped(
            std::max(0.0, std::min(notes[phraseAnchorIdx].note.onsetSec, scanStartSec) - 0.050),
            mono48k.size());
        const std::size_t checkEnd = secToSampleClamped(
            std::min(audioDurationSec, scanEndSec + 0.050),
            mono48k.size());
        if (!hasFiniteSamples(mono48k, checkStart, checkEnd))
            continue;

        const double minPitchHz = std::min(srcTn.note.pitchHz, dstTn.note.pitchHz);
        const double maxPitchHz = std::max(srcTn.note.pitchHz, dstTn.note.pitchHz);
        const std::size_t rmsWinSamples = periodMatchedRmsWindow(minPitchHz);

        const auto contour = extractPitchContour(
            ctx.tracker, mono48k, scanStartSec, scanEndSec, minPitchHz);
        const auto ep = verifyEndpoints(contour, srcTn.note, dstTn.note, pSrc, pDst);
        if (!ep.ok)
            continue;

        // Audio-level monophonic purity on both endpoints (rejects untranscribed
        // ringing strings and low-SNR noisy recordings).
        const auto srcSpec = analyzeSteadySpectrum(ctx, mono48k, ep.srcBodySec, srcTn.note.pitchHz);
        const auto dstSpec = analyzeSteadySpectrum(ctx, mono48k, ep.dstBodySec, dstTn.note.pitchHz);
        if (!srcSpec.valid || !dstSpec.valid)
            continue;
        if (srcSpec.harmonicRatio < kMinHarmonicPurity || dstSpec.harmonicRatio < kMinHarmonicPurity)
            continue;

        const auto fastHf = analyzeFastHighFreq(
            ctx, mono48k, scanStartSec, scanEndSec, maxPitchHz);

        double glideSec = 0.0;
        double interiorSec = 0.0;
        if (detectSlide(mono48k, srcTn, dstTn, contour, ep, fastHf, rmsWinSamples,
                        pSrc, pDst, glideSec, interiorSec)) {
            result[srcIdx] = (fretDelta > 0) ? "/" : "\\";
            continue;
        }

        const auto& anchorNote = isValidNote(notes[phraseAnchorIdx], audioDurationSec)
            ? notes[phraseAnchorIdx].note
            : srcTn.note;
        if (detectHammerOrPullOff(ctx, mono48k, srcTn, dstTn, anchorNote, contour, ep,
                                  fastHf, rmsWinSamples, glideSec, interiorSec,
                                  srcSpec, dstSpec)) {
            result[srcIdx] = (fretDelta > 0) ? "h" : "p";
        }
    }

    return result;
}

} // namespace choralim::core
