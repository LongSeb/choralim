// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/transcription_dsp.hpp"

#include "choralim/core/fft.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <numbers>
#include <numeric>
#include <optional>
#include <vector>

namespace choralim::core {
namespace {

constexpr double kTwoPi = 2 * std::numbers::pi;
constexpr double kHopSec = static_cast<double>(kAnalysisHop) / kAnalysisRate;
constexpr double kVqtStartHz = 41.20344461410875; // E1
constexpr int kBinsPerOctave = 36;
constexpr int kWindowSize = 4096;
constexpr int kFftSize = 2 * kWindowSize;
constexpr double kBinHz = static_cast<double>(kAnalysisRate) / kFftSize;
constexpr double kMaxB = 0.005;
constexpr int kMaxPartial = 14;
constexpr int kOctavesDown = 4;
constexpr int kFirRadius = 15;

double square(double x)
{
    return x * x;
}

double sampleTime(const FeatureFrame& frame)
{
    return static_cast<double>(frame.sample) / kAnalysisRate;
}

// Centered half-band FIR. Each decimated sample is aligned to its original
// timestamp; in causal mode the analysis windows account for the FIR support.
std::vector<float> downsampleByTwo(std::span<const float> input)
{
    static const auto filter = [] {
        std::array<double, kFirRadius + 1> taps{};
        taps[0] = 0.5;
        for (int i = 1; i <= kFirRadius; i += 2) {
            const double window = 0.5 + 0.5 * std::cos(std::numbers::pi * i / (kFirRadius + 1));
            taps[i] = window * std::sin(std::numbers::pi * i / 2) / (std::numbers::pi * i);
        }
        const double gain = 2 * std::accumulate(taps.begin(), taps.end(), 0.0) - taps[0];
        for (auto& tap : taps)
            tap /= gain;
        return taps;
    }();

    std::vector<float> output((input.size() + 1) / 2);
    const auto size = static_cast<std::int64_t>(input.size());
    for (std::size_t i = 0; i < output.size(); ++i) {
        const auto center = static_cast<std::int64_t>(2 * i);
        double sum = filter[0] * input[center];
        if (center >= kFirRadius && center + kFirRadius < size) {
            for (int j = 1; j <= kFirRadius; j += 2)
                sum += filter[j] * (input[center - j] + input[center + j]);
        } else {
            for (int j = 1; j <= kFirRadius; j += 2) {
                if (center >= j)
                    sum += filter[j] * input[center - j];
                if (center + j < size)
                    sum += filter[j] * input[center + j];
            }
        }
        output[i] = static_cast<float>(sum);
    }
    return output;
}

struct VqtKernel {
    int octaveDown;
    int radius;
    std::vector<float> real, imag;
};

const auto& vqtKernels()
{
    static const auto kernels = [] {
        const double inverseQ = std::exp2(1.0 / kBinsPerOctave) - 1;
        std::array<VqtKernel, kVqtBins> bank{};
        for (int bin = 0; bin < kVqtBins; ++bin) {
            const double hz = kVqtStartHz * std::exp2(static_cast<double>(bin) / kBinsPerOctave);
            auto& kernel = bank[bin];
            // Keep bins in the decimator passband so each dot product can
            // run at the lowest useful sample rate.
            for (int octave = 1; octave <= kOctavesDown; ++octave) {
                if (hz <= 0.19 * (kAnalysisRate >> octave))
                    kernel.octaveDown = octave;
            }
            const double rate = kAnalysisRate >> kernel.octaveDown;
            const double bandwidth = hz * inverseQ + 12.0;
            const int radius = static_cast<int>(std::ceil(rate / (2 * bandwidth)));
            kernel.radius = radius;
            kernel.real.resize(2 * radius + 1);
            kernel.imag.resize(2 * radius + 1);
            for (int i = -radius; i <= radius; ++i) {
                const double hann = (1 + std::cos(std::numbers::pi * i / radius)) / radius;
                const double phase = -kTwoPi * hz * i / rate;
                kernel.real[i + radius] = static_cast<float>(hann * std::cos(phase));
                kernel.imag[i + radius] = static_cast<float>(hann * std::sin(phase));
            }
        }
        return bank;
    }();
    return kernels;
}

void vqtFrame(const std::array<std::span<const float>, kOctavesDown + 1>& pyramid,
              FeatureFrame& frame, bool causal)
{
    const auto& kernels = vqtKernels();
    for (int bin = 0; bin < kVqtBins; ++bin) {
        const auto& kernel = kernels[bin];
        const auto audio = pyramid[kernel.octaveDown];
        const int stride = 1 << kernel.octaveDown;
        const int firDelay = kFirRadius * (stride - 1); // at the original rate
        const auto start = frame.sample / stride - kernel.radius
            - (causal ? kernel.radius + (firDelay + stride - 1) / stride : 0);
        const int first = static_cast<int>(std::clamp<std::int64_t>(-start, 0, kernel.real.size()));
        const int end = static_cast<int>(std::clamp<std::int64_t>(
            static_cast<std::int64_t>(audio.size()) - start, first, kernel.real.size()));
        float real = 0, imag = 0;
        for (int i = first; i < end; ++i) {
            real += audio[start + i] * kernel.real[i];
            imag += audio[start + i] * kernel.imag[i];
        }
        // HPSS consumes linear magnitudes before encoding all three channels.
        frame.raw[bin] = std::sqrt(real * real + imag * imag);
    }
}

template <std::size_t N>
float median(std::array<float, N>& values)
{
    auto mid = values.begin() + N / 2;
    std::nth_element(values.begin(), mid, values.end());
    return *mid;
}

void separateHarmonics(std::span<FeatureFrame> frames, bool causal)
{
    // Keep raw linear until both median passes have read it.
    for (std::size_t t = 0; t < frames.size(); ++t) {
        auto& frame = frames[t];
        for (int bin = 0; bin < kVqtBins; ++bin) {
            float harmonic = 0;
            if (causal) {
                std::array<float, 9> history{};
                for (int i = 0; i < 9; ++i)
                    history[i] = frames[t - std::min(t, static_cast<std::size_t>(8 - i))].raw[bin];
                harmonic = median(history);
            } else {
                std::array<float, 17> history{};
                for (int i = -8; i <= 8; ++i) {
                    const auto at = std::clamp<std::int64_t>(static_cast<std::int64_t>(t) + i,
                                                            0, frames.size() - 1);
                    history[i + 8] = frames[at].raw[bin];
                }
                harmonic = median(history);
            }

            // A half-octave median across frequency recognizes broadband
            // attacks while leaving narrow, persistent ridges in H.
            std::array<float, 19> spectrum{};
            for (int j = -9; j <= 9; ++j)
                spectrum[j + 9] = frame.raw[std::clamp(bin + j, 0, kVqtBins - 1)];
            const float percussive = median(spectrum);
            const float power = harmonic * harmonic + percussive * percussive;
            const float mask = power > 0 ? harmonic * harmonic / power : 0.5f;
            frame.harmonic[bin] = std::log1p(frame.raw[bin] * mask);
            frame.percussive[bin] = std::log1p(frame.raw[bin] * (1 - mask));
        }
    }
    for (auto& frame : frames) {
        for (auto& magnitude : frame.raw)
            magnitude = std::log1p(magnitude);
    }
}

class ReassignedStft {
public:
    void analyze(std::span<const float> audio, FeatureFrame& frame, bool causal)
    {
        const auto start = frame.sample - (causal ? kWindowSize - 1 : kWindowSize / 2);
        const auto size = static_cast<std::int64_t>(audio.size());
        const int lo = static_cast<int>(std::clamp<std::int64_t>(-start, 0, kWindowSize));
        const int hi = static_cast<int>(std::clamp<std::int64_t>(size - start, lo, kWindowSize));
        std::fill(fftData_.begin(), fftData_.end(), std::complex<double>{});
        for (int i = lo; i < hi; ++i) {
            const double sample = audio[start + i];
            fftData_[i] = {sample * window_[i], sample * derivative_[i]};
        }
        fft_.forward(fftData_);

        // A single complex FFT carries the two real transforms. Recover the
        // window spectrum now and unpack the derivative only at peak bins.
        double strongest = 0;
        for (int k = 0; k <= kLastBin + 1; ++k) {
            spectrum_[k] = 0.5 * (fftData_[k] + std::conj(fftData_[(kFftSize - k) % kFftSize]));
            magnitudes_[k] = std::abs(spectrum_[k]) * gain_;
            strongest = std::max(strongest, magnitudes_[k]);
        }
        if (strongest < 2e-6 || !hasTonalBand(strongest))
            return;

        // Estimate the broadband floor above the densest guitar partials.
        // A low-band median would erase the fundamentals in a full chord.
        std::array<float, 65> noise{};
        for (std::size_t i = 0; i < noise.size(); ++i)
            noise[i] = static_cast<float>(magnitudes_[1024 + i * 15]);
        const double floor = std::max({2e-6, strongest * 0.003, 5.0 * median(noise)});
        for (int k = 2; k <= kLastBin; ++k) {
            const double mag = magnitudes_[k];
            if (mag < floor || mag <= magnitudes_[k - 1] || mag < magnitudes_[k + 1])
                continue;

            const auto d = std::complex<double>(0, -0.5) *
                (fftData_[k] - std::conj(fftData_[kFftSize - k]));
            const double delta = -kAnalysisRate / kTwoPi * std::imag(d / spectrum_[k]);
            if (std::abs(delta) > kBinHz)
                continue;
            // Correct scalloping with a local parabolic fit in log magnitude.
            const double left = std::log(std::max(magnitudes_[k - 1], 1e-30));
            const double center = std::log(mag);
            const double right = std::log(std::max(magnitudes_[k + 1], 1e-30));
            const double curvature = left + right - 2 * center;
            const double peak = curvature < 0
                ? std::exp(center - square(left - right) / (8 * curvature)) : mag;
            frame.peaks.push_back({k * kBinHz + delta, peak});
        }
        const auto byMagnitude = [](const auto& a, const auto& b) { return a.magnitude > b.magnitude; };
        constexpr int peakLimit = 128;
        if (frame.peaks.size() > peakLimit) {
            std::nth_element(frame.peaks.begin(), frame.peaks.begin() + peakLimit,
                             frame.peaks.end(), byMagnitude);
            frame.peaks.resize(peakLimit);
        }
        std::sort(frame.peaks.begin(), frame.peaks.end(),
                  [](const auto& a, const auto& b) { return a.hz < b.hz; });
    }

private:
    bool hasTonalBand(double strongest) const
    {
        // Spectral flatness in overlapping bands rejects both white noise
        // and noise with most of its energy below the global hiss estimate.
        constexpr std::array<std::array<int, 2>, 5> bands{{
            {3, 72}, {48, 192}, {160, 640}, {512, 1536}, {1024, kLastBin}
        }};
        const double minimumPower = square(0.0001 * strongest);
        for (const auto& band : bands) {
            constexpr int count = 60;
            double powerSum = 0, logSum = 0, peak = 0;
            for (int i = 0; i < count; ++i) {
                const double value = magnitudes_[band[0] + i * (band[1] - band[0]) / (count - 1)];
                const double power = std::max(minimumPower, square(value));
                powerSum += power;
                logSum += std::log(power);
                peak = std::max(peak, value);
            }
            if (peak >= 0.025 * strongest && count * std::exp(logSum / count) < 0.16 * powerSum)
                return true;
        }
        return false;
    }

