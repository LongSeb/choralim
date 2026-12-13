// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/pitch_tracker.hpp"
#include "choralim/core/tuning.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <memory>
#include <numbers>
#include <vector>

namespace choralim::core {

namespace {

constexpr double kYinPrimaryThreshold = 0.15;
constexpr double kYinSecondaryThreshold = 0.24;
constexpr float kFloorDb = -120.0f;

static_assert(PitchTracker::kMinFrequencyHz == Tuning::kMinStringHz,
              "PitchTracker range must cover every exact per-string target");
static_assert(PitchTracker::kMaxFrequencyHz == Tuning::kMaxStringHz,
              "PitchTracker range must cover every exact per-string target");

// Spectral refinement guards (BH main-lobe half-width is 4 bins).
constexpr double kMaxRefineDeviationCents = 60.0; // vs. the YIN coarse estimate
constexpr double kRefineSearchCents = 70.0;       // peak search half-width around YIN
constexpr double kMinFundamentalRelDb = -40.0;    // partial 1 vs. strongest of partials 1..8

std::size_t nextPowerOfTwo(std::size_t n) noexcept
{
    std::size_t p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

float linearToDb(double linear) noexcept
{
    if (!std::isfinite(linear) || linear <= 1.0e-6)
        return kFloorDb;
    return std::max(kFloorDb, static_cast<float>(20.0 * std::log10(linear)));
}

double sanitizeSampleRate(double sr) noexcept
{
    return (std::isfinite(sr) && sr >= 8000.0 && sr <= 384000.0) ? sr : 48000.0;
}

double sanitizeReferenceA4(double a4) noexcept
{
    if (!std::isfinite(a4) || a4 <= 0.0)
        return Tuning::kDefaultReferenceA4Hz;
    return std::clamp(a4, Tuning::kMinReferenceA4Hz, Tuning::kMaxReferenceA4Hz);
}

} // namespace

PitchTracker::FramePlan::FramePlan(std::size_t size)
    : fft(size)
    , window(makeBlackmanHarrisWindow(size))
    , derivativeWindow(makeBlackmanHarrisDerivativeWindow(size))
{
}

PitchTracker::PitchTracker(double sampleRate, double referenceA4Hz)
    : sampleRate_(sanitizeSampleRate(sampleRate))
    , referenceA4Hz_(sanitizeReferenceA4(referenceA4Hz))
{
    buildPlansForSampleRate();
}

void PitchTracker::prepare(double sampleRate, double referenceA4Hz)
{
    sampleRate_ = sanitizeSampleRate(sampleRate);
    referenceA4Hz_ = sanitizeReferenceA4(referenceA4Hz);
    buildPlansForSampleRate();
}

void PitchTracker::setReferenceA4Hz(double referenceA4Hz) noexcept
{
    referenceA4Hz_ = sanitizeReferenceA4(referenceA4Hz);
}

std::size_t PitchTracker::minFrameSizeFor(double lowestF0Hz, double sampleRate) noexcept
{
    const double sr = sanitizeSampleRate(sampleRate);
    const double f = std::isfinite(lowestF0Hz)
        ? std::clamp(lowestF0Hz, kMinFrequencyHz, kMaxFrequencyHz)
        : kMinFrequencyHz;
    // Lag range: maxLag = 0.75 * n - 1 must reach ceil(sr / f) + 1.
    const double lag = std::ceil(sr / f) + 2.0;
    const auto needed = static_cast<std::size_t>(std::ceil(lag / 0.75));
    return std::max<std::size_t>(2048, nextPowerOfTwo(needed));
}

void PitchTracker::buildPlansForSampleRate()
{
    // Always keep 2048 / 4096; add the larger sizes the session tuner and the
    // pluck analyzer use at this sample rate (see minFrameSizeFor()).
    const std::size_t largest = std::min<std::size_t>(
        std::size_t{1} << kMaxCachedLog2,
        std::max<std::size_t>(4096, minFrameSizeFor(kMinFrequencyHz, sampleRate_)));
    for (std::size_t log2 = kMinCachedLog2; log2 <= kMaxCachedLog2; ++log2) {
        const std::size_t size = std::size_t{1} << log2;
        auto& slot = plans_[log2 - kMinCachedLog2];
        if (size <= largest) {
            if (!slot)
                slot = std::make_shared<const FramePlan>(size);
        } else {
            slot.reset();
        }
    }
}

const PitchTracker::FramePlan* PitchTracker::cachedPlan(std::size_t size) const noexcept
{
    for (std::size_t log2 = kMinCachedLog2; log2 <= kMaxCachedLog2; ++log2) {
        if ((std::size_t{1} << log2) == size)
            return plans_[log2 - kMinCachedLog2].get();
    }
    return nullptr;
}

PitchEstimate PitchTracker::analyzeFrame(std::span<const float> monoFrame, double targetF0Hz) const
{
    PitchEstimate est;
    const std::size_t n = monoFrame.size();
    if (n < 64)
        return est;

    // 1. Lag bounds for [kMinFrequencyHz, kMaxFrequencyHz], capped by frame length.
    const std::size_t minTau = std::max<std::size_t>(
        2, static_cast<std::size_t>(std::floor(sampleRate_ / kMaxFrequencyHz)));
    const std::size_t desiredMaxTau =
        static_cast<std::size_t>(std::ceil(sampleRate_ / kMinFrequencyHz));

    const std::size_t minIntegrationWindow = std::max<std::size_t>(64, n / 4);
    if (n <= minIntegrationWindow + 2)
        return est;

    const std::size_t maxLagAvailable = n - minIntegrationWindow - 1;
    const std::size_t maxTau = std::min(desiredMaxTau, maxLagAvailable);
    if (maxTau <= minTau + 2)
        return est;

    const std::size_t searchEnd = maxTau + 1; // +1 for parabolic interpolation at maxTau
    const std::size_t windowLen = n - searchEnd;

    // 2. Recent-window RMS & silence rejection (fast onset pickup & mute release
    //    on rolling tuner buffers; identical to full-frame RMS on steady tones).
    const std::size_t rmsLen = std::max(windowLen, n / 2);
    const std::size_t rmsStart = n - rmsLen;
    double recentSumSq = 0.0;
    for (std::size_t i = rmsStart; i < n; ++i) {
        const double v = static_cast<double>(monoFrame[i]);
        recentSumSq += v * v;
    }

    const double rms = std::sqrt(recentSumSq / static_cast<double>(rmsLen));
    est.rmsDb = linearToDb(rms);
    if (est.rmsDb < kSilenceThresholdDb)
        return est;

    // Remove DC mean for numerically clean difference calculation.
    double sum = 0.0;
    for (float s : monoFrame)
        sum += static_cast<double>(s);
    const double mean = sum / static_cast<double>(n);

    std::vector<double> x(n);
    double varSum = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double v = static_cast<double>(monoFrame[i]) - mean;
        x[i] = v;
        varSum += v * v;
    }
    if (varSum <= 1.0e-12)
        return est;

