// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// ChoralimPluginProcessor (JUCE 8 DAW insert) smoke tests:
//   * reports 0 samples of latency (Insert Slot 1 before an amp sim),
//   * passes audio through bit-identically,
//   * performs zero heap allocations inside processBlock(),
//   * routes dry input for explicit calibration and gates one-shot take capture,
//   * turns a live mock-host guitar take into playable tablature off the callback,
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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <thread>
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

    // Only opening the tuner enables this ring. It is independent of recording.
    fx.processor->setCalibrationListening(true);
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

namespace
{
struct InsertPlayHead final : juce::AudioPlayHead {
    bool available = true;
    PositionInfo current;
    juce::Optional<PositionInfo> getPosition() const override
    {
        if (available)
            return current;
        return {};
    }
    void transport(bool playing, bool recording)
    {
        current.setIsPlaying(playing);
        current.setIsRecording(recording);
    }
};

PluginTake::Snapshot awaitResult(const ChoralimPluginProcessor& processor)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    auto result = processor.getTake();
    while (result.phase == PluginTake::Phase::transcribing && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        result = processor.getTake();
    }
    return result;
}
} // namespace

TEST_CASE("Insert capture requires both an explicit instance arm and a live recording playhead",
          "[plugin][capture][rt]")
{
    const ScopedSilentViolationHandler silent;
    InsertPlayHead host;
    ProcessorFixture fx;
    ProcessorFixture other;
    fx.prepare();
    other.prepare();
    auto& p = *fx.processor;
    auto run = [&] {
        const auto r = runGuardedBlocks(p, fx.bufferChannels(), fx.inputs());
        CHECK(r.allocations == 0);
        CHECK(r.outputBitIdentical);
        CHECK(p.getLatencySamples() == 0);
    };
    host.transport(true, true);
    p.setPlayHead(&host);
    other.processor->setPlayHead(&host);
    run();
    CHECK(p.getTake().phase == PluginTake::Phase::idle);
    CHECK(p.getTake().samples == 0);
    CHECK(p.getRouter().tapAAvailableSamples() == 0);
    CHECK(p.getTelemetrySnapshot().totalSamplesProcessed == 0);

    const auto saved = saveState(p);
    REQUIRE(p.armTake(false));
    CHECK_FALSE(p.armTake(false));
    CHECK(saveState(p) == saved);
    p.setPlayHead(nullptr);
    run();
    p.setPlayHead(&host);
    host.available = false;
    run();
    host.available = true;
    host.transport(false, true);
    run();
    host.transport(true, false);
    run();
    CHECK(p.getTake().phase == PluginTake::Phase::armed);
    CHECK(p.getTake().samples == 0);

    host.transport(true, true);
    run();
    REQUIRE(p.getTake().phase == PluginTake::Phase::recording);
    REQUIRE(p.getTake().samples == kBlocks * kBlockSize);
    CHECK(p.getRouter().tapAAvailableSamples() == 0);
    CHECK(saveState(p) == saved);
    const auto second = runGuardedBlocks(*other.processor, other.bufferChannels(), other.inputs());
    CHECK(second.outputBitIdentical);
    CHECK(other.processor->getTake().samples == 0);
    host.available = false;
    run();
    host.available = true;
    run(); // A later punch cannot reuse consent.
    CHECK(p.getTake().samples == kBlocks * kBlockSize);
    restoreState(p, saved);
    run();
    CHECK(p.getTake().phase == PluginTake::Phase::idle);
    CHECK(p.getTake().samples == 0);
    CHECK(p.getTake().tab.isEmpty());
}

