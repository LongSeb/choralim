// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <cstdint>

class FakeAudioIODevice final : public juce::AudioIODevice {
public:
    FakeAudioIODevice(const juce::String& name,
                      bool hasInputs,
                      bool hasOutputs,
                      int numChans,
                      int fixedLatencySamples)
        : juce::AudioIODevice(name, "CoreAudio"),
          hasInputs_(hasInputs),
          hasOutputs_(hasOutputs),
          fixedLatencySamples_(fixedLatencySamples)
    {
        for (int i = 0; i < numChans; ++i) {
            if (hasInputs_)
                inNames_.add("In " + juce::String(i + 1));
            if (hasOutputs_)
                outNames_.add("Out " + juce::String(i + 1));
        }
    }

    juce::StringArray getOutputChannelNames() override { return outNames_; }
    juce::StringArray getInputChannelNames() override { return inNames_; }
    juce::Array<double> rates { 44100.0, 48000.0, 96000.0 };
    juce::Array<int> sizes { 16, 32, 64, 96, 128, 256, 512 };
    juce::String openError, startError;
    bool failStart = false;
    bool reportFormat = true;
    int bitDepth = 32;
    int xruns = -1;
    int openCount = 0;

    juce::Array<double> getAvailableSampleRates() override { return rates; }
    juce::Array<int> getAvailableBufferSizes() override { return sizes; }
    int getDefaultBufferSize() override { return 512; } // intentionally mirrors JUCE CoreAudio default

    juce::String open(const juce::BigInteger& inputChannels,
                      const juce::BigInteger& outputChannels,
                      double sampleRate,
                      int bufferSizeSamples) override
    {
        ++openCount;
        if (openError.isNotEmpty())
            return openError;
        sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
        bufferSize_ = bufferSizeSamples > 0 ? bufferSizeSamples : 64;
        activeIns_.clear();
        if (hasInputs_) {
            for (int i = 0; i < inNames_.size(); ++i)
                if (inputChannels[i])
                    activeIns_.setBit(i);
        }
        activeOuts_.clear();
        if (hasOutputs_) {
            for (int i = 0; i < outNames_.size(); ++i)
                if (outputChannels[i])
                    activeOuts_.setBit(i);
        }
        open_ = true;
        return {};
    }

    void close() override
    {
        stop();
        open_ = false;
    }

    bool isOpen() override { return open_; }

    void start(juce::AudioIODeviceCallback* cb) override
    {
        callback_ = cb;
        playing_ = cb != nullptr && open_ && !failStart;
        if (playing_)
            callback_->audioDeviceAboutToStart(this);
    }

    void stop() override
    {
        auto* prev = callback_;
        callback_ = nullptr;
        playing_ = false;
        if (prev != nullptr)
            prev->audioDeviceStopped();
    }

    bool isPlaying() override { return playing_; }
    juce::String getLastError() override { return startError; }
    int getCurrentBufferSizeSamples() override { return reportFormat ? bufferSize_ : 0; }
    double getCurrentSampleRate() override { return reportFormat ? sampleRate_ : 0.0; }
    int getCurrentBitDepth() override { return bitDepth; }
    int getXRunCount() const noexcept override { return xruns; }
    juce::BigInteger getActiveOutputChannels() const override { return activeOuts_; }
    juce::BigInteger getActiveInputChannels() const override { return activeIns_; }
    int getInputLatencyInSamples() override { return hasInputs_ ? (fixedLatencySamples_ + bufferSize_) : 0; }
    int getOutputLatencyInSamples() override { return hasOutputs_ ? (fixedLatencySamples_ + bufferSize_) : 0; }

    juce::AudioIODeviceCallback* callback() const { return callback_; }

    void changeFormat(double rate, int size)
    {
        sampleRate_ = rate;
        bufferSize_ = size;
        if (callback_ != nullptr)
            callback_->audioDeviceAboutToStart(this);
    }

    void fireInputBlock(const float* const* inData, int numIn, int numSamples, std::uint64_t hostTimeNs)
    {
        if (callback_ != nullptr) {
            const juce::AudioIODeviceCallbackContext ctx { &hostTimeNs };
            callback_->audioDeviceIOCallbackWithContext(inData, numIn, nullptr, 0, numSamples, ctx);
        }
    }

    void fireOutputBlock(float* const* outData, int numOut, int numSamples, std::uint64_t hostTimeNs)
    {
        if (callback_ != nullptr) {
            const juce::AudioIODeviceCallbackContext ctx { &hostTimeNs };
            callback_->audioDeviceIOCallbackWithContext(nullptr, 0, outData, numOut, numSamples, ctx);
        }
    }

private:
    bool hasInputs_ = false;
    bool hasOutputs_ = false;
    int fixedLatencySamples_ = 0;
    juce::StringArray inNames_;
    juce::StringArray outNames_;
    juce::BigInteger activeIns_;
    juce::BigInteger activeOuts_;
    double sampleRate_ = 48000.0;
    int bufferSize_ = 64;
    bool open_ = false;
    bool playing_ = false;
    juce::AudioIODeviceCallback* callback_ = nullptr;
};
