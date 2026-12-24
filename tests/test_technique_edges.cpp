// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/calibration_session.hpp>
#include <choralim/core/dual_path_router.hpp>
#include <choralim/core/fretboard_solver.hpp>
#include <choralim/core/technique_detection.hpp>
#include <choralim/core/transcription_dsp.hpp>
#include <choralim/core/transcription_model.hpp>
#include "../core/libchoralim-core/src/lead_cleanup.hpp"
#include <choralim/core/transcription.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace cc = choralim::core;
using Catch::Approx;

cc::TranscribedNote observation(double begin, double end, double hz, int fret)
{
    cc::TranscribedNote v{};
    v.note.onsetSec = begin;
    v.note.offsetSec = end;
    v.note.pitchHz = hz;
    v.position.stringNumber = 2;
    v.position.fret = fret;
    return v;
}

TEST_CASE("Articulation rejects malformed positions and timing without losing input slots", "[technique][edges]")
{
    constexpr auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto first = observation(0, .1, 250, 1);
    const auto second = observation(.1, .2, 265, 2);
    std::vector<float> buffer(9600);
    const auto abstain = [&](std::vector<cc::TranscribedNote> notes) {
        const auto result = cc::detectTechniques(buffer, notes);
        CHECK(result == std::vector<std::string>(notes.size()));
    };

    // Supply the later event first. Malformed notes cannot become new
    // phrase anchors when the detector sorts the input.
    for (const auto& other : {
         observation(nan, .2, 265, 2), observation(.1, .2, nan, 2),
         observation(.1, .13, 265, 2), observation(.1, .23, 265, 2),
         observation(.1, .2, 2000, 2), observation(.1, .2, 265, 25),
         observation(.1, .2, 265, 1), observation(.1, .2, 220, 2),
         observation(.1, .2, 251, 2), observation(.1, .2, 265, 8),
         observation(.05, .2, 265, 2)})
        abstain({other, first});
    abstain({first, second, observation(.18, nan, 220, 0)});
    abstain({observation(.01, .19, 300, 4), second, observation(.08, .14, 250, 1)});
    abstain({first, second});
    buffer.back() = std::numeric_limits<float>::infinity();
    abstain({first, second});
}

TEST_CASE("An isolated lead cannot also request string locking or polyphonic inference", "[lead][edges]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const std::array<float, 64> silence{};
    CHECK_THROWS_AS(cc::transcribeGuitar(silence, profile, {}, 1, {}, true), std::invalid_argument);
    CHECK_THROWS_AS(cc::transcribeGuitar(silence, profile, "unused.onnx", 0, {}, true), std::invalid_argument);
}

TEST_CASE("Retry from idle and fret verification leave different calibration data intact", "[calibration][edges]")
{
    cc::CalibrationSession session;
    cc::CalibrationConfig config;
    config.includeFret12Pass = true;
    config.tuning.setStringHz(6, 20.0);
    session.configure(config);
    session.skipNoiseFloor();
    CHECK(session.getSnapshot().phase == cc::CalibrationPhase::Idle);
    session.retryActiveString();
    REQUIRE(session.getSnapshot().phase == cc::CalibrationPhase::OpenPluck);
    session.processSamples(std::array<float, 2048>{}, 48000);
    CHECK_FALSE(session.getSnapshot().liveTuner.valid);

    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    for (auto& s : profile.strings) s.calibrated = true;
    REQUIRE(session.loadProfile(profile));
    session.retryActiveString();
    session.selectString(4);
    session.retryActiveString();
    const auto state = session.getSnapshot();
    CHECK(state.phase == cc::CalibrationPhase::Fret12Pluck);
    CHECK(state.active);
    CHECK(state.activeStringNumber == 4);
    CHECK(state.profile.isFullyCalibrated());
    CHECK(state.plucksCompletedForString == 0);
}

TEST_CASE("A partial noise-floor hop reaches the next capture exactly once", "[calibration][edges]")
{
    cc::CalibrationSession session;
    session.startSession();
    // Two seconds at 8 kHz ends halfway through a 256-sample hop.
    std::vector<float> data(16000 + 256);
    data[16000] = 1.0f;
    session.processSamples(data, 8000);
    const auto state = session.getSnapshot();
    REQUIRE(state.phase == cc::CalibrationPhase::OpenPluck);
    CHECK(state.profile.inputEnvironment.noiseFloorDbfs == Approx(-120));
    CHECK(state.captureProgress == Approx(256. / 6000.));
    CHECK(state.captureHint.find("clipping") != std::string::npos);
    session.processSamples(std::vector<float>(6000 - 256), 8000);
    CHECK(session.getSnapshot().lastRejectionReason == "clipping");
    session.retryActiveString();
    CHECK(session.getSnapshot().captureHint.empty());
}

