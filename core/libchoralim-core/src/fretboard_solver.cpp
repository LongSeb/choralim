// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/fretboard_solver.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <deque>
#include <functional>
#include <limits>
#include <numbers>
#include <unordered_map>
#include <utility>

namespace choralim::core {
namespace {

using ErrorCode = FretboardSolverError::Code;
constexpr int stringSlots = 7;
constexpr int fretSlotsPerString = kFretSlots / stringSlots;
constexpr auto noNote = std::numeric_limits<std::size_t>::max();
constexpr double logZero = -std::numeric_limits<double>::infinity();

bool nonnegative(double value)
{
    return std::isfinite(value) && value >= 0.0;
}

bool positive(double value)
{
    return nonnegative(value) && value > 0.0;
}

bool probability(double value)
{
    return nonnegative(value) && value <= 1.0;
}

void validateOptions(const SolverOptions& options)
{
    const double widths[] = {
        options.pitchToleranceCents, options.pitchSigmaCents, options.neuralFloor,
        options.uncalibratedLogBStd, options.timbreTiltStdDbPerOct, options.timbreAttackStdDb,
        options.timbreDecayStdDbPerS, options.uncalibratedTimbreStdScale, options.maxSpanMm,
        options.posteriorTemperature
    };
    const double costs[] = {
        options.chordOnsetToleranceSec, options.sustainOverlapToleranceSec, options.neuralWeight,
        options.inharmonicityWeight, options.timbreWeight, options.pitchWeight,
        options.minDurationForBSec, options.maxEvidencePenalty, options.shiftWeight,
        options.spanWeight, options.heldSpanOverflowPenalty, options.stringCrossWeight,
        options.legatoBonus, options.restrikeBonus, options.sustainConflictPenalty, options.liveLookaheadSec
    };

    if (!std::ranges::all_of(widths, positive) || !std::ranges::all_of(costs, nonnegative)
        || options.maxFret < 0 || options.maxFret >= fretSlotsPerString
        || options.pitchToleranceCents > 100.0 || options.neuralFloor > 1.0
        || !std::isfinite(options.phraseRestSec) || options.minCleanPartialsForB < 0
        || options.maxFrettingFingers < 0 || options.maxFrettingFingers > stringSlots
        || options.maxStatesPerEvent == 0 || options.maxVoicingsPerGroup == 0
        || options.beamWidth == 0 || options.liveLookaheadEvents < 0 || options.maxAlternatives > 3
        || (options.mode != SolverMode::Offline && options.mode != SolverMode::Live)
        || (options.style != PlayerStyle::Balanced && options.style != PlayerStyle::OpenPosition
            && options.style != PlayerStyle::BoxLead)) {
        throw FretboardSolverError(ErrorCode::InvalidOptions, {}, "Invalid fretboard solver options");
    }
}

void validateNotes(std::span<const NoteObservation> notes)
{
    const auto finite = [](const std::optional<double>& value) { return !value || std::isfinite(*value); };
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const auto& note = notes[i];
        if (!nonnegative(note.onsetSec) || !std::isfinite(note.offsetSec) || note.offsetSec <= note.onsetSec
            || !nonnegative(note.bendSemitones) || note.bendSemitones > 24
            || !positive(note.pitchHz) || !probability(note.velocity) || !std::isfinite(note.snrDb)
            || note.cleanPartials < 0 || (note.fletcherB && !nonnegative(*note.fletcherB))
            || !finite(note.spectralTiltDbPerOct) || !finite(note.attackHfRatioDb) || !finite(note.decayDbPerS)
            || (note.fretPrior && !std::ranges::all_of(*note.fretPrior, probability))) {
            throw FretboardSolverError(ErrorCode::InvalidNote, i, "Invalid note observation");
        }
        if (i > 0 && note.onsetSec < notes[i - 1].onsetSec) {
            throw FretboardSolverError(ErrorCode::UnsortedOnsets, i, "Note onsets must be sorted");
        }
    }
}

double square(double value)
{
    return value * value;
}

double logAdd(double a, double b)
{
    if (a < b)
        std::swap(a, b);
    return b == logZero ? a : a + std::log1p(std::exp(b - a));
}

// Difference in pickup-induced spectral tilt between open and fretted lengths.
// Use the first eight harmonics and floor the response at a comb notch.
double pickupTiltDelta(double openRatio, int fret)
{
    if (fret == 0 || openRatio <= 0.0 || openRatio >= 1.0)
        return 0.0;

    const double frettedRatio = openRatio * std::exp2(fret / 12.0);
    if (frettedRatio >= 1.0)
        return 0.0;

    const auto responseDb = [](double ratio, int partial) {
        return 20.0 * std::log10(std::max(0.1, std::abs(std::sin(std::numbers::pi * partial * ratio))));
    };
    double sumX = 0.0;
    double sumY = 0.0;
    double sumXY = 0.0;
    double sumXX = 0.0;
    for (int partial = 1; partial <= 8; ++partial) {
        const double x = std::log2(partial);
        const double y = responseDb(frettedRatio, partial) - responseDb(openRatio, partial);
        sumX += x;
        sumY += y;
        sumXY += x * y;
        sumXX += x * x;
    }
    return (8.0 * sumXY - sumX * sumY) / (8.0 * sumXX - sumX * sumX);
}

struct PositionModel {
    double log2Hz = 0.0;
    std::optional<double> logB;
    double logBStd = 0.0;
    double tilt = 0.0;
    double attack = 0.0;
    std::optional<double> decay;
    double timbreStdScale = 1.0;
};

struct Fretboard {
    std::array<PositionModel, kFretSlots> positions;
    std::array<double, fretSlotsPerString> fretMm{};
    int stringCount = 0;
};

Fretboard makeFretboard(const GuitarProfile& profile, const SolverOptions& options)
{
    std::string error;
    if (!validateGuitarProfile(profile, &error))
        throw FretboardSolverError(ErrorCode::InvalidProfile, {}, error);

    Fretboard board;
    board.stringCount = profile.instrument.stringCount;
    std::array<double, fretSlotsPerString> pickupTilt{};
    for (int fret = 0; fret <= options.maxFret; ++fret) {
        board.fretMm[fret] = profile.instrument.scaleLengthMm * (1.0 - std::exp2(-fret / 12.0));
        const double pickupRatio = profile.instrument.estimatedPickupRatioXpL0;
        if (std::isfinite(pickupRatio))
            pickupTilt[fret] = pickupTiltDelta(pickupRatio, fret);
    }

    for (const auto& string : profile.strings) {
        if (!std::isfinite(string.fretScalingGamma) || !nonnegative(string.logB0Std)
            || !std::isfinite(string.spectralTiltDbPerOct) || !std::isfinite(string.attackHfRatioDb)
            || !std::isfinite(string.frettedDampingDeltaDbPerS)
            || !std::ranges::all_of(string.partialDecayDbPerS, nonnegative)) {
            throw FretboardSolverError(ErrorCode::InvalidProfile, {}, "Invalid string calibration data");
        }

        std::optional<double> openDecay;
        // Use the same initial harmonics that are most consistently measured in note frames.
        const auto count = std::min<std::size_t>(string.partialDecayDbPerS.size(), 8);
        if (count > 0) {
            openDecay = 0.0;
            for (std::size_t i = 0; i < count; ++i)
                *openDecay += string.partialDecayDbPerS[i] / static_cast<double>(count);
        }

        const double openLog2Hz = std::log2(string.calibrated ? string.f0Hz : string.targetHz);
        for (int fret = 0; fret <= options.maxFret; ++fret) {
            auto& model = board.positions[(string.stringIndex - 1) * fretSlotsPerString + fret];
            model.log2Hz = openLog2Hz + fret / 12.0;
            if (string.fletcherB0 > 0.0) {
                model.logB = std::log(string.fletcherB0)
                           + string.fretScalingGamma * (std::numbers::ln2 * fret / 12.0);
            }
            model.logBStd = string.calibrated ? string.logB0Std : options.uncalibratedLogBStd;
            model.tilt = string.spectralTiltDbPerOct + pickupTilt[fret];
            model.attack = string.attackHfRatioDb;
            model.decay = openDecay;
            if (model.decay && fret > 0)
                *model.decay += string.frettedDampingDeltaDbPerS;
            model.timbreStdScale = string.calibrated ? 1.0 : options.uncalibratedTimbreStdScale;
        }
    }
    return board;
}

struct Candidate {
    int slot;
    double score;
    std::array<double, FretContacts{}.size()> bonuses{};
};

bool hasContacts(const NoteObservation& note)
{
    return std::ranges::any_of(note.hand.contacts, [](const auto& c) {
        return c.confidence != 0 || c.fret != 0;
    });
}

// A finger behind a higher stop on the same string can support a bend
// or prepare the next note. Only trust this ordering for clear string
// assignments. A projected fingertip alone is too noisy across the neck.
bool behindStop(const FretContact& contact, const FretContacts& hand, int stringCount)
{
    const auto onString = [stringCount](const FretContact& c) {
        return c.stringNumber >= 1 && c.stringNumber <= stringCount &&
               c.stringConfidence >= 0.65 && c.stringConfidence <= 1 &&
               c.confidence >= 0.5 && c.confidence <= 1 && c.fret > 0 && c.fret <= 24;
    };
    return onString(contact) && std::ranges::any_of(hand, [&](const auto& other) {
        return onString(other) && other.fret >= contact.fret + 0.75 &&
               std::round(other.stringNumber) == std::round(contact.stringNumber);
    });
}

// Attribute only solved audio events. A tip and an attack must each
// prefer the other by a clear margin. Leave a possible barre ambiguous.
void assignFingers(std::span<TranscribedNote> chord, int stringCount)
{
    struct Match {
        int index = -1;
        double best = 0, second = 0;
        void offer(int i, double score)
        {
            if (score > best) {
                index = i;
                second = best;
                best = score;
            } else {
                second = std::max(second, score);
            }
        }
        bool clear() const { return best >= 0.18 && second < best * 0.70; }
    };
    std::array<Match, FretContacts{}.size()> fingers{};
    std::array<Match, stringSlots> strings{};
    for (const auto& entry : chord) {
        const auto& position = entry.position;
        if (!position.fret) continue;
        const int string = position.stringNumber;
        const auto& hand = entry.note.hand.contacts;
        for (std::size_t i = 0; i < hand.size(); ++i) {
            const auto& c = hand[i];
            if (!(c.fret > 0 && c.fret <= 24 && c.confidence > 0 && c.confidence <= 1)
                || behindStop(c, hand, stringCount))
                continue;
            const double distance = std::abs(position.fret - c.fret);
            if (distance > 1.25) continue;
            double score = c.confidence * std::exp(-0.5 * square(distance / 0.60));
            if (c.stringNumber >= 1 && c.stringNumber <= stringCount && probability(c.stringConfidence)) {
                const double error = std::abs(string - c.stringNumber);
                if (c.stringConfidence >= 0.60 && error > 0.55) continue;
                score *= std::lerp(1., std::exp(-0.5 * square(error / 0.75)), c.stringConfidence);
            }
            strings[string - 1].offer(static_cast<int>(i), score);
            fingers[i].offer(string, score);
        }
    }
    for (auto& entry : chord) {
        const auto& match = strings[entry.position.stringNumber - 1];
        if (match.clear() && fingers[match.index].clear()
            && fingers[match.index].index == entry.position.stringNumber)
            entry.finger = match.index + 1;
    }
}

// Only audio-compatible positions get here. A contact near a fret can offset
// the low-position preference. If the same pitch is available on an open
// string, require evidence across the neck to outweigh a strong open prior.
double contactBonus(const FretContact& c, int stringNumber, int fret, double positionCost,
                    int stringCount, bool openPossible)
{
    if (fret == 0 || !(c.fret > 0 && c.fret <= fretSlotsPerString - 1 && c.confidence > 0
                      && c.confidence <= 1) || std::abs(fret - c.fret) > 2)
        return 0;
    const double support = c.confidence * std::exp(-0.5 * square((fret - c.fret) / 0.8));
    const double fretOnly = openPossible ? 2.5 : 4.0;
    double weight = 0, match = 0;
    if (c.stringNumber >= 1 && c.stringNumber <= stringCount && probability(c.stringConfidence)) {
        weight = c.stringConfidence;
        match = std::exp(-0.5 * square((stringNumber - c.stringNumber) / 0.65));
    }
    // A clearly identified stop can overcome the neural floor (~6.9 nats)
    // and a position change. Keep projected, uncertain string lanes weak.
    const auto precise = std::clamp((weight - .5) / .25, 0., 1.);
    const auto reward = std::lerp(4., 18., precise);
    return support * std::lerp(fretOnly + positionCost, match * (reward + positionCost), weight);
}

// Maximum-weight matching between chord notes and the four tracked fingers.
// Each tip contributes to at most one attack, even for a possible barre.
// Descending masks ensure that each note also uses at most one tip.
double chordBonus(std::span<const Candidate* const> selected)
{
    constexpr unsigned masks = 1u << FretContacts{}.size();
    std::array<double, masks> best{};
    for (const auto* note : selected) {
        for (unsigned mask = masks - 1; mask > 0; --mask) {
            for (unsigned bits = mask; bits; bits &= bits - 1) {
                const auto finger = std::countr_zero(bits);
                best[mask] = std::max(best[mask], best[mask ^ (1u << finger)] + note->bonuses[finger]);
            }
        }
    }
    return best.back();
}

double pitchErrorCents(double log2Hz, const PositionModel& model)
{
    return 1200.0 * (log2Hz - model.log2Hz);
}

bool matchesPitch(double cents, const SolverOptions& options)
{
    return std::abs(cents) <= options.pitchToleranceCents + 1e-9;
}

bool inChordGroup(double groupOnset, double noteOnset, const SolverOptions& options)
{
    return noteOnset - groupOnset <= options.chordOnsetToleranceSec;
}

struct VoicingMask {
    unsigned strings = 0;
    unsigned frets = 0;
};

std::optional<VoicingMask> tryAddSlot(VoicingMask mask, int slot,
                                      const Fretboard& board, const SolverOptions& options)
{
    const int string = slot / fretSlotsPerString;
    const int fret = slot % fretSlotsPerString;
    const unsigned stringBit = 1u << string;
    if ((mask.strings & stringBit) != 0)
        return std::nullopt;
    const unsigned nextFrets = mask.frets | (fret == 0 ? 0u : 1u << fret);
    if (nextFrets != 0) {
        const auto low = std::countr_zero(nextFrets);
        const auto high = std::bit_width(nextFrets) - 1;
        if (std::popcount(nextFrets) > options.maxFrettingFingers
            || board.fretMm[high] - board.fretMm[low] > options.maxSpanMm)
            return std::nullopt;
    }
    return VoicingMask{mask.strings | stringBit, nextFrets};
}

std::vector<Candidate> makeCandidates(const NoteObservation& note, std::size_t index,
                                      const Fretboard& board, const SolverOptions& options)
{
    const double log2Hz = std::log2(note.pitchHz);
    const bool useB = note.fletcherB && *note.fletcherB > 0.0
        && note.cleanPartials >= options.minCleanPartialsForB
        && note.offsetSec - note.onsetSec >= options.minDurationForBSec;
    const double measuredLogB = useB ? std::log(*note.fletcherB) : 0.0;
    // A proportional error model with a residual floor for partial tracking.
    const double inverseSnr = std::pow(10.0, -std::clamp(note.snrDb, -20.0, 80.0) / 20.0);
    const double measuredStd = std::hypot(0.06, 2.0 * inverseSnr / std::sqrt(std::max(1, note.cleanPartials)));
    const auto penalty = [&](double standardizedError) {
        return std::min(0.5 * square(standardizedError), options.maxEvidencePenalty);
    };

    const bool useContacts = hasContacts(note);
    bool openPossible = false;
    if (useContacts) {
        for (int string = 0; string < board.stringCount; ++string)
            openPossible |= matchesPitch(pitchErrorCents(log2Hz, board.positions[string * fretSlotsPerString]), options);
    }
    std::vector<Candidate> candidates;
    for (int string = 0; string < board.stringCount; ++string) {
        for (int fret = 0; fret <= options.maxFret; ++fret) {
            const int slot = string * fretSlotsPerString + fret;
            const auto& model = board.positions[slot];
            const double cents = pitchErrorCents(log2Hz, model);
            if (!matchesPitch(cents, options))
                continue;

            double cost = options.pitchWeight * penalty(cents / options.pitchSigmaCents);
            if (note.fretPrior) {
                // The prior's normalization is a constant for this observation.
                cost -= options.neuralWeight * std::log(std::max<double>((*note.fretPrior)[slot], options.neuralFloor));
            }
            if (useB && model.logB) {
                const double sigma = std::hypot(model.logBStd, measuredStd);
                cost += options.inharmonicityWeight * penalty((measuredLogB - *model.logB) / sigma);
            }

            double timbreDistance = 0.0;
            if (note.spectralTiltDbPerOct)
                timbreDistance += square((*note.spectralTiltDbPerOct - model.tilt) / options.timbreTiltStdDbPerOct);
            if (note.attackHfRatioDb)
                timbreDistance += square((*note.attackHfRatioDb - model.attack) / options.timbreAttackStdDb);
            // Calibration stores positive damping; observations carry a signed dB slope.
            if (note.decayDbPerS && model.decay)
                timbreDistance += square((*note.decayDbPerS + *model.decay) / options.timbreDecayStdDbPerS);
            cost += options.timbreWeight * penalty(std::sqrt(timbreDistance) / model.timbreStdScale);

            // A bent string normally needs a fretted anchor. Keep the
            // open candidate available for the lowest notes on the guitar.
            if (note.bendSemitones > 0 && fret == 0)
                cost += 6.0;

            double positionCost = 0;
            if (options.style == PlayerStyle::Balanced)
                positionCost = 0.06 * fret;
            if (options.style == PlayerStyle::OpenPosition)
                positionCost = 0.08 * fret + 0.28 * std::max(0, fret - 4);
            const auto& hand = note.hand;
            if (!useContacts && hand.confidence > 0 && probability(hand.confidence) && nonnegative(hand.centre)
                && hand.centre <= fretSlotsPerString - 1) {
                // A hand spans several frets. Blend away the generic low-fret
                // preference only near it. Even a perfect match is worth at
                // most 2.5 nats over neutral, so strong audio can win.
                const double support = hand.confidence * std::exp(-0.5 * square((fret - hand.centre) / 2.0));
                positionCost -= support * (positionCost + 2.5);
            }
            cost += positionCost;
            candidates.push_back({slot, -cost});
            if (useContacts) {
                auto& candidate = candidates.back();
                for (std::size_t i = 0; i < hand.contacts.size(); ++i) {
                    if (behindStop(hand.contacts[i], hand.contacts, board.stringCount)) continue;
                    candidate.bonuses[i] = contactBonus(hand.contacts[i], string + 1, fret, positionCost,
                                                        board.stringCount, openPossible);
                }
            }
        }
    }

    if (candidates.empty())
        throw FretboardSolverError(ErrorCode::UnplayablePitch, index, "No string and fret match the note pitch");
    return candidates;
}

struct Voicing {
    std::array<int, stringSlots> slots{};
    double score = 0.0;
    double meanString = 0.0;
};

struct Group {
    std::size_t first = 0;
    std::size_t size = 0;
    double onset = 0.0;
    double lastOffset = 0.0;
    std::vector<Voicing> voicings;
};

Group makeGroup(std::span<const NoteObservation> notes, std::size_t first,
                const Fretboard& board, const SolverOptions& options)
{
    Group group;
    group.first = first;
    group.onset = notes[first].onsetSec;
    while (first + group.size < notes.size()
           && inChordGroup(group.onset, notes[first + group.size].onsetSec, options)) {
        if (group.size == static_cast<std::size_t>(board.stringCount)) {
            throw FretboardSolverError(ErrorCode::TooManySimultaneousNotes, first,
                                       "Chord has more simultaneous notes than guitar strings");
        }
        group.lastOffset = std::max(group.lastOffset, notes[first + group.size].offsetSec);
        ++group.size;
    }

    std::array<std::vector<Candidate>, stringSlots> candidates;
    for (std::size_t i = 0; i < group.size; ++i)
        candidates[i] = makeCandidates(notes[first + i], first + i, board, options);

    const bool useContacts = std::ranges::any_of(notes.subspan(first, group.size), hasContacts);
    std::array<const Candidate*, stringSlots> selected{};
    Voicing current;
    const auto enumerate = [&](auto&& self, std::size_t i, VoicingMask mask,
                               double score, int stringSum) -> void {
        if (i == group.size) {
            if (group.voicings.size() == options.maxVoicingsPerGroup) {
                throw FretboardSolverError(ErrorCode::SearchLimitExceeded, first,
                                           "Chord exceeds maxVoicingsPerGroup");
            }
            current.score = score;
            if (useContacts)
                current.score += chordBonus({selected.data(), group.size});
            current.meanString = stringSum / static_cast<double>(group.size);
            group.voicings.push_back(current);
            return;
        }

        for (const auto& candidate : candidates[i]) {
            const auto next = tryAddSlot(mask, candidate.slot, board, options);
            if (!next)
                continue;
            current.slots[i] = candidate.slot;
            selected[i] = &candidate;
            self(self, i + 1, *next, score + candidate.score, stringSum + candidate.slot / fretSlotsPerString);
        }
    };
    enumerate(enumerate, 0, {}, 0.0, 0);
    if (group.voicings.empty())
        throw FretboardSolverError(ErrorCode::NoLegalVoicing, first, "No legal fingering for the chord");
    return group;
}

struct Stop {
    std::size_t note = noNote;
    int fret = 0;

