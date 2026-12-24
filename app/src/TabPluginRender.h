// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "TabGuitar.h"
#include <juce_core/juce_core.h>

#include <array>
#include <span>
#include <vector>

namespace choralim::app {

// Blocking, background thread only. Both channels must be sized to the original
// timeline. An instrument replaces their contents, an effect alone processes
// the speed-compensated guitar already in them. Empty paths bypass both stages.
// Failure throws std::runtime_error without replacing either channel.
void renderTabPlugins(std::span<const TabVoice> notes, std::array<std::vector<float>, 2>& stereo,
                      double rate, double speed, const juce::String& instrumentPath,
                      const juce::String& effectPath);

} // namespace choralim::app
