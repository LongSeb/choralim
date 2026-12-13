// SPDX-License-Identifier: GPL-3.0-or-later
#include "TakeSession.h"
#include "TakeTransport.h"

#include <choralim/core/transcription.hpp>
#include <choralim/shell/VarHelpers.h>
#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace choralim::app {
namespace {

double numeric(const juce::var& value)
{
    if (value.isDouble() || value.isInt() || value.isInt64()) {
        const double n = static_cast<double>(value);
        if (std::isfinite(n))
            return n;
    }
    throw std::invalid_argument("Expected a finite number.");
}

int integer(const juce::var& value)
{
    const auto n = numeric(value);
    if (n != std::floor(n) || n < 0 || n > std::numeric_limits<int>::max())
        throw std::invalid_argument("Expected a nonnegative integer.");
    return static_cast<int>(n);
}

std::vector<float> resample(std::vector<float> audio, double rate)
{
    if (rate == core::kAnalysisRate)
        return audio;
    float* channel = audio.data();
    juce::AudioBuffer<float> buffer(&channel, 1, static_cast<int>(audio.size()));
    juce::MemoryAudioSource source(buffer, false);
    juce::ResamplingAudioSource converter(&source, false, 1);
    const double ratio = rate / core::kAnalysisRate;
    const int length = static_cast<int>(std::ceil(static_cast<double>(audio.size()) / ratio));
    std::vector<float> output(static_cast<std::size_t>(length));
    float* out = output.data();
    juce::AudioBuffer<float> destination(&out, 1, length);
    constexpr int block = 4096;
    converter.setResamplingRatio(ratio);
    converter.prepareToPlay(block, core::kAnalysisRate);
    for (int i = 0; i < length; i += block)
        converter.getNextAudioBlock({&destination, i, std::min(block, length - i)});
    converter.releaseResources();
    return output;
}
} // namespace

bool TakeSession::playing() const { return transport_.isPlaying(); }

TakeExport TakeSession::snapshotForExport(const juce::String& format) const
{
    if (phase_ == Phase::ready || phase_ == Phase::error) {
        if (format == "pdf" && result_ && std::ranges::any_of(result_->tab.notes(),
                [](const auto& n) { return n.position.has_value(); })) {
            TakeExport snapshot;
            auto& score = snapshot.score.emplace();
            score.notes = result_->tab.notes();
            for (std::uint8_t i = 1; i <= profile_.instrument.stringCount; ++i)
                score.openMidi.push_back(profile_.findString(i)->midiNote);
            return snapshot;
        }
        if (format == "wav" && transport_.durationSeconds() > 0)
            return {transport_.copySamples(), transport_.sampleRate(), {}};
        if (format == "midi" && result_ && std::ranges::any_of(result_->tab.notes(),
                [](const auto& n) { return n.position.has_value(); }))
            return {{}, 0, result_->tab.midi(profile_)};
    }
    throw std::logic_error("No take available for this export.");
}

TakeSession::Result TakeSession::analyze(std::vector<float> audio, double rate,
                                         const core::GuitarProfile& profile, int singleString)
{
    if (audio.empty() || !(rate >= 8000 && rate <= 384000))
        throw std::invalid_argument("No usable audio was recorded.");
    auto samples = resample(std::move(audio), rate);
    auto transcription = core::transcribeGuitar(samples, profile, {}, singleString);
    Result result{core::TabDocument(profile.instrument.stringCount, std::move(transcription.notes)), {}};
    const auto bins = std::min<std::size_t>(1024, samples.size());
    result.waveform.resize(bins);
    for (std::size_t i = 0; i < bins; ++i) {
        float peak = 0;
        const auto end = (i + 1) * samples.size() / bins;
        for (auto j = i * samples.size() / bins; j < end; ++j)
            peak = std::max(peak, std::abs(samples[j]));
        result.waveform[i] = std::min(1.0f, peak);
    }
    return result;
}