    static constexpr int kLastBin = 2047; // 12 kHz, above the VQT and typical partials
    Radix2Fft fft_{kFftSize};
    std::vector<std::complex<double>> fftData_ = std::vector<std::complex<double>>(kFftSize);
    std::array<double, kWindowSize> window_ = [] {
        std::array<double, kWindowSize> h{};
        for (int i = 0; i < kWindowSize; ++i)
            h[i] = 0.5 - 0.5 * std::cos(kTwoPi * i / (kWindowSize - 1));
        return h;
    }();
    std::array<double, kWindowSize> derivative_ = [] {
        std::array<double, kWindowSize> d{};
        for (int i = 0; i < kWindowSize; ++i)
            d[i] = std::numbers::pi / (kWindowSize - 1) * std::sin(kTwoPi * i / (kWindowSize - 1));
        return d;
    }();
    double gain_ = 2 / std::accumulate(window_.begin(), window_.end(), 0.0);
    std::array<std::complex<double>, kLastBin + 2> spectrum_{};
    std::array<double, kLastBin + 2> magnitudes_{};
};

auto peakAtOrAbove(std::span<const SpectralPeak> peaks, double hz)
{
    return std::lower_bound(peaks.begin(), peaks.end(), hz,
                            [](const SpectralPeak& peak, double f) { return peak.hz < f; });
}

double partialHz(double fundamental, int partial, double stiffness)
{
    // Normalize by partial 1 since the input is the observed fundamental.
    return fundamental * partial * std::sqrt((1 + stiffness * partial * partial) / (1 + stiffness));
}

constexpr int kFretCount = 25;
constexpr int kMaxStrings = 7;
constexpr int kDetectionPartials = 8;
constexpr int kOwnershipPartials = 18;

struct PitchTemplate {
    double hz;
    double stiffness;
    unsigned strings;
};

std::vector<PitchTemplate> makePitchTemplates(const GuitarProfile& profile)
{
    std::vector<PitchTemplate> pitches;
    for (const auto& string : profile.strings) {
        if (string.stringIndex < 1 || string.stringIndex > kMaxStrings || !(string.f0Hz > 0))
            continue;
        for (int fret = 0; fret < kFretCount; ++fret) {
            const double hz = string.f0Hz * std::exp2(fret / 12.0);
            const double stiffness = std::clamp(profile.predictFletcherB(string.stringIndex, fret),
                                                0.0, kMaxB);
            pitches.push_back({hz, stiffness, 1u << (string.stringIndex - 1)});
        }
    }
    std::sort(pitches.begin(), pitches.end(), [](const auto& a, const auto& b) { return a.hz < b.hz; });
    struct Cluster {
        PitchTemplate pitch;
        double minHz = 0;
        double logHzSum = 0;
        int count = 0;
    };
    std::vector<Cluster> clusters;
    // Merge unison equivalents across different strings (including calibrated
    // profiles with per-string detuning) around the cluster geometric mean
    // while keeping adjacent semitones (100 cents) and same-string frets separate.
    constexpr double centerMergeRatio = 1.02811; // ~48 cents from cluster center
    constexpr double maxSpanRatio = 1.03826;     // ~65 cents total cluster span
    for (const auto& pitch : pitches) {
        if (!clusters.empty() &&
            (clusters.back().pitch.strings & pitch.strings) == 0 &&
            pitch.hz <= clusters.back().pitch.hz * centerMergeRatio &&
            pitch.hz <= clusters.back().minHz * maxSpanRatio) {
            auto& cluster = clusters.back();
            cluster.pitch.strings |= pitch.strings;
            cluster.pitch.stiffness = std::max(cluster.pitch.stiffness, pitch.stiffness);
            cluster.logHzSum += std::log(pitch.hz);
            ++cluster.count;
            cluster.pitch.hz = std::exp(cluster.logHzSum / cluster.count);
        } else {
            clusters.push_back({pitch, pitch.hz, std::log(pitch.hz), 1});
        }
    }
    std::vector<PitchTemplate> unique;
    unique.reserve(clusters.size());
    for (const auto& cluster : clusters)
        unique.push_back(cluster.pitch);
    return unique;
}

struct PeakOwner {
    double expected = 0;
    double sum = 0;
    double power = 0;
    int order = 0;
};

struct PartialMatch {
    const SpectralPeak* peak = nullptr;
    double independentAmplitude = 0;
};

PartialMatch matchPartial(std::span<const SpectralPeak> peaks, std::span<const PeakOwner> owners,
                          double lo, double hi, double target, double minimum, double excessRatio = 1.35)
{
    PartialMatch best;
    double bestScore = 0;
    for (auto it = peakAtOrAbove(peaks, lo); it != peaks.end() && it->hz <= hi; ++it) {
        const double expected = owners[static_cast<std::size_t>(it - peaks.begin())].expected;
        // A previously explained peak can contribute to another pitch when
        // it is materially stronger than the lower note's adjacent partials.
        const double residual = expected > 0 && it->magnitude < excessRatio * expected
            ? 0 : it->magnitude - expected;
        if (residual < minimum)
            continue;
        const double distance = std::abs(target - it->hz) / (hi - lo);
        const double score = residual / (1 + 4 * distance * distance);
        if (score > bestScore) {
            bestScore = score;
            best = {&*it, residual};
        }
    }
    return best;
}

struct PitchActivity {
    double pitch = 0;
    double amplitude = 0;
};

struct FrequencyRange {
    double low, high;
};

bool sharedByNeighbor(std::span<const SpectralPeak> peaks, const SpectralPeak& partial,
                      double fundamental, double strongest)
{
    for (const auto& peak : peaks) {
        if (peak.hz > 0.52 * partial.hz)
            break;
        if (peak.magnitude < 0.30 * strongest)
            continue;
        const double ownOrder = std::round(peak.hz / fundamental);
        if (std::abs(peak.hz - ownOrder * fundamental) <= std::max(2.0, 0.012 * peak.hz))
            continue;
        const double otherOrder = std::round(partial.hz / peak.hz);
        if (otherOrder >= 2 && std::abs(partial.hz - otherOrder * peak.hz) <= std::max(2.5, 0.009 * partial.hz))
            return true;
    }
    return false;
}

void explainComb(std::span<const SpectralPeak> peaks, std::span<PeakOwner> owners,
                 double f1, double stiffness, const PartialMatch& fundamental, double strongest)
{
    const bool mixed = std::any_of(peaks.begin(), peaks.end(), [f1, strongest, stiffness](const auto& peak) {
        if (peak.magnitude < 0.35 * strongest)
            return false;
        const auto order = static_cast<int>(std::round(peak.hz / f1));
        if (order < 1)
            return true;
        const double nominal = order * f1;
        const double tolerance = std::max(2.5, 0.012 * nominal);
        return peak.hz < nominal - tolerance || peak.hz > partialHz(f1, order, stiffness) + tolerance;
    });
    std::array<const SpectralPeak*, kOwnershipPartials + 1> neighbors{};
    std::array<FrequencyRange, kOwnershipPartials + 1> bands{};
    for (int n = 1; n <= kOwnershipPartials; ++n) {
        const double nominal = f1 * n;
        const double stretched = partialHz(f1, n, stiffness);
        const double tolerance = std::max(1.6, 0.010 * nominal);
        bands[n] = {nominal - tolerance, stretched + tolerance};
        for (auto it = peakAtOrAbove(peaks, bands[n].low);
             it != peaks.end() && it->hz <= bands[n].high; ++it) {
            const auto previous = neighbors[n];
            if (!previous || it->magnitude > previous->magnitude)
                neighbors[n] = &*it;
        }
    }
    neighbors[1] = fundamental.peak;
    for (int n = 2; n <= kOwnershipPartials; ++n) {
        if (neighbors[n] && sharedByNeighbor(peaks, *neighbors[n], f1, strongest))
            neighbors[n] = nullptr;
    }

    auto nextUnmarked = peaks.begin();
    for (int n = 1; n <= kOwnershipPartials; ++n) {
        double envelope = fundamental.independentAmplitude / n;
        if (n > 1) {
            // Adjacent partials on the same string predict its local
            // spectral envelope. Ignore multiples of n, since they could
            // come from the same additional note whose f1 overlaps n.
            int lower = n - 1, upper = n + 1;
            while (lower > 1 && !neighbors[lower])
                --lower;
            while (upper <= kOwnershipPartials && (!neighbors[upper] || upper % n == 0))
                ++upper;
            if (upper <= kOwnershipPartials && upper - lower <= 5) {
                const double fraction = std::log(static_cast<double>(n) / lower) /
                    std::log(static_cast<double>(upper) / lower);
                const double below = lower == 1 ? fundamental.independentAmplitude : neighbors[lower]->magnitude;
                const double above = neighbors[upper]->magnitude;
                const double smooth = upper - lower == 2 && lower > 1
                    ? (below + above) * 0.5 : std::exp(std::lerp(std::log(below), std::log(above), fraction));
                envelope = std::max(envelope, smooth);
            }
        }
        // In a mixture, even a strong neighbor can be another string's
        // fundamental. Limit how far it can lift this source's envelope.
        if (mixed && n > 1)
            envelope = std::min(envelope, 1.18 * fundamental.independentAmplitude / n);
        for (auto it = std::max(peakAtOrAbove(peaks, bands[n].low), nextUnmarked);
             it != peaks.end() && it->hz <= bands[n].high; ++it) {
            auto& owner = owners[static_cast<std::size_t>(it - peaks.begin())];
            owner.order = owner.order > 0 ? std::min(owner.order, n) : n;
            owner.sum += envelope;
            owner.power += square(envelope);
            const double expected = owner.order <= 2 ? owner.sum : std::sqrt(owner.power);
            owner.expected = std::min(it->magnitude, std::max(0.58 * it->magnitude, expected));
            nextUnmarked = it + 1;
        }
    }
    const double level = fundamental.peak->magnitude;
    owners[static_cast<std::size_t>(fundamental.peak - peaks.data())] = {level, level, square(level), 1};
}

PitchActivity detectPitch(std::span<const SpectralPeak> peaks, std::span<PeakOwner> owners,
                          const PitchTemplate& pitch, double floor, double strongest, bool sustaining)
{
    const double tuningRange = sustaining ? 0.034 : 0.027;
    std::array<PartialMatch, kDetectionPartials + 1> comb{};
    comb[1] = matchPartial(peaks, owners, pitch.hz * (1 - tuningRange),
                           pitch.hz * (1 + tuningRange), pitch.hz, floor, sustaining ? 1.20 : 1.35);
    if (!comb[1].peak)
        return {};
    const double f1 = std::lerp(pitch.hz, comb[1].peak->hz, 0.55);
    int supports = 0;
    double amplitude = comb[1].independentAmplitude;
    for (int n = 2; n <= kDetectionPartials; ++n) {
        const double nominal = f1 * n;
        const double stretched = partialHz(f1, n, pitch.stiffness);
        const double tolerance = std::max(1.5, nominal * 0.008);
        comb[n] = matchPartial(peaks, owners, nominal - tolerance, stretched + tolerance,
                               (nominal + stretched) * 0.5, floor);
        if (!comb[n].peak)
            continue;
        // Weak window sidelobes and distant resonances are poor evidence
        // for a second played pitch.
        if (comb[n].independentAmplitude < 0.022 * comb[1].independentAmplitude) {
            comb[n] = {};
            continue;
        }
        ++supports;
        amplitude += comb[n].independentAmplitude / n;
    }

    const auto fundamental = static_cast<std::size_t>(comb[1].peak - peaks.data());
    if (owners[fundamental].expected > 0) {
        // A played note over an existing harmonic needs excess at several
        // orders. Release hysteresis tolerates phase cancellation in a chord.
        const double relative = owners[fundamental].order <= 2 ? 0.32 : 0.43;
        if (sustaining ? comb[1].independentAmplitude < 0.034 * strongest
                       : supports < 2 || (!comb[2].peak && !comb[3].peak) ||
                         comb[1].peak->magnitude < relative * strongest ||
                         comb[1].independentAmplitude < 0.075 * strongest)
            return {};
    }
    const double minimum = supports >= 2 ? 0.075 : sustaining ? 0.12 : 0.30;
    if (comb[1].peak->magnitude < minimum * strongest)
        return {};
    if (amplitude < std::max(floor, 0.017 * strongest))
        return {};

    explainComb(peaks, owners, f1, pitch.stiffness, comb[1], strongest);

    return {std::clamp(comb[1].peak->hz, pitch.hz * 0.973, pitch.hz * 1.027), amplitude};
}

// Limit each frame to a set of pitches that can occupy distinct strings.
bool assignString(std::size_t candidate, std::span<const PitchTemplate> templates,
                  std::array<std::size_t, kMaxStrings>& assigned, unsigned& visited,
                  int stringCount)
{
    for (int i = 0; i < stringCount; ++i) {
        const unsigned bit = 1u << i;
        if (!(templates[candidate].strings & bit) || (visited & bit))
            continue;
        visited |= bit;
        if (assigned[i] == templates.size() ||
            assignString(assigned[i], templates, assigned, visited, stringCount)) {
            assigned[i] = candidate;
            return true;
        }
    }
    return false;
}

struct TimedActivity : PitchActivity {
    double time = 0;
};

struct NoteTrack {
    std::vector<TimedActivity> history;
    double peak = 0;
    double rearmLevel = 0;
    int gap = 0;
};

double crossing(const TimedActivity& a, const TimedActivity& b, double level)
{
    const double fraction = a.amplitude != b.amplitude
        ? std::clamp((level - a.amplitude) / (b.amplitude - a.amplitude), 0.0, 1.0) : 0.5;
    return std::lerp(a.time, b.time, fraction);
}

struct NoteCandidate {
    NoteObservation note;
    double peakAmplitude = 0;
    std::vector<TimedActivity> history;
};

void emitNote(std::span<const TimedActivity> history, std::vector<NoteCandidate>& output,
              double noiseFloor, bool openEnded)
{
    if (history.size() < 5)
        return;
    const auto first = std::find_if(history.begin(), history.end(), [](const auto& p) { return p.pitch > 0; });
    const auto last = std::find_if(history.rbegin(), history.rend(), [](const auto& p) { return p.pitch > 0; });
    const auto present = std::count_if(history.begin(), history.end(), [](const auto& p) { return p.pitch > 0; });
    if (present < 6 || last->time - first->time < 5 * kHopSec - 1e-9)
        return;

    double localPeak = 0;
    double peak = 0;
    for (const auto& point : history) {
        peak = std::max(peak, point.amplitude);
        if (point.time <= first->time + 0.055)
            localPeak = std::max(localPeak, point.amplitude);
    }
    const double attackLevel = localPeak * 0.46;
    auto attack = std::find_if(first, history.end(), [attackLevel](const auto& point) {
        return point.amplitude >= attackLevel;
    });

    NoteObservation note;
    note.onsetSec = attack == history.begin() ? attack->time : crossing(*(attack - 1), *attack, attackLevel);
    note.offsetSec = history.back().time + kHopSec;
    if (!openEnded) {
        // Preserve soft decays. For a fast cutoff, use the midpoint of the
        // locally smoothed release to undo the centered window's time spread.
        const auto end = last.base() - 1;
        const double sustain = (end - history.begin() >= 6) ? (end - 6)->amplitude : end->amplitude;
        const double releaseLevel = std::max(0.025 * peak, 0.46 * sustain);
        auto release = end;
        while (release > attack && release->amplitude < releaseLevel)
            --release;
        if (release + 1 != history.end())
            note.offsetSec = crossing(*release, *(release + 1), releaseLevel);
    }
    if (note.offsetSec - note.onsetSec < 0.036)
        return;

    double pitchSum = 0, weight = 0;
    for (const auto& point : history) {
        if (point.pitch > 0 && point.time >= note.onsetSec && point.time <= note.offsetSec) {
            pitchSum += point.amplitude * point.pitch;
            weight += point.amplitude;
        }
    }
    if (weight <= 0)
        return;
    note.pitchHz = pitchSum / weight;
    note.velocity = std::clamp(std::sqrt(peak), 0.0, 1.0);
    note.snrDb = std::max(0.0, 20 * std::log10(peak / noiseFloor));
    output.push_back({note, peak, {history.begin(), history.end()}});
}

void trackActivity(NoteTrack& track, PitchActivity activity, double time, double noiseFloor,
                   std::vector<NoteCandidate>& output)
{
    if (activity.amplitude <= 0.02 * track.peak)
        activity = {};
    if (track.history.empty()) {
        if (activity.pitch <= 0 || activity.amplitude <= track.rearmLevel) {
            track.rearmLevel = std::max(activity.amplitude * 1.3, track.rearmLevel * 0.995);
            return;
        }
        track.history.push_back(TimedActivity{{}, std::max(0.0, time - kHopSec)});
    }

    // Split a re-strike when the level has dropped well below both attacks.
    // Keep shallower valleys within one sustain to tolerate chord beating.
    if (activity.pitch > 0 && track.history.size() >= 14 && activity.amplitude > 0.40 * track.peak) {
        const auto recent = std::span(track.history).last(7);
        const auto dip = std::min_element(recent.begin(), recent.end(),
                                         [](const auto& a, const auto& b) { return a.amplitude < b.amplitude; });
        const double dipLimit = 0.16 * std::min(track.peak, activity.amplitude);
        const bool sustainedDip = (dip != recent.begin() && (dip - 1)->amplitude < dipLimit) ||
            (dip + 1 != recent.end() && (dip + 1)->amplitude < dipLimit);
        if (dip->amplitude < dipLimit && sustainedDip &&
            track.history.back().amplitude >= 0.18 * track.peak) {
            const auto split = track.history.size() - recent.size()
                + static_cast<std::size_t>(dip - recent.begin());
            emitNote(std::span(track.history).first(split + 1), output, noiseFloor, false);
            track.history.erase(track.history.begin(), track.history.begin() + split);
            track.peak = 0;
            for (const auto& point : track.history)
                track.peak = std::max(track.peak, point.amplitude);
        }
    }

    track.history.push_back(TimedActivity{activity, time});
    track.peak = std::max(track.peak, activity.amplitude);
    track.gap = activity.pitch > 0 ? 0 : track.gap + 1;
    if (track.gap >= 7) {
        emitNote(track.history, output, noiseFloor, false);
        track.history.clear();
        track.rearmLevel = 0.04 * track.peak;
        track.peak = 0;
        track.gap = 0;
    }
}

int harmonicOrderOf(const NoteObservation& note, const NoteObservation& lower)
{
    if (!(lower.pitchHz > 0) || note.pitchHz <= lower.pitchHz)
        return 0;
    const double ratio = note.pitchHz / lower.pitchHz;
    const int order = static_cast<int>(std::lround(ratio));
    if (order < 2 || std::abs(ratio - order) > std::min(0.35, 0.022 * order))
        return 0;
    return order;
}

bool isHarmonicOf(const NoteObservation& note, const NoteObservation& lower)
{
    return harmonicOrderOf(note, lower) >= 2;
}

double peakInBand(std::span<const SpectralPeak> peaks, double lo, double hi)
{
    double best = 0;
    for (auto peak = peakAtOrAbove(peaks, lo); peak != peaks.end() && peak->hz <= hi; ++peak)
        best = std::max(best, peak->magnitude);
    return best;
}

double harmonicBandEnergy(std::span<const SpectralPeak> peaks, double fundamental, int order)
{
    const double nominal = fundamental * order;
    const double stretched = partialHz(fundamental, order, 0.0005);
    const double guard = 0.35 * fundamental;
    const double lo = std::max(nominal - guard, nominal * 0.985);
    const double hi = std::min(nominal + guard, stretched * 1.015);
    double power = 0;
    for (auto peak = peakAtOrAbove(peaks, lo); peak != peaks.end() && peak->hz <= hi; ++peak)
        power += square(peak->magnitude);
    return std::sqrt(power);
}

bool hasFundamentalAttack(std::span<const FeatureFrame> frames, const NoteObservation& note)
{
    const auto begin = std::lower_bound(frames.begin(), frames.end(), note.onsetSec - 0.055,
                                        [](const auto& frame, double t) { return sampleTime(frame) < t; });
    double before = 0, after = 0;
    for (auto it = begin; it != frames.end() && sampleTime(*it) <= note.onsetSec + 0.027; ++it) {
        const double level = peakInBand(it->peaks, 0.968 * note.pitchHz, 1.032 * note.pitchHz);
        auto& maxLevel = sampleTime(*it) < note.onsetSec - 0.020 ? before : after;
        maxLevel = std::max(maxLevel, level);
    }
    return after > 1.45 * before;
}

// Sliding-window maximum of each frame's strongest spectral peak over +-1.0 s.
// Keeps note acceptance thresholds strictly scale-invariant while rejecting
// faint sympathetic ringing, bleed, and release transients during quiet gaps.
std::vector<double> localPlayingEnvelope(std::span<const FeatureFrame> frames)
{
    std::vector<double> strongest(frames.size(), 0.0);
    for (std::size_t i = 0; i < frames.size(); ++i) {
        double level = 0;
        for (const auto& peak : frames[i].peaks)
            level = std::max(level, peak.magnitude);
        strongest[i] = level;
    }
    std::vector<double> envelope(frames.size(), 0.0);
    if (frames.empty())
        return envelope;

    const auto radius = static_cast<std::size_t>(std::lround(1.0 / kHopSec));
    std::deque<std::size_t> window;
    std::size_t right = 0;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const std::size_t hi = std::min(frames.size() - 1, i + radius);
        while (right <= hi) {
            while (!window.empty() && strongest[window.back()] <= strongest[right])
                window.pop_back();
            window.push_back(right);
            ++right;
        }
        const std::size_t lo = i > radius ? i - radius : 0;
        while (!window.empty() && window.front() < lo)
            window.pop_front();
        envelope[i] = strongest[window.front()];
    }
    return envelope;
}

// Compare higher partials of `lower` that coincide with upper harmonics of
// `candidate` (k * order, k = 2..4) against immediately adjacent non-multiple
// partials (k * order +- 1), excluding neighbors owned by unrelated chord
// voices. Omitting k = 1 keeps the test immune to pickup/body attenuation of
// `lower`'s fundamental, while an independently struck string at order * f0
// still elevates its 2nd-4th harmonics above `lower`'s adjacent odd/non-multiple
// partials.
std::optional<double> harmonicCombParity(std::span<const FeatureFrame> frames,
                                         std::span<const NoteCandidate> candidates,
                                         std::span<const std::uint8_t> alive,
                                         std::size_t candidateIndex, std::size_t lowerIndex,
                                         int order,
                                         std::optional<double> overrideOnset = std::nullopt,
                                         std::optional<double> overrideOffset = std::nullopt)
{
    const auto& hi = candidates[candidateIndex].note;
    const auto& lo = candidates[lowerIndex].note;
    const double hiOnset = overrideOnset.value_or(hi.onsetSec);
    const double hiOffset = overrideOffset.value_or(hi.offsetSec);
    double startSec = std::max(hiOnset, lo.onsetSec) + 0.012;
    double endSec = std::min({hiOffset - 0.008, lo.offsetSec, hiOnset + 0.160});
    if (endSec <= startSec) {
        startSec = std::max(hiOnset, lo.onsetSec);
        endSec = std::min({hiOffset, lo.offsetSec, hiOnset + 0.160});
        if (endSec <= startSec + 0.5 * kHopSec)
            return std::nullopt;
    }

    auto it = std::lower_bound(frames.begin(), frames.end(), startSec,
                               [](const auto& frame, double t) { return sampleTime(frame) < t; });
    double multipleSum = 0;
    double nonMultipleSum = 0;
    double hiFundamentalSum = 0;
    int comparedBands = 0;
    for (; it != frames.end() && sampleTime(*it) <= endSec; ++it) {
        const double time = sampleTime(*it);
        const auto collidesUnrelated = [&](double hz) {
            for (std::size_t j = 0; j < candidates.size(); ++j) {
                if (!alive[j] || j == candidateIndex || j == lowerIndex)
                    continue;
                const auto& other = candidates[j].note;
                if (time < other.onsetSec - 0.020 || time > other.offsetSec + 0.020)
                    continue;
                // Do not let sibling overtone candidates of `lo` mask `lo`'s own partials.
                if (isHarmonicOf(other, lo))
                    continue;
                const double ratio = hz / other.pitchHz;
                const double otherOrder = std::round(ratio);
                if (otherOrder >= 1 && otherOrder <= kMaxPartial &&
                    std::abs(ratio - otherOrder) <= std::max(0.022 * otherOrder, 2.5 / other.pitchHz))
                    return true;
            }
            return false;
        };

        const double hiF0 = harmonicBandEnergy(it->peaks, lo.pitchHz, order);
        for (int k = 2; k <= 4; ++k) {
            const int h = k * order;
            if (lo.pitchHz * (h + 1) > 11500.0)
                break;
            const bool prevBlocked = collidesUnrelated(lo.pitchHz * (h - 1));
            const bool nextBlocked = collidesUnrelated(lo.pitchHz * (h + 1));
            if (prevBlocked && nextBlocked)
                continue;
            const double pm = harmonicBandEnergy(it->peaks, lo.pitchHz, h);
            const double prev = prevBlocked ? 0.0 : harmonicBandEnergy(it->peaks, lo.pitchHz, h - 1);
            const double next = nextBlocked ? 0.0 : harmonicBandEnergy(it->peaks, lo.pitchHz, h + 1);
            const double neighbor = (!prevBlocked && !nextBlocked)
                ? 0.5 * (prev + next) : (!prevBlocked ? prev : next);
            multipleSum += pm;
            nonMultipleSum += neighbor;
            hiFundamentalSum += hiF0;
            ++comparedBands;
        }
    }
    if (comparedBands == 0)
        return std::nullopt;
    // Scale the denominator floor with the candidate's own fundamental so an
    // overtone whose upper partials faded below the room noise floor cannot
    // masquerade as an independent higher string.
    const double denom = std::max(nonMultipleSum, 0.05 * hiFundamentalSum);
    if (denom <= 1e-7)
        return std::nullopt;
    return multipleSum / denom;
}

bool hasBroadbandAttack(std::span<const FeatureFrame> frames, double onsetSec)
{
    if (frames.size() < 12)
        return false;
    const int center = std::clamp(static_cast<int>(std::lround(onsetSec / kHopSec)),
                                  0, static_cast<int>(frames.size()) - 1);
    const auto frameMetrics = [&](int f, double& percSum, double& rawSum, double& hfFluxNorm) {
        percSum = 0;
        rawSum = 0;
        double hfFlux = 0;
        double hfPrev = 0;
        const auto& frame = frames[static_cast<std::size_t>(f)];
        for (int b = 0; b < kVqtBins; ++b) {
            const double raw = std::expm1(static_cast<double>(frame.raw[static_cast<std::size_t>(b)]));
            const double perc = std::expm1(static_cast<double>(frame.percussive[static_cast<std::size_t>(b)]));
            rawSum += raw;
            percSum += perc;
            if (b >= 120 && f >= 2) {
                const double prev = std::expm1(static_cast<double>(std::max(
                    frames[static_cast<std::size_t>(f - 1)].raw[static_cast<std::size_t>(b)],
                    frames[static_cast<std::size_t>(f - 2)].raw[static_cast<std::size_t>(b)])));
                hfFlux += std::max(0.0, raw - prev);
                hfPrev += prev;
            }
        }
        const double hfDen = hfPrev + 0.05 * rawSum;
        hfFluxNorm = hfDen > 0 ? hfFlux / hfDen : 0.0;
    };

    double percPeak = 0;
    double percFracPeak = 0;
    double hfFluxPeak = 0;
    for (int d = -2; d <= 2; ++d) {
        const int f = std::clamp(center + d, 0, static_cast<int>(frames.size()) - 1);
        double p = 0, r = 0, hf = 0;
        frameMetrics(f, p, r, hf);
        percPeak = std::max(percPeak, p);
        if (r > 0)
            percFracPeak = std::max(percFracPeak, p / r);
        hfFluxPeak = std::max(hfFluxPeak, hf);
    }
    double percPre = 0;
    int preCount = 0;
    for (int d = -8; d <= -3; ++d) {
        const int f = center + d;
        if (f < 0 || f >= static_cast<int>(frames.size()))
            continue;
        double p = 0, r = 0, hf = 0;
        frameMetrics(f, p, r, hf);
        percPre += p;
        ++preCount;
    }
    const double percJump = (preCount > 0 && percPre > 0) ? percPeak / (percPre / preCount) : 1.0;
    return (percJump >= 1.25 || hfFluxPeak >= 0.16) && percFracPeak >= 0.22;
}

bool lacksSubharmonicSupport(std::span<const FeatureFrame> frames,
                             std::span<const NoteCandidate> candidates,
                             std::span<const std::uint8_t> alive,
                             std::size_t lowerIndex, std::size_t higherIndex, int order)
{
    const auto& lo = candidates[lowerIndex].note;
    const auto& hi = candidates[higherIndex].note;
    const double startSec = std::max(lo.onsetSec, hi.onsetSec) + 0.008;
    const double endSec = std::min({lo.offsetSec, hi.offsetSec, lo.onsetSec + 0.180});
    if (endSec <= startSec + 0.5 * kHopSec)
        return false;

    auto it = std::lower_bound(frames.begin(), frames.end(), startSec,
                               [](const auto& frame, double t) { return sampleTime(frame) < t; });
    double loF0Sum = 0;
    double hiF0Sum = 0;
    double nonMultSum = 0;
    int nonMultBands = 0;
    int framesChecked = 0;
    for (; it != frames.end() && sampleTime(*it) <= endSec; ++it) {
        const double time = sampleTime(*it);
        const auto collidesUnrelated = [&](double hz) {
            for (std::size_t j = 0; j < candidates.size(); ++j) {
                if (!alive[j] || j == lowerIndex || j == higherIndex)
                    continue;
                const auto& other = candidates[j].note;
                if (time < other.onsetSec - 0.020 || time > other.offsetSec + 0.020)
                    continue;
                if (isHarmonicOf(other, lo) || isHarmonicOf(other, hi) ||
                    isHarmonicOf(lo, other) || isHarmonicOf(hi, other))
                    continue;
                const double ratio = hz / other.pitchHz;
                const double otherOrder = std::round(ratio);
                if (otherOrder >= 1 && otherOrder <= kMaxPartial &&
                    std::abs(ratio - otherOrder) <= std::max(0.022 * otherOrder, 2.5 / other.pitchHz))
                    return true;
            }
            return false;
        };

        int frameBands = 0;
        double frameNonMult = 0;
        // Check odd non-multiple partials (3, 5, 7) so a second body mode near
        // 2 * f0 (e.g. T1 ~207 Hz above A0 ~105 Hz) cannot masquerade as string
        // harmonic support for a brief subharmonic resonance.
        for (int n : {3, 5, 7}) {
            if (n % order == 0)
                continue;
            if (lo.pitchHz * n > 11000.0)
                break;
            if (collidesUnrelated(lo.pitchHz * n))
                continue;
            frameNonMult += harmonicBandEnergy(it->peaks, lo.pitchHz, n);
            ++frameBands;
        }
        if (frameBands == 0)
            continue;
        loF0Sum += harmonicBandEnergy(it->peaks, lo.pitchHz, 1);
        hiF0Sum += harmonicBandEnergy(it->peaks, hi.pitchHz, 1);
        nonMultSum += frameNonMult;
        nonMultBands += frameBands;
        ++framesChecked;
    }
    if (framesChecked == 0 || nonMultBands == 0 || hiF0Sum <= 1e-7)
        return false;
    const double avgNonMult = nonMultSum / nonMultBands;
    const double avgLoF0 = loF0Sum / framesChecked;
    const double avgHiF0 = hiF0Sum / framesChecked;
    const double refLo = std::max(avgLoF0, 0.35 * avgHiF0);
    return avgHiF0 > 1.10 * avgLoF0 && avgNonMult < 0.16 * refLo && avgNonMult < 0.08 * avgHiF0;
}

bool passesLocalDynamicsGate(std::span<const double> localEnvelope, double onsetSec,
                             double duration, double peakAmplitude)
{
    if (localEnvelope.empty())
        return true;
    const auto frameIndex = static_cast<std::size_t>(std::clamp<std::int64_t>(
        std::llround(onsetSec / kHopSec),
        0, static_cast<std::int64_t>(localEnvelope.size() - 1)));
    const double localPeak = localEnvelope[frameIndex];
    // Brief transients require stronger local energy than sustained notes.
    const double briefBlend = std::clamp((0.100 - duration) / (0.100 - 0.060), 0.0, 1.0);
    const double minRelative = std::lerp(0.075, 0.19, briefBlend);
    return !(localPeak > 0 && peakAmplitude < minRelative * localPeak);
}

// Split rapid same-pitch re-strikes on sustaining notes using independent
// broadband attack evidence (HPSS percussive fraction + HF spectral flux)
// paired with narrow-band reassigned STFT and collision-aware VQT harmonic renewal.
std::vector<NoteObservation> splitSustainedRestrikes(std::span<const FeatureFrame> frames,
                                                     std::span<const NoteCandidate> candidates,
                                                     std::span<const std::uint8_t> alive,
                                                     std::span<const std::size_t> byPitch,
                                                     std::span<const double> localEnvelope,
                                                     double noiseFloor)
{
    struct FrameAttackSummary {
        double percSum = 0;
        double percFrac = 0;
        double hfFluxNorm = 0;
    };
    std::vector<FrameAttackSummary> attackSummary(frames.size());
    for (std::size_t t = 0; t < frames.size(); ++t) {
        double percSum = 0, rawSum = 0, hfFlux = 0, hfPrev = 0;
        for (int b = 0; b < kVqtBins; ++b) {
            const double raw = std::expm1(static_cast<double>(frames[t].raw[b]));
            const double perc = std::expm1(static_cast<double>(frames[t].percussive[b]));
            rawSum += raw;
            percSum += perc;
            if (b >= 120 && t >= 2) {
                const double prev = std::expm1(static_cast<double>(
                    std::max(frames[t - 1].raw[b], frames[t - 2].raw[b])));
                hfFlux += std::max(0.0, raw - prev);
                hfPrev += prev;
            }
        }
        attackSummary[t].percSum = percSum;
        attackSummary[t].percFrac = rawSum > 0 ? percSum / rawSum : 0.0;
        const double hfDen = hfPrev + 0.05 * rawSum;
        attackSummary[t].hfFluxNorm = hfDen > 0 ? hfFlux / hfDen : 0.0;
    }

    const auto vqtBand = [](const std::array<float, kVqtBins>& bins, double hz) {
        if (hz <= kVqtStartHz)
            return 0.0;
        const int center = std::clamp(
            static_cast<int>(std::lround(kBinsPerOctave * std::log2(hz / kVqtStartHz))),
            0, kVqtBins - 1);
        double best = 0;
        for (int b = std::max(0, center - 1); b <= std::min(kVqtBins - 1, center + 1); ++b)
            best = std::max(best, std::expm1(static_cast<double>(bins[static_cast<std::size_t>(b)])));
        return best;
    };

    // Track known attack timestamps per surviving note so higher notes know
    // when a lower or unrelated chord voice was struck or re-struck.
    std::vector<std::vector<double>> noteAttacks(candidates.size());
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (alive[i])
            noteAttacks[i].push_back(candidates[i].note.onsetSec);
    }

