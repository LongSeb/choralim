// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/technique_detection.hpp>
#include <choralim/core/transcription.hpp>
#include <choralim/core/tab_document.hpp>

#include <choralim/core/guitar_profile.hpp>
#include <choralim/core/tuning.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace cc = choralim::core;

namespace {

constexpr double kTwoPi = 2.0 * std::numbers::pi;
constexpr double kSr = static_cast<double>(cc::kAnalysisRate);

constexpr std::array<double, 10> kGuitarPartials{
    1.00, 0.55, 0.36, 0.24, 0.17, 0.12, 0.085, 0.060, 0.042, 0.030
};

std::size_t toSample(double sec)
{
    return static_cast<std::size_t>(std::lround(std::max(0.0, sec) * kSr));
}

double fretHz(const cc::GuitarProfile& profile, std::uint8_t stringNumber, int fret)
{
    return profile.predictPartialHz(stringNumber, fret, 1);
}

cc::TranscribedNote makeNote(const cc::GuitarProfile& profile,
                             std::uint8_t stringNumber,
                             int fret,
                             double onsetSec,
                             double offsetSec,
                             double velocity = 0.75)
{
    cc::TranscribedNote tn;
    tn.note.onsetSec = onsetSec;
    tn.note.offsetSec = offsetSec;
    tn.note.pitchHz = fretHz(profile, stringNumber, fret);
    tn.note.velocity = velocity;
    tn.position.stringNumber = static_cast<int>(stringNumber);
    tn.position.fret = fret;
    tn.position.confidence = 0.95;
    return tn;
}

// Deterministic xorshift32 PRNG in [-1, 1] for reproducible pick transients and noise.
struct DeterministicRng {
    std::uint32_t state = 0x5A17C3E9u;

