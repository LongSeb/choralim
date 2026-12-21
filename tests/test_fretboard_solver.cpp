// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/fretboard_solver.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <limits>

namespace cc = choralim::core;
using Catch::Approx;

namespace {

cc::NoteObservation noteAt(double midi, double onset = 0.0, double duration = 0.1)
{
    cc::NoteObservation note;
    note.pitchHz = cc::Tuning::midiToHz(midi);
    note.onsetSec = onset;
    note.offsetSec = onset + duration;
    note.velocity = 0.5;
    return note;
}

cc::SolverOptions twoE4Positions()
{
    cc::SolverOptions options;
    options.maxFret = 5;
    options.style = cc::PlayerStyle::BoxLead;
    options.shiftWeight = 0.0;
    options.stringCrossWeight = 0.0;
    options.pitchWeight = 0.0;
    return options;
}

void prefer(cc::NoteObservation& note, int string, int fret)
{
    note.fretPrior.emplace();
    note.fretPrior->fill(0.05f);
    (*note.fretPrior)[(string - 1) * 25 + fret] = 1.0f;
}

void checkError(std::span<const cc::NoteObservation> notes, const cc::GuitarProfile& profile,
                const cc::SolverOptions& options, cc::FretboardSolverError::Code code,
                std::optional<std::size_t> index)
{
    try {
        static_cast<void>(cc::solveFretboard(notes, profile, options));
        FAIL("Expected a fretboard solver error");
    } catch (const cc::FretboardSolverError& error) {
        CHECK(error.code() == code);
        CHECK(error.noteIndex() == index);
    }
}

void checkSelectError(std::span<const cc::NoteObservation> notes, const cc::GuitarProfile& profile,
                      const cc::SolverOptions& options, cc::FretboardSolverError::Code code,
                      std::optional<std::size_t> index)
{
    try {
        static_cast<void>(cc::selectPlayableNotes(notes, profile, options));
        FAIL("Expected a fretboard solver error from selectPlayableNotes");
    } catch (const cc::FretboardSolverError& error) {
        CHECK(error.code() == code);
        CHECK(error.noteIndex() == index);
    }
}

} // namespace

TEST_CASE("Immediate re-strikes favour the same fingering without binding separate phrases", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    std::array notes{noteAt(64), noteAt(64, 0.1)};
    prefer(notes[0], 2, 5);
    prefer(notes[1], 1, 0);
    (*notes[1].fretPrior)[30] = 0.7f;
    CHECK(cc::solveFretboard(notes, profile, options)[1].position.stringNumber == 1);
    options.restrikeBonus = 1;
    const auto repeated = cc::solveFretboard(notes, profile, options);
    REQUIRE(repeated.size() == 2);
    CHECK(repeated[0].position.stringNumber == 2);
    CHECK(repeated[1].position.stringNumber == 2);
    CHECK(repeated[1].position.confidence < 1.0);
    notes[1].onsetSec = 0.6;
    notes[1].offsetSec = 0.7;
    CHECK(cc::solveFretboard(notes, profile, options)[1].position.stringNumber == 1);
    options.restrikeBonus = -1;
    checkError(notes, profile, options, cc::FretboardSolverError::Code::InvalidOptions, {});
}

TEST_CASE("Fretboard solver applies neural fret priors to same-pitch positions", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    std::array notes{noteAt(64)};

    const auto neutral = cc::solveFretboard(notes, profile, options);
    REQUIRE(neutral.size() == 1);
    CHECK(neutral[0].position.stringNumber == 1);
    CHECK(neutral[0].position.fret == 0);
    CHECK(neutral[0].position.confidence == Approx(0.5));
    REQUIRE(neutral[0].alternatives.size() == 1);
    CHECK(neutral[0].alternatives[0].stringNumber == 2);
    CHECK(neutral[0].alternatives[0].fret == 5);
    CHECK(neutral[0].alternatives[0].confidence == Approx(0.5));

    prefer(notes[0], 2, 5);
    options.posteriorTemperature = 2.0;
    const auto result = cc::solveFretboard(notes, profile, options);
    CHECK(result[0].position.stringNumber == 2);
    CHECK(result[0].position.fret == 5);
    CHECK(result[0].position.confidence == Approx(1.0 / (1.0 + std::sqrt(0.05))));
    REQUIRE(result[0].alternatives.size() == 1);
    CHECK(result[0].alternatives[0].stringNumber == 1);
    CHECK(result[0].position.confidence + result[0].alternatives[0].confidence == Approx(1.0));
}

