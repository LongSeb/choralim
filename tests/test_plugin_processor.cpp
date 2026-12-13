// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// ChoralimPluginProcessor (JUCE 8 DAW insert) smoke tests:
//   * reports 0 samples of latency (Insert Slot 1 before an amp sim),
//   * passes audio through bit-identically,
//   * performs zero heap allocations inside processBlock(),
//   * forwards channel 0 (Dry DI) to the DualPathRouter Tap A ring exactly,
//   * recalls an embedded, fully calibrated 7-string GuitarProfile from DAW
//     session state on a machine without the *.choralim-profile.json file,
//   * returns to an uncalibrated state (no profile, no profile ID) when the
//     host restores a session saved without calibration.
//
// Headless-safe: no editor is created and no audio device is opened; the JUCE
// message system is initialised only for the lifetime of each test case.

#include "PluginProcessor.h"

#include "choralim/shell/CalibrationBridge.h"
#include "choralim/shell/ProfileStore.h"

#include <choralim/core/calibration_session.hpp>
#include <choralim/core/guitar_profile.hpp>
#include <choralim/core/rt_safety.hpp>
#include <choralim/core/tuning.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace cc = choralim::core;

namespace
{

constexpr double kSampleRate = 48000.0;
constexpr int kBlockSize = 128;
constexpr int kBlocks = 64;

// Silent (non-aborting, non-allocating) violation handler: violations stay
// observable through getRealTimeAllocationCount() and fail the test cleanly.
void silentViolationHandler() noexcept {}

class ScopedSilentViolationHandler
{
public:
    ScopedSilentViolationHandler() noexcept { cc::setRTAllocViolationHandler(&silentViolationHandler); }
    ~ScopedSilentViolationHandler() { cc::setRTAllocViolationHandler(nullptr); }

    ScopedSilentViolationHandler(const ScopedSilentViolationHandler&) = delete;
    ScopedSilentViolationHandler& operator=(const ScopedSilentViolationHandler&) = delete;
};

// Deterministic, distinct content per channel (no subnormals, no -0.0f).
float sampleFor(int channel, int index)
{
    constexpr double twoPi = 2.0 * std::numbers::pi;
    const double t = static_cast<double>(index) / kSampleRate;
    const double f = 82.4069 * static_cast<double>(channel + 1);
    const double env = 0.3 + 0.5 * std::exp(-2.0 * t);
    return static_cast<float>(env * (0.7 * std::sin(twoPi * f * t + 0.25 * channel)
                                     + 0.2 * std::sin(twoPi * 3.0 * f * t)));
}

struct ProcessorFixture
{
    // Headless JUCE initialisation (MessageManager etc.) scoped to the test.
    juce::ScopedJuceInitialiser_GUI juceInit;
    std::unique_ptr<ChoralimPluginProcessor> processor = std::make_unique<ChoralimPluginProcessor>();

    void prepare()
    {
        processor->setRateAndBufferSizeDetails(kSampleRate, kBlockSize);
        processor->prepareToPlay(kSampleRate, kBlockSize);
    }

    int inputs() const { return processor->getTotalNumInputChannels(); }
    int outputs() const { return processor->getTotalNumOutputChannels(); }
    int bufferChannels() const { return std::max(inputs(), outputs()); }

    void drainTapA(std::vector<float>* sink = nullptr)
    {
        std::array<float, 512> chunk{};
        auto& router = processor->getRouter();
        for (;;)
        {
            const auto got = static_cast<std::size_t>(router.popTapASamples(std::span<float>(chunk)));
            if (got == 0)
                break;
            if (sink != nullptr)
                sink->insert(sink->end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(got));
        }
        cc::AudioBlockMetadata meta{};
        while (router.popTapAMetadata(meta))
        {
        }
    }

