// SPDX-License-Identifier: GPL-3.0-or-later
#include "TakeSession.h"
#include "BendData.h"
#include "TakeTransport.h"

#include <choralim/core/transcription.hpp>
#include <choralim/core/guitar_isolation.hpp>
#include <choralim/core/transcription_model.hpp>
#include <choralim/core/technique_detection.hpp>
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

constexpr std::size_t maxSetSamples = TakeSet::kMaxTotalAudioBytes / sizeof(float);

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

std::vector<float> TakeSession::waveformPeaks(const TakeTransport& transport)
{
    // Preserve transients at editing zoom without sending raw audio to the WebView.
    const auto bins = std::clamp(std::ceil(transport.durationSeconds() * 40), 1024.0, 12000.0);
    return transport.peakEnvelope(static_cast<std::size_t>(bins));
}

bool TakeSession::hasUnsavedTakes() const noexcept
{
    return projectDirty_ || std::ranges::any_of(alternates_, [](const auto& entry) { return entry.second.dirty; });
}

bool TakeSession::canOpenProject() const noexcept
{
    return phase_ == Phase::empty || (phase_ == Phase::ready && canAddTake());
}

bool TakeSession::canAddTake() const noexcept
{
    // Leave room for the next capture and analysis, especially at 192/384 kHz.
    if (alternates_.size() + (hasTake() ? 1u : 0u) >= kMaxTakes)
        return false;
    std::size_t bytes = 0;
    for (const auto& [id, other] : alternates_) {
        (void) id;
        bytes += other.audio.bytes();
    }
    if (result_)
        bytes += (transport_.sourceSampleCount() + transport_.sampleCount()) * sizeof(float)
                 * (transport_.hasWetPlayback() ? 3u : 1u);
    return bytes <= TakeSet::kMaxTotalAudioBytes;
}

void TakeSession::selectTake(int id)
{
    if (id == takeId_)
        return;
    if (phase_ != Phase::empty && phase_ != Phase::ready)
        throw std::logic_error("Finish or close this take before switching.");
    if (id == 0) {
        if (!canAddTake())
            throw std::logic_error("Save and close a take before starting another.");
        // Allocate before detaching anything. A fresh slot inherits the tempo.
        auto& blank = alternates_.try_emplace(0).first->second;
        blank.bpm = transport_.bpm();
        blank.beats = transport_.beatsPerBar();
    }
    const auto it = alternates_.find(id);
    if (it == alternates_.end())
        throw std::invalid_argument("That take is no longer open.");
    auto& other = it->second;
    if (!transport_.exchangeStoppedTake(other.audio))
        throw std::logic_error("Stop recording before switching takes.");
    const int bpm = transport_.bpm(), beats = transport_.beatsPerBar();
    transport_.setMetronome(transport_.metronomeEnabled(), other.bpm, other.beats);
    other.bpm = bpm;
    other.beats = beats;
    std::swap(other.profile, profile_);
    std::swap(other.video, video_);
    std::swap(other.result, result_);
    std::swap(other.singleString, singleString_);
    std::swap(other.part, part_);
    std::swap(other.dirty, projectDirty_);
    std::swap(other.projectName, projectName_);
    // Reuse the incoming map node. No allocation or analysis on the way back.
    auto slot = alternates_.extract(it);
    if (takeId_ != 0) {
        slot.key() = takeId_;
        alternates_.insert(std::move(slot));
    }
    practice_.reset();
    takeId_ = id;
    phase_ = id == 0 ? Phase::empty : Phase::ready;
    error_.clear();
}

static TakeProject makeProject(std::vector<float> audio, TakeTransport::Stereo wet, double rate,
                               const core::GuitarProfile& profile,
                               int singleString, int bpm, int beats, const core::TabDocument& tab,
                               const TakeProject::Sections& sections)
{
    TakeProject project;
    project.samples = std::move(audio);
    project.wet = std::move(wet);
    project.sampleRate = rate;
    project.profile = profile;
    project.sections = sections;
    project.singleString = singleString;
    project.bpm = bpm;
    project.beatsPerBar = beats;
    for (const auto& note : tab.notes())
        if (note.position)
            project.notes.push_back(note);
    return project;
}