    double nextUniform() noexcept
    {
        std::uint32_t x = state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        state = x;
        return (static_cast<double>(x) / 2147483647.5) - 1.0;
    }
};

// Adds a short high-pass-like broadband pick transient burst around `onsetSec`.
void addPickTransient(std::span<float> audio,
                      double onsetSec,
                      double amplitude,
                      double decayRate = 220.0,
                      std::uint32_t seed = 0x12345678u)
{
    DeterministicRng rng{seed};
    const std::size_t start = toSample(onsetSec);
    const std::size_t len = toSample(0.025);
    const std::size_t end = std::min(audio.size(), start + len);
    double prev = 0.0;
    for (std::size_t i = start; i < end; ++i) {
        const double t = static_cast<double>(i - start) / kSr;
        const double white = rng.nextUniform();
        // Simple 1st-order differentiator emphasizes 2-12 kHz pick click.
        const double hp = white - 0.85 * prev;
        prev = white;
        const double env = std::exp(-decayRate * t);
        audio[i] += static_cast<float>(amplitude * env * hp);
    }
}

// Renders a realistic picked guitar note (harmonics + optional broadband pick burst).
void addPickedNote(std::span<float> audio,
                   const cc::GuitarProfile& profile,
                   std::uint8_t stringNumber,
                   int fret,
                   double onsetSec,
                   double offsetSec,
                   double amplitude,
                   bool withPickTransient = true,
                   double releaseFadeSec = 0.015,
                   std::uint32_t seed = 0xA1B2C3D4u)
{
    const std::size_t start = toSample(onsetSec);
    const std::size_t stop = std::min(audio.size(), toSample(offsetSec));
    const double dur = std::max(0.0, offsetSec - onsetSec);
    for (std::size_t i = start; i < stop; ++i) {
        const double t = static_cast<double>(i - start) / kSr;
        const double attack = 1.0 - std::exp(-1400.0 * t);
        const double release = (releaseFadeSec > 0.0 && dur > releaseFadeSec && t > dur - releaseFadeSec)
            ? std::max(0.0, (dur - t) / releaseFadeSec)
            : 1.0;
        double sample = 0.0;
        for (std::size_t n = 1; n <= kGuitarPartials.size(); ++n) {
            const double hz = profile.predictPartialHz(stringNumber, fret, static_cast<int>(n));
            const double decay = std::exp(-(1.9 + 0.22 * static_cast<double>(n)) * t);
            sample += kGuitarPartials[n - 1] * decay * std::sin(kTwoPi * hz * t);
        }
        audio[i] += static_cast<float>(amplitude * attack * release * sample);
    }
    if (withPickTransient)
        addPickTransient(audio, onsetSec, amplitude * 0.28, 220.0, seed);
}

struct PitchSegment {
    double endSec = 0.0;
    double targetFret = 0.0;        // continuous fret number (e.g. 5.0 -> 9.0)
    bool glide = false;             // true: linear glide in pitch from previous fret to targetFret
    double ampScale = 1.0;          // multiplicative envelope step at segment start
    double dampingBoost = 0.0;      // extra high-partial damping (e.g. finger fretting)
    bool addFretClick = false;      // optional tiny metallic click at segment start (staircase slide)
};

// Renders one continuous vibrating string (phase-continuous across segments)
// starting with a picked onset at `startSec` and `initialFret`.
void addContinuousStringPhrase(std::span<float> audio,
                               const cc::GuitarProfile& profile,
                               std::uint8_t stringNumber,
                               double initialFret,
                               double startSec,
                               double amplitude,
                               std::span<const PitchSegment> segments,
                               bool initialPickTransient = true)
{
    if (segments.empty())
        return;
    const double openHz = profile.predictPartialHz(stringNumber, 0, 1);
    const double b0 = profile.predictFletcherB(stringNumber, 0);
    const std::size_t startSample = toSample(startSec);
    const std::size_t endSample = std::min(audio.size(), toSample(segments.back().endSec));
    const double totalDur = std::max(0.0, segments.back().endSec - startSec);

    std::array<double, kGuitarPartials.size()> phase{};
    double curFret = initialFret;
    double prevEndSec = startSec;
    double segScale = 1.0;
    double segDamping = 0.0;
    std::size_t segIdx = 0;

    for (std::size_t i = startSample; i < endSample; ++i) {
        const double tAbs = static_cast<double>(i) / kSr;
        const double tRel = tAbs - startSec;

        while (segIdx + 1 < segments.size() && tAbs >= segments[segIdx].endSec) {
            curFret = segments[segIdx].targetFret;
            prevEndSec = segments[segIdx].endSec;
            ++segIdx;
            segScale *= segments[segIdx].ampScale;
            segDamping += segments[segIdx].dampingBoost;
        }
        const auto& seg = segments[segIdx];
        double instFret = seg.targetFret;
        if (seg.glide) {
            const double segDur = std::max(1.0e-6, seg.endSec - prevEndSec);
            const double alpha = std::clamp((tAbs - prevEndSec) / segDur, 0.0, 1.0);
            instFret = curFret + alpha * (seg.targetFret - curFret);
        }

        const double instF0 = openHz * std::exp2(instFret / 12.0);
        const double instB = b0 * std::exp2(2.0 * instFret / 12.0);

        const double attack = 1.0 - std::exp(-1400.0 * tRel);
        const double release = (totalDur > 0.015 && tRel > totalDur - 0.015)
            ? std::max(0.0, (totalDur - tRel) / 0.015)
            : 1.0;

        double sample = 0.0;
        for (std::size_t n = 1; n <= kGuitarPartials.size(); ++n) {
            const double dn = static_cast<double>(n);
            const double fn = dn * instF0 * std::sqrt(1.0 + instB * dn * dn);
            phase[n - 1] += kTwoPi * fn / kSr;
            if (phase[n - 1] > kTwoPi)
                phase[n - 1] -= kTwoPi;
            const double decayRate = 1.8 + (0.20 + segDamping) * dn;
            const double decay = std::exp(-decayRate * tRel);
            const double hfAtten = (segDamping > 0.0 && n >= 3)
                ? std::exp(-segDamping * 0.35 * (dn - 2.0))
                : 1.0;
            sample += kGuitarPartials[n - 1] * decay * hfAtten * std::sin(phase[n - 1]);
        }

        audio[i] += static_cast<float>(amplitude * segScale * attack * release * sample);
    }

    if (initialPickTransient)
        addPickTransient(audio, startSec, amplitude * 0.28, 220.0, 0xCAFE0001u);

    // Optional subtle fret-wire clicks for staircase fretted slides.
    double segStart = startSec;
    for (std::size_t s = 0; s < segments.size(); ++s) {
        if (s > 0 && segments[s].addFretClick)
            addPickTransient(audio, segStart, amplitude * 0.04, 650.0, 0xF00D0000u + static_cast<std::uint32_t>(s));
        segStart = segments[s].endSec;
    }
}

} // namespace