void TakeSession::transcribe()
{
    phase_ = Phase::error;
    error_.clear();
    ++revision_;
    try {
        auto samples = transport_.copySamples();
        if (samples.empty())
            throw std::runtime_error("No audio captured. Check the input and record again.");
        pending_ = std::async(std::launch::async, analyze, std::move(samples), transport_.sampleRate(),
                              profile_, singleString_);
        phase_ = Phase::transcribing;
    } catch (const std::exception& e) {
        error_ = juce::String::fromUTF8(e.what());
    }
}

void TakeSession::advance()
{
    // Includes capture stopping at the time limit or on a device change.
    if (recording() && !transport_.isRecording()) {
        transport_.stopRecording();
        transcribe();
    }
    if (phase_ == Phase::transcribing && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            result_ = pending_.get();
            phase_ = Phase::ready;
            error_.clear();
        } catch (const std::exception& e) {
            phase_ = Phase::error;
            error_ = juce::String::fromUTF8(e.what());
        }
        ++revision_;
    }
}

juce::var TakeSession::tick(bool visible)
{
    advance();
    if (!visible)
        return {};
    const bool changed = revision_ != publishedRevision_;
    const bool playing = transport_.isPlaying();
    if (!changed && !playing && !wasPlaying_ && !recording())
        return {};
    wasPlaying_ = playing;
    publishedRevision_ = revision_;
    return state(changed);
}

juce::var TakeSession::command(const juce::var& request, const core::CalibrationSnapshot& calibration,
                               double inputRate, bool outputAvailable)
{
    advance();
    try {
        apply(request, calibration, inputRate, outputAvailable);
        // The command response includes the complete current document.
        publishedRevision_ = revision_;
        wasPlaying_ = transport_.isPlaying();
    } catch (const std::exception& e) {
        auto response = state();
        response.getDynamicObject()->setProperty("error", juce::String::fromUTF8(e.what()));
        return response;
    }
    return state();
}

void TakeSession::apply(const juce::var& request, const core::CalibrationSnapshot& calibration,
                         double inputRate, bool outputAvailable)
{
    const auto action = request.getProperty("action", {}).toString();
    if (action == "get")
        return;
    if (action == "record") {
        if (phase_ != Phase::empty)
            throw std::logic_error("Discard the current take before recording again.");
        if (calibration.active)
            throw std::logic_error("Finish calibration before recording.");
        if (!(inputRate >= 8000 && inputRate <= 384000))
            throw std::logic_error("Select an active audio input before recording.");
        const int selected = integer(request.getProperty("singleString", 0));
        if (selected > calibration.profile.instrument.stringCount)
            throw std::invalid_argument("Select a string in the current tuning.");
        profile_ = calibration.profile;
        if (!transport_.startRecording(inputRate))
            throw std::runtime_error("Could not start recording. Check your audio device.");
        singleString_ = selected;
        phase_ = Phase::recording;
    } else if (action == "stop" && recording()) {
        transport_.stopRecording();
        transcribe();
        return;
    } else if (recording() || phase_ == Phase::transcribing) {
        throw std::logic_error("Finish the current take first.");
    } else if (action == "clear") {
        transport_.clear();
        result_.reset();
        profile_ = {};
        singleString_ = 0;
        error_.clear();
        phase_ = Phase::empty;
    } else if (action == "retry" && phase_ == Phase::error) {
        transcribe();
        return;
    } else if (phase_ == Phase::empty) {
        throw std::logic_error("Record a take first.");
    } else if (action == "play") {
        if (!outputAvailable)
            throw std::logic_error("Select an audio output to play this take.");
        if (calibration.active)
            throw std::logic_error("Finish calibration before playing the take.");
        const auto pos = transport_.positionSeconds();
        if (!transport_.play(pos >= transport_.durationSeconds() ? 0.0 : pos)) {
            const auto problem = transport_.error();
            throw std::runtime_error(problem.empty() ? "Check the playback sample rate." : problem);
        }
    } else if (action == "pause" || action == "stop") {
        transport_.pause();
    } else if (action == "seek") {
        transport_.seek(std::clamp(numeric(request.getProperty("seconds", {})), 0.0, transport_.durationSeconds()));
    } else if (result_) {
        auto& tab = result_->tab;
        if (action == "edit")
            tab.edit(integer(request.getProperty("id", {})), {integer(request.getProperty("stringNumber", {})),
                                                              integer(request.getProperty("fret", {}))});
        else if (action == "delete")
            tab.remove(integer(request.getProperty("id", {})));
        else if (action == "undo")
            tab.undo();
        else if (action == "redo")
            tab.redo();
        else
            throw std::invalid_argument("Unknown take command.");
    } else {
        throw std::logic_error("Retry transcription or discard the take.");
    }
    ++revision_;
}