TakeProject TakeSession::snapshotForProject() const
{
    if (phase_ != Phase::ready || !result_)
        throw std::logic_error("Finish transcription before saving the project.");
    return makeProject(transport_.copySamples(), transport_.copyWetSamples(), transport_.sampleRate(),
                       profile_, singleString_,
                       transport_.bpm(), transport_.beatsPerBar(), result_->tab, result_->sections);
}

std::size_t TakeSession::renderedSampleCount() const noexcept
{
    auto count = transport_.sampleCount() * (transport_.hasWetPlayback() ? 3u : 1u);
    for (const auto& item : alternates_)
        count += item.second.audio.renderedSamples().size() + 2 * item.second.audio.renderedWet()[0].size();
    return count;
}

bool TakeSession::canSaveAll() const noexcept
{
    return phase_ == Phase::ready && !alternates_.empty() && renderedSampleCount() <= maxSetSamples;
}

TakeSet TakeSession::snapshotForSet() const
{
    if (!canSaveAll())
        throw std::logic_error("Save all takes requires two or more ready takes with at most 512 MiB of audio.");

    // Walk the take picker in ID order without parking the active transport.
    TakeSet set;
    set.takes.reserve(alternates_.size() + 1);
    const auto active = alternates_.lower_bound(takeId_);
    set.activeIndex = static_cast<std::size_t>(std::distance(alternates_.begin(), active));
    for (auto it = alternates_.begin(); ; ++it) {
        if (it == active)
            set.takes.push_back({snapshotForProject(), projectName_, transport_.positionSeconds()});
        if (it == alternates_.end())
            break;
        const auto& take = it->second;
        const auto& result = take.result.value();
        set.takes.push_back({makeProject(take.audio.renderedSamples(), take.audio.renderedWet(),
                                        take.audio.sampleRate(), take.profile,
                                        take.singleString, take.bpm, take.beats, result.tab, result.sections),
                             take.projectName, take.audio.positionSeconds()});
    }
    return set;
}

void TakeSession::markSetSaved()
{
    for (auto& item : alternates_)
        item.second.dirty = false;
    projectDirty_ = false;
    ++revision_;
}

void TakeSession::markProjectSaved(const juce::String& name)
{
    projectDirty_ = false;
    projectName_ = name;
    ++revision_;
}

TakeSession::Alternate TakeSession::prepareTake(TakeSet::Entry entry) const
{
    auto& project = entry.project;
    const double rate = project.sampleRate;
    if (!(rate >= 8000 && rate <= 384000) || !core::validateGuitarProfile(project.profile) ||
        project.singleString < 0 || project.singleString > project.profile.instrument.stringCount ||
        project.bpm < 30 || project.bpm > 300 || (project.beatsPerBar != 3 && project.beatsPerBar != 4))
        throw std::invalid_argument("Invalid project tuning or timing.");
    const auto capacity = static_cast<std::size_t>(std::round(rate * transport_.maxDurationSeconds()));
    if (project.samples.empty() || project.samples.size() > capacity)
        throw std::invalid_argument("Project audio is empty or exceeds the take limit.");
    if (!std::isfinite(entry.positionSeconds) || entry.positionSeconds < 0.0 ||
        entry.positionSeconds > static_cast<double>(project.samples.size()) / rate)
        throw std::invalid_argument("Playhead is outside the take.");

    // Prepare a complete, stopped take before touching the live transport.
    // A failed read or allocation must never displace the user's recording.
    auto tab = core::TabDocument::restore(project.profile.instrument.stringCount, std::move(project.notes),
                                           rate, project.samples.size(), capacity);
    TakeTransport staged(transport_.maxDurationSeconds());
    if (!staged.loadTake(std::move(project.samples), rate, std::move(project.wet)))
        throw std::runtime_error("Could not load the project's audio.");
    staged.seek(entry.positionSeconds);
    Alternate incoming;
    incoming.result.emplace(Result{std::move(tab), waveformPeaks(staged), "project", std::move(project.sections)});
    incoming.profile = std::move(project.profile);
    incoming.singleString = project.singleString;
    incoming.projectName = std::move(entry.name);
    incoming.bpm = project.bpm;
    incoming.beats = project.beatsPerBar;
    staged.exchangeStoppedTake(incoming.audio);
    return incoming;
}

