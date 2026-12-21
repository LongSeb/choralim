// SPDX-License-Identifier: GPL-3.0-or-later

#include "PluginProcessor.h"

#include "PluginEditor.h"

#include <choralim/core/rt_safety.hpp>
#include <choralim/core/version.hpp>
#include <choralim/shell/CalibrationBridge.h>
#include <choralim/shell/ProfileStore.h>
#include <choralim/shell/TapAWorker.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace {

constexpr double kFallbackSampleRate = 48000.0;

const juce::Identifier kStateType { "ChoralimPluginState" };
const juce::Identifier kStateVersion { "version" };
const juce::Identifier kStateInputTrimDb { "inputTrimDb" };
const juce::Identifier kStateDcFilterEnabled { "dcFilterEnabled" };
const juce::Identifier kStateTheme { "theme" };
const juce::Identifier kStateActiveProfileId { "activeProfileId" };
const juce::Identifier kStateProfileJson { "profileJson" };
const juce::Identifier kStateTapAInputChannel { "tapAInputChannel" };
const juce::Identifier kStateEnableFret12Pass { "calibrationEnableFret12Pass" };
const juce::Identifier kStatePlucksPerString { "calibrationPlucksPerString" };

/// Copies the host transport into the Tap A metadata record. juce::AudioPlayHead::PositionInfo
/// and juce::Optional are plain value types, so this never allocates.
bool readPlayHead(juce::AudioPlayHead* playHead, choralim::core::AudioBlockMetadata& metadata,
                  std::optional<std::int64_t>& samplePosition) noexcept
{
    if (playHead == nullptr)
        return false;

    const auto position = playHead->getPosition();
    if (!position.hasValue())
        return false;
    if (const auto time = position->getTimeInSamples(); time.hasValue())
        samplePosition = *time;

    if (const auto bpm = position->getBpm(); bpm.hasValue() && std::isfinite(*bpm) && *bpm > 0.0)
        metadata.bpm = *bpm;

    if (const auto ppq = position->getPpqPosition(); ppq.hasValue() && std::isfinite(*ppq))
        metadata.ppqPosition = *ppq;

    if (const auto signature = position->getTimeSignature(); signature.hasValue()) {
        if (signature->numerator > 0 && signature->denominator > 0) {
            metadata.timeSigNumerator = static_cast<std::int32_t>(signature->numerator);
            metadata.timeSigDenominator = static_cast<std::int32_t>(signature->denominator);
        }
    }

    metadata.isPlaying = position->getIsPlaying();
    metadata.isRecording = position->getIsRecording();
    return true;
}

} // namespace

//==============================================================================================
ChoralimPluginProcessor::ChoralimPluginProcessor()
    : juce::AudioProcessor(BusesProperties()
                               .withInput("Input", juce::AudioChannelSet::stereo(), true)
                               .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      router_(std::make_unique<choralim::core::DualPathRouter>()),
      calibrationSession_(std::make_unique<choralim::core::CalibrationSession>()),
      worker_(std::make_unique<choralim::shell::TapAWorker>("Choralim Plugin Calibration Worker",
                                                            *router_,
                                                            *calibrationSession_,
                                                            sampleRate_))
{
    trackSignal_ = new juce::AudioParameterFloat(juce::ParameterID{"choralimTrackGate", 1},
        "Choralim track gate", juce::NormalisableRange<float>{0.0f, 1.0f}, 0.0f);
    addParameter(trackSignal_);
    setLatencySamples(0);

    // Insert-slot defaults: Tap A is the untouched DAW signal, no monitor bus (the DAW owns the
    // output path, so the router's Tap B outputs are never wired in the plugin).
    router_->setDcFilterEnabled(false);
    router_->setInputTrimDb(0.0f);
    router_->setMonitorPassthroughEnabled(false);
}

ChoralimPluginProcessor::~ChoralimPluginProcessor()
{
    stopWorker();
}

const juce::String ChoralimPluginProcessor::getName() const
{
    return "Choralim";
}

//==============================================================================================
void ChoralimPluginProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    // DualPathRouter::prepare() must not race the worker; the host guarantees processBlock is
    // not running here.
    take_.prepare(sampleRate);
    if (getTotalNumInputChannels() == 1)
        setTapAInputChannel(0);
    transport_.store(Transport::unknown);
    stopWorker();

    const double effectiveSampleRate = (std::isfinite(sampleRate) && sampleRate > 0.0)
                                           ? sampleRate
                                           : kFallbackSampleRate;
    const double previousSampleRate = sampleRate_.exchange(effectiveSampleRate, std::memory_order_relaxed);

    router_->prepare(effectiveSampleRate, static_cast<std::uint32_t>(std::max(samplesPerBlock, 1)));

    // A host clock change mid-pluck would mix sample rates inside one capture; abandon the guided
    // session instead of committing a corrupted measurement.
    if (std::abs(previousSampleRate - effectiveSampleRate) > 0.5 && calibrationSession_->getSnapshot().active)
        calibrationSession_->cancelSession();
    calibrationSession_->setSampleRate(effectiveSampleRate);
    setLatencySamples(0);

    startWorkerIfHosted();
}