    ~ProcessorFixture()
    {
        if (processor != nullptr)
            processor->releaseResources();
        processor.reset(); // destroy before the JUCE initialiser shuts down
    }
};

struct RunResult
{
    std::uint64_t allocations = 0;
    bool inRealTimeSection = false;
    bool outputBitIdentical = true;
    int firstMismatchBlock = -1;
    int firstMismatchChannel = -1;
};

// Runs kBlocks blocks through processBlock() under an RTAllocGuard. All buffers
// are allocated before the guard; assertions happen after it.
RunResult runGuardedBlocks(ChoralimPluginProcessor& processor, int numChannels, int channelsToCompare)
{
    const auto totalSamples = static_cast<std::size_t>(kBlocks * kBlockSize);

    std::vector<std::vector<float>> source(static_cast<std::size_t>(numChannels), std::vector<float>(totalSamples));
    for (int ch = 0; ch < numChannels; ++ch)
        for (std::size_t i = 0; i < totalSamples; ++i)
            source[static_cast<std::size_t>(ch)][i] = sampleFor(ch, static_cast<int>(i));

    juce::AudioBuffer<float> buffer(numChannels, kBlockSize);
    juce::MidiBuffer midi;
    midi.ensureSize(256);

    RunResult result;
    {
        const cc::RTAllocGuard guard;
        cc::resetRealTimeAllocationCount();
        result.inRealTimeSection = cc::isInRealTimeSection();

        for (int b = 0; b < kBlocks; ++b)
        {
            const std::size_t offset = static_cast<std::size_t>(b) * static_cast<std::size_t>(kBlockSize);
            for (int ch = 0; ch < numChannels; ++ch)
                std::memcpy(buffer.getWritePointer(ch), source[static_cast<std::size_t>(ch)].data() + offset,
                            sizeof(float) * static_cast<std::size_t>(kBlockSize));

            midi.clear();
            processor.processBlock(buffer, midi);

            for (int ch = 0; ch < channelsToCompare; ++ch)
            {
                const bool same = std::memcmp(buffer.getReadPointer(ch),
                                              source[static_cast<std::size_t>(ch)].data() + offset,
                                              sizeof(float) * static_cast<std::size_t>(kBlockSize)) == 0;
                if (!same && result.outputBitIdentical)
                {
                    result.outputBitIdentical = false;
                    result.firstMismatchBlock = b;
                    result.firstMismatchChannel = ch;
                }
            }
        }

        result.allocations = static_cast<std::uint64_t>(cc::getRealTimeAllocationCount());
    }
    return result;
}

} // namespace

TEST_CASE("ChoralimPluginProcessor reports zero latency", "[plugin][latency]")
{
    ProcessorFixture fx;
    fx.prepare();

    CHECK(fx.processor->getLatencySamples() == 0);
    CHECK(fx.inputs() >= 1);
    CHECK(fx.outputs() >= 1);
}

TEST_CASE("ChoralimPluginProcessor passes audio bit-identically with zero RT allocations",
          "[plugin][passthrough][rt][alloc]")
{
    const ScopedSilentViolationHandler silent;
    ProcessorFixture fx;
    fx.prepare();
    REQUIRE(fx.processor->getLatencySamples() == 0);

    const int numChannels = fx.bufferChannels();
    const int compared = std::min(fx.inputs(), fx.outputs());
    REQUIRE(numChannels >= 1);
    REQUIRE(compared >= 1);

    fx.drainTapA();
    const RunResult r = runGuardedBlocks(*fx.processor, numChannels, compared);
    fx.drainTapA();

    INFO("channels in buffer " << numChannels << ", compared " << compared
         << ", first mismatch block " << r.firstMismatchBlock << " channel " << r.firstMismatchChannel);
    CHECK(r.inRealTimeSection);
    REQUIRE(r.allocations == 0);
    CHECK(r.outputBitIdentical);
}