    bool operator==(const Stop&) const = default;
};

struct Hand {
    std::array<Stop, stringSlots> strings{};
    double anchorMm = 0.0;
    double anchorOnset = -1.0;

    bool operator==(const Hand&) const = default;
};

struct HandHash {
    std::size_t operator()(const Hand& hand) const
    {
        std::size_t hash = 0;
        const auto mix = [&hash](auto value) {
            hash ^= std::hash<decltype(value)>{}(value) + 0x9e3779b9U + (hash << 6) + (hash >> 2);
        };
        for (const auto& stop : hand.strings) {
            mix(stop.note);
            mix(stop.fret);
        }
        mix(hand.anchorMm);
        mix(hand.anchorOnset);
        return hash;
    }
};

struct Transition {
    Hand hand;
    double score;
};

class Lattice {
public:
    Lattice(std::span<const NoteObservation> notes, const GuitarProfile& profile, const SolverOptions& options)
        : notes(notes), options(options), board(makeFretboard(profile, options))
    {}

    Group groupAt(std::size_t first) const { return makeGroup(notes, first, board, options); }

    // A microphone can hear a decay long after the finger moved. The path
    // scores allow that overlap, but the tab and MIDI must be playable at
    // every attack. Keep the newest stops first, including strummed chords.
    void releaseIncompatibleStops(std::vector<TranscribedNote>& result) const
    {
        std::array<TranscribedNote*, stringSlots> held{};
        std::size_t count = 0;
        for (auto& current : result) {
            const auto onset = current.note.onsetSec;
            VoicingMask mask;
            const auto keep = [&](const Fingering& p) {
                const int slot = (p.stringNumber - 1) * fretSlotsPerString + p.fret;
                const auto added = tryAddSlot(mask, slot, board, options);
                if (added)
                    mask = *added;
                return added.has_value();
            };
            keep(current.position);
            std::size_t retained = 0;
            for (std::size_t i = 0; i < count; ++i) {
                auto* prior = held[i];
                if (prior->note.offsetSec <= onset)
                    continue;
                if (keep(prior->position))
                    held[retained++] = prior;
                else
                    prior->note.offsetSec = onset;
            }
            // One slot is always available since the new note owns its string.
            for (auto i = retained; i > 0; --i)
                held[i] = held[i - 1];
            held[0] = &current;
            count = retained + 1;
        }
    }

