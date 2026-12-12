// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/fft.hpp"

#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace choralim::core {

namespace {

constexpr double kBhA0 = 0.35875;
constexpr double kBhA1 = 0.48829;
constexpr double kBhA2 = 0.14128;
constexpr double kBhA3 = 0.01168;

constexpr bool isPowerOfTwo(std::size_t n) noexcept
{
    return n != 0 && (n & (n - 1)) == 0;
}

} // namespace

Radix2Fft::Radix2Fft(std::size_t sizePow2)
    : size_(sizePow2)
{
    if (!isPowerOfTwo(sizePow2))
        throw std::invalid_argument("Radix2Fft size must be a non-zero power of two");

    bitRev_.resize(size_);
    std::size_t log2N = 0;
    for (std::size_t n = size_; n > 1; n >>= 1)
        ++log2N;

    for (std::size_t i = 0; i < size_; ++i) {
        std::size_t rev = 0;
        std::size_t x = i;
        for (std::size_t bit = 0; bit < log2N; ++bit) {
            rev = (rev << 1) | (x & 1U);
            x >>= 1;
        }
        bitRev_[i] = rev;
    }

    if (size_ > 1) {
        twiddles_.reserve(size_ - 1);
        for (std::size_t half = 1; half < size_; half <<= 1) {
            const double angleStep = -std::numbers::pi / static_cast<double>(half);
            for (std::size_t j = 0; j < half; ++j) {
                const double angle = angleStep * static_cast<double>(j);
                twiddles_.emplace_back(std::cos(angle), std::sin(angle));
            }
        }
    }
}

std::size_t Radix2Fft::size() const noexcept
{
    return size_;
}

void Radix2Fft::forward(std::span<std::complex<double>> data) const noexcept
{
    if (data.size() != size_ || size_ <= 1)
        return;

    for (std::size_t i = 0; i < size_; ++i) {
        const std::size_t j = bitRev_[i];
        if (i < j)
            std::swap(data[i], data[j]);
    }

    std::size_t twiddleOffset = 0;
    for (std::size_t half = 1; half < size_; half <<= 1) {
        const std::size_t step = half << 1;
        const std::complex<double>* const stageTwiddles = twiddles_.data() + twiddleOffset;

        for (std::size_t base = 0; base < size_; base += step) {
            for (std::size_t j = 0; j < half; ++j) {
                const std::complex<double> u = data[base + j];
                const std::complex<double> v = data[base + j + half] * stageTwiddles[j];
                data[base + j] = u + v;
                data[base + j + half] = u - v;
            }
        }
        twiddleOffset += half;
    }
}

std::vector<double> makeBlackmanHarrisWindow(std::size_t length)
{
    std::vector<double> window(length, 0.0);
    if (length == 0)
        return window;
    if (length == 1) {
        window[0] = 1.0;
        return window;
    }

    const double alpha = (2.0 * std::numbers::pi) / static_cast<double>(length - 1);
    for (std::size_t n = 0; n < length; ++n) {
        const double theta = alpha * static_cast<double>(n);
        window[n] = kBhA0
            - kBhA1 * std::cos(theta)
            + kBhA2 * std::cos(2.0 * theta)
            - kBhA3 * std::cos(3.0 * theta);
    }
    return window;
}

std::vector<double> makeBlackmanHarrisDerivativeWindow(std::size_t length)
{
    std::vector<double> deriv(length, 0.0);
    if (length <= 1)
        return deriv;

    const double alpha = (2.0 * std::numbers::pi) / static_cast<double>(length - 1);
    for (std::size_t n = 0; n < length; ++n) {
        const double theta = alpha * static_cast<double>(n);
        deriv[n] = alpha * (
            kBhA1 * std::sin(theta)
            - 2.0 * kBhA2 * std::sin(2.0 * theta)
            + 3.0 * kBhA3 * std::sin(3.0 * theta));
    }
    return deriv;
}

} // namespace choralim::core
