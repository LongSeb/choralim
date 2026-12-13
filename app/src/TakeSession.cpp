// SPDX-License-Identifier: GPL-3.0-or-later
#include "TakeSession.h"
#include "TakeTransport.h"

#include <choralim/core/transcription.hpp>
#include <choralim/core/transcription_model.hpp>
#include <choralim/shell/VarHelpers.h>
#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <cmath>
#include <limits>
#include <map>
#include <new>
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

TakeProject TakeSession::snapshotForProject() const
{
    if (phase_ != Phase::ready || !result_)
        throw std::logic_error("Finish transcription before saving the project.");
    TakeProject project;
    project.samples = transport_.copySamples();
    project.sampleRate = transport_.sampleRate();
    project.profile = profile_;
    project.singleString = singleString_;
    project.bpm = transport_.bpm();
    project.beatsPerBar = transport_.beatsPerBar();
    for (const auto& note : result_->tab.notes())
        if (note.position)
            project.notes.push_back(note);
    return project;
}

void TakeSession::markProjectSaved(const juce::String& name)
{
    projectDirty_ = false;
    projectName_ = name;
    ++revision_;
}

void TakeSession::openProject(TakeProject project, const juce::String& name)
{
    if (hasTake())
        throw std::logic_error("Close the current take before opening a project.");
    const double rate = project.sampleRate;
    if (!(rate >= 8000 && rate <= 384000) || !core::validateGuitarProfile(project.profile) ||
        project.singleString < 0 || project.singleString > project.profile.instrument.stringCount ||
        project.bpm < 30 || project.bpm > 300 || (project.beatsPerBar != 3 && project.beatsPerBar != 4))
        throw std::invalid_argument("Invalid project tuning or timing.");
    const auto capacity = static_cast<std::size_t>(std::round(rate * transport_.maxDurationSeconds()));
    if (project.samples.empty() || project.samples.size() > capacity)
        throw std::invalid_argument("Project audio is empty or exceeds the take limit.");

    // Validate the entire score before installing any samples. The rendered
    // take becomes a new editable source, with no dependency on local profiles.
    auto tab = core::TabDocument::restore(project.profile.instrument.stringCount, std::move(project.notes),
                                           rate, project.samples.size(), capacity);
    if (!transport_.loadTake(std::move(project.samples), rate))
        throw std::runtime_error("Could not load the project's audio.");
    try {
        result_.emplace(Result{std::move(tab), transport_.peakEnvelope(kWaveformBins), "project"});
        profile_ = std::move(project.profile);
    } catch (...) {
        transport_.clear();
        result_.reset();
        throw;
    }
    singleString_ = project.singleString;
    transport_.setMetronome(false, project.bpm, project.beatsPerBar);
    phase_ = Phase::ready;
    error_.clear();
    markProjectSaved(name);
}

TakeExport TakeSession::snapshotForExport(const juce::String& format) const
{
    if (phase_ == Phase::ready || phase_ == Phase::error) {
        if (format == "pdf" && result_ && std::ranges::any_of(result_->tab.notes(),
                [](const auto& n) { return n.position.has_value(); })) {
            TakeExport snapshot;
            auto& score = snapshot.score.emplace();
            score.bpm = transport_.bpm();
            score.beatsPerBar = transport_.beatsPerBar();
            score.notes = result_->tab.notes();
            for (std::uint8_t i = 1; i <= profile_.instrument.stringCount; ++i)
                score.openMidi.push_back(profile_.findString(i)->midiNote);
            return snapshot;
        }
        if (format == "wav" && transport_.durationSeconds() > 0)
            return {transport_.copySamples(), transport_.sampleRate(), {}};
        if (format == "midi" && result_ && std::ranges::any_of(result_->tab.notes(),
                [](const auto& n) { return n.position.has_value(); }))
            return {{}, 0, result_->tab.midi(profile_, transport_.bpm(), transport_.beatsPerBar())};
    }
    throw std::logic_error("No take available for this export.");
}

TakeSession::Result TakeSession::analyze(std::vector<float> audio, double rate,
                                         const core::GuitarProfile& profile, int singleString,
                                         std::size_t capacity)
{
    if (audio.empty() || !(rate >= 8000 && rate <= 384000))
        throw std::invalid_argument("No usable audio was recorded.");
    const auto sourceSamples = audio.size();
    auto samples = resample(std::move(audio), rate);
    std::filesystem::path model;
#ifdef CHORALIM_ENABLE_ONNX
    if (singleString == 0 && core::supportsStandardModel(profile)) {
        auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
#if JUCE_MAC
        folder = folder.getSiblingFile("Resources");
#endif
        const auto file = folder.getChildFile("standard.onnx");
        if (file.existsAsFile()) {
#if JUCE_WINDOWS
            model = file.getFullPathName().toWideCharPointer();
#else
            model = file.getFullPathName().toStdString();
#endif
        }
    }
#endif
    auto transcription = core::transcribeGuitar(samples, profile, model, singleString);
    // The timeline is measured in samples of the captured take, not of the analysis rate,
    // so clip edits map one to one onto the audio the transport plays and exports.
    return {core::TabDocument(profile.instrument.stringCount, std::move(transcription.notes), rate,
                              sourceSamples, std::max(capacity, sourceSamples)),
            {}, shell::toJuceString(transcription.provider)};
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
                              profile_, singleString_, transport_.capacitySamples());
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
            result_->waveform = transport_.peakEnvelope(kWaveformBins);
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
        const int inserted = apply(request, calibration, inputRate, outputAvailable);
        // The command response includes the complete current document.
        publishedRevision_ = revision_;
        wasPlaying_ = transport_.isPlaying();
        auto response = state();
        if (inserted > 0)
            response.getDynamicObject()->setProperty("insertedId", inserted);
        return response;
    } catch (const std::exception& e) {
        auto response = state();
        response.getDynamicObject()->setProperty("error", juce::String::fromUTF8(e.what()));
        return response;
    }
}

