// SPDX-License-Identifier: Apache-2.0
//
// Stage 3 acoustic + biomechanical fretboard solver (DSP_AND_ML_ARCHITECTURE.md §4.3).
//
// Maps onset-sorted pitched note events onto (string, fret) positions with a
// hidden Markov model over hand states:
//
//   * Events: notes whose onsets lie within SolverOptions::chordOnsetToleranceSec
//     of the first onset of a group form one chord event.
//   * States: injective assignments of every *active* note (the event's own notes
//     plus earlier notes still sounding at the event onset) to strings, carrying
//     the fretting-hand anchor through open-string-only events.
//   * Hard constraints: pitch match within pitchToleranceCents on 0..maxFret,
//     one chord note per string, fretted chord span <= maxSpanMm and at most
//     maxFrettingFingers distinct fretted fret numbers.
//   * Soft constraints: a new note on a string still sounding from an earlier
//     event (the string is re-struck and the old note ends), and a fretting span
//     that only overflows because of held notes. On output, earlier notes
//     end when the new attack requires their string, reach or fretting finger.
//   * Emission: neural fret prior + calibrated log-space Fletcher B likelihood
//     + diagonal timbre Mahalanobis + exact-Hz pitch fit + player-style prior
//     + optional one-to-one fingertip assignment for each chord.
//   * Transition: millimetre hand shift scaled by max(dt, 80 ms)^0.6, string
//     crossing, legato same-string bonus; transitions vanish across rests
//     longer than phraseRestSec (independent phrases).
//
// Offline mode runs exact Viterbi + forward-backward within the configured
// limits. Live mode processes the same input in onset order with a fixed-lag
// beam, then flushes remaining events. Its confidence is the beam posterior
// at commit time.
//
// Pure C++20, no JUCE. Allocates and may throw: never call on the audio thread.
#pragma once

#include "choralim/core/guitar_profile.hpp"
#include "choralim/core/transcription_types.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace choralim::core {

enum class SolverMode {
    Offline, ///< Exact Viterbi path + forward-backward marginals.
    Live,    ///< Fixed-lag beam Viterbi (bounded latency).
};

enum class PlayerStyle {
    Balanced,      ///< Mild preference for lower frets.
    OpenPosition,  ///< Favours frets 0-4 and open strings.
    BoxLead,       ///< No height preference, stronger hand-shift economy.
};

struct SolverOptions {
    SolverMode mode = SolverMode::Offline;
    PlayerStyle style = PlayerStyle::Balanced;

    // --- Fretboard & grouping ------------------------------------------------
    int maxFret = 24;                         ///< 0..24 (24 = last neural fret slot).
    double pitchToleranceCents = 50.0;        ///< Hard pitch-match window, (0, 100].
    double pitchSigmaCents = 25.0;            ///< Soft exact-Hz pitch fit width.
    double chordOnsetToleranceSec = 0.05;     ///< Onsets within this of a group's first onset form a chord.
    double sustainOverlapToleranceSec = 0.04; ///< An earlier note holds its string while offset > onset + this.
    double phraseRestSec = 0.4;               ///< Silence that decouples phrases (<= 0 disables).

    // --- Emission weights ----------------------------------------------------
    double neuralWeight = 1.0;
    double neuralFloor = 1e-3;                ///< Probability floor before normalising the prior.
    double inharmonicityWeight = 1.0;
    double timbreWeight = 0.5;
    double pitchWeight = 1.0;
    int minCleanPartialsForB = 3;             ///< Fewer clean partials => B ignored.
    double minDurationForBSec = 0.05;         ///< Shorter notes => B ignored.
    double uncalibratedLogBStd = 0.7;         ///< log-B prior width for uncalibrated strings.
    double maxEvidencePenalty = 15.0;         ///< Per-term clamp (nats) so one outlier cannot dominate.
    double timbreTiltStdDbPerOct = 1.5;
    double timbreAttackStdDb = 2.5;
    double timbreDecayStdDbPerS = 4.0;
    double uncalibratedTimbreStdScale = 2.5;

