// SPDX-License-Identifier: GPL-3.0-or-later
//
// TakeTransport — bounded, real-time-safe mono Dry DI take capture and playback transport.
//
// Threading contract
//  * RT audio thread (wait-free, zero allocations, locks, I/O, or exceptions):
//      processCapture(), processPlayback(), processAudioBlock()
//  * Any thread (lock-free, allocation-free):
//      onDeviceError(), isRecording(), isPlaying(), sampleRate(), durationSeconds(),
//      positionSeconds(), sampleCount(), reachedLimit()
//  * Message thread (serialized caller):
//      startRecording(), stopRecording(), play(), pause(), seek(), clear(),
//      copySamples(), error(), onDeviceAboutToStart(), onDeviceStopped(),
//      setDeviceSampleRate(), setInputConnected(), setTimeline(), peakEnvelope()
//
// Synchronization design
//  * Sample storage is allocated once on the message thread in startRecording() for up to
//    maxDurationSeconds (default 120 s) and never resized while the RT thread can observe it.
//  * Every RT entry brackets buffer access with an atomic in-flight counter (rtInFlight_) using
//    sequentially consistent ordering against state_ transitions. Message-thread teardown or
//    reconfiguration transitions state_ away from Recording/Playing and spins/yields until
//    rtInFlight_ reaches 0 (quiesce), guaranteeing a full happens-before barrier with zero
//    locks on the RT thread and zero races on stopRecording() -> copySamples() handoff.
//
// Non-destructive timeline
//  * The captured recording in samples_ is never modified after capture stops. setTimeline()
//    renders an ordered list of source segments into a separate edited buffer on the message
//    thread, pausing and quiescing playback before the swap, so the RT callbacks keep reading
//    one contiguous buffer through activeData_ / writtenSamples_ exactly as for a raw take.
//  * The edited buffer is allocated once, at the capture cap, before any state changes; an
//    allocation failure leaves the transport untouched. An identity timeline (for example only
//    splits) plays the original capture directly, bit for bit.
#pragma once

#include <choralim/core/rt_safety.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace choralim::app {

#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4324) // structure was padded due to alignment specifier (intended)
#endif

class TakeTransport {
public:
    static constexpr double kDefaultMaxDurationSeconds = 120.0;
    static constexpr double kMaxSampleRate = 384000.0;
    static constexpr double kSampleRateToleranceHz = 0.5;
    /// Crossfade applied at discontinuous clip joins and at trimmed take edges.
    static constexpr double kJoinFadeSeconds = 0.003;

    explicit TakeTransport(double maxDurationSeconds = kDefaultMaxDurationSeconds) noexcept
        : maxDurationSeconds_(sanitizeMaxDuration(maxDurationSeconds))
    {
    }

    ~TakeTransport()
    {
        // Ensure no RT call is still observing storage before samples_ is destroyed.
        state_.store(State::Idle, std::memory_order_seq_cst);
        waitForRtQuiesce();
    }

    TakeTransport(const TakeTransport&) = delete;
    TakeTransport& operator=(const TakeTransport&) = delete;
    TakeTransport(TakeTransport&&) = delete;
    TakeTransport& operator=(TakeTransport&&) = delete;

    // ---- Message-thread transport control ---------------------------------------------------

    /// Allocates bounded capture storage for up to maxDurationSeconds at `sampleRate` and
    /// begins recording on the next RT audio block. Returns false (without clobbering an
    /// existing stopped take or active recording) if the sample rate is invalid, recording is
    /// already active, the audio device is closed, input is disconnected, or the requested
    /// sample rate mismatches the active audio device.
    bool startRecording(double sampleRate)
    {
        if (state_.load(std::memory_order_acquire) == State::Recording)
            return false;

        if (!isValidSampleRate(sampleRate)) {
            setMessageError("Invalid capture sample rate.");
            return false;
        }

        if (!deviceOpen_.load(std::memory_order_acquire)) {
            setMessageError("Audio device is not open.");
            return false;
        }

        if (!inputConnected_.load(std::memory_order_acquire)) {
            setMessageError("Selected audio input channel is disconnected.");
            return false;
        }

        const double deviceRate = configuredDeviceSampleRate_.load(std::memory_order_acquire);
        if (deviceRate > 0.0 && !sampleRatesMatch(deviceRate, sampleRate)) {
            setMessageError("Capture sample rate does not match active audio device sample rate.");
            return false;
        }

        const std::size_t maxSamples = computeMaxSamples(sampleRate, maxDurationSeconds_);
        if (maxSamples == 0) {
            setMessageError("Invalid capture buffer duration.");
            return false;
        }

        // Stop any active playback and quiesce RT before reconfiguring storage.
        state_.store(State::Idle, std::memory_order_seq_cst);
        waitForRtQuiesce();
        resetTimelineStorage();

        try {
            samples_.assign(maxSamples, 0.0f);
        } catch (...) {
            activeData_.store(nullptr, std::memory_order_release);
            maxSamples_.store(0, std::memory_order_release);
            writtenSamples_.store(0, std::memory_order_release);
            playheadSamples_.store(0, std::memory_order_release);
            pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
            takeSampleRate_.store(0.0, std::memory_order_release);
            limitReached_.store(false, std::memory_order_release);
            setMessageError("Failed to allocate take capture buffer.");
            return false;
        }

        clearError();
        activeData_.store(samples_.data(), std::memory_order_release);
        maxSamples_.store(maxSamples, std::memory_order_release);
        writtenSamples_.store(0, std::memory_order_release);
        playheadSamples_.store(0, std::memory_order_release);
        pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
        takeSampleRate_.store(sampleRate, std::memory_order_release);
        limitReached_.store(false, std::memory_order_release);

        state_.store(State::Recording, std::memory_order_seq_cst);
        return true;
    }

