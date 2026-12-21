// SPDX-License-Identifier: GPL-3.0-or-later
#include "PluginTake.h"

#include <choralim/core/tab_document.hpp>
#include <choralim/core/transcription.hpp>
#include <choralim/core/transcription_model.hpp>
#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>

namespace {
namespace core = choralim::core;

std::filesystem::path modelFor(const core::GuitarProfile& profile)
{
#ifdef CHORALIM_ENABLE_ONNX
    if (core::supportsStandardModel(profile)) {
        auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
#if JUCE_MAC
        folder = folder.getSiblingFile("Resources");
#endif
        const auto model = folder.getChildFile("standard.onnx");
        if (model.existsAsFile()) {
#if JUCE_WINDOWS
            return model.getFullPathName().toWideCharPointer();
#else
            return model.getFullPathName().toStdString();
#endif
        }
    }
#else
    juce::ignoreUnused(profile);
#endif
    return {};
}

// Resample the completed take in blocks, off the host thread. The converter's
// low-pass filter also handles high-rate sessions before decimation.
std::vector<float> toAnalysisRate(std::vector<float> input, double rate)
{
    if (std::abs(rate - core::kAnalysisRate) < 0.001)
        return input;
    auto* data = input.data();
    juce::AudioBuffer<float> sourceBuffer(&data, 1, static_cast<int>(input.size()));
    juce::MemoryAudioSource source(sourceBuffer, false);
    juce::ResamplingAudioSource converter(&source, false, 1);
    const double ratio = rate / core::kAnalysisRate;
    const auto size = static_cast<int>(std::ceil(static_cast<double>(input.size()) / ratio));
    std::vector<float> converted(static_cast<std::size_t>(size));
    auto* output = converted.data();
    juce::AudioBuffer<float> destination(&output, 1, size);
    constexpr int block = 4096;
    converter.setResamplingRatio(ratio);
    converter.prepareToPlay(block, core::kAnalysisRate);
    for (int i = 0; i < size; i += block)
        converter.getNextAudioBlock({&destination, i, std::min(block, size - i)});
    converter.releaseResources();
    return converted;
}
} // namespace

PluginTake::PluginTake() : Thread("Choralim insert transcription") {}

PluginTake::~PluginTake()
{
    signalThreadShouldExit();
    notify();
    waitForThreadToExit(-1);
}

void PluginTake::prepare(double rate)
{
    std::lock_guard lock(control_);
    finish();
    preparedRate_ = rate;
}

bool PluginTake::arm(int channel, const core::GuitarProfile& profile)
{
    std::lock_guard lock(control_);
    if (phase() != Phase::idle || isThreadRunning() ||
        !(preparedRate_ >= 8000 && preparedRate_ <= 384000))
        return false;
    waitForWriter();
    result_ = {};
    try {
        result_.sampleRate = preparedRate_;
        result_.channel = channel;
        result_.calibrated = profile.isFullyCalibrated();
        result_.tuning = juce::String(profile.instrument.tuningPresetId);
        profile_ = profile;
        audio_.assign(static_cast<std::size_t>(preparedRate_ * maxSeconds), 0.0f);
        expectedPosition_.reset();
        written_.store(0);
        phase_.store(Phase::armed);
        if (startThread(Priority::low))
            return true;
    } catch (...) {
        // Allocation or worker startup failed. Never let an exception enter the DAW.
    }
    phase_.store(Phase::error);
    waitForWriter();
    std::vector<float>().swap(audio_);
    result_.error = "Could not prepare the take. Clear it and try again.";
    return false;
}

void PluginTake::waitForWriter() const
{
    while (writers_.load() != 0)
        std::this_thread::yield();
}

void PluginTake::clear()
{
    std::lock_guard lock(control_);
    phase_.store(Phase::idle);
    waitForWriter();
    written_.store(0);
    std::vector<float>().swap(audio_);
    result_ = {};
    notify();
}

PluginTake::Snapshot PluginTake::snapshot() const
{
    std::lock_guard lock(control_);
    auto state = result_;
    state.phase = phase();
    state.samples = written_.load();
    if (state.phase == Phase::idle) {
        state.sampleRate = preparedRate_ >= 8000 && preparedRate_ <= 384000 ? preparedRate_ : 0;
        state.armable = state.sampleRate > 0 && !isThreadRunning();
    }
    return state;
}

void PluginTake::finish(bool cancelWaiting) noexcept
{
    if (cancelWaiting) {
        auto waiting = Phase::armed;
        phase_.compare_exchange_strong(waiting, Phase::idle);
    }
    auto active = Phase::recording;
    phase_.compare_exchange_strong(active, Phase::transcribing);
}

void PluginTake::append(std::span<const float> samples, int channel,
                        std::optional<std::int64_t> position) noexcept
{
    writers_.fetch_add(1);
    auto state = phase();
    if (state == Phase::armed && phase_.compare_exchange_strong(state, Phase::recording))
        state = Phase::recording;
    if (state == Phase::recording) {
        const auto start = written_.load();
        if (channel != result_.channel ||
            (start != 0 && position != expectedPosition_) ||
            (position && *position > std::numeric_limits<std::int64_t>::max() -
                                         static_cast<std::int64_t>(samples.size()))) {
            finish();
        } else {
            if (position)
                expectedPosition_ = *position + static_cast<std::int64_t>(samples.size());
            const auto count = std::min(samples.size(), audio_.size() - start);
            std::copy_n(samples.data(), count, audio_.data() + start);
            written_.store(start + count);
            if (start + count == audio_.size())
                finish();
        }
    }
    writers_.fetch_sub(1);
}

void PluginTake::run()
{
    // Some hosts suspend processing on Stop without sending a final stopped
    // block or reset(). The watchdog needs no callback-side clock or timer.
    std::size_t last = 0;
    int quietTicks = 0;
    while (!threadShouldExit() && (phase() == Phase::armed || phase() == Phase::recording)) {
        wait(20);
        const auto count = written_.load();
        quietTicks = count > 0 && count == last ? quietTicks + 1 : 0;
        last = count;
        if (quietTicks >= 100)
            finish(false);
    }

    std::unique_lock lock(control_);
    waitForWriter();
    auto audio = std::move(audio_);
    if (threadShouldExit() || phase() != Phase::transcribing)
        return;
    const auto count = written_.load();
    result_.limit = count == audio.size();
    audio.resize(count);
    const auto rate = result_.sampleRate;
    auto profile = std::move(profile_);
    lock.unlock();

    juce::String tab, error;
    int notes = 0;
    try {
        const auto samples = toAnalysisRate(std::move(audio), rate);
        auto transcription = core::transcribeGuitar(samples, profile, modelFor(profile));
        notes = static_cast<int>(transcription.notes.size());
        if (notes > 0) {
            const core::TabDocument document(profile.instrument.stringCount, std::move(transcription.notes));
            tab = juce::String(document.ascii());
        }
    } catch (...) {
        error = "Could not transcribe this take. Check the input and record again.";
    }
    lock.lock();
    // A DAW state restore or explicit clear can invalidate an in-flight job.
    // arm() cannot start a second job before this thread exits.
    if (phase() == Phase::transcribing) {
        result_.tab = std::move(tab);
        result_.notes = notes;
        result_.error = error;
        phase_.store(error.isEmpty() ? Phase::ready : Phase::error);
    }
}