    bool startsPhrase(double lastOffset, double onset) const
    {
        return options.phraseRestSec > 0.0 && onset - lastOffset > options.phraseRestSec;
    }

    Transition advance(const Hand& hand, const Group* previous, const Group& group, const Voicing& voicing) const
    {
        Transition next{hand, voicing.score};
        double previousStringSum = 0.0;
        for (int string = 0; string < board.stringCount; ++string) {
            auto& active = next.hand.strings[string];
            if (active.note == noNote)
                continue;
            if (previous && active.note >= previous->first)
                previousStringSum += string;
            if (notes[active.note].offsetSec - group.onset <= options.sustainOverlapToleranceSec)
                active = {};
        }

        for (std::size_t i = 0; i < group.size; ++i) {
            const int string = voicing.slots[i] / fretSlotsPerString;
            const int fret = voicing.slots[i] % fretSlotsPerString;
            const std::size_t note = group.first + i;
            auto& active = next.hand.strings[string];
            const auto lastNote = hand.strings[string].note;
            if (active.note != noNote
                && notes[active.note].offsetSec - notes[note].onsetSec > options.sustainOverlapToleranceSec)
                next.score -= options.sustainConflictPenalty;
            if (notes[note].legato && previous && lastNote != noNote
                && (lastNote >= previous->first || active.note != noNote))
                next.score += options.legatoBonus;
            // Inspect the incoming hand, before expired stops are removed.
            // Two adjacent attacks with the same pitch often share one stop.
            if (lastNote != noNote && hand.strings[string].fret == fret
                && std::abs(notes[lastNote].offsetSec - notes[note].onsetSec) < 0.050)
                next.score += options.restrikeBonus;
            active = {note, fret};
        }

        double minFretMm = std::numeric_limits<double>::infinity();
        double maxFretMm = 0.0;
        double sumFretMm = 0.0;
        int fretted = 0;
        for (const auto& active : next.hand.strings) {
            if (active.fret == 0)
                continue;
            const double fretMm = board.fretMm[active.fret];
            minFretMm = std::min(minFretMm, fretMm);
            maxFretMm = std::max(maxFretMm, fretMm);
            ++fretted;
            // Track the mean incrementally to avoid overflow for custom scale lengths.
            sumFretMm += (fretMm - sumFretMm) / fretted;
        }
        if (fretted > 0) {
            const double span = (maxFretMm - minFretMm) / options.maxSpanMm;
            next.score -= options.spanWeight * square(std::min(1.0, span));
            if (span > 1.0)
                next.score -= options.heldSpanOverflowPenalty * (span - 1.0);
            next.hand.anchorMm = sumFretMm;
            next.hand.anchorOnset = group.onset;
            if (hand.anchorOnset >= 0.0) {
                const double dt = std::max(0.08, group.onset - hand.anchorOnset);
                next.score -= options.shiftWeight * (std::abs(next.hand.anchorMm - hand.anchorMm) / std::pow(dt, 0.6))
                            * (options.style == PlayerStyle::BoxLead ? 1.5 : 1.0);
            }
        }
        if (previous)
            next.score -= options.stringCrossWeight * std::abs(voicing.meanString
                          - previousStringSum / static_cast<double>(previous->size));

        next.score /= options.posteriorTemperature;
        if (!std::isfinite(next.score))
            throw FretboardSolverError(ErrorCode::InvalidOptions, group.first, "Solver score exceeds numeric range");
        return next;
    }

