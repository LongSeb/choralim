// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "TakeExport.h"
#include "TakeProject.h"
#include "TakeTransport.h"
#include <map>

#include <choralim/core/calibration_session.hpp>
#include <choralim/core/tab_document.hpp>
#include <juce_core/juce_core.h>

#include <future>
#include <optional>
#include <vector>

namespace choralim::app {

// Message thread. A take freezes its recording-time tuning. The analysis task
// owns independent copies and cannot reach the audio device, browser or session.
// Timeline edits are non-destructive: the TabDocument owns clips, notes and one
// undo history, and the transport renders those clips from the untouched capture.
class TakeSession {
public:
    explicit TakeSession(TakeTransport& transport) : transport_(transport) {}
    juce::var command(const juce::var& request, const core::CalibrationSnapshot& calibration,
                      double inputRate, bool outputAvailable);
    juce::var state(bool full = true) const;
    /// Advance completed recordings and asynchronous jobs even when the WebView is hidden.
    /// Returns a lightweight event while the playhead moves, or a new document on change.
    juce::var tick(bool visible = true);
    bool recording() const noexcept { return phase_ == Phase::recording; }
    bool hasTake() const noexcept { return phase_ != Phase::empty; }
    bool playing() const;
    bool projectDirty() const noexcept { return projectDirty_; }
    bool hasUnsavedTakes() const noexcept;
    bool canOpenProject() const noexcept;
    TakeProject snapshotForProject() const;
    void openProject(TakeProject project, const juce::String& name);
    void markProjectSaved(const juce::String& name);
    bool canSaveAll() const noexcept;
    TakeSet snapshotForSet() const;
    void openSet(TakeSet set);
    void markSetSaved();
    TakeExport snapshotForExport(const juce::String& format) const;

private:
    enum class Phase { empty, recording, transcribing, ready, error };
    struct Result {
        core::TabDocument tab;
        std::vector<float> waveform;
        juce::String provider;
        TakeProject::Sections sections;
    };
    // Keep separate, editable documents for auditioning alternate performances.
    // A portable project saves one document. A set saves all open documents.
    struct Alternate {
        TakeTransport::StoredTake audio;
        core::GuitarProfile profile;
        std::optional<Result> result;
        juce::String projectName;
        int singleString = 0, bpm = 120, beats = 4;
        bool dirty = false;
    };
    static constexpr auto kMaxTakes = TakeSet::kMaxTakes;
    std::map<int, Alternate> alternates_;
    int takeId_ = 0, nextTakeId_ = 1;
    bool canAddTake() const noexcept;
    std::size_t renderedSampleCount() const noexcept;
    Alternate prepareTake(TakeSet::Entry entry) const;
    void selectTake(int id);

    enum class Rollback { abandon, redo, undo };
    static std::vector<float> waveformPeaks(const TakeTransport& transport);
    static Result analyze(std::vector<float> audio, double rate, const core::GuitarProfile& profile,
                          int singleString, std::size_t capacity);
    /// Renders the document's clips into the transport after a timeline-changing edit,
    /// undo or redo, and reverts the document if the audio cannot follow.
    void syncTimeline(const core::TimelineEditResult& edit, Rollback rollback);
    void transcribe();
    void advance();
    int apply(const juce::var& request, const core::CalibrationSnapshot& calibration,
               double inputRate, bool outputAvailable);
    juce::var notePayload(const core::TabNote& note, unsigned occupied) const;

    TakeTransport& transport_;
    mutable std::vector<float> livePeaks_;
    Phase phase_ = Phase::empty;
    core::GuitarProfile profile_;
    int singleString_ = 0;
    std::future<Result> pending_;
    std::optional<Result> result_;
    juce::String error_;
    int revision_ = 0;
    int publishedRevision_ = 0;
    bool wasPlaying_ = false;
    bool projectDirty_ = false;
    juce::String projectName_;
};

} // namespace choralim::app