TEST_CASE("Technique detector preserves contract on empty, single, silent and non-finite inputs",
          "[technique_detection]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});

    CHECK(cc::detectTechniques({}, {}).empty());

    std::vector<float> silent(cc::kAnalysisRate, 0.0f);
    CHECK(cc::detectTechniques(silent, {}).empty());

    const auto n0 = makeNote(profile, 3, 5, 0.15, 0.45);
    const auto n1 = makeNote(profile, 3, 7, 0.45, 0.80);

    CHECK(cc::detectTechniques(silent, std::array{n0}) == std::vector<std::string>{""});
    CHECK(cc::detectTechniques(silent, std::array{n0, n1}) == std::vector<std::string>{"", ""});
    CHECK(cc::detectTechniques({}, std::array{n0, n1}) == std::vector<std::string>{"", ""});

    // Non-finite sample in the transition window causes safe abstention.
    std::vector<float> nanAudio(cc::kAnalysisRate, 0.0f);
    const std::array segs{
        PitchSegment{0.42, 5.0, false, 1.0, 0.0, false},
        PitchSegment{0.54, 9.0, true, 0.92, 0.08, false},
        PitchSegment{0.85, 9.0, false, 1.0, 0.0, false},
    };
    addContinuousStringPhrase(nanAudio, profile, 3, 5.0, 0.15, 0.35, segs);
    nanAudio[toSample(0.48)] = std::numeric_limits<float>::quiet_NaN();
    const auto s0 = makeNote(profile, 3, 5, 0.15, 0.42);
    const auto s1 = makeNote(profile, 3, 9, 0.54, 0.85);
    CHECK(cc::detectTechniques(nanAudio, std::array{s0, s1}) == std::vector<std::string>{"", ""});
}

TEST_CASE("A single-string recording carries legato from audio through the solver into editable tab",
          "[technique_detection][transcription]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    for (const std::uint8_t string : std::array<std::uint8_t, 2>{2, 3}) {
        for (bool glide : {false, true}) {
            for (int delta : {2, -2, 4, -4}) {
                CAPTURE(string, glide, delta);
                std::vector<float> audio(cc::kAnalysisRate, 0.0f);
                const std::array segments{
                    PitchSegment{0.42, 5.0, false, 1.0, 0.0, false},
                    PitchSegment{0.54, 5.0 + delta, glide, 0.90, 0.05, false},
                    PitchSegment{0.92, 5.0 + delta, false, 1.0, 0.0, false},
                };
                addContinuousStringPhrase(audio, profile, string, 5.0, 0.15, 0.35, segments);
                auto solved = cc::transcribeGuitar(audio, profile, {}, string);
                REQUIRE(solved.notes.size() == 2);
                auto marks = cc::detectTechniques(audio, solved.notes);
                cc::TabDocument tab(6, std::move(solved.notes), cc::kAnalysisRate,
                                    audio.size(), 0, std::move(marks));
                CHECK(tab.notes()[0].position->fret == 5);
                CHECK(tab.notes()[1].position->fret == 5 + delta);
                const auto expected = glide ? (delta > 0 ? "/" : "\\") : (delta > 0 ? "h" : "p");
                CHECK(tab.notes()[0].technique == expected);
                CHECK(tab.notes()[1].technique.empty());
                CHECK_FALSE(tab.canUndo());
            }
        }
    }
}