    /// Stops recording and waits for any in-flight RT capture block to finish so that
    /// durationSeconds() and copySamples() observe the complete take with no races.
    /// Does not start playback.
    void stopRecording() noexcept
    {
        State expected = State::Recording;
        const bool wasRecording =
            state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst);

        // Always quiesce when stopping (even if RT just self-stopped at the limit or on error)
        // so the caller has a strict happens-before guarantee with the last RT capture block.
        if (wasRecording || expected == State::Stopped) {
            waitForRtQuiesce();
            if (wasRecording) {
                pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
                playheadSamples_.store(0, std::memory_order_release);
            }
        }
    }

    /// Starts playback of the stopped take from `fromSeconds` (clamped to [0, duration]).
    /// Never called automatically; playback starts only on explicit request.
    /// Rejects playback when recording, when no audio is captured, when the device is closed,
    /// when `fromSeconds` is non-finite, when the take rate mismatches the active device rate,
    /// or when starting at/past the end of the take.
    bool play(double fromSeconds = 0.0)
    {
        if (state_.load(std::memory_order_acquire) == State::Recording) {
            setMessageError("Cannot start playback while recording.");
            return false;
        }

        if (!std::isfinite(fromSeconds)) {
            setMessageError("Invalid playback start position.");
            return false;
        }

        if (!deviceOpen_.load(std::memory_order_acquire)) {
            setMessageError("Audio device is not open.");
            return false;
        }

        const double sr = takeSampleRate_.load(std::memory_order_acquire);
        const std::size_t written = writtenSamples_.load(std::memory_order_acquire);
        if (!(sr > 0.0) || written == 0 || samples_.empty()) {
            setMessageError("No recorded take available to play.");
            return false;
        }

        const double deviceRate = configuredDeviceSampleRate_.load(std::memory_order_acquire);
        if (deviceRate > 0.0 && !sampleRatesMatch(deviceRate, sr)) {
            setMessageError("Cannot play take: recorded sample rate does not match active audio device.");
            return false;
        }

        // Quiesce any currently running playback before repositioning.
        if (state_.load(std::memory_order_acquire) == State::Playing) {
            state_.store(State::Stopped, std::memory_order_seq_cst);
            waitForRtQuiesce();
        }

        const std::size_t targetSample = secondsToSampleClamped(fromSeconds, sr, written);
        pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
        playheadSamples_.store(targetSample, std::memory_order_release);

        if (targetSample >= written) {
            state_.store(State::Stopped, std::memory_order_seq_cst);
            setMessageError("Playback start position is at or past the end of the take.");
            return false;
        }

        clearError();
        state_.store(State::Playing, std::memory_order_seq_cst);
        return true;
    }

    /// Pauses active playback and preserves the current playback position. No-op when not playing.
    void pause() noexcept
    {
        State expected = State::Playing;
        if (!state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst))
            return;

        waitForRtQuiesce();
        const std::size_t pending = pendingSeekSample_.exchange(kNoPendingSeek, std::memory_order_acq_rel);
        if (pending != kNoPendingSeek)
            playheadSamples_.store(pending, std::memory_order_release);
    }

    /// Moves the playback position (clamped to [0, duration]). No-op while recording, when
    /// empty, or when `seconds` is non-finite. Seeking to/past the end while playing pauses
    /// cleanly at the end of the take.
    void seek(double seconds) noexcept
    {
        if (!std::isfinite(seconds))
            return;

        const State currentState = state_.load(std::memory_order_acquire);
        if (currentState == State::Recording || currentState == State::Idle)
            return;

        const double sr = takeSampleRate_.load(std::memory_order_acquire);
        const std::size_t written = writtenSamples_.load(std::memory_order_acquire);
        if (!(sr > 0.0) || written == 0)
            return;

        const std::size_t targetSample = secondsToSampleClamped(seconds, sr, written);
        if (currentState == State::Playing) {
            if (targetSample >= written) {
                state_.store(State::Stopped, std::memory_order_seq_cst);
                waitForRtQuiesce();
                pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
                playheadSamples_.store(written, std::memory_order_release);
            } else {
                pendingSeekSample_.store(targetSample, std::memory_order_release);
            }
        } else {
            pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
            playheadSamples_.store(targetSample, std::memory_order_release);
        }
    }

    /// Stops any active recording or playback, releases captured samples, and clears errors.
    void clear() noexcept
    {
        state_.store(State::Idle, std::memory_order_seq_cst);
        waitForRtQuiesce();

        activeData_.store(nullptr, std::memory_order_release);
        maxSamples_.store(0, std::memory_order_release);
        writtenSamples_.store(0, std::memory_order_release);
        playheadSamples_.store(0, std::memory_order_release);
        pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
        takeSampleRate_.store(0.0, std::memory_order_release);
        limitReached_.store(false, std::memory_order_release);
        clearError();

        resetTimelineStorage();
        std::vector<float>{}.swap(samples_);
    }

    // ---- Non-destructive timeline (message thread) -------------------------------------------

    /// Number of samples in the immutable original capture (0 while recording or empty).
    [[nodiscard]] std::size_t sourceSampleCount() const noexcept
    {
        const State currentState = state_.load(std::memory_order_acquire);
        if (currentState == State::Idle || currentState == State::Recording)
            return 0;
        return timelineEdited_ ? sourceSamples_ : writtenSamples_.load(std::memory_order_acquire);
    }

    /// Maximum timeline length in samples (the capture cap for the current take).
    [[nodiscard]] std::size_t capacitySamples() const noexcept
    {
        return maxSamples_.load(std::memory_order_acquire);
    }

    /// Current playback position in samples of the active timeline.
    [[nodiscard]] std::size_t positionSample() const noexcept
    {
        const State currentState = state_.load(std::memory_order_acquire);
        if (currentState == State::Idle || currentState == State::Recording)
            return 0;
        const std::size_t pending = pendingSeekSample_.load(std::memory_order_acquire);
        const std::size_t pos =
            (pending != kNoPendingSeek) ? pending : playheadSamples_.load(std::memory_order_acquire);
        return std::min(pos, writtenSamples_.load(std::memory_order_acquire));
    }

    [[nodiscard]] bool timelineEdited() const noexcept { return timelineEdited_; }

    /// Replaces the playable timeline with `segments`, an ordered range of objects exposing
    /// `sourceStart` and `length` in samples of the original capture. Pauses playback (never
    /// resumes it) and places the playhead at `playheadSample`. Returns false with no change
    /// when there is no stopped take, a segment is out of bounds or empty, the total exceeds the
    /// capture cap, or the edited buffer cannot be allocated.
    template <class Segments>
    bool setTimeline(const Segments& segments, std::size_t playheadSample)
    {
        const State currentState = state_.load(std::memory_order_acquire);
        if (currentState == State::Idle || currentState == State::Recording)
            return false;
        const std::size_t source = sourceSampleCount();
        const std::size_t capacity = maxSamples_.load(std::memory_order_acquire);
        if (source == 0 || source > samples_.size())
            return false;

        std::vector<Span> next;
        std::size_t total = 0;
        for (const auto& segment : segments) {
            const std::size_t start = static_cast<std::size_t>(segment.sourceStart);
            const std::size_t length = static_cast<std::size_t>(segment.length);
            if (length == 0 || start >= source || length > source - start || length > capacity - total)
                return false;
            if (!next.empty() && next.back().start + next.back().length == start)
                next.back().length += length; // contiguous clips render as one span
            else
                next.push_back({start, length});
            total += length;
        }
        if (next.empty())
            return false;

        const bool identity = next.size() == 1 && next.front().start == 0 && next.front().length == source;
        if (identity ? !timelineEdited_ : (timelineEdited_ && next == spans_)) {
            // Audio is unchanged (for example a split): keep playback and position untouched.
            if (!isPlaying())
                seekSample(playheadSample);
            return true;
        }

        if (!identity && edited_.size() < capacity) {
            try {
                std::vector<float> storage(capacity, 0.0f);
                // Not yet visible to RT: edited_ is only published below, after quiescing.
                pauseAndQuiesce();
                edited_.swap(storage);
            } catch (...) {
                setMessageError("Not enough memory to edit this take.");
                return false;
            }
        }

        pauseAndQuiesce();
        const std::size_t sourceCount = source;
        if (identity) {
            activeData_.store(samples_.data(), std::memory_order_release);
            writtenSamples_.store(source, std::memory_order_release);
            timelineEdited_ = false;
            spans_.clear();
        } else {
            renderSpans(next, sourceCount);
            sourceSamples_ = sourceCount;
            timelineEdited_ = true;
            spans_ = std::move(next);
            activeData_.store(edited_.data(), std::memory_order_release);
            writtenSamples_.store(total, std::memory_order_release);
        }
        pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
        playheadSamples_.store(std::min(playheadSample, writtenSamples_.load(std::memory_order_acquire)),
                               std::memory_order_release);
        return true;
    }

    /// Peak envelope of the active timeline in `bins` equal slices (message thread).
    [[nodiscard]] std::vector<float> peakEnvelope(std::size_t bins) const
    {
        const State currentState = state_.load(std::memory_order_acquire);
        if (currentState == State::Idle || currentState == State::Recording)
            return {};
        const std::size_t count = writtenSamples_.load(std::memory_order_acquire);
        const float* data = timelineEdited_ ? edited_.data() : samples_.data();
        bins = std::min(bins, count);
        std::vector<float> peaks(bins);
        for (std::size_t i = 0; i < bins; ++i) {
            float peak = 0.0f;
            const std::size_t end = (i + 1) * count / bins;
            for (std::size_t j = i * count / bins; j < end; ++j)
                peak = std::max(peak, std::fabs(data[j]));
            peaks[i] = std::min(1.0f, peak);
        }
        return peaks;
    }

    // ---- Status & safe sample snapshot ------------------------------------------------------

    [[nodiscard]] bool isRecording() const noexcept
    {
        return state_.load(std::memory_order_acquire) == State::Recording;
    }

    [[nodiscard]] bool isPlaying() const noexcept
    {
        return state_.load(std::memory_order_acquire) == State::Playing;
    }

    [[nodiscard]] double sampleRate() const noexcept
    {
        return takeSampleRate_.load(std::memory_order_acquire);
    }

    [[nodiscard]] double durationSeconds() const noexcept
    {
        const double sr = takeSampleRate_.load(std::memory_order_acquire);
        const std::size_t written = writtenSamples_.load(std::memory_order_acquire);
        if (!(sr > 0.0) || written == 0)
            return 0.0;
        return static_cast<double>(written) / sr;
    }

    [[nodiscard]] double positionSeconds() const noexcept
    {
        const double sr = takeSampleRate_.load(std::memory_order_acquire);
        if (!(sr > 0.0))
            return 0.0;

        const State currentState = state_.load(std::memory_order_acquire);
        if (currentState == State::Idle)
            return 0.0;
        if (currentState == State::Recording) {
            const std::size_t written = writtenSamples_.load(std::memory_order_acquire);
            return static_cast<double>(written) / sr;
        }

        const std::size_t pending = pendingSeekSample_.load(std::memory_order_acquire);
        const std::size_t pos =
            (pending != kNoPendingSeek) ? pending : playheadSamples_.load(std::memory_order_acquire);
        return static_cast<double>(pos) / sr;
    }

    /// Returns a standalone copy of the active (possibly edited) mono timeline once recording has stopped
    /// (including after reaching the bounded duration limit or while playing back).
    /// Returns an empty vector while recording is still active or when no audio is stored.
    [[nodiscard]] std::vector<float> copySamples() const
    {
        const State currentState = state_.load(std::memory_order_acquire);
        if (currentState == State::Idle || currentState == State::Recording)
            return {};

        const std::size_t written = writtenSamples_.load(std::memory_order_acquire);
        const auto& active = timelineEdited_ ? edited_ : samples_;
        const std::size_t count = std::min(written, active.size());
        if (count == 0)
            return {};

        return std::vector<float>(active.begin(),
                                  active.begin() + static_cast<std::ptrdiff_t>(count));
    }

    [[nodiscard]] std::string error() const
    {
        const ErrorCode rtErr = rtError_.load(std::memory_order_acquire);
        if (rtErr != ErrorCode::None)
            return errorCodeToString(rtErr);
        return messageError_;
    }

    [[nodiscard]] double maxDurationSeconds() const noexcept { return maxDurationSeconds_; }

    [[nodiscard]] std::size_t sampleCount() const noexcept
    {
        return writtenSamples_.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool reachedLimit() const noexcept
    {
        return limitReached_.load(std::memory_order_acquire);
    }

    // ---- Device lifecycle hooks (AudioEngine / deterministic tests) -------------------------

    /// Called when the audio device is about to start or restarts (including clock/buffer changes).
    /// Interrupts active recording cleanly (preserving captured samples), pauses active playback
    /// without auto-resuming, and records the new device sample rate and input availability.
    void onDeviceAboutToStart(double deviceSampleRate, bool inputConnected = true) noexcept
    {
        const double sanitizedRate =
            isValidSampleRate(deviceSampleRate) ? deviceSampleRate : 0.0;

        const State prevState = state_.load(std::memory_order_acquire);
        if (prevState == State::Recording) {
            State expected = State::Recording;
            if (state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst)) {
                waitForRtQuiesce();
                pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
                playheadSamples_.store(0, std::memory_order_release);
                const double takeRate = takeSampleRate_.load(std::memory_order_acquire);
                if (sanitizedRate > 0.0 && takeRate > 0.0 && !sampleRatesMatch(sanitizedRate, takeRate))
                    rtError_.store(ErrorCode::SampleRateMismatch, std::memory_order_release);
                else
                    rtError_.store(ErrorCode::DeviceRestarted, std::memory_order_release);
            }
        } else if (prevState == State::Playing) {
            pause();
            const double takeRate = takeSampleRate_.load(std::memory_order_acquire);
            if (sanitizedRate > 0.0 && takeRate > 0.0 && !sampleRatesMatch(sanitizedRate, takeRate))
                rtError_.store(ErrorCode::SampleRateMismatch, std::memory_order_release);
        }

        configuredDeviceSampleRate_.store(sanitizedRate, std::memory_order_release);
        inputConnected_.store(inputConnected, std::memory_order_release);
        deviceOpen_.store(sanitizedRate > 0.0, std::memory_order_release);
    }

    /// Updates the known active device sample rate without simulating a full device restart.
    void setDeviceSampleRate(double deviceSampleRate) noexcept
    {
        const double sanitizedRate =
            isValidSampleRate(deviceSampleRate) ? deviceSampleRate : 0.0;
        configuredDeviceSampleRate_.store(sanitizedRate, std::memory_order_release);

        const State currentState = state_.load(std::memory_order_acquire);
        const double takeRate = takeSampleRate_.load(std::memory_order_acquire);
        if (sanitizedRate > 0.0 && takeRate > 0.0 && !sampleRatesMatch(sanitizedRate, takeRate)) {
            if (currentState == State::Recording) {
                State expected = State::Recording;
                if (state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst)) {
                    waitForRtQuiesce();
                    pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
                    playheadSamples_.store(0, std::memory_order_release);
                    rtError_.store(ErrorCode::SampleRateMismatch, std::memory_order_release);
                }
            } else if (currentState == State::Playing) {
                pause();
                rtError_.store(ErrorCode::SampleRateMismatch, std::memory_order_release);
            }
        }
    }

    /// Updates whether the selected mono input channel is currently connected/streaming.
    /// Disconnecting mid-recording stops recording cleanly and preserves captured samples.
    /// Disconnecting does not interrupt playback of an already-recorded take.
    void setInputConnected(bool connected) noexcept
    {
        inputConnected_.store(connected, std::memory_order_release);
        if (!connected) {
            State expected = State::Recording;
            if (state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst)) {
                waitForRtQuiesce();
                pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
                playheadSamples_.store(0, std::memory_order_release);
                rtError_.store(ErrorCode::InputDisconnected, std::memory_order_release);
            }
        }
    }

    /// Called when the audio device stops or closes.
    void onDeviceStopped() noexcept
    {
        const State prevState = state_.load(std::memory_order_acquire);
        if (prevState == State::Recording) {
            State expected = State::Recording;
            if (state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst)) {
                waitForRtQuiesce();
                pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
                playheadSamples_.store(0, std::memory_order_release);
                rtError_.store(ErrorCode::DeviceStopped, std::memory_order_release);
            }
        } else if (prevState == State::Playing) {
            pause();
        }

        deviceOpen_.store(false, std::memory_order_release);
        inputConnected_.store(false, std::memory_order_release);
        configuredDeviceSampleRate_.store(0.0, std::memory_order_release);
    }

    /// Lock-free, allocation-free device error handler (safe to call from any thread).
    void onDeviceError() noexcept CHORALIM_NONBLOCKING
    {
        State expected = State::Recording;
        if (state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_acq_rel)) {
            rtError_.store(ErrorCode::DeviceError, std::memory_order_release);
            return;
        }
        expected = State::Playing;
        if (state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_acq_rel)) {
            rtError_.store(ErrorCode::DeviceError, std::memory_order_release);
        }
    }

    // ---- Real-time audio-thread entry points (wait-free, zero alloc/lock/IO) ----------------

    /// Captures mono Dry DI samples (matching Tap A) when recording is active.
    void processCapture(const float* dryMono,
                        std::size_t numSamples,
                        double deviceSampleRate,
                        bool inputConnected = true) noexcept CHORALIM_NONBLOCKING
    {
        if (numSamples == 0)
            return;

        const RtInFlightGuard guard(rtInFlight_);

        if (state_.load(std::memory_order_seq_cst) != State::Recording)
            return;

        if (!inputConnected || dryMono == nullptr) {
            stopRecordingFromRt(ErrorCode::InputDisconnected, false);
            return;
        }

        const double takeRate = takeSampleRate_.load(std::memory_order_acquire);
        if (!isValidSampleRate(deviceSampleRate) || !(takeRate > 0.0)
            || !sampleRatesMatch(deviceSampleRate, takeRate)) {
            stopRecordingFromRt(ErrorCode::SampleRateMismatch, false);
            return;
        }

        float* const dst = activeData_.load(std::memory_order_acquire);
        const std::size_t capacity = maxSamples_.load(std::memory_order_acquire);
        if (dst == nullptr || capacity == 0) {
            stopRecordingFromRt(ErrorCode::DeviceError, false);
            return;
        }

        const std::size_t written = writtenSamples_.load(std::memory_order_relaxed);
        if (written >= capacity) {
            stopRecordingFromRt(ErrorCode::None, true);
            return;
        }

        const std::size_t remaining = capacity - written;
        const std::size_t toCopy = std::min(numSamples, remaining);
        std::memcpy(dst + written, dryMono, toCopy * sizeof(float));

        const std::size_t newWritten = written + toCopy;
        writtenSamples_.store(newWritten, std::memory_order_release);

        if (newWritten >= capacity)
            stopRecordingFromRt(ErrorCode::None, true);
    }

    /// Mixes mono playback into `outLeft` and `outRight` (additive, preserving any live monitor
    /// signal already in those buffers). Stops cleanly at the end of the take or on rate mismatch.
    void processPlayback(float* outLeft,
                         float* outRight,
                         std::size_t numSamples,
                         double deviceSampleRate) noexcept CHORALIM_NONBLOCKING
    {
        if (numSamples == 0)
            return;

        const RtInFlightGuard guard(rtInFlight_);

        if (state_.load(std::memory_order_seq_cst) != State::Playing)
            return;

        const double takeRate = takeSampleRate_.load(std::memory_order_acquire);
        if (!isValidSampleRate(deviceSampleRate) || !(takeRate > 0.0)
            || !sampleRatesMatch(deviceSampleRate, takeRate)) {
            State expected = State::Playing;
            if (state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_acq_rel))
                rtError_.store(ErrorCode::SampleRateMismatch, std::memory_order_release);
            return;
        }

        const float* const src = activeData_.load(std::memory_order_acquire);
        const std::size_t written = writtenSamples_.load(std::memory_order_acquire);
        if (src == nullptr || written == 0) {
            State expected = State::Playing;
            (void) state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_acq_rel);
            return;
        }

        std::size_t pos = playheadSamples_.load(std::memory_order_relaxed);
        const std::size_t pending = pendingSeekSample_.exchange(kNoPendingSeek, std::memory_order_acq_rel);
        if (pending != kNoPendingSeek)
            pos = std::min(pending, written);

        if (pos >= written) {
            playheadSamples_.store(written, std::memory_order_release);
            State expected = State::Playing;
            (void) state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_acq_rel);
            return;
        }

        const std::size_t toRead = std::min(numSamples, written - pos);
        const bool writeLeft = (outLeft != nullptr);
        const bool writeRight = (outRight != nullptr && outRight != outLeft);

        if (writeLeft && writeRight) {
            for (std::size_t i = 0; i < toRead; ++i) {
                const float s = src[pos + i];
                outLeft[i] += s;
                outRight[i] += s;
            }
        } else if (writeLeft) {
            for (std::size_t i = 0; i < toRead; ++i)
                outLeft[i] += src[pos + i];
        } else if (writeRight) {
            for (std::size_t i = 0; i < toRead; ++i)
                outRight[i] += src[pos + i];
        }

        const std::size_t newPos = pos + toRead;
        playheadSamples_.store(newPos, std::memory_order_release);

        if (newPos >= written) {
            State expected = State::Playing;
            (void) state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_acq_rel);
        }
    }

    /// Convenience combined RT callback entry point (capture then playback).
    void processAudioBlock(const float* dryMono,
                           float* outLeft,
                           float* outRight,
                           std::size_t numSamples,
                           double deviceSampleRate,
                           bool inputConnected = true) noexcept CHORALIM_NONBLOCKING
    {
        processCapture(dryMono, numSamples, deviceSampleRate, inputConnected);
        processPlayback(outLeft, outRight, numSamples, deviceSampleRate);
    }

