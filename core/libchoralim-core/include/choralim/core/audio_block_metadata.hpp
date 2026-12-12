// SPDX-License-Identifier: Apache-2.0
//
// Per-audio-block side-channel data sent from the RT audio thread to the
// analysis worker alongside the Tap A Dry DI sample stream.
#pragma once

#include <cstdint>
#include <type_traits>

namespace choralim::core {

struct AudioBlockMetadata {
    /// Monotonic Tap A stream position of the block's first sample. Stamped by
    /// DualPathRouter::processBlock(); counts every processed sample, including
    /// samples dropped because the Tap A ring was full.
    std::uint64_t samplePosition = 0;
    double sampleRate = 48000.0;
    std::uint32_t numSamples = 0;
    /// Number of samples in this block dropped due to Tap A ring overrun.
    std::uint32_t samplesDropped = 0;
    /// Measured Tap B plugin-delay-compensation offset in samples.
    std::uint32_t pdcSamples = 0;
    double bpm = 120.0;
    double ppqPosition = 0.0;
    std::int32_t timeSigNumerator = 4;
    std::int32_t timeSigDenominator = 4;
    bool isPlaying = false;
    bool isRecording = false;
};

static_assert(std::is_trivially_copyable_v<AudioBlockMetadata>,
              "AudioBlockMetadata must be trivially copyable for SPSC transport");

} // namespace choralim::core