    std::vector<NoteObservation> filtered;
    filtered.reserve(candidates.size());
    constexpr int kRestrikePartials = 6;
    const auto frameCount = static_cast<int>(frames.size());

    for (const std::size_t idx : byPitch) {
        if (!alive[idx])
            continue;
        const auto& candidate = candidates[idx];
        const auto& note = candidate.note;
        const double duration = note.offsetSec - note.onsetSec;
        if (frameCount < 20 || duration < 0.115 || !(note.pitchHz > 0)) {
            filtered.push_back(note);
            continue;
        }

        const int startFrame = std::clamp(static_cast<int>(std::lround(note.onsetSec / kHopSec)),
                                          0, frameCount - 1);
        const int endFrame = std::clamp(static_cast<int>(std::lround(note.offsetSec / kHopSec)),
                                        startFrame, frameCount - 1);
        const int padLo = std::max(0, startFrame - 8);
        const int padHi = std::min(frameCount - 1, endFrame + 8);
        const int spanLen = padHi - padLo + 1;

        int partialCount = 0;
        for (int k = 1; k <= kRestrikePartials; ++k) {
            if (note.pitchHz * k > 7800.0)
                break;
            partialCount = k;
        }
        if (partialCount < 1) {
            filtered.push_back(note);
            continue;
        }

        // Precompute local VQT partial envelopes, narrow-band STFT f0, and comb-subtracted activity.
        std::vector<std::array<double, kRestrikePartials + 1>> energy(static_cast<std::size_t>(spanLen));
        std::vector<double> stftF0(static_cast<std::size_t>(spanLen), 0.0);
        std::vector<double> act(static_cast<std::size_t>(spanLen), 0.0);
        double noteF0Peak = 0;
        double noteStftPeak = 0;
        double noteActPeak = 0;
        for (int f = padLo; f <= padHi; ++f) {
            const auto li = static_cast<std::size_t>(f - padLo);
            const auto& frame = frames[static_cast<std::size_t>(f)];
            for (int k = 1; k <= partialCount; ++k)
                energy[li][static_cast<std::size_t>(k)] = vqtBand(frame.raw, note.pitchHz * k);
            stftF0[li] = peakInBand(frame.peaks, 0.975 * note.pitchHz, 1.025 * note.pitchHz);
            if (f >= startFrame && f <= endFrame) {
                noteF0Peak = std::max(noteF0Peak, energy[li][1]);
                noteStftPeak = std::max(noteStftPeak, stftF0[li]);
            }
        }
        for (const auto& point : candidate.history) {
            const int f = static_cast<int>(std::lround(point.time / kHopSec));
            if (f >= padLo && f <= padHi) {
                const auto li = static_cast<std::size_t>(f - padLo);
                act[li] = std::max(act[li], point.amplitude);
                if (f >= startFrame && f <= endFrame)
                    noteActPeak = std::max(noteActPeak, point.amplitude);
            }
        }
        if (!(noteF0Peak > 0) || !(noteStftPeak > 0)) {
            filtered.push_back(note);
            continue;
        }

        const int scanBegin = std::max(padLo + 8, static_cast<int>(std::ceil((note.onsetSec + 0.060) / kHopSec)));
        const int scanEnd = std::min(padHi - 8, static_cast<int>(std::floor((note.offsetSec - 0.048) / kHopSec)));
        std::vector<double> scores(static_cast<std::size_t>(spanLen), 0.0);
        const auto localIdx = [padLo](int f) { return static_cast<std::size_t>(f - padLo); };

        for (int f = scanBegin; f <= scanEnd; ++f) {
            const double time = f * kHopSec;

            // Guard 1: independent broadband / percussive attack transient.
            double percFracPeak = 0, percPeak = 0, hfFluxPeak = 0;
            for (int d = -2; d <= 2; ++d) {
                const auto& s = attackSummary[static_cast<std::size_t>(f + d)];
                percFracPeak = std::max(percFracPeak, s.percFrac);
                percPeak = std::max(percPeak, s.percSum);
                hfFluxPeak = std::max(hfFluxPeak, s.hfFluxNorm);
            }
            double percPre = 0;
            for (int d = -8; d <= -3; ++d)
                percPre += attackSummary[static_cast<std::size_t>(f + d)].percSum;
            percPre /= 6.0;
            const double percJump = percPre > 0 ? percPeak / percPre : 1.0;
            // Require a genuine impulsive increase in transient energy (not
            // merely high stationary percFrac from ambient microphone noise).
            const bool hasPercImpulse = percJump >= 1.22 || hfFluxPeak >= 0.15;
            const bool hasTransient = hasPercImpulse &&
                (percFracPeak >= 0.30 || (percFracPeak >= 0.24 && (percJump >= 1.35 || hfFluxPeak >= 0.18)));
            if (!hasTransient)
                continue;

            // Guard 2: pitch-specific VQT fundamental jump + post-attack sustain.
            double f0Valley = energy[localIdx(f)][1];
            for (int d = -4; d <= 0; ++d)
                f0Valley = std::min(f0Valley, energy[localIdx(f + d)][1]);
            double f0Post = 0, f0Sustain = 0;
            for (int d = 1; d <= 7; ++d)
                f0Post = std::max(f0Post, energy[localIdx(f + d)][1]);
            for (int d = 2; d <= 6; ++d)
                f0Sustain += energy[localIdx(f + d)][1];
            f0Sustain /= 5.0;
            const double f0Eps = 0.02 * noteF0Peak;
            const double f0Jump = f0Post / (f0Valley + f0Eps);
            const double f0SustainJump = f0Sustain / (f0Valley + f0Eps);
            if (f0Jump < 1.55 || f0SustainJump < 1.30 || f0Post < 0.18 * noteF0Peak)
                continue;

            // Guard 3: identify simultaneous attacks on other voices to mask colliding
            // upper partials and tighten pitch-specific confirmation in polyphony.
            bool anyOtherAttack = false;
            bool lowerHarmonicAttack = false;
            std::array<bool, kRestrikePartials + 1> partialBlocked{};
            for (std::size_t j = 0; j < candidates.size(); ++j) {
                if (!alive[j] || j == idx)
                    continue;
                const bool otherAttackNear = std::any_of(
                    noteAttacks[j].begin(), noteAttacks[j].end(),
                    [time](double at) { return std::abs(at - time) <= 0.052; });
                if (!otherAttackNear)
                    continue;
                anyOtherAttack = true;
                const auto& other = candidates[j].note;
                if (isHarmonicOf(note, other))
                    lowerHarmonicAttack = true;
                for (int k = 2; k <= partialCount; ++k) {
                    const double hz = note.pitchHz * k;
                    const double ratio = hz / other.pitchHz;
                    const double order = std::round(ratio);
                    if (order >= 1 && order <= kMaxPartial &&
                        std::abs(ratio - order) <= std::max(0.030 * order, 3.0 / other.pitchHz))
                        partialBlocked[static_cast<std::size_t>(k)] = true;
                }
            }
            // A fresh bass note should not mask a repeated upper string
            // when its own fundamental and at least two overtones can be
            // measured separately from that bass.
            const int stftMaxPart = std::min(partialCount, 4);
            const auto freeOvertones = std::count(partialBlocked.begin() + 2,
                                                  partialBlocked.begin() + 1 + stftMaxPart, false);
            const bool crowded = anyOtherAttack && (lowerHarmonicAttack || freeOvertones < 2);
            if (crowded && f0Jump < 1.90)
                continue;

            // Guard 4: narrow-band reassigned STFT fundamental & comb-subtracted activity
            // confirmation (immune to VQT adjacent-semitone lobe bleed and lower overtones).
            const double localPeak = localEnvelope.empty() ? 0.0 : localEnvelope[static_cast<std::size_t>(f)];
            std::array<double, 6> stftPreBuf{};
            for (int d = -8; d <= -3; ++d)
                stftPreBuf[static_cast<std::size_t>(d + 8)] = stftF0[localIdx(f + d)];
            std::sort(stftPreBuf.begin(), stftPreBuf.end());
            const double stftPreMed = stftPreBuf[3];
            double stftVal = stftF0[localIdx(f)];
            for (int d = -4; d <= 1; ++d)
                stftVal = std::min(stftVal, stftF0[localIdx(f + d)]);
            double stftPost = 0;
            for (int d = 1; d <= 8; ++d)
                stftPost = std::max(stftPost, stftF0[localIdx(f + d)]);
            const double stftValJump = stftPost / std::max(stftVal, 0.05 * noteStftPeak);
            const double stftPreJump = stftPreMed > 0 ? stftPost / stftPreMed : (stftPost > 0 ? 9.0 : 1.0);
            if (localPeak > 0 && stftPost < (anyOtherAttack ? 0.18 : 0.14) * localPeak)
                continue;
            const bool strongImpulse = percFracPeak >= 0.45 && (percJump >= 1.40 || hfFluxPeak >= 0.22);
            const double minStftValJump = crowded ? 1.75 : (strongImpulse ? 1.25 : 1.40);
            if (stftValJump < minStftValJump)
                continue;
            if (crowded && stftPreJump < 1.25 && stftVal > 0.45 * stftPost)
                continue;

            // Narrow-band reassigned STFT clean partial comb jump (k = 1..4).
            double stftCombPre = 0, stftCombPost = 0;
            int stftPartRise = 0;
            int stftCleanParts = 0;
            for (int k = 1; k <= stftMaxPart; ++k) {
                if (k >= 2 && partialBlocked[static_cast<std::size_t>(k)])
                    continue;
                ++stftCleanParts;
                double pPre = 0, pPost = 0;
                const double khz = note.pitchHz * k;
                for (int d = -7; d <= -3; ++d)
                    pPre += peakInBand(frames[static_cast<std::size_t>(f + d)].peaks, 0.975 * khz, 1.025 * khz);
                pPre /= 5.0;
                for (int d = 2; d <= 8; ++d)
                    pPost = std::max(pPost, peakInBand(frames[static_cast<std::size_t>(f + d)].peaks, 0.975 * khz, 1.025 * khz));
                const double w = 1.0 / k;
                stftCombPre += w * pPre;
                stftCombPost += w * pPost;
                if (pPost > 1.30 * std::max(pPre, 0.02 * noteStftPeak / k))
                    ++stftPartRise;
            }
            const double stftCombJump = stftCombPre > 0
                ? stftCombPost / stftCombPre : (stftCombPost > 0 ? 9.0 : 1.0);
            const double minStftCombJump = crowded ? 1.50 : (strongImpulse ? 1.16 : 1.28);
            if (stftCombJump < minStftCombJump)
                continue;
            if (anyOtherAttack && stftCleanParts >= 2 && stftPartRise < 2)
                continue;

            // Comb-subtracted STFT activity check (guards against lower-harmonic bleed & dead tails).
            if (noteActPeak > 0) {
                std::array<double, 5> actPreBuf{};
                for (int d = -7; d <= -3; ++d)
                    actPreBuf[static_cast<std::size_t>(d + 7)] = act[localIdx(f + d)];
                std::sort(actPreBuf.begin(), actPreBuf.end());
                const double actPreMed = actPreBuf[2];
                double actPost = 0;
                for (int d = 1; d <= 8; ++d)
                    actPost = std::max(actPost, act[localIdx(f + d)]);
                if (actPost < 0.14 * noteActPeak)
                    continue;
                if (lowerHarmonicAttack &&
                    (actPost < 1.35 * std::max(actPreMed, 0.05 * noteActPeak) ||
                     (localPeak > 0 && actPost < 0.20 * localPeak)))
                    continue;
            }

            // Guard 5: collision-aware VQT multi-partial harmonic jump & impulsive flux.
            double sumPre = 0, sumPost = 0, fastFlux = 0;
            for (int k = 1; k <= partialCount; ++k) {
                if (k >= 2 && partialBlocked[static_cast<std::size_t>(k)])
                    continue;
                const auto pk = static_cast<std::size_t>(k);
                double v = energy[localIdx(f)][pk];
                for (int d = -4; d <= 0; ++d)
                    v = std::min(v, energy[localIdx(f + d)][pk]);
                double p = 0, scale = 0;
                for (int d = 1; d <= 7; ++d)
                    p = std::max(p, energy[localIdx(f + d)][pk]);
                for (int d = -6; d <= 6; ++d)
                    scale = std::max(scale, energy[localIdx(f + d)][pk]);
                const double w = 1.0 / std::sqrt(static_cast<double>(k));
                const double eps = std::max(0.04 * scale, 1e-12 * noteF0Peak);
                sumPre += w * (v + eps);
                sumPost += w * (p + eps);
                const double preStep = std::min(energy[localIdx(f)][pk], energy[localIdx(f - 1)][pk]);
                const double postStep = std::max(energy[localIdx(f + 2)][pk], energy[localIdx(f + 3)][pk]);
                const double step = std::log((postStep + eps) / (preStep + eps));
                if (step > 0)
                    fastFlux += w * step;
            }
            const double combJump = sumPre > 0 ? sumPost / sumPre : 1.0;
            if (combJump < 1.40 || fastFlux < 0.30)
                continue;

            scores[localIdx(f)] = fastFlux * std::log(f0Jump) * (0.5 + percFracPeak);
        }

        // Non-maximum suppression: pick strongest local peaks spaced >= 65 ms apart.
        struct SplitPeak {
            int frame;
            double score;
        };
        std::vector<SplitPeak> peaks;
        for (int f = scanBegin; f <= scanEnd; ++f) {
            const double s = scores[localIdx(f)];
            if (!(s > 0))
                continue;
            bool isMax = true;
            for (int d = -5; d <= 5; ++d) {
                if (d == 0)
                    continue;
                const int nf = f + d;
                if (nf >= scanBegin && nf <= scanEnd) {
                    const double ns = scores[localIdx(nf)];
                    if (ns > s || (ns == s && d < 0)) {
                        isMax = false;
                        break;
                    }
                }
            }
            if (isMax)
                peaks.push_back({f, s});
        }

        if (peaks.empty()) {
            filtered.push_back(note);
            continue;
        }

        std::sort(peaks.begin(), peaks.end(), [](const auto& a, const auto& b) {
            return a.score > b.score;
        });

        std::vector<double> splitTimes;
        for (const auto& pk : peaks) {
            // Refine split timestamp via 46% valley-to-peak crossing on VQT f0.
            int valleyFrame = pk.frame;
            for (int d = -4; d <= 0; ++d) {
                const int f = pk.frame + d;
                if (energy[localIdx(f)][1] < energy[localIdx(valleyFrame)][1])
                    valleyFrame = f;
            }
            int postFrame = pk.frame + 1;
            for (int d = 1; d <= 7; ++d) {
                const int f = pk.frame + d;
                if (energy[localIdx(f)][1] > energy[localIdx(postFrame)][1])
                    postFrame = f;
            }
            const double vVal = energy[localIdx(valleyFrame)][1];
            const double pVal = energy[localIdx(postFrame)][1];
            const double level = vVal + 0.46 * (pVal - vVal);
            double tSplit = pk.frame * kHopSec;
            for (int f = valleyFrame + 1; f <= postFrame; ++f) {
                const double a = energy[localIdx(f - 1)][1];
                const double b = energy[localIdx(f)][1];
                if (b >= level) {
                    const double frac = b != a ? std::clamp((level - a) / (b - a), 0.0, 1.0) : 0.5;
                    tSplit = ((f - 1) + frac) * kHopSec;
                    break;
                }
            }
            if (tSplit < note.onsetSec + 0.055 || tSplit > note.offsetSec - 0.042)
                continue;
            const bool tooClose = std::any_of(splitTimes.begin(), splitTimes.end(), [tSplit](double existing) {
                return std::abs(existing - tSplit) < 0.065;
            });
            if (!tooClose)
                splitTimes.push_back(tSplit);
        }

        if (splitTimes.empty()) {
            filtered.push_back(note);
            continue;
        }
        std::sort(splitTimes.begin(), splitTimes.end());

        // Build split sub-notes and verify each passes duration, local dynamics, and comb parity.
        std::vector<double> boundaries;
        boundaries.reserve(splitTimes.size() + 2);
        boundaries.push_back(note.onsetSec);
        for (double t : splitTimes)
            boundaries.push_back(t);
        boundaries.push_back(note.offsetSec);

        std::vector<NoteObservation> parts;
        parts.reserve(boundaries.size() - 1);
        for (std::size_t s = 0; s + 1 < boundaries.size(); ++s) {
            const double segOn = boundaries[s];
            const double segOff = boundaries[s + 1];
            if (segOff - segOn < 0.036)
                continue;
            double segPeak = 0, pitchSum = 0, weight = 0;
            for (const auto& point : candidate.history) {
                if (point.time >= segOn - 0.5 * kHopSec && point.time <= segOff + 0.5 * kHopSec) {
                    segPeak = std::max(segPeak, point.amplitude);
                    if (point.pitch > 0) {
                        pitchSum += point.amplitude * point.pitch;
                        weight += point.amplitude;
                    }
                }
            }
            if (segPeak <= 0)
                segPeak = candidate.peakAmplitude;
            if (s > 0 && !passesLocalDynamicsGate(localEnvelope, segOn, segOff - segOn, segPeak)) {
                if (!parts.empty())
                    parts.back().offsetSec = segOff;
                continue;
            }
            // Reject overtone-driven splits when a lower harmonically-related voice
            // attacked near `segOn` and post-split comb parity fails to show an
            // independently re-struck higher string.
            if (s > 0) {
                bool overtoneSplit = false;
                for (std::size_t j = 0; j < candidates.size(); ++j) {
                    if (!alive[j] || j == idx)
                        continue;
                    const auto& lower = candidates[j].note;
                    const int order = harmonicOrderOf(note, lower);
                    if (order < 2 || order > 6)
                        continue;
                    if (lower.onsetSec > segOn + 0.055 || lower.offsetSec <= segOn + 0.030)
                        continue;
                    const bool lowerAttackNear = std::any_of(
                        noteAttacks[j].begin(), noteAttacks[j].end(),
                        [segOn](double at) { return std::abs(at - segOn) <= 0.055; });
                    if (!lowerAttackNear)
                        continue;
                    const auto parity = harmonicCombParity(frames, candidates, alive, idx, j, order,
                                                           segOn, segOff);
                    if (parity && *parity < 1.40) {
                        overtoneSplit = true;
                        break;
                    }
                }
                if (overtoneSplit) {
                    if (!parts.empty())
                        parts.back().offsetSec = segOff;
                    continue;
                }
            }
            NoteObservation seg = note;
            seg.onsetSec = segOn;
            seg.offsetSec = segOff;
            if (weight > 0)
                seg.pitchHz = pitchSum / weight;
            seg.velocity = std::clamp(std::sqrt(segPeak), 0.0, 1.0);
            seg.snrDb = std::max(0.0, 20 * std::log10(segPeak / noiseFloor));
            parts.push_back(seg);
        }

        if (parts.empty()) {
            filtered.push_back(note);
        } else {
            for (std::size_t p = 1; p < parts.size(); ++p)
                noteAttacks[idx].push_back(parts[p].onsetSec);
            for (const auto& seg : parts)
                filtered.push_back(seg);
        }
    }

