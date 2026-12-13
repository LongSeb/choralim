// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/calibration_analyzer.hpp"
#include "choralim/core/fft.hpp"
#include "choralim/core/pitch_tracker.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <vector>

namespace choralim::core {

namespace {

constexpr float kFloorDb = -120.0f;
constexpr float kClipLimitDbfs = -0.5f;
constexpr float kMinPluckSnrDb = 18.0f;
constexpr double kMaxCentsFromTarget = 45.0;
constexpr double kMinFletcherB = 1.0e-6;
constexpr double kMaxFletcherB = 5.0e-3;
constexpr int kMaxHarmonics = 16;
constexpr double kMinPartialSnrForIrlsDb = 12.0;
constexpr double kSnrWeightCapDb = 70.0;

float linearToDb(double linear) noexcept
{
    if (!std::isfinite(linear) || linear <= 1.0e-6)
        return kFloorDb;
    return std::max(kFloorDb, static_cast<float>(20.0 * std::log10(linear)));
}

double dbToLinear(double db) noexcept
{
    return std::pow(10.0, db / 20.0);
}

double computeMedian(std::vector<double> values)
{
    if (values.empty())
        return 0.0;
    const std::size_t mid = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid), values.end());
    double med = values[mid];
    if ((values.size() & 1U) == 0U) {
        const auto maxLower = std::max_element(
            values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid));
        med = 0.5 * (med + *maxLower);
    }
    return med;
}