    // 3. FFT-accelerated exact newest-anchored YIN difference function:
    //    Reversing x into y[i] = x[n - 1 - i] anchors the integration template
    //    at the most recent windowLen samples so fresh plucks lock in ~40 ms
    //    rather than waiting for the onset to propagate to index 0.
    //    d(tau) = E0 + E(tau) - 2 * sum_{j=0}^{W-1} y[j] * y[j + tau]
    std::vector<double> y(n);
    for (std::size_t i = 0; i < n; ++i)
        y[i] = x[n - 1 - i];

    const std::size_t fftSize = nextPowerOfTwo(n);
    std::vector<std::complex<double>> bufA(fftSize, {0.0, 0.0});
    std::vector<std::complex<double>> bufB(fftSize, {0.0, 0.0});

    for (std::size_t i = 0; i < windowLen; ++i)
        bufA[i] = {y[i], 0.0};
    for (std::size_t i = 0; i < n; ++i)
        bufB[i] = {y[i], 0.0};

    const FramePlan* plan = cachedPlan(fftSize);
    std::unique_ptr<Radix2Fft> tempFft;
    if (plan == nullptr)
        tempFft = std::make_unique<Radix2Fft>(fftSize);
    const Radix2Fft& fft = (plan != nullptr) ? plan->fft : *tempFft;