TEST_CASE("Hand position nudges ambiguous stops but preserves decisive neural evidence",
          "[fretboard][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const auto options = twoE4Positions();
    std::array notes{noteAt(64)};
    const auto solve = [&] { return cc::solveFretboard(notes, profile, options).front(); };
    notes[0].hand = {5, 1};
    const auto centred = solve();
    REQUIRE(centred.position.stringNumber == 2);
    REQUIRE(centred.alternatives.size() == 1);
    CHECK(centred.alternatives[0].confidence > 0);
    notes[0].hand = {7, 1};
    const auto nearby = solve();
    CHECK(nearby.position.stringNumber == 2);
    CHECK(nearby.position.confidence < centred.position.confidence);
    notes[0].hand = {7, 0.6};
    CHECK(solve().position.confidence < nearby.position.confidence);

    prefer(notes[0], 1, 0);
    notes[0].hand = {5, 1};
    CHECK(solve().position.stringNumber == 1);
}

TEST_CASE("Finger and string evidence disambiguate E4 while preserving a supported open E",
          "[fretboard][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    options.maxFret = 9;
    std::array notes{noteAt(64)};
    auto& note = notes.front();
    const auto solve = [&] { return cc::solveFretboard(notes, profile, options).front().position; };
    prefer(note, 1, 0);
    note.hand = {5, 1};
    auto& fingers = note.hand.contacts;
    fingers[0] = {5, 1};
    CHECK(solve().stringNumber == 1);
    fingers[0] = {5, 1, 2.1, 0.9};
    CHECK(solve().stringNumber == 2);
    // The index is on D. The ring finger supplies the E4 on G.
    fingers[0] = {5, 1, 4, 1};
    fingers[2] = {9.1, 1, 2.9, 1};
    CHECK(solve().stringNumber == 3);
    CHECK(solve().fret == 9);
    // Even one sparse review can counter a strong low-position prior.
    fingers[2] = {9, .72, 3, .82};
    CHECK(solve().stringNumber == 3);
    fingers[2].stringConfidence = .45;
    CHECK(solve().stringNumber == 1);
    fingers[2].stringConfidence = 0;
    CHECK(solve().stringNumber == 1);
    fingers[2].stringConfidence = std::numeric_limits<double>::quiet_NaN();
    CHECK(solve().stringNumber == 1);
}

TEST_CASE("A single visible fingertip cannot explain both G3 and E4 in a chord",
          "[fretboard][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const auto options = twoE4Positions();
    std::array notes{noteAt(55), noteAt(64)};
    prefer(notes[0], 3, 0);
    prefer(notes[1], 1, 0);
    (*notes[0].fretPrior)[3 * 25 + 5] = 0.15f; // G3 at D5
    (*notes[1].fretPrior)[1 * 25 + 5] = 0.30f; // E4 at B5
    for (auto& note : notes)
        note.hand.contacts[0] = {5, 1};
    const auto one = cc::solveFretboard(notes, profile, options);
    REQUIRE(one.size() == 2);
    CHECK(one[0].position.fret == 0);
    CHECK(one[1].position.fret == 5);

    for (auto& note : notes)
        note.hand.contacts[1] = {5, 1};
    const auto two = cc::solveFretboard(notes, profile, options);
    REQUIRE(two.size() == 2);
    CHECK(two[0].position.fret == 5);
    CHECK(two[1].position.fret == 5);
}

TEST_CASE("Fretboard alternatives come from legal simultaneous voicings", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    std::array notes{noteAt(64), noteAt(65, 0.02)};
    // E4 on string 1 would prevent F4 from sounding in the same chord.
    prefer(notes[0], 1, 0);
    const auto unique = cc::solveFretboard(notes, profile, options);
    REQUIRE(unique.size() == 2);
    CHECK(unique[0].position.stringNumber == 2);
    CHECK(unique[0].position.fret == 5);
    CHECK(unique[1].position.stringNumber == 1);
    CHECK(unique[1].position.fret == 1);
    CHECK(unique[0].position.confidence == 1.0);
    CHECK(unique[0].alternatives.empty());

    notes[1] = noteAt(64, 0.02);
    prefer(notes[1], 2, 5);
    const auto unison = cc::solveFretboard(notes, profile, options);
    CHECK(unison[0].position.stringNumber == 1);
    CHECK(unison[1].position.stringNumber == 2);
    REQUIRE(unison[0].alternatives.size() == 1);
    CHECK(unison[0].alternatives[0].stringNumber == 2);
    CHECK(unison[0].position.confidence == Approx(1.0 / (1.0 + 0.05 * 0.05)));
}

TEST_CASE("Fretboard span and finger limits admit open strings and same-fret barres", "[fretboard]")
{
    using Code = cc::FretboardSolverError::Code;
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    options.maxFrettingFingers = 1;
    options.maxSpanMm = 1.0;
    const std::array barre{noteAt(65), noteAt(60), noteAt(40)};
    const auto result = cc::solveFretboard(barre, profile, options);
    REQUIRE(result.size() == 3);
    CHECK(result[0].position.fret == 1);
    CHECK(result[1].position.fret == 1);
    CHECK(result[2].position.fret == 0);

    const std::array stretch{noteAt(65), noteAt(62)};
    checkError(stretch, profile, options, Code::NoLegalVoicing, 0);
    options.maxSpanMm = 1000.0;
    checkError(stretch, profile, options, Code::NoLegalVoicing, 0);
    options.maxFrettingFingers = 2;
    CHECK(cc::solveFretboard(stretch, profile, options).size() == 2);
}

