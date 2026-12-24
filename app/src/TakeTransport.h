// SPDX-License-Identifier: GPL-3.0-or-later
//
// TakeTransport — bounded, real-time-safe mono Dry DI capture with optional stereo monitor playback.
//
// Threading contract
//  * RT audio thread (wait-free, zero allocations, locks, I/O, or exceptions):
//      processCapture(), processPlayback(), processAudioBlock()
//  * Any thread (lock-free, allocation-free):
//      onDeviceError(), isRecording(), isPlaying(), sampleRate(), durationSeconds(),
//      positionSeconds(), sampleCount(), reachedLimit(),
//      setMetronome(), metronomeEnabled(), bpm(), beatsPerBar(),
//      setMetronomeOffsetSeconds(), metronomeOffsetSeconds(), setPlaybackMix()
//  * Message thread (serialized caller):
//      startRecording(), stopRecording(), loadTake(), play(), pause(), seek(), clear(),
//      copySamples(), error(), onDeviceAboutToStart(), onDeviceStopped(),
//      setDeviceSampleRate(), setInputConnected(), setTimeline(), peakEnvelope(),
//      setTabPlayback(), setPracticePlayback(), copyPlaybackStereo(), setPlaybackLoop()
//
// Synchronization design
//  * Sample storage is allocated once on the message thread in startRecording() for up to
//    maxDurationSeconds (default 300 s) and never resized while the RT thread can observe it.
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
//  * The edited buffer is grown to fit the edit, before any state changes; an
//    allocation failure leaves the transport untouched. An identity timeline (for example only
//    splits) plays the original capture directly, bit for bit.
#pragma once