void ChoralimPluginProcessor::releaseResources()
{
    take_.prepare(0);
    transport_.store(Transport::unknown);
    stopWorker();
}

bool ChoralimPluginProcessor::armTake(bool requireTrack)
{
    const auto snapshot = calibrationSession_->getSnapshot();
    const auto channel = getTapAInputChannel();
    if (snapshot.active || calibrationListening_.load() || isNonRealtime() ||
        transport_.load() == Transport::bypassed ||
        isSuspended() || channel >= getTotalNumInputChannels())
        return false;
    if (take_.phase() != PluginTake::Phase::idle)
        return false;
    // Only explicit editor actions can issue consent. Never store the signal
    // or a pending arm in the DAW's project state.
    consent_.store(((consent_.load() + 2) & ~std::uint64_t{1}) | (requireTrack ? 1u : 0u));
    return take_.arm(channel, snapshot.profile);
}

void ChoralimPluginProcessor::reset()
{
    take_.finish();
    transport_.store(Transport::unknown);
}

void ChoralimPluginProcessor::setNonRealtime(bool offline) noexcept
{
    juce::AudioProcessor::setNonRealtime(offline);
    if (offline)
        reset();
}

void ChoralimPluginProcessor::processBlockBypassed(juce::AudioBuffer<float>&, juce::MidiBuffer&)
{
    // Matched buses need no writes, including when bypass is automated.
    take_.finish();
    transport_.store(Transport::bypassed);
}

bool ChoralimPluginProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto output = layouts.getMainOutputChannelSet();
    const auto input = layouts.getMainInputChannelSet();

    if (output != juce::AudioChannelSet::mono() && output != juce::AudioChannelSet::stereo())
        return false;

    // Pure insert: input layout must match output so every output channel is a passthrough.
    return input == output;
}

void ChoralimPluginProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    // RT thread: no allocations, locks, I/O or exceptions past this point.
    // DualPathRouter::processBlock() installs ScopedNoDenormals for the block.
#if defined(CHORALIM_ENABLE_RT_ALLOC_GUARD)
    const choralim::core::RTAllocGuard rtAllocGuard;
#endif
    juce::ignoreUnused(midiMessages);

    const int numSamples = buffer.getNumSamples();
    const int numBufferChannels = buffer.getNumChannels();

    const int numInputChannels = getTotalNumInputChannels();

    // Output channels without a matching input may hold garbage in some hosts. Channels that do
    // carry input are never written, keeping the DAW track bit-identical at 0 samples latency.
    const int lastOutputChannel = std::min(getTotalNumOutputChannels(), numBufferChannels);
    for (int channel = std::max(numInputChannels, 0); channel < lastOutputChannel; ++channel)
        buffer.clear(channel, 0, numSamples);

    if (isNonRealtime() || isSuspended() || numBufferChannels <= 0 || numInputChannels <= 0) {
        reset();
        return;
    }

    choralim::core::AudioBlockMetadata metadata;
    metadata.sampleRate = sampleRate_.load(std::memory_order_relaxed);
    metadata.numSamples = static_cast<std::uint32_t>(numSamples);
    metadata.bpm = 0;
    std::optional<std::int64_t> position;
    const bool known = readPlayHead(getPlayHead(), metadata, position);
    const bool recording = known && metadata.isPlaying && metadata.isRecording;
    hostBpm_.store(metadata.bpm, std::memory_order_relaxed);
    transport_.store(!known ? Transport::unknown : recording ? Transport::recording :
                     metadata.isPlaying ? Transport::playing : Transport::stopped);

    const auto channel = getTapAInputChannel();
    if (channel >= std::min(numInputChannels, numBufferChannels)) {
        take_.finish();
        return; // Never silently select another channel for a take.
    }
    // Never combine a heartbeat from a previous punch with a new one.
    if (!recording)
        trackGate_ = {};
    if (!recording && take_.phase() == PluginTake::Phase::recording)
        take_.finish(false);
    if (numSamples <= 0)
        return;

    const auto* input = buffer.getReadPointer(channel);
    // A DAW's global Record flag says nothing about this particular track.
    // append also requires a live one-shot arm on this instance.
    if (recording && (take_.phase() == PluginTake::Phase::armed ||
                      take_.phase() == PluginTake::Phase::recording)) {
        const auto consent = consent_.load();
        if ((consent & 1u) == 0 || trackGate_.allow(trackSignal_->get(), numSamples, metadata.sampleRate, consent))
            take_.append({input, static_cast<std::size_t>(numSamples)}, channel, position);
        else
            take_.finish(false);
    }

    if (calibrationListening_.load(std::memory_order_relaxed))
        router_->processBlock(input, nullptr, nullptr, metadata.numSamples, metadata);
}

