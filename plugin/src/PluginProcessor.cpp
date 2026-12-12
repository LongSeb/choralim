// SPDX-License-Identifier: GPL-3.0-or-later

#include "PluginProcessor.h"

#include "PluginEditor.h"

#include <choralim/core/rt_safety.hpp>
#include <choralim/core/version.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace {

constexpr int kConsumerStopTimeoutMs = 2000;
constexpr int kConsumerIdleWaitMs = 5;

const juce::Identifier kStateType { "ChoralimPluginState" };
const juce::Identifier kStateVersion { "version" };
const juce::Identifier kStateInputTrimDb { "inputTrimDb" };
const juce::Identifier kStateDcFilterEnabled { "dcFilterEnabled" };
const juce::Identifier kStateTheme { "theme" };

/// Copies the host transport into the Tap A metadata record. juce::AudioPlayHead::PositionInfo
/// and juce::Optional are plain value types, so this never allocates.
void readPlayHead(juce::AudioPlayHead* playHead, choralim::core::AudioBlockMetadata& metadata) noexcept
{
    if (playHead == nullptr)
        return;

    const auto position = playHead->getPosition();
    if (!position.hasValue())
        return;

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
}

} // namespace

//==============================================================================================
// TapAConsumer — analysis-worker scaffold owned by hosted instances (see header).
//==============================================================================================
class ChoralimPluginProcessor::TapAConsumer final : public juce::Thread {
public:
    explicit TapAConsumer(choralim::core::DualPathRouter& router)
        : juce::Thread("Choralim Plugin Tap A Consumer"), router_(router)
    {
    }

    ~TapAConsumer() override { stopThread(kConsumerStopTimeoutMs); }

    void run() override
    {
        while (!threadShouldExit()) {
            bool consumedAnything = false;

            choralim::core::AudioBlockMetadata metadata;
            while (router_.popTapAMetadata(metadata))
                consumedAnything = true;

            for (;;) {
                const std::size_t popped = router_.popTapASamples(std::span<float>(scratch_));
                if (popped == 0)
                    break;
                consumedSamples_.fetch_add(popped, std::memory_order_relaxed);
                consumedAnything = true;
            }

            if (!consumedAnything)
                wait(kConsumerIdleWaitMs);
        }
    }

    [[nodiscard]] std::uint64_t consumedSamples() const noexcept
    {
        return consumedSamples_.load(std::memory_order_relaxed);
    }

private:
    choralim::core::DualPathRouter& router_;
    std::array<float, 4096> scratch_ {};
    std::atomic<std::uint64_t> consumedSamples_ { 0 };
};

//==============================================================================================
ChoralimPluginProcessor::ChoralimPluginProcessor()
    : juce::AudioProcessor(BusesProperties()
                               .withInput("Input", juce::AudioChannelSet::stereo(), true)
                               .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      router_(std::make_unique<choralim::core::DualPathRouter>()),
      consumer_(std::make_unique<TapAConsumer>(*router_))
{
    setLatencySamples(0);

    // Insert-slot defaults: Tap A is the untouched DAW signal, no monitor bus (the DAW owns the
    // output path, so the router's Tap B outputs are never wired in the plugin).
    router_->setDcFilterEnabled(false);
    router_->setInputTrimDb(0.0f);
    router_->setMonitorPassthroughEnabled(false);
}

ChoralimPluginProcessor::~ChoralimPluginProcessor()
{
    stopConsumer();
}

const juce::String ChoralimPluginProcessor::getName() const
{
    return "Choralim";
}

//==============================================================================================
void ChoralimPluginProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    // DualPathRouter::prepare() must not race the consumer; the host guarantees processBlock is
    // not running here.
    stopConsumer();

    router_->prepare(sampleRate, static_cast<std::uint32_t>(std::max(samplesPerBlock, 1)));
    setLatencySamples(0);

    startConsumerIfHosted();
}

void ChoralimPluginProcessor::releaseResources()
{
    stopConsumer();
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
    if (numSamples <= 0 || numBufferChannels <= 0)
        return;

    const int numInputChannels = getTotalNumInputChannels();

    // Output channels without a matching input may hold garbage in some hosts. Channels that do
    // carry input are never written, keeping the DAW track bit-identical at 0 samples latency.
    const int lastOutputChannel = std::min(getTotalNumOutputChannels(), numBufferChannels);
    for (int channel = std::max(numInputChannels, 0); channel < lastOutputChannel; ++channel)
        buffer.clear(channel, 0, numSamples);

    if (numInputChannels <= 0)
        return;

    choralim::core::AudioBlockMetadata metadata; // trivially copyable, stack only
    metadata.sampleRate = getSampleRate();
    metadata.numSamples = static_cast<std::uint32_t>(numSamples);
    metadata.pdcSamples = 0;
    readPlayHead(getPlayHead(), metadata);

    // Tap A only: the monitor outputs are nullptr, so the router never writes to the DAW buffer.
    router_->processBlock(buffer.getReadPointer(0),
                         nullptr,
                         nullptr,
                         static_cast<std::uint32_t>(numSamples),
                         metadata);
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

    if (const auto xml = state.createXml())
        copyXmlToBinary(*xml, destData);
}

void ChoralimPluginProcessor::setStateInformation(const void* data, int sizeInBytes)
{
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

std::uint64_t ChoralimPluginProcessor::getTapAConsumedSamples() const noexcept
{
    return consumer_ != nullptr ? consumer_->consumedSamples() : 0;
}

//==============================================================================================
void ChoralimPluginProcessor::startConsumerIfHosted()
{
    // Directly constructed processors (unit tests) drain Tap A themselves via getRouter().
    if (wrapperType == juce::AudioProcessor::wrapperType_Undefined)
        return;

    consumer_->startThread(juce::Thread::Priority::normal);
}

void ChoralimPluginProcessor::stopConsumer()
{
    if (consumer_ != nullptr)
        consumer_->stopThread(kConsumerStopTimeoutMs);
}

//==============================================================================================
// Factory used by the JUCE VST3 / AU wrappers.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new ChoralimPluginProcessor();
}