void TakeSession::openProject(TakeProject project, const juce::String& name)
{
    TakeSet set;
    set.takes.push_back({std::move(project), name, 0.0});
    openSet(std::move(set));
}

void TakeSession::openSet(TakeSet set)
{
    if (set.activeIndex >= set.takes.size())
        throw std::invalid_argument("The saved active take is missing.");
    if (!canOpenProject() || set.takes.size() > kMaxTakes - alternates_.size() - (hasTake() ? 1u : 0u))
        throw std::logic_error("Save and close enough takes to stay within the six-take limit.");

    // Allocate and validate every document first. A bad last entry must leave
    // playback, edits, the picker and its next ID completely undisturbed.
    std::map<int, Alternate> incoming;
    auto samples = renderedSampleCount();
    int id = nextTakeId_;
    for (auto& entry : set.takes) {
        if (samples > maxSetSamples || entry.project.audioSampleCount() > maxSetSamples - samples)
            throw std::logic_error("Save and close a take to stay within 512 MiB of open audio.");
        samples += entry.project.audioSampleCount();
        incoming.emplace(id++, prepareTake(std::move(entry)));
    }
    const auto selected = nextTakeId_ + static_cast<int>(set.activeIndex);
    alternates_.merge(incoming);
    selectTake(selected);
    nextTakeId_ = id;
    transport_.setMetronome(false, transport_.bpm(), transport_.beatsPerBar());
    ++revision_;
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

void TakeSession::attachCamera(VideoPtr video)
{
    if (!recording() || video_)
        throw std::logic_error("Start a new recording to attach a camera.");
    video_ = std::move(video);
}

static void validatePart(const juce::String& part, int singleString)
{
    if (part.isEmpty()) return;
    if (singleString || (part != "lead" && part != "guitar"))
        throw std::invalid_argument("Choose a guitar part or a single string.");
#ifndef CHORALIM_ENABLE_ONNX
    throw std::invalid_argument("This build does not include guitar separation.");
#endif
}

void TakeSession::importAudio(std::vector<float> audio, double rate, const core::CalibrationSnapshot& calibration,
                              int singleString, const juce::String& name, VideoPtr video,
                              juce::String part, std::vector<float> side)
{
    validatePart(part, singleString);
    if (!side.empty() && side.size() != audio.size())
        throw std::invalid_argument("Stereo channels have different lengths.");
    if (hasTake() || calibration.active || !canAddTake())
        throw std::logic_error("Finish calibration and choose a new take to import media.");
    auto profile = calibration.profile;
    if (!core::validateGuitarProfile(profile) || singleString < 0 || singleString > profile.instrument.stringCount)
        throw std::invalid_argument("Select a valid tuning and string for this performance.");
    const auto parked = renderedSampleCount();
    if (parked > maxSetSamples || audio.size() > maxSetSamples - parked)
        throw std::logic_error("Close another take to stay within 512 MiB of open audio.");
    if (!transport_.loadTake(std::move(audio), rate))
        throw std::invalid_argument("Choose a file with up to five minutes of playable audio.");
    profile_ = std::move(profile);
    takeId_ = nextTakeId_++;
    singleString_ = singleString;
    part_ = std::move(part);
    projectName_ = name;
    projectDirty_ = true;
    video_ = std::move(video);
    transcribe(std::move(side));
}

TakeSession::Result TakeSession::analyze(std::vector<float> audio, double rate,
                                         const core::GuitarProfile& profile, int singleString,
                                         std::size_t capacity, VideoPtr video, juce::String part,
                                         std::vector<float> side)
{
    if (audio.empty() || !(rate >= 8000 && rate <= 384000))
        throw std::invalid_argument("No usable audio was recorded.");
    const auto sourceSamples = audio.size();
    auto samples = resample(std::move(audio), rate);
    std::filesystem::path model;
#ifdef CHORALIM_ENABLE_ONNX
    if (singleString == 0) {
        auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
#if JUCE_MAC
        folder = folder.getSiblingFile("Resources");
#endif
        const auto file = folder.getChildFile("standard.onnx");
        if (part.isNotEmpty()) {
            const auto weights = folder.getChildFile("guitar.onnx").getFullPathName();
#if JUCE_WINDOWS
            const std::filesystem::path path(weights.toWideCharPointer());
#else
            const std::filesystem::path path(weights.toStdString());
#endif
            if (side.empty()) {
                samples = core::isolateGuitar(samples, path);
            } else {
                auto right = resample(std::move(side), rate);
                if (right.size() != samples.size())
                    throw std::runtime_error("Stereo resampling failed.");
                for (std::size_t i = 0; i < samples.size(); ++i) {
                    const auto difference = right[i];
                    right[i] = samples[i] - difference;
                    samples[i] += difference;
                }
                samples = core::isolateGuitar(samples, right, path);
            }
        }
        if (part != "lead" && core::supportsStandardModel(profile) && file.existsAsFile()) {
#if JUCE_WINDOWS
            model = file.getFullPathName().toWideCharPointer();
#else
            model = file.getFullPathName().toStdString();
#endif
        }
    }
#endif
    if (video) video->prepareReview(samples);
    const auto hints = video ? video->analyzeHand() : std::vector<core::FretHint>{};
    auto transcription = core::transcribeGuitar(samples, profile, model, singleString, hints, part == "lead");
    auto marks = core::detectTechniques(samples, transcription.notes);
    // The timeline is measured in samples of the captured take, not of the analysis rate,
    // so clip edits map one to one onto the audio the transport plays and exports.
    return {core::TabDocument(profile.instrument.stringCount, std::move(transcription.notes), rate,
                              sourceSamples, std::max(capacity, sourceSamples), std::move(marks)),
            {}, shell::toJuceString(transcription.provider), {}};
}

void TakeSession::transcribe(std::vector<float> side)
{
    phase_ = Phase::error;
    error_.clear();
    ++revision_;
    try {
        auto samples = transport_.copySamples();
        if (samples.empty())
            throw std::runtime_error("No audio captured. Check the input and record again.");
        pending_ = std::async(std::launch::async, analyze, std::move(samples), transport_.sampleRate(),
                              profile_, singleString_, transport_.capacitySamples(), video_, part_, std::move(side));
        phase_ = Phase::transcribing;
    } catch (const std::exception& e) {
        error_ = juce::String::fromUTF8(e.what());
    }
}

void TakeSession::selectTabPlugin(bool instrument, const juce::File& file)
{
    if (!ready()) throw std::logic_error("Choose a ready take first.");
    practice_.selectPlugin(instrument, file);
    ++revision_;
}

void TakeSession::advance()
{
    if (practice_.advance()) ++revision_;
    // Includes capture stopping at the time limit or on a device change.
    if (recording() && !transport_.isRecording()) {
        transport_.stopRecording();
        transcribe();
    }
    if (phase_ == Phase::transcribing && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            result_ = pending_.get();
            result_->waveform = waveformPeaks(transport_);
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
        if (request.hasProperty("expectedTakeId") && integer(request["expectedTakeId"]) != takeId_)
            throw std::logic_error("The active take changed. Select it again to edit.");
        const auto action = request.getProperty("action", {}).toString();
        // A long song can have thousands of notes. Transport-only changes must
        // not serialize that whole score on every click or play/pause.
        const bool playheadOnly = revision_ == publishedRevision_ && phase_ == Phase::ready &&
            (action == "seek" || action == "play" || action == "pause" || action == "playback" ||
             (action == "get" && practice_.rendering()));
        const int inserted = apply(request, calibration, inputRate, outputAvailable);
        publishedRevision_ = revision_;
        wasPlaying_ = transport_.isPlaying();
        auto response = state(!playheadOnly);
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
            throw std::logic_error("Choose New take before recording again.");
        if (calibration.active)
            throw std::logic_error("Finish calibration before recording.");
        if (!(inputRate >= 8000 && inputRate <= 384000))
            throw std::logic_error("Select an active audio input before recording.");
        const int selected = integer(request.getProperty("singleString", 0));
        const auto part = request.getProperty("part", {}).toString();
        validatePart(part, selected);
        if (selected > calibration.profile.instrument.stringCount)
            throw std::invalid_argument("Select a string in the current tuning.");
        profile_ = calibration.profile;
        if (!transport_.startRecording(inputRate))
            throw std::runtime_error("Could not start recording. Check your audio device.");
        livePeaks_.clear();
        projectDirty_ = true;
        takeId_ = nextTakeId_++;
        singleString_ = selected;
        part_ = part;
        phase_ = Phase::recording;
    } else if (action == "stop" && recording()) {
        transport_.stopRecording(true);
        transcribe();
        return 0;
    } else if (recording() || phase_ == Phase::transcribing) {
        throw std::logic_error("Finish the current take first.");
    } else if (action == "selectTake") {
        selectTake(integer(request.getProperty("takeId", {})));
    } else if (action == "clear") {
        takeId_ = 0;
        transport_.clear();
        practice_.reset();
        video_.reset();
        result_.reset();
        projectDirty_ = false;
        projectName_.clear();
        profile_ = {};
        singleString_ = 0;
        part_.clear();
        error_.clear();
        phase_ = Phase::empty;
    } else if (action == "retry" && phase_ == Phase::error) {
        transcribe();
        return 0;
    } else if (phase_ == Phase::empty) {
        throw std::logic_error("Record a take first.");
    } else if (action == "playback" && ready()) {
        practice_.configure(request);
    } else if (action == "play") {
        if (!outputAvailable)
            throw std::logic_error("Select an audio output to play this take.");
        if (calibration.active)
            throw std::logic_error("Finish calibration before playing the take.");
        practice_.play(result_ ? &result_->tab : nullptr, profile_);
    } else if (action == "pause" || action == "stop") {
        practice_.pause();
    } else if (action == "seek") {
        transport_.seek(std::clamp(numeric(request.getProperty("seconds", {})), 0.0, transport_.durationSeconds()));
    } else if (action == "section" && result_) {
        const auto bar = integer(request.getProperty("bar", {}));
        const auto name = request.getProperty("name", {});
        auto& sections = result_->sections;
        if (!name.isString() || bar < 1)
            throw std::invalid_argument("Choose a bar and section name.");
        const auto title = name.toString().trim();
        if (name.toString().isEmpty()) {
            if (!sections.erase(bar))
                return 0;
        } else {
            TakeProject::validateSection(bar, title);
            if ((bar - 1) * 60.0 * transport_.beatsPerBar() >= transport_.durationSeconds() * transport_.bpm())
                throw std::invalid_argument("Choose a bar inside this take.");
            const auto existing = sections.find(bar);
            if (existing != sections.end() && existing->second == title)
                return 0;
            if (existing == sections.end() && sections.size() >= TakeProject::kMaxSections)
                throw std::invalid_argument("Remove a section before adding another.");
            sections[bar] = title;
        }
        projectDirty_ = true;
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
            if (!tab.setTechnique(integer(request.getProperty("id", {})), value.toString().toStdString()))
                return 0;
        } else if (action == "duration") {
            if (!tab.setDuration(integer(request.getProperty("id", {})), seconds("durationSec")))
                return 0;
        } else if (action == "edit") {
            tab.edit(integer(request.getProperty("id", {})), {integer(request.getProperty("stringNumber", {})),
                                                              integer(request.getProperty("fret", {}))});
        } else if (action == "delete") {
            tab.remove(integer(request.getProperty("id", {})));
        } else if (action == "undo") {
            if (!tab.canUndo())
                return 0;
            syncTimeline(tab.undo(), Rollback::redo);
        } else if (action == "redo") {
            if (!tab.canRedo())
                return 0;
            syncTimeline(tab.redo(), Rollback::undo);
        } else {
            throw std::invalid_argument("Unknown take command.");
        }
        if (action != "copy") {
            practice_.invalidate(false);
            projectDirty_ = true;
        }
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
    practice_.invalidate(true);
    result_->waveform = waveformPeaks(transport_);
}

juce::var TakeSession::notePayload(const core::TabNote& note, unsigned occupied) const
{
    const auto current = *note.position;
    const bool deadNote = note.technique == "x";
    juce::var row(new juce::DynamicObject());
    auto& obj = *row.getDynamicObject();
    obj.setProperty("id", note.id);
    obj.setProperty("onsetSec", note.onsetSec);
    obj.setProperty("offsetSec", note.offsetSec);
    obj.setProperty("stringNumber", current.stringNumber);
    obj.setProperty("fret", current.fret);
    // A slur or length edit says nothing about confidence in the fingering.
    const bool changed = note.inserted || deadNote ||
                         current != core::TabPosition{note.original.stringNumber, note.original.fret};
    obj.setProperty("edited", changed);
    if (!changed && note.finger > 0)
        obj.setProperty("finger", note.finger);
    if (!changed && note.technique == "b" && note.bendSemitones > 0)
        addBendData(obj, note.bendSemitones, note.bendTrace);
    obj.setProperty("confidence", deadNote ? 1.0 : note.original.confidence);
    obj.setProperty("technique", shell::toJuceString(note.technique));
    obj.setProperty("inserted", note.inserted);
    obj.setProperty("chord", note.chord);
    juce::Array<juce::var> alternatives;
    if (!deadNote) {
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
    obj.setProperty("takeId", takeId_);
    obj.setProperty("maxDurationSec", transport_.maxDurationSeconds());
    if (recording()) {
        const auto previous = livePeaks_.size();
        transport_.appendRecordingPeaks(livePeaks_);
        if (full || previous != livePeaks_.size()) {
            juce::Array<juce::var> peaks;
            peaks.ensureStorageAllocated(static_cast<int>(livePeaks_.size()));
            for (const auto peak : livePeaks_)
                peaks.add(std::round(peak * 10000.0) / 10000.0);
            obj.setProperty("livePeaks", std::move(peaks));
        }
    }
    obj.setProperty("singleString", singleString_);
    obj.setProperty("part", part_);
    obj.setProperty("projectDirty", projectDirty_);
    obj.setProperty("projectName", projectName_);
    obj.setProperty("bpm", transport_.bpm());
    obj.setProperty("beatsPerBar", transport_.beatsPerBar());
    obj.setProperty("metronome", transport_.metronomeEnabled());
    if (result_)
        obj.setProperty("provider", result_->provider);
    obj.setProperty("durationSec", transport_.durationSeconds());
    const auto position = transport_.positionSeconds();
    obj.setProperty("positionSec", position);
    obj.setProperty("hasVideo", video_ != nullptr);
    // A WebView camera take also needs source time after edits.
    if (result_) {
        // Resolve the playhead against the original movie after a cut, paste or move.
        const auto rate = transport_.sampleRate();
        auto remaining = static_cast<std::size_t>(std::llround(position * rate));
        for (const auto& clip : result_->tab.clips()) {
            if (remaining < clip.length || &clip == &result_->tab.clips().back()) {
                obj.setProperty("sourceSec", static_cast<double>(clip.sourceStart + std::min(remaining, clip.length)) / rate);
                break;
            }
            remaining -= clip.length;
        }
    }
    obj.setProperty("playing", transport_.isPlaying());
    obj.setProperty("playback", practice_.state());
    obj.setProperty("wetPlayback", transport_.hasWetPlayback());
    const auto problem = error_.isEmpty() ? shell::toJuceString(transport_.error()) : error_;
    obj.setProperty("error", practice_.error.isNotEmpty() ? practice_.error : problem);
    obj.setProperty("canUndo", result_ && result_->tab.canUndo());
    obj.setProperty("canRedo", result_ && result_->tab.canRedo());
    obj.setProperty("clipboardSeconds", result_ ? result_->tab.clipboardSeconds() : 0.0);
    if (!full)
        return value;

    juce::Array<juce::var> takes;
    const auto append = [&](int id, const juce::String& name, bool dirty, double duration) {
        juce::var row(new juce::DynamicObject());
        row.getDynamicObject()->setProperty("id", id);
        row.getDynamicObject()->setProperty("name", name);
        row.getDynamicObject()->setProperty("dirty", dirty);
        row.getDynamicObject()->setProperty("durationSec", duration);
        takes.add(row);
    };
    for (const auto& [id, other] : alternates_)
        append(id, other.projectName, other.dirty, other.audio.durationSeconds());
    if (takeId_ != 0)
        append(takeId_, projectName_, projectDirty_, transport_.durationSeconds());
    obj.setProperty("takes", takes);
    obj.setProperty("canAddTake", canAddTake());
    obj.setProperty("canSaveAll", canSaveAll());

    juce::Array<juce::var> sections;
    if (result_) {
        for (const auto& [bar, name] : result_->sections) {
            juce::var row(new juce::DynamicObject());
            row.getDynamicObject()->setProperty("bar", bar);
            row.getDynamicObject()->setProperty("name", name);
            sections.add(row);
        }
    }
    obj.setProperty("sections", sections);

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