//==============================================================================================
juce::AudioProcessorEditor* ChoralimPluginProcessor::createEditor()
{
    return new ChoralimPluginEditor(*this);
}

void ChoralimPluginProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    juce::ValueTree state { kStateType };
    state.setProperty(kStateVersion, juce::String { choralim::core::kVersionString }, nullptr);
    state.setProperty(kStateInputTrimDb, static_cast<double>(getInputTrimDb()), nullptr);
    state.setProperty(kStateDcFilterEnabled, isDcFilterEnabled(), nullptr);
    state.setProperty(kStateTheme, getTheme(), nullptr);
    state.setProperty(kStateTapAInputChannel, getTapAInputChannel(), nullptr);

    const auto options = getCalibrationOptions();
    state.setProperty(kStateEnableFret12Pass, options.enableFret12Pass, nullptr);
    state.setProperty(kStatePlucksPerString, options.plucksPerString, nullptr);

    const auto profileId = getActiveProfileId();
    if (profileId.isNotEmpty())
        state.setProperty(kStateActiveProfileId, profileId, nullptr);

    // Embed the profile whenever it is a saved profile or fully calibrated, so the project recalls
    // the exact calibration it was tracked with.
    const auto snapshot = calibrationSession_->getSnapshot();
    if (profileId.isNotEmpty() || snapshot.profile.isFullyCalibrated()) {
        const auto json = choralim::core::guitarProfileToJson(snapshot.profile);
        if (!json.empty())
            state.setProperty(kStateProfileJson, choralim::shell::toJuceString(json), nullptr);
    }

    if (const auto xml = state.createXml())
        copyXmlToBinary(*xml, destData);
}

void ChoralimPluginProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    take_.clear();
    const auto xml = getXmlFromBinary(data, sizeInBytes);
    if (xml == nullptr)
        return;

    const auto state = juce::ValueTree::fromXml(*xml);
    if (!state.hasType(kStateType))
        return;

    if (state.hasProperty(kStateInputTrimDb)) {
        const double trimDb = state.getProperty(kStateInputTrimDb);
        if (std::isfinite(trimDb))
            setInputTrimDb(static_cast<float>(trimDb));
    }

    if (state.hasProperty(kStateDcFilterEnabled))
        setDcFilterEnabled(static_cast<bool>(state.getProperty(kStateDcFilterEnabled)));

    if (state.hasProperty(kStateTheme))
        setTheme(state.getProperty(kStateTheme).toString());

    setTapAInputChannel(state.hasProperty(kStateTapAInputChannel)
                            ? static_cast<int>(state.getProperty(kStateTapAInputChannel))
                            : 0);

    choralim::shell::CalibrationOptions options;
    if (state.hasProperty(kStateEnableFret12Pass))
        options.enableFret12Pass = static_cast<bool>(state.getProperty(kStateEnableFret12Pass));
    if (state.hasProperty(kStatePlucksPerString))
        options.plucksPerString = static_cast<int>(state.getProperty(kStatePlucksPerString));
    setCalibrationOptions(options);

    // Calibration recall order: (1) the profile embedded in the project, (2) the saved profile id
    // on disk, (3) a fresh uncalibrated session with no id. Restoring always replaces whatever
    // profile this instance held before, so switching to an empty project clears it.
    const auto savedId = state.getProperty(kStateActiveProfileId).toString().trim();

    std::optional<choralim::core::GuitarProfile> profile;
    if (const auto json = state.getProperty(kStateProfileJson).toString(); json.isNotEmpty())
        profile = choralim::core::guitarProfileFromJson(json.toStdString());

    if (!profile.has_value() && savedId.isNotEmpty())
        profile = choralim::shell::profiles::loadProfile(savedId);

    choralim::shell::restoreSession(*calibrationSession_,
                                    getCalibrationOptions(),
                                    profile.has_value() ? &*profile : nullptr);
    setActiveProfileId(profile.has_value() ? savedId : juce::String {});

    stateRevision_.fetch_add(1, std::memory_order_release);
}