#include <choralim/core/rt_safety.hpp>
#include <choralim/core/take_limits.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numbers>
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
    static constexpr double kDefaultMaxDurationSeconds = core::kDefaultTakeSeconds;
    static constexpr double kMaxSampleRate = 384000.0;
    static constexpr double kSampleRateToleranceHz = 0.5;
    /// Crossfade applied at discontinuous clip joins and at trimmed take edges.
    static constexpr double kJoinFadeSeconds = 0.003;
    static constexpr int kMinMetronomeBpm = 30;
    static constexpr int kMaxMetronomeBpm = 300;
    static constexpr int kDefaultMetronomeBpm = 120;
    static constexpr int kMinMetronomeBeatsPerBar = 2;
    static constexpr int kMaxMetronomeBeatsPerBar = 12;
    static constexpr int kDefaultMetronomeBeatsPerBar = 4;
    static constexpr double kMaxMetronomeOffsetSeconds = 3600.0;

    explicit TakeTransport(double maxDurationSeconds = kDefaultMaxDurationSeconds) noexcept
        : maxDurationSeconds_(sanitizeMaxDuration(maxDurationSeconds))
    {
        // Blackman-windowed sinc. Only one half is needed by the symmetric
        // interpolator. Compute the table here, never on first use in RT.
        sinc_[0] = 1.0f;
        for (std::size_t i = 1; i < sinc_.size(); ++i) {
            const double x = std::numbers::pi * static_cast<double>(i) / kSincResolution;
            const double angle = x / kSincRadius;
            const double window = 0.42 + 0.5 * std::cos(angle) + 0.08 * std::cos(2.0 * angle);
            sinc_[i] = static_cast<float>(window * std::sin(x) / x);
        }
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

    using Stereo = std::array<std::vector<float>, 2>;

    /// Install an audition-only layer at the source sample rate. Neither this
    /// layer nor the mix is ever printed into a take, a project or a WAV.
    bool setTabPlayback(Stereo audio) { return setPlaybackLayer(tab_, audio); }

    /// Optional speed-compensated original, aligned to the same project clock.
    bool setPracticePlayback(Stereo audio) { return setPlaybackLayer(practice_, audio); }

    /// The audible original without any practice processing, tab or gain.
    [[nodiscard]] Stereo copyPlaybackStereo() const
    {
        if (hasWetPlayback())
            return copyWetSamples();
        Stereo result;
        result[0] = copySamples();
        result[1] = result[0];
        return result;
    }

    /// Gains are published together, so switching between solos is atomic.
    /// Speed is varispeed for both layers, in units of project seconds per second.
    void setPlaybackMix(float original, float synth, double speed) noexcept
    {
        gains_.store({std::isfinite(original) ? std::clamp(original, 0.0f, 1.0f) : 1.0f,
                      std::isfinite(synth) ? std::clamp(synth, 0.0f, 1.0f) : 0.0f},
                     std::memory_order_release);
        speed_.store(std::isfinite(speed) ? std::clamp(speed, 0.5, 1.5) : 1.0, std::memory_order_release);
    }

    /// Repeat [start, end) in project seconds. Pass (0, 0) to disable.
    bool setPlaybackLoop(double startSeconds, double endSeconds) noexcept
    {
        if (startSeconds == 0.0 && endSeconds == 0.0) {
            loop_.store({}, std::memory_order_release);
            return true;
        }
        if (isRecording() || !(startSeconds >= 0 && startSeconds < endSeconds && endSeconds <= durationSeconds()))
            return false;
        const auto first = secondsToSampleClamped(startSeconds, sampleRate(), sampleCount());
        const auto end = secondsToSampleClamped(endSeconds, sampleRate(), sampleCount());
        if (first >= end || end > std::numeric_limits<std::uint32_t>::max())
            return false;
        loop_.store({static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(end)}, std::memory_order_release);
        return true;
    }

    struct WetInput {
        const float* left;
        const float* right;
        std::size_t latency;
        const std::uint8_t* valid; // per-frame worker replies, excluding priming and dropouts
    };

    /// Only affects the next take. Zero leaves the dry-only allocation unchanged.
    void setWetCaptureLimit(std::size_t frames) noexcept
    {
        wetLimit_.store(frames, std::memory_order_relaxed);
    }

    [[nodiscard]] bool hasWetPlayback() const noexcept
    {
        return hasWet_.load(std::memory_order_acquire);
    }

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
        recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
        waitForRtQuiesce();
        resetTimelineStorage();
        metronomeParams_ = computeMetronomeParams(sampleRate);
        recordMetronomeSample_.store(0, std::memory_order_release);
        metronomeResetEpoch_.fetch_add(1, std::memory_order_release);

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

        // Wet storage is optional. Never sacrifice a dry take for a failed allocation.
        const auto wetFrames = std::min(maxSamples, wetLimit_.load(std::memory_order_relaxed));
        try {
            for (auto& channel : wet_)
                channel.resize(wetFrames);
        } catch (...) {
            wet_ = {};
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
    void stopRecording(bool finishWet = false) noexcept
    {
        // On explicit stop freeze the dry cursor and collect outstanding frames.
        // Only the message thread waits, and only for a bounded time if the device stalls.
        if (finishWet && isRecording() && pendingWet_.load(std::memory_order_acquire)) {
            drainWet_.store(true, std::memory_order_release);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(40);
            while (isRecording() && pendingWet_.load(std::memory_order_acquire)
                   && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        State expected = State::Recording;
        const bool wasRecording =
            state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst);

        // Always quiesce when stopping (even if RT just self-stopped at the limit or on error)
        // so the caller has a strict happens-before guarantee with the last RT capture block.
        if (wasRecording || expected == State::Stopped) {
            waitForRtQuiesce();
            if (!hasWetPlayback())
                wet_ = {}; // muted, bypassed, unavailable or over budget
            recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
            metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
            if (wasRecording) {
                pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
                playheadSamples_.store(0, std::memory_order_release);
            }
        }
    }

    /// Installs saved dry audio and optional stereo playback into an empty, stopped transport.
    /// Does not require an open audio device, connected input, or matching playback sample rate,
    /// preserves `sampleRate` verbatim, and never starts playback until play() is called.
    /// Rejects non-empty transports, invalid sample rates, empty/non-finite audio, or takes
    /// exceeding maxDurationSeconds without disturbing existing state.
    bool loadTake(std::vector<float> samples, double sampleRate, Stereo wet = {})
    {
        if (state_.load(std::memory_order_acquire) != State::Idle)
            return false;

        if (!isValidSampleRate(sampleRate)) {
            setMessageError("Invalid take sample rate.");
            return false;
        }

        if (samples.empty()) {
            setMessageError("Saved take contains no audio samples.");
            return false;
        }

        const std::size_t maxSamples = computeMaxSamples(sampleRate, maxDurationSeconds_);
        if (maxSamples == 0) {
            setMessageError("Invalid take buffer duration.");
            return false;
        }

        if (samples.size() > maxSamples) {
            setMessageError("Saved take exceeds maximum take duration.");
            return false;
        }

        if (!std::all_of(samples.begin(), samples.end(), [](float s) { return std::isfinite(s); })) {
            setMessageError("Saved take contains non-finite audio samples.");
            return false;
        }

        if (!wet[0].empty() || !wet[1].empty()) {
            for (const auto& channel : wet) {
                if (channel.size() != samples.size()
                    || !std::all_of(channel.begin(), channel.end(), [](float s) { return std::isfinite(s); })) {
                    setMessageError("Invalid stereo playback audio.");
                    return false;
                }
            }
        }

        // Quiesce any exiting RT callback before replacing backing storage and metronome params.
        state_.store(State::Idle, std::memory_order_seq_cst);
        recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
        waitForRtQuiesce();
        resetTimelineStorage();
        metronomeParams_ = computeMetronomeParams(sampleRate);
        recordMetronomeSample_.store(0, std::memory_order_release);
        metronomeResetEpoch_.fetch_add(1, std::memory_order_release);

        samples_ = std::move(samples);
        wet_ = std::move(wet);
        hasWet_.store(!wet_[0].empty(), std::memory_order_release);
        const std::size_t loadedSamples = samples_.size();

        clearError();
        activeData_.store(samples_.data(), std::memory_order_release);
        maxSamples_.store(maxSamples, std::memory_order_release);
        writtenSamples_.store(loadedSamples, std::memory_order_release);
        playheadSamples_.store(0, std::memory_order_release);
        pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
        takeSampleRate_.store(sampleRate, std::memory_order_release);
        limitReached_.store(false, std::memory_order_release);

        state_.store(State::Stopped, std::memory_order_seq_cst);
        return true;
    }

    /// Starts playback of the stopped take from `fromSeconds` (clamped to [0, duration]).
    /// Never called automatically; playback starts only on explicit request.
    /// Rejects playback when recording, when no audio is captured, when the device is closed,
    /// when `fromSeconds` is non-finite, or when starting at/past the end of the take.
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

        // A restart may have changed the output clock since the last play.
        recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
        pauseAndQuiesce();
        cursorError_ = 0;
        const double deviceRate = configuredDeviceSampleRate_.load(std::memory_order_acquire);
        metronomeParams_ = computeMetronomeParams(deviceRate > 0 ? deviceRate : sr);

        // Resuming the published position must not round away sub-frame phase.
        const double cursor = playheadSamples_.load(std::memory_order_acquire);
        double targetSample = fromSeconds == cursor / sr ? cursor
            : static_cast<double>(secondsToSampleClamped(fromSeconds, sr, written));
        const auto loop = loop_.load(std::memory_order_acquire);
        if (loop.end && (targetSample < loop.first || targetSample >= loop.end))
            targetSample = loop.first;
        pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
        playheadSamples_.store(targetSample, std::memory_order_release);

        if (targetSample >= static_cast<double>(written)) {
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
        metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
        const std::size_t pending = pendingSeekSample_.exchange(kNoPendingSeek, std::memory_order_acq_rel);
        if (pending != kNoPendingSeek)
            playheadSamples_.store(static_cast<double>(pending), std::memory_order_release);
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
                metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
                pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
                playheadSamples_.store(static_cast<double>(written), std::memory_order_release);
            } else {
                pendingSeekSample_.store(targetSample, std::memory_order_release);
            }
        } else {
            pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
            playheadSamples_.store(static_cast<double>(targetSample), std::memory_order_release);
        }
    }

    /// Stops any active recording or playback, releases captured samples, and clears errors.
    void clear() noexcept
    {
        state_.store(State::Idle, std::memory_order_seq_cst);
        recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
        waitForRtQuiesce();

        activeData_.store(nullptr, std::memory_order_release);
        maxSamples_.store(0, std::memory_order_release);
        writtenSamples_.store(0, std::memory_order_release);
        playheadSamples_.store(0, std::memory_order_release);
        pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
        recordMetronomeSample_.store(0, std::memory_order_release);
        metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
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
        const std::size_t pos = (pending != kNoPendingSeek) ? pending
            : static_cast<std::size_t>(std::round(playheadSamples_.load(std::memory_order_acquire)));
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

        if (!identity && edited_.size() < total) {
            try {
                std::vector<float> storage(total, 0.0f);
                Stereo stereo;
                if (hasWetPlayback())
                    for (auto& channel : stereo)
                        channel.resize(total);
                // Not yet visible to RT: edited_ is only published below, after quiescing.
                pauseAndQuiesce();
                edited_.swap(storage);
                editedWet_.swap(stereo);
            } catch (...) {
                setMessageError("Not enough memory to edit this take.");
                return false;
            }
        }

        pauseAndQuiesce();
        clearPlaybackLayers();
        const std::size_t sourceCount = source;
        if (identity) {
            activeData_.store(samples_.data(), std::memory_order_release);
            writtenSamples_.store(source, std::memory_order_release);
            timelineEdited_ = false;
            spans_.clear();
        } else {
            renderSpans(next, sourceCount, samples_.data(), edited_.data());
            if (hasWetPlayback())
                for (std::size_t ch = 0; ch < 2; ++ch)
                    renderSpans(next, sourceCount, wet_[ch].data(), editedWet_[ch].data());
            sourceSamples_ = sourceCount;
            timelineEdited_ = true;
            spans_ = std::move(next);
            activeData_.store(edited_.data(), std::memory_order_release);
            writtenSamples_.store(total, std::memory_order_release);
        }
        seekSample(playheadSample);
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
        const double pos = (pending != kNoPendingSeek) ? static_cast<double>(pending)
                                                      : playheadSamples_.load(std::memory_order_acquire);
        return pos / sr;
    }

    /// Message thread only. Clear the destination when starting a new take.
    /// The audio callback publishes an immutable prefix with a release store
    /// after each copy. Never scan the unfinished bin or rescan older audio.
    void appendRecordingPeaks(std::vector<float>& peaks) const
    {
        if (!isRecording())
            return;
        const auto written = writtenSamples_.load(std::memory_order_acquire);
        const double samplesPerBin = sampleRate() / 20.0;
        if (!(samplesPerBin >= 1.0))
            return;
        const auto boundary = [samplesPerBin](std::size_t i) {
            return static_cast<std::size_t>(std::round(static_cast<double>(i) * samplesPerBin));
        };
        auto begin = boundary(peaks.size());
        for (;;) {
            const auto end = boundary(peaks.size() + 1);
            if (end > written)
                break;
            float peak = 0;
            for (auto i = begin; i < end; ++i)
                peak = std::max(peak, std::abs(samples_[i]));
            peaks.push_back(std::min(peak, 1.0f));
            begin = end;
        }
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

    /// Playback only. Analysis, waveform and DI export always use copySamples().
    [[nodiscard]] Stereo copyWetSamples() const
    {
        if (isRecording() || !hasWetPlayback())
            return {};
        if (!isPlaying())
            waitForRtQuiesce(); // a device error may have interrupted the final delayed write
        const auto& active = timelineEdited_ ? editedWet_ : wet_;
        Stereo result;
        for (std::size_t ch = 0; ch < 2; ++ch)
            result[ch].assign(active[ch].data(), active[ch].data() + sampleCount());
        return result;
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

    // ---- Metronome control (lock-free, allocation-free, safe from any thread) ---------------

    /// Configures the standalone transport metronome. `bpm` is clamped to [30, 300] and
    /// `beatsPerBar` is clamped to [2, 12]. Takes effect immediately on the next RT block.
    void setMetronome(bool enabled, int bpm, int beatsPerBar) noexcept
    {
        metronomeConfig_.store(packMetronomeConfig(enabled, bpm, beatsPerBar),
                               std::memory_order_release);
    }

    [[nodiscard]] bool metronomeEnabled() const noexcept
    {
        return unpackMetronomeEnabled(metronomeConfig_.load(std::memory_order_acquire));
    }

    [[nodiscard]] int bpm() const noexcept
    {
        return unpackMetronomeBpm(metronomeConfig_.load(std::memory_order_acquire));
    }

    [[nodiscard]] int beatsPerBar() const noexcept
    {
        return unpackMetronomeBeatsPerBar(metronomeConfig_.load(std::memory_order_acquire));
    }

    /// Optional beat-1 grid anchor offset in seconds (default 0.0). Positive values delay beat 1;
    /// negative values preserve bar/beat alignment after trimming the front of a take.
    /// Non-finite values are ignored.
    void setMetronomeOffsetSeconds(double offsetSeconds) noexcept
    {
        if (!std::isfinite(offsetSeconds))
            return;
        const double clamped = std::clamp(offsetSeconds,
                                          -kMaxMetronomeOffsetSeconds,
                                          kMaxMetronomeOffsetSeconds);
        metronomeOffsetSeconds_.store(clamped, std::memory_order_release);
    }

    [[nodiscard]] double metronomeOffsetSeconds() const noexcept
    {
        return metronomeOffsetSeconds_.load(std::memory_order_acquire);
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
                recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
                metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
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
        }

        recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
        metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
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
        if (currentState == State::Recording && sanitizedRate > 0.0 && takeRate > 0.0
            && !sampleRatesMatch(sanitizedRate, takeRate)) {
            State expected = State::Recording;
            if (state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst)) {
                waitForRtQuiesce();
                recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
                metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
                pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
                playheadSamples_.store(0, std::memory_order_release);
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
                recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
                metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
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
                recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
                metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
                pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
                playheadSamples_.store(0, std::memory_order_release);
                rtError_.store(ErrorCode::DeviceStopped, std::memory_order_release);
            }
        } else if (prevState == State::Playing) {
            pause();
        }

        recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
        metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
        deviceOpen_.store(false, std::memory_order_release);
        inputConnected_.store(false, std::memory_order_release);
        configuredDeviceSampleRate_.store(0.0, std::memory_order_release);
    }

    /// Lock-free, allocation-free device error handler (safe to call from any thread).
    void onDeviceError() noexcept CHORALIM_NONBLOCKING
    {
        recordMetronomeTailPending_.store(false, std::memory_order_release);
        metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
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
                        bool inputConnected = true,
                        WetInput wet = {}) noexcept CHORALIM_NONBLOCKING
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

        if (drainWet_.load(std::memory_order_acquire)) {
            captureWet(wet, written + drainedFrames_, numSamples, written);
            drainedFrames_ += numSamples;
            if (!wet.valid || drainedFrames_ >= wet.latency)
                pendingWet_.store(false, std::memory_order_release);
            return;
        }

        const std::size_t remaining = capacity - written;
        const std::size_t toCopy = std::min(numSamples, remaining);
        std::memcpy(dst + written, dryMono, toCopy * sizeof(float));

        const std::size_t newWritten = written + toCopy;
        if (newWritten <= wet_[0].size()) {
            // Pre-fill from DI. Late, muted, bypassed or interrupted intervals stay playable.
            for (auto& channel : wet_)
                std::memcpy(channel.data() + written, dryMono, toCopy * sizeof(float));
            captureWet(wet, written, numSamples, newWritten);
            pendingWet_.store(wet.valid && wet.latency != 0, std::memory_order_release);
        } else if (!wet_[0].empty()) {
            // At extreme sample rates a full DI take can outgrow the portable stereo budget.
            hasWet_.store(false, std::memory_order_release);
            pendingWet_.store(false, std::memory_order_release);
        }
        writtenSamples_.store(newWritten, std::memory_order_release);

        if (newWritten >= capacity)
            stopRecordingFromRt(ErrorCode::None, true);
    }

    /// Mixes stereo or dry mono playback and the optional metronome click additively
    /// into `outLeft` and `outRight`, preserving any live monitor signal
    /// already in those buffers and staying completely independent of monitor mute or Dry DI
    /// capture. The take stays at its source rate even across device changes.
    void processPlayback(float* outLeft,
                         float* outRight,
                         std::size_t numSamples,
                         double deviceSampleRate) noexcept CHORALIM_NONBLOCKING
    {
        if (numSamples == 0)
            return;

        const RtInFlightGuard guard(rtInFlight_);

        const State currentState = state_.load(std::memory_order_seq_cst);
        if (currentState == State::Recording) {
            processRecordingMetronome(outLeft, outRight, numSamples, deviceSampleRate, false);
            return;
        }

        if (currentState == State::Stopped) {
            if (recordMetronomeTailPending_.exchange(false, std::memory_order_acq_rel))
                processRecordingMetronome(outLeft, outRight, numSamples, deviceSampleRate, true);
            return;
        }

        if (currentState != State::Playing)
            return;

        const double takeRate = takeSampleRate_.load(std::memory_order_acquire);
        if (!isValidSampleRate(deviceSampleRate) || deviceSampleRate < 1.0 || !(takeRate > 0.0)) {
            metronomeVoice_.reset();
            State expected = State::Playing;
            if (state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_acq_rel))
                rtError_.store(ErrorCode::SampleRateMismatch, std::memory_order_release);
            return;
        }

        const float* const src = activeData_.load(std::memory_order_acquire);
        const std::size_t written = writtenSamples_.load(std::memory_order_acquire);
        if (src == nullptr || written == 0) {
            metronomeVoice_.reset();
            State expected = State::Playing;
            (void) state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_acq_rel);
            return;
        }

        const auto loop = loop_.load(std::memory_order_acquire);
        const std::size_t first = loop.first;
        const std::size_t end = loop.end ? loop.end : written;
        double pos = playheadSamples_.load(std::memory_order_relaxed);
        const auto pending = pendingSeekSample_.exchange(kNoPendingSeek, std::memory_order_acq_rel);
        if (pending != kNoPendingSeek) {
            pos = static_cast<double>(pending);
            cursorError_ = 0;
        }
        if (loop.end && (pos < loop.first || pos >= loop.end)) {
            pos = static_cast<double>(first);
            cursorError_ = 0;
        }

        const auto gains = gains_.load(std::memory_order_acquire);
        const auto& original = !practice_[0].empty() ? practice_ : (timelineEdited_ ? editedWet_ : wet_);
        const bool stereo = !practice_[0].empty() || hasWetPlayback();
        const PlaybackSources sources {stereo ? original[0].data() : src, stereo ? original[1].data() : src,
                                       tab_[0].data(), tab_[1].data(), gains.original,
                                       tab_[0].empty() ? 0.0f : gains.synth};

        // A single fractional source cursor drives every layer. Derive each
        // frame from its segment origin to avoid accumulating per-sample drift.
        const double speed = speed_.load(std::memory_order_acquire);
        const double step = takeRate * speed / deviceSampleRate;
        const double clockRate = deviceSampleRate / speed;
        constexpr double boundaryTolerance = 1e-7; // source frames
        const double boundary = static_cast<double>(end) - boundaryTolerance;
        std::size_t rendered = 0;
        while (rendered < numSamples && pos < static_cast<double>(end)) {
            const auto start = rendered;
            const double origin = pos;
            double advance;
            do {
                if ((outLeft || outRight) && (sources.original != 0 || sources.synth != 0)) {
                    const auto [l, r] = playbackFrame(sources, pos, step, first, end);
                    if (outLeft && outRight && outLeft != outRight) {
                        outLeft[rendered] += l;
                        outRight[rendered] += r;
                    } else {
                        (outLeft ? outLeft : outRight)[rendered] += 0.5f * l + 0.5f * r;
                    }
                }
                ++rendered;
                advance = static_cast<double>(rendered - start) * step - cursorError_;
                pos = origin + advance;
            } while (rendered < numSamples && pos < boundary);
            // Compensated summation across callbacks keeps a long take from
            // gaining an extra output frame at its end after many tiny blocks.
            cursorError_ = (pos - origin) - advance;

            // Schedule clicks in device frames, preserving project tempo and
            // offsets. A loop can cross several beat grids in one callback.
            renderMetronome(outLeft ? outLeft + start : nullptr, outRight ? outRight + start : nullptr,
                            static_cast<std::size_t>(std::round(origin / step)), rendered - start, clockRate);

            if (pos >= boundary) {
                cursorError_ = 0;
                if (loop.end) {
                    // Keep fractional overshoot, even for a loop shorter than one device frame.
                    const double excess = pos - static_cast<double>(end);
                    pos = static_cast<double>(first) + std::fmod(std::max(0.0, excess), static_cast<double>(end - first));
                    metronomeVoice_.reset();
                } else {
                    pos = static_cast<double>(end);
                }
            }
        }
        playheadSamples_.store(pos, std::memory_order_release);
        if (pos >= static_cast<double>(written)) {
            metronomeVoice_.reset();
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
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "atomic<uint64_t> must be lock-free");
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