TEST_CASE("Fretboard solver accounts for held strings and ends re-struck notes", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    std::array notes{noteAt(64, 0, 0.8), noteAt(65, 0.2)};
    prefer(notes[0], 1, 0);

    const auto held = cc::solveFretboard(notes, profile, options);
    CHECK(held[0].position.stringNumber == 2);
    CHECK(held[0].note.offsetSec == 0.8);

    options.sustainConflictPenalty = 0.0;
    const auto reused = cc::solveFretboard(notes, profile, options);
    CHECK(reused[0].position.stringNumber == 1);
    CHECK(reused[1].position.stringNumber == 1);
    CHECK(reused[0].note.offsetSec == Approx(notes[1].onsetSec));
    CHECK(notes[0].offsetSec == 0.8);
}

TEST_CASE("Ringing tails release when the fretting hand leaves a position", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    // E2 rings open. F4 and D4 have unique fretted positions with maxFret 3.
    const std::array notes{noteAt(40, 0, 1), noteAt(65, 0, 0.8), noteAt(62, 0.2, 0.5)};
    for (const auto mode : {cc::SolverMode::Offline, cc::SolverMode::Live}) {
        cc::SolverOptions options;
        options.mode = mode;
        options.maxFret = 3;
        CHECK(cc::solveFretboard(notes, profile, options)[1].note.offsetSec == Approx(0.8));
        for (const bool restrictSpan : {true, false}) {
            options.maxSpanMm = restrictSpan ? 30 : 135;
            options.maxFrettingFingers = restrictSpan ? 4 : 1;
            const auto tab = cc::solveFretboard(notes, profile, options);
            REQUIRE(tab.size() == 3);
            CHECK(tab[0].note.offsetSec == Approx(1.0));
            CHECK(tab[1].note.offsetSec == Approx(0.2));
            CHECK(tab[2].note.offsetSec == Approx(0.7));
        }
    }
}

TEST_CASE("Fretboard solver uses exact tuning and measured calibrated pitch", "[fretboard]")
{
    auto tuning = cc::Tuning::fromPreset("drop-a-7");
    REQUIRE(tuning.setStringHz(7, 56.7));
    auto profile = cc::makeDefaultGuitarProfile(tuning);
    auto options = twoE4Positions();
    options.pitchToleranceCents = 1.0;
    std::array notes{noteAt(33)};
    notes[0].pitchHz = 56.7 * std::exp2(3.0 / 12.0);
    const auto custom = cc::solveFretboard(notes, profile, options);
    CHECK(custom[0].position.stringNumber == 7);
    CHECK(custom[0].position.fret == 3);

    profile.findString(7)->calibrated = true;
    profile.findString(7)->f0Hz = 57.0;
    notes[0].pitchHz = 57.0;
    const auto measured = cc::solveFretboard(notes, profile, options);
    CHECK(measured[0].position.stringNumber == 7);
    CHECK(measured[0].position.fret == 0);
}

TEST_CASE("Fretboard solver gates Fletcher evidence and scores calibrated timbre", "[fretboard]")
{
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    auto& highE = *profile.findString(1);
    auto& bString = *profile.findString(2);
    highE.calibrated = bString.calibrated = true;
    highE.fletcherB0 = 1e-5;
    bString.fletcherB0 = 4e-4;
    highE.logB0Std = bString.logB0Std = 0.1;
    std::array notes{noteAt(64)};
    notes[0].fletcherB = profile.predictFletcherB(2, 5);
    notes[0].snrDb = 45.0;
    notes[0].cleanPartials = 6;

    const auto bFit = cc::solveFretboard(notes, profile, options);
    CHECK(bFit[0].position.stringNumber == 2);
    CHECK(bFit[0].position.confidence > 0.99);

    notes[0].offsetSec = 0.02;
    CHECK(cc::solveFretboard(notes, profile, options)[0].position.confidence == Approx(0.5));
    notes[0].offsetSec = 0.1;
    notes[0].cleanPartials = 2;
    CHECK(cc::solveFretboard(notes, profile, options)[0].position.confidence == Approx(0.5));

    highE.attackHfRatioDb = -20.0;
    bString.attackHfRatioDb = -6.0;
    notes[0].attackHfRatioDb = -6.0;
    const auto timbre = cc::solveFretboard(notes, profile, options);
    CHECK(timbre[0].position.stringNumber == 2);
    CHECK(timbre[0].position.confidence > 0.99);

    highE.partialDecayDbPerS = {20.0, 20.0};
    bString.partialDecayDbPerS = {47.5, 47.5};
    notes[0].attackHfRatioDb.reset();
    notes[0].decayDbPerS = -50.0;
    const auto damping = cc::solveFretboard(notes, profile, options);
    CHECK(damping[0].position.stringNumber == 2);
    CHECK(damping[0].position.confidence > 0.99);
}

