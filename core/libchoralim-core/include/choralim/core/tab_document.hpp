// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <choralim/core/transcription_types.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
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

    bool edited() const noexcept
    {
        return position != TabPosition{original.stringNumber, original.fret};
    }
};

// Offline only. Retains the original inference separately from user edits.
// Commands reference stable note IDs even when earlier notes are deleted.
class TabDocument {
public:
    TabDocument(int stringCount, std::vector<TranscribedNote> notes);
    const std::vector<TabNote>& notes() const noexcept { return notes_; }
    bool canUndo() const noexcept { return cursor_ > 0; }
    bool canRedo() const noexcept { return cursor_ < history_.size(); }
    void edit(int id, TabPosition position);
    void remove(int id);
    void undo();
    void redo();
    /// Event-based ASCII, one column per chord, without inferred tempo or bar lines.
    std::string ascii() const;
    /// SMF type 1, one channel per string. 120 BPM is a time base, not a tempo estimate.
    std::vector<std::uint8_t> midi(const GuitarProfile& tuning) const;

private:
    struct Change {
        std::size_t index;
        TabPosition before;
        std::optional<TabPosition> after;
    };
    void change(int id, std::optional<TabPosition> next);
    int stringCount_;
    std::vector<TabNote> notes_;
    std::vector<Change> history_;
    std::size_t cursor_ = 0;
};

} // namespace choralim::core
