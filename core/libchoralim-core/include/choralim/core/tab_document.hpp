// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <choralim/core/transcription_types.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace choralim::core {

struct GuitarProfile;

struct TabPosition {
    int stringNumber = 0;
    int fret = 0;
    bool operator==(const TabPosition&) const = default;
};

struct TabNote {
    int id = 0;
    int chord = 0;
    double onsetSec = 0;
    double offsetSec = 0;
    double velocity = 0;
    Fingering original;
    std::vector<Fingering> alternatives;
    std::optional<TabPosition> position; // A removed note keeps its identity for undo.
    std::string technique;
    bool inserted = false;
    // Analysis metadata for the original position in the current video session.
    int finger = 0;
    double bendSemitones = 0;
    std::shared_ptr<const BendTrace> bendTrace{};

    bool edited() const noexcept
    {
        return inserted || !technique.empty() ||
               position != TabPosition{original.stringNumber, original.fret};
    }
};

/// Non-destructive slice of the immutable captured take audio.
struct TimelineClip {
    std::size_t sourceStart = 0;   ///< Sample index in the immutable source recording.
    std::size_t length = 0;        ///< Sample count in this clip (> 0).
    std::size_t timelineStart = 0; ///< Cumulative sample index in the edited timeline.
    bool operator==(const TimelineClip&) const = default;
};

struct TimelineEditResult {
    bool timelineChanged = false;
    std::size_t playheadSample = 0;
};

// Offline only. Retains the original inference separately from user edits and
// tracks non-destructive single-take timeline clips with unified undo/redo.
// Commands reference stable note IDs even when earlier notes are deleted.
class TabDocument {
public:
    static constexpr std::size_t kMaxTimelineClips = 4096;
    static constexpr std::size_t kMaxHistoryEntries = 256;
    /// Bounds memory held by timeline undo snapshots (sum of snapshot note copies).
    static constexpr std::size_t kMaxHistorySnapshotNotes = std::size_t{1} << 18;
    static constexpr int kMinBpm = 30;
    static constexpr int kMaxBpm = 300;
    static constexpr int kMinBeatsPerBar = 2;
    static constexpr int kMaxBeatsPerBar = 12;

    TabDocument(int stringCount, std::vector<TranscribedNote> notes);
    /// Optional attack marks follow the solved note order and start with empty edit history.
    TabDocument(int stringCount,
                std::vector<TranscribedNote> notes,
                double sampleRate,
                std::size_t sourceSamples,
                std::size_t maxSamples = 0,
                std::vector<std::string> techniques = {});
    /// Restores a single-clip timeline document from saved rendered audio metadata and active notes.
    /// Rebuilds chords, leaves undo/redo empty, and advances note IDs past all restored IDs.
    static TabDocument restore(int stringCount,
                               std::vector<TabNote> notes,
                               double sampleRate,
                               std::size_t sourceSamples,
                               std::size_t capacitySamples = 0);

    const std::vector<TabNote>& notes() const noexcept { return notes_; }
    const std::vector<TimelineClip>& clips() const noexcept { return clips_; }
    double sampleRate() const noexcept { return sampleRate_; }
    std::size_t sourceSampleCount() const noexcept { return sourceSamples_; }
    std::size_t sampleCount() const noexcept { return totalSamples_; }
    std::size_t maxSampleCount() const noexcept { return maxSamples_; }
    double durationSeconds() const noexcept
    {
        return sampleRate_ > 0.0 ? static_cast<double>(totalSamples_) / sampleRate_ : 0.0;
    }
    /// Interior clip boundaries in seconds, strictly inside (0, durationSeconds()).
    std::vector<double> splits() const;
    double clipboardSeconds() const noexcept
    {
        return sampleRate_ > 0.0 ? static_cast<double>(clipboard_.totalSamples) / sampleRate_ : 0.0;
    }
    bool hasClipboard() const noexcept { return clipboard_.totalSamples > 0; }
    bool canUndo() const noexcept { return cursor_ > 0; }
    bool canRedo() const noexcept { return cursor_ < history_.size(); }
    bool hasTimeline() const noexcept { return sampleRate_ > 0.0 && !clips_.empty(); }

    void edit(int id, TabPosition position);
    /// Return false when the requested value is already in effect and history is unchanged.
    bool setTechnique(int id, std::string technique);
    bool setDuration(int id, double durationSeconds);
    int insert(double onsetSec, double offsetSec, TabPosition position);
    void remove(int id);