TEST_CASE("Technique detector identifies clean ascending and descending slides",
          "[technique_detection]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});

    SECTION("Ascending smooth slide with gap-segmented notes (5/9)")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        const std::array segs{
            PitchSegment{0.42, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.54, 9.0, true, 0.95, 0.05, false},
            PitchSegment{0.92, 9.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(audio, profile, 3, 5.0, 0.15, 0.35, segs);

        const std::array notes{
            makeNote(profile, 3, 5, 0.15, 0.42),
            makeNote(profile, 3, 9, 0.54, 0.92),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"/", ""});
    }

    SECTION("Ascending smooth slide with contiguous solver-clamped boundaries (5/9)")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        const std::array segs{
            PitchSegment{0.40, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.52, 9.0, true, 0.95, 0.05, false},
            PitchSegment{0.90, 9.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(audio, profile, 3, 5.0, 0.15, 0.35, segs);

        const std::array notes{
            makeNote(profile, 3, 5, 0.15, 0.52),
            makeNote(profile, 3, 9, 0.52, 0.90),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"/", ""});
    }

    SECTION("Descending smooth slide (9\\5)")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        const std::array segs{
            PitchSegment{0.42, 9.0, false, 1.0, 0.0, false},
            PitchSegment{0.55, 5.0, true, 0.94, 0.05, false},
            PitchSegment{0.92, 5.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(audio, profile, 3, 9.0, 0.15, 0.35, segs);

        const std::array notes{
            makeNote(profile, 3, 9, 0.15, 0.42),
            makeNote(profile, 3, 5, 0.55, 0.92),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"\\", ""});
    }

    SECTION("Staircase fretted guitar slide (5/9 across intermediate frets 6, 7, 8)")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 2, 0.0f);
        const std::array segs{
            PitchSegment{0.38, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.43, 6.0, false, 0.96, 0.04, true},
            PitchSegment{0.48, 7.0, false, 0.96, 0.04, true},
            PitchSegment{0.53, 8.0, false, 0.96, 0.04, true},
            PitchSegment{0.92, 9.0, false, 0.96, 0.04, true},
        };
        addContinuousStringPhrase(audio, profile, 2, 5.0, 0.15, 0.35, segs);

        const std::array notes{
            makeNote(profile, 2, 5, 0.15, 0.38),
            makeNote(profile, 2, 9, 0.53, 0.92),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"/", ""});
    }

    SECTION("Sustained single-semitone slide (5/6) and low-string slide (E2 3/7)")
    {
        std::vector<float> audio1(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        const std::array segs1{
            PitchSegment{0.40, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.50, 6.0, true, 0.95, 0.04, false},
            PitchSegment{0.88, 6.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(audio1, profile, 2, 5.0, 0.15, 0.35, segs1);
        const std::array notes1{
            makeNote(profile, 2, 5, 0.15, 0.40),
            makeNote(profile, 2, 6, 0.50, 0.88),
        };
        CHECK(cc::detectTechniques(audio1, notes1) == std::vector<std::string>{"/", ""});

        std::vector<float> audioLow(cc::kAnalysisRate + cc::kAnalysisRate / 2, 0.0f);
        const std::array segsLow{
            PitchSegment{0.45, 3.0, false, 1.0, 0.0, false},
            PitchSegment{0.62, 7.0, true, 0.95, 0.04, false},
            PitchSegment{1.05, 7.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(audioLow, profile, 6, 3.0, 0.15, 0.35, segsLow);
        const std::array notesLow{
            makeNote(profile, 6, 3, 0.15, 0.45),
            makeNote(profile, 6, 7, 0.62, 1.05),
        };
        CHECK(cc::detectTechniques(audioLow, notesLow) == std::vector<std::string>{"/", ""});
    }
}

TEST_CASE("Technique detector identifies clean hammer-ons, pull-offs and legato chains",
          "[technique_detection]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});

    SECTION("Clean ascending hammer-on (5h7) and open-string hammer-on (0h2)")
    {
        std::vector<float> audio(cc::kAnalysisRate, 0.0f);
        const std::array segs{
            PitchSegment{0.42, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.80, 7.0, false, 0.90, 0.25, false},
        };
        addContinuousStringPhrase(audio, profile, 2, 5.0, 0.15, 0.35, segs);

        const std::array notes{
            makeNote(profile, 2, 5, 0.15, 0.42),
            makeNote(profile, 2, 7, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"h", ""});

        std::vector<float> openAudio(cc::kAnalysisRate, 0.0f);
        const std::array openSegs{
            PitchSegment{0.42, 0.0, false, 1.0, 0.0, false},
            PitchSegment{0.80, 2.0, false, 0.88, 0.25, false},
        };
        addContinuousStringPhrase(openAudio, profile, 3, 0.0, 0.15, 0.35, openSegs);

        const std::array openNotes{
            makeNote(profile, 3, 0, 0.15, 0.42),
            makeNote(profile, 3, 2, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(openAudio, openNotes) == std::vector<std::string>{"h", ""});
    }

    SECTION("Clean descending pull-off (7p5) and pull-off to open string (2p0)")
    {
        std::vector<float> audio(cc::kAnalysisRate, 0.0f);
        const std::array segs{
            PitchSegment{0.42, 7.0, false, 1.0, 0.0, false},
            PitchSegment{0.80, 5.0, false, 1.08, 0.12, false},
        };
        addContinuousStringPhrase(audio, profile, 2, 7.0, 0.15, 0.35, segs);

        const std::array notes{
            makeNote(profile, 2, 7, 0.15, 0.42),
            makeNote(profile, 2, 5, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"p", ""});

        std::vector<float> openAudio(cc::kAnalysisRate, 0.0f);
        const std::array openSegs{
            PitchSegment{0.42, 2.0, false, 1.0, 0.0, false},
            PitchSegment{0.80, 0.0, false, 1.05, 0.10, false},
        };
        addContinuousStringPhrase(openAudio, profile, 3, 2.0, 0.15, 0.35, openSegs);

        const std::array openNotes{
            makeNote(profile, 3, 2, 0.15, 0.42),
            makeNote(profile, 3, 0, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(openAudio, openNotes) == std::vector<std::string>{"p", ""});
    }

    SECTION("Multi-note legato chains (5h7p5 and 5h7/10) preserve input index ordering")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 2, 0.0f);
        const std::array segs{
            PitchSegment{0.40, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.65, 7.0, false, 0.90, 0.22, false},
            PitchSegment{0.98, 5.0, false, 1.05, 0.10, false},
        };
        addContinuousStringPhrase(audio, profile, 2, 5.0, 0.15, 0.35, segs);

        const std::array notes{
            makeNote(profile, 2, 5, 0.15, 0.40),
            makeNote(profile, 2, 7, 0.40, 0.65),
            makeNote(profile, 2, 5, 0.65, 0.98),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"h", "p", ""});

        // Verify order mapping when input vector is passed out of chronological order.
        const std::array shuffled{notes[2], notes[0], notes[1]};
        CHECK(cc::detectTechniques(audio, shuffled) == std::vector<std::string>{"", "h", "p"});

        // Mixed chain: hammer-on followed by ascending slide (5h7/10).
        std::vector<float> mixedAudio(cc::kAnalysisRate + cc::kAnalysisRate / 2, 0.0f);
        const std::array mixedSegs{
            PitchSegment{0.38, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.64, 7.0, false, 0.90, 0.20, false},
            PitchSegment{0.76, 10.0, true, 0.95, 0.04, false},
            PitchSegment{1.15, 10.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(mixedAudio, profile, 2, 5.0, 0.15, 0.35, mixedSegs);
        const std::array mixedNotes{
            makeNote(profile, 2, 5, 0.15, 0.38),
            makeNote(profile, 2, 7, 0.38, 0.64),
            makeNote(profile, 2, 10, 0.76, 1.15),
        };
        CHECK(cc::detectTechniques(mixedAudio, mixedNotes) == std::vector<std::string>{"h", "/", ""});
    }
}

TEST_CASE("Technique detector abstains on re-picked same-string transitions (negative controls)",
          "[technique_detection]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});

    SECTION("Re-picked ascending and descending with pick transients")
    {
        std::vector<float> audioAsc(cc::kAnalysisRate, 0.0f);
        addPickedNote(audioAsc, profile, 2, 5, 0.15, 0.42, 0.35, true, 0.015, 0x1111u);
        addPickedNote(audioAsc, profile, 2, 7, 0.42, 0.80, 0.35, true, 0.015, 0x2222u);
        const std::array notesAsc{
            makeNote(profile, 2, 5, 0.15, 0.42),
            makeNote(profile, 2, 7, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(audioAsc, notesAsc) == std::vector<std::string>{"", ""});

        std::vector<float> audioDesc(cc::kAnalysisRate, 0.0f);
        addPickedNote(audioDesc, profile, 2, 7, 0.15, 0.42, 0.35, true, 0.015, 0x3333u);
        addPickedNote(audioDesc, profile, 2, 5, 0.42, 0.80, 0.35, true, 0.015, 0x4444u);
        const std::array notesDesc{
            makeNote(profile, 2, 7, 0.15, 0.42),
            makeNote(profile, 2, 5, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(audioDesc, notesDesc) == std::vector<std::string>{"", ""});
    }

    SECTION("Re-picked noiseless additive pluck with zero release gap (including open-to-fretted G3)")
    {
        std::vector<float> audio(cc::kAnalysisRate, 0.0f);
        addPickedNote(audio, profile, 3, 5, 0.15, 0.42, 0.35, false, 0.0);
        addPickedNote(audio, profile, 3, 7, 0.42, 0.80, 0.35, false, 0.0);
        const std::array notes{
            makeNote(profile, 3, 5, 0.15, 0.42),
            makeNote(profile, 3, 7, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});

        std::vector<float> openRepick(cc::kAnalysisRate, 0.0f);
        addPickedNote(openRepick, profile, 3, 0, 0.15, 0.42, 0.35, true, 0.010, 0x8881u);
        addPickedNote(openRepick, profile, 3, 2, 0.42, 0.80, 0.35, true, 0.010, 0x8882u);
        const std::array openNotes{
            makeNote(profile, 3, 0, 0.15, 0.42),
            makeNote(profile, 3, 2, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(openRepick, openNotes) == std::vector<std::string>{"", ""});
    }

    SECTION("Re-picked destination after a pitch glide (non-legato landing)")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        const std::array segs{
            PitchSegment{0.40, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.52, 9.0, true, 0.90, 0.08, false},
        };
        addContinuousStringPhrase(audio, profile, 3, 5.0, 0.15, 0.35, segs);
        // Hard fresh pick right at arrival.
        addPickedNote(audio, profile, 3, 9, 0.52, 0.92, 0.45, true, 0.015, 0x7777u);
        const std::array notes{
            makeNote(profile, 3, 5, 0.15, 0.40),
            makeNote(profile, 3, 9, 0.52, 0.92),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }

    SECTION("Same-fret repetition (5 -> 5)")
    {
        std::vector<float> audio(cc::kAnalysisRate, 0.0f);
        addPickedNote(audio, profile, 2, 5, 0.15, 0.42, 0.35, true);
        addPickedNote(audio, profile, 2, 5, 0.42, 0.80, 0.35, true);
        const std::array notes{
            makeNote(profile, 2, 5, 0.15, 0.42),
            makeNote(profile, 2, 5, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }
}

TEST_CASE("Technique detector abstains on unrelated and polyphonic transitions (negative controls)",
          "[technique_detection]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});

    SECTION("Different strings")
    {
        std::vector<float> audio(cc::kAnalysisRate, 0.0f);
        const std::array segs{
            PitchSegment{0.42, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.80, 7.0, false, 0.88, 0.25, false},
        };
        addContinuousStringPhrase(audio, profile, 2, 5.0, 0.15, 0.35, segs);
        // Solved on different strings -> must abstain.
        const std::array notes{
            makeNote(profile, 3, 5, 0.15, 0.42),
            makeNote(profile, 2, 7, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }

    SECTION("Silence gap between same-string notes")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        addPickedNote(audio, profile, 2, 5, 0.15, 0.40, 0.35, true);
        addPickedNote(audio, profile, 2, 7, 0.56, 0.92, 0.22, false);
        const std::array notes{
            makeNote(profile, 2, 5, 0.15, 0.40),
            makeNote(profile, 2, 7, 0.56, 0.92),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }

    SECTION("Wide non-legato jump (5 -> 12) and invalid open-string slide (0 -> 5)")
    {
        std::vector<float> jumpAudio(cc::kAnalysisRate, 0.0f);
        const std::array jumpSegs{
            PitchSegment{0.42, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.80, 12.0, false, 0.85, 0.25, false},
        };
        addContinuousStringPhrase(jumpAudio, profile, 2, 5.0, 0.15, 0.35, jumpSegs);
        const std::array jumpNotes{
            makeNote(profile, 2, 5, 0.15, 0.42),
            makeNote(profile, 2, 12, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(jumpAudio, jumpNotes) == std::vector<std::string>{"", ""});

        std::vector<float> openSlideAudio(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        const std::array openSlideSegs{
            PitchSegment{0.40, 0.0, false, 1.0, 0.0, false},
            PitchSegment{0.54, 5.0, true, 0.94, 0.05, false},
            PitchSegment{0.92, 5.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(openSlideAudio, profile, 3, 0.0, 0.15, 0.35, openSlideSegs);
        const std::array openSlideNotes{
            makeNote(profile, 3, 0, 0.15, 0.40),
            makeNote(profile, 3, 5, 0.54, 0.92),
        };
        CHECK(cc::detectTechniques(openSlideAudio, openSlideNotes) == std::vector<std::string>{"", ""});
    }

    SECTION("Polyphonic chord companion and sustaining bass note in solved notes")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        const std::array segs{
            PitchSegment{0.42, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.54, 9.0, true, 0.95, 0.05, false},
            PitchSegment{0.92, 9.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(audio, profile, 2, 5.0, 0.15, 0.35, segs);
        addPickedNote(audio, profile, 5, 0, 0.15, 0.92, 0.35, true);

        const std::array chordNotes{
            makeNote(profile, 5, 0, 0.15, 0.92),
            makeNote(profile, 2, 5, 0.15, 0.42),
            makeNote(profile, 2, 9, 0.54, 0.92),
        };
        CHECK(cc::detectTechniques(audio, chordNotes) == std::vector<std::string>{"", "", ""});
    }

    SECTION("Untranscribed polyphonic ringing second string in audio")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        const std::array segs{
            PitchSegment{0.42, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.54, 9.0, true, 0.95, 0.05, false},
            PitchSegment{0.92, 9.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(audio, profile, 2, 5.0, 0.15, 0.30, segs);
        // Strong untranscribed ringing lower string (A2 + D3 dyad) contaminating audio.
        addPickedNote(audio, profile, 5, 2, 0.10, 0.95, 0.32, false);

        const std::array notes{
            makeNote(profile, 2, 5, 0.15, 0.42),
            makeNote(profile, 2, 9, 0.54, 0.92),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }
}

TEST_CASE("Technique detector abstains on ambiguous transitions (negative controls)",
          "[technique_detection]")
{
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});

    SECTION("Softly re-picked note with moderate attack and mild pick transient")
    {
        std::vector<float> audio(cc::kAnalysisRate, 0.0f);
        addPickedNote(audio, profile, 2, 5, 0.15, 0.42, 0.35, true, 0.008, 0x5555u);
        // Softer re-pick (75% of initial amplitude) with lighter transient.
        addPickedNote(audio, profile, 2, 7, 0.42, 0.80, 0.26, true, 0.015, 0x6666u);

        const std::array notes{
            makeNote(profile, 2, 5, 0.15, 0.42),
            makeNote(profile, 2, 7, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }

    SECTION("Brief mute trough before a soft target attack")
    {
        std::vector<float> audio(cc::kAnalysisRate, 0.0f);
        const std::array segs{
            PitchSegment{0.42, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.80, 7.0, false, 0.88, 0.22, false},
        };
        addContinuousStringPhrase(audio, profile, 2, 5.0, 0.15, 0.35, segs);
        // Carve a 20 ms muted trough right before dst.onsetSec.
        const std::size_t muteStart = toSample(0.400);
        const std::size_t muteEnd = toSample(0.420);
        for (std::size_t i = muteStart; i < muteEnd; ++i)
            audio[i] *= 0.12f;

        const std::array notes{
            makeNote(profile, 2, 5, 0.15, 0.42),
            makeNote(profile, 2, 7, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }

    SECTION("Heavy background noise floor (low SNR)")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        const std::array segs{
            PitchSegment{0.42, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.54, 9.0, true, 0.95, 0.05, false},
            PitchSegment{0.92, 9.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(audio, profile, 3, 5.0, 0.15, 0.18, segs);

        DeterministicRng rng{0x99887766u};
        for (float& s : audio)
            s += static_cast<float>(0.22 * rng.nextUniform());

        const std::array notes{
            makeNote(profile, 3, 5, 0.15, 0.42),
            makeNote(profile, 3, 9, 0.54, 0.92),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }

    SECTION("Non-monotonic pitch wobble / bend-and-dip between endpoints")
    {
        std::vector<float> audio(cc::kAnalysisRate + cc::kAnalysisRate / 4, 0.0f);
        const std::array segs{
            PitchSegment{0.38, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.44, 7.5, true, 0.95, 0.04, false},
            PitchSegment{0.50, 5.5, true, 0.95, 0.04, false},
            PitchSegment{0.56, 9.0, true, 0.95, 0.04, false},
            PitchSegment{0.92, 9.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(audio, profile, 3, 5.0, 0.15, 0.35, segs);

        const std::array notes{
            makeNote(profile, 3, 5, 0.15, 0.38),
            makeNote(profile, 3, 9, 0.56, 0.92),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }

    SECTION("Ambiguous brief smeared glide (too smeared for h/p, too brief for sustained slide)")
    {
        std::vector<float> audio(cc::kAnalysisRate, 0.0f);
        const std::array segs{
            PitchSegment{0.40, 5.0, false, 1.0, 0.0, false},
            PitchSegment{0.425, 7.0, true, 0.94, 0.08, false},
            PitchSegment{0.82, 7.0, false, 1.0, 0.0, false},
        };
        addContinuousStringPhrase(audio, profile, 2, 5.0, 0.15, 0.35, segs);

        const std::array notes{
            makeNote(profile, 2, 5, 0.15, 0.40),
            makeNote(profile, 2, 7, 0.425, 0.82),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }

    SECTION("Audio pitch contradicts solved notes")
    {
        std::vector<float> audio(cc::kAnalysisRate, 0.0f);
        const std::array segs{
            PitchSegment{0.42, 3.0, false, 1.0, 0.0, false},
            PitchSegment{0.80, 5.0, false, 0.90, 0.25, false},
        };
        addContinuousStringPhrase(audio, profile, 2, 3.0, 0.15, 0.35, segs);

        // Notes claim frets 5 -> 7 while audio actually plays 3 -> 5.
        const std::array notes{
            makeNote(profile, 2, 5, 0.15, 0.42),
            makeNote(profile, 2, 7, 0.42, 0.80),
        };
        CHECK(cc::detectTechniques(audio, notes) == std::vector<std::string>{"", ""});
    }
}
