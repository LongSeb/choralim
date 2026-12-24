// SPDX-License-Identifier: GPL-3.0-or-later
#include <juce_audio_processors/juce_audio_processors.h>

namespace {
// A fixed sample delay that reports note boundaries and the host's render rate.
class EventProbe final : public juce::AudioProcessor {
public:
    EventProbe()
        : AudioProcessor(BusesProperties()
                             .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
    }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool isBusesLayoutSupported(const BusesLayout& layout) const override
    {
        return layout.getMainInputChannelSet().isDisabled()
            && layout.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
    }

    static constexpr int delay = 29;
    float queued[2][delay]{};
    int cursor = 0;

    void prepareToPlay(double, int) override
    {
        for (auto& channel : queued) std::fill_n(channel, delay, 0.0f);
        cursor = 0;
        setLatencySamples(delay);
    }
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>& audio, juce::MidiBuffer& events) override
    {
        audio.clear();
        for (const auto event : events) {
            const auto message = event.getMessage();
            if (!message.isNoteOnOrOff()) continue;
            audio.setSample(0, event.samplePosition, message.isNoteOn() ? 0.5f : -0.5f);
            audio.setSample(1, event.samplePosition, static_cast<float>(getSampleRate() / 96000.0));
        }
        for (int i = 0; i < audio.getNumSamples(); ++i) {
            for (int ch = 0; ch < 2; ++ch)
                std::swap(queued[ch][cursor], audio.getWritePointer(ch)[i]);
            cursor = (cursor + 1) % delay;
        }
    }

    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool hasEditor() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}
};
} // namespace

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new EventProbe(); }
