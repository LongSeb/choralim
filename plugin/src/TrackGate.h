// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cmath>
#include <cstdint>

// Audio-thread only. Companion scripts alternate two values while this
// particular track is eligible. A single recalled or stuck parameter value
// must never be enough to open a take. No audio is buffered while waiting.
class TrackGate {
public:
    bool allow(float value, int frames, double rate, std::uint64_t consent) noexcept
    {
        if (consent != consent_) {
            *this = {};
            consent_ = consent;
        }
        const int pulse = std::abs(value - 0.5f) < 0.001f ? 1 : std::abs(value - 1.0f) < 0.001f ? 2 : 0;
        if (!pulse || frames <= 0 || !(rate >= 8000 && rate <= 384000)) {
            *this = {};
            return false;
        }
        if (pulse != previous_) {
            live_ = previous_ != 0;
            previous_ = pulse;
            remaining_ = static_cast<int>(0.2 * rate);
        }
        if (frames > remaining_) {
            *this = {};
            return false;
        }
        remaining_ -= frames;
        return live_;
    }

private:
    std::uint64_t consent_ = 0;
    int previous_ = 0;
    int remaining_ = 0;
    bool live_ = false;
};
