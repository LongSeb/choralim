// SPDX-License-Identifier: GPL-3.0-or-later
#include "TabRenderIpc.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <cmath>
#include <future>
#include <memory>

namespace choralim::host::tab {
namespace {
constexpr int blockSize = 512;
using Processor = std::unique_ptr<juce::AudioPluginInstance>;

Processor load(const char* path, bool instrument, double rate)
{
    if (!*path) return {};
    const auto failure = instrument ? Result::instrument : Result::effect;
    const auto text = juce::String::fromUTF8(path);
    if (!juce::File::isAbsolutePath(text) || !text.endsWithIgnoreCase(".vst3") || !juce::File(text).exists())
        throw failure;
    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> types;
    format.findAllTypesForFile(types, text);
    Processor plugin;
    for (const auto* type : types) {
        if (type && type->isInstrument == instrument) {
            juce::String error;
            plugin = format.createInstanceFromDescription(*type, rate, blockSize, error);
            if (plugin) break;
        }
    }
    if (!plugin || (instrument && !plugin->acceptsMidi())) throw failure;

    auto layout = plugin->getBusesLayout();
    if (layout.outputBuses.isEmpty() || (!instrument && layout.inputBuses.isEmpty()))
        throw Result::layout;
    for (auto& bus : layout.inputBuses) bus = juce::AudioChannelSet::disabled();
    for (auto& bus : layout.outputBuses) bus = juce::AudioChannelSet::disabled();
    const auto tryLayout = [&](int in, int out) {
        if (!layout.inputBuses.isEmpty())
            layout.inputBuses.getReference(0) = juce::AudioChannelSet::canonicalChannelSet(in);
        layout.outputBuses.getReference(0) = juce::AudioChannelSet::canonicalChannelSet(out);
        return plugin->setBusesLayout(layout);
    };
    if (!((instrument && (tryLayout(0, 2) || tryLayout(0, 1))) ||
          tryLayout(2, 2) || tryLayout(1, 2) || tryLayout(1, 1) || tryLayout(2, 1)))
        throw Result::layout;
    plugin->releaseResources();
    plugin->setNonRealtime(true);
    plugin->setRateAndBufferSizeDetails(rate, blockSize);
    plugin->prepareToPlay(rate, blockSize);
    plugin->reset();
    if (plugin->getTotalNumInputChannels() > 2 || plugin->getTotalNumOutputChannels() > 2 ||
        plugin->getMainBusNumOutputChannels() < 1 || (!instrument && plugin->getMainBusNumInputChannels() < 1))
        throw Result::layout;
    return plugin;
}

// Only the offline thread calls processBlock. Plugin initialisation, message
// dispatch and destruction remain on the JUCE message thread.
Result render(Mapping& mapping, const Header& job, const Processor& instrument, const Processor& effect)
{
    const juce::ScopedNoDenormals noDenormals;
    int delay = 0;
    for (auto* plugin : {instrument.get(), effect.get()}) {
        if (!plugin) continue;
        const auto samples = plugin->getLatencySamples();
        if (samples < 0 || samples > 10 * job.rate) return Result::latency;
        delay += samples;
    }
    const int frames = static_cast<int>(job.frames);
    auto* const left = mapping.left(job.eventCount);
    auto* const right = left + frames;
    auto* const events = mapping.events();
    std::uint32_t next = 0;
    juce::AudioBuffer<float> buffer(2, blockSize);
    juce::MidiBuffer midi;
    for (int pos = 0; pos < frames + delay; pos += blockSize) {
        const int count = std::min(blockSize, frames + delay - pos);
        buffer.setSize(2, count, false, false, true);
        buffer.clear();
        midi.clear();
        if (instrument) {
            while (next < job.eventCount && events[next].frame < static_cast<std::uint32_t>(pos + count)) {
                const auto& e = events[next++];
                midi.addEvent(e.data, 3, static_cast<int>(e.frame) - pos);
            }
            instrument->processBlock(buffer, midi);
            if (instrument->getMainBusNumOutputChannels() == 1)
                buffer.copyFrom(1, 0, buffer, 0, 0, count);
        } else if (pos < frames) {
            const auto n = std::min(count, frames - pos);
            buffer.copyFrom(0, 0, left + pos, n);
            buffer.copyFrom(1, 0, right + pos, n);
        }
        if (effect) {
            if (effect->getMainBusNumInputChannels() == 1) {
                buffer.applyGain(0, 0, count, 0.5f);
                buffer.addFrom(0, 0, buffer, 1, 0, count, 0.5f);
                buffer.clear(1, 0, count);
            }
            midi.clear();
            effect->processBlock(buffer, midi);
            if (effect->getMainBusNumOutputChannels() == 1)
                buffer.copyFrom(1, 0, buffer, 0, 0, count);
        }
        // Drain latency with zeros. Writes never overtake unread dry samples.
        const int skip = std::clamp(delay - pos, 0, count);
        if (skip < count) {
            const int start = pos + skip - delay;
            std::copy_n(buffer.getReadPointer(0, skip), count - skip, left + start);
            std::copy_n(buffer.getReadPointer(1, skip), count - skip, right + start);
        }
    }
    return Result::complete;
}

Result process(Mapping& mapping)
{
    const auto& job = *mapping.header;
    if (job.result.load(std::memory_order_acquire) != Result::ready || job.magic != protocolMagic ||
        !job.frames || job.frames > maxFrames || job.eventCount > maxEvents ||
        mappingSize(job.frames, job.eventCount) != mapping.bytes ||
        !(job.rate >= 4000 && job.rate <= 576000) || (!*job.instrument && !*job.effect) ||
        !std::memchr(job.instrument, 0, sizeof(job.instrument)) || !std::memchr(job.effect, 0, sizeof(job.effect)))
        return Result::invalid;
    const auto* events = mapping.events();
    for (std::uint32_t i = 0; i < job.eventCount; ++i) {
        const auto& e = events[i];
        const int status = e.data[0] & 0xf0;
        if ((status != 0x80 && status != 0x90 && status != 0xe0) || e.data[1] > 127 || e.data[2] > 127 ||
            e.frame > job.frames || (i && e.frame < events[i - 1].frame))
            return Result::invalid;
    }

    auto instrument = load(job.instrument, true, job.rate);
    auto effect = load(job.effect, false, job.rate);
    auto* loop = juce::MessageManager::getInstance();
    auto offline = std::async(std::launch::async, [&] {
        Result result = Result::processing;
        try {
            result = render(mapping, job, instrument, effect);
        } catch (...) {
            result = Result::processing;
        }
        loop->stopDispatchLoop();
        return result;
    });
    loop->runDispatchLoop();
    const auto result = offline.get();
    if (effect) effect->releaseResources();
    if (instrument) instrument->releaseResources();
    return result;
}
} // namespace

int run(const std::string& token)
{
    Mapping mapping;
    try {
        mapping.attach(token, false);
    } catch (...) {
        return 1;
    }
    Result result;
    try {
        result = process(mapping);
    } catch (Result failure) {
        result = failure;
    } catch (...) {
        result = Result::processing;
    }
    mapping.header->result.store(result, std::memory_order_release);
    return result == Result::complete ? 0 : 1;
}
} // namespace choralim::host::tab
