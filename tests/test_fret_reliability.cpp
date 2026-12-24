// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/fretboard_solver.hpp>
#include <choralim/core/transcription.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cmath>
#include <span>
#include <vector>

// Internal alignment stage. Feed numeric observations directly so changes to
// pitch detection or model weights cannot affect these calibration checks.
namespace choralim::core::detail {
void alignFretHints(std::span<NoteObservation>, std::span<const FretHint>, double, bool,
                    const GuitarProfile&, const SolverOptions&);
}

namespace cc = choralim::core;

namespace {

cc::NoteObservation observation(double time, double midi = 48)
{
    cc::NoteObservation note;
    note.onsetSec = time;
    note.offsetSec = time + .15;
    note.pitchHz = cc::Tuning::midiToHz(midi);
    note.velocity = .8;
    return note;
}

cc::FretHint projection(double time, double fret)
{
    cc::FretHint hint{time, fret, .95};
    hint.contacts[0] = {fret, .78, 6, .45};
    return hint;
}

void align(std::span<cc::NoteObservation> notes, std::span<const cc::FretHint> hints,
           const cc::GuitarProfile& profile, bool lead = true)
{
    cc::detail::alignFretHints(notes, hints, 12., lead, profile, {});
}

} // namespace

TEST_CASE("A shifted camera grid cannot promote an accidental match on a neighbouring attack",
          "[transcription][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    // The first three observations can only be played below fret 11.
    // The last one has two legal stops, string 5 fret 3 and string 6 fret 8.
    std::array notes{observation(.3, 46), observation(.9, 49), observation(1.5, 47), observation(2.1)};
    const std::array hints{projection(.3, 14), projection(.9, 17), projection(1.5, 15), projection(2.1, 8)};
    const bool lead = GENERATE(true, false);
    if (!lead) {
        auto& prior = notes.back().fretPrior.emplace();
        prior[4 * 25 + 3] = .8f;
        prior[5 * 25 + 8] = .35f;
    }
    const auto baseline = cc::solveFretboard(notes, profile);
    REQUIRE(baseline.back().position.fret == 3);
    auto isolated = notes.back();
    align({&isolated, 1}, hints, profile, lead);
    REQUIRE(cc::solveFretboard({&isolated, 1}, profile).front().position.fret == 8);

    align(notes, hints, profile, lead);
    const auto guided = cc::solveFretboard(notes, profile);
    REQUIRE(guided.size() == baseline.size());
    for (std::size_t i = 0; i < notes.size(); ++i) {
        CAPTURE(i, lead);
        CHECK(notes[i].fretPrior == baseline[i].note.fretPrior);
        CHECK(notes[i].hand.contacts[0].confidence == 0);
        CHECK(guided[i].position.fret == baseline[i].position.fret);
        CHECK(guided[i].position.stringNumber == baseline[i].position.stringNumber);
        CHECK(guided[i].position.confidence == baseline[i].position.confidence);
        CHECK(guided[i].finger == 0);
    }
}

TEST_CASE("A bad projection cannot force the highest reachable fret through the lead hand prior",
          "[transcription][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::array notes{observation(.5)};
    const std::array hints{projection(.5, 12)};
    align(notes, hints, profile);
    CHECK_FALSE(notes.front().fretPrior);
    CHECK(notes.front().hand.contacts[0].confidence == 0);
    CHECK(cc::solveFretboard(notes, profile).front().position.fret == 3);
}

TEST_CASE("A legacy hand region must intersect a playable stop", "[transcription][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::array notes{observation(.5), observation(1.5)};
    const std::array hints{cc::FretHint{.5, 11., .95}, cc::FretHint{1.5, 8., .95}};
    align(notes, hints, profile, false);
    const auto guided = cc::solveFretboard(notes, profile);
    CHECK(notes.front().hand.confidence == 0);
    CHECK(guided.front().position.fret == 3);
    CHECK(guided.back().position.fret == 8);
}

TEST_CASE("A short tracking gap keeps a reachable hand region without inventing a contact",
          "[transcription][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::array notes{observation(.5)};
    const std::array hints{projection(.3, 8.1), projection(.7, 7.9)};
    align(notes, hints, profile);
    CHECK(notes.front().hand.contacts[0].confidence == 0);
    CHECK(cc::solveFretboard(notes, profile).front().position.fret == 8);
}

TEST_CASE("Explicit string observations and later reliable tracking survive a local calibration failure",
          "[transcription][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::array notes{observation(.3), observation(.9), observation(1.5), observation(2.1), observation(8.)};
    auto review = projection(2.1, 8);
    review.contacts[0].stringConfidence = .9;
    const std::array hints{projection(8., 8.2), projection(.3, 19), review, projection(.9, 19), projection(1.5, 19)};
    align(notes, hints, profile);
    const auto guided = cc::solveFretboard(notes, profile);
    REQUIRE(guided.size() == notes.size());
    CHECK(guided[3].position.fret == 8);
    CHECK(guided[3].note.hand.contacts[0].stringConfidence > .8);
    CHECK(guided[4].position.fret == 8);
}

TEST_CASE("Reused video frames, open pitches and simultaneous observations do not multiply camera failures",
          "[transcription][fret-hints]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::vector<cc::NoteObservation> notes;
    std::vector<cc::FretHint> hints;
    SECTION("Duplicate frames on one attack") {
        notes = {observation(.3)};
        hints.assign(30, projection(.3, 20));
    }
    SECTION("The low open string needs no matching hand") {
        notes = {observation(.3, 40), observation(.9, 40), observation(1.5, 40)};
        for (const auto& n : notes) hints.push_back(projection(n.onsetSec, 20));
    }
    SECTION("One chord supplies only one pose") {
        notes = {observation(.3, 42), observation(.3, 47), observation(.3, 52)};
        hints = {projection(.3, 20)};
    }
    notes.push_back(observation(2.1));
    hints.push_back(projection(2.1, 8));
    align(notes, hints, profile);
    CHECK(cc::solveFretboard(notes, profile).back().position.fret == 8);
}

TEST_CASE("Reachability uses the actual seventh string and custom reference pitch",
          "[transcription][fret-hints]")
{
    auto tuning = cc::Tuning::fromPreset("drop-a-7", 430.);
    REQUIRE(tuning.setStringHz(7, 50.));
    const auto profile = cc::makeDefaultGuitarProfile(tuning);
    std::array notes{observation(.5)};
    notes[0].pitchHz = 50. * std::exp2(13. / 12);
    std::array hints{projection(.5, 13)};
    hints[0].contacts[0].stringNumber = 7;
    align(notes, hints, profile);
    const auto position = cc::solveFretboard(notes, profile).front().position;
    CHECK(position.stringNumber == 7);
    CHECK(position.fret == 13);
}