juce::var TakeSession::notePayload(const core::TabNote& note) const
{
    const auto current = *note.position;
    juce::var row(new juce::DynamicObject());
    auto& obj = *row.getDynamicObject();
    obj.setProperty("id", note.id);
    obj.setProperty("onsetSec", note.onsetSec);
    obj.setProperty("offsetSec", note.offsetSec);
    obj.setProperty("stringNumber", current.stringNumber);
    obj.setProperty("fret", current.fret);
    obj.setProperty("edited", note.edited());
    obj.setProperty("confidence", note.original.confidence);
    juce::Array<juce::var> alternatives;
    const auto append = [&](const core::Fingering& p) {
        if (p.stringNumber == current.stringNumber)
            return;
        juce::var alt(new juce::DynamicObject());
        alt.getDynamicObject()->setProperty("stringNumber", p.stringNumber);
        alt.getDynamicObject()->setProperty("fret", p.fret);
        alt.getDynamicObject()->setProperty("confidence", p.confidence);
        alternatives.add(alt);
    };
    // Suggestions are inferred for the original pitch. A manually entered
    // different pitch should never inherit those suggestions.
    const auto midi = [this](int s, int fret) {
        return profile_.findString(static_cast<std::uint8_t>(s))->midiNote + fret;
    };
    if (midi(current.stringNumber, current.fret) == midi(note.original.stringNumber, note.original.fret)) {
        append(note.original);
        for (const auto& p : note.alternatives)
            append(p);
    }
    obj.setProperty("alternatives", alternatives);
    return row;
}

juce::var TakeSession::state(bool full) const
{
    juce::var value(new juce::DynamicObject());
    auto& obj = *value.getDynamicObject();
    constexpr const char* names[] = {"empty", "recording", "transcribing", "ready", "error"};
    obj.setProperty("phase", names[static_cast<int>(phase_)]);
    obj.setProperty("revision", revision_);
    obj.setProperty("singleString", singleString_);
    obj.setProperty("durationSec", transport_.durationSeconds());
    obj.setProperty("positionSec", transport_.positionSeconds());
    obj.setProperty("playing", transport_.isPlaying());
    obj.setProperty("error", error_.isEmpty() ? shell::toJuceString(transport_.error()) : error_);
    obj.setProperty("canUndo", result_ && result_->tab.canUndo());
    obj.setProperty("canRedo", result_ && result_->tab.canRedo());
    if (!full)
        return value;

    juce::Array<juce::var> strings, notes, waveform;
    for (const auto& s : profile_.strings) {
        juce::var row(new juce::DynamicObject());
        row.getDynamicObject()->setProperty("stringNumber", static_cast<int>(s.stringIndex));
        row.getDynamicObject()->setProperty("midiNote", static_cast<int>(s.midiNote));
        row.getDynamicObject()->setProperty("targetHz", s.targetHz);
        strings.add(row);
    }
    if (result_) {
        for (const auto& note : result_->tab.notes())
            if (note.position)
                notes.add(notePayload(note));
        for (float peak : result_->waveform)
            waveform.add(static_cast<double>(peak));
    }
    obj.setProperty("strings", strings);
    obj.setProperty("notes", notes);
    obj.setProperty("waveform", waveform);
    obj.setProperty("ascii", result_ ? shell::toJuceString(result_->tab.ascii()) : juce::String{});
    return value;
}

} // namespace choralim::app