    // --- Ergonomics ----------------------------------------------------------
    double maxSpanMm = 135.0;                 ///< Hard fretted span within one chord.
    int maxFrettingFingers = 4;               ///< Distinct fretted fret numbers per chord.
    double shiftWeight = 0.012;               ///< nats per mm / max(dt, 80 ms)^0.6.
    double spanWeight = 0.5;                  ///< nats * (span / maxSpanMm)^2.
    double heldSpanOverflowPenalty = 4.0;     ///< nats per maxSpanMm of overflow caused by held notes.
    double stringCrossWeight = 0.15;          ///< nats per string of mean-string movement.
    double legatoBonus = 2.0;                 ///< nats when a legato note stays on the previous note's string.
    double restrikeBonus = 0.0;               ///< nats for immediate repetitions on the same string and fret.
    double sustainConflictPenalty = 6.0;      ///< nats per new note re-striking a still-sounding string.

    // --- Decoding & bounds ---------------------------------------------------
    double posteriorTemperature = 1.0;        ///< Divides all scores before normalising posteriors.
    std::size_t maxStatesPerEvent = 4096;     ///< Offline state limit per event.
    std::size_t maxVoicingsPerGroup = 4096;   ///< Legal chord voicing limit per event.
    std::size_t beamWidth = 16;               ///< Live beam width.
    int liveLookaheadEvents = 2;
    double liveLookaheadSec = 0.25;
    std::size_t maxAlternatives = 3;          ///< 0..3 alternatives per note.
};

class FretboardSolverError : public std::invalid_argument {
public:
    enum class Code {
        InvalidOptions,
        InvalidProfile,
        InvalidNote,              ///< Non-finite / out-of-range note field.
        UnsortedOnsets,
        UnplayablePitch,          ///< No string/fret within pitchToleranceCents.
        TooManySimultaneousNotes, ///< A chord has more notes than strings.
        NoLegalVoicing,           ///< A chord's notes cannot be fingered together.
        SearchLimitExceeded,      ///< The configured state or voicing limit was exceeded.
    };

    FretboardSolverError(Code code, std::optional<std::size_t> noteIndex, const std::string& message);

    Code code() const noexcept { return code_; }
    /// Index into the input span of the offending note (first note of a chord).
    std::optional<std::size_t> noteIndex() const noexcept { return noteIndex_; }

private:
    Code code_;
    std::optional<std::size_t> noteIndex_;
};

/// Solves string/fret positions for onset-sorted notes. Returns one
/// TranscribedNote per input note, in input order. position.confidence is the
/// posterior of the chosen position; alternatives (at most
/// options.maxAlternatives, never the chosen position) are the other positions
/// that are legal in at least one surviving state, ordered by posterior.
/// NoteObservation::decayDbPerS is a signed amplitude slope (negative for decay).
/// A re-strike ends the previous output note on that string at the new onset.
///
/// Throws FretboardSolverError for invalid options/profile/notes, unsorted
/// onsets, unplayable pitches, chords with no legal voicing and search limits.
std::vector<TranscribedNote> solveFretboard(
    std::span<const NoteObservation> notes,
    const GuitarProfile& profile,
    const SolverOptions& options = {});

/// Filters onset-sorted detector hypotheses to a deterministic playable subset
/// that satisfies solveFretboard()'s hard grouping and voicing constraints.
/// Legal groups are preserved unchanged; unplayable pitches are skipped, and
/// overcrowded or impossible chord groups retain a strongest-supported legal
/// subset (using amplitude, duration and neural fret prior evidence). Chord
/// boundaries are re-evaluated whenever removing a group's first note shifts
/// grouping into later notes.
///
/// Throws FretboardSolverError for invalid options/profile/notes or unsorted
/// onsets.
std::vector<NoteObservation> selectPlayableNotes(
    std::span<const NoteObservation> notes,
    const GuitarProfile& profile,
    const SolverOptions& options = {});

} // namespace choralim::core