TEST_CASE("Calibration distinguishes weak transients from DC in quiet and noisy environments", "[calibration][edges]")
{
    // Two constant levels separated by a single step give an exact
    // standard deviation without introducing any stable pitch.
    for (const bool noisy : {false, true}) {
        for (const bool weak : {false, true}) {
            CAPTURE(noisy, weak);
            cc::CalibrationSession session;
            session.startSession();
            if (noisy) {
                std::vector<float> floor(2000);
                std::fill_n(floor.begin(), 1000, .02f);
                session.processSamples(floor, 8000);
            }
            session.skipNoiseFloor();
            if (noisy) {
                REQUIRE(session.getSnapshot().profile.inputEnvironment.noiseFloorDbfs == Approx(-40));
                session.processSamples(std::vector<float>(256, .01f), 8000);
                CHECK(session.getSnapshot().captureHint.find("background noise") != std::string::npos);
                session.retryActiveString();
            }
            std::vector<float> data(6000, .125f);
            if (weak) {
                std::fill(data.begin(), data.end(), 0.f);
                data[0] = noisy ? .8f : .052f;
            }
            session.processSamples(data, 8000);
            const auto state = session.getSnapshot();
            CHECK(state.lastRejectionReason == (weak ? "too_quiet" : "low_clarity"));
            CHECK(state.captureHint.find(weak ? "Too quiet" : "Unclear") != std::string::npos);
            CHECK((state.captureHint.find("background noise") != std::string::npos) == noisy);
            CHECK(state.plucksCompletedForString == 0);
            CHECK_FALSE(state.profile.findString(state.activeStringNumber)->calibrated);
            session.retryActiveString();
            CHECK(session.getSnapshot().lastRejectionReason.empty());
        }
    }
}

TEST_CASE("Metadata overflow never discards dry samples or rewinds the block clock", "[router][edges]")
{
    auto router = std::make_unique<cc::DualPathRouter>();
    router->setDcFilterEnabled(false);
    router->setInputTrimDb(-6.f);
    router->prepare(48000, 1);
    router->processBlock(nullptr, nullptr, nullptr, 0, {});
    constexpr auto capacity = cc::DualPathRouter::kMetadataRingCapacity;
    const float level = .5f;
    for (std::size_t i = 0; i < capacity + 2; ++i)
        router->processBlock(&level, nullptr, nullptr, 1, {});
    const auto telemetry = router->getTelemetrySnapshot();
    CHECK(telemetry.tapAMetadataDropped == 2);
    CHECK(telemetry.tapADroppedSamples == 0);
    CHECK(telemetry.totalSamplesProcessed == capacity + 2);
    std::vector<float> captured(capacity + 2);
    REQUIRE(router->popTapASamples(captured) == captured.size());
    CHECK(captured.front() == Approx(level * std::pow(10., -6. / 20.)));
    CHECK(captured.back() == captured.front());
    cc::AudioBlockMetadata item{};
    std::size_t count = 0;
    while (router->popTapAMetadata(item)) ++count;
    CHECK(count == capacity);
    router->processBlock(nullptr, nullptr, nullptr, 1, {});
    REQUIRE(router->popTapAMetadata(item));
    CHECK(item.samplePosition == capacity + 2);
}

TEST_CASE("A non-finite device block cannot poison the next filter state", "[router][edges]")
{
    auto router = std::make_unique<cc::DualPathRouter>();
    router->setDcFilterEnabled(true);
    router->setMonitorPassthroughEnabled(true);
    const float bad = std::numeric_limits<float>::quiet_NaN();
    router->processBlock(&bad, nullptr, nullptr, 1, {});
    std::array<float, 8> out{};
    out.fill(1.f);
    router->processBlock(nullptr, out.data(), nullptr, 8, {});
    CHECK(std::ranges::all_of(out, [](float x) { return x == 0; }));
    CHECK(std::isfinite(router->getTelemetrySnapshot().inputRmsDb));
}