    fft.forward(bufA);
    fft.forward(bufB);

    // D[k] = F_A[k] * conj(F_B[k]) => (1/M) * Re(FFT(D)[tau]) = sum_j A[j] * B[j + tau]
    for (std::size_t k = 0; k < fftSize; ++k)
        bufA[k] *= std::conj(bufB[k]);

    fft.forward(bufA);

    std::vector<double> prefixSq(n + 1, 0.0);
    for (std::size_t i = 0; i < n; ++i)
        prefixSq[i + 1] = prefixSq[i] + y[i] * y[i];

    const double invFftSize = 1.0 / static_cast<double>(fftSize);
    const double energy0 = prefixSq[windowLen];
    if (energy0 <= 1.0e-12)
        return est;

    std::vector<double> diff(searchEnd + 1, 0.0);
    for (std::size_t tau = 1; tau <= searchEnd; ++tau) {
        const double energyTau = prefixSq[tau + windowLen] - prefixSq[tau];
        const double corr = bufA[tau].real() * invFftSize;
        diff[tau] = std::max(0.0, energy0 + energyTau - 2.0 * corr);
    }

    // 4. Cumulative Mean Normalized Difference (CMND).
    std::vector<double> cmnd(searchEnd + 1, 1.0);
    double runningSum = 0.0;
    for (std::size_t tau = 1; tau <= searchEnd; ++tau) {
        runningSum += diff[tau];
        if (runningSum > 1.0e-18)
            cmnd[tau] = diff[tau] * static_cast<double>(tau) / runningSum;
        else
            cmnd[tau] = 1.0;
    }

    // 5. Progressive threshold search for first dip, falling back to global minimum,
    //    with an octave-down guard for noisy acoustic rooms where cmnd[T] sits
    //    slightly above the primary threshold while cmnd[2*T] dips just below it.
    auto findFirstDip = [&](double threshold) -> std::size_t {
        for (std::size_t tau = minTau; tau <= maxTau; ++tau) {
            if (cmnd[tau] < threshold) {
                while (tau + 1 <= maxTau && cmnd[tau + 1] < cmnd[tau])
                    ++tau;
                return tau;
            }
        }
        return 0;
    };

    std::size_t bestTau = findFirstDip(kYinPrimaryThreshold);
    if (bestTau == 0)
        bestTau = findFirstDip(kYinSecondaryThreshold);

    if (bestTau == 0) {
        bestTau = minTau;
        double minVal = cmnd[minTau];
        for (std::size_t tau = minTau + 1; tau <= maxTau; ++tau) {
            if (cmnd[tau] < minVal) {
                minVal = cmnd[tau];
                bestTau = tau;
            }
        }
    }

    // Octave-down rescue: if bestTau/2 is also a strong local dip nearly as deep
    // as bestTau, prefer the shorter true period over its 2x multiple.
    while (bestTau >= 2 * minTau && cmnd[bestTau] <= 1.0 - static_cast<double>(kMinClarity)) {
        const std::size_t halfCenter = bestTau / 2;
        const std::size_t lo = (halfCenter > minTau + 2) ? (halfCenter - 2) : minTau;
        const std::size_t hi = std::min(maxTau, halfCenter + 2);
        std::size_t subTau = lo;
        for (std::size_t tau = lo + 1; tau <= hi; ++tau) {
            if (cmnd[tau] < cmnd[subTau])
                subTau = tau;
        }
        const bool isLocalMin =
            (subTau <= minTau || cmnd[subTau] <= cmnd[subTau - 1]) &&
            (subTau >= maxTau || cmnd[subTau] <= cmnd[subTau + 1]);
        if (isLocalMin &&
            cmnd[subTau] <= kYinSecondaryThreshold &&
            cmnd[subTau] <= cmnd[bestTau] * 1.35 + 0.03) {
            bestTau = subTau;
        } else {
            break;
        }
    }

