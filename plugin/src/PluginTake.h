// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <choralim/core/guitar_profile.hpp>
#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

// A single explicit consent covers one contiguous punch. No recording storage or
// transcription thread is created until arm(). Nothing here is DAW project state.
class PluginTake final : private juce::Thread {
public:
    static constexpr int maxSeconds = 60;
    enum class Phase { idle, armed, recording, transcribing, ready, error };
    struct Snapshot {
        Phase phase = Phase::idle;
        std::size_t samples = 0;
        double sampleRate = 0;
        int channel = 0;
        bool limit = false;
        bool calibrated = false;
        bool armable = false;
        int notes = 0;
        juce::String tab;
        juce::String tuning;
        juce::String error;
    };

    PluginTake();
    ~PluginTake() override;
    void prepare(double rate);
    bool arm(int channel, const choralim::core::GuitarProfile& profile);
    void clear();
    Snapshot snapshot() const;

    // RT safe. Only an eligible live block may enter append().
    void append(std::span<const float> samples, int channel,
                std::optional<std::int64_t> position) noexcept;
    void finish(bool cancelWaiting = true) noexcept;
    Phase phase() const noexcept { return phase_.load(); }

private:
    void run() override;
    void waitForWriter() const;

    // Control / worker only. The RT writer never takes this lock. Its in-flight
    // count brackets the phase check and every access to non-atomic storage.
    mutable std::mutex control_;
    std::atomic<Phase> phase_ { Phase::idle };
    std::atomic<unsigned> writers_ { 0 };
    std::atomic<std::size_t> written_ { 0 };
    std::optional<std::int64_t> expectedPosition_;
    double preparedRate_ = 0;
    std::vector<float> audio_;
    choralim::core::GuitarProfile profile_;
    Snapshot result_;
};