    TimelineEditResult split(double seconds, std::size_t playheadSample = 0);
    void copy(double startSec, double endSec);
    TimelineEditResult cut(double startSec, double endSec, std::size_t playheadSample = 0);
    TimelineEditResult trim(double startSec, double endSec, std::size_t playheadSample = 0);
    TimelineEditResult deleteRange(double startSec, double endSec, std::size_t playheadSample = 0);
    TimelineEditResult paste(double seconds, std::size_t playheadSample = 0);
    /// Moves [startSec, endSec) to `destinationSec` measured in the original timeline before removal.
    TimelineEditResult move(double startSec,
                            double endSec,
                            double destinationSec,
                            std::size_t playheadSample = 0);

    /// Undo and redo walk one history shared by tab corrections and timeline edits.
    /// `timelineChanged` tells the caller to resynchronise audio with clips().
    TimelineEditResult undo();
    TimelineEditResult redo();
    /// Drops every redo entry. Used with undo() to abandon an edit the caller could not apply.
    void discardRedo() noexcept;

    /// Event-based ASCII, one column per chord, without inferred tempo or bar lines.
    std::string ascii() const;
    /// Barred ASCII with explicit tempo (30..300 BPM) and quarter-beat meter (2..12).
    std::string ascii(int bpm, int beatsPerBar = 4) const;
    /// SMF type 1, one channel per string. 120 BPM is a time base, not a tempo estimate.
    std::vector<std::uint8_t> midi(const GuitarProfile& tuning) const;
    /// SMF type 1 with absolute timing and explicit tempo (30..300 BPM) and meter (2..12/4).
    std::vector<std::uint8_t> midi(const GuitarProfile& tuning, int bpm, int beatsPerBar = 4) const;

private:
    explicit TabDocument(int stringCount);
    void initTimeline(double sampleRate, std::size_t sourceSamples, std::size_t maxSamples);
    static void validateTempoAndMeter(int bpm, int beatsPerBar);
    std::vector<std::uint8_t> writeMidi(const GuitarProfile& tuning, int bpm, std::optional<int> meter) const;

    struct TabEditRecord {
        int noteId = 0;
        TabPosition before;
        std::optional<TabPosition> after;
    };
    struct TechniqueEditRecord {
        int noteId = 0;
        std::string before;
        std::string after;
    };
    struct DurationEditRecord {
        int noteId = 0;
        double beforeOffsetSec = 0.0;
        double afterOffsetSec = 0.0;
    };
    struct ChordChange {
        int noteId = 0;
        int before = 0;
        int after = 0;
    };
    struct NoteInsertRecord {
        TabNote note;
        std::size_t insertIndex = 0;
        int prevNextNoteId = 1;
        int nextNoteId = 1;
        std::vector<std::pair<int, double>> trimmedBefore;
        std::vector<ChordChange> chordChanges;
    };
    struct TimelineSnapshot {
        std::vector<TimelineClip> clips;
        std::size_t totalSamples = 0;
        std::vector<TabNote> notes;
        int nextNoteId = 1;
        std::size_t playheadSample = 0;
    };
    struct TimelineEditRecord {
        TimelineSnapshot before;
        TimelineSnapshot after;
    };
    using HistoryEntry = std::variant<TabEditRecord,
                                      TechniqueEditRecord,
                                      DurationEditRecord,
                                      NoteInsertRecord,
                                      TimelineEditRecord>;

    struct Clipboard {
        std::vector<TimelineClip> clips;
        std::size_t totalSamples = 0;
        std::vector<TabNote> notes; // onsetSec/offsetSec relative to 0, active notes only
    };

    void change(int id, std::optional<TabPosition> next);
    void requireTimeline() const;
    std::size_t toSampleIndex(double seconds) const;
    std::pair<std::size_t, std::size_t> toRange(double startSec, double endSec) const;
    Clipboard captureClipboard(std::size_t startSample, std::size_t endSample) const;
    TimelineSnapshot captureSnapshot(std::size_t playheadSample) const;
    void applySnapshot(const TimelineSnapshot& snapshot);
    void pushHistory(HistoryEntry entry);
    TabNote* findNote(int id) noexcept;
    TimelineEditResult commitTimelineEdit(std::size_t beforePlayhead,
                                          std::vector<TimelineClip> nextClips,
                                          std::size_t nextTotalSamples,
                                          std::vector<TabNote> nextNotes,
                                          int nextNoteId,
                                          std::size_t nextPlayhead,
                                          bool notesChanged = true);

    int stringCount_;
    double sampleRate_ = 0.0;
    std::size_t sourceSamples_ = 0;
    std::size_t maxSamples_ = 0;
    std::vector<TimelineClip> clips_;
    std::size_t totalSamples_ = 0;
    std::vector<TabNote> notes_;
    int nextNoteId_ = 1;
    Clipboard clipboard_;
    std::vector<HistoryEntry> history_;
    std::size_t cursor_ = 0;
};

} // namespace choralim::core