    std::stable_sort(filtered.begin(), filtered.end(), [](const auto& a, const auto& b) {
        return a.onsetSec < b.onsetSec;
    });
    return filtered;
}

std::vector<NoteObservation> reconcileNotes(std::span<const FeatureFrame> frames,
                                            std::span<const NoteCandidate> rawCandidates,
                                            double noiseFloor)
{
    // Pass 1: merge simultaneous near-unison duplicates, continuous-envelope
    // dropout fragments, and weak non-impulsive decaying-tail re-triggers.
    std::vector<NoteCandidate> merged;
    merged.reserve(rawCandidates.size());
    std::vector<std::size_t> sounding;
    for (const auto& candidate : rawCandidates) {
        const auto& note = candidate.note;
        std::erase_if(sounding, [&note, &merged](std::size_t i) {
            return merged[i].note.offsetSec + 0.140 < note.onsetSec;
        });
        const auto samePitch = std::find_if(sounding.begin(), sounding.end(), [&note, &merged](std::size_t i) {
            const double ratio = note.pitchHz / merged[i].note.pitchHz;
            return ratio >= 0.971 && ratio <= 1.030;
        });
        bool mergeIntoPrior = false;
        if (samePitch != sounding.end()) {
            const auto& prior = merged[*samePitch];
            const bool nearSimultaneous = note.onsetSec <= prior.note.onsetSec + 0.050 &&
                note.onsetSec <= prior.note.offsetSec + 0.030;
            const bool continuousDropout = note.onsetSec <= prior.note.offsetSec + 0.040 &&
                !hasFundamentalAttack(frames, note);
            const bool weakTailRetrigger = note.onsetSec <= prior.note.offsetSec + 0.140 &&
                candidate.peakAmplitude < 0.45 * prior.peakAmplitude &&
                !hasBroadbandAttack(frames, note.onsetSec);
            mergeIntoPrior = nearSimultaneous || continuousDropout || weakTailRetrigger;
        }
        if (mergeIntoPrior) {
            auto& prior = merged[*samePitch];
            const double priorWeight = prior.peakAmplitude * std::max(0.01, prior.note.offsetSec - prior.note.onsetSec);
            const double newWeight = candidate.peakAmplitude * std::max(0.01, note.offsetSec - note.onsetSec);
            if (newWeight > priorWeight)
                prior.note.pitchHz = note.pitchHz;
            prior.note.onsetSec = std::min(prior.note.onsetSec, note.onsetSec);
            prior.note.offsetSec = std::max(prior.note.offsetSec, note.offsetSec);
            prior.note.velocity = std::max(prior.note.velocity, note.velocity);
            prior.note.snrDb = std::max(prior.note.snrDb, note.snrDb);
            prior.peakAmplitude = std::max(prior.peakAmplitude, candidate.peakAmplitude);
            const double lastTime = prior.history.empty() ? -1.0 : prior.history.back().time;
            for (const auto& point : candidate.history) {
                if (point.time > lastTime + 1e-6)
                    prior.history.push_back(point);
            }
            continue;
        }
        sounding.push_back(merged.size());
        merged.push_back(candidate);
    }

    // Pass 2: gate faint residual/sympathetic/transient artifacts relative to
    // local playing dynamics (scale-invariant across arbitrary input gains).
    const auto localEnvelope = localPlayingEnvelope(frames);
    std::vector<NoteCandidate> candidates;
    candidates.reserve(merged.size());
    for (const auto& candidate : merged) {
        const double duration = candidate.note.offsetSec - candidate.note.onsetSec;
        if (!passesLocalDynamicsGate(localEnvelope, candidate.note.onsetSec, duration, candidate.peakAmplitude))
            continue;
        candidates.push_back(candidate);
    }

    // Pass 3: suppress overtone ghosts in pitch-ascending order so lower
    // fundamentals are resolved before their harmonic multiples.
    std::vector<std::size_t> byPitch(candidates.size());
    std::iota(byPitch.begin(), byPitch.end(), 0);
    std::stable_sort(byPitch.begin(), byPitch.end(), [&candidates](std::size_t a, std::size_t b) {
        return candidates[a].note.pitchHz < candidates[b].note.pitchHz;
    });

    std::vector<std::uint8_t> alive(candidates.size(), 1);
    for (const std::size_t idx : byPitch) {
        const auto& note = candidates[idx].note;
        const bool brief = note.offsetSec - note.onsetSec < 0.080;
        bool reject = false;
        for (std::size_t j = 0; j < candidates.size(); ++j) {
            if (!alive[j] || j == idx)
                continue;
            const auto& lower = candidates[j].note;
            const int order = harmonicOrderOf(note, lower);
            if (order < 2 || order > 6)
                continue;
            if (note.onsetSec < lower.onsetSec - 0.050 || note.onsetSec > lower.offsetSec + 0.025)
                continue;

            // Brief upper-partial artifact settling around a fundamental's attack.
            if (note.velocity < 0.45 * lower.velocity && note.offsetSec - note.onsetSec < 0.18 &&
                std::abs(note.onsetSec - lower.onsetSec) < 0.03 && note.offsetSec < lower.offsetSec - 0.12) {
                reject = true;
                break;
            }
            if (brief && note.onsetSec >= lower.onsetSec - 0.050 &&
                note.onsetSec <= lower.onsetSec + 0.025 &&
                note.offsetSec <= lower.offsetSec + 0.025 &&
                note.velocity <= 0.65 * lower.velocity) {
                const auto parity = harmonicCombParity(frames, candidates, alive, idx, j, order);
                if (!parity || *parity < 1.50) {
                    reject = true;
                    break;
                }
            }
            if (lower.offsetSec <= note.onsetSec + 0.030)
                continue;

            // An overtone emerging during an existing note's sustain needs a real
            // attack at its fundamental to count as a newly struck string.
            if (lower.onsetSec + 0.045 <= note.onsetSec) {
                if ((brief && note.velocity <= 0.28 * lower.velocity) || !hasFundamentalAttack(frames, note)) {
                    reject = true;
                    break;
                }
            }

            // Distinguish an independent chord voice at order * f0 from a single
            // string's overtone via collision-aware even/odd harmonic comb parity.
            const auto parity = harmonicCombParity(frames, candidates, alive, idx, j, order);
            if (parity && *parity < 1.40) {
                reject = true;
                break;
            }
        }
        if (reject)
            alive[idx] = 0;
    }

    // Pass 3b: suppress brief subharmonic body-mode ghosts (e.g. A0 ~105 Hz or
    // T1 ~207 Hz ringing briefly beneath a stronger sustained upper note at
    // 2x..4x) that lack independent odd harmonic partials (n = 3, 5, 7).
    // Iterate in pitch-ascending order so lower subharmonics (e.g. f0/4) are
    // resolved before higher ones (e.g. f0/2).
    for (const std::size_t idx : byPitch) {
        if (!alive[idx])
            continue;
        const auto& lo = candidates[idx].note;
        if (lo.offsetSec - lo.onsetSec >= 0.120)
            continue;
        for (std::size_t j = 0; j < candidates.size(); ++j) {
            if (!alive[j] || j == idx)
                continue;
            const auto& hi = candidates[j].note;
            const int order = harmonicOrderOf(hi, lo);
            if (order < 2 || order > 4)
                continue;
            if (lo.velocity >= 0.80 * hi.velocity || lo.offsetSec >= hi.offsetSec - 0.080)
                continue;
            if (std::min(lo.offsetSec, hi.offsetSec) - std::max(lo.onsetSec, hi.onsetSec) < 0.025)
                continue;
            // Very short, weak low modes can borrow the upper voice's
            // partials throughout their entire decay. A separate attack
            // or a sustained octave still needs the full spectral check.
            const bool attackThump = lo.velocity < 0.60 * hi.velocity &&
                lo.offsetSec - lo.onsetSec < 0.08 && std::abs(lo.onsetSec - hi.onsetSec) < 0.025;
            if (attackThump || lacksSubharmonicSupport(frames, candidates, alive, idx, j, order)) {
                alive[idx] = 0;
                break;
            }
        }
    }

    return splitSustainedRestrikes(frames, candidates, alive, byPitch, localEnvelope, noiseFloor);
}