TEST_CASE("A live Drop A punch on input 2 is resampled and solved with the armed profile",
          "[plugin][capture][transcription]")
{
    constexpr int rate = 44100;
    InsertPlayHead host;
    ProcessorFixture fx;
    auto& p = *fx.processor;
    REQUIRE(fx.inputs() == 2);
    p.setRateAndBufferSizeDetails(rate, 512);
    p.prepareToPlay(rate, 512);
    p.setTapAInputChannel(1);
    p.setPlayHead(&host);
    host.transport(true, true);
    p.getCalibrationSession().loadProfile(cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7")));
    REQUIRE(p.armTake(false));
    p.getCalibrationSession().loadProfile(cc::makeDefaultGuitarProfile(cc::Tuning{}));

    juce::MidiBuffer midi;
    juce::AudioBuffer<float> buffer(2, 512);
    for (int offset = 0; offset < rate; offset += 512) {
        const int count = std::min(512, rate - offset);
        buffer.setSize(2, count, false, false, true);
        buffer.clear();
        for (int i = 0; i < count; ++i) {
            if (offset + i < rate / 5)
                continue;
            const double t = static_cast<double>(offset + i - rate / 5) / rate;
            for (int k = 1; k <= 8; ++k)
                buffer.addSample(1, i, static_cast<float>(
                    0.25 * std::sin(2.0 * std::numbers::pi * 55.0 * k * t) * std::exp(-1.8 * t) / k));
        }
        host.current.setTimeInSamples(12345 + offset);
        p.processBlock(buffer, midi);
    }
    host.transport(false, false);
    p.processBlock(buffer, midi);
    const auto result = awaitResult(p);
    INFO(result.error.toStdString());
    REQUIRE(result.phase == PluginTake::Phase::ready);
    CHECK(result.samples == rate);
    CHECK(result.sampleRate == rate);
    CHECK(result.tuning == "drop-a-7");
    CHECK(result.channel == 1);
    CHECK(result.notes == 1);
    CHECK(result.tab.contains("7|-0-"));
    CHECK_FALSE(p.armTake(false));
    p.clearTake();
    CHECK(p.getTake().tab.isEmpty());
}

TEST_CASE("Host boundaries stop an insert punch without collecting another sample",
          "[plugin][capture][transport]")
{
    InsertPlayHead host;
    ProcessorFixture fx;
    fx.prepare();
    auto& p = *fx.processor;
    host.transport(true, true);
    p.setPlayHead(&host);
    juce::AudioBuffer<float> buffer(fx.bufferChannels(), kBlockSize);
    buffer.clear();
    buffer.setSample(0, 0, 0.125f);
    juce::MidiBuffer midi;
    REQUIRE(p.armTake(false));
    host.current.setTimeInSamples(1000);
    p.processBlock(buffer, midi);
    REQUIRE(p.getTake().samples == kBlockSize);
    host.current.setTimeInSamples(1000 + kBlockSize);
    SECTION("bypass") { p.processBlockBypassed(buffer, midi); }
    SECTION("offline render") {
        p.setNonRealtime(true);
        p.processBlock(buffer, midi);
        p.setNonRealtime(false);
    }
    SECTION("playback continues after punch-out") {
        host.transport(true, false);
        p.processBlock(buffer, midi);
    }
    SECTION("record enabled while stopped") {
        host.transport(false, true);
        p.processBlock(buffer, midi);
    }
    SECTION("lost playhead") {
        p.setPlayHead(nullptr);
        p.processBlock(buffer, midi);
    }
    SECTION("loop wrap") {
        host.current.setTimeInSamples(200);
        p.processBlock(buffer, midi);
    }
    SECTION("input change") { p.setTapAInputChannel(1); }
    SECTION("reset") { p.reset(); }
    SECTION("reprepare") { p.prepareToPlay(96000, 512); }
    SECTION("resource release") { p.releaseResources(); }
    SECTION("explicit finish") { p.finishTake(); }
    host.transport(true, true);
    p.setPlayHead(&host);
    p.processBlock(buffer, midi);
    CHECK(buffer.getSample(0, 0) == 0.125f);
    CHECK(p.getTake().samples == kBlockSize);
    CHECK(p.getTake().sampleRate == kSampleRate);
    CHECK(p.getTake().phase != PluginTake::Phase::recording);
}

TEST_CASE("Insert arms only with a valid real-time configuration and forgets waiting consent",
          "[plugin][capture][transport]")
{
    InsertPlayHead host;
    ProcessorFixture fx;
    auto& p = *fx.processor;
    CHECK_FALSE(p.armTake(false));
    p.prepareToPlay(0, 512);
    CHECK_FALSE(p.armTake(false));
    fx.prepare();
    p.setNonRealtime(true);
    CHECK_FALSE(p.armTake(false));
    p.setNonRealtime(false);
    p.setCalibrationListening(true);
    CHECK_FALSE(p.armTake(false));
    p.setCalibrationListening(false);
    REQUIRE(p.armTake(false));
    p.finishTake();
    host.transport(true, true);
    p.setPlayHead(&host);
    juce::AudioBuffer<float> buffer(fx.bufferChannels(), kBlockSize);
    buffer.clear();
    juce::MidiBuffer midi;
    p.processBlock(buffer, midi);
    CHECK(p.getTake().phase == PluginTake::Phase::idle);
    CHECK(p.getTake().samples == 0);
}

TEST_CASE("The insert clips an oversized last block exactly at the take limit",
          "[plugin][capture][limit]")
{
    constexpr int rate = 8000;
    constexpr int capacity = rate * PluginTake::maxSeconds;
    InsertPlayHead host;
    ProcessorFixture fx;
    auto& p = *fx.processor;
    host.transport(true, true);
    p.setPlayHead(&host);
    p.setRateAndBufferSizeDetails(rate, 512);
    p.prepareToPlay(rate, 512);
    REQUIRE(p.armTake(false));
    juce::AudioBuffer<float> buffer(2, capacity + 17);
    buffer.clear();
    juce::MidiBuffer midi;
    p.processBlock(buffer, midi);
    const auto limited = p.getTake();
    CHECK(limited.samples == capacity);
    CHECK(limited.phase != PluginTake::Phase::recording);
    p.processBlock(buffer, midi);
    CHECK(p.getTake().samples == capacity);
    p.clearTake();
    CHECK(p.getTake().samples == 0);
}

TEST_CASE("Companion mode requires fresh per-track pulses during the same DAW punch", "[plugin][capture][rt]")
{
    const ScopedSilentViolationHandler silent;
    InsertPlayHead host;
    ProcessorFixture fx;
    fx.prepare();
    auto& p = *fx.processor;
    auto* gate = p.getParameters()[0];
    REQUIRE(gate->getName(64) == "Choralim track gate");
    p.setPlayHead(&host);
    host.transport(true, true);
    const auto run = [&](float value) {
        gate->setValueNotifyingHost(value);
        const auto result = runGuardedBlocks(p, fx.bufferChannels(), fx.inputs());
        CHECK(result.allocations == 0);
        CHECK(result.outputBitIdentical);
    };
    run(0.5f);
    run(1.0f);
    REQUIRE(p.armTake());
    run(1.0f);
    run(1.0f);
    run(0.0f);
    CHECK(p.getTake().samples == 0);
    run(0.5f); // A single pulse on an earlier punch must expire on stop.
    host.transport(true, false);
    run(1.0f);
    run(0.5f);
    host.transport(true, true);
    run(1.0f);
    CHECK(p.getTake().samples == 0);
    run(0.5f);
    CHECK(p.getTake().samples == kBlocks * kBlockSize);
    run(1.0f);
    const auto recorded = p.getTake().samples;
    REQUIRE(recorded == 2 * kBlocks * kBlockSize);
    SECTION("An explicit track disarm closes this punch immediately") {
        run(0.0f);
        CHECK(p.getTake().samples == recorded);
    }
    SECTION("A frozen companion cannot run past its signal lifetime") {
        run(1.0f);
        CHECK(p.getTake().samples <= recorded + static_cast<std::size_t>(kSampleRate * 0.2) - kBlocks * kBlockSize);
    }
    const auto stopped = p.getTake().samples;
    run(0.5f);
    run(1.0f);
    CHECK(p.getTake().samples == stopped);
    CHECK(p.getTake().phase != PluginTake::Phase::recording);
}

TEST_CASE("An insert rejects mismatched buses and never substitutes a missing input", "[plugin][routing]")
{
    InsertPlayHead host;
    ProcessorFixture fx;
    auto& p = *fx.processor;
    using Set = juce::AudioChannelSet;
    CHECK(p.getName() == "Choralim");
    CHECK(p.hasEditor());
    CHECK_FALSE(p.acceptsMidi());
    CHECK_FALSE(p.producesMidi());
    CHECK_FALSE(p.isMidiEffect());
    CHECK(p.getTailLengthSeconds() == 0.);
    CHECK(p.getNumPrograms() == 1);
    CHECK(p.getCurrentProgram() == 0);
    CHECK_FALSE(p.isBusesLayoutSupported({{Set::mono()}, {Set::stereo()}}));
    CHECK_FALSE(p.isBusesLayoutSupported({{Set::stereo()}, {Set::create5point1()}}));
    CHECK(p.isBusesLayoutSupported({{Set::mono()}, {Set::mono()}}));
    REQUIRE(p.setBusesLayout({{Set::stereo()}, {Set::stereo()}}));
    p.prepareToPlay(48000, 64);
    host.current.setBpm(105.);
    host.current.setPpqPosition(15.);
    host.current.setTimeSignature(juce::AudioPlayHead::TimeSignature{3, 4});
    host.transport(true, true);
    p.setPlayHead(&host);
    p.setTapAInputChannel(1);
    REQUIRE(p.armTake(false));
    juce::AudioBuffer<float> mono(1, 64);
    mono.clear();
    juce::MidiBuffer midi;
    p.processBlock(mono, midi);
    CHECK(p.getTake().phase != PluginTake::Phase::recording);
    CHECK(p.getLastHostTransport().bpm == 105.);
    p.setPlayHead(nullptr);
    p.releaseResources();
    REQUIRE(p.setBusesLayout({{Set::mono()}, {Set::mono()}}));
    p.prepareToPlay(44100, 64);
    CHECK(p.getTapAInputChannel() == 0);
    p.getCalibrationSession().startSession();
    p.prepareToPlay(48000, 64);
    CHECK_FALSE(p.getCalibrationSession().getSnapshot().active);
}
