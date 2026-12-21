// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/tab_document.hpp>
#include <choralim/core/take_limits.hpp>
#include <choralim/core/fretboard_solver.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>

namespace choralim::core {
namespace {

constexpr double kMaxSampleRate = 384000.0;
constexpr double kEndpointToleranceSec = 1e-6;
constexpr double kBoundaryEpsSec = 1e-9;
constexpr double kDurationNoOpEpsSec = 1e-12;
constexpr double kMinNoteDurationSec = 1e-4;
constexpr double kInsertedNoteVelocity = 0.8;
constexpr std::size_t kMaxAsciiRowWidth = 72;
constexpr std::size_t kMaxAsciiBars = 16384;

constexpr std::array<std::string_view, 9> kSupportedTechniques{
    "", "h", "p", "/", "\\", "b", "~", "PM", "x",
};

void validate(TabPosition p, int strings)
{
    if (p.stringNumber < 1 || p.stringNumber > strings || p.fret < 0 || p.fret > 24)
        throw std::invalid_argument("Choose a string on this guitar and a fret from 0 to 24.");
}

void validateTechnique(std::string_view technique)
{
    const bool valid = std::find(kSupportedTechniques.begin(), kSupportedTechniques.end(), technique) !=
                       kSupportedTechniques.end();
    if (!valid)
        throw std::invalid_argument("Choose a supported technique marker.");
}

struct AsciiChord {
    double onsetSec = 0.0;
    std::size_t width = 3;
    std::vector<std::string> cells;
};

std::vector<AsciiChord> buildAsciiChords(const std::vector<TabNote>& notes, int stringCount)
{
    std::vector<AsciiChord> chords;
    int currentChord = -1;
    for (const auto& note : notes) {
        if (!note.position)
            continue;
        if (note.chord != currentChord || chords.empty()) {
            AsciiChord chord;
            chord.onsetSec = note.onsetSec;
            chord.cells.resize(static_cast<std::size_t>(stringCount));
            chords.push_back(std::move(chord));
            currentChord = note.chord;
        }
        auto& col = chords.back();
        auto token = note.technique == "x"
            ? std::string("x")
            : std::to_string(note.position->fret) + note.technique;
        col.width = std::max(col.width, token.size() + 1);
        col.cells[static_cast<std::size_t>(note.position->stringNumber - 1)] = std::move(token);
    }
    return chords;
}

std::vector<TimelineClip> sliceClips(const std::vector<TimelineClip>& clips,
                                     std::size_t startSample,
                                     std::size_t endSample)
{
    std::vector<TimelineClip> out;
    if (startSample >= endSample)
        return out;
    std::size_t cursor = 0;
    for (const auto& clip : clips) {
        const std::size_t clipBegin = clip.timelineStart;
        const std::size_t clipEnd = clipBegin + clip.length;
        if (clipEnd <= startSample)
            continue;
        if (clipBegin >= endSample)
            break;
        const std::size_t overlapBegin = std::max(clipBegin, startSample);
        const std::size_t overlapEnd = std::min(clipEnd, endSample);
        const std::size_t len = overlapEnd - overlapBegin;
        if (len == 0)
            continue;
        const std::size_t srcOffset = overlapBegin - clipBegin;
        out.push_back(TimelineClip{clip.sourceStart + srcOffset, len, cursor});
        cursor += len;
    }
    return out;
}

std::vector<TimelineClip> concatClips(std::initializer_list<const std::vector<TimelineClip>*> parts)
{
    std::size_t totalCount = 0;
    for (const auto* part : parts)
        totalCount += part->size();
    if (totalCount > TabDocument::kMaxTimelineClips)
        throw std::length_error("Too many timeline clips; undo or simplify edits before adding more.");
    std::vector<TimelineClip> out;
    out.reserve(totalCount);
    std::size_t cursor = 0;
    for (const auto* part : parts) {
        for (auto clip : *part) {
            clip.timelineStart = cursor;
            cursor += clip.length;
            out.push_back(clip);
        }
    }
    return out;
}

void appendSlicedNotes(std::vector<TabNote>& dest,
                       const std::vector<TabNote>& source,
                       double startSec,
                       double endSec,
                       double shiftSec,
                       bool openUpperBound,
                       bool clampOffsetToEnd,
                       bool assignFreshIds,
                       int& nextId)
{
    for (const auto& note : source) {
        if (!note.position)
            continue;
        const double onsetCheck = note.onsetSec + kBoundaryEpsSec;
        if (onsetCheck < startSec)
            continue;
        if (!openUpperBound && onsetCheck >= endSec)
            continue;

        TabNote copy = note;
        const double minOnset = std::max(0.0, startSec + shiftSec);
        copy.onsetSec = std::max(minOnset, note.onsetSec + shiftSec);

        double rawOffset = note.offsetSec;
        if (clampOffsetToEnd && rawOffset > endSec)
            rawOffset = endSec;
        copy.offsetSec = rawOffset + shiftSec;

        if (copy.offsetSec <= copy.onsetSec) {
            const double maxEnd = clampOffsetToEnd ? (endSec + shiftSec) : (copy.onsetSec + kMinNoteDurationSec);
            if (maxEnd > copy.onsetSec + 1e-7)
                copy.offsetSec = std::min(maxEnd, copy.onsetSec + kMinNoteDurationSec);
            else
                continue;
        }
        if (assignFreshIds) {
            if (nextId == std::numeric_limits<int>::max())
                throw std::length_error("Too many notes in this take.");
            copy.id = nextId++;
        }
        dest.push_back(std::move(copy));
    }
}

// Notes move in time after a timeline edit, so chords are regrouped exactly as
// the constructor groups inference, except a string collision opens a new chord.
void rebuildChords(std::vector<TabNote>& notes) noexcept
{
    std::stable_sort(notes.begin(), notes.end(),
                     [](const TabNote& a, const TabNote& b) { return a.onsetSec < b.onsetSec; });
    double anchor = -1.0;
    int chord = 0;
    unsigned occupied = 0;
    const double tolerance = SolverOptions{}.chordOnsetToleranceSec;
    for (auto& note : notes) {
        if (!note.position) {
            note.chord = chord;
            continue;
        }
        const unsigned mask = 1u << note.position->stringNumber;
        if (anchor < 0.0 || note.onsetSec - anchor > tolerance || (occupied & mask) != 0) {
            anchor = note.onsetSec;
            ++chord;
            occupied = 0;
        }
        occupied |= mask;
        note.chord = chord;
    }
}

} // namespace

TabDocument::TabDocument(int stringCount)
    : stringCount_(stringCount)
{
    if (stringCount != 6 && stringCount != 7)
        throw std::invalid_argument("Expected six or seven strings.");
}

void TabDocument::initTimeline(double sampleRate, std::size_t sourceSamples, std::size_t maxSamples)
{
    if (!std::isfinite(sampleRate) || !(sampleRate > 0.0) || sampleRate > kMaxSampleRate)
        throw std::invalid_argument("Invalid timeline sample rate.");
    if (sourceSamples == 0)
        throw std::invalid_argument("Timeline requires at least one audio sample.");
    std::size_t resolvedCap = maxSamples;
    if (resolvedCap == 0) {
        const double defaultRaw = std::round(kDefaultTakeSeconds * sampleRate);
        const auto defaultCap = static_cast<std::size_t>(std::max(1.0, defaultRaw));
        resolvedCap = std::max(sourceSamples, defaultCap);
    } else if (sourceSamples > resolvedCap) {
        throw std::invalid_argument("Recorded take exceeds maximum timeline capacity.");
    }
    sampleRate_ = sampleRate;
    sourceSamples_ = sourceSamples;
    maxSamples_ = resolvedCap;
    totalSamples_ = sourceSamples;
    clips_.assign(1, TimelineClip{0, sourceSamples, 0});
}

TabDocument::TabDocument(int stringCount, std::vector<TranscribedNote> notes)
    : TabDocument(stringCount)
{
    if (notes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::length_error("Too many notes.");
    notes_.reserve(notes.size());
    double anchor = -1;
    int chord = 0;
    unsigned occupied = 0;
    for (auto& source : notes) {
        const auto& note = source.note;
        if (!std::isfinite(note.onsetSec) || !std::isfinite(note.offsetSec) ||
            note.onsetSec < 0 || note.offsetSec <= note.onsetSec || !std::isfinite(note.velocity) ||
            (!notes_.empty() && note.onsetSec < notes_.back().onsetSec))
            throw std::invalid_argument("Invalid note timing.");
        if (note.onsetSec - anchor > SolverOptions{}.chordOnsetToleranceSec) {
            anchor = note.onsetSec;
            ++chord;
            occupied = 0;
        }
        const TabPosition pos{source.position.stringNumber, source.position.fret};
        validate(pos, stringCount);
        const unsigned mask = 1u << pos.stringNumber;
        if ((occupied & mask) != 0)
            throw std::invalid_argument("Two notes share a string in this chord.");
        occupied |= mask;
        for (const auto& p : source.alternatives)
            validate({p.stringNumber, p.fret}, stringCount);
        notes_.push_back({static_cast<int>(notes_.size()) + 1, chord, note.onsetSec, note.offsetSec,
                          note.velocity, source.position, std::move(source.alternatives), pos,
                          note.bendSemitones > 0 ? "b" : "", false, source.finger, note.bendSemitones, note.bendTrace});
    }
    nextNoteId_ = static_cast<int>(notes_.size()) + 1;
}

TabDocument::TabDocument(int stringCount,
                         std::vector<TranscribedNote> notes,
                         double sampleRate,
                         std::size_t sourceSamples,
                         std::size_t maxSamples,
                         std::vector<std::string> techniques)
    : TabDocument(stringCount, std::move(notes))
{
    initTimeline(sampleRate, sourceSamples, maxSamples);
    if (!techniques.empty() && techniques.size() != notes_.size())
        throw std::invalid_argument("Expected one technique per attack.");
    for (std::size_t i = 0; i < techniques.size(); ++i) {
        validateTechnique(techniques[i]);
        // A single continuous bend takes precedence over transition markers.
        if (notes_[i].bendSemitones == 0)
            notes_[i].technique = std::move(techniques[i]);
    }
}

TabDocument TabDocument::restore(int stringCount,
                                 std::vector<TabNote> notes,
                                 double sampleRate,
                                 std::size_t sourceSamples,
                                 std::size_t capacitySamples)
{
    TabDocument doc(stringCount);
    doc.initTimeline(sampleRate, sourceSamples, capacitySamples);
    if (notes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::length_error("Too many notes.");

    const double durationSec = doc.durationSeconds();
    std::unordered_set<int> seenIds;
    seenIds.reserve(notes.size());
    int maxId = 0;

    for (const auto& note : notes) {
        if (note.id < 1 || note.id == std::numeric_limits<int>::max())
            throw std::invalid_argument("Invalid note ID.");
        if (!seenIds.insert(note.id).second)
            throw std::invalid_argument("Duplicate note ID.");
        if (!note.position)
            throw std::invalid_argument("Saved notes must have an active position.");
        validate(*note.position, stringCount);
        if (!std::isfinite(note.onsetSec) || !std::isfinite(note.offsetSec) ||
            note.onsetSec < 0.0 || note.onsetSec >= durationSec || note.offsetSec <= note.onsetSec)
            throw std::invalid_argument("Invalid note timing.");
        if (!std::isfinite(note.velocity) || note.velocity < 0.0 || note.velocity > 1.0)
            throw std::invalid_argument("Invalid note velocity.");
        validateTechnique(note.technique);

        if (note.inserted) {
            if (note.original.stringNumber != 0 || note.original.fret != 0 ||
                !std::isfinite(note.original.confidence) || note.original.confidence != 0.0 ||
                !note.alternatives.empty())
                throw std::invalid_argument("Inserted notes cannot carry original inference evidence.");
        } else {
            validate({note.original.stringNumber, note.original.fret}, stringCount);
            if (!std::isfinite(note.original.confidence) ||
                note.original.confidence < 0.0 || note.original.confidence > 1.0)
                throw std::invalid_argument("Invalid note confidence.");
            for (const auto& alt : note.alternatives) {
                validate({alt.stringNumber, alt.fret}, stringCount);
                if (!std::isfinite(alt.confidence) || alt.confidence < 0.0 || alt.confidence > 1.0)
                    throw std::invalid_argument("Invalid alternative confidence.");
            }
        }
        maxId = std::max(maxId, note.id);
    }

    rebuildChords(notes);

    std::array<double, 8> lastOnsetByString{};
    lastOnsetByString.fill(-1.0);
    for (const auto& note : notes) {
        const auto s = static_cast<std::size_t>(note.position->stringNumber);
        if (lastOnsetByString[s] >= 0.0 && note.onsetSec - lastOnsetByString[s] <= kBoundaryEpsSec)
            throw std::invalid_argument("Two notes collide on the same string.");
        lastOnsetByString[s] = note.onsetSec;
    }

    doc.notes_ = std::move(notes);
    doc.nextNoteId_ = maxId + 1;
    return doc;
}

std::vector<double> TabDocument::splits() const
{
    std::vector<double> out;
    if (!(sampleRate_ > 0.0) || clips_.size() <= 1)
        return out;
    out.reserve(clips_.size() - 1);
    for (std::size_t i = 1; i < clips_.size(); ++i)
        out.push_back(static_cast<double>(clips_[i].timelineStart) / sampleRate_);
    return out;
}

TabNote* TabDocument::findNote(int id) noexcept
{
    if (id < 1)
        return nullptr;
    for (auto& note : notes_)
        if (note.id == id)
            return &note;
    return nullptr;
}

void TabDocument::pushHistory(HistoryEntry entry)
{
    // Reserve first so a failed allocation leaves the redo branch intact.
    history_.reserve(cursor_ + 1);
    history_.erase(history_.begin() + static_cast<std::ptrdiff_t>(cursor_), history_.end());
    history_.push_back(std::move(entry));

    const auto weight = [](const HistoryEntry& e) noexcept -> std::size_t {
        if (const auto* t = std::get_if<TimelineEditRecord>(&e))
            return t->before.notes.size() + t->after.notes.size();
        if (const auto* ins = std::get_if<NoteInsertRecord>(&e))
            return ins->chordChanges.size() + ins->trimmedBefore.size();
        return 0;
    };
    std::size_t retainedNotes = 0;
    for (const auto& e : history_)
        retainedNotes += weight(e);
    std::size_t drop = history_.size() > kMaxHistoryEntries ? history_.size() - kMaxHistoryEntries : 0;
    for (std::size_t i = 0; i < drop; ++i)
        retainedNotes -= weight(history_[i]);
    // Always keep the newest entry so the edit just made can be undone.
    while (retainedNotes > kMaxHistorySnapshotNotes && drop + 1 < history_.size())
        retainedNotes -= weight(history_[drop++]);
    history_.erase(history_.begin(), history_.begin() + static_cast<std::ptrdiff_t>(drop));
    cursor_ = history_.size();
}

void TabDocument::discardRedo() noexcept
{
    history_.erase(history_.begin() + static_cast<std::ptrdiff_t>(cursor_), history_.end());
}

void TabDocument::requireTimeline() const
{
    if (!(sampleRate_ > 0.0) || totalSamples_ == 0 || clips_.empty())
        throw std::logic_error("Timeline editing requires an active audio take.");
}

std::size_t TabDocument::toSampleIndex(double seconds) const
{
    if (!std::isfinite(seconds))
        throw std::invalid_argument("Expected a finite timeline position.");
    const double dur = durationSeconds();
    if (seconds < -kEndpointToleranceSec || seconds > dur + kEndpointToleranceSec)
        throw std::invalid_argument("Timeline position is outside the take.");
    const double clamped = std::clamp(seconds, 0.0, dur);
    const double raw = std::round(clamped * sampleRate_);
    if (raw <= 0.0)
        return 0;
    if (raw >= static_cast<double>(totalSamples_))
        return totalSamples_;
    return static_cast<std::size_t>(raw);
}

std::pair<std::size_t, std::size_t> TabDocument::toRange(double startSec, double endSec) const
{
    const std::size_t startSample = toSampleIndex(startSec);
    const std::size_t endSample = toSampleIndex(endSec);
    if (endSample <= startSample)
        throw std::invalid_argument("Select a non-empty time range within the take.");
    return {startSample, endSample};
}

TabDocument::Clipboard TabDocument::captureClipboard(std::size_t startSample,
                                                     std::size_t endSample) const
{
    Clipboard clip;
    clip.clips = sliceClips(clips_, startSample, endSample);
    clip.totalSamples = endSample - startSample;
    const double aSec = static_cast<double>(startSample) / sampleRate_;
    const double bSec = static_cast<double>(endSample) / sampleRate_;
    int dummyId = 0;
    appendSlicedNotes(clip.notes,
                      notes_,
                      aSec,
                      bSec,
                      -aSec,
                      /*openUpperBound=*/(endSample == totalSamples_),
                      /*clampOffsetToEnd=*/true,
                      /*assignFreshIds=*/false,
                      dummyId);
    return clip;
}

TabDocument::TimelineSnapshot TabDocument::captureSnapshot(std::size_t playheadSample) const
{
    return TimelineSnapshot{
        clips_,
        totalSamples_,
        notes_,
        nextNoteId_,
        std::min(playheadSample, totalSamples_),
    };
}

void TabDocument::applySnapshot(const TimelineSnapshot& snapshot)
{
    // Copy before assigning so an allocation failure leaves the document unchanged.
    auto clips = snapshot.clips;
    auto notes = snapshot.notes;
    clips_ = std::move(clips);
    notes_ = std::move(notes);
    totalSamples_ = snapshot.totalSamples;
    nextNoteId_ = snapshot.nextNoteId;
}

TimelineEditResult TabDocument::commitTimelineEdit(std::size_t beforePlayhead,
                                                   std::vector<TimelineClip> nextClips,
                                                   std::size_t nextTotalSamples,
                                                   std::vector<TabNote> nextNotes,
                                                   int nextNoteId,
                                                   std::size_t nextPlayhead,
                                                   bool notesChanged)
{
    if (notesChanged)
        rebuildChords(nextNotes);
    const std::size_t clampedNextPlayhead = std::min(nextPlayhead, nextTotalSamples);

    // Everything that can throw happens before the document changes.
    TimelineEditRecord record;
    record.before = captureSnapshot(beforePlayhead);
    record.after = TimelineSnapshot{nextClips, nextTotalSamples, nextNotes, nextNoteId, clampedNextPlayhead};
    pushHistory(std::move(record));

    clips_ = std::move(nextClips);
    totalSamples_ = nextTotalSamples;
    notes_ = std::move(nextNotes);
    nextNoteId_ = nextNoteId;
    return TimelineEditResult{true, clampedNextPlayhead};
}

void TabDocument::change(int id, std::optional<TabPosition> next)
{
    auto* note = findNote(id);
    if (note == nullptr)
        throw std::invalid_argument("Select a note in this take.");
    if (!note->position)
        throw std::invalid_argument("That note has been removed.");
    if (note->position == next)
        return;
    if (next) {
        validate(*next, stringCount_);
        for (const auto& other : notes_)
            if (other.id != id && other.chord == note->chord && other.position &&
                other.position->stringNumber == next->stringNumber)
                throw std::invalid_argument("That string is already in use in this chord.");
    }
    pushHistory(TabEditRecord{id, *note->position, next});
    note->position = next;
}

void TabDocument::edit(int id, TabPosition position) { change(id, position); }

bool TabDocument::setTechnique(int id, std::string technique)
{
    auto* note = findNote(id);
    if (note == nullptr)
        throw std::invalid_argument("Select a note in this take.");
    if (!note->position)
        throw std::invalid_argument("That note has been removed.");
    validateTechnique(technique);
    if (note->technique == technique)
        return false;
    pushHistory(TechniqueEditRecord{id, note->technique, technique});
    note->technique = std::move(technique);
    return true;
}

bool TabDocument::setDuration(int id, double durationSeconds)
{
    auto* note = findNote(id);
    if (note == nullptr)
        throw std::invalid_argument("Select a note in this take.");
    if (!note->position)
        throw std::invalid_argument("That note has been removed.");
    if (!std::isfinite(durationSeconds) || !(durationSeconds > 0.0))
        throw std::invalid_argument("Choose a positive note duration.");

    const double rawOffset = note->onsetSec + durationSeconds;
    if (!std::isfinite(rawOffset) || rawOffset <= note->onsetSec)
        throw std::invalid_argument("Choose a positive note duration.");

    double maxOffset = std::numeric_limits<double>::infinity();
    if (hasTimeline())
        maxOffset = std::min(maxOffset, this->durationSeconds());
    for (const auto& other : notes_) {
        if (other.id == id || !other.position ||
            other.position->stringNumber != note->position->stringNumber)
            continue;
        if (other.onsetSec > note->onsetSec && other.onsetSec < maxOffset)
            maxOffset = other.onsetSec;
    }

    const double nextOffset = std::min(rawOffset, maxOffset);
    if (!std::isfinite(nextOffset) || nextOffset <= note->onsetSec)
        throw std::invalid_argument("Choose a positive note duration.");
    if (std::abs(nextOffset - note->offsetSec) <= kDurationNoOpEpsSec)
        return false;

    pushHistory(DurationEditRecord{id, note->offsetSec, nextOffset});
    note->offsetSec = nextOffset;
    return true;
}

int TabDocument::insert(double onsetSec, double offsetSec, TabPosition position)
{
    if (!std::isfinite(onsetSec) || !std::isfinite(offsetSec) || onsetSec < 0.0 || offsetSec <= onsetSec)
        throw std::invalid_argument("Invalid note timing.");
    validate(position, stringCount_);
    if (hasTimeline()) {
        const double dur = durationSeconds();
        if (onsetSec >= dur - kBoundaryEpsSec || offsetSec > dur + kEndpointToleranceSec)
            throw std::invalid_argument("Choose a note time within the take.");
        offsetSec = std::min(offsetSec, dur);
        if (offsetSec <= onsetSec)
            throw std::invalid_argument("Invalid note timing.");
    }
    if (nextNoteId_ == std::numeric_limits<int>::max())
        throw std::length_error("Too many notes in this take.");

    const double tolerance = SolverOptions{}.chordOnsetToleranceSec;
    double clampedOffset = offsetSec;
    for (const auto& other : notes_) {
        if (!other.position || other.position->stringNumber != position.stringNumber)
            continue;
        if (std::abs(other.onsetSec - onsetSec) <= tolerance)
            throw std::invalid_argument("That string already has a note in this chord.");
        if (other.onsetSec > onsetSec && other.onsetSec < clampedOffset)
            clampedOffset = other.onsetSec;
    }
    if (clampedOffset <= onsetSec)
        throw std::invalid_argument("Invalid note timing.");

    // Build all mutations on a copy before pushing history for strong exception safety.
    std::vector<TabNote> nextNotes = notes_;
    std::vector<std::pair<int, double>> trimmedBefore;
    for (auto& other : nextNotes) {
        if (other.position && other.position->stringNumber == position.stringNumber &&
            other.onsetSec < onsetSec && other.offsetSec > onsetSec) {
            trimmedBefore.emplace_back(other.id, other.offsetSec);
            other.offsetSec = onsetSec;
        }
    }

    TabNote insertedNote{
        nextNoteId_,
        0,
        onsetSec,
        clampedOffset,
        kInsertedNoteVelocity,
        Fingering{},
        {},
        position,
        {},
        true,
    };

    const auto insertIt = std::upper_bound(
        nextNotes.begin(), nextNotes.end(), onsetSec,
        [](double t, const TabNote& n) { return t < n.onsetSec; });
    const std::size_t insertIndex = static_cast<std::size_t>(insertIt - nextNotes.begin());
    nextNotes.insert(insertIt, std::move(insertedNote));
    rebuildChords(nextNotes);

    std::vector<ChordChange> chordChanges;
    for (std::size_t i = 0; i < notes_.size(); ++i) {
        const std::size_t nextIdx = i < insertIndex ? i : i + 1;
        if (notes_[i].chord != nextNotes[nextIdx].chord)
            chordChanges.push_back(ChordChange{notes_[i].id, notes_[i].chord, nextNotes[nextIdx].chord});
    }

    const int assignedId = nextNotes[insertIndex].id;
    NoteInsertRecord record;
    record.note = nextNotes[insertIndex];
    record.insertIndex = insertIndex;
    record.prevNextNoteId = nextNoteId_;
    record.nextNoteId = nextNoteId_ + 1;
    record.trimmedBefore = std::move(trimmedBefore);
    record.chordChanges = std::move(chordChanges);

    pushHistory(std::move(record));
    notes_ = std::move(nextNotes);
    ++nextNoteId_;
    return assignedId;
}

void TabDocument::remove(int id) { change(id, std::nullopt); }

TimelineEditResult TabDocument::split(double seconds, std::size_t playheadSample)
{
    requireTimeline();
    const std::size_t splitSample = toSampleIndex(seconds);
    if (splitSample == 0 || splitSample >= totalSamples_)
        throw std::invalid_argument("Choose a split point inside the take.");
    const std::size_t clampedPlayhead = std::min(playheadSample, totalSamples_);
    const bool alreadySplit = std::any_of(clips_.begin(), clips_.end(),
                                          [splitSample](const TimelineClip& c) {
                                              return c.timelineStart == splitSample;
                                          });
    if (alreadySplit)
        return TimelineEditResult{false, clampedPlayhead};

    auto left = sliceClips(clips_, 0, splitSample);
    auto right = sliceClips(clips_, splitSample, totalSamples_);
    auto nextClips = concatClips({&left, &right});
    return commitTimelineEdit(clampedPlayhead, std::move(nextClips), totalSamples_, notes_,
                              nextNoteId_, clampedPlayhead, /*notesChanged=*/false);
}

void TabDocument::copy(double startSec, double endSec)
{
    requireTimeline();
    const auto [startSample, endSample] = toRange(startSec, endSec);
    clipboard_ = captureClipboard(startSample, endSample);
}

TimelineEditResult TabDocument::deleteRange(double startSec, double endSec, std::size_t playheadSample)
{
    requireTimeline();
    const auto [startSample, endSample] = toRange(startSec, endSec);
    if (startSample == 0 && endSample == totalSamples_)
        throw std::invalid_argument("Cannot remove the entire take. Discard the take instead.");

    auto leftClips = sliceClips(clips_, 0, startSample);
    auto rightClips = sliceClips(clips_, endSample, totalSamples_);
    auto nextClips = concatClips({&leftClips, &rightClips});

    const std::size_t removed = endSample - startSample;
    const std::size_t nextTotal = totalSamples_ - removed;
    const double aSec = static_cast<double>(startSample) / sampleRate_;
    const double bSec = static_cast<double>(endSample) / sampleRate_;
    const double durSec = durationSeconds();

    std::vector<TabNote> nextNotes;
    nextNotes.reserve(notes_.size());
    int nextId = nextNoteId_;
    if (startSample > 0) {
        appendSlicedNotes(nextNotes, notes_, 0.0, aSec, 0.0,
                          /*openUpperBound=*/false, /*clampOffsetToEnd=*/true,
                          /*assignFreshIds=*/false, nextId);
    }
    if (endSample < totalSamples_) {
        appendSlicedNotes(nextNotes, notes_, bSec, durSec, -(bSec - aSec),
                          /*openUpperBound=*/true, /*clampOffsetToEnd=*/false,
                          /*assignFreshIds=*/false, nextId);
    }

    const std::size_t beforePlayhead = std::min(playheadSample, totalSamples_);
    std::size_t nextPlayhead = beforePlayhead;
    if (beforePlayhead >= endSample)
        nextPlayhead = beforePlayhead - removed;
    else if (beforePlayhead >= startSample)
        nextPlayhead = startSample;
    nextPlayhead = std::min(nextPlayhead, nextTotal);

    return commitTimelineEdit(beforePlayhead, std::move(nextClips), nextTotal,
                              std::move(nextNotes), nextId, nextPlayhead);
}

TimelineEditResult TabDocument::cut(double startSec, double endSec, std::size_t playheadSample)
{
    requireTimeline();
    const auto [startSample, endSample] = toRange(startSec, endSec);
    if (startSample == 0 && endSample == totalSamples_)
        throw std::invalid_argument("Cannot remove the entire take. Discard the take instead.");
    auto captured = captureClipboard(startSample, endSample);
    auto result = deleteRange(startSec, endSec, playheadSample);
    clipboard_ = std::move(captured);
    return result;
}

TimelineEditResult TabDocument::trim(double startSec, double endSec, std::size_t playheadSample)
{
    requireTimeline();
    const auto [startSample, endSample] = toRange(startSec, endSec);
    const std::size_t beforePlayhead = std::min(playheadSample, totalSamples_);
    if (startSample == 0 && endSample == totalSamples_)
        return TimelineEditResult{false, beforePlayhead};

    auto nextClips = sliceClips(clips_, startSample, endSample);
    const std::size_t nextTotal = endSample - startSample;
    const double aSec = static_cast<double>(startSample) / sampleRate_;
    const double bSec = static_cast<double>(endSample) / sampleRate_;

    std::vector<TabNote> nextNotes;
    nextNotes.reserve(notes_.size());
    int nextId = nextNoteId_;
    appendSlicedNotes(nextNotes, notes_, aSec, bSec, -aSec,
                      /*openUpperBound=*/(endSample == totalSamples_),
                      /*clampOffsetToEnd=*/(endSample < totalSamples_),
                      /*assignFreshIds=*/false, nextId);

    const std::size_t nextPlayhead = std::clamp(beforePlayhead, startSample, endSample) - startSample;
    return commitTimelineEdit(beforePlayhead, std::move(nextClips), nextTotal,
                              std::move(nextNotes), nextId, nextPlayhead);
}

TimelineEditResult TabDocument::paste(double seconds, std::size_t playheadSample)
{
    requireTimeline();
    if (clipboard_.clips.empty() || clipboard_.totalSamples == 0)
        throw std::logic_error("Clipboard is empty. Copy or cut a range first.");
    const std::size_t pasteSample = toSampleIndex(seconds);
    if (clipboard_.totalSamples > maxSamples_ - totalSamples_)
        throw std::invalid_argument("Pasting would exceed the maximum take length.");

    auto leftClips = sliceClips(clips_, 0, pasteSample);
    auto rightClips = sliceClips(clips_, pasteSample, totalSamples_);
    auto nextClips = concatClips({&leftClips, &clipboard_.clips, &rightClips});

    const std::size_t clipSamples = clipboard_.totalSamples;
    const std::size_t nextTotal = totalSamples_ + clipSamples;
    const double pSec = static_cast<double>(pasteSample) / sampleRate_;
    const double clipDurSec = static_cast<double>(clipSamples) / sampleRate_;
    const double durSec = durationSeconds();

    std::vector<TabNote> nextNotes;
    nextNotes.reserve(notes_.size() + clipboard_.notes.size());
    int nextId = nextNoteId_;
    if (pasteSample > 0) {
        appendSlicedNotes(nextNotes, notes_, 0.0, pSec, 0.0,
                          /*openUpperBound=*/false, /*clampOffsetToEnd=*/true,
                          /*assignFreshIds=*/false, nextId);
    }
    appendSlicedNotes(nextNotes, clipboard_.notes, 0.0, clipDurSec, pSec,
                      /*openUpperBound=*/true, /*clampOffsetToEnd=*/true,
                      /*assignFreshIds=*/true, nextId);
    if (pasteSample < totalSamples_) {
        appendSlicedNotes(nextNotes, notes_, pSec, durSec, clipDurSec,
                          /*openUpperBound=*/true, /*clampOffsetToEnd=*/false,
                          /*assignFreshIds=*/false, nextId);
    }

    const std::size_t beforePlayhead = std::min(playheadSample, totalSamples_);
    const std::size_t nextPlayhead =
        (beforePlayhead <= pasteSample) ? beforePlayhead : beforePlayhead + clipSamples;

    return commitTimelineEdit(beforePlayhead, std::move(nextClips), nextTotal,
                              std::move(nextNotes), nextId, nextPlayhead);
}

TimelineEditResult TabDocument::move(double startSec,
                                     double endSec,
                                     double destinationSec,
                                     std::size_t playheadSample)
{
    requireTimeline();
    const auto [a, b] = toRange(startSec, endSec);
    const std::size_t d = toSampleIndex(destinationSec);
    const std::size_t beforePlayhead = std::min(playheadSample, totalSamples_);
    if (d > a && d < b)
        throw std::invalid_argument("Choose a move destination outside the selected range.");
    if (d == a || d == b)
        return TimelineEditResult{false, beforePlayhead};

    const std::size_t len = b - a;
    const double aSec = static_cast<double>(a) / sampleRate_;
    const double bSec = static_cast<double>(b) / sampleRate_;
    const double dSec = static_cast<double>(d) / sampleRate_;
    const double lenSec = static_cast<double>(len) / sampleRate_;
    const double durSec = durationSeconds();

    std::vector<TimelineClip> nextClips;
    std::vector<TabNote> nextNotes;
    nextNotes.reserve(notes_.size());
    int nextId = nextNoteId_;
    std::size_t nextPlayhead = beforePlayhead;

    if (d < a) {
        auto p1 = sliceClips(clips_, 0, d);
        auto m  = sliceClips(clips_, a, b);
        auto p2 = sliceClips(clips_, d, a);
        auto p3 = sliceClips(clips_, b, totalSamples_);
        nextClips = concatClips({&p1, &m, &p2, &p3});

        if (d > 0) {
            appendSlicedNotes(nextNotes, notes_, 0.0, dSec, 0.0,
                              /*openUpperBound=*/false, /*clampOffsetToEnd=*/true,
                              /*assignFreshIds=*/false, nextId);
        }
        appendSlicedNotes(nextNotes, notes_, aSec, bSec, dSec - aSec,
                          /*openUpperBound=*/(b == totalSamples_), /*clampOffsetToEnd=*/true,
                          /*assignFreshIds=*/false, nextId);
        appendSlicedNotes(nextNotes, notes_, dSec, aSec, lenSec,
                          /*openUpperBound=*/false, /*clampOffsetToEnd=*/true,
                          /*assignFreshIds=*/false, nextId);
        if (b < totalSamples_) {
            appendSlicedNotes(nextNotes, notes_, bSec, durSec, 0.0,
                              /*openUpperBound=*/true, /*clampOffsetToEnd=*/false,
                              /*assignFreshIds=*/false, nextId);
        }

        if (beforePlayhead >= a && beforePlayhead < b)
            nextPlayhead = d + (beforePlayhead - a);
        else if (beforePlayhead >= d && beforePlayhead < a)
            nextPlayhead = beforePlayhead + len;
    } else {
        // d > b: destination measured in original timeline before removal.
        auto p1 = sliceClips(clips_, 0, a);
        auto p2 = sliceClips(clips_, b, d);
        auto m  = sliceClips(clips_, a, b);
        auto p3 = sliceClips(clips_, d, totalSamples_);
        nextClips = concatClips({&p1, &p2, &m, &p3});

        if (a > 0) {
            appendSlicedNotes(nextNotes, notes_, 0.0, aSec, 0.0,
                              /*openUpperBound=*/false, /*clampOffsetToEnd=*/true,
                              /*assignFreshIds=*/false, nextId);
        }
        appendSlicedNotes(nextNotes, notes_, bSec, dSec, -lenSec,
                          /*openUpperBound=*/(d == totalSamples_), /*clampOffsetToEnd=*/true,
                          /*assignFreshIds=*/false, nextId);
        appendSlicedNotes(nextNotes, notes_, aSec, bSec, dSec - bSec,
                          /*openUpperBound=*/false, /*clampOffsetToEnd=*/true,
                          /*assignFreshIds=*/false, nextId);
        if (d < totalSamples_) {
            appendSlicedNotes(nextNotes, notes_, dSec, durSec, 0.0,
                              /*openUpperBound=*/true, /*clampOffsetToEnd=*/false,
                              /*assignFreshIds=*/false, nextId);
        }

        if (beforePlayhead >= a && beforePlayhead < b)
            nextPlayhead = (d - len) + (beforePlayhead - a);
        else if (beforePlayhead >= b && beforePlayhead < d)
            nextPlayhead = beforePlayhead - len;
    }

    return commitTimelineEdit(beforePlayhead, std::move(nextClips), totalSamples_,
                              std::move(nextNotes), nextId, nextPlayhead);
}

TimelineEditResult TabDocument::undo()
{
    if (!canUndo())
        return {};
    const auto& entry = history_[cursor_ - 1];
    TimelineEditResult result;
    if (const auto* tabEdit = std::get_if<TabEditRecord>(&entry)) {
        // Linear history guarantees later timeline edits were undone first,
        // so the note is present again whenever its correction is undone.
        if (auto* note = findNote(tabEdit->noteId))
            note->position = tabEdit->before;
    } else if (const auto* techEdit = std::get_if<TechniqueEditRecord>(&entry)) {
        if (auto* note = findNote(techEdit->noteId))
            note->technique = techEdit->before;
    } else if (const auto* durEdit = std::get_if<DurationEditRecord>(&entry)) {
        if (auto* note = findNote(durEdit->noteId))
            note->offsetSec = durEdit->beforeOffsetSec;
    } else if (const auto* insertEdit = std::get_if<NoteInsertRecord>(&entry)) {
        const auto it = std::find_if(notes_.begin(), notes_.end(),
                                     [id = insertEdit->note.id](const TabNote& n) { return n.id == id; });
        if (it != notes_.end())
            notes_.erase(it);
        for (const auto& [noteId, oldOffset] : insertEdit->trimmedBefore)
            if (auto* note = findNote(noteId))
                note->offsetSec = oldOffset;
        for (const auto& change : insertEdit->chordChanges)
            if (auto* note = findNote(change.noteId))
                note->chord = change.before;
        nextNoteId_ = insertEdit->prevNextNoteId;
    } else {
        const auto& timelineEdit = std::get<TimelineEditRecord>(entry);
        applySnapshot(timelineEdit.before);
        result = {true, timelineEdit.before.playheadSample};
    }
    --cursor_;
    return result;
}

TimelineEditResult TabDocument::redo()
{
    if (!canRedo())
        return {};
    const auto& entry = history_[cursor_];
    TimelineEditResult result;
    if (const auto* tabEdit = std::get_if<TabEditRecord>(&entry)) {
        if (auto* note = findNote(tabEdit->noteId))
            note->position = tabEdit->after;
    } else if (const auto* techEdit = std::get_if<TechniqueEditRecord>(&entry)) {
        if (auto* note = findNote(techEdit->noteId))
            note->technique = techEdit->after;
    } else if (const auto* durEdit = std::get_if<DurationEditRecord>(&entry)) {
        if (auto* note = findNote(durEdit->noteId))
            note->offsetSec = durEdit->afterOffsetSec;
    } else if (const auto* insertEdit = std::get_if<NoteInsertRecord>(&entry)) {
        notes_.reserve(notes_.size() + 1);
        TabNote copy = insertEdit->note;
        const std::size_t idx = std::min(insertEdit->insertIndex, notes_.size());
        notes_.insert(notes_.begin() + static_cast<std::ptrdiff_t>(idx), std::move(copy));
        for (const auto& [noteId, _] : insertEdit->trimmedBefore)
            if (auto* note = findNote(noteId))
                note->offsetSec = insertEdit->note.onsetSec;
        for (const auto& change : insertEdit->chordChanges)
            if (auto* note = findNote(change.noteId))
                note->chord = change.after;
        nextNoteId_ = insertEdit->nextNoteId;
    } else {
        const auto& timelineEdit = std::get<TimelineEditRecord>(entry);
        applySnapshot(timelineEdit.after);
        result = {true, timelineEdit.after.playheadSample};
    }
    ++cursor_;
    return result;
}

std::string TabDocument::ascii() const
{
    const auto chords = buildAsciiChords(notes_, stringCount_);
    if (chords.empty())
        return {};

    std::string output;
    std::vector<std::string> rows(static_cast<std::size_t>(stringCount_));
    const auto flush = [&] {
        if (rows.front().empty())
            return;
        if (!output.empty())
            output += '\n';
        for (std::size_t i = 0; i < rows.size(); ++i) {
            output += std::to_string(i + 1) + "|-" + rows[i] + "|\n";
            rows[i].clear();
        }
    };
    for (const auto& col : chords) {
        if (!rows.front().empty() && rows.front().size() + col.width > kMaxAsciiRowWidth)
            flush();
        for (std::size_t i = 0; i < rows.size(); ++i) {
            rows[i] += col.cells[i];
            rows[i].append(col.width - col.cells[i].size(), '-');
        }
    }
    flush();
    return output;
}

void TabDocument::validateTempoAndMeter(int bpm, int beatsPerBar)
{
    if (bpm < TabDocument::kMinBpm || bpm > TabDocument::kMaxBpm)
        throw std::invalid_argument("Choose a tempo between 30 and 300 BPM.");
    if (beatsPerBar < TabDocument::kMinBeatsPerBar || beatsPerBar > TabDocument::kMaxBeatsPerBar)
        throw std::invalid_argument("Choose between 2 and 12 beats per bar.");
}

std::string TabDocument::ascii(int bpm, int beatsPerBar) const
{
    validateTempoAndMeter(bpm, beatsPerBar);
    const auto chords = buildAsciiChords(notes_, stringCount_);
    if (chords.empty())
        return {};

    const double barSec = (60.0 / static_cast<double>(bpm)) * static_cast<double>(beatsPerBar);
    std::vector<std::size_t> chordBar(chords.size(), 0);
    std::size_t lastBar = 0;
    for (std::size_t i = 0; i < chords.size(); ++i) {
        const double raw = std::floor((chords[i].onsetSec + kBoundaryEpsSec) / barSec);
        if (!std::isfinite(raw) || raw < 0.0 || raw > static_cast<double>(kMaxAsciiBars))
            throw std::length_error("Take exceeds the ASCII bar range.");
        chordBar[i] = static_cast<std::size_t>(raw);
        lastBar = std::max(lastBar, chordBar[i]);
    }

    std::vector<std::vector<std::size_t>> bars(lastBar + 1);
    for (std::size_t i = 0; i < chords.size(); ++i)
        bars[chordBar[i]].push_back(i);

    std::string output = std::to_string(bpm) + " BPM | " + std::to_string(beatsPerBar) + "/4\n\n";
    std::vector<std::string> rows(static_cast<std::size_t>(stringCount_));
    bool firstSystem = true;
    const auto flush = [&] {
        if (rows.front().empty())
            return;
        if (!firstSystem)
            output += '\n';
        firstSystem = false;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            output += std::to_string(i + 1) + "|" + rows[i] + "|\n";
            rows[i].clear();
        }
    };

    for (const auto& bar : bars) {
        std::size_t barWidth = 1; // leading '-' after bar line
        if (bar.empty()) {
            barWidth += 3;
        } else {
            for (const std::size_t idx : bar)
                barWidth += chords[idx].width;
        }
        const std::size_t sepWidth = rows.front().empty() ? 0 : 1;
        if (!rows.front().empty() && rows.front().size() + sepWidth + barWidth > kMaxAsciiRowWidth)
            flush();

        const std::string prefix = rows.front().empty() ? "-" : "|-";
        for (auto& row : rows)
            row += prefix;

        if (bar.empty()) {
            for (auto& row : rows)
                row += "---";
        } else {
            for (const std::size_t idx : bar) {
                const auto& col = chords[idx];
                if (rows.front().size() > 1 && rows.front().size() + col.width > kMaxAsciiRowWidth) {
                    flush();
                    for (auto& row : rows)
                        row += '-';
                }
                for (std::size_t i = 0; i < rows.size(); ++i) {
                    rows[i] += col.cells[i];
                    rows[i].append(col.width - col.cells[i].size(), '-');
                }
            }
        }
    }
    flush();
    return output;
}

} // namespace choralim::core
