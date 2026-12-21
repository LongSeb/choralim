// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/guitar_isolation.hpp"

#include <stdexcept>
#ifdef CHORALIM_ENABLE_ONNX
#include "choralim/core/fft.hpp"
#include "choralim/core/take_limits.hpp"
#include "choralim/core/transcription_types.hpp"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>
#include <numeric>
#include <string>
#include <string_view>
#endif

namespace choralim::core {
#ifdef CHORALIM_ENABLE_ONNX
namespace {

// Fixed contract of tools/separation/export.py. The waveform and frequency
// branches predict complementary signals, both required for reconstruction.
constexpr std::size_t segment = 343980; // 7.8 s at 44100 Hz
constexpr std::size_t stride = segment * 3 / 4;
constexpr std::size_t fftSize = 4096;
constexpr std::size_t bins = fftSize / 2;
constexpr std::size_t hop = fftSize / 4;
constexpr std::size_t frames = (segment + hop - 1) / hop;
constexpr std::size_t plane = bins * frames;
constexpr std::array<std::int64_t, 3> timeShape{1, 2, segment};
constexpr std::array<std::int64_t, 4> specShape{1, 4, bins, frames};
constexpr std::array inputNames{"mix", "spectrum"};
constexpr std::array outputNames{"wave", "bins"};

// Zero-delay polyphase low-pass for the exact 147:160 ratio in either
// direction. Share a Blackman-windowed sinc prototype across both passes.
// Only the taps used for a given fractional offset are visited per sample.
std::vector<float> convertRate(std::span<const float> source, bool toModel, std::size_t count)
{
    constexpr std::size_t radius = 16 * 160;
    const auto up = toModel ? 147u : 160u;
    const auto down = toModel ? 160u : 147u;
    std::array<double, 2 * radius + 1> kernel{};
    for (std::size_t i = 0; i <= radius; ++i) {
        const double x = std::numbers::pi * static_cast<double>(i);
        const double window = 0.42 + 0.5 * std::cos(x / radius) + 0.08 * std::cos(2 * x / radius);
        kernel[radius + i] = kernel[radius - i] = window * (i ? std::sin(x / 160) / (x / 160) : 1.);
    }
    const double scale = up / std::accumulate(kernel.begin(), kernel.end(), 0.);
    std::vector<float> output(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto centre = i * down;
        const auto first = centre > radius ? (centre - radius + up - 1) / up : 0;
        const auto end = std::min(source.size(), (centre + radius) / up + 1);
        double sample = 0;
        for (auto j = first; j < end; ++j)
            sample += source[j] * kernel[centre + radius - j * up];
        output[i] = static_cast<float>(sample * scale);
    }
    return output;
}

Ort::SessionOptions options()
{
    Ort::SessionOptions result;
    result.SetIntraOpNumThreads(4);
    result.SetExecutionMode(ORT_SEQUENTIAL);
    // Large attention intermediates need not remain resident between chunks.
    result.DisableCpuMemArena();
    result.DisableMemPattern();
    return result;
}

class Separator {
public:
    Separator(const Ort::Env& env, const std::filesystem::path& model)
        : session_(env, model.c_str(), options())
    {
        if (session_.GetInputCount() != 2 || session_.GetOutputCount() != 2)
            throw std::runtime_error("Expected a guitar isolation model with two inputs and two outputs.");
        Ort::AllocatorWithDefaultOptions allocator;
        for (std::size_t i = 0; i < 2; ++i) {
            for (bool input : {true, false}) {
                const auto name = input ? session_.GetInputNameAllocated(i, allocator)
                                        : session_.GetOutputNameAllocated(i, allocator);
                const auto info = input ? session_.GetInputTypeInfo(i) : session_.GetOutputTypeInfo(i);
                if (info.GetONNXType() != ONNX_TYPE_TENSOR)
                    throw std::runtime_error("Guitar isolation expects only tensor inputs and outputs.");
                const auto tensor = info.GetTensorTypeAndShapeInfo();
                if (std::string_view(name.get()) != (input ? inputNames[i] : outputNames[i])
                    || tensor.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT
                    || !(i == 0 ? std::ranges::equal(tensor.GetShape(), timeShape)
                                 : std::ranges::equal(tensor.GetShape(), specShape)))
                    throw std::runtime_error("Incompatible guitar isolation model.");
            }
        }
        for (std::size_t j = 0; j < fftSize; ++j)
            window_[j] = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * static_cast<double>(j) / fftSize);
    }