TEST_CASE("Reanalysis discards stale stiffness when a cut removes the measurement window", "[technique][edges]")
{
    std::array events{observation(0, .025, 250, 1).note, observation(.2, .4, 265, 2).note};
    for (auto& event : events) {
        event.cleanPartials = 5;
        event.fletcherB = .0001;
        event.spectralTiltDbPerOct = -6.;
        event.decayDbPerS = -12.;
    }
    const std::array<cc::FeatureFrame, 1> frames{};
    cc::measureNotePartials(frames, events);
    for (const auto& event : events) {
        CHECK(event.cleanPartials == 0);
        CHECK_FALSE(event.fletcherB);
        CHECK_FALSE(event.spectralTiltDbPerOct);
        CHECK_FALSE(event.decayDbPerS);
    }
}

TEST_CASE("A short octave excursion needs independent upper partials to survive cleanup", "[lead][edges]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    // Same candidate timing, different peak ownership. Odd-order energy
    // of the lower fundamental explains a spurious octave assignment.
    for (const bool upperDominates : {true, false}) {
        CAPTURE(upperDominates);
        std::vector<cc::FeatureFrame> frames(80);
        for (auto& frame : frames)
            frame.peaks = {{200., upperDominates ? .1 : 1.}, {400., upperDominates ? 1. : .1}};
        std::vector<cc::NoteObservation> candidates{
            observation(0, .12, 181, 1).note,
            observation(.12, .22, 400, 1).note,
            observation(.22, .4, 216, 1).note};
        cc::detail::cleanLeadLine(candidates, frames, profile);
        REQUIRE(candidates.size() == (upperDominates ? 3u : 2u));
        CHECK(candidates[0].offsetSec == (upperDominates ? .12 : .22));
        CHECK(candidates.back().onsetSec == .22);
    }
}

TEST_CASE("The live solver forgets same-string legato evidence after a phrase break", "[fretboard][edges]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const double hz = profile.strings.front().targetHz;
    std::array events{observation(0, .1, hz, 0).note, observation(.1, .2, hz, 0).note,
                      observation(1, 1.1, hz, 0).note};
    events.front().fretPrior.emplace().fill(0);
    (*events.front().fretPrior)[25 + 5] = 1;
    events[1].legato = events[2].legato = true;
    cc::SolverOptions settings;
    settings.mode = cc::SolverMode::Live;
    settings.phraseRestSec = .5;
    settings.legatoBonus = 6;
    settings.beamWidth = 1;
    const auto all = cc::solveFretboard(events, profile, settings);
    const auto alone = cc::solveFretboard(std::span(events).last(1), profile, settings);
    REQUIRE(all.size() == 3);
    REQUIRE(alone.size() == 1);
    CHECK(all[0].position.stringNumber == 2);
    CHECK(all[1].position.stringNumber == 2);
    CHECK(all[2].position.stringNumber == alone[0].position.stringNumber);
    CHECK(all[2].position.fret == alone[0].position.fret);
}

TEST_CASE("A stale transient outside the pitch integration window cannot sustain a reading", "[calibration][edges]")
{
    cc::PitchTracker tracker(48000, std::numeric_limits<double>::quiet_NaN());
    // Opposite offsets cancel exactly. The remaining DC has no period.
    std::array<float, 768> frame{};
    frame.fill(.25f);
    frame[0] += .125f;
    frame[1] -= .125f;
    const auto reading = tracker.analyzeFrame(frame);
    CHECK_FALSE(reading.valid);
    CHECK(reading.frequencyHz == 0.);
    CHECK(std::isfinite(reading.rmsDb));
    CHECK(cc::CalibrationAnalyzer::analyzePluck(std::array<float, 2048>{}, 48000, 200).rejectionReason == "too_quiet");
}

#ifdef CHORALIM_ENABLE_ONNX
TEST_CASE("Model validation clears stale provider and family labels before rejecting input", "[model][edges]")
{
    auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    std::string provider = "old provider";
    bool standard = true;
    CHECK_THROWS_AS(cc::inferGuitarNotes({}, profile, {}, provider, &standard), std::invalid_argument);
    CHECK(provider.empty());
    CHECK_FALSE(standard);
    profile.strings.clear();
    CHECK_THROWS_AS(cc::inferGuitarNotes({}, profile, "unused.onnx", provider), std::invalid_argument);
}
#endif
} // namespace