TEST_CASE("ChoralimPluginProcessor forwards exact channel-0 Dry DI to Tap A", "[plugin][tapA]")
{
    const ScopedSilentViolationHandler silent;
    ProcessorFixture fx;
    fx.prepare();

    // The plugin ships with a lossless Tap A (0 dB trim, DC filter off), so the
    // DAW's channel 0 must arrive sample-for-sample with no configuration.
    const auto& router = fx.processor->getRouter();
    REQUIRE(router.getInputTrimDb() == 0.0f);
    REQUIRE_FALSE(router.isDcFilterEnabled());

    const int numChannels = fx.bufferChannels();
    const int compared = std::min(fx.inputs(), fx.outputs());
    REQUIRE(numChannels >= 1);

    fx.drainTapA();
    const RunResult r = runGuardedBlocks(*fx.processor, numChannels, compared);

    std::vector<float> tapA;
    tapA.reserve(static_cast<std::size_t>(kBlocks * kBlockSize));
    fx.drainTapA(&tapA);

    CHECK(r.allocations == 0);
    CHECK(r.outputBitIdentical);

    REQUIRE(tapA.size() == static_cast<std::size_t>(kBlocks * kBlockSize));
    std::size_t firstMismatch = tapA.size();
    for (std::size_t i = 0; i < tapA.size(); ++i)
    {
        const float expected = sampleFor(0, static_cast<int>(i));
        if (std::memcmp(&tapA[i], &expected, sizeof(float)) != 0)
        {
            firstMismatch = i;
            break;
        }
    }
    INFO("first Tap A mismatch at sample " << firstMismatch);
    CHECK(firstMismatch == tapA.size());
}


// =============================================================================
// DAW session state recall. The ProfileStore directory is redirected to an
// empty temp folder, so recall can only come from the JSON embedded in the
// host state blob, and the user's real profiles are never read or written.
// =============================================================================
namespace
{

namespace profiles = choralim::shell::profiles;
using Catch::Approx;

const juce::Identifier kIdKey { "activeProfileId" };
const juce::Identifier kJsonKey { "profileJson" };

struct ScopedEmptyProfileDir
{
    juce::File previous = profiles::profilesDirectoryOverride();
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("choralim-state-test-" + juce::Uuid().toDashedString());
    ScopedEmptyProfileDir() { profiles::profilesDirectoryOverride() = dir; }
    ~ScopedEmptyProfileDir()
    {
        profiles::profilesDirectoryOverride() = previous;
        dir.deleteRecursively();
    }
};

// Calibrated 7-string Drop A profile with measured values that differ from anything
// makeDefaultGuitarProfile would regenerate, so a match proves real recall.
cc::GuitarProfile makeCalibratedSevenString(const juce::String& id)
{
    auto p = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7"), "QA Seven-String", 673.1, "Bridge");
    p.profileId = id.toStdString();
    p.createdUtc = "2026-12-12T12:00:00Z";
    p.inputEnvironment.noiseFloorDbfs = -71.5f;
    for (auto& s : p.strings)
    {
        const double k = static_cast<double>(s.stringIndex);
        s.f0Hz *= std::pow(2.0, (0.7 * k - 2.3) / 1200.0); // a few cents of real detune
        s.fletcherB0 = 3.1e-5 + 1.37e-5 * k;
        s.fretScalingGamma = 1.9 + 0.025 * k;
        s.partialFrequenciesHz = { s.f0Hz, 2.0002 * s.f0Hz };
        s.calibrated = true;
    }
    return p;
}

juce::MemoryBlock saveState(ChoralimPluginProcessor& p)
{
    juce::MemoryBlock block;
    p.getStateInformation(block);
    return block;
}

void restoreState(ChoralimPluginProcessor& p, const juce::MemoryBlock& block)
{
    p.setStateInformation(block.getData(), static_cast<int>(block.getSize()));
}

juce::ValueTree decodeState(const juce::MemoryBlock& block)
{
    const auto xml = juce::AudioProcessor::getXmlFromBinary(block.getData(), static_cast<int>(block.getSize()));
    return xml != nullptr ? juce::ValueTree::fromXml(*xml) : juce::ValueTree {};
}

void checkRecalled(ChoralimPluginProcessor& p, const cc::GuitarProfile& want)
{
    CHECK(p.getActiveProfileId() == juce::String(want.profileId));
    const auto snap = p.getCalibrationSession().getSnapshot();
    CHECK(snap.phase == cc::CalibrationPhase::Completed);
    CHECK(snap.profile.isFullyCalibrated());
    CHECK(snap.profile.profileId == want.profileId);
    CHECK(snap.profile.instrument.name == want.instrument.name);
    CHECK(snap.profile.instrument.tuningPresetId == "drop-a-7");
    CHECK(snap.profile.instrument.stringCount == 7);
    CHECK(snap.profile.inputEnvironment.noiseFloorDbfs == Approx(-71.5f));
    REQUIRE(snap.profile.strings.size() == 7);
    for (const auto& w : want.strings)
    {
        INFO("string " << static_cast<int>(w.stringIndex));
        const auto* g = snap.profile.findString(w.stringIndex);
        REQUIRE(g != nullptr);
        CHECK(g->calibrated);
        CHECK(g->midiNote == w.midiNote);
        CHECK(g->targetHz == Approx(w.targetHz).epsilon(1e-9));
        CHECK(g->f0Hz == Approx(w.f0Hz).epsilon(1e-9));
        CHECK(g->fletcherB0 == Approx(w.fletcherB0).epsilon(1e-9));
        CHECK(g->fretScalingGamma == Approx(w.fretScalingGamma).epsilon(1e-9));
        CHECK(g->partialFrequenciesHz.size() == w.partialFrequenciesHz.size());
    }
}

// Uncalibrated: no ID, no calibrated string, not Completed, and a re-save carries neither key.
void checkUncalibrated(ChoralimPluginProcessor& p)
{
    CHECK(p.getActiveProfileId().isEmpty());
    const auto snap = p.getCalibrationSession().getSnapshot();
    CHECK(snap.phase != cc::CalibrationPhase::Completed);
    CHECK_FALSE(snap.profile.isFullyCalibrated());
    CHECK(std::none_of(snap.profile.strings.begin(), snap.profile.strings.end(),
                       [](const cc::StringCalibrationProfile& s) { return s.calibrated; }));
    const auto resaved = decodeState(saveState(p));
    REQUIRE(resaved.isValid());
    CHECK_FALSE(resaved.hasProperty(kIdKey));
    CHECK_FALSE(resaved.hasProperty(kJsonKey));
}

} // namespace