public:
    // Inactive recordings own their buffers, never the device or the callback.
    // Only exchangeStoppedTake can publish a buffer to the audio thread.
    class StoredTake {
        friend class TakeTransport;
        std::vector<float> samples, edited;
        Stereo wet, editedWet;
        std::vector<Span> spans;
        std::size_t source = 0, length = 0, capacity = 0;
        double rate = 0, cursor = 0;
        bool modified = false, atLimit = false;

    public:
        double durationSeconds() const noexcept { return rate > 0 ? static_cast<double>(length) / rate : 0; }
        double positionSeconds() const noexcept { return rate > 0 ? static_cast<double>(cursor) / rate : 0; }
        double sampleRate() const noexcept { return rate; }
        // exchangeStoppedTake trims all channels to their logical lengths.
        const std::vector<float>& renderedSamples() const noexcept { return modified ? edited : samples; }
        const Stereo& renderedWet() const noexcept { return modified ? editedWet : wet; }
        std::size_t bytes() const noexcept
        {
            return (samples.capacity() + edited.capacity() + wet[0].capacity() + wet[1].capacity()
                    + editedWet[0].capacity() + editedWet[1].capacity()) * sizeof(float);
        }
    };

    // Message thread only. An empty StoredTake parks the current recording.
    // Shrink unused preallocation after detaching it, never during capture.
    bool exchangeStoppedTake(StoredTake& other) noexcept
    {
        if (isRecording())
            return false;
        pause();
        state_.store(State::Idle, std::memory_order_seq_cst);
        recordMetronomeTailPending_.store(false, std::memory_order_seq_cst);
        waitForRtQuiesce();
        clearPlaybackLayers();
        activeData_.store(nullptr, std::memory_order_release);

        if (!hasWetPlayback())
            wet_ = {};
        other.wet.swap(wet_);
        other.editedWet.swap(editedWet_);
        hasWet_.store(!wet_[0].empty(), std::memory_order_release);
        other.samples.swap(samples_);
        other.edited.swap(edited_);
        other.spans.swap(spans_);
        std::swap(other.modified, timelineEdited_);
        std::swap(other.source, sourceSamples_);
        other.rate = takeSampleRate_.exchange(other.rate);
        other.capacity = maxSamples_.exchange(other.capacity);
        other.length = writtenSamples_.exchange(other.length);
        other.cursor = playheadSamples_.exchange(other.cursor);
        other.atLimit = limitReached_.exchange(other.atLimit);
        pendingSeekSample_.store(kNoPendingSeek);
        recordMetronomeSample_.store(0);
        metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
        clearError();
        if (!samples_.empty()) {
            metronomeParams_ = computeMetronomeParams(sampleRate());
            activeData_.store(timelineEdited_ ? edited_.data() : samples_.data(), std::memory_order_release);
            state_.store(State::Stopped, std::memory_order_seq_cst);
        }
        // shrink_to_fit is optional. A failed compaction cannot lose a take.
        other.samples.resize(other.modified ? other.source : other.length);
        other.edited.resize(other.modified ? other.length : 0);
        if (!other.wet[0].empty()) {
            for (auto& channel : other.wet)
                channel.resize(other.samples.size());
            for (auto& channel : other.editedWet)
                channel.resize(other.edited.size());
        }
        try {
            for (auto& channel : other.wet) channel.shrink_to_fit();
            for (auto& channel : other.editedWet) channel.shrink_to_fit();
            other.samples.shrink_to_fit();
            other.edited.shrink_to_fit();
        } catch (...) {}
        return true;
    }