std::size_t nextPowerOfTwo(std::size_t n) noexcept
{
    std::size_t p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

std::size_t prevPowerOfTwo(std::size_t n) noexcept
{
    if (n == 0)
        return 0;
    std::size_t p = 1;
    while ((p << 1) <= n)
        p <<= 1;
    return p;
}

std::vector<double> makeHannWindow(std::size_t length)
{
    std::vector<double> w(length, 0.0);
    if (length == 0)
        return w;
    if (length == 1) {
        w[0] = 1.0;
        return w;
    }
    const double alpha = (2.0 * std::numbers::pi) / static_cast<double>(length - 1);
    for (std::size_t i = 0; i < length; ++i)
        w[i] = 0.5 * (1.0 - std::cos(alpha * static_cast<double>(i)));
    return w;
}

/// Computes single-frequency RMS amplitude via Hann-windowed exact DFT.
double measureToneRms(
    std::span<const float> samples,
    double dcOffset,
    double sampleRate,
    double freqHz) noexcept
{
    const std::size_t n = samples.size();
    if (n < 8 || freqHz <= 0.0 || freqHz >= 0.5 * sampleRate)
        return 0.0;

    const double omega = (2.0 * std::numbers::pi * freqHz) / sampleRate;
    const double winAlpha = (2.0 * std::numbers::pi) / static_cast<double>(n - 1);
    double re = 0.0;
    double im = 0.0;
    double winSum = 0.0;

    for (std::size_t i = 0; i < n; ++i) {
        const double w = 0.5 * (1.0 - std::cos(winAlpha * static_cast<double>(i)));
        const double x = (static_cast<double>(samples[i]) - dcOffset) * w;
        const double angle = omega * static_cast<double>(i);
        re += x * std::cos(angle);
        im -= x * std::sin(angle);
        winSum += w;
    }

    if (winSum <= 0.0)
        return 0.0;
    const double mag = std::hypot(re, im);
    return (std::numbers::sqrt2 * mag) / winSum;
}

struct WeightedLineFit {
    double beta0 = 0.0;
    double beta1 = 0.0;
    double sxx = 0.0;
    bool valid = false;
};

WeightedLineFit solveWeightedLine(
    const std::vector<double>& x,
    const std::vector<double>& y,
    const std::vector<double>& w)
{
    WeightedLineFit fit;
    const std::size_t m = x.size();
    if (m < 2 || y.size() != m || w.size() != m)
        return fit;

    double sumW = 0.0;
    double sumWx = 0.0;
    double sumWy = 0.0;
    for (std::size_t i = 0; i < m; ++i) {
        if (w[i] <= 0.0)
            continue;
        sumW += w[i];
        sumWx += w[i] * x[i];
        sumWy += w[i] * y[i];
    }
    if (sumW <= 1.0e-18)
        return fit;

    const double meanX = sumWx / sumW;
    const double meanY = sumWy / sumW;
    double sxx = 0.0;
    double sxy = 0.0;
    for (std::size_t i = 0; i < m; ++i) {
        if (w[i] <= 0.0)
            continue;
        const double dx = x[i] - meanX;
        const double dy = y[i] - meanY;
        sxx += w[i] * dx * dx;
        sxy += w[i] * dx * dy;
    }

    fit.sxx = sxx;
    if (sxx <= 1.0e-18) {
        fit.beta1 = 0.0;
        fit.beta0 = meanY;
    } else {
        fit.beta1 = sxy / sxx;
        fit.beta0 = meanY - fit.beta1 * meanX;
    }
    fit.valid = std::isfinite(fit.beta0) && std::isfinite(fit.beta1);
    return fit;
}

std::size_t detectOnsetIndex(
    std::span<const float> samples,
    double sampleRate,
    float noiseFloorDbfs)
{
    const std::size_t n = samples.size();
    const std::size_t envWin = std::max<std::size_t>(16, static_cast<std::size_t>(std::round(0.002 * sampleRate)));
    const std::size_t envHop = std::max<std::size_t>(8, static_cast<std::size_t>(std::round(0.001 * sampleRate)));
    if (n <= envWin)
        return 0;

    const std::size_t scanLimit = std::min(n, static_cast<std::size_t>(std::round(0.5 * sampleRate)));
    if (scanLimit <= envWin)
        return 0;

    std::vector<double> env;
    env.reserve((scanLimit - envWin) / envHop + 2);
    double envPeak = 0.0;
    std::size_t envPeakFrame = 0;

    for (std::size_t pos = 0; pos + envWin <= scanLimit; pos += envHop) {
        double sq = 0.0;
        for (std::size_t i = 0; i < envWin; ++i) {
            const double v = static_cast<double>(samples[pos + i]);
            sq += v * v;
        }
        const double rms = std::sqrt(sq / static_cast<double>(envWin));
        if (rms > envPeak) {
            envPeak = rms;
            envPeakFrame = env.size();
        }
        env.push_back(rms);
    }

    if (env.empty() || envPeak <= 1.0e-6)
        return 0;

    // Locate earliest frame reaching near peak (handles steady synthetic tones cleanly).
    for (std::size_t i = 0; i < env.size(); ++i) {
        if (env[i] >= 0.95 * envPeak) {
            envPeakFrame = i;
            break;
        }
    }

    const double noiseLinear = dbToLinear(static_cast<double>(noiseFloorDbfs));
    const double onsetThresh = std::max(0.05 * envPeak, 3.0 * noiseLinear);
    if (env[0] >= onsetThresh)
        return 0;

    const std::size_t maxLookbackFrames =
        static_cast<std::size_t>(std::round((0.080 * sampleRate) / static_cast<double>(envHop)));
    const std::size_t minFrame = (envPeakFrame > maxLookbackFrames) ? (envPeakFrame - maxLookbackFrames) : 0;

    std::size_t onsetFrame = minFrame;
    for (std::size_t f = envPeakFrame; f > minFrame; --f) {
        if (env[f - 1] < onsetThresh) {
            onsetFrame = f;
            break;
        }
    }

    return onsetFrame * envHop;
}

double measureAttackRiseMs(
    std::span<const float> samples,
    std::size_t onsetIdx,
    double sampleRate)
{
    const std::size_t n = samples.size();
    const std::size_t pre = static_cast<std::size_t>(std::round(0.004 * sampleRate));
    const std::size_t start = (onsetIdx > pre) ? (onsetIdx - pre) : 0;
    const std::size_t end = std::min(n, onsetIdx + static_cast<std::size_t>(std::round(0.060 * sampleRate)));
    const std::size_t envWin = std::max<std::size_t>(8, static_cast<std::size_t>(std::round(0.001 * sampleRate)));
    const std::size_t hop = std::max<std::size_t>(1, static_cast<std::size_t>(std::round(0.00025 * sampleRate)));

    if (end <= start + envWin)
        return 3.0;

    std::vector<double> env;
    env.reserve((end - start - envWin) / hop + 2);
    double peakVal = 0.0;
    std::size_t peakFrame = 0;

    for (std::size_t pos = start; pos + envWin <= end; pos += hop) {
        double sq = 0.0;
        for (std::size_t i = 0; i < envWin; ++i) {
            const double v = static_cast<double>(samples[pos + i]);
            sq += v * v;
        }
        const double rms = std::sqrt(sq / static_cast<double>(envWin));
        if (rms > peakVal) {
            peakVal = rms;
            peakFrame = env.size();
        }
        env.push_back(rms);
    }

    if (env.empty() || peakVal <= 1.0e-7)
        return 3.0;

    // Walk backward from peak to find 90% and 10% crossings.
    std::size_t idx90 = peakFrame;
    while (idx90 > 0 && env[idx90 - 1] >= 0.90 * peakVal)
        --idx90;

    std::size_t idx10 = idx90;
    while (idx10 > 0 && env[idx10] > 0.10 * peakVal)
        --idx10;

    const double riseSamples = static_cast<double>(idx90 - idx10) * static_cast<double>(hop);
    const double riseMs = (riseSamples * 1000.0) / sampleRate;
    return std::clamp(riseMs, 0.1, 50.0);
}

} // namespace

double CalibrationAnalyzer::analyzeAttackHfRatioDb(
    std::span<const float> samples,
    double sampleRate)
{
    if (!std::isfinite(sampleRate) || sampleRate < 1000.0)
        return -10.0;
    const auto atkSamples = static_cast<std::size_t>(std::min(
        static_cast<double>(samples.size()), std::round(0.015 * sampleRate)));
    if (atkSamples < 32)
        return -10.0;

    const std::size_t fftSize = std::max<std::size_t>(1024, nextPowerOfTwo(atkSamples));
    const Radix2Fft fft(fftSize);
    const std::vector<double> win = makeHannWindow(atkSamples);
    std::vector<std::complex<double>> buf(fftSize, {0.0, 0.0});
    for (std::size_t i = 0; i < atkSamples; ++i)
        buf[i] = {static_cast<double>(samples[i]) * win[i], 0.0};
    fft.forward(buf);

    const double binHz = sampleRate / static_cast<double>(fftSize);
    const double hfTop = std::min(10000.0, 0.48 * sampleRate);
    double eLow = 0.0;
    double eHigh = 0.0;

    for (std::size_t k = 1; k <= fftSize / 2; ++k) {
        const double f = static_cast<double>(k) * binHz;
        const double p = std::norm(buf[k]);
        if (f >= 80.0 && f < 2000.0)
            eLow += p;
        else if (f >= 2000.0 && f <= hfTop)
            eHigh += p;
    }

    const double ratioDb = 10.0 * std::log10(std::max(eHigh, 1.0e-18) / std::max(eLow, 1.0e-18));
    return std::clamp(ratioDb, -60.0, 20.0);
}