TEST_CASE("Fretboard backward pass marginalizes paths and resets across phrase rests", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    options.stringCrossWeight = std::log(3.0);
    std::array notes{noteAt(64), noteAt(40, 0.2)};

    const auto phrase = cc::solveFretboard(notes, profile, options);
    CHECK(phrase[0].position.stringNumber == 2);
    CHECK(phrase[0].position.confidence == Approx(0.75));
    REQUIRE(phrase[0].alternatives.size() == 1);
    CHECK(phrase[0].alternatives[0].confidence == Approx(0.25));
    // Both paths merge at the sole low E2 fingering.
    CHECK(phrase[1].position.stringNumber == 6);
    CHECK(phrase[1].position.confidence == Approx(1.0));
    CHECK(phrase[1].alternatives.empty());

    notes[1] = noteAt(40, 0.6);
    const auto separated = cc::solveFretboard(notes, profile, options);
    CHECK(separated[0].position.stringNumber == 1);
    CHECK(separated[0].position.confidence == Approx(0.5));
}

TEST_CASE("Fretboard forward pass sums all paths to each fingering", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    options.stringCrossWeight = std::log(3.0);
    std::array notes{noteAt(64), noteAt(64, 0.2)};
    notes[1].fretPrior.emplace();
    notes[1].fretPrior->fill(0.25f);
    (*notes[1].fretPrior)[0] = 1.0f;

    const auto result = cc::solveFretboard(notes, profile, options);
    CHECK(result[0].position.stringNumber == 1);
    CHECK(result[1].position.stringNumber == 1);
    CHECK(result[0].position.confidence == Approx(0.65));
    CHECK(result[1].position.confidence == Approx(0.8));
}

TEST_CASE("Fretboard live mode commits using only its finite lookahead", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    options.mode = cc::SolverMode::Live;
    options.stringCrossWeight = std::log(3.0);
    options.liveLookaheadEvents = 1;
    std::array notes{noteAt(64), noteAt(40, 0.2)};

    const auto withFuture = cc::solveFretboard(notes, profile, options);
    CHECK(withFuture[0].position.stringNumber == 2);
    CHECK(withFuture[0].position.confidence == Approx(0.75));
    CHECK(withFuture[1].position.confidence == Approx(1.0));

    options.liveLookaheadSec = 0.15;
    const auto pastTimeLimit = cc::solveFretboard(notes, profile, options);
    CHECK(pastTimeLimit[0].position.stringNumber == 1);
    CHECK(pastTimeLimit[0].position.confidence == Approx(0.5));

    options.liveLookaheadSec = 0.25;
    options.liveLookaheadEvents = 0;
    const auto noFuture = cc::solveFretboard(notes, profile, options);
    CHECK(noFuture[0].position.stringNumber == 1);
    CHECK(noFuture[0].position.confidence == Approx(0.5));
}

TEST_CASE("Fretboard solver orders and limits alternate string positions", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    cc::SolverOptions options;
    options.style = cc::PlayerStyle::BoxLead;
    options.pitchWeight = 0.0;
    std::array notes{noteAt(64)};
    const auto result = cc::solveFretboard(notes, profile, options);
    CHECK(result[0].position.confidence == Approx(1.0 / 6.0));
    REQUIRE(result[0].alternatives.size() == 3);
    for (std::size_t i = 0; i < result[0].alternatives.size(); ++i) {
        CHECK(result[0].alternatives[i].stringNumber == static_cast<int>(i) + 2);
        CHECK(result[0].alternatives[i].confidence == Approx(1.0 / 6.0));
    }
    options.maxAlternatives = 0;
    CHECK(cc::solveFretboard(notes, profile, options)[0].alternatives.empty());
}

TEST_CASE("Fretboard solver reports invalid input, impossible chords and search limits", "[fretboard]")
{
    using Code = cc::FretboardSolverError::Code;
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    CHECK(cc::solveFretboard({}, profile, options).empty());

    std::array notes{noteAt(40, 0.2), noteAt(40)};
    checkError(notes, profile, options, Code::UnsortedOnsets, 1);
    notes[0] = noteAt(40);
    checkError(notes, profile, options, Code::NoLegalVoicing, 0);
    notes[1] = noteAt(39);
    checkError(notes, profile, options, Code::UnplayablePitch, 1);
    notes[1].pitchHz = std::numeric_limits<double>::quiet_NaN();
    checkError(notes, profile, options, Code::InvalidNote, 1);

    const std::array crowded{noteAt(40), noteAt(45), noteAt(50), noteAt(55),
                             noteAt(59), noteAt(64), noteAt(65)};
    checkError(crowded, profile, options, Code::TooManySimultaneousNotes, 0);

    const std::array ambiguous{noteAt(64)};
    options.maxStatesPerEvent = 1;
    checkError(ambiguous, profile, options, Code::SearchLimitExceeded, 0);
    options.maxStatesPerEvent = 2;
    options.maxVoicingsPerGroup = 1;
    checkError(ambiguous, profile, options, Code::SearchLimitExceeded, 0);

    options.posteriorTemperature = 0.0;
    checkError({}, profile, options, Code::InvalidOptions, {});
    options.posteriorTemperature = 1.0;
    profile.strings.pop_back();
    checkError({}, profile, options, Code::InvalidProfile, {});
}