// Mean level of a note's own partials 2..6 relative to its fundamental over
// the first 150 ms. Partials that coincide with any other sounding note are
// skipped, so only energy this note must explain by itself is measured. A
// plucked string radiates a harmonic series; a body or room mode excited by
// other strings rings as a nearly pure sinusoid. When all partials are
// masked by other notes we cannot distinguish the two reliably.
std::optional<double> independentHarmonicSupport(std::span<const FeatureFrame> frames,
                                                 std::span<const NoteObservation> notes,
                                                 std::size_t index,
                                                 std::vector<const NoteObservation*>& overlapping)
{
    constexpr double kWindowSec = 0.150;
    constexpr double kGuardSec = 0.020;
    const auto& note = notes[index];
    if (frames.empty() || !(note.pitchHz > 0))
        return std::nullopt;
    const double endSec = std::min(note.offsetSec, note.onsetSec + kWindowSec);
    overlapping.clear();
    for (std::size_t j = 0; j < notes.size(); ++j) {
        if (j != index && notes[j].pitchHz > 0 && notes[j].onsetSec - kGuardSec <= endSec &&
            notes[j].offsetSec + kGuardSec >= note.onsetSec)
            overlapping.push_back(&notes[j]);
    }

    const int last = static_cast<int>(frames.size()) - 1;
    const int first = std::clamp(static_cast<int>(std::lround(note.onsetSec / kHopSec)), 0, last);
    const int stop = std::clamp(static_cast<int>(std::lround(endSec / kHopSec)), first, last);
    double support = 0;
    int bands = 0;
    for (int f = first; f <= stop; ++f) {
        const auto& frame = frames[static_cast<std::size_t>(f)];
        const double fundamental = peakInBand(frame.peaks, 0.975 * note.pitchHz, 1.025 * note.pitchHz);
        if (!(fundamental > 0))
            continue;
        const double time = sampleTime(frame);
        for (int k = 2; k <= 6; ++k) {
            const double hz = k * note.pitchHz;
            const bool shared = std::any_of(overlapping.begin(), overlapping.end(), [&](const auto* other) {
                if (time < other->onsetSec - kGuardSec || time > other->offsetSec + kGuardSec)
                    return false;
                const double ratio = hz / other->pitchHz;
                const double order = std::round(ratio);
                return order >= 1 && order <= kMaxPartial &&
                    std::abs(ratio - order) <= std::max(0.025 * order, 3.0 / other->pitchHz);
            });
            if (shared)
                continue;
            support += std::min(1.0, peakInBand(frame.peaks, 0.985 * hz, 1.015 * hz) / fundamental);
            ++bands;
        }
    }
    if (bands == 0)
        return std::nullopt;
    return support / bands;
}

