// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/tab_document.hpp>
#include <choralim/core/guitar_profile.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace choralim::core {
namespace {
using Bytes = std::vector<std::uint8_t>;

void appendTrack(Bytes& file, Bytes& track)
{
    track.insert(track.end(), {0, 0xff, 0x2f, 0});
    file.insert(file.end(), {'M', 'T', 'r', 'k'});
    for (int shift = 24; shift >= 0; shift -= 8)
        file.push_back(static_cast<std::uint8_t>(track.size() >> shift));
    file.insert(file.end(), track.begin(), track.end());
}

void delta(Bytes& track, unsigned ticks)
{
    for (int shift = 21; shift > 0; shift -= 7)
        if ((ticks >> shift) != 0)
            track.push_back(static_cast<std::uint8_t>(0x80u | (ticks >> shift)));
    track.push_back(static_cast<std::uint8_t>(ticks & 0x7fu));
}

}

std::vector<std::uint8_t> TabDocument::midi(const GuitarProfile& tuning) const
{
    return writeMidi(tuning, 120, std::nullopt);
}

std::vector<std::uint8_t> TabDocument::midi(const GuitarProfile& tuning, int bpm, int beatsPerBar) const
{
    validateTempoAndMeter(bpm, beatsPerBar);
    return writeMidi(tuning, bpm, beatsPerBar);
}

std::vector<std::uint8_t> TabDocument::writeMidi(const GuitarProfile& tuning, int bpm, std::optional<int> meter) const
{
    // Use the same rounded tempo in the file and in the tick conversion.
    const auto micros = static_cast<unsigned>(std::lround(60000000.0 / bpm));
    const double ticksPerSecond = 960.0 * 1000000.0 / micros;
    const auto ticks = [ticksPerSecond](double seconds) {
        if (!std::isfinite(seconds) || seconds < 0 || seconds * ticksPerSecond > 0x0ffffffe)
            throw std::length_error("Take exceeds the MIDI time range.");
        return static_cast<unsigned>(std::round(seconds * ticksPerSecond));
    };

    if (tuning.instrument.stringCount != stringCount_ || !validateGuitarProfile(tuning))
        throw std::invalid_argument("MIDI needs the tuning used for this take.");
    Bytes file{'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0,
               static_cast<std::uint8_t>(stringCount_ + 1), 0x03, 0xc0};
    Bytes tempo{0, 0xff, 0x51, 3, static_cast<std::uint8_t>(micros >> 16),
                static_cast<std::uint8_t>(micros >> 8), static_cast<std::uint8_t>(micros)};
    if (meter)
        tempo.insert(tempo.end(), {0, 0xff, 0x58, 4, static_cast<std::uint8_t>(*meter), 2, 24, 8});
    appendTrack(file, tempo);

    for (int s = 1; s <= stringCount_; ++s) {
        const auto channel = static_cast<std::uint8_t>(s - 1);
        const auto hz = tuning.findString(static_cast<std::uint8_t>(s))->targetHz;
        const double pitch = 69 + 12 * std::log2(hz / 440.0);
        if (!(pitch >= 0 && pitch <= 127))
            throw std::invalid_argument("Open string is outside the MIDI range.");
        const int open = static_cast<int>(std::round(pitch));
        Bytes track;
        const auto message = [&](int status, int key, int value) {
            track.push_back(static_cast<std::uint8_t>(status | channel));
            track.push_back(static_cast<std::uint8_t>(key));
            track.push_back(static_cast<std::uint8_t>(value));
        };
        // Keep each custom tuning offset on its own channel. Set bend range
        // explicitly via RPN 0 and deselect the parameter before note events.
        const int bend = 8192 + static_cast<int>(std::round((pitch - open) * 4096));
        if (bend != 8192) {
            const auto cc = [&](int key, int value) { delta(track, 0); message(0xb0, key, value); };
            cc(101, 0); cc(100, 0); cc(6, 2); cc(38, 0); cc(101, 127); cc(100, 127);
            delta(track, 0);
            message(0xe0, bend & 127, bend >> 7);
        }

        unsigned last = 0, end = 0;
        int active = -1;
        const auto release = [&](unsigned at) {
            delta(track, at - last);
            message(0x80, active, 0);
            last = at;
        };
        for (const auto& note : notes_) {
            if (!note.position || note.position->stringNumber != s)
                continue;
            if (note.technique == "x") {
                if (active >= 0) {
                    release(std::min(end, ticks(note.onsetSec)));
                    active = -1;
                }
                continue;
            }
            const auto start = ticks(note.onsetSec);
            if (active >= 0)
                release(std::min(end, start)); // a re-strike ends the old note first
            active = open + note.position->fret;
            if (active > 127)
                throw std::invalid_argument("Fretted pitch exceeds the MIDI range.");
            delta(track, start - last);
            const auto velocity = std::round(127 * std::clamp(note.velocity, 0.0, 1.0));
            message(0x90, active, std::max(1, static_cast<int>(velocity)));
            last = start;
            end = std::max(start + 1, ticks(note.offsetSec));
        }
        if (active >= 0)
            release(end);
        if (bend != 8192) {
            delta(track, 0);
            message(0xe0, 0, 64);
        }
        appendTrack(file, track);
    }
    return file;
}
} // namespace choralim::core