namespace {

void measurePartialDecays(
    std::span<const float> samples,
    std::size_t onsetIdx,
    double sampleRate,
    double f0Hz,
    std::vector<PartialMeasurement>& partials)
{
    if (partials.empty())
        return;

    const std::size_t startIdx = onsetIdx + static_cast<std::size_t>(std::round(0.060 * sampleRate));
    const std::size_t endIdx = std::min(
        samples.size(),
        onsetIdx + static_cast<std::size_t>(std::round(0.500 * sampleRate)));

    std::size_t winLen = (f0Hz < 120.0) ? 4096 : 2048;
    if (sampleRate > 64000.0)
        winLen *= 2;
    if (endIdx <= startIdx + winLen)
        return;

    const std::size_t hop = std::max<std::size_t>(512, winLen / 4);
    const std::size_t fftSize = winLen * 2;
    const Radix2Fft fft(fftSize);
    const std::vector<double> win = makeHannWindow(winLen);
    const double binHz = sampleRate / static_cast<double>(fftSize);

    std::vector<double> frameTimes;
    std::vector<std::vector<double>> partialLevelsDb(partials.size());
    std::vector<std::complex<double>> buf(fftSize);

    for (std::size_t pos = startIdx; pos + winLen <= endIdx; pos += hop) {
        for (std::size_t i = 0; i < winLen; ++i)
            buf[i] = {static_cast<double>(samples[pos + i]) * win[i], 0.0};
        for (std::size_t i = winLen; i < fftSize; ++i)
            buf[i] = {0.0, 0.0};
        fft.forward(buf);

        const double tCenter =
            (static_cast<double>(pos - onsetIdx) + 0.5 * static_cast<double>(winLen)) / sampleRate;
        frameTimes.push_back(tCenter);

        for (std::size_t p = 0; p < partials.size(); ++p) {
            const double f = partials[p].measuredHz;
            if (f <= 0.0 || f >= 0.49 * sampleRate) {
                partialLevelsDb[p].push_back(-120.0);
                continue;
            }
            const int centerBin = static_cast<int>(std::llround(f / binHz));
            const int lo = std::max(1, centerBin - 2);
            const int hi = std::min(static_cast<int>(fftSize / 2) - 1, centerBin + 2);
            double peakMag = 0.0;
            for (int k = lo; k <= hi; ++k)
                peakMag = std::max(peakMag, std::abs(buf[static_cast<std::size_t>(k)]));
            const double db = (peakMag > 1.0e-12) ? (20.0 * std::log10(peakMag)) : -120.0;
            partialLevelsDb[p].push_back(db);
        }
    }

    if (frameTimes.size() < 3)
        return;

    for (std::size_t p = 0; p < partials.size(); ++p) {
        const auto& levels = partialLevelsDb[p];
        const double maxLevel = *std::max_element(levels.begin(), levels.end());
        if (maxLevel <= -100.0)
            continue;

        // Only fit frames still well above the noise floor (within 30 dB of peak).
        const double floorCutoff = maxLevel - 30.0;
        std::vector<double> ts;
        std::vector<double> ls;
        std::vector<double> ws;
        for (std::size_t i = 0; i < frameTimes.size(); ++i) {
            if (levels[i] >= floorCutoff) {
                ts.push_back(frameTimes[i]);
                ls.push_back(levels[i]);
                ws.push_back(1.0);
            }
        }
        if (ts.size() < 3)
            continue;

        const WeightedLineFit fit = solveWeightedLine(ts, ls, ws);
        if (fit.valid)
            partials[p].decayDbPerS = std::clamp(-fit.beta1, 0.0, 120.0);
    }
}

double estimatePickupRatio(
    const std::vector<PartialMeasurement>& partials,
    double tiltIntercept,
    double tiltSlope)
{
    if (partials.size() < 4)
        return 0.14;

    const std::size_t m = partials.size();
    std::vector<double> u(m);
    std::vector<double> residuals(m);
    for (std::size_t i = 0; i < m; ++i) {
        const double n = static_cast<double>(partials[i].harmonicNumber);
        u[i] = std::log2(n);
        residuals[i] = partials[i].amplitudeRelDb - (tiltIntercept + tiltSlope * u[i]);
    }

    // Center residuals & check variance.
    double resMean = 0.0;
    for (double e : residuals)
        resMean += e;
    resMean /= static_cast<double>(m);

    double resNormSq = 0.0;
    for (double& e : residuals) {
        e -= resMean;
        resNormSq += e * e;
    }
    const double resStd = std::sqrt(resNormSq / static_cast<double>(m));
    if (resStd < 0.25)
        return 0.14;

    // Precompute mean and variance of u = log2(n) for exact detrending of comb template.
    double uMean = 0.0;
    for (double ui : u)
        uMean += ui;
    uMean /= static_cast<double>(m);

    double uVar = 0.0;
    for (double ui : u)
        uVar += (ui - uMean) * (ui - uMean);

    double bestR = 0.14;
    double bestCorr = -1.0;

    std::vector<double> g(m);
    constexpr double kMinR = 0.04;
    constexpr double kMaxR = 0.30;
    constexpr double kStepR = 0.002;
    const int numSteps = static_cast<int>(std::llround((kMaxR - kMinR) / kStepR));

    for (int step = 0; step <= numSteps; ++step) {
        const double r = kMinR + static_cast<double>(step) * kStepR;
        double gMean = 0.0;
        for (std::size_t i = 0; i < m; ++i) {
            const double n = static_cast<double>(partials[i].harmonicNumber);
            g[i] = std::log(std::abs(std::sin(n * std::numbers::pi * r)) + 1.0e-3);
            gMean += g[i];
        }
        gMean /= static_cast<double>(m);

        // Detrend g against u = log2(n) so comb slope does not alias into tilt.
        double covUg = 0.0;
        for (std::size_t i = 0; i < m; ++i)
            covUg += (u[i] - uMean) * (g[i] - gMean);
        const double gSlope = (uVar > 1.0e-12) ? (covUg / uVar) : 0.0;

        double dot = 0.0;
        double gNormSq = 0.0;
        for (std::size_t i = 0; i < m; ++i) {
            const double gd = (g[i] - gMean) - gSlope * (u[i] - uMean);
            dot += residuals[i] * gd;
            gNormSq += gd * gd;
        }

        if (gNormSq <= 1.0e-12)
            continue;

        const double corr = dot / std::sqrt(resNormSq * gNormSq);
        if (corr > bestCorr) {
            bestCorr = corr;
            bestR = r;
        }
    }

    return (bestCorr >= 0.20) ? bestR : 0.14;
}

} // namespace