// A body or room mode is excited by plucks on any string, so across a take
// it produces many candidates at one fixed frequency that lack an
// independent harmonic series. Learn such modes from the take itself and
// remove only the harmonic-poor candidates at them. A real note at the same
// pitch keeps its own overtones, or rises well above the mode's typical
// excitation level, and survives. The accumulated evidence requirements keep
// short takes and direct-input recordings unchanged.
void suppressRecurrentResonances(std::span<const FeatureFrame> frames, std::vector<NoteObservation>& notes)
{
    constexpr double kWeakSupport = 0.03;
    constexpr double kNeighborhoodCents = 45;
    constexpr int kMinWeakNotes = 10;
    constexpr double kMinWeakPerSec = 0.6;
    constexpr double kMinWeakFraction = 0.3;
    constexpr double kPlayedOverMode = 1.8;
    if (notes.size() < static_cast<std::size_t>(kMinWeakNotes) || frames.empty())
        return;
    const double takeSec = static_cast<double>(frames.size()) * kHopSec;

    std::vector<std::uint8_t> weak(notes.size(), 0);
    std::vector<const NoteObservation*> overlapping;
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const auto support = independentHarmonicSupport(frames, notes, i, overlapping);
        weak[i] = support && *support < kWeakSupport;
    }

    // Plucks at many different pitches can excite the same body mode, while
    // repeating a particular chord can hide the same partials every time.
    // Require multiple independent sources before learning a mode.
    const double neighborhood = kNeighborhoodCents / 1200.0;
    std::vector<int> source(notes.size(), -1);
    for (std::size_t i = 0; i < notes.size(); ++i) {
        if (!weak[i])
            continue;
        for (std::size_t j = 0; j < notes.size(); ++j) {
            if (weak[j] || !(notes[j].pitchHz > 0) || !(notes[j].velocity > 0) ||
                std::abs(notes[j].onsetSec - notes[i].onsetSec) > 0.040 ||
                std::abs(std::log2(notes[j].pitchHz / notes[i].pitchHz)) <= neighborhood)
                continue;
            // Multiple attacks can bury the upper partials of a real chord
            // voice. Keep it and exclude it from the learned mode.
            if (source[i] >= 0) {
                source[i] = -1;
                break;
            }
            source[i] = static_cast<int>(std::lround(69.0 + 12.0 * std::log2(notes[j].pitchHz / 440.0)));
        }
    }
    std::vector<std::uint8_t> resonant(notes.size(), 0);
    std::vector<double> modeLevels;
    for (std::size_t i = 0; i < notes.size(); ++i) {
        if (source[i] < 0)
            continue;
        int nearby = 0;
        std::array<bool, 128> sources{};
        modeLevels.clear();
        for (std::size_t j = 0; j < notes.size(); ++j) {
            if (!(notes[j].pitchHz > 0) ||
                std::abs(std::log2(notes[j].pitchHz / notes[i].pitchHz)) > neighborhood)
                continue;
            ++nearby;
            if (source[j] >= 0 && source[j] < 128) {
                sources[static_cast<std::size_t>(source[j])] = true;
                modeLevels.push_back(notes[j].velocity);
            }
        }
        if (std::count(sources.begin(), sources.end(), true) < 3)
            continue;
        const auto weakNearby = static_cast<double>(modeLevels.size());
        if (weakNearby < kMinWeakNotes || weakNearby < kMinWeakFraction * nearby ||
            weakNearby < kMinWeakPerSec * takeSec)
            continue;
        const auto middle = modeLevels.begin() + static_cast<std::ptrdiff_t>(modeLevels.size() / 2);
        std::nth_element(modeLevels.begin(), middle, modeLevels.end());
        resonant[i] = notes[i].velocity < kPlayedOverMode * *middle;
    }
    std::size_t kept = 0;
    for (std::size_t i = 0; i < notes.size(); ++i) {
        if (!resonant[i])
            notes[kept++] = notes[i];
    }
    notes.resize(kept);
}

