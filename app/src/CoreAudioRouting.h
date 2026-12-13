// SPDX-License-Identifier: GPL-3.0-or-later
//
// CoreAudioRouting — macOS CoreAudio AudioIODeviceType wrapper that replaces JUCE's
// uncompensated AudioIODeviceCombiner with SplitAudioIODevice whenever input and output map
// to distinct physical CoreAudio AudioDeviceIDs, prefers low supported buffer sizes by default,
// and reports live CoreAudio HAL latency without stale cached frame-size lag.
#pragma once

#include <juce_audio_devices/juce_audio_devices.h>

#include <memory>

namespace choralim::app {

#if JUCE_MAC
/// Creates the project-owned "CoreAudio" AudioIODeviceType for registration on
/// juce::AudioDeviceManager prior to initialise().
[[nodiscard]] std::unique_ptr<juce::AudioIODeviceType> createCoreAudioRoutingDeviceType();
#endif

} // namespace choralim::app