NoiseFloorAnalysis CalibrationAnalyzer::analyzeNoiseFloor(
    std::span<const float> samples,
    double sampleRate)
{
    NoiseFloorAnalysis out;
    if (samples.empty() || !std::isfinite(sampleRate) || sampleRate < 1000.0)
        return out;

    double sum = 0.0;
    for (float s : samples)
        sum += static_cast<double>(s);
    const double dc = sum / static_cast<double>(samples.size());
    out.dcOffset = static_cast<float>(dc);

    double sumSq = 0.0;
    for (float s : samples) {
        const double v = static_cast<double>(s) - dc;
        sumSq += v * v;
    }
    const double rms = std::sqrt(sumSq / static_cast<double>(samples.size()));
    out.noiseFloorDbfs = std::min(0.0f, linearToDb(rms));

    // Compare odd harmonic mains series: 50/150/250 Hz vs 60/180/300 Hz.
    const double r50_1 = measureToneRms(samples, dc, sampleRate, 50.0);
    const double r50_3 = measureToneRms(samples, dc, sampleRate, 150.0);
    const double r50_5 = measureToneRms(samples, dc, sampleRate, 250.0);
    const double p50 = r50_1 * r50_1 + r50_3 * r50_3 + r50_5 * r50_5;

    const double r60_1 = measureToneRms(samples, dc, sampleRate, 60.0);
    const double r60_3 = measureToneRms(samples, dc, sampleRate, 180.0);
    const double r60_5 = measureToneRms(samples, dc, sampleRate, 300.0);
    const double p60 = r60_1 * r60_1 + r60_3 * r60_3 + r60_5 * r60_5;

    if (p50 > p60) {
        out.mainsHumHz = 50.0;
        out.mainsHumDbfs = std::min(0.0f, linearToDb(std::sqrt(p50)));
    } else {
        out.mainsHumHz = 60.0;
        out.mainsHumDbfs = std::min(0.0f, linearToDb(std::sqrt(p60)));
    }

    return out;
}