private:
    enum class State : std::uint32_t {
        Idle = 0,
        Recording = 1,
        Stopped = 2,
        Playing = 3,
    };

    enum class ErrorCode : std::uint32_t {
        None = 0,
        InputDisconnected = 1,
        SampleRateMismatch = 2,
        DeviceRestarted = 3,
        DeviceStopped = 4,
        DeviceError = 5,
    };

    static_assert(std::atomic<State>::is_always_lock_free, "atomic<State> must be lock-free");
    static_assert(std::atomic<ErrorCode>::is_always_lock_free, "atomic<ErrorCode> must be lock-free");
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "atomic<uint32_t> must be lock-free");
    static_assert(std::atomic<std::size_t>::is_always_lock_free, "atomic<size_t> must be lock-free");
    static_assert(std::atomic<double>::is_always_lock_free, "atomic<double> must be lock-free");
    static_assert(std::atomic<float*>::is_always_lock_free, "atomic<float*> must be lock-free");
    static_assert(std::atomic<bool>::is_always_lock_free, "atomic<bool> must be lock-free");

    static constexpr std::size_t kNoPendingSeek = (std::numeric_limits<std::size_t>::max)();

    struct Span {
        std::size_t start = 0;
        std::size_t length = 0;
        bool operator==(const Span&) const = default;
    };

    void pauseAndQuiesce() noexcept
    {
        State expected = State::Playing;
        (void) state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst);
        waitForRtQuiesce();
    }

    void seekSample(std::size_t sample) noexcept
    {
        pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
        playheadSamples_.store(std::min(sample, writtenSamples_.load(std::memory_order_acquire)),
                               std::memory_order_release);
    }

    void resetTimelineStorage() noexcept
    {
        timelineEdited_ = false;
        sourceSamples_ = 0;
        spans_.clear();
        std::vector<float>{}.swap(edited_);
    }

    // Message thread, RT quiesced and not reading edited_. Concatenates spans of the original
    // capture and crossfades each discontinuous join with the audio that originally followed
    // the outgoing span, so joins neither click nor dip. Trimmed edges fade from/to silence.
    void renderSpans(const std::vector<Span>& spans, std::size_t sourceCount) noexcept
    {
        const double rate = takeSampleRate_.load(std::memory_order_acquire);
        const auto fadeLength = static_cast<std::size_t>(std::max(1.0, std::round(rate * kJoinFadeSeconds)));
        const float* src = samples_.data();
        float* out = edited_.data();
        std::size_t cursor = 0;
        for (std::size_t i = 0; i < spans.size(); ++i) {
            const Span& span = spans[i];
            std::memcpy(out + cursor, src + span.start, span.length * sizeof(float));
            const std::size_t fade = std::min(fadeLength, span.length);
            if (i == 0) {
                if (span.start > 0)
                    for (std::size_t k = 0; k < fade; ++k)
                        out[k] *= static_cast<float>((static_cast<double>(k) + 0.5) / static_cast<double>(fade));
            } else {
                const Span& prev = spans[i - 1];
                const std::size_t tail = prev.start + prev.length;
                for (std::size_t k = 0; k < fade; ++k) {
                    const float gain = static_cast<float>((static_cast<double>(k) + 0.5) / static_cast<double>(fade));
                    const float outgoing = tail + k < sourceCount ? src[tail + k] : 0.0f;
                    out[cursor + k] = out[cursor + k] * gain + outgoing * (1.0f - gain);
                }
            }
            cursor += span.length;
        }
        const Span& last = spans.back();
        if (last.start + last.length < sourceCount) {
            const std::size_t fade = std::min(fadeLength, last.length);
            for (std::size_t k = 0; k < fade; ++k)
                out[cursor - 1 - k] *= static_cast<float>((static_cast<double>(k) + 0.5) / static_cast<double>(fade));
        }
    }

    class RtInFlightGuard {
    public:
        explicit RtInFlightGuard(std::atomic<std::uint32_t>& counter) noexcept CHORALIM_NONBLOCKING
            : counter_(counter)
        {
            counter_.fetch_add(1, std::memory_order_seq_cst);
        }

        ~RtInFlightGuard() noexcept CHORALIM_NONBLOCKING
        {
            counter_.fetch_sub(1, std::memory_order_release);
        }

        RtInFlightGuard(const RtInFlightGuard&) = delete;
        RtInFlightGuard& operator=(const RtInFlightGuard&) = delete;

    private:
        std::atomic<std::uint32_t>& counter_;
    };

    static double sanitizeMaxDuration(double seconds) noexcept
    {
        if (!std::isfinite(seconds) || seconds <= 0.0)
            return kDefaultMaxDurationSeconds;
        return seconds;
    }

    static bool isValidSampleRate(double sr) noexcept CHORALIM_NONBLOCKING
    {
        return std::isfinite(sr) && sr > 0.0 && sr <= kMaxSampleRate;
    }

    static bool sampleRatesMatch(double a, double b) noexcept CHORALIM_NONBLOCKING
    {
        return std::fabs(a - b) <= kSampleRateToleranceHz;
    }

    static std::size_t computeMaxSamples(double sampleRate, double maxDurationSeconds) noexcept
    {
        const double raw = sampleRate * maxDurationSeconds;
        if (!std::isfinite(raw) || raw < 1.0)
            return 0;
        const double rounded = std::round(raw);
        if (rounded > static_cast<double>((std::numeric_limits<std::size_t>::max)() / sizeof(float)))
            return 0;
        return static_cast<std::size_t>(rounded);
    }

    static std::size_t secondsToSampleClamped(double seconds,
                                              double sampleRate,
                                              std::size_t maxSample) noexcept
    {
        if (!(seconds > 0.0))
            return 0;
        const double raw = std::round(seconds * sampleRate);
        if (!std::isfinite(raw) || raw <= 0.0)
            return 0;
        if (raw >= static_cast<double>(maxSample))
            return maxSample;
        return static_cast<std::size_t>(raw);
    }

    static std::string errorCodeToString(ErrorCode code)
    {
        switch (code) {
            case ErrorCode::None:
                return {};
            case ErrorCode::InputDisconnected:
                return "Recording stopped: selected audio input channel disconnected.";
            case ErrorCode::SampleRateMismatch:
                return "Audio device sample rate does not match recorded take sample rate.";
            case ErrorCode::DeviceRestarted:
                return "Recording stopped: audio device restarted.";
            case ErrorCode::DeviceStopped:
                return "Recording stopped: audio device stopped.";
            case ErrorCode::DeviceError:
                return "Audio device error interrupted take transport.";
        }
        return {};
    }

    void stopRecordingFromRt(ErrorCode err, bool hitLimit) noexcept CHORALIM_NONBLOCKING
    {
        if (hitLimit)
            limitReached_.store(true, std::memory_order_release);
        if (err != ErrorCode::None)
            rtError_.store(err, std::memory_order_release);
        pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
        playheadSamples_.store(0, std::memory_order_release);
        State expected = State::Recording;
        (void) state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_acq_rel);
    }

    void waitForRtQuiesce() const noexcept
    {
        while (rtInFlight_.load(std::memory_order_seq_cst) != 0)
            std::this_thread::yield();
    }

    void setMessageError(const char* text)
    {
        rtError_.store(ErrorCode::None, std::memory_order_release);
        messageError_ = text;
    }

    void clearError() noexcept
    {
        rtError_.store(ErrorCode::None, std::memory_order_release);
        messageError_.clear();
    }

    const double maxDurationSeconds_ = kDefaultMaxDurationSeconds;

    // Message-thread-owned backing storage (never mutated while RT can observe it).
    std::vector<float> samples_;   // immutable original capture once recording stops
    std::vector<float> edited_;    // rendered non-destructive timeline (capacity = capture cap)
    std::vector<Span> spans_;      // merged source spans currently rendered into edited_
    std::size_t sourceSamples_ = 0;
    bool timelineEdited_ = false;
    std::string messageError_;

    // Shared control / RT state on its own cache line.
    alignas(core::kCacheLineSize) std::atomic<State> state_ { State::Idle };
    std::atomic<std::uint32_t> rtInFlight_ { 0 };
    std::atomic<float*> activeData_ { nullptr };
    std::atomic<std::size_t> maxSamples_ { 0 };
    std::atomic<double> takeSampleRate_ { 0.0 };
    std::atomic<bool> limitReached_ { false };
    std::atomic<ErrorCode> rtError_ { ErrorCode::None };

    // Device state (published by message thread / AudioEngine).
    std::atomic<bool> deviceOpen_ { true };
    std::atomic<bool> inputConnected_ { true };
    std::atomic<double> configuredDeviceSampleRate_ { 0.0 };

    // RT-updated cursors on a separate cache line to avoid false sharing with control flags.
    alignas(core::kCacheLineSize) std::atomic<std::size_t> writtenSamples_ { 0 };
    std::atomic<std::size_t> playheadSamples_ { 0 };
    std::atomic<std::size_t> pendingSeekSample_ { kNoPendingSeek };
};

#if defined(_MSC_VER)
#  pragma warning(pop)
#endif

} // namespace choralim::app