    const double clarityDouble = std::clamp(1.0 - cmnd[bestTau], 0.0, 1.0);
    est.clarity = static_cast<float>(clarityDouble);

    // 6. Parabolic interpolation on the symmetric difference function around bestTau.
    std::size_t refineTau = bestTau;
    if (refineTau > minTau && diff[refineTau - 1] < diff[refineTau])
        --refineTau;
    else if (refineTau < maxTau && diff[refineTau + 1] < diff[refineTau])
        ++refineTau;

    double refinedTau = static_cast<double>(refineTau);
    if (refineTau > 0 && refineTau < searchEnd) {
        const double s0 = diff[refineTau - 1];
        const double s1 = diff[refineTau];
        const double s2 = diff[refineTau + 1];
        const double denom = s0 - 2.0 * s1 + s2;
        if (denom > 1.0e-18) {
            const double delta = std::clamp(0.5 * (s0 - s2) / denom, -0.5, 0.5);
            refinedTau += delta;
        }
    }

    if (refinedTau <= 0.0)
        return est;

    const double yinHz = sampleRate_ / refinedTau;
    if (!std::isfinite(yinHz) || yinHz < kMinFrequencyHz * 0.95 || yinHz > kMaxFrequencyHz * 1.05)
        return est;

    // 7. Unbiased fundamental refinement (falls back to YIN when unresolved).
    const double freqHz = refineFundamentalHz(x, yinHz);

    est.frequencyHz = freqHz;
    est.midiNote = Tuning::hzToMidi(freqHz, referenceA4Hz_);

    if (targetF0Hz > 0.0 && std::isfinite(targetF0Hz)) {
        est.centsOffset = 1200.0 * std::log2(freqHz / targetF0Hz);
    } else {
        const double nearestMidi = std::round(est.midiNote);
        est.centsOffset = (est.midiNote - nearestMidi) * 100.0;
    }