//==============================================================================================
choralim::core::TelemetrySnapshot ChoralimPluginProcessor::getTelemetrySnapshot() const noexcept
{
    return router_->getTelemetrySnapshot();
}

void ChoralimPluginProcessor::setInputTrimDb(float trimDb) noexcept { router_->setInputTrimDb(trimDb); }
float ChoralimPluginProcessor::getInputTrimDb() const noexcept { return router_->getInputTrimDb(); }

void ChoralimPluginProcessor::setDcFilterEnabled(bool enabled) noexcept { router_->setDcFilterEnabled(enabled); }
bool ChoralimPluginProcessor::isDcFilterEnabled() const noexcept { return router_->isDcFilterEnabled(); }

void ChoralimPluginProcessor::clearClipFlag() noexcept { router_->clearClipFlag(); }

void ChoralimPluginProcessor::setTheme(const juce::String& theme) noexcept
{
    if (theme == kThemeObsidianAmber)
        themeIndex_.store(0, std::memory_order_relaxed);
    else if (theme == kThemeRoyalPurple)
        themeIndex_.store(1, std::memory_order_relaxed);
}

juce::String ChoralimPluginProcessor::getTheme() const
{
    return themeIndex_.load(std::memory_order_relaxed) == 1 ? kThemeRoyalPurple : kThemeObsidianAmber;
}

void ChoralimPluginProcessor::setTapAInputChannel(int channelIndex) noexcept
{
    const auto channel = std::clamp(channelIndex, 0, getTotalNumInputChannels() == 1 ? 0 : 1);
    if (tapAInputChannel_.exchange(channel) != channel)
        take_.finish();
}

int ChoralimPluginProcessor::getTapAInputChannel() const noexcept
{
    return tapAInputChannel_.load(std::memory_order_relaxed);
}

void ChoralimPluginProcessor::setActiveProfileId(const juce::String& profileId)
{
    const juce::ScopedLock lock(profileStateLock_);
    activeProfileId_ = profileId.trim();
}

choralim::shell::CalibrationOptions ChoralimPluginProcessor::getCalibrationOptions() const
{
    const juce::ScopedLock lock(profileStateLock_);
    return calibrationOptions_;
}

void ChoralimPluginProcessor::setCalibrationOptions(const choralim::shell::CalibrationOptions& options)
{
    const juce::ScopedLock lock(profileStateLock_);
    calibrationOptions_ = options;
    calibrationOptions_.plucksPerString = std::clamp(calibrationOptions_.plucksPerString, 1, 3);
}

juce::String ChoralimPluginProcessor::getActiveProfileId() const
{
    const juce::ScopedLock lock(profileStateLock_);
    return activeProfileId_;
}

std::uint64_t ChoralimPluginProcessor::getTapAConsumedSamples() const noexcept
{
    return worker_ != nullptr ? worker_->getStats().consumedSamples : 0;
}

bool ChoralimPluginProcessor::isAnalysisWorkerRunning() const noexcept
{
    return worker_ != nullptr && worker_->isThreadRunning();
}

ChoralimPluginProcessor::HostTransport ChoralimPluginProcessor::getLastHostTransport() const noexcept
{
    HostTransport transport;
    const auto state = transport_.load();
    transport.bypassed = state == Transport::bypassed;
    transport.known = !transport.bypassed && state != Transport::unknown;
    transport.bpm = transport.known ? hostBpm_.load(std::memory_order_relaxed) : 0.0;
    transport.isRecording = state == Transport::recording;
    transport.isPlaying = transport.isRecording || state == Transport::playing;
    return transport;
}

//==============================================================================================
void ChoralimPluginProcessor::startWorkerIfHosted()
{
    // Directly constructed processors (unit tests) drain Tap A themselves via getRouter().
    if (wrapperType == juce::AudioProcessor::wrapperType_Undefined)
        return;

    worker_->start(juce::Thread::Priority::normal);
}

void ChoralimPluginProcessor::stopWorker()
{
    if (worker_ != nullptr)
        worker_->stop();
}

//==============================================================================================
// Factory used by the JUCE VST3 / AU wrappers.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new ChoralimPluginProcessor();
}