struct WeightedRegression {
    double w = 0, x = 0, y = 0, xx = 0, xy = 0;

    void add(double input, double value, double weight)
    {
        w += weight;
        x += weight * input;
        y += weight * value;
        xx += weight * input * input;
        xy += weight * input * value;
    }

    std::optional<double> slope() const
    {
        const double variance = w * xx - x * x;
        if (variance <= 1e-14)
            return std::nullopt;
        return (w * xy - x * y) / variance;
    }
};

std::vector<FrequencyRange> collisionRanges(std::span<const NoteObservation* const> overlapping,
                                            double time)
{
    std::vector<FrequencyRange> ranges;
    for (const auto* other : overlapping) {
        // A centered analysis window can still include a note just outside
        // the current frame's timestamp.
        if (time < other->onsetSec - 0.020 || time > other->offsetSec + 0.020 || !(other->pitchHz > 0))
            continue;
        for (int n = 1; n <= kMaxPartial; ++n) {
            const double harmonic = other->pitchHz * n;
            const double guard = std::max(2 * kBinHz, harmonic * 0.007);
            const double upper = partialHz(other->pitchHz, n, 0.00025);
            ranges.push_back({harmonic - guard, upper + guard});
        }
    }
    std::sort(ranges.begin(), ranges.end(), [](const auto& a, const auto& b) { return a.low < b.low; });
    std::size_t count = 0;
    for (const auto& range : ranges) {
        if (count > 0 && range.low <= ranges[count - 1].high)
            ranges[count - 1].high = std::max(ranges[count - 1].high, range.high);
        else
            ranges[count++] = range;
    }
    ranges.resize(count);
    return ranges;
}

bool collides(std::span<const FrequencyRange> ranges, double hz)
{
    const auto it = std::lower_bound(ranges.begin(), ranges.end(), hz,
                                     [](const auto& range, double f) { return range.high < f; });
    return it != ranges.end() && hz >= it->low;
}