    est.valid = (est.clarity >= kMinClarity);
    return est;
}

double PitchTracker::refineFundamentalHz(std::span<const double> x, double coarseHz) const
{
    // If a fresh pluck onset sits inside a large rolling frame (first quarter
    // > 6 dB quieter than last quarter — impossible for a steady/decaying note),
    // avoid centering Blackman-Harris over the pre-onset silence / attack edge:
    // refine on the newest half when resolved, otherwise keep the newest-anchored
    // YIN estimate until the note fills the full frame.
    if (x.size() >= 4096) {
        const std::size_t quarter = x.size() / 4;
        const std::size_t half = x.size() / 2;
        double eFirstQ = 0.0;
        double eLastQ = 0.0;
        for (std::size_t i = 0; i < quarter; ++i)
            eFirstQ += x[i] * x[i];
        for (std::size_t i = x.size() - quarter; i < x.size(); ++i)
            eLastQ += x[i] * x[i];

        if (eLastQ > 1.0e-12 && eFirstQ < 0.25 * eLastQ) {
            const std::span<const double> recent = x.subspan(x.size() - half, half);
            const double recentBinHz = sampleRate_ / static_cast<double>(nextPowerOfTwo(recent.size()));
            if (coarseHz / recentBinHz >= kMinRefineSeparationBins)
                return refineFundamentalHz(recent, coarseHz);
            return coarseHz;
        }
    }

    const std::size_t n = x.size();
    const std::size_t fftSize = nextPowerOfTwo(n);
    const double binHz = sampleRate_ / static_cast<double>(fftSize);
    // Require partial 2 (and the negative-frequency image) to sit outside the
    // Blackman-Harris main lobe of partial 1, otherwise reassignment is biased.
    if (coarseHz / binHz < kMinRefineSeparationBins)
        return coarseHz;

    // Window length must equal the frame length; cached plans cover power-of-two frames.
    const FramePlan* plan = (n == fftSize) ? cachedPlan(fftSize) : nullptr;
    std::vector<double> ownWin;
    std::vector<double> ownDwin;
    const std::vector<double>* win = nullptr;
    const std::vector<double>* dwin = nullptr;
    std::unique_ptr<Radix2Fft> tempFft;
    const Radix2Fft* fft = nullptr;
    if (plan != nullptr) {
        win = &plan->window;
        dwin = &plan->derivativeWindow;
        fft = &plan->fft;
    } else {
        ownWin = makeBlackmanHarrisWindow(n);
        ownDwin = makeBlackmanHarrisDerivativeWindow(n);
        win = &ownWin;
        dwin = &ownDwin;
        if (const FramePlan* sized = cachedPlan(fftSize)) {
            fft = &sized->fft;
        } else {
            tempFft = std::make_unique<Radix2Fft>(fftSize);
            fft = tempFft.get();
        }
    }

    std::vector<std::complex<double>> xh(fftSize, {0.0, 0.0});
    std::vector<std::complex<double>> xhp(fftSize, {0.0, 0.0});
    for (std::size_t i = 0; i < n; ++i) {
        xh[i] = {x[i] * (*win)[i], 0.0};
        xhp[i] = {x[i] * (*dwin)[i], 0.0};
    }

    fft->forward(xh);
    fft->forward(xhp);

    const std::size_t halfFft = fftSize / 2;
    const double searchRatio = std::exp2(kRefineSearchCents / 1200.0);
    const auto kLo = static_cast<std::size_t>(std::max(1.0, std::floor(coarseHz / searchRatio / binHz)));
    const auto kHi = std::min(halfFft - 1,
                              static_cast<std::size_t>(std::ceil(coarseHz * searchRatio / binHz)));
    if (kHi < kLo)
        return coarseHz;

    std::size_t kPeak = kLo;
    double peakMag = std::abs(xh[kLo]);
    for (std::size_t k = kLo + 1; k <= kHi; ++k) {
        const double m = std::abs(xh[k]);
        if (m > peakMag) {
            peakMag = m;
            kPeak = k;
        }
    }
    if (peakMag <= 1.0e-12)
        return coarseHz;

    // Reject a vanishing fundamental (e.g. pickup sitting on its node): the
    // reassigned estimate would then be dominated by leakage and noise.
    const std::size_t kTop = std::min(halfFft - 1,
                                      static_cast<std::size_t>(std::ceil(8.5 * coarseHz / binHz)));
    double strongest = peakMag;
    for (std::size_t k = kHi + 1; k <= kTop; ++k)
        strongest = std::max(strongest, std::abs(xh[k]));
    if (20.0 * std::log10(peakMag / strongest) < kMinFundamentalRelDb)
        return coarseHz;

    // Exact phase-reassigned frequency (unbiased for damped sinusoids):
    //   Delta_f = -(f_s / (2*pi)) * Im(X_{h'}(k) / X_h(k)).
    const std::complex<double> ratio = xhp[kPeak] / xh[kPeak];
    const double deltaF = -(sampleRate_ / (2.0 * std::numbers::pi)) * ratio.imag();
    if (!std::isfinite(deltaF) || std::abs(deltaF) > 1.0 * binHz)
        return coarseHz;

    const double refinedHz = static_cast<double>(kPeak) * binHz + deltaF;
    if (!std::isfinite(refinedHz) || refinedHz <= 0.0)
        return coarseHz;
    if (std::abs(1200.0 * std::log2(refinedHz / coarseHz)) > kMaxRefineDeviationCents)
        return coarseHz;
    return refinedHz;
}

} // namespace choralim::core