private:
    struct PlaybackSources {
        const float *left, *right, *tabLeft, *tabRight;
        float original, synth;

        std::array<float, 2> frame(std::size_t index) const noexcept CHORALIM_NONBLOCKING
        {
            float l = left[index] * original, r = right[index] * original;
            if (synth != 0.0f) {
                l += tabLeft[index] * synth;
                r += tabRight[index] * synth;
            }
            return {l, r};
        }
    };

    // Expand the low-pass kernel when decimating, limiting its width to
    // the supported 384 kHz -> 8 kHz range at 1.5x speed. Reads are confined
    // to the selected region, with constant extension at either boundary.
    std::array<float, 2> playbackFrame(const PlaybackSources& sources, double pos, double step,
                                       std::size_t first, std::size_t end) const noexcept CHORALIM_NONBLOCKING
    {
        const auto index = static_cast<std::size_t>(pos);
        if (step <= 1.0 && pos == static_cast<double>(index))
            return sources.frame(index);

        const double width = step > 1.0 ? std::min(step, 72.0) / 0.92 : 1.0;
        const double scale = kSincResolution / width;
        const int radius = static_cast<int>(std::ceil(kSincRadius * width));
        const double fraction = pos - static_cast<double>(index);
        double left = 0, right = 0, sum = 0;
        for (int tap = 1 - radius; tap <= radius; ++tap) {
            const double x = std::abs(static_cast<double>(tap) - fraction) * scale;
            const auto bin = static_cast<std::size_t>(x);
            if (bin >= sinc_.size() - 1)
                continue;
            const double weight = sinc_[bin] + (sinc_[bin + 1] - sinc_[bin]) * (x - static_cast<double>(bin));
            const auto frame = std::clamp(static_cast<std::int64_t>(index) + tap,
                                          static_cast<std::int64_t>(first), static_cast<std::int64_t>(end - 1));
            const auto [l, r] = sources.frame(static_cast<std::size_t>(frame));
            left += l * weight;
            right += r * weight;
            sum += weight;
        }
        return {static_cast<float>(left / sum), static_cast<float>(right / sum)};
    }

    void captureWet(WetInput wet, std::size_t blockStart, std::size_t frames,
                    std::size_t end) noexcept CHORALIM_NONBLOCKING
    {
        if (!wet.valid || !wet.left || !wet.right || end > wet_[0].size())
            return;
        // The monitor is behind DI by the worker pipeline plus plugin latency.
        // Never import pre-roll or advance the dry cursor to accommodate the delay.
        const auto skip = wet.latency > blockStart ? wet.latency - blockStart : 0;
        bool received = false;
        for (auto i = skip; i < frames; ++i) {
            const auto target = blockStart + i - wet.latency;
            if (target >= end)
                break;
            if (wet.valid[i] && std::isfinite(wet.left[i]) && std::isfinite(wet.right[i])) {
                wet_[0][target] = wet.left[i];
                wet_[1][target] = wet.right[i];
                received = true;
            }
        }
        if (received)
            hasWet_.store(true, std::memory_order_release);
    }

    void pauseAndQuiesce() noexcept
    {
        State expected = State::Playing;
        (void) state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst);
        waitForRtQuiesce();
        metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
    }

    void seekSample(std::size_t sample) noexcept
    {
        pendingSeekSample_.store(kNoPendingSeek, std::memory_order_release);
        playheadSamples_.store(static_cast<double>(std::min(sample, sampleCount())), std::memory_order_release);
    }

    bool setPlaybackLayer(Stereo& layer, Stereo& audio)
    {
        if (isRecording())
            return false;
        if (!audio[0].empty() || !audio[1].empty()) {
            const auto frames = sampleCount();
            for (const auto& channel : audio)
                if (channel.size() != frames ||
                    !std::all_of(channel.begin(), channel.end(), [](float s) { return std::isfinite(s); }))
                    return false;
        }

        State expected = State::Playing;
        const bool resume = state_.compare_exchange_strong(expected, State::Stopped, std::memory_order_seq_cst);
        waitForRtQuiesce();
        layer.swap(audio);
        if (resume && positionSeconds() < durationSeconds())
            state_.store(State::Playing, std::memory_order_seq_cst);
        return true;
    }

    void clearPlaybackLayers() noexcept
    {
        tab_ = {};
        practice_ = {};
        loop_.store({}, std::memory_order_release);
    }

    void resetTimelineStorage() noexcept
    {
        clearPlaybackLayers();
        timelineEdited_ = false;
        wet_ = {};
        editedWet_ = {};
        hasWet_.store(false, std::memory_order_release);
        pendingWet_.store(false, std::memory_order_release);
        drainWet_.store(false, std::memory_order_release);
        drainedFrames_ = 0;
        sourceSamples_ = 0;
        spans_.clear();
        std::vector<float>{}.swap(edited_);
    }

    // Message thread, RT quiesced and not reading edited_. Concatenates spans of the original
    // capture and crossfades each discontinuous join with the audio that originally followed
    // the outgoing span, so joins neither click nor dip. Trimmed edges fade from/to silence.
    void renderSpans(const std::vector<Span>& spans, std::size_t sourceCount,
                     const float* src, float* out) noexcept
    {
        const double rate = takeSampleRate_.load(std::memory_order_acquire);
        const auto fadeLength = static_cast<std::size_t>(std::max(1.0, std::round(rate * kJoinFadeSeconds)));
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

    struct MetronomeToneParams {
        std::size_t length = 0;
        std::size_t attackSamples = 1;
        std::size_t tailSamples = 1;
        double a1 = 0.0;
        double b1 = 0.0;
        double a2 = 0.0;
        double b2 = 0.0;
        double mix1 = 0.82;
        double mix2 = 0.18;
        double gain = 0.28;
    };

    struct MetronomeParams {
        MetronomeToneParams accent;
        MetronomeToneParams regular;
    };

    /// Owned exclusively by the RT audio thread (never read or written on the message thread).
    struct MetronomeVoice {
        std::size_t sampleIndex = 0;
        std::size_t length = 0;
        bool accent = false;
        double osc1Re = 0.0;
        double osc1Im = 0.0;
        double osc2Re = 0.0;
        double osc2Im = 0.0;
        std::size_t lastTimelineEnd = kNoPendingSeek;
        std::uint64_t resetEpoch = 0;

        [[nodiscard]] std::size_t remaining() const noexcept CHORALIM_NONBLOCKING
        {
            return (length > sampleIndex) ? (length - sampleIndex) : 0;
        }

        void reset() noexcept CHORALIM_NONBLOCKING
        {
            sampleIndex = 0;
            length = 0;
            accent = false;
            osc1Re = 0.0;
            osc1Im = 0.0;
            osc2Re = 0.0;
            osc2Im = 0.0;
            lastTimelineEnd = kNoPendingSeek;
        }
    };

    static constexpr std::uint32_t packMetronomeConfig(bool enabled,
                                                       int bpmValue,
                                                       int beatsPerBarValue) noexcept CHORALIM_NONBLOCKING
    {
        const auto clampedBpm = static_cast<std::uint32_t>(
            std::clamp(bpmValue, kMinMetronomeBpm, kMaxMetronomeBpm));
        const auto clampedBeats = static_cast<std::uint32_t>(
            std::clamp(beatsPerBarValue, kMinMetronomeBeatsPerBar, kMaxMetronomeBeatsPerBar));
        return (enabled ? 1u : 0u) | (clampedBpm << 8u) | (clampedBeats << 20u);
    }

    static constexpr bool unpackMetronomeEnabled(std::uint32_t packed) noexcept CHORALIM_NONBLOCKING
    {
        return (packed & 1u) != 0u;
    }

    static constexpr int unpackMetronomeBpm(std::uint32_t packed) noexcept CHORALIM_NONBLOCKING
    {
        return static_cast<int>((packed >> 8u) & 0xFFFu);
    }

    static constexpr int unpackMetronomeBeatsPerBar(std::uint32_t packed) noexcept CHORALIM_NONBLOCKING
    {
        return static_cast<int>((packed >> 20u) & 0xFu);
    }

    static MetronomeToneParams computeToneParams(double sampleRate,
                                                 double freq1Hz,
                                                 double decay1Sec,
                                                 double freq2Hz,
                                                 double decay2Sec,
                                                 double mix1,
                                                 double mix2,
                                                 double gain,
                                                 double durationSec) noexcept
    {
        constexpr double kTwoPi = 6.283185307179586476925286766559;
        const double maxFreq = 0.40 * sampleRate;
        const double f1 = std::min(freq1Hz, maxFreq);
        const double f2 = std::min(freq2Hz, maxFreq);
        const double w1 = kTwoPi * f1 / sampleRate;
        const double w2 = kTwoPi * f2 / sampleRate;
        const double r1 = std::exp(-1.0 / std::max(1.0, decay1Sec * sampleRate));
        const double r2 = std::exp(-1.0 / std::max(1.0, decay2Sec * sampleRate));

        const std::size_t length =
            static_cast<std::size_t>(std::max(8.0, std::round(durationSec * sampleRate)));
        const std::size_t attack = std::clamp(
            static_cast<std::size_t>(std::max(1.0, std::round(0.00025 * sampleRate))),
            std::size_t { 1 },
            length / 4);
        const std::size_t tail = std::clamp(
            static_cast<std::size_t>(std::max(2.0, std::round(0.002 * sampleRate))),
            std::size_t { 2 },
            length / 2);

        MetronomeToneParams p;
        p.length = length;
        p.attackSamples = attack;
        p.tailSamples = tail;
        p.a1 = r1 * std::cos(w1);
        p.b1 = r1 * std::sin(w1);
        p.a2 = r2 * std::cos(w2);
        p.b2 = r2 * std::sin(w2);
        p.mix1 = mix1;
        p.mix2 = mix2;
        p.gain = gain;
        return p;
    }

    static MetronomeParams computeMetronomeParams(double sampleRate) noexcept
    {
        MetronomeParams params;
        // Studio woodblock-inspired damped sine pairs: crisp, musical, non-fatiguing, safe headroom.
        // Beat 1 (accent): ~1560 Hz + fast 3120 Hz overtone, peak ~-12 dBFS, 24 ms.
        params.accent = computeToneParams(sampleRate,
                                          1560.0, 0.0055,
                                          3120.0, 0.0022,
                                          0.82, 0.18,
                                          0.28, 0.024);
        // Beats 2..N: ~1040 Hz (fifth below beat 1) + fast 2080 Hz overtone, peak ~-17 dBFS, 18 ms.
        params.regular = computeToneParams(sampleRate,
                                           1040.0, 0.0042,
                                           2080.0, 0.0018,
                                           0.85, 0.15,
                                           0.16, 0.018);
        return params;
    }

    static std::int64_t roundToInt64(double x) noexcept CHORALIM_NONBLOCKING
    {
        return x >= 0.0 ? static_cast<std::int64_t>(x + 0.5)
                        : -static_cast<std::int64_t>(-x + 0.5);
    }

    static std::int64_t floorToInt64(double x) noexcept CHORALIM_NONBLOCKING
    {
        const auto truncated = static_cast<std::int64_t>(x);
        return (x < static_cast<double>(truncated)) ? (truncated - 1) : truncated;
    }

    static std::int64_t beatSampleIndex(std::int64_t beatIndex,
                                        double offsetSamples,
                                        double samplesPerBeat) noexcept CHORALIM_NONBLOCKING
    {
        return roundToInt64(offsetSamples + static_cast<double>(beatIndex) * samplesPerBeat);
    }

    void startMetronomeClick(bool isAccent) noexcept CHORALIM_NONBLOCKING
    {
        const MetronomeToneParams& p = isAccent ? metronomeParams_.accent : metronomeParams_.regular;
        metronomeVoice_.accent = isAccent;
        metronomeVoice_.sampleIndex = 0;
        metronomeVoice_.length = p.length;
        metronomeVoice_.osc1Re = 0.0;
        metronomeVoice_.osc1Im = -1.0;
        metronomeVoice_.osc2Re = 0.0;
        metronomeVoice_.osc2Im = -1.0;
    }

    void synthesizeMetronomeSegment(float* outLeft,
                                    float* outRight,
                                    bool writeLeft,
                                    bool writeRight,
                                    std::size_t startOffset,
                                    std::size_t count) noexcept CHORALIM_NONBLOCKING
    {
        const MetronomeToneParams& p =
            metronomeVoice_.accent ? metronomeParams_.accent : metronomeParams_.regular;
        if (p.length == 0 || count == 0)
            return;

        double re1 = metronomeVoice_.osc1Re;
        double im1 = metronomeVoice_.osc1Im;
        double re2 = metronomeVoice_.osc2Re;
        double im2 = metronomeVoice_.osc2Im;
        std::size_t idx = metronomeVoice_.sampleIndex;
        const std::size_t len = metronomeVoice_.length;
        const std::size_t tailStart = (len > p.tailSamples) ? (len - p.tailSamples) : 0;
        const double invAttack = 1.0 / static_cast<double>(p.attackSamples);
        const double invTail = 1.0 / static_cast<double>(p.tailSamples);

        for (std::size_t k = 0; k < count; ++k, ++idx) {
            const double nextRe1 = p.a1 * re1 - p.b1 * im1;
            const double nextIm1 = p.b1 * re1 + p.a1 * im1;
            re1 = nextRe1;
            im1 = nextIm1;

            const double nextRe2 = p.a2 * re2 - p.b2 * im2;
            const double nextIm2 = p.b2 * re2 + p.a2 * im2;
            re2 = nextRe2;
            im2 = nextIm2;

            double env = 1.0;
            if (idx < p.attackSamples)
                env = static_cast<double>(idx + 1) * invAttack;
            if (idx >= tailStart) {
                const std::size_t rem = len - 1 - idx;
                const double fade = static_cast<double>(rem) * invTail;
                if (fade < env)
                    env = fade;
            }

            const float sample = static_cast<float>(p.gain * env * (p.mix1 * re1 + p.mix2 * re2));
            const std::size_t outIdx = startOffset + k;
            if (writeLeft && writeRight) {
                outLeft[outIdx] += sample;
                outRight[outIdx] += sample;
            } else if (writeLeft) {
                outLeft[outIdx] += sample;
            } else if (writeRight) {
                outRight[outIdx] += sample;
            }
        }

        metronomeVoice_.osc1Re = re1;
        metronomeVoice_.osc1Im = im1;
        metronomeVoice_.osc2Re = re2;
        metronomeVoice_.osc2Im = im2;
        metronomeVoice_.sampleIndex = idx;
        if (idx >= len)
            metronomeVoice_.length = 0;
    }

    void renderMetronome(float* outLeft,
                         float* outRight,
                         std::size_t startSample,
                         std::size_t numSamples,
                         double sampleRate) noexcept CHORALIM_NONBLOCKING
    {
        if (numSamples == 0)
            return;

        const std::uint64_t epoch = metronomeResetEpoch_.load(std::memory_order_acquire);
        if (epoch != metronomeVoice_.resetEpoch) {
            metronomeVoice_.reset();
            metronomeVoice_.resetEpoch = epoch;
        }

        const std::uint32_t packed = metronomeConfig_.load(std::memory_order_acquire);
        if (!unpackMetronomeEnabled(packed)) {
            metronomeVoice_.reset();
            metronomeVoice_.lastTimelineEnd = startSample + numSamples;
            return;
        }

        const int bpmValue = unpackMetronomeBpm(packed);
        const int beatsPerBarValue = unpackMetronomeBeatsPerBar(packed);
        const double offsetSec = metronomeOffsetSeconds_.load(std::memory_order_acquire);

        if (metronomeVoice_.lastTimelineEnd != startSample)
            metronomeVoice_.reset();

        const double samplesPerBeat = (60.0 * sampleRate) / static_cast<double>(bpmValue);
        if (!(samplesPerBeat >= 1.0)) {
            metronomeVoice_.reset();
            metronomeVoice_.lastTimelineEnd = startSample + numSamples;
            return;
        }

        const double offsetSamples = offsetSec * sampleRate;
        const auto blockStart = static_cast<std::int64_t>(startSample);
        const auto blockEnd = blockStart + static_cast<std::int64_t>(numSamples);

        std::int64_t nextBeatIndex =
            floorToInt64((static_cast<double>(blockStart) - offsetSamples) / samplesPerBeat);
        while (beatSampleIndex(nextBeatIndex, offsetSamples, samplesPerBeat) < blockStart)
            ++nextBeatIndex;
        while (beatSampleIndex(nextBeatIndex - 1, offsetSamples, samplesPerBeat) >= blockStart)
            --nextBeatIndex;
        std::int64_t nextBeatSample = beatSampleIndex(nextBeatIndex, offsetSamples, samplesPerBeat);

        const bool writeLeft = (outLeft != nullptr);
        const bool writeRight = (outRight != nullptr && outRight != outLeft);

        std::size_t i = 0;
        while (i < numSamples) {
            const std::int64_t absSample = blockStart + static_cast<std::int64_t>(i);
            if (absSample == nextBeatSample) {
                const bool isAccent = (nextBeatIndex % static_cast<std::int64_t>(beatsPerBarValue)) == 0;
                startMetronomeClick(isAccent);
                ++nextBeatIndex;
                nextBeatSample = beatSampleIndex(nextBeatIndex, offsetSamples, samplesPerBeat);
            }

            std::size_t segEnd = numSamples;
            if (nextBeatSample > absSample && nextBeatSample < blockEnd)
                segEnd = static_cast<std::size_t>(nextBeatSample - blockStart);

            if (metronomeVoice_.remaining() == 0) {
                i = segEnd;
                continue;
            }

            const std::size_t toSynthesize = std::min(segEnd - i, metronomeVoice_.remaining());
            synthesizeMetronomeSegment(outLeft, outRight, writeLeft, writeRight, i, toSynthesize);
            i += toSynthesize;

            if (i < segEnd && metronomeVoice_.remaining() == 0)
                i = segEnd;
        }

        metronomeVoice_.lastTimelineEnd = startSample + numSamples;
    }

    void processRecordingMetronome(float* outLeft,
                                   float* outRight,
                                   std::size_t numSamples,
                                   double deviceSampleRate,
                                   bool isFinalTail) noexcept CHORALIM_NONBLOCKING
    {
        const double takeRate = takeSampleRate_.load(std::memory_order_acquire);
        if (!isValidSampleRate(deviceSampleRate) || !(takeRate > 0.0)
            || !sampleRatesMatch(deviceSampleRate, takeRate)) {
            metronomeVoice_.reset();
            return;
        }

        const std::size_t written = writtenSamples_.load(std::memory_order_acquire);
        std::size_t recPos = recordMetronomeSample_.load(std::memory_order_relaxed);
        if (written <= recPos) {
            if (isFinalTail)
                metronomeVoice_.reset();
            return;
        }

        const std::size_t avail = written - recPos;
        if (isFinalTail && avail > numSamples) {
            // Capture ran without paired playback callbacks before reaching the cap; stay silent.
            recordMetronomeSample_.store(written, std::memory_order_relaxed);
            metronomeVoice_.reset();
            return;
        }

        if (avail > numSamples)
            recPos = written - numSamples;

        const std::size_t toRender = written - recPos;
        renderMetronome(outLeft, outRight, recPos, toRender, takeRate);
        recordMetronomeSample_.store(written, std::memory_order_relaxed);

        if (isFinalTail)
            metronomeVoice_.reset();
    }

    void stopRecordingFromRt(ErrorCode err, bool hitLimit) noexcept CHORALIM_NONBLOCKING
    {
        if (hitLimit)
            limitReached_.store(true, std::memory_order_release);
        if (err != ErrorCode::None)
            rtError_.store(err, std::memory_order_release);
        recordMetronomeTailPending_.store(hitLimit && err == ErrorCode::None,
                                          std::memory_order_release);
        if (!hitLimit || err != ErrorCode::None)
            metronomeResetEpoch_.fetch_add(1, std::memory_order_release);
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
    std::vector<float> edited_;    // rendered non-destructive timeline
    Stereo wet_, editedWet_;       // same source and rendered lengths as dry
    Stereo tab_, practice_;        // optional, valid only for this rendered timeline
    struct Gains { float original, synth; };
    struct Loop { std::uint32_t first, end; };
    static_assert(std::atomic<Gains>::is_always_lock_free && std::atomic<Loop>::is_always_lock_free);
    std::atomic<Gains> gains_ { Gains{1.0f, 0.0f} };
    std::atomic<Loop> loop_ { Loop{} };
    std::atomic<double> speed_ { 1.0 };
    static constexpr int kSincRadius = 12, kSincResolution = 256;
    std::array<float, kSincRadius * kSincResolution + 1> sinc_ {};
    std::atomic<std::size_t> wetLimit_ { 0 };
    std::atomic<bool> hasWet_ { false }, pendingWet_ { false }, drainWet_ { false };
    std::size_t drainedFrames_ = 0; // RT only while recording
    std::vector<Span> spans_;      // merged source spans currently rendered into edited_
    std::size_t sourceSamples_ = 0;
    bool timelineEdited_ = false;
    std::string messageError_;
    MetronomeParams metronomeParams_ {}; // prepared on the message thread while RT is quiesced

    // Shared control / RT state on its own cache line.
    alignas(core::kCacheLineSize) std::atomic<State> state_ { State::Idle };
    std::atomic<std::uint32_t> rtInFlight_ { 0 };
    std::atomic<float*> activeData_ { nullptr };
    std::atomic<std::size_t> maxSamples_ { 0 };
    std::atomic<double> takeSampleRate_ { 0.0 };
    std::atomic<bool> limitReached_ { false };
    std::atomic<ErrorCode> rtError_ { ErrorCode::None };

    // Lock-free metronome settings (safe to update from any thread at any time).
    std::atomic<std::uint32_t> metronomeConfig_ {
        packMetronomeConfig(false, kDefaultMetronomeBpm, kDefaultMetronomeBeatsPerBar)
    };
    std::atomic<double> metronomeOffsetSeconds_ { 0.0 };
    std::atomic<std::uint64_t> metronomeResetEpoch_ { 0 };
    std::atomic<bool> recordMetronomeTailPending_ { false };

    // Device state (published by message thread / AudioEngine).
    std::atomic<bool> deviceOpen_ { true };
    std::atomic<bool> inputConnected_ { true };
    std::atomic<double> configuredDeviceSampleRate_ { 0.0 };

    // RT-updated cursors on a separate cache line to avoid false sharing with control flags.
    alignas(core::kCacheLineSize) std::atomic<std::size_t> writtenSamples_ { 0 };
    std::atomic<double> playheadSamples_ { 0 }; // fractional source frames, including across pause and parking
    double cursorError_ = 0; // RT only, reset when starting playback while quiesced
    std::atomic<std::size_t> pendingSeekSample_ { kNoPendingSeek };
    std::atomic<std::size_t> recordMetronomeSample_ { 0 };
    MetronomeVoice metronomeVoice_ {}; // RT-thread exclusive
};

#if defined(_MSC_VER)
#  pragma warning(pop)
#endif

} // namespace choralim::app