PluckAnalysisResult CalibrationAnalyzer::analyzePluck(
    std::span<const float> samples,
    double sampleRate,
    double targetF0Hz,
    float noiseFloorDbfs)
{
    PluckAnalysisResult result;

    if (samples.size() < 2048 || !std::isfinite(sampleRate) || sampleRate < 8000.0 ||
        !std::isfinite(targetF0Hz) || targetF0Hz <= 0.0) {
        result.rejectionReason = "too_quiet";
        return result;
    }

    // 1. Peak level & clipping gate.
    double peakLinear = 0.0;
    for (float s : samples)
        peakLinear = std::max(peakLinear, std::abs(static_cast<double>(s)));
    result.peakDb = linearToDb(peakLinear);

    if (result.peakDb >= kClipLimitDbfs) {
        result.rejectionReason = "clipping";
        return result;
    }

    // 2. Onset alignment & SNR gate.
    const std::size_t onsetIdx = detectOnsetIndex(samples, sampleRate, noiseFloorDbfs);
    const std::size_t rmsEnd = std::min(
        samples.size(),
        onsetIdx + static_cast<std::size_t>(std::round(0.250 * sampleRate)));
    const std::size_t rmsCount = (rmsEnd > onsetIdx) ? (rmsEnd - onsetIdx) : samples.size();
    double sigSumSq = 0.0;
    for (std::size_t i = onsetIdx; i < onsetIdx + rmsCount; ++i) {
        const double v = static_cast<double>(samples[i]);
        sigSumSq += v * v;
    }
    const double signalRms = std::sqrt(sigSumSq / static_cast<double>(rmsCount));
    const float signalRmsDb = linearToDb(signalRms);
    result.snrDb = signalRmsDb - noiseFloorDbfs;

    if (result.snrDb < kMinPluckSnrDb || signalRmsDb < PitchTracker::kSilenceThresholdDb) {
        result.rejectionReason = "too_quiet";
        return result;
    }

    // 3. Coarse pitch check via YIN (skipping initial 30 ms attack transient when possible).
    const std::size_t skip30ms = static_cast<std::size_t>(std::round(0.030 * sampleRate));
    // Long enough for YIN to reach half the target (and 20 Hz strings) at any rate.
    const std::size_t desiredPitchWin = std::max<std::size_t>(
        (sampleRate > 64000.0) ? 8192 : 4096,
        PitchTracker::minFrameSizeFor(0.5 * targetF0Hz, sampleRate));
    std::size_t pitchStart = onsetIdx;
    if (onsetIdx + skip30ms + 2048 <= samples.size())
        pitchStart = onsetIdx + skip30ms;
    const std::size_t pitchLen = std::min(samples.size() - pitchStart, desiredPitchWin);

    const PitchTracker tracker(sampleRate);
    const PitchEstimate pitchEst = tracker.analyzeFrame(samples.subspan(pitchStart, pitchLen), targetF0Hz);
    if (!pitchEst.valid) {
        result.rejectionReason = "low_clarity";
        return result;
    }

    result.f0Hz = pitchEst.frequencyHz;
    result.centsFromTarget = 1200.0 * std::log2(pitchEst.frequencyHz / targetF0Hz);
    if (std::abs(result.centsFromTarget) > kMaxCentsFromTarget) {
        result.rejectionReason = "out_of_tune";
        return result;
    }

    // 4. Phase-reassigned STFT across [40 ms, 240 ms] post-onset.
    std::size_t winLen = (targetF0Hz < 120.0) ? 8192 : 4096;
    if (sampleRate > 64000.0)
        winLen *= 2;
    const std::size_t availPostOnset = samples.size() - onsetIdx;
    if (availPostOnset < winLen)
        winLen = std::max<std::size_t>(1024, prevPowerOfTwo(availPostOnset));
    if (winLen > samples.size())
        winLen = prevPowerOfTwo(samples.size());
    const std::size_t fftSize = winLen * 2;
    const std::size_t halfFft = fftSize / 2;
    const double binHz = sampleRate / static_cast<double>(fftSize);

    const std::vector<double> winH = makeBlackmanHarrisWindow(winLen);
    const std::vector<double> winHp = makeBlackmanHarrisDerivativeWindow(winLen);
    const Radix2Fft fft(fftSize);

    std::size_t startMin = onsetIdx + static_cast<std::size_t>(std::round(0.040 * sampleRate));
    if (startMin + winLen > samples.size())
        startMin = (samples.size() > winLen) ? (samples.size() - winLen) : 0;

    const std::size_t windowRegionEnd = std::min(
        samples.size(),
        onsetIdx + static_cast<std::size_t>(std::round(0.240 * sampleRate)));
    std::size_t startMax = startMin;
    if (windowRegionEnd > winLen && (windowRegionEnd - winLen) > startMin)
        startMax = windowRegionEnd - winLen;

    std::vector<std::size_t> frameStarts;
    if (startMax <= startMin) {
        frameStarts.push_back(startMin);
    } else {
        const std::size_t numFrames = (winLen >= 8192) ? 3 : 4;
        frameStarts.reserve(numFrames);
        for (std::size_t i = 0; i < numFrames; ++i) {
            const double frac = static_cast<double>(i) / static_cast<double>(numFrames - 1);
            const std::size_t pos = startMin + static_cast<std::size_t>(
                std::llround(frac * static_cast<double>(startMax - startMin)));
            if (frameStarts.empty() || frameStarts.back() != pos)
                frameStarts.push_back(pos);
        }
    }

    struct StftFrame {
        std::vector<std::complex<double>> xh;
        std::vector<std::complex<double>> xhp;
        std::vector<double> mag;
    };

    std::vector<StftFrame> frames(frameStarts.size());
    std::vector<std::complex<double>> bufH(fftSize);
    std::vector<std::complex<double>> bufHp(fftSize);

    for (std::size_t fIdx = 0; fIdx < frameStarts.size(); ++fIdx) {
        const std::size_t pos = frameStarts[fIdx];
        for (std::size_t i = 0; i < winLen; ++i) {
            const double s = static_cast<double>(samples[pos + i]);
            bufH[i] = {s * winH[i], 0.0};
            bufHp[i] = {s * winHp[i], 0.0};
        }
        for (std::size_t i = winLen; i < fftSize; ++i) {
            bufH[i] = {0.0, 0.0};
            bufHp[i] = {0.0, 0.0};
        }
        fft.forward(bufH);
        fft.forward(bufHp);

        frames[fIdx].xh.assign(bufH.begin(), bufH.begin() + static_cast<std::ptrdiff_t>(halfFft + 1));
        frames[fIdx].xhp.assign(bufHp.begin(), bufHp.begin() + static_cast<std::ptrdiff_t>(halfFft + 1));
        frames[fIdx].mag.resize(halfFft + 1);
        for (std::size_t k = 0; k <= halfFft; ++k)
            frames[fIdx].mag[k] = std::abs(frames[fIdx].xh[k]);
    }

    // 5. Sequential Fletcher-guided partial peak tracking (n = 1..16).
    const double maxPartialFreqHz = std::min(12000.0, 0.45 * sampleRate);
    double f0Track = pitchEst.frequencyHz;
    double bTrack = 5.0e-5; // gentle positive physical prior

    std::vector<double> bootX;
    std::vector<double> bootY;
    std::vector<double> bootW;

    struct RawPartial {
        int n = 1;
        double measuredHz = 0.0;
        double amplitudeLin = 0.0;
        double snrDb = 0.0;
    };
    std::vector<RawPartial> rawPartials;
    rawPartials.reserve(kMaxHarmonics);

    const double harmSpacingBins = f0Track / binHz;
    const double zpFactor = static_cast<double>(fftSize) / static_cast<double>(winLen);
    int innerMargin = static_cast<int>(std::ceil(4.0 * zpFactor));
    int outerHalf = std::min(36, static_cast<int>(std::floor(0.45 * harmSpacingBins)));
    if (outerHalf < innerMargin + 2) {
        innerMargin = std::max(3, static_cast<int>(std::floor(0.28 * harmSpacingBins)));
        outerHalf = std::max(innerMargin + 2, static_cast<int>(std::floor(0.48 * harmSpacingBins)));
    }

    std::vector<double> bgBins;
    bgBins.reserve(80);

    for (int n = 1; n <= kMaxHarmonics; ++n) {
        const double nd = static_cast<double>(n);
        const double fPred = nd * f0Track * std::sqrt(1.0 + bTrack * nd * nd);
        if (fPred >= maxPartialFreqHz)
            break;

        // Asymmetric search when B is not yet bootstrapped (inharmonicity stretches UPWARD).
        const double downHz = (bootX.size() >= 3)
            ? std::min(0.28 * f0Track, std::max(15.0, 0.015 * fPred))
            : std::min(0.25 * f0Track, std::max(18.0, 0.025 * fPred));
        const double upHz = (bootX.size() >= 3)
            ? std::min(0.28 * f0Track, std::max(15.0, 0.015 * fPred))
            : std::min(0.45 * f0Track, std::max(25.0, 0.045 * fPred));

        const int kLow = std::max(2, static_cast<int>(std::floor((fPred - downHz) / binHz)));
        const int kHigh = std::min(
            static_cast<int>(halfFft) - 2,
            static_cast<int>(std::ceil((fPred + upHz) / binHz)));
        if (kHigh <= kLow)
            break;

        std::vector<double> frameFreqs;
        std::vector<double> frameMags;
        std::vector<double> frameSnrs;
        frameFreqs.reserve(frames.size());
        frameMags.reserve(frames.size());
        frameSnrs.reserve(frames.size());

        for (const auto& fr : frames) {
            int kPeak = kLow;
            double peakMag = fr.mag[static_cast<std::size_t>(kLow)];
            for (int k = kLow + 1; k <= kHigh; ++k) {
                const double m = fr.mag[static_cast<std::size_t>(k)];
                if (m > peakMag) {
                    peakMag = m;
                    kPeak = k;
                }
            }

            // Exact phase-reassigned frequency correction:
            //   Delta_f = -(f_s / (2*pi)) * Im(X_{h'}(k) / X_h(k))
            const std::complex<double> xh = fr.xh[static_cast<std::size_t>(kPeak)];
            const std::complex<double> xhp = fr.xhp[static_cast<std::size_t>(kPeak)];
            double fEst = static_cast<double>(kPeak) * binHz;
            const double xhNorm = std::norm(xh);
            bool usedReassignment = false;
            if (xhNorm > 1.0e-30) {
                const std::complex<double> ratio = xhp / xh;
                const double deltaF = -(sampleRate / (2.0 * std::numbers::pi)) * ratio.imag();
                if (std::isfinite(deltaF) && std::abs(deltaF) <= 1.25 * binHz) {
                    fEst += deltaF;
                    usedReassignment = true;
                }
            }
            if (!usedReassignment && kPeak > 1 && kPeak + 1 < static_cast<int>(halfFft)) {
                const double m0 = std::log(std::max(fr.mag[static_cast<std::size_t>(kPeak - 1)], 1.0e-12));
                const double m1 = std::log(std::max(fr.mag[static_cast<std::size_t>(kPeak)], 1.0e-12));
                const double m2 = std::log(std::max(fr.mag[static_cast<std::size_t>(kPeak + 1)], 1.0e-12));
                const double denom = m0 - 2.0 * m1 + m2;
                if (std::abs(denom) > 1.0e-12) {
                    const double delta = std::clamp(0.5 * (m0 - m2) / denom, -0.5, 0.5);
                    fEst = (static_cast<double>(kPeak) + delta) * binHz;
                }
            }

            // Local inter-harmonic valley median noise floor.
            bgBins.clear();
            const int leftLo = std::max(2, kPeak - outerHalf);
            const int leftHi = std::max(1, kPeak - innerMargin);
            for (int k = leftLo; k <= leftHi; ++k)
                bgBins.push_back(fr.mag[static_cast<std::size_t>(k)]);

            const int rightLo = std::min(static_cast<int>(halfFft) - 1, kPeak + innerMargin);
            const int rightHi = std::min(static_cast<int>(halfFft) - 1, kPeak + outerHalf);
            for (int k = rightLo; k <= rightHi; ++k)
                bgBins.push_back(fr.mag[static_cast<std::size_t>(k)]);

            const double noiseMag = bgBins.empty() ? 1.0e-12 : computeMedian(bgBins);
            const double snrDb = 20.0 * std::log10(std::max(peakMag, 1.0e-12) / std::max(noiseMag, 1.0e-12));

            frameFreqs.push_back(fEst);
            frameMags.push_back(peakMag);
            frameSnrs.push_back(snrDb);
        }

        // Aggregate across frames: prefer high-SNR frames for frequency median.
        std::vector<double> cleanFreqs;
        for (std::size_t i = 0; i < frameFreqs.size(); ++i) {
            if (frameSnrs[i] > kMinPartialSnrForIrlsDb)
                cleanFreqs.push_back(frameFreqs[i]);
        }

        RawPartial rp;
        rp.n = n;
        rp.measuredHz = cleanFreqs.empty() ? computeMedian(frameFreqs) : computeMedian(cleanFreqs);
        rp.amplitudeLin = computeMedian(frameMags);
        rp.snrDb = computeMedian(frameSnrs);
        rawPartials.push_back(rp);

        // Online bootstrap update of (f0Track, bTrack) once >= 3 clean partials exist.
        if (rp.snrDb > 15.0 && rp.measuredHz > 0.0) {
            const double fnOverN = rp.measuredHz / nd;
            bootX.push_back(nd * nd);
            bootY.push_back(fnOverN * fnOverN);
            const double sEff = std::min(rp.snrDb, kSnrWeightCapDb) - kMinPartialSnrForIrlsDb;
            bootW.push_back(sEff * sEff);

            if (bootX.size() >= 3) {
                const WeightedLineFit bootFit = solveWeightedLine(bootX, bootY, bootW);
                if (bootFit.valid && bootFit.beta0 > 100.0) {
                    const double f0Candidate = std::sqrt(bootFit.beta0);
                    if (std::abs(1200.0 * std::log2(f0Candidate / pitchEst.frequencyHz)) < 35.0) {
                        f0Track = f0Candidate;
                        bTrack = std::clamp(bootFit.beta1 / bootFit.beta0, 0.0, kMaxFletcherB);
                    }
                }
            }
        }
    }

    // 6. SNR-Weighted Huber IRLS Fletcher B Solver (8 iterations).
    std::vector<double> xObs;
    std::vector<double> yObs;
    std::vector<double> baseW;
    xObs.reserve(rawPartials.size());
    yObs.reserve(rawPartials.size());
    baseW.reserve(rawPartials.size());

    for (const auto& rp : rawPartials) {
        if (rp.snrDb <= kMinPartialSnrForIrlsDb || rp.measuredHz <= 0.0)
            continue;
        const double nd = static_cast<double>(rp.n);
        const double fnOverN = rp.measuredHz / nd;
        const double snrExcess = std::max(0.0, std::min(rp.snrDb, kSnrWeightCapDb) - kMinPartialSnrForIrlsDb);
        if (snrExcess <= 0.0)
            continue;
        xObs.push_back(nd * nd);
        yObs.push_back(fnOverN * fnOverN);
        baseW.push_back(snrExcess * snrExcess);
    }

    if (xObs.size() < 3) {
        result.rejectionReason = "insufficient_partials";
        return result;
    }

    std::vector<double> weights = baseW;
    WeightedLineFit fit = solveWeightedLine(xObs, yObs, weights);
    if (!fit.valid || fit.beta0 <= 1.0) {
        result.rejectionReason = "insufficient_partials";
        return result;
    }

    const std::size_t mObs = xObs.size();
    std::vector<double> absRes(mObs);
    constexpr int kIrlsIterations = 8;

    for (int iter = 0; iter < kIrlsIterations; ++iter) {
        for (std::size_t i = 0; i < mObs; ++i)
            absRes[i] = std::abs(yObs[i] - (fit.beta0 + fit.beta1 * xObs[i]));

        const double mad = computeMedian(absRes);
        const double f0Cur = std::sqrt(std::max(fit.beta0, 1.0));
        // Floor sigma to ~0.05 Hz equivalent jitter so exact synthetic signals stay well-conditioned.
        const double sigmaFloor = std::max(1.0e-6, 2.0 * f0Cur * 0.05);
        const double sigma = std::max(1.4826 * mad, sigmaFloor);
        const double delta = 1.345 * sigma;

        for (std::size_t i = 0; i < mObs; ++i) {
            const double psi = (absRes[i] <= delta) ? 1.0 : (delta / absRes[i]);
            weights[i] = baseW[i] * psi;
        }

        const WeightedLineFit nextFit = solveWeightedLine(xObs, yObs, weights);
        if (nextFit.valid && nextFit.beta0 > 1.0)
            fit = nextFit;
    }

    const double f0Hat = std::sqrt(std::max(fit.beta0, 1.0));
    const double bHat = std::clamp(fit.beta1 / std::max(fit.beta0, 1.0), kMinFletcherB, kMaxFletcherB);

    // Derive logBStd from IRLS weighted residual variance (delta method).
    double weightedResSq = 0.0;
    for (std::size_t i = 0; i < mObs; ++i) {
        const double r = yObs[i] - (fit.beta0 + fit.beta1 * xObs[i]);
        weightedResSq += weights[i] * r * r;
    }
    const double dof = static_cast<double>(std::max<std::size_t>(1, mObs - 2));
    double logBStd = 0.15;
    if (fit.sxx > 1.0e-18 && fit.beta0 > 1.0) {
        const double varBeta1 = (weightedResSq / dof) / fit.sxx;
        const double seBeta1 = std::sqrt(std::max(0.0, varBeta1));
        const double seB = seBeta1 / fit.beta0;
        logBStd = std::clamp(seB / bHat, 0.02, 1.0);
    }

    result.f0Hz = f0Hat;
    result.centsFromTarget = 1200.0 * std::log2(f0Hat / targetF0Hz);
    result.fletcherB = bHat;
    result.logBStd = logBStd;

    // 7. Re-sample amplitude directly at exact Fletcher-predicted frequency for
    //    deeply notched (low-SNR) partials so comb notches are measured faithfully.
    for (auto& rp : rawPartials) {
        if (rp.snrDb < kMinPartialSnrForIrlsDb) {
            const double nd = static_cast<double>(rp.n);
            const double fExact = nd * f0Hat * std::sqrt(1.0 + bHat * nd * nd);
            const int kExact = static_cast<int>(std::llround(fExact / binHz));
            if (kExact >= 1 && kExact < static_cast<int>(halfFft)) {
                std::vector<double> notchMags;
                notchMags.reserve(frames.size());
                for (const auto& fr : frames)
                    notchMags.push_back(fr.mag[static_cast<std::size_t>(kExact)]);
                rp.amplitudeLin = computeMedian(notchMags);
                rp.measuredHz = fExact;
            }
        }
    }

    // 8. Build PartialMeasurement list, spectral tilt, spectral centroid, pickup ratio.
    const double refAmp = (!rawPartials.empty() && rawPartials[0].amplitudeLin > 1.0e-12)
        ? rawPartials[0].amplitudeLin
        : 1.0;

    result.partials.reserve(rawPartials.size());
    double centroidNum = 0.0;
    double centroidDen = 0.0;

    std::vector<double> tiltX;
    std::vector<double> tiltY;
    std::vector<double> tiltW;
    tiltX.reserve(rawPartials.size());
    tiltY.reserve(rawPartials.size());
    tiltW.reserve(rawPartials.size());

    for (const auto& rp : rawPartials) {
        PartialMeasurement pm;
        pm.harmonicNumber = rp.n;
        pm.measuredHz = rp.measuredHz;
        pm.idealHz = static_cast<double>(rp.n) * f0Hat;
        if (pm.measuredHz > 0.0 && pm.idealHz > 0.0)
            pm.centsStretch = 1200.0 * std::log2(pm.measuredHz / pm.idealHz);
        pm.amplitudeRelDb = 20.0 * std::log10(std::max(rp.amplitudeLin, 1.0e-12) / refAmp);
        pm.snrDb = rp.snrDb;

        centroidNum += pm.measuredHz * rp.amplitudeLin;
        centroidDen += rp.amplitudeLin;

        tiltX.push_back(std::log2(static_cast<double>(rp.n)));
        tiltY.push_back(pm.amplitudeRelDb);
        tiltW.push_back(1.0);

        result.partials.push_back(pm);
    }

    result.spectralCentroidHz = (centroidDen > 1.0e-12) ? (centroidNum / centroidDen) : f0Hat;

    const WeightedLineFit tiltFit = solveWeightedLine(tiltX, tiltY, tiltW);
    if (tiltFit.valid) {
        result.spectralTiltDbPerOct = std::clamp(tiltFit.beta1, -30.0, 12.0);
        result.estimatedPickupRatio = estimatePickupRatio(result.partials, tiltFit.beta0, tiltFit.beta1);
    } else {
        result.spectralTiltDbPerOct = -6.0;
        result.estimatedPickupRatio = 0.14;
    }

    // 9. Attack rise time, HF attack ratio, and per-partial decay rates.
    result.attackRiseMs = measureAttackRiseMs(samples, onsetIdx, sampleRate);
    result.attackHfRatioDb = analyzeAttackHfRatioDb(samples.subspan(onsetIdx), sampleRate);
    measurePartialDecays(samples, onsetIdx, sampleRate, f0Hat, result.partials);

    // 10. Infer string winding construction ("wound" vs "plain").
    if (f0Hat < 175.0 || (f0Hat < 215.0 && bHat < 1.1e-4 && result.attackHfRatioDb > -8.5))
        result.constructionInferred = "wound";
    else
        result.constructionInferred = "plain";

    result.valid = true;
    result.rejectionReason.clear();
    return result;
}

} // namespace choralim::core