    std::span<const NoteObservation> notes;
    const SolverOptions& options;

private:
    Fretboard board;
};

struct VoicingMass {
    using Slots = std::array<double, kFretSlots>;
    std::array<Slots, stringSlots> scores;
    double total = logZero;

    VoicingMass()
    {
        for (auto& row : scores)
            row.fill(logZero);
    }

    void add(const Group& group, std::size_t voicing, double logMass)
    {
        total = logAdd(total, logMass);
        for (std::size_t i = 0; i < group.size; ++i) {
            auto& value = scores[i][group.voicings[voicing].slots[i]];
            value = logAdd(value, logMass);
        }
    }

    void write(const Group& group, std::size_t chosenVoicing, std::size_t maxAlternatives,
               std::vector<TranscribedNote>& result) const
    {
        for (std::size_t i = 0; i < group.size; ++i) {
            const auto fingering = [&](int slot) {
                return Fingering{slot / fretSlotsPerString + 1, slot % fretSlotsPerString,
                                 std::min(1.0, std::exp(scores[i][slot] - total))};
            };
            const int chosen = group.voicings[chosenVoicing].slots[i];
            auto& note = result[group.first + i];
            note.position = fingering(chosen);

            std::vector<int> alternatives;
            for (int slot = 0; slot < kFretSlots; ++slot) {
                if (slot != chosen && scores[i][slot] != logZero)
                    alternatives.push_back(slot);
            }
            std::ranges::sort(alternatives, [&](int a, int b) {
                return scores[i][a] == scores[i][b] ? a < b : scores[i][a] > scores[i][b];
            });
            const auto count = std::min(maxAlternatives, alternatives.size());
            note.alternatives.reserve(count);
            for (std::size_t j = 0; j < count; ++j)
                note.alternatives.push_back(fingering(alternatives[j]));
        }
    }
};

struct Node {
    Hand hand;
    std::size_t voicing = 0;
    std::size_t parent = 0;
    double viterbi = logZero;
    double forward = logZero;
    double backward = logZero;
};

struct Layer {
    Group group;
    std::vector<Node> nodes;
};

using HandIndex = std::unordered_map<Hand, std::size_t, HandHash>;

Layer forwardLayer(const Lattice& lattice, const Layer* previous, Group group)
{
    Layer layer{std::move(group), {}};
    HandIndex indices;
    const Node root{Hand{}, 0, 0, 0.0, 0.0, 0.0};
    const std::span<const Node> parents = previous ? std::span<const Node>(previous->nodes) : std::span(&root, 1);
    const Group* previousGroup = previous ? &previous->group : nullptr;

    for (std::size_t from = 0; from < parents.size(); ++from) {
        const auto& parent = parents[from];
        for (std::size_t v = 0; v < layer.group.voicings.size(); ++v) {
            auto edge = lattice.advance(parent.hand, previousGroup, layer.group, layer.group.voicings[v]);
            const auto [index, inserted] = indices.try_emplace(edge.hand, layer.nodes.size());
            if (inserted) {
                if (layer.nodes.size() == lattice.options.maxStatesPerEvent) {
                    throw FretboardSolverError(ErrorCode::SearchLimitExceeded, layer.group.first,
                                               "Fretboard lattice exceeds maxStatesPerEvent");
                }
                layer.nodes.push_back(Node{std::move(edge.hand), v});
            }
            auto& dest = layer.nodes[index->second];
            dest.forward = logAdd(dest.forward, parent.forward + edge.score);
            const double score = parent.viterbi + edge.score;
            if (score > dest.viterbi) {
                dest.viterbi = score;
                dest.parent = from;
            }
        }
    }

    const auto bestViterbi = std::ranges::max_element(layer.nodes, {}, &Node::viterbi)->viterbi;
    const auto bestForward = std::ranges::max_element(layer.nodes, {}, &Node::forward)->forward;
    for (auto& node : layer.nodes) {
        node.viterbi -= bestViterbi;
        node.forward -= bestForward;
    }
    return layer;
}

void backwardLayer(const Lattice& lattice, Layer& previous, const Layer& next)
{
    // Recompute the same transitions to retain only states, rather than all edges.
    HandIndex indices;
    for (std::size_t i = 0; i < next.nodes.size(); ++i)
        indices.emplace(next.nodes[i].hand, i);

    for (auto& parent : previous.nodes) {
        for (const auto& voicing : next.group.voicings) {
            const auto edge = lattice.advance(parent.hand, &previous.group, next.group, voicing);
            parent.backward = logAdd(parent.backward, edge.score + next.nodes[indices.at(edge.hand)].backward);
        }
    }
    const auto bestBackward = std::ranges::max_element(previous.nodes, {}, &Node::backward)->backward;
    for (auto& node : previous.nodes)
        node.backward -= bestBackward;
}

void writePhrase(const Lattice& lattice, std::vector<Layer>& layers, std::vector<TranscribedNote>& result)
{
    for (auto& node : layers.back().nodes)
        node.backward = 0.0;
    const auto& lastNodes = layers.back().nodes;
    std::size_t chosen = static_cast<std::size_t>(
        std::ranges::max_element(lastNodes, {}, &Node::viterbi) - lastNodes.begin());

    for (std::size_t i = layers.size(); i > 0; --i) {
        const auto& layer = layers[i - 1];
        VoicingMass mass;
        for (const auto& node : layer.nodes)
            mass.add(layer.group, node.voicing, node.forward + node.backward);
        mass.write(layer.group, layer.nodes[chosen].voicing, lattice.options.maxAlternatives, result);
        chosen = layer.nodes[chosen].parent;
        if (i > 1)
            backwardLayer(lattice, layers[i - 2], layer);
    }
    layers.clear();
}

void solveOffline(const Lattice& lattice, std::vector<TranscribedNote>& result)
{
    std::vector<Layer> layers;
    double lastOffset = 0.0;
    for (std::size_t first = 0; first < lattice.notes.size();) {
        auto group = lattice.groupAt(first);
        if (!layers.empty() && lattice.startsPhrase(lastOffset, group.onset))
            writePhrase(lattice, layers, result);
        lastOffset = layers.empty() ? group.lastOffset : std::max(lastOffset, group.lastOffset);
        first += group.size;
        auto layer = forwardLayer(lattice, layers.empty() ? nullptr : &layers.back(), std::move(group));
        layers.push_back(std::move(layer));
    }
    writePhrase(lattice, layers, result);
}

struct BeamPath {
    Hand hand;
    double score = 0.0;
    std::deque<std::size_t> pendingVoicings;
};

void advanceBeam(const Lattice& lattice, std::vector<BeamPath>& beam, const Group* previous, const Group& group)
{
    struct Extension {
        Hand hand;
        double score;
        std::size_t parent;
        std::size_t voicing;
    };

    // Keep the worst retained extension at the head of the heap.
    const auto better = [](const Extension& a, const Extension& b) {
        if (a.score != b.score)
            return a.score > b.score;
        if (a.parent != b.parent)
            return a.parent < b.parent;
        return a.voicing < b.voicing;
    };
    std::vector<Extension> best;
    for (std::size_t parent = 0; parent < beam.size(); ++parent) {
        for (std::size_t v = 0; v < group.voicings.size(); ++v) {
            auto edge = lattice.advance(beam[parent].hand, previous, group, group.voicings[v]);
            Extension extension{std::move(edge.hand), beam[parent].score + edge.score, parent, v};
            if (best.size() == lattice.options.beamWidth) {
                if (!better(extension, best.front()))
                    continue;
                std::pop_heap(best.begin(), best.end(), better);
                best.pop_back();
            }
            best.push_back(std::move(extension));
            std::push_heap(best.begin(), best.end(), better);
        }
    }
    std::sort_heap(best.begin(), best.end(), better);

    std::vector<BeamPath> next;
    next.reserve(best.size());
    for (auto& extension : best) {
        auto pending = beam[extension.parent].pendingVoicings;
        pending.push_back(extension.voicing);
        next.push_back({std::move(extension.hand), extension.score - best.front().score, std::move(pending)});
    }
    beam = std::move(next);
}

void commitOldest(const Lattice& lattice, std::vector<BeamPath>& beam, std::deque<Group>& pending,
                  std::vector<TranscribedNote>& result)
{
    const auto chosen = beam.front().pendingVoicings.front();
    VoicingMass mass;
    for (const auto& path : beam)
        mass.add(pending.front(), path.pendingVoicings.front(), path.score);
    mass.write(pending.front(), chosen, lattice.options.maxAlternatives, result);

    // Future commits must agree with the positions already emitted.
    std::erase_if(beam, [chosen](const auto& path) { return path.pendingVoicings.front() != chosen; });
    for (auto& path : beam)
        path.pendingVoicings.pop_front();
    pending.pop_front();
}

void solveLive(const Lattice& lattice, std::vector<TranscribedNote>& result)
{
    std::vector<BeamPath> beam(1);
    std::deque<Group> pending;
    std::optional<Group> previous;
    double lastOffset = 0.0;

    for (std::size_t first = 0; first < lattice.notes.size();) {
        auto group = lattice.groupAt(first);
        first += group.size;
        const bool newPhrase = previous && lattice.startsPhrase(lastOffset, group.onset);
        while (!pending.empty() && (newPhrase
               || group.onset - pending.front().onset > lattice.options.liveLookaheadSec))
            commitOldest(lattice, beam, pending, result);
        if (newPhrase) {
            beam.assign(1, BeamPath{});
            previous.reset();
        }
        lastOffset = previous ? std::max(lastOffset, group.lastOffset) : group.lastOffset;
        advanceBeam(lattice, beam, previous ? &*previous : nullptr, group);
        previous = Group{group.first, group.size, group.onset, group.lastOffset, {}};
        pending.push_back(std::move(group));

        while (!pending.empty()
               && (pending.size() > static_cast<std::size_t>(lattice.options.liveLookaheadEvents)
                   || previous->onset - pending.front().onset >= lattice.options.liveLookaheadSec))
            commitOldest(lattice, beam, pending, result);
    }
    while (!pending.empty())
        commitOldest(lattice, beam, pending, result);
}

struct PlayableNote {
    std::size_t origIndex = 0;
    double support = 0.0;
    unsigned stringMask = 0;
    std::vector<int> slots;
};

template <typename Compare>
void insertionSort(std::span<std::size_t> values, Compare comp)
{
    for (std::size_t i = 1; i < values.size(); ++i) {
        const std::size_t key = values[i];
        std::size_t j = i;
        while (j > 0 && comp(key, values[j - 1])) {
            values[j] = values[j - 1];
            --j;
        }
        values[j] = key;
    }
}

bool hasLegalVoicing(std::span<const std::size_t> group, std::span<const PlayableNote> playable,
                     const Fretboard& board, const SolverOptions& options)
{
    if (group.size() > static_cast<std::size_t>(board.stringCount) || group.size() > stringSlots)
        return false;
    if (group.size() <= 1)
        return true;

    std::array<std::size_t, stringSlots> order{};
    unsigned unionStrings = 0;
    for (std::size_t i = 0; i < group.size(); ++i) {
        order[i] = group[i];
        unionStrings |= playable[group[i]].stringMask;
    }
    if (std::popcount(unionStrings) < static_cast<int>(group.size()))
        return false;

    insertionSort(std::span(order.data(), group.size()), [&](std::size_t a, std::size_t b) {
        return playable[a].slots.size() < playable[b].slots.size();
    });

    std::array<unsigned, stringSlots + 1> suffixStrings{};
    for (std::size_t i = group.size(); i > 0; --i)
        suffixStrings[i - 1] = suffixStrings[i] | playable[order[i - 1]].stringMask;

    const unsigned allStrings = (1u << board.stringCount) - 1u;
    const auto search = [&](auto&& self, std::size_t i, VoicingMask mask) -> bool {
        if (i == group.size())
            return true;
        const unsigned available = suffixStrings[i] & (allStrings & ~mask.strings);
        if (std::popcount(available) < static_cast<int>(group.size() - i))
            return false;
        for (const int slot : playable[order[i]].slots) {
            const auto next = tryAddSlot(mask, slot, board, options);
            if (next && self(self, i + 1, *next))
                return true;
        }
        return false;
    };
    return search(search, 0, {});
}

std::vector<std::size_t> selectBestSubset(std::span<const std::size_t> group,
                                          std::span<const PlayableNote> playable,
                                          const Fretboard& board, const SolverOptions& options)
{
    std::vector<std::size_t> ranked(group.begin(), group.end());
    std::ranges::sort(ranked, [&](std::size_t a, std::size_t b) {
        if (playable[a].support != playable[b].support)
            return playable[a].support > playable[b].support;
        return playable[a].origIndex < playable[b].origIndex;
    });

    // At most popcount(stringMask) notes sharing the exact same candidate slot
    // set can ever sound together in one legal voicing; weaker copies are
    // strictly dominated.
    struct SlotsHash {
        std::size_t operator()(const std::vector<int>& slots) const noexcept
        {
            std::size_t h = slots.size();
            for (const int slot : slots)
                h ^= static_cast<std::size_t>(slot) + 0x9e3779b9U + (h << 6) + (h >> 2);
            return h;
        }
    };
    std::unordered_map<std::vector<int>, int, SlotsHash> slotSetCounts;
    std::vector<std::size_t> candidates;
    candidates.reserve(ranked.size());
    for (const std::size_t idx : ranked) {
        const int limit = std::popcount(playable[idx].stringMask);
        auto& count = slotSetCounts[playable[idx].slots];
        if (count < limit) {
            ++count;
            candidates.push_back(idx);
        }
    }

    double bestScore = -1.0;
    std::vector<std::size_t> bestSubset;
    const auto consider = [&](double score, std::span<const std::size_t> subset) {
        if (subset.empty())
            return;
        std::array<std::size_t, stringSlots> sorted{};
        const std::size_t n = std::min(subset.size(), sorted.size());
        for (std::size_t i = 0; i < n; ++i)
            sorted[i] = subset[i];
        insertionSort(std::span(sorted.data(), n), std::less<>{});
        const bool better = [&] {
            if (bestSubset.empty())
                return true;
            if (std::abs(score - bestScore) > 1e-12)
                return score > bestScore;
            if (n != bestSubset.size())
                return n > bestSubset.size();
            for (std::size_t i = 0; i < n; ++i) {
                if (sorted[i] != bestSubset[i])
                    return sorted[i] < bestSubset[i];
            }
            return false;
        }();
        if (better) {
            bestScore = score;
            bestSubset.resize(n);
            for (std::size_t i = 0; i < n; ++i)
                bestSubset[i] = sorted[i];
        }
    };

    const int maxStrings = std::min(board.stringCount, stringSlots);
    // Seed with deterministic fret-window greedy passes so even dense groups
    // start near-optimal before bounded exact branch-and-bound runs.
    const auto runGreedy = [&](int minFret, int maxFret) {
        VoicingMask mask{};
        double score = 0.0;
        std::array<std::size_t, stringSlots> chosen{};
        std::size_t count = 0;
        for (const std::size_t idx : candidates) {
            if (static_cast<int>(count) == maxStrings)
                break;
            int bestSlot = -1;
            VoicingMask bestNext{};
            int bestRank = 3;
            double bestSpan = std::numeric_limits<double>::infinity();
            for (const int slot : playable[idx].slots) {
                const int fret = slot % fretSlotsPerString;
                if (fret != 0 && (fret < minFret || fret > maxFret))
                    continue;
                const auto next = tryAddSlot(mask, slot, board, options);
                if (!next)
                    continue;
                const int rank = fret == 0 ? 0 : ((mask.frets & (1u << fret)) != 0 ? 1 : 2);
                double span = 0.0;
                if (next->frets != 0) {
                    const auto low = std::countr_zero(next->frets);
                    const auto high = std::bit_width(next->frets) - 1;
                    span = board.fretMm[high] - board.fretMm[low];
                }
                if (bestSlot < 0 || rank < bestRank || (rank == bestRank && span < bestSpan)) {
                    bestSlot = slot;
                    bestNext = *next;
                    bestRank = rank;
                    bestSpan = span;
                }
            }
            if (bestSlot >= 0) {
                mask = bestNext;
                score += playable[idx].support;
                chosen[count++] = idx;
            }
        }
        consider(score, std::span(chosen.data(), count));
    };

    runGreedy(0, 0);
    runGreedy(1, options.maxFret);
    unsigned presentFrets = 0;
    for (const std::size_t idx : candidates) {
        for (const int slot : playable[idx].slots) {
            const int fret = slot % fretSlotsPerString;
            if (fret > 0)
                presentFrets |= 1u << fret;
        }
    }
    for (int lowFret = 1; lowFret <= options.maxFret; ++lowFret) {
        if ((presentFrets & (1u << lowFret)) == 0)
            continue;
        int highFret = lowFret;
        while (highFret < options.maxFret
               && board.fretMm[highFret + 1] - board.fretMm[lowFret] <= options.maxSpanMm)
            ++highFret;
        runGreedy(lowFret, highFret);
    }

    constexpr std::size_t kMaxSubsetSearchNodes = 16384;
    std::size_t visitedNodes = 0;
    std::array<std::size_t, stringSlots> current{};

    const auto dfs = [&](auto&& self, std::size_t idx, VoicingMask mask,
                         double score, std::size_t count) -> void {
        if (visitedNodes >= kMaxSubsetSearchNodes)
            return;
        ++visitedNodes;

        const int remStrings = maxStrings - static_cast<int>(count);
        if (remStrings <= 0 || idx == candidates.size()) {
            consider(score, std::span(current.data(), count));
            return;
        }

        std::size_t firstCompat = candidates.size();
        double maxAdd = 0.0;
        int maxMore = 0;
        std::array<std::size_t, stringSlots> smallestCompat{};
        std::size_t j = idx;
        for (; j < candidates.size() && maxMore < remStrings; ++j) {
            const std::size_t cIdx = candidates[j];
            if ((playable[cIdx].stringMask & ~mask.strings) == 0)
                continue;
            bool compat = false;
            for (const int slot : playable[cIdx].slots) {
                if (tryAddSlot(mask, slot, board, options)) {
                    compat = true;
                    break;
                }
            }
            if (!compat)
                continue;
            if (firstCompat == candidates.size())
                firstCompat = j;
            maxAdd += playable[cIdx].support;
            smallestCompat[static_cast<std::size_t>(maxMore)] = cIdx;
            ++maxMore;
        }

        if (maxMore == 0) {
            consider(score, std::span(current.data(), count));
            return;
        }

        const double upperScore = score + maxAdd;
        if (upperScore < bestScore - 1e-12)
            return;
        if (std::abs(upperScore - bestScore) <= 1e-12) {
            const std::size_t upperCount = count + static_cast<std::size_t>(maxMore);
            if (upperCount < bestSubset.size())
                return;
            if (upperCount == bestSubset.size()) {
                const auto more = static_cast<std::size_t>(maxMore);
                for (; j < candidates.size(); ++j) {
                    const std::size_t cIdx = candidates[j];
                    if ((playable[cIdx].stringMask & ~mask.strings) == 0)
                        continue;
                    std::size_t worst = 0;
                    for (std::size_t k = 1; k < more; ++k) {
                        if (smallestCompat[k] > smallestCompat[worst])
                            worst = k;
                    }
                    if (cIdx >= smallestCompat[worst])
                        continue;
                    for (const int slot : playable[cIdx].slots) {
                        if (tryAddSlot(mask, slot, board, options)) {
                            smallestCompat[worst] = cIdx;
                            break;
                        }
                    }
                }
                std::array<std::size_t, stringSlots> minLex{};
                for (std::size_t k = 0; k < count; ++k)
                    minLex[k] = current[k];
                for (std::size_t k = 0; k < more; ++k)
                    minLex[count + k] = smallestCompat[k];
                insertionSort(std::span(minLex.data(), upperCount), std::less<>{});
                bool canBeatLex = false;
                for (std::size_t k = 0; k < upperCount; ++k) {
                    if (minLex[k] != bestSubset[k]) {
                        canBeatLex = minLex[k] < bestSubset[k];
                        break;
                    }
                }
                if (!canBeatLex)
                    return;
            }
        }

        const std::size_t cIdx = candidates[firstCompat];
        current[count] = cIdx;
        for (const int slot : playable[cIdx].slots) {
            const auto next = tryAddSlot(mask, slot, board, options);
            if (!next)
                continue;
            self(self, firstCompat + 1, *next, score + playable[cIdx].support, count + 1);
            if (visitedNodes >= kMaxSubsetSearchNodes)
                return;
        }
        self(self, firstCompat + 1, mask, score, count);
    };
    dfs(dfs, 0, {}, 0.0, 0);
    return bestSubset;
}

} // namespace