TEST_CASE("CalibrationBridge carries a free F-sharp and pluck guidance separately",
          "[plugin][calibration][bridge]")
{
    cc::CalibrationSession session;
    const double hz = cc::Tuning::midiToHz(54);
    std::vector<float> audio(24000);
    for (std::size_t i = 0; i < audio.size(); ++i)
        audio[i] = static_cast<float>(0.15 * std::sin(2 * std::numbers::pi * hz * i / kSampleRate));
    session.processSamples(audio, kSampleRate);
    auto snapshot = session.getSnapshot();
    REQUIRE_FALSE(snapshot.active);
    const auto idle = choralim::shell::serializeCalibrationSnapshot(snapshot, {});
    CHECK(static_cast<bool>(idle["liveTuner"]["valid"]));
    CHECK(static_cast<double>(idle["liveTuner"]["frequencyHz"]) == Approx(hz).margin(0.15));
    CHECK(idle.hasProperty("captureHint"));
    CHECK(idle["captureHint"].toString().isEmpty());
    snapshot.captureHint = "Mute the strings and pluck again.";
    const auto waiting = choralim::shell::serializeCalibrationSnapshot(snapshot, {});
    CHECK(waiting["captureHint"].toString() == snapshot.captureHint.c_str());
    CHECK(waiting["lastRejectionReason"].toString().isEmpty());
}

TEST_CASE("CalibrationBridge keeps the WebView's numbered Hz targets and fretted pass",
          "[plugin][calibration][bridge]")
{
    const ScopedEmptyProfileDir emptyStore;
    ProcessorFixture fx;
    fx.prepare();
    choralim::shell::CalibrationBridge bridge(*fx.processor, [] {});
    const auto request = juce::JSON::parse(R"({
        "stringCount": 7, "presetId": "b-standard-7", "enableFret12Pass": true,
        "strings": [{"stringNumber": 6, "midiNote": 40, "targetHz": 82.125}]
    })");
    const auto response = bridge.configure(request);
    REQUIRE(static_cast<bool>(response["enableFret12Pass"]));
    const auto profile = response["profile"];
    const auto* strings = profile["strings"].getArray();
    REQUIRE(strings != nullptr);
    REQUIRE(strings->size() == 7);
    const auto sixth = std::find_if(strings->begin(), strings->end(), [](const juce::var& item) {
        return static_cast<int>(item["stringIndex"]) == 6;
    });
    REQUIRE(sixth != strings->end());
    CHECK(static_cast<double>((*sixth)["targetHz"]) == Approx(82.125));
    const auto snapshot = fx.processor->getCalibrationSession().getSnapshot();
    REQUIRE(snapshot.profile.findString(6) != nullptr);
    CHECK(snapshot.profile.findString(6)->targetHz == Approx(82.125));
}