TEST_CASE("selectPlayableNotes preserves legal groups, skips unplayable pitches and keeps later notes", "[fretboard]")
{
    using Code = cc::FretboardSolverError::Code;
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const cc::SolverOptions options;

    // Legal chords and melodies are preserved verbatim.
    const std::array legal{
        noteAt(40, 0.00, 0.30), noteAt(45, 0.01, 0.30), noteAt(50, 0.02, 0.30),
        noteAt(55, 0.03, 0.30), noteAt(59, 0.04, 0.30), noteAt(64, 0.05, 0.30),
        noteAt(67, 0.40, 0.20),
    };
    const auto preserved = cc::selectPlayableNotes(legal, profile, options);
    REQUIRE(preserved.size() == legal.size());
    for (std::size_t i = 0; i < legal.size(); ++i) {
        CHECK(preserved[i].onsetSec == legal[i].onsetSec);
        CHECK(preserved[i].offsetSec == legal[i].offsetSec);
        CHECK(preserved[i].pitchHz == legal[i].pitchHz);
    }

    // An unplayable pitch and one impossible early chord must not lose later notes.
    auto weakE2 = noteAt(40, 0.10, 0.10);
    weakE2.velocity = 0.2;
    auto strongE2 = noteAt(40, 0.12, 0.30);
    strongE2.velocity = 0.85;
    const std::array take{
        noteAt(30, 0.00, 0.20), // below low E2 (unplayable)
        weakE2,
        strongE2,               // conflicts with weakE2 on string 6 fret 0
        noteAt(95, 0.30, 0.20), // above fret 24 (unplayable)
        noteAt(52, 0.50, 0.25),
        noteAt(59, 0.52, 0.25),
        noteAt(64, 0.80, 0.30),
    };
    checkError(take, profile, options, Code::UnplayablePitch, 0);

    const auto selected = cc::selectPlayableNotes(take, profile, options);
    REQUIRE(selected.size() == 4);
    CHECK(selected[0].onsetSec == Approx(0.12));
    CHECK(selected[0].velocity == Approx(0.85));
    CHECK(selected[1].onsetSec == Approx(0.50));
    CHECK(selected[2].onsetSec == Approx(0.52));
    CHECK(selected[3].onsetSec == Approx(0.80));
    CHECK(cc::solveFretboard(selected, profile, options).size() == 4);

    // maxFrettingFingers == 0 allows only open strings; fretted-only notes are skipped.
    auto openOnly = options;
    openOnly.maxFrettingFingers = 0;
    const std::array openAndFretted{noteAt(41, 0.0), noteAt(40, 0.2)};
    const auto openFiltered = cc::selectPlayableNotes(openAndFretted, profile, openOnly);
    REQUIRE(openFiltered.size() == 1);
    CHECK(openFiltered[0].pitchHz == Approx(cc::Tuning::midiToHz(40)));
    CHECK(cc::solveFretboard(openFiltered, profile, openOnly).size() == 1);
}

TEST_CASE("selectPlayableNotes ranks conflicts by amplitude, duration, neural prior and deterministic ties",
          "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const cc::SolverOptions options;

    // Higher amplitude wins.
    auto a = noteAt(40, 0.00, 0.15);
    auto b = noteAt(40, 0.02, 0.15);
    a.velocity = 0.25;
    b.velocity = 0.85;
    const auto byAmp = cc::selectPlayableNotes(std::array{a, b}, profile, options);
    REQUIRE(byAmp.size() == 1);
    CHECK(byAmp[0].onsetSec == Approx(0.02));

    // Longer duration wins when amplitude matches.
    auto shortNote = noteAt(40, 0.00, 0.04);
    auto longNote = noteAt(40, 0.02, 0.40);
    const auto byDur = cc::selectPlayableNotes(std::array{shortNote, longNote}, profile, options);
    REQUIRE(byDur.size() == 1);
    CHECK(byDur[0].onsetSec == Approx(0.02));

    // Stronger neural prior on a legal candidate slot wins when amplitude and duration match.
    auto weakPrior = noteAt(40, 0.00, 0.15);
    auto strongPrior = noteAt(40, 0.02, 0.15);
    weakPrior.fretPrior.emplace();
    weakPrior.fretPrior->fill(0.05f);
    (*weakPrior.fretPrior)[5 * 25 + 0] = 0.15f;
    // Unrelated high prior on a non-matching slot must not boost weakPrior.
    (*weakPrior.fretPrior)[0] = 1.0f;
    strongPrior.fretPrior.emplace();
    strongPrior.fretPrior->fill(0.05f);
    (*strongPrior.fretPrior)[5 * 25 + 0] = 0.90f;
    const auto byNeural = cc::selectPlayableNotes(std::array{weakPrior, strongPrior}, profile, options);
    REQUIRE(byNeural.size() == 1);
    CHECK(byNeural[0].onsetSec == Approx(0.02));

    // Exact ties deterministically keep the earlier note.
    const std::array tied{noteAt(40, 0.00, 0.15), noteAt(40, 0.02, 0.15)};
    const auto byTie = cc::selectPlayableNotes(tied, profile, options);
    REQUIRE(byTie.size() == 1);
    CHECK(byTie[0].onsetSec == Approx(0.00));
}