// The command response identifies a new note without tying selection to array order.
int TakeSession::apply(const juce::var& request, const core::CalibrationSnapshot& calibration,
                         double inputRate, bool outputAvailable)
{
    const auto action = request.getProperty("action", {}).toString();
    if (action == "get")
        return 0;
    int inserted = 0;
    if (action == "rhythm") {
        const int tempo = integer(request.getProperty("bpm", {}));
        const int beats = integer(request.getProperty("beatsPerBar", {}));
        const auto enabled = request.getProperty("enabled", {});
        if (tempo < 30 || tempo > 300 || (beats != 3 && beats != 4) || !enabled.isBool())
            throw std::invalid_argument("Use 30 to 300 BPM and a 3/4 or 4/4 meter.");
        if (static_cast<bool>(enabled) && !transport_.metronomeEnabled() && !outputAvailable)
            throw std::logic_error("Select an audio output to hear the metronome.");
        if (hasTake() && (tempo != transport_.bpm() || beats != transport_.beatsPerBar()))
            projectDirty_ = true;
        transport_.setMetronome(static_cast<bool>(enabled), tempo, beats);
    } else if (action == "record") {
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
        projectDirty_ = true;
        singleString_ = selected;
        phase_ = Phase::recording;
    } else if (action == "stop" && recording()) {
        transport_.stopRecording();
        transcribe();
        return 0;
    } else if (recording() || phase_ == Phase::transcribing) {
        throw std::logic_error("Finish the current take first.");
    } else if (action == "clear") {
        transport_.clear();
        result_.reset();
        projectDirty_ = false;
        projectName_.clear();
        profile_ = {};
        singleString_ = 0;
        error_.clear();
        phase_ = Phase::empty;
    } else if (action == "retry" && phase_ == Phase::error) {
        transcribe();
        return 0;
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
        const auto seconds = [&](const char* name) { return numeric(request.getProperty(name, {})); };
        static constexpr const char* timelineActions[] = {"split", "cut", "copy", "trim", "deleteRange",
                                                          "paste", "move"};
        if (std::any_of(std::begin(timelineActions), std::end(timelineActions),
                        [&](const char* name) { return action == name; })) {
            // The UI locks clip tools during playback; enforce it so an edit never lands
            // at a stale playhead or splices audio the listener is hearing.
            if (transport_.isPlaying())
                throw std::logic_error("Pause playback before editing the take.");
            const auto playhead = transport_.positionSample();
            core::TimelineEditResult edit;
            if (action == "split")
                edit = tab.split(seconds("seconds"), playhead);
            else if (action == "copy")
                tab.copy(seconds("startSec"), seconds("endSec"));
            else if (action == "cut")
                edit = tab.cut(seconds("startSec"), seconds("endSec"), playhead);
            else if (action == "trim")
                edit = tab.trim(seconds("startSec"), seconds("endSec"), playhead);
            else if (action == "deleteRange")
                edit = tab.deleteRange(seconds("startSec"), seconds("endSec"), playhead);
            else if (action == "paste")
                edit = tab.paste(seconds("seconds"), playhead);
            else
                edit = tab.move(seconds("startSec"), seconds("endSec"), seconds("seconds"), playhead);
            syncTimeline(edit, Rollback::abandon);
        } else if (action == "insert") {
            inserted = tab.insert(seconds("onsetSec"), seconds("offsetSec"),
                                  {integer(request.getProperty("stringNumber", {})),
                                   integer(request.getProperty("fret", {}))});
        } else if (action == "technique") {
            const auto value = request.getProperty("technique", {});
            if (!value.isString())
                throw std::invalid_argument("Select a guitar technique.");
            tab.setTechnique(integer(request.getProperty("id", {})), value.toString().toStdString());
        } else if (action == "edit") {
            tab.edit(integer(request.getProperty("id", {})), {integer(request.getProperty("stringNumber", {})),
                                                              integer(request.getProperty("fret", {}))});
        } else if (action == "delete") {
            tab.remove(integer(request.getProperty("id", {})));
        } else if (action == "undo") {
            syncTimeline(tab.undo(), Rollback::redo);
        } else if (action == "redo") {
            syncTimeline(tab.redo(), Rollback::undo);
        } else {
            throw std::invalid_argument("Unknown take command.");
        }
        if (action != "copy")
            projectDirty_ = true;
    } else {
        throw std::logic_error("Retry transcription or discard the take.");
    }
    ++revision_;
    return inserted;
}

