// SPDX-License-Identifier: Apache-2.0
//
// In-place radix-2 Cooley-Tukey FFT and 4-term Blackman-Harris analysis windows
// (including the analytic derivative window for phase-reassigned STFT).
#pragma once

#include <complex>
#include <cstddef>
#include <span>
#include <vector>

namespace choralim::core {

/// Precomputed in-place radix-2 decimation-in-time FFT.
///
/// Bit-reversal indices and twiddle factors are computed once in the
/// constructor; forward() performs zero heap allocations.
class Radix2Fft {
public:
    /// Constructs a plan for a non-zero power-of-two transform size.
    /// Throws std::invalid_argument if sizePow2 is 0 or not a power of two.
    explicit Radix2Fft(std::size_t sizePow2);

    std::size_t size() const noexcept;

    /// In-place forward DFT:
    ///   X[k] = sum_{n=0}^{N-1} x[n] * exp(-i * 2*pi * k * n / N)
    ///
    /// Performs zero heap allocations. No-op if data.size() != size() or
    /// size() <= 1.
    void forward(std::span<std::complex<double>> data) const noexcept;

private:
    std::size_t size_ = 0;
    std::vector<std::size_t> bitRev_;
    /// Packed stage twiddles: for stage half = 1, 2, 4, ..., size/2,
    /// stores exp(-i * pi * j / half) for j = 0 .. half-1 (total size - 1).
    std::vector<std::complex<double>> twiddles_;
};

/// Minimum 4-term Blackman-Harris window (-92 dB sidelobe attenuation).
std::vector<double> makeBlackmanHarrisWindow(std::size_t length);

/// Analytic derivative h'(n) (in samples^-1) of the 4-term Blackman-Harris
/// window, used for exact phase-reassigned STFT frequency correction:
///   Delta_f = -(f_s / (2*pi)) * Im(X_{h'}(k) / X_h(k)).
std::vector<double> makeBlackmanHarrisDerivativeWindow(std::size_t length);

} // namespace choralim::core