const SpectralPeak* closestPartial(std::span<const SpectralPeak> peaks,
                                   std::span<const FrequencyRange> collision, double expected,
                                   double tolerance, double minimum)
{
    const SpectralPeak* result = nullptr;
    for (auto it = peakAtOrAbove(peaks, expected - tolerance);
         it != peaks.end() && it->hz <= expected + tolerance; ++it) {
        const double error = std::abs(it->hz - expected);
        if (it->magnitude >= minimum && error <= tolerance && !collides(collision, it->hz)) {
            result = &*it;
            tolerance = error;
        }
    }
    return result;
}

using PartialComb = std::array<const SpectralPeak*, kMaxPartial + 1>;

PartialComb findCleanPartials(std::span<const SpectralPeak> peaks,
                              std::span<const FrequencyRange> collision, double pitch)
{
    double strongest = 0;
    for (const auto& peak : peaks)
        strongest = std::max(strongest, peak.magnitude);
    const auto* fundamental = closestPartial(peaks, collision, pitch, pitch * 0.028, 0.004 * strongest);
    const double f1 = fundamental ? fundamental->hz : pitch;
    const double minimum = fundamental ? 0.008 * fundamental->magnitude : 0.004 * strongest;
    PartialComb best{};
    double bestScore = -1;
    const auto evaluate = [&](double stiffness) {
        PartialComb comb{};
        comb[1] = fundamental;
        double score = 0;
        for (int n = 2; n <= kMaxPartial; ++n) {
            const double target = partialHz(f1, n, stiffness);
            const double tolerance = std::min(0.40 * f1, std::max(0.65, target * (fundamental ? 0.0018 : 0.008)));
            const auto* peak = closestPartial(peaks, collision, target, tolerance, minimum);
            if (!peak || peak == comb[n - 1])
                continue;
            comb[n] = peak;
            const double error = (peak->hz - target) / tolerance;
            // A close low-order match is stronger evidence about the comb
            // than a chance match somewhere among the dense upper peaks.
            score += (1 - 0.65 * square(error)) * (n <= 6 ? 1.3 : 1.0);
        }
        if (score > bestScore) {
            bestScore = score;
            best = comb;
        }
    };

    evaluate(0);
    // Seed candidate stiffnesses from low/mid partials, then choose the comb
    // that explains the most orders with the smallest frequency residuals.
    for (int n = 3; n <= 8; ++n) {
        const double nominal = f1 * n;
        const double upper = partialHz(f1, n, kMaxB);
        for (auto it = peakAtOrAbove(peaks, nominal); it != peaks.end() && it->hz <= upper; ++it) {
            if (it->magnitude < minimum || collides(collision, it->hz))
                continue;
            const double ratio = square(it->hz / nominal);
            evaluate((ratio - 1) / (n * n - ratio));
        }
    }
    return best;
}

std::optional<double> fitStiffness(const PartialComb& comb, double pitch)
{
    // (f_n / n)^2 = f0^2 + f0^2 * B * n^2. Scaling by pitch^2
    // keeps residuals comparable across different registers.
    WeightedRegression fit;
    int count = 0;
    int highest = 0;
    for (int n = 1; n <= kMaxPartial; ++n) {
        if (comb[n]) {
            fit.add(n * n, square(comb[n]->hz / (n * pitch)), std::sqrt(comb[n]->magnitude));
            ++count;
            highest = n;
        }
    }
    auto slope = fit.slope();
    if (count < 3 || highest < 4 || !slope)
        return std::nullopt;
    double intercept = (fit.y - *slope * fit.x) / fit.w;
    // Huber IRLS limits the effect of surviving leakage or a mistuned partial.
    for (int i = 0; i < 5; ++i) {
        WeightedRegression robust;
        for (int n = 1; n <= kMaxPartial; ++n) {
            if (!comb[n])
                continue;
            const double x = n * n;
            const double y = square(comb[n]->hz / (n * pitch));
            const double residual = std::abs(y - (intercept + *slope * x));
            const double weight = std::sqrt(comb[n]->magnitude) * 0.002 / std::max(0.002, residual);
            robust.add(x, y, weight);
        }
        slope = robust.slope();
        if (!slope)
            return std::nullopt;
        intercept = (robust.y - *slope * robust.x) / robust.w;
    }
    if (intercept < 0.94 || intercept > 1.06)
        return std::nullopt;
    int inliers = 0;
    int lastInlier = 0;
    for (int n = 1; n <= kMaxPartial; ++n) {
        if (comb[n] && std::abs(square(comb[n]->hz / (n * pitch)) - (intercept + *slope * n * n)) <= 0.003) {
            ++inliers;
            lastInlier = n;
        }
    }
    const double stiffness = *slope / intercept;
    if (inliers < 3 || lastInlier < 4 || stiffness < -2e-5 || stiffness > kMaxB)
        return std::nullopt;
    return std::max(1e-6, stiffness);
}

void measureNote(std::span<const FeatureFrame> frames, NoteObservation& note,
                 std::span<const NoteObservation* const> overlapping)
{
    note.cleanPartials = 0;
    note.fletcherB.reset();
    note.spectralTiltDbPerOct.reset();
    note.decayDbPerS.reset();
    const double duration = note.offsetSec - note.onsetSec;
    if (!(note.pitchHz > 0) || duration < 0.045)
        return;

    const auto firstFrame = [frames](double time) {
        return std::lower_bound(frames.begin(), frames.end(), time, [](const auto& frame, double sec) {
            return sampleTime(frame) < sec;
        });
    };
    const double margin = std::min(0.032, 0.25 * duration);
    const auto begin = firstFrame(note.onsetSec + margin);
    const auto end = firstFrame(std::min(note.offsetSec - margin, note.onsetSec + 0.36));
    if (begin >= end)
        return;
    const auto stride = std::max<std::ptrdiff_t>(1, (end - begin + 11) / 12);
    std::array<int, kMaxPartial + 1> occurrences{};
    std::array<WeightedRegression, kMaxPartial + 1> decays{};
    WeightedRegression tilt;
    std::vector<double> stiffnesses;
    int used = 0;
    for (auto it = begin; it < end; it += std::min(stride, end - it)) {
        const double time = sampleTime(*it);
        const auto excluded = collisionRanges(overlapping, time);
        const auto comb = findCleanPartials(it->peaks, excluded, note.pitchHz);
        const auto b = fitStiffness(comb, note.pitchHz);
        if (b)
            stiffnesses.push_back(*b);
        ++used;
        // Fit tilt on per-frame relative dB to remove the common decay.
        double loudest = 0;
        for (const auto* peak : comb) {
            if (peak)
                loudest = std::max(loudest, peak->magnitude);
        }
        for (int n = 1; n <= kMaxPartial; ++n) {
            if (const auto* peak = comb[n]) {
                ++occurrences[n];
                const double db = 20 * std::log10(peak->magnitude);
                tilt.add(std::log2(n), db - 20 * std::log10(loudest), std::sqrt(peak->magnitude));
                decays[n].add(time - note.onsetSec, db, 1);
            }
        }
    }

    const int consistent = std::max(1, (used + 2) / 3);
    double decaySum = 0;
    int decayCount = 0;
    for (int n = 1; n <= kMaxPartial; ++n) {
        if (occurrences[n] >= consistent)
            ++note.cleanPartials;
        if (occurrences[n] >= std::max(4, consistent)) {
            if (const auto slope = decays[n].slope()) {
                decaySum += *slope;
                ++decayCount;
            }
        }
    }
    if (note.cleanPartials >= 3 && static_cast<int>(stiffnesses.size()) >= consistent) {
        auto middle = stiffnesses.begin() + stiffnesses.size() / 2;
        std::nth_element(stiffnesses.begin(), middle, stiffnesses.end());
        note.fletcherB = *middle;
    }
    if (note.cleanPartials >= 3) {
        if (const auto slope = tilt.slope())
            note.spectralTiltDbPerOct = std::clamp(*slope, -30.0, 12.0);
    }
    if (decayCount > 0 && duration >= 0.12)
        note.decayDbPerS = std::clamp(decaySum / decayCount, -240.0, 24.0);
}

} // namespace

std::vector<FeatureFrame> analyzeGuitar(std::span<const float> mono48k, bool causal)
{
    if (mono48k.empty())
        return {};
    std::vector<FeatureFrame> frames((mono48k.size() - 1) / kAnalysisHop + 1);
    std::array<std::vector<float>, kOctavesDown> downsampled;
    std::array<std::span<const float>, kOctavesDown + 1> pyramid{};
    pyramid[0] = mono48k;
    for (int i = 0; i < kOctavesDown; ++i) {
        downsampled[i] = downsampleByTwo(pyramid[i]);
        pyramid[i + 1] = downsampled[i];
    }
    ReassignedStft stft;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        frames[i].sample = static_cast<std::int64_t>(i) * kAnalysisHop;
        vqtFrame(pyramid, frames[i], causal);
        stft.analyze(mono48k, frames[i], causal);
    }
    separateHarmonics(frames, causal);
    return frames;
}

std::vector<NoteObservation> detectGuitarNotes(std::span<const FeatureFrame> frames,
                                               const GuitarProfile& profile)
{
    const auto templates = makePitchTemplates(profile);
    std::vector<NoteTrack> tracks(templates.size());
    std::vector<PitchActivity> activities(templates.size());
    std::vector<PeakOwner> owners;
    std::vector<std::size_t> active;
    std::vector<NoteCandidate> notes;
    const double noiseFloor = std::max(2e-6, std::pow(10, profile.inputEnvironment.noiseFloorDbfs / 20.0));
    const int stringCount = std::min<int>(profile.instrument.stringCount, kMaxStrings);
    for (const auto& frame : frames) {
        double strongest = 0;
        for (const auto& peak : frame.peaks)
            strongest = std::max(strongest, peak.magnitude);
        const double floor = std::max(0.6 * noiseFloor, 0.006 * strongest);
        owners.assign(frame.peaks.size(), PeakOwner{});
        active.clear();
        std::fill(activities.begin(), activities.end(), PitchActivity{});
        if (strongest > floor) {
            for (std::size_t i = 0; i < templates.size(); ++i) {
                const bool sustaining = tracks[i].history.size() > 8;
                const auto activity = detectPitch(frame.peaks, owners, templates[i], floor, strongest, sustaining);
                if (activity.pitch > 0) {
                    active.push_back(i);
                    activities[i] = activity;
                }
            }
            std::sort(active.begin(), active.end(), [&activities](std::size_t a, std::size_t b) {
                return activities[a].amplitude > activities[b].amplitude;
            });
            std::array<std::size_t, kMaxStrings> assigned{};
            assigned.fill(templates.size());
            for (const auto candidate : active) {
                unsigned visited = 0;
                if (!assignString(candidate, templates, assigned, visited, stringCount))
                    activities[candidate] = {};
            }
        }
        for (std::size_t i = 0; i < tracks.size(); ++i)
            trackActivity(tracks[i], activities[i], sampleTime(frame), noiseFloor, notes);
    }
    for (const auto& track : tracks)
        emitNote(track.history, notes, noiseFloor, track.gap == 0);
    std::stable_sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) {
        return a.note.onsetSec < b.note.onsetSec;
    });
    auto reconciled = reconcileNotes(frames, notes, noiseFloor);
    suppressRecurrentResonances(frames, reconciled);
    return reconciled;
}

void measureNotePartials(std::span<const FeatureFrame> frames, std::span<NoteObservation> notes)
{
    std::vector<const NoteObservation*> preceding;
    std::vector<const NoteObservation*> overlapping;
    for (std::size_t i = 0; i < notes.size(); ++i) {
        auto& note = notes[i];
        const double earliest = note.onsetSec - 0.020;
        std::erase_if(preceding, [earliest](const auto* earlier) { return earlier->offsetSec < earliest; });
        overlapping.assign(preceding.begin(), preceding.end());
        for (std::size_t j = i + 1; j < notes.size() && notes[j].onsetSec <= note.offsetSec + 0.020; ++j)
            overlapping.push_back(&notes[j]);
        measureNote(frames, note, overlapping);
        preceding.push_back(&note);
    }
}

} // namespace choralim::core