void TakeSession::syncTimeline(const core::TimelineEditResult& edit, Rollback rollback)
{
    if (!edit.timelineChanged)
        return;
    auto& tab = result_->tab;
    bool applied = false;
    try {
        applied = transport_.setTimeline(tab.clips(), edit.playheadSample);
    } catch (const std::bad_alloc&) {
        // Thrown before the transport changes anything; roll the document back below.
    }
    if (!applied) {
        // Keep the document, audio and exports describing the same timeline.
        if (rollback == Rollback::abandon) {
            tab.undo();
            tab.discardRedo();
        } else if (rollback == Rollback::redo) {
            tab.redo();
        } else {
            tab.undo();
        }
        const auto problem = transport_.error();
        throw std::runtime_error(problem.empty() ? "Could not apply this edit to the take audio." : problem);
    }
    result_->waveform = transport_.peakEnvelope(kWaveformBins);
}

juce::var TakeSession::notePayload(const core::TabNote& note, unsigned occupied) const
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
    obj.setProperty("technique", shell::toJuceString(note.technique));
    obj.setProperty("inserted", note.inserted);
    obj.setProperty("chord", note.chord);
    juce::Array<juce::var> alternatives;
    const auto open = [this](int number) {
        return profile_.findString(static_cast<std::uint8_t>(number))->midiNote;
    };
    const auto pitch = open(current.stringNumber) + current.fret;
    const auto append = [&](int number, std::optional<double> confidence) {
        const auto bit = 1u << number;
        if (occupied & bit)
            return;
        const int fret = pitch - open(number);
        if (fret < 0 || fret > 24)
            return;
        occupied |= bit;
        juce::var alt(new juce::DynamicObject());
        alt.getDynamicObject()->setProperty("stringNumber", number);
        alt.getDynamicObject()->setProperty("fret", fret);
        if (confidence)
            alt.getDynamicObject()->setProperty("confidence", *confidence);
        alternatives.add(alt);
    };
    // Inference ranks only the original pitch. Derive every other voicing
    // from the frozen take tuning, including newly inserted or repitched notes.
    if (!note.inserted && pitch == open(note.original.stringNumber) + note.original.fret) {
        append(note.original.stringNumber, note.original.confidence);
        for (const auto& p : note.alternatives)
            if (open(p.stringNumber) + p.fret == pitch)
                append(p.stringNumber, p.confidence);
    }
    for (const auto& string : profile_.strings)
        append(string.stringIndex, std::nullopt);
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
    obj.setProperty("projectDirty", projectDirty_);
    obj.setProperty("projectName", projectName_);
    obj.setProperty("bpm", transport_.bpm());
    obj.setProperty("beatsPerBar", transport_.beatsPerBar());
    obj.setProperty("metronome", transport_.metronomeEnabled());
    if (result_)
        obj.setProperty("provider", result_->provider);
    obj.setProperty("durationSec", transport_.durationSeconds());
    obj.setProperty("positionSec", transport_.positionSeconds());
    obj.setProperty("playing", transport_.isPlaying());
    obj.setProperty("error", error_.isEmpty() ? shell::toJuceString(transport_.error()) : error_);
    obj.setProperty("canUndo", result_ && result_->tab.canUndo());
    obj.setProperty("canRedo", result_ && result_->tab.canRedo());
    obj.setProperty("clipboardSeconds", result_ ? result_->tab.clipboardSeconds() : 0.0);
    if (!full)
        return value;

    juce::Array<juce::var> splits;
    if (result_)
        for (double second : result_->tab.splits())
            splits.add(second);
    obj.setProperty("splits", splits);

    juce::Array<juce::var> strings, notes, waveform;
    for (const auto& s : profile_.strings) {
        juce::var row(new juce::DynamicObject());
        row.getDynamicObject()->setProperty("stringNumber", static_cast<int>(s.stringIndex));
        row.getDynamicObject()->setProperty("midiNote", static_cast<int>(s.midiNote));
        row.getDynamicObject()->setProperty("targetHz", s.targetHz);
        strings.add(row);
    }
    if (result_) {
        std::map<int, unsigned> occupied;
        for (const auto& note : result_->tab.notes())
            if (note.position)
                occupied[note.chord] |= 1u << note.position->stringNumber;
        for (const auto& note : result_->tab.notes())
            if (note.position)
                notes.add(notePayload(note, occupied.at(note.chord)));
        for (float peak : result_->waveform)
            waveform.add(static_cast<double>(peak));
    }
    obj.setProperty("strings", strings);
    obj.setProperty("notes", notes);
    obj.setProperty("waveform", waveform);
    obj.setProperty("ascii", result_ ? shell::toJuceString(result_->tab.ascii(transport_.bpm(), transport_.beatsPerBar())) : juce::String{});
    return value;
}

} // namespace choralim::app