TEST_CASE("selectPlayableNotes keeps a full legal chord over a single impossible outlier", "[fretboard]")
{
    using Code = cc::FretboardSolverError::Code;
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const cc::SolverOptions options;

    // 4-note low-position chord (frets 1-2 on strings 3-6) plus one stronger-individual
    // high-fret outlier (D6, only playable on string 1 fret 22) that violates maxSpanMm.
    auto outlier = noteAt(86, 0.00, 0.50);
    outlier.velocity = 0.95;
    const std::array mixed{
        outlier,
        noteAt(41, 0.01, 0.20), // F2: string 6 fret 1 (only slot)
        noteAt(47, 0.02, 0.20), // B2: string 5 fret 2
        noteAt(52, 0.03, 0.20), // E3: string 4 fret 2
        noteAt(57, 0.04, 0.20), // A3: string 3 fret 2
    };
    checkError(mixed, profile, options, Code::NoLegalVoicing, 0);

    const auto selected = cc::selectPlayableNotes(mixed, profile, options);
    REQUIRE(selected.size() == 4);
    CHECK(selected[0].pitchHz == Approx(cc::Tuning::midiToHz(41)));
    CHECK(selected[1].pitchHz == Approx(cc::Tuning::midiToHz(47)));
    CHECK(selected[2].pitchHz == Approx(cc::Tuning::midiToHz(52)));
    CHECK(selected[3].pitchHz == Approx(cc::Tuning::midiToHz(57)));
    CHECK(cc::solveFretboard(selected, profile, options).size() == 4);
}

TEST_CASE("selectPlayableNotes resolves 7+ simultaneous inputs and stays bounded on dense bursts", "[fretboard]")
{
    using Code = cc::FretboardSolverError::Code;
    const auto profile6 = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const cc::SolverOptions options;

    // 7 simultaneous notes on a 6-string guitar: drop the weakest hypothesis, keep the 6-note chord.
    auto weakExtra = noteAt(65, 0.03, 0.04);
    weakExtra.velocity = 0.15;
    const std::array sevenOnSix{
        noteAt(40, 0.00, 0.30), noteAt(45, 0.01, 0.30), noteAt(50, 0.02, 0.30),
        weakExtra,
        noteAt(55, 0.03, 0.30), noteAt(59, 0.04, 0.30), noteAt(64, 0.05, 0.30),
    };
    checkError(sevenOnSix, profile6, options, Code::TooManySimultaneousNotes, 0);

    const auto keptSix = cc::selectPlayableNotes(sevenOnSix, profile6, options);
    REQUIRE(keptSix.size() == 6);
    CHECK(cc::solveFretboard(keptSix, profile6, options).size() == 6);
    for (const auto& note : keptSix)
        CHECK(note.pitchHz != Approx(cc::Tuning::midiToHz(65)));

    // 7-string guitar preserves a legal 7-note chord, and trims 8 simultaneous notes to 7.
    const auto profile7 = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("b-standard-7"));
    const std::array sevenOnSeven{
        noteAt(35, 0.00, 0.30), noteAt(40, 0.01, 0.30), noteAt(45, 0.01, 0.30),
        noteAt(50, 0.02, 0.30), noteAt(55, 0.02, 0.30), noteAt(59, 0.03, 0.30),
        noteAt(64, 0.04, 0.30),
    };
    CHECK(cc::selectPlayableNotes(sevenOnSeven, profile7, options).size() == 7);

    std::vector<cc::NoteObservation> eightOnSeven(sevenOnSeven.begin(), sevenOnSeven.end());
    auto weakExtra7 = weakExtra;
    weakExtra7.onsetSec = 0.045;
    weakExtra7.offsetSec = 0.085;
    eightOnSeven.push_back(weakExtra7);
    checkError(eightOnSeven, profile7, options, Code::TooManySimultaneousNotes, 0);
    const auto keptSeven = cc::selectPlayableNotes(eightOnSeven, profile7, options);
    REQUIRE(keptSeven.size() == 7);
    CHECK(cc::solveFretboard(keptSeven, profile7, options).size() == 7);

    // Dense burst: 80 simultaneous notes (mix of duplicates and distinct pitches) must finish
    // quickly, deterministically, and produce a legal chord for solveFretboard.
    std::vector<cc::NoteObservation> dense;
    dense.reserve(80);
    for (int i = 0; i < 80; ++i) {
        auto note = noteAt(40 + (i % 40), 0.0, 0.1 + 0.002 * (i % 7));
        note.velocity = 0.2 + 0.01 * (i % 50);
        dense.push_back(note);
    }
    const auto denseA = cc::selectPlayableNotes(dense, profile6, options);
    const auto denseB = cc::selectPlayableNotes(dense, profile6, options);
    REQUIRE(denseA.size() == 6);
    REQUIRE(denseA.size() == denseB.size());
    for (std::size_t i = 0; i < denseA.size(); ++i)
        CHECK(denseA[i].pitchHz == denseB[i].pitchHz);
    CHECK(cc::solveFretboard(denseA, profile6, options).size() == 6);

    // Equal-support dense burst (including tight finger cap) must stay bounded and deterministic.
    std::vector<cc::NoteObservation> equalDense;
    equalDense.reserve(48);
    for (int i = 0; i < 48; ++i)
        equalDense.push_back(noteAt(40 + i, 0.0, 0.2));
    const auto equalSelected = cc::selectPlayableNotes(equalDense, profile6, options);
    REQUIRE(!equalSelected.empty());
    REQUIRE(equalSelected.size() <= 6);
    CHECK(cc::solveFretboard(equalSelected, profile6, options).size() == equalSelected.size());

    auto tightFingers = options;
    tightFingers.maxFrettingFingers = 1;
    const auto tightA = cc::selectPlayableNotes(equalDense, profile6, tightFingers);
    const auto tightB = cc::selectPlayableNotes(equalDense, profile6, tightFingers);
    REQUIRE(!tightA.empty());
    REQUIRE(tightA.size() == tightB.size());
    for (std::size_t i = 0; i < tightA.size(); ++i)
        CHECK(tightA[i].pitchHz == tightB[i].pitchHz);
    CHECK(cc::solveFretboard(tightA, profile6, tightFingers).size() == tightA.size());
}