TEST_CASE("ChoralimPluginProcessor recalls an embedded calibrated 7-string profile with no local profile file",
          "[plugin][state][calibration]")
{
    const ScopedEmptyProfileDir emptyStore;
    ProcessorFixture fx;
    fx.prepare();

    const juce::String id = "qa-seven-" + juce::Uuid().toDashedString().toLowerCase();
    REQUIRE(profiles::sanitiseProfileId(id) == id);
    const auto profile = makeCalibratedSevenString(id);
    REQUIRE(profile.isFullyCalibrated());

    fx.processor->getCalibrationSession().loadProfile(profile);
    fx.processor->setActiveProfileId(id);
    const auto saved = saveState(*fx.processor);

    const auto tree = decodeState(saved);
    REQUIRE(tree.hasProperty(kJsonKey));
    CHECK(tree.getProperty(kIdKey).toString() == id);
    REQUIRE_FALSE(profiles::profileFileForId(id).exists());

    // "Another machine": fresh instance, state restored before prepareToPlay as hosts do.
    auto restored = std::make_unique<ChoralimPluginProcessor>();
    const auto revision = restored->getStateRevision();
    restoreState(*restored, saved);
    CHECK(restored->getStateRevision() > revision);
    checkRecalled(*restored, profile);
    CHECK_FALSE(profiles::profileFileForId(id).exists()); // recall must not write a file

    restored->setRateAndBufferSizeDetails(kSampleRate, kBlockSize);
    restored->prepareToPlay(kSampleRate, kBlockSize);
    checkRecalled(*restored, profile);

    // Re-saving on that machine embeds the profile again (lossless round trip).
    const auto again = decodeState(saveState(*restored));
    const auto reparsed = cc::guitarProfileFromJson(again.getProperty(kJsonKey).toString().toStdString());
    REQUIRE(reparsed.has_value());
    CHECK(reparsed->strings.size() == 7);
    CHECK(reparsed->isFullyCalibrated());

    // Recalibrating a guitar after saving a DAW project must not change the
    // project's measurements when it is next opened on the same machine.
    auto newer = profile;
    newer.instrument.name = "New strings";
    newer.strings.front().fletcherB0 *= 1.5;
    REQUIRE(profiles::saveProfile(newer).isEmpty());
    const auto local = profiles::loadProfile(id);
    REQUIRE(local.has_value());
    REQUIRE(local->instrument.name == newer.instrument.name);
    restoreState(*restored, saved);
    checkRecalled(*restored, profile);

    restored->releaseResources();
    restored.reset();
}

TEST_CASE("ChoralimPluginProcessor returns to an uncalibrated state (no profile, no ID) on session recall",
          "[plugin][state][calibration]")
{
    const ScopedEmptyProfileDir emptyStore;
    ProcessorFixture fx;
    fx.prepare();

    // What a host stores for an instance that was never calibrated.
    juce::MemoryBlock uncalibrated;
    {
        ChoralimPluginProcessor pristine;
        uncalibrated = saveState(pristine);
    }
    REQUIRE(decodeState(uncalibrated).isValid());

    const juce::String id = "qa-seven-" + juce::Uuid().toDashedString().toLowerCase();
    const auto profile = makeCalibratedSevenString(id);
    fx.processor->getCalibrationSession().loadProfile(profile);
    fx.processor->setActiveProfileId(id);
    const auto calibrated = saveState(*fx.processor);

    // calibrated -> uncalibrated -> calibrated -> uncalibrated (DAW undo / A-B session switching).
    restoreState(*fx.processor, uncalibrated);
    checkUncalibrated(*fx.processor);

    restoreState(*fx.processor, calibrated);
    checkRecalled(*fx.processor, profile);

    restoreState(*fx.processor, uncalibrated);
    checkUncalibrated(*fx.processor);
}
