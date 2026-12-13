// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/tab_document.hpp>
#include <choralim/core/fretboard_solver.hpp>

#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace choralim::core {
namespace {
void validate(TabPosition p, int strings)
{
    if (p.stringNumber < 1 || p.stringNumber > strings || p.fret < 0 || p.fret > 24)
        throw std::invalid_argument("Choose a string on this guitar and a fret from 0 to 24.");
}
}

TabDocument::TabDocument(int stringCount, std::vector<TranscribedNote> notes)
    : stringCount_(stringCount)
{
    if (stringCount != 6 && stringCount != 7)
        throw std::invalid_argument("Expected six or seven strings.");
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
                          note.velocity, source.position, std::move(source.alternatives), pos});
    }
}

void TabDocument::change(int id, std::optional<TabPosition> next)
{
    if (id < 1 || static_cast<std::size_t>(id) > notes_.size())
        throw std::invalid_argument("Select a note in this take.");
    const auto index = static_cast<std::size_t>(id - 1);
    auto& note = notes_[index];
    if (!note.position)
        throw std::invalid_argument("That note has been removed.");
    if (note.position == next)
        return;
    if (next) {
        validate(*next, stringCount_);
        for (const auto& other : notes_)
            if (other.id != id && other.chord == note.chord && other.position &&
                other.position->stringNumber == next->stringNumber)
                throw std::invalid_argument("That string is already in use in this chord.");
    }
    history_.resize(cursor_);
    history_.push_back({index, *note.position, next});
    ++cursor_;
    note.position = next;
}

void TabDocument::edit(int id, TabPosition position) { change(id, position); }
void TabDocument::remove(int id) { change(id, std::nullopt); }

void TabDocument::undo()
{
    if (canUndo()) {
        const auto& cmd = history_[--cursor_];
        notes_[cmd.index].position = cmd.before;
    }
}

void TabDocument::redo()
{
    if (canRedo()) {
        const auto& cmd = history_[cursor_++];
        notes_[cmd.index].position = cmd.after;
    }
}

std::string TabDocument::ascii() const
{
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
    int chord = -1;
    for (const auto& note : notes_) {
        if (!note.position)
            continue;
        if (note.chord != chord) {
            if (rows.front().size() == 72)
                flush();
            for (auto& row : rows)
                row += "---";
            chord = note.chord;
        }
        auto& row = rows[static_cast<std::size_t>(note.position->stringNumber - 1)];
        const auto fret = std::to_string(note.position->fret);
        row.replace(row.size() - 3, fret.size(), fret);
    }
    flush();
    return output;
}

} // namespace choralim::core