    // Samples outside a partial segment come from the surrounding take,
    // then zero padding. The valid region is centered in the model input.
    std::span<const float> process(std::span<const float> left, std::span<const float> right,
                                   std::size_t offset, std::size_t length)
    {
        const auto pad = (segment - length) / 2;
        const auto context = std::min(offset, pad);
        std::ranges::fill(mix_, 0.f);
        const auto start = offset - context;
        const auto count = std::min(segment - pad + context, left.size() - start);
        std::copy_n(left.data() + start, count, mix_.data() + pad - context);
        std::copy_n(right.data() + start, count, mix_.data() + segment + pad - context);
        analyze(mix_.data(), spectrum_.data());
        if (left.data() == right.data())
            std::copy_n(spectrum_.data(), 2 * plane, spectrum_.data() + 2 * plane);
        else
            analyze(mix_.data() + segment, spectrum_.data() + 2 * plane);
        const auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        auto tensor = [&mem](std::vector<float>& data, const auto& shape) {
            return Ort::Value::CreateTensor<float>(mem, data.data(), data.size(), shape.data(), shape.size());
        };
        std::array inputs{tensor(mix_, timeShape), tensor(spectrum_, specShape)};
        std::array outputs{tensor(wave_, timeShape), tensor(estimate_, specShape)};
        session_.Run(Ort::RunOptions{nullptr}, inputNames.data(), inputs.data(), inputs.size(),
                     outputNames.data(), outputs.data(), outputs.size());
        synthesize();
        return {wave_.data() + pad, length};
    }

private:
    // The model keeps frames 2..337 of a centered STFT of a signal with
    // 1536 samples of reflection padding. The initial two hops cancel
    // the centered transform's half-window offset. Nyquist is omitted.
    static constexpr int frameStart(std::size_t frame)
    {
        return static_cast<int>(frame * hop) - static_cast<int>(hop * 3 / 2);
    }

    void analyze(const float* channel, float* spectrum)
    {
        for (std::size_t t = 0; t < frames; ++t) {
            for (std::size_t j = 0; j < fftSize; ++j) {
                int i = std::abs(frameStart(t) + static_cast<int>(j));
                if (i >= static_cast<int>(segment))
                    i = 2 * static_cast<int>(segment - 1) - i;
                scratch_[j] = channel[static_cast<std::size_t>(i)] * window_[j];
            }
            fft_.forward(scratch_);
            for (std::size_t k = 0; k < bins; ++k) {
                const auto p = k * frames + t;
                spectrum[p] = static_cast<float>(scratch_[k].real() / 64.);
                spectrum[plane + p] = static_cast<float>(scratch_[k].imag() / 64.);
            }
        }
    }

    void synthesize()
    {
        for (std::size_t i = 0; i < segment; ++i)
            wave_[i] = 0.5f * (wave_[i] + wave_[i + segment]);
        // Downmix before the inverse FFT. Conjugate symmetry and a real
        // result let us reuse the forward plan on conjugated coefficients.
        for (std::size_t t = 0; t < frames; ++t) {
            for (std::size_t k = 0; k < bins; ++k) {
                const auto p = k * frames + t;
                const double re = 0.5 * (estimate_[p] + estimate_[2 * plane + p]);
                const double im = 0.5 * (estimate_[plane + p] + estimate_[3 * plane + p]);
                scratch_[k] = {re, -im};
                if (k > 0)
                    scratch_[fftSize - k] = {re, im};
            }
            scratch_[bins] = {};
            fft_.forward(scratch_);
            // sqrt(4096) orthonormal FFT. Squared periodic Hann windows
            // with 75% overlap sum to 1.5 throughout the retained region.
            for (std::size_t j = 0; j < fftSize; ++j) {
                const auto i = frameStart(t) + static_cast<int>(j);
                if (i >= 0 && i < static_cast<int>(segment))
                    wave_[static_cast<std::size_t>(i)] += static_cast<float>(
                        scratch_[j].real() * window_[j] / (64. * 1.5));
            }
        }
    }