TEST_CASE("selectPlayableNotes re-evaluates chord boundaries shifted by rejections", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const cc::SolverOptions options; // chordOnsetToleranceSec = 0.05

    // Case 1: Dropping an unplayable anchor at 0.00 merges notes at 0.04 and 0.08 into one group.
    auto weakAt04 = noteAt(40, 0.04, 0.15);
    weakAt04.velocity = 0.2;
    auto strongAt08 = noteAt(40, 0.08, 0.25);
    strongAt08.velocity = 0.9;
    const std::array unplayableAnchor{
        noteAt(28, 0.00, 0.20), // unplayable
        weakAt04,
        strongAt08,
        noteAt(45, 0.20, 0.20),
    };
    const auto shifted1 = cc::selectPlayableNotes(unplayableAnchor, profile, options);
    REQUIRE(shifted1.size() == 2);
    CHECK(shifted1[0].onsetSec == Approx(0.08));
    CHECK(shifted1[1].onsetSec == Approx(0.20));
    CHECK(cc::solveFretboard(shifted1, profile, options).size() == 2);

    // Case 2: Cascading anchor rejections shift group boundaries across three consecutive steps.
    auto e2_00 = noteAt(40, 0.00, 0.15);
    e2_00.velocity = 0.2;
    auto e2_04 = noteAt(40, 0.04, 0.15);
    e2_04.velocity = 0.6;
    auto e2_08 = noteAt(40, 0.08, 0.15);
    e2_08.velocity = 0.9;
    auto a2_12 = noteAt(45, 0.12, 0.20);
    a2_12.velocity = 0.7;
    const std::array cascade{e2_00, e2_04, e2_08, a2_12};
    const auto shifted2 = cc::selectPlayableNotes(cascade, profile, options);
    REQUIRE(shifted2.size() == 2);
    CHECK(shifted2[0].onsetSec == Approx(0.08));
    CHECK(shifted2[1].onsetSec == Approx(0.12));
    CHECK(cc::solveFretboard(shifted2, profile, options).size() == 2);

    // Case 3: Dropping anchor merges a surviving note into a 6-note chord at +0.04 (creating 7 notes).
    auto dropAnchor = noteAt(40, 0.00, 0.10);
    dropAnchor.velocity = 0.1;
    auto survivorAt04 = noteAt(40, 0.04, 0.10);
    survivorAt04.velocity = 0.4;
    std::vector<cc::NoteObservation> mergeIntoSix{dropAnchor, survivorAt04};
    for (int midi : {40, 45, 50, 55, 59, 64}) {
        auto n = noteAt(midi, 0.08, 0.30);
        n.velocity = 0.8;
        mergeIntoSix.push_back(n);
    }
    const auto shifted3 = cc::selectPlayableNotes(mergeIntoSix, profile, options);
    REQUIRE(shifted3.size() == 6);
    for (const auto& note : shifted3)
        CHECK(note.onsetSec == Approx(0.08));
    CHECK(cc::solveFretboard(shifted3, profile, options).size() == 6);
}