FretboardSolverError::FretboardSolverError(Code code, std::optional<std::size_t> noteIndex, const std::string& message)
    : std::invalid_argument(noteIndex ? message + " (note " + std::to_string(*noteIndex) + ")" : message),
      code_(code), noteIndex_(noteIndex)
{}

std::vector<TranscribedNote> solveFretboard(std::span<const NoteObservation> notes,
                                           const GuitarProfile& profile, const SolverOptions& options)
{
    validateOptions(options);
    const Lattice lattice(notes, profile, options);
    validateNotes(notes);
    std::vector<TranscribedNote> result;
    result.reserve(notes.size());
    for (const auto& note : notes)
        result.push_back({note, {}, {}});
    if (!result.empty()) {
        if (options.mode == SolverMode::Offline)
            solveOffline(lattice, result);
        else
            solveLive(lattice, result);
        lattice.releaseIncompatibleStops(result);
        for (std::size_t i = 0, end; i < result.size(); i = end) {
            end = i + 1;
            while (end < result.size() && inChordGroup(notes[i].onsetSec, notes[end].onsetSec, options))
                ++end;
            assignFingers(std::span(result).subspan(i, end - i), profile.instrument.stringCount);
        }
    }
    return result;
}

std::vector<NoteObservation> selectPlayableNotes(std::span<const NoteObservation> notes,
                                                 const GuitarProfile& profile,
                                                 const SolverOptions& options)
{
    validateOptions(options);
    const Fretboard board = makeFretboard(profile, options);
    validateNotes(notes);
    if (notes.empty())
        return {};

    std::vector<PlayableNote> playable;
    playable.reserve(notes.size());
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const auto& note = notes[i];
        const double log2Hz = std::log2(note.pitchHz);
        PlayableNote entry;
        entry.origIndex = i;
        for (int string = 0; string < board.stringCount; ++string) {
            for (int fret = 0; fret <= options.maxFret; ++fret) {
                const int slot = string * fretSlotsPerString + fret;
                if (!matchesPitch(pitchErrorCents(log2Hz, board.positions[slot]), options))
                    continue;
                if (!tryAddSlot({}, slot, board, options))
                    continue;
                entry.slots.push_back(slot);
                entry.stringMask |= 1u << string;
            }
        }
        if (entry.slots.empty())
            continue;

        const double duration = note.offsetSec - note.onsetSec;
        const double durationScore = 1.0 / (1.0 + 0.15 / duration);
        entry.support = 0.1 + note.velocity + 0.6 * durationScore;
        if (note.fretPrior) {
            double bestPrior = 0.0;
            for (const int slot : entry.slots)
                bestPrior = std::max<double>(bestPrior, (*note.fretPrior)[slot]);
            entry.support += bestPrior;
        }
        playable.push_back(std::move(entry));
    }

    std::vector<NoteObservation> selected;
    selected.reserve(playable.size());
    std::vector<std::size_t> window;
    std::size_t nextIdx = 0;

    while (!window.empty() || nextIdx < playable.size()) {
        if (window.empty())
            window.push_back(nextIdx++);
        const double anchorOnset = notes[playable[window.front()].origIndex].onsetSec;
        while (nextIdx < playable.size()
               && inChordGroup(anchorOnset, notes[playable[nextIdx].origIndex].onsetSec, options)) {
            window.push_back(nextIdx++);
        }

        if (hasLegalVoicing(window, playable, board, options)) {
            for (const std::size_t idx : window)
                selected.push_back(notes[playable[idx].origIndex]);
            window.clear();
            continue;
        }

        auto kept = selectBestSubset(window, playable, board, options);
        const double newAnchorOnset = notes[playable[kept.front()].origIndex].onsetSec;
        if (newAnchorOnset == anchorOnset) {
            for (const std::size_t idx : kept)
                selected.push_back(notes[playable[idx].origIndex]);
            window.clear();
        } else {
            window = std::move(kept);
        }
    }
    return selected;
}

} // namespace choralim::core