    Ort::Session session_;
    Radix2Fft fft_{fftSize};
    std::array<double, fftSize> window_{};
    std::vector<std::complex<double>> scratch_ = std::vector<std::complex<double>>(fftSize);
    std::vector<float> mix_ = std::vector<float>(2 * segment);
    std::vector<float> spectrum_ = std::vector<float>(4 * plane);
    std::vector<float> wave_ = std::vector<float>(2 * segment);
    std::vector<float> estimate_ = std::vector<float>(4 * plane);
};

} // namespace
#endif

std::vector<float> isolateGuitar(std::span<const float> mono48k, const std::filesystem::path& model)
{
    return isolateGuitar(mono48k, mono48k, model);
}

std::vector<float> isolateGuitar(std::span<const float> left48k, std::span<const float> right48k,
                                  const std::filesystem::path& model)
{
#ifdef CHORALIM_ENABLE_ONNX
    if (model.empty())
        throw std::invalid_argument("A guitar isolation model is required.");
    if (!std::filesystem::is_regular_file(model))
        throw std::runtime_error("Guitar isolation model file not found.");
    const bool mono = left48k.data() == right48k.data();
    const auto finite = [](float x) { return std::isfinite(x); };
    if (left48k.empty() || left48k.size() != right48k.size()
        || left48k.size() > static_cast<std::size_t>(kDefaultTakeSeconds * kAnalysisRate)
        || !std::ranges::all_of(left48k, finite) || (!mono && !std::ranges::all_of(right48k, finite)))
        throw std::invalid_argument("Expected equal-length finite audio channels of up to five minutes.");

    const auto size = (left48k.size() * 147 + 159) / 160;
    auto left = convertRate(left48k, true, size);
    auto other = mono ? std::vector<float>{} : convertRate(right48k, true, size);
    const auto& right = mono ? left : other;

    // Match the reference implementation's normalization on the channel
    // average. Bound the gain for recordings with near-cancelling channels.
    const auto mid = [&](std::size_t i) { return (static_cast<double>(left[i]) + right[i]) * .5; };
    double mean = 0;
    for (std::size_t i = 0; i < size; ++i)
        mean += mid(i);
    mean /= static_cast<double>(size);
    double energy = 0, side = 0;
    for (std::size_t i = 0; i < size; ++i) {
        const double sample = mid(i) - mean;
        const double difference = (static_cast<double>(left[i]) - right[i]) * .5;
        energy += sample * sample;
        side += difference * difference;
    }
    const auto scale = std::sqrt(std::max(energy, .01 * side)
                                 / static_cast<double>(std::max<std::size_t>(1, size - 1)));
    if (!std::isfinite(scale))
        throw std::invalid_argument("Invalid input amplitude for guitar isolation.");
    if (scale < 1e-7)
        return std::vector<float>(left48k.size());
    for (auto* channel : {&left, &other})
        for (auto& sample : *channel)
            sample = static_cast<float>((sample - mean) / scale);

    std::vector<float> guitar(size);
    std::vector<float> weights(size);
    try {
        static const Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "Choralim");
        Separator separator(env, model);
        for (std::size_t start = 0; start < size; start += stride) {
            const auto length = std::min(segment, size - start);
            const auto chunk = separator.process(left, right, start, length);
            for (std::size_t i = 0; i < length; ++i) {
                const auto weight = static_cast<float>(std::min(i + 1, segment - i));
                guitar[start + i] += weight * chunk[i];
                weights[start + i] += weight;
            }
        }
    } catch (const Ort::Exception& e) {
        throw std::runtime_error(std::string("Guitar isolation failed: ") + e.what());
    }
    // Restore the mix's gain, leaving near-silent bleed near silence.
    for (std::size_t i = 0; i < guitar.size(); ++i)
        guitar[i] = static_cast<float>(guitar[i] / weights[i] * scale);
    auto result = convertRate(guitar, false, left48k.size());
    if (!std::ranges::all_of(result, [](float x) { return std::isfinite(x); }))
        throw std::runtime_error("Non-finite guitar isolation output.");
    return result;
#else
    (void)left48k;
    (void)right48k;
    (void)model;
    throw std::runtime_error("Guitar isolation requires an ONNX-enabled build.");
#endif
}

} // namespace choralim::core
