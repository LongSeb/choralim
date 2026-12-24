// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

namespace choralim::app {

struct TabVoice {
    double startSec = 0;
    double endSec = 0;
    double midiNote = 0; // fractional, before bending
    double velocity = 0; // normalized
    double bendSemitones = 0;
    int stringNumber = 0; // 1 = highest, 0 = unknown
    std::vector<float> bendCents{}; // relative to attack, non-finite = missing
    double bendStepSec = 0;
    bool palmMuted = false;
};

namespace tab_guitar {

using Stereo = std::array<std::vector<float>, 2>;

inline double smooth(double x) noexcept
{
    x = std::clamp(x, 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}

// Monotonic cursor. Bridge gaps between measured points, holding the last
// pitch beyond the trace. A measured pre-bend can start above the base pitch.
class Bend {
public:
    explicit Bend(const TabVoice& voice) : voice_(voice)
    {
        if (std::isfinite(voice.bendStepSec) && voice.bendStepSec > 0)
            advance();
    }

    double semitones(double t) noexcept
    {
        if (!measured_) {
            const double rise = std::min(0.24, 0.65 * (voice_.endSec - voice_.startSec));
            return std::isfinite(voice_.bendSemitones) && rise > 0
                ? std::clamp(voice_.bendSemitones, -24.0, 24.0) * smooth(t / rise) : 0.0;
        }
        while (t >= nextTime_) {
            lastTime_ = nextTime_;
            last_ = next_;
            advance();
        }
        if (last_ == next_) return last_;
        return std::lerp(last_, next_, (t - lastTime_) / (nextTime_ - lastTime_));
    }

private:
    void advance() noexcept
    {
        while (index_ < voice_.bendCents.size()) {
            const auto i = index_++;
            const double cents = voice_.bendCents[i];
            if (!std::isfinite(cents)) continue;
            measured_ = true;
            nextTime_ = static_cast<double>(i) * voice_.bendStepSec;
            next_ = std::clamp(cents / 100.0, -24.0, 24.0);
            return;
        }
        nextTime_ = std::numeric_limits<double>::infinity();
        next_ = last_;
    }

    const TabVoice& voice_;
    std::size_t index_ = 0;
    bool measured_ = false;
    double lastTime_ = 0, nextTime_ = 0, last_ = 0, next_ = 0;
};

// A damped complex oscillator retains phase when its rotation changes.
// Render one mode at a time so the inner loop needs no transcendental calls.
struct Mode {
    double hz, loss, real, imag;

    void add(std::span<double> block, double ratio, double dt, double band) noexcept
    {
        const double frequency = hz * ratio;
        const double gain = smooth((band - frequency) / (0.18 * band));
        const double angle = 2 * std::numbers::pi * frequency * dt;
        const double c = std::cos(angle) * loss;
        const double s = std::sin(angle) * loss;
        for (auto& sample : block) {
            sample += gain * imag;
            const double r = real * c - imag * s;
            imag = real * s + imag * c;
            real = r;
        }
    }
};

inline void render(const TabVoice& voice, Stereo& out, double rate, double speed)
{
    const auto frames = out[0].size();
    if (!std::isfinite(voice.startSec) || !std::isfinite(voice.endSec)
        || voice.startSec < 0 || voice.endSec <= voice.startSec
        || voice.startSec >= static_cast<double>(frames) / rate
        || !std::isfinite(voice.midiNote) || voice.midiNote < 0 || voice.midiNote > 127
        || !std::isfinite(voice.velocity) || voice.velocity <= 0)
        return;

    // The transport consumes rate * speed frames per audible second. Keep
    // placement and bend time in project seconds, physical decay in audible seconds.
    const double dt = 1.0 / (rate * speed);
    const double band = std::min(11000.0, 0.46 * rate * std::min(1.0, speed));
    const auto first = static_cast<std::size_t>(std::ceil(voice.startSec * rate));
    const auto end = static_cast<std::size_t>(std::min(static_cast<double>(frames),
                                                      std::ceil(voice.endSec * rate)));
    if (first >= end) return;

    constexpr double pi = std::numbers::pi;
    constexpr std::array openMidi{64, 59, 55, 50, 45, 40, 35};
    constexpr std::array stiffness{3.8e-5, 1.0e-4, 2.6e-4, 9.5e-5, 8.5e-5, 7.0e-5, 6.0e-5};
    const bool known = voice.stringNumber >= 1 && voice.stringNumber <= 7;
    const int string = known ? voice.stringNumber - 1 : 3;
    const bool wound = string >= 3;
    const double velocity = std::min(1.0, voice.velocity);
    const double fundamental = 440 * std::exp2((voice.midiNote - 69) / 12);
    // With no tuning metadata, estimate length only for timbre. Pitch always
    // comes from the supplied note, including custom tunings.
    const double shortening = std::exp2(std::clamp(voice.midiNote - openMidi[string], 0.0, 24.0) / 12);
    const double b = stiffness[string] * shortening * shortening;
    const double pickup = 0.074 * shortening;
    const double pick = 0.16 + 0.035 * (shortening - 1) + 0.006 * string;
    const double damping = voice.palmMuted ? 19.0 : 1.15 + 0.32 * (shortening - 1);
    const double rolloff = 0.035 + 0.15 * (1 - velocity) + (voice.palmMuted ? 0.22 : 0);

    // Triangular pluck spectrum sampled at the magnetic pickup. Fletcher
    // dispersion is normalized to keep the first partial exactly in tune.
    constexpr int partials = 32, splitPartials = 3;
    std::array<Mode, partials + splitPartials> modes{};
    const bool canBendDown = voice.bendSemitones < 0
        || std::any_of(voice.bendCents.begin(), voice.bendCents.end(), [](float c) { return c < 0; });
    const double lowestRatio = canBendDown ? 0.25 : 1.0;
    std::size_t count = 0;
    for (int n = 1; n <= partials; ++n) {
        const double hz = fundamental * n * std::sqrt((1 + b * n * n) / (1 + b));
        if (hz * lowestRatio >= band) break;
        const double shape = std::sin(pi * pick * n) * std::sin(pi * pickup * n)
                           / (std::sin(pi * pick) * std::sin(pi * pickup));
        const double gain = shape * std::exp(-rolloff * (n - 1))
                          / (std::pow(n, 1.62) * (1 + std::pow(hz / 4800, 2)));
        const double decay = damping + (wound ? 0.082 : 0.057) * (n * n - 1);
        // Two slightly split planes of vibration give the low modes a
        // changing envelope as the faster component dies away.
        const double split = n <= splitPartials ? 0.21 : 0;
        modes[count++] = {hz, std::exp(-decay * dt), gain * (1 - split), 0};
        if (split > 0)
            modes[count++] = {hz * 1.0013, std::exp(-2.1 * decay * dt), gain * split, 0};
    }

    const double pan = (3 - string) * 0.053;
    const double level = 0.18 * std::pow(velocity, 0.8);
    const double left = level * std::sqrt(1 - pan);
    const double right = level * std::sqrt(1 + pan);
    Bend bend(voice);
    // Re-evaluate pitch at roughly 1 ms intervals, including the small
    // initial pitch overshoot caused by a hard pluck.
    std::array<double, 128> scratch{};
    const auto hop = std::clamp(static_cast<std::size_t>(rate * 0.001), std::size_t{1}, scratch.size());
    for (auto pos = first; pos < end && count > 0; ) {
        const auto length = std::min(hop, end - pos);
        const double middle = static_cast<double>(pos - first) + 0.5 * length;
        const double tension = 0.055 * velocity * velocity * std::exp(-middle * dt / 0.032);
        const double ratio = std::exp2((bend.semitones(middle / rate) + tension) / 12);
        auto block = std::span(scratch).first(length);
        std::fill(block.begin(), block.end(), 0.0);
        for (std::size_t i = 0; i < count;) {
            auto& mode = modes[i];
            if (mode.real * mode.real + mode.imag * mode.imag < 1e-16) {
                mode = modes[--count];
                continue;
            }
            mode.add(block, ratio, dt, band);
            ++i;
        }
        for (double sample : block) {
            const double attack = smooth((pos - first) * dt / 0.0015);
            const double release = smooth((end - 1 - pos) * dt / (voice.palmMuted ? 0.006 : 0.018));
            out[0][pos] += static_cast<float>(sample * attack * release * left);
            out[1][pos] += static_cast<float>(sample * attack * release * right);
            ++pos;
        }
    }
}

} // namespace tab_guitar

/// Offline only. Re-render on speed changes. Both channels occupy the same
/// project frames as the original take, including rests and clipped note ends.
[[nodiscard]] inline std::array<std::vector<float>, 2>
renderTabGuitar(std::span<const TabVoice> voices, double sampleRate, std::size_t frames, double speed)
{
    tab_guitar::Stereo out;
    for (auto& channel : out) channel.resize(frames);
    if (!std::isfinite(sampleRate) || sampleRate < 1 || sampleRate > 384000 || !frames)
        return out;
    speed = std::isfinite(speed) ? std::clamp(speed, 0.5, 1.5) : 1.0;
    for (const auto& voice : voices)
        tab_guitar::render(voice, out, sampleRate, speed);

    // Unity gain below the knee preserves dynamics across edits and rests.
    for (auto& channel : out) {
        for (float& sample : channel) {
            const float excess = std::abs(sample) - 0.70f;
            if (excess > 0)
                sample = std::copysign(0.70f + 0.28f * excess / (0.28f + excess), sample);
        }
    }
    return out;
}

} // namespace choralim::app
