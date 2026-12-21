// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <span>
#include <vector>

namespace choralim::core {

/// Offline, worker-thread only. Estimate the guitar stem from a finite mono
/// 48 kHz mix with the Choralim six-source HTDemucs export. The returned
/// samples have the original length, clock and gain reference. Throws if the
/// model is missing, incompatible or unavailable. Never modifies the source.
[[nodiscard]] std::vector<float> isolateGuitar(std::span<const float> mono48k,
                                               const std::filesystem::path& model);

/// Preserve the spatial cues of a stereo backing track until after isolation.
/// Supply two equal-length channels. The output is the downmixed guitar.
[[nodiscard]] std::vector<float> isolateGuitar(std::span<const float> left48k,
                                               std::span<const float> right48k,
                                               const std::filesystem::path& model);

} // namespace choralim::core
