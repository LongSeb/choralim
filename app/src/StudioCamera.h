// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <juce_core/juce_core.h>
#include <memory>

namespace choralim::app {

/// Message-thread API. The camera is off until explicitly enabled.
class StudioCamera final {
public:
    StudioCamera();
    ~StudioCamera();
    StudioCamera(const StudioCamera&) = delete;
    StudioCamera& operator=(const StudioCamera&) = delete;

    /// Returns true when the request is accepted. Poll ready() and error() during startup.
    bool enable();
    bool ready() const;
    juce::String error() const;
    juce::String preview() const; // Latest JPEG in base64, empty while unavailable.
    void disable();

    /// Supply an unused .mov path. The caller owns the file, including failed takes.
    void start(const juce::File& output);
    void stop();
    bool writing() const; // Includes startup and asynchronous file finalization.
    double offsetSeconds() const; // Delay from start() to the first recorded video frame.

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace choralim::app