TEST_CASE("selectPlayableNotes propagates malformed input and does not mask unrelated solver errors", "[fretboard]")
{
    using Code = cc::FretboardSolverError::Code;
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto options = twoE4Positions();
    CHECK(cc::selectPlayableNotes({}, profile, options).empty());

    // Unsorted onsets must still throw even if preceded by an unplayable note.
    const std::array unsorted{noteAt(28, 0.20), noteAt(40, 0.10)};
    checkSelectError(unsorted, profile, options, Code::UnsortedOnsets, 1);

    // Malformed note fields must still throw even after an impossible group.
    auto badPitch = noteAt(40, 0.50);
    badPitch.pitchHz = std::numeric_limits<double>::quiet_NaN();
    checkSelectError(std::array{noteAt(40, 0.0), noteAt(40, 0.01), badPitch}, profile, options,
                     Code::InvalidNote, 2);

    auto badDuration = noteAt(40, 0.0);
    badDuration.offsetSec = badDuration.onsetSec;
    checkSelectError(std::array{badDuration}, profile, options, Code::InvalidNote, 0);

    auto badVelocity = noteAt(40, 0.0);
    badVelocity.velocity = 1.5;
    checkSelectError(std::array{badVelocity}, profile, options, Code::InvalidNote, 0);

    // SearchLimitExceeded on a legal ambiguous note is preserved for solveFretboard.
    const std::array ambiguous{noteAt(64)};
    options.maxVoicingsPerGroup = 1;
    const auto keptAmbiguous = cc::selectPlayableNotes(ambiguous, profile, options);
    REQUIRE(keptAmbiguous.size() == 1);
    checkError(keptAmbiguous, profile, options, Code::SearchLimitExceeded, 0);

    // Invalid options and profile throw even on empty input.
    options.maxVoicingsPerGroup = 4096;
    options.posteriorTemperature = 0.0;
    checkSelectError({}, profile, options, Code::InvalidOptions, {});
    options.posteriorTemperature = 1.0;
    profile.strings.pop_back();
    checkSelectError({}, profile, options, Code::InvalidProfile, {});
}

TEST_CASE("Only the audible stop earns a finger, even when other fingers prepare the note",
          "[fretboard][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::array notes{noteAt(64)};
    auto& contacts = notes[0].hand.contacts;
    // The index appears to explain E4 at B5, but the middle is stopping
    // that string higher. The ring is stopping the same E4 on G9.
    contacts[0] = {5, 1, 2, 1};
    contacts[1] = {7, 1, 2, 1};
    contacts[2] = {9, .85, 3, 1};
    const auto solved = cc::solveFretboard(notes, profile);
    REQUIRE(solved.size() == 1);
    CHECK(solved.front().position.stringNumber == 3);
    CHECK(solved.front().finger == 3);

    // Two plausible fingertips at the same sounding pitch are ambiguous.
    contacts[3] = contacts[2];
    CHECK(cc::solveFretboard(notes, profile).front().finger == 0);
    contacts = {};
    contacts[0] = {2, 1, 1, 1};
    CHECK(cc::solveFretboard(notes, profile).front().finger == 0);
}

TEST_CASE("Chord finger labels are unique, pitch gated and optional", "[fretboard][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::array notes{noteAt(55), noteAt(64)};
    for (auto& n : notes) {
        n.hand.contacts[0] = {5, 1, 4, 1};
        n.hand.contacts[2] = {5, 1, 2, 1};
        n.hand.contacts[3] = {14, 1, 1, 1};
    }
    const auto solved = cc::solveFretboard(notes, profile);
    REQUIRE(solved.size() == 2);
    CHECK(solved[0].finger == 1);
    CHECK(solved[1].finger == 3);
    for (auto& n : notes) {
        n.hand.contacts = {};
        n.hand.contacts[1] = {5, 1};
    }
    prefer(notes[0], 4, 5);
    prefer(notes[1], 2, 5);
    const auto barre = cc::solveFretboard(notes, profile);
    CHECK(barre[0].position.fret == 5);
    CHECK(barre[1].position.fret == 5);
    CHECK(barre[0].finger == 0);
    CHECK(barre[1].finger == 0);
}

TEST_CASE("A bend favors a fretted unison and preserves the lowest playable note", "[fretboard]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::array notes{noteAt(64)};
    notes[0].bendSemitones = 2;
    CHECK(cc::solveFretboard(notes, profile).front().position.fret == 5);
    notes[0] = noteAt(40);
    notes[0].bendSemitones = 1;
    const auto low = cc::solveFretboard(notes, profile).front();
    CHECK(low.position.fret == 0);
    CHECK(low.finger == 0);
    notes[0].bendSemitones = std::numeric_limits<double>::quiet_NaN();
    CHECK_THROWS_AS(cc::solveFretboard(notes, profile), cc::FretboardSolverError);
}
