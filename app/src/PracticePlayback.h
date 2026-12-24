// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "TakeTransport.h"
#include <choralim/core/tab_document.hpp>
#include <juce_core/juce_core.h>
#include <future>

namespace choralim::app {

// Message-thread owner of disposable playback layers. No project or VST path
// is read from a web request. A background job only sees a value snapshot.
class PracticePlayback {
public:
    explicit PracticePlayback(TakeTransport& source) : transport(source) {}
    void configure(const juce::var& request);
    void selectPlugin(bool isInstrument, const juce::File& file);
    void invalidate(bool timeline);
    void reset();
    void play(const core::TabDocument* tab, const core::GuitarProfile& profile);
    void pause();
    bool advance();
    bool rendering() const noexcept { return pending.valid() && !discard; }
    juce::var state() const;
    juce::String error;
private:
    struct Layers { TakeTransport::Stereo practice, guitar; };
    void start();
    void setMix();
    TakeTransport& transport;
    std::future<Layers> pending;
    juce::String mode = "original";
    double originalGain = 1, synthGain = .7, speed = 1, loopStart = 0, loopEnd = 0;
    juce::File instrument, effect;
    bool guitarReady = false, practiceReady = false, discard = false, autoplay = false;
};

} // namespace choralim::app
