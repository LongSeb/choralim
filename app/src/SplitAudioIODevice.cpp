// SPDX-License-Identifier: GPL-3.0-or-later

#include "SplitAudioIODevice.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace choralim::app {

namespace {

struct ScopedInFlight {
    std::atomic<int>& counter;
    explicit ScopedInFlight(std::atomic<int>& c) noexcept : counter(c)
    {
        counter.fetch_add(1, std::memory_order_seq_cst);
    }
    ~ScopedInFlight() noexcept
    {
        counter.fetch_sub(1, std::memory_order_seq_cst);
    }
};

void zeroChannelBuffers(float* const* channels, int numChannels, int numSamples) noexcept
{
    if (channels == nullptr || numSamples <= 0)
        return;
    for (int ch = 0; ch < numChannels; ++ch) {
        if (channels[ch] != nullptr)
            std::memset(channels[ch], 0, static_cast<std::size_t>(numSamples) * sizeof(float));
    }
}

bool detectHostTimeDiscontinuity(const juce::AudioIODeviceCallbackContext& context,
                                 int numSamples,
                                 double sampleRate,
                                 std::uint64_t& lastHostTimeNs,
                                 int& lastNumSamples) noexcept
{
    bool discontinuity = false;
    if (context.hostTimeNs != nullptr && *context.hostTimeNs > 0 && sampleRate > 0.0) {
        const std::uint64_t nowNs = *context.hostTimeNs;
        if (lastHostTimeNs > 0 && lastNumSamples > 0) {
            if (nowNs <= lastHostTimeNs) {
                discontinuity = true;
            } else {
                const double actualDeltaNs = static_cast<double>(nowNs - lastHostTimeNs);
                const double expectedDeltaNs = (static_cast<double>(lastNumSamples) * 1.0e9) / sampleRate;
                const double toleranceNs = std::max(4.0 * expectedDeltaNs, 30.0e6);
                if (std::abs(actualDeltaNs - expectedDeltaNs) > toleranceNs)
                    discontinuity = true;
            }
        }
        lastHostTimeNs = nowNs;
        lastNumSamples = numSamples;
    }
    return discontinuity;
}

} // namespace

//==============================================================================================
// Proxies
//==============================================================================================
void SplitAudioIODevice::InputCallbackProxy::audioDeviceIOCallbackWithContext(
    const float* const* inputChannelData,
    int numInputChannels,
    float* const* /*outputChannelData*/,
    int /*numOutputChannels*/,
    int numSamples,
    const juce::AudioIODeviceCallbackContext& context)
{
    owner_.handleInputCallback(inputChannelData, numInputChannels, numSamples, context);
}

void SplitAudioIODevice::InputCallbackProxy::audioDeviceAboutToStart(juce::AudioIODevice* /*device*/)
{
    owner_.handleSubdeviceAboutToStart(true);
}

void SplitAudioIODevice::InputCallbackProxy::audioDeviceStopped()
{
    owner_.handleSubdeviceStopped(true);
}

void SplitAudioIODevice::InputCallbackProxy::audioDeviceError(const juce::String& errorMessage)
{
    owner_.handleSubdeviceError(true, errorMessage);
}

void SplitAudioIODevice::OutputCallbackProxy::audioDeviceIOCallbackWithContext(
    const float* const* /*inputChannelData*/,
    int /*numInputChannels*/,
    float* const* outputChannelData,
    int numOutputChannels,
    int numSamples,
    const juce::AudioIODeviceCallbackContext& context)
{
    owner_.handleOutputCallback(outputChannelData, numOutputChannels, numSamples, context);
}

void SplitAudioIODevice::OutputCallbackProxy::audioDeviceAboutToStart(juce::AudioIODevice* /*device*/)
{
    owner_.handleSubdeviceAboutToStart(false);
}

void SplitAudioIODevice::OutputCallbackProxy::audioDeviceStopped()
{
    owner_.handleSubdeviceStopped(false);
}

void SplitAudioIODevice::OutputCallbackProxy::audioDeviceError(const juce::String& errorMessage)
{
    owner_.handleSubdeviceError(false, errorMessage);
}

//==============================================================================================
// SplitAudioIODevice
//==============================================================================================
SplitAudioIODevice::SplitAudioIODevice(const juce::String& deviceName,
                                       const juce::String& deviceTypeName,
                                       std::unique_ptr<juce::AudioIODevice> inputDevice,
                                       std::unique_ptr<juce::AudioIODevice> outputDevice,
                                       std::function<void()> onExternalReconfigure)
    : juce::AudioIODevice(deviceName, deviceTypeName),
      inputDevice_(std::move(inputDevice)),
      outputDevice_(std::move(outputDevice)),
      onExternalReconfigure_(std::move(onExternalReconfigure)),
      inputProxy_(*this),
      outputProxy_(*this),
      clockCtx_(&defaultClock_)
{
    currentSampleRate_ = pickInitialSampleRate();
    currentOutputSampleRate_ = currentSampleRate_;
    currentBufferSize_ = getDefaultBufferSize();
    currentOutputBufferSize_ = currentBufferSize_;
}

SplitAudioIODevice::~SplitAudioIODevice()
{
    cancelPendingUpdate();
    stopTimer();
    close();
}

void SplitAudioIODevice::setClockSourceForTesting(ClockFn fn, void* ctx) noexcept
{
    if (fn != nullptr) {
        clockFn_ = fn;
        clockCtx_ = ctx;
    } else {
        clockFn_ = &SplitAudioIODevice::defaultClockNowNs;
        clockCtx_ = &defaultClock_;
    }
}

std::int64_t SplitAudioIODevice::defaultClockNowNs(void* ctx) noexcept
{
    return static_cast<const MonotonicClock*>(ctx)->nowNs();
}

juce::String SplitAudioIODevice::inputDeviceName() const
{
    return inputDevice_ != nullptr ? inputDevice_->getName() : juce::String {};
}

juce::String SplitAudioIODevice::outputDeviceName() const
{
    return outputDevice_ != nullptr ? outputDevice_->getName() : juce::String {};
}

juce::StringArray SplitAudioIODevice::getOutputChannelNames()
{
    return outputDevice_ != nullptr ? outputDevice_->getOutputChannelNames() : juce::StringArray {};
}

juce::StringArray SplitAudioIODevice::getInputChannelNames()
{
    return inputDevice_ != nullptr ? inputDevice_->getInputChannelNames() : juce::StringArray {};
}

juce::Array<double> SplitAudioIODevice::getAvailableSampleRates()
{
    if (inputDevice_ == nullptr)
        return {};
    auto rates = inputDevice_->getAvailableSampleRates();
    if (outputDevice_ != nullptr) {
        auto common = rates;
        common.removeValuesNotIn(outputDevice_->getAvailableSampleRates());
        if (!common.isEmpty())
            rates = std::move(common);
    }
    rates.sort();
    return rates;
}

juce::Array<int> SplitAudioIODevice::getAvailableBufferSizes()
{
    if (inputDevice_ == nullptr)
        return {};
    auto sizes = inputDevice_->getAvailableBufferSizes();
    if (outputDevice_ != nullptr) {
        auto common = sizes;
        common.removeValuesNotIn(outputDevice_->getAvailableBufferSizes());
        if (!common.isEmpty())
            sizes = std::move(common);
    }
    sizes.sort();
    return sizes;
}

int SplitAudioIODevice::getDefaultBufferSize()
{
    const auto sizes = getAvailableBufferSizes();
    std::vector<int> vec;
    vec.reserve(static_cast<std::size_t>(sizes.size()));
    for (const int s : sizes)
        vec.push_back(s);

    const double sr = currentSampleRate_ > 0.0 ? currentSampleRate_ : pickInitialSampleRate();
    const int chosen = choosePreferredLowLatencyBufferSize(vec, sr);
    if (chosen > 0)
        return chosen;

    return 64;
}

double SplitAudioIODevice::pickInitialSampleRate() const
{
    if (inputDevice_ == nullptr)
        return 48000.0;

    auto common = inputDevice_->getAvailableSampleRates();
    if (outputDevice_ != nullptr) {
        auto intersection = common;
        intersection.removeValuesNotIn(outputDevice_->getAvailableSampleRates());
        if (!intersection.isEmpty())
            common = std::move(intersection);
    }
    common.sort();

    const double inputCurrent = inputDevice_->getCurrentSampleRate();
    if (inputCurrent > 0.0 && common.contains(inputCurrent))
        return inputCurrent;
    if (common.contains(48000.0))
        return 48000.0;
    if (common.contains(44100.0))
        return 44100.0;
    if (!common.isEmpty())
        return common.getFirst();
    return inputCurrent > 0.0 ? inputCurrent : 48000.0;
}

double SplitAudioIODevice::pickClosestRate(const juce::Array<double>& rates, double target)
{
    if (rates.isEmpty())
        return target > 0.0 ? target : 48000.0;
    if (target > 0.0 && rates.contains(target))
        return target;

    double best = rates.getFirst();
    double bestDist = std::abs(best - target);
    for (const double r : rates) {
        const double d = std::abs(r - target);
        if (d < bestDist) {
            best = r;
            bestDist = d;
        }
    }
    return best;
}

int SplitAudioIODevice::pickClosestBufferSize(const juce::Array<int>& sizes, int target)
{
    if (sizes.isEmpty())
        return target > 0 ? target : 64;
    if (target > 0 && sizes.contains(target))
        return target;

    int best = sizes.getFirst();
    int bestDist = std::abs(best - target);
    for (const int s : sizes) {
        const int d = std::abs(s - target);
        if (d < bestDist) {
            best = s;
            bestDist = d;
        }
    }
    return best;
}

juce::String SplitAudioIODevice::open(const juce::BigInteger& inputChannels,
                                      const juce::BigInteger& outputChannels,
                                      double sampleRate,
                                      int bufferSizeSamples)
{
    if (inputDevice_ == nullptr || outputDevice_ == nullptr) {
        lastError_ = "Split audio route requires both an input and an output device.";
        return lastError_;
    }

    cancelPendingUpdate();
    stopTimer();

    const ScopedTransition guard(isTransitioning_);
    stop();

    inputDevice_->close();
    outputDevice_->close();
    isOpen_ = false;
    lastError_.clear();

    requestedInputChannels_ = inputChannels;
    requestedOutputChannels_ = outputChannels;

    const double resolvedRate = (sampleRate > 0.0 && std::isfinite(sampleRate))
        ? sampleRate
        : pickInitialSampleRate();

    int resolvedBuf = bufferSizeSamples;
    if (resolvedBuf <= 0) {
        const auto sizes = getAvailableBufferSizes();
        std::vector<int> vec;
        vec.reserve(static_cast<std::size_t>(sizes.size()));
        for (const int s : sizes)
            vec.push_back(s);
        resolvedBuf = choosePreferredLowLatencyBufferSize(vec, resolvedRate);
        if (resolvedBuf <= 0)
            resolvedBuf = 64;
    }

    requestedSampleRate_ = resolvedRate;
    requestedBufferSize_ = resolvedBuf;

    const double inTargetRate = pickClosestRate(inputDevice_->getAvailableSampleRates(), resolvedRate);
    const double outTargetRate = pickClosestRate(outputDevice_->getAvailableSampleRates(), inTargetRate);
    const int inTargetBuf = pickClosestBufferSize(inputDevice_->getAvailableBufferSizes(), resolvedBuf);
    const int outTargetBuf = pickClosestBufferSize(outputDevice_->getAvailableBufferSizes(), inTargetBuf);

    if (const auto err = inputDevice_->open(inputChannels, {}, inTargetRate, inTargetBuf); err.isNotEmpty()) {
        lastError_ = err;
        return lastError_;
    }

    if (const auto err = outputDevice_->open({}, outputChannels, outTargetRate, outTargetBuf); err.isNotEmpty()) {
        inputDevice_->close();
        lastError_ = err;
        return lastError_;
    }

    double actualInRate = inputDevice_->getCurrentSampleRate();
    if (!(actualInRate > 0.0))
        actualInRate = inTargetRate;
    double actualOutRate = outputDevice_->getCurrentSampleRate();
    if (!(actualOutRate > 0.0))
        actualOutRate = outTargetRate;

    int actualInBuf = inputDevice_->getCurrentBufferSizeSamples();
    if (actualInBuf <= 0)
        actualInBuf = inTargetBuf;
    int actualOutBuf = outputDevice_->getCurrentBufferSizeSamples();
    if (actualOutBuf <= 0)
        actualOutBuf = outTargetBuf;

    currentSampleRate_ = actualInRate;
    currentOutputSampleRate_ = actualOutRate;
    currentBufferSize_ = actualInBuf;
    currentOutputBufferSize_ = actualOutBuf;

    activeOutputChannelCount_ = outputDevice_->getActiveOutputChannels().countNumberOfSetBits();
    const int activeInputChannelCount = inputDevice_->getActiveInputChannels().countNumberOfSetBits();
    const int bridgeChannels = std::clamp(std::max(1, activeOutputChannelCount_), 1, AsyncAudioBridge::kMaxChannels);

    scratchBlockSize_ = std::max({ actualInBuf, actualOutBuf, 64 });
    scratchStorage_.assign(static_cast<std::size_t>(bridgeChannels) * static_cast<std::size_t>(scratchBlockSize_), 0.0f);
    scratchPtrs_.resize(static_cast<std::size_t>(bridgeChannels));
    for (int ch = 0; ch < bridgeChannels; ++ch) {
        scratchPtrs_[static_cast<std::size_t>(ch)] =
            scratchStorage_.data() + static_cast<std::size_t>(ch) * static_cast<std::size_t>(scratchBlockSize_);
    }
    inputSlicePtrs_.assign(static_cast<std::size_t>(std::max(1, activeInputChannelCount)), nullptr);

    bridge_.prepare(actualInRate, actualOutRate, actualInBuf, actualOutBuf, bridgeChannels);

    isOpen_ = true;
    return {};
}

void SplitAudioIODevice::close()
{
    cancelPendingUpdate();
    stopTimer();

    const ScopedTransition guard(isTransitioning_);
    stop();

    isOpen_ = false;
    lastActiveCallback_ = nullptr;

    if (inputDevice_ != nullptr)
        inputDevice_->close();
    if (outputDevice_ != nullptr)
        outputDevice_->close();
}

bool SplitAudioIODevice::isOpen()
{
    return isOpen_
        && inputDevice_ != nullptr && inputDevice_->isOpen()
        && outputDevice_ != nullptr && outputDevice_->isOpen();
}

void SplitAudioIODevice::start(juce::AudioIODeviceCallback* newCallback)
{
    if (!isOpen())
        return;

    const ScopedTransition guard(isTransitioning_);
    stop();

    lastActiveCallback_ = newCallback;
    if (newCallback == nullptr)
        return;

    bridge_.reset();
    lastInputHostTimeNs_ = 0;
    lastInputNumSamples_ = 0;
    lastOutputHostTimeNs_ = 0;
    lastOutputNumSamples_ = 0;
    lastError_.clear();

    // Notify caller BEFORE publishing activeCallback_ or starting either device so the caller
    // prepares all buffers and CallbackMaxSizeEnforcer resizes channel tables without races.
    newCallback->audioDeviceAboutToStart(this);
    activeCallback_.store(newCallback, std::memory_order_seq_cst);

    inputDevice_->start(&inputProxy_);
    outputDevice_->start(&outputProxy_);

    if (!inputDevice_->isPlaying() || !outputDevice_->isPlaying()) {
        juce::String err = inputDevice_->getLastError();
        if (err.isEmpty())
            err = outputDevice_->getLastError();
        if (err.isEmpty())
            err = "Failed to start both split audio devices.";
        lastError_ = err;

        activeCallback_.store(nullptr, std::memory_order_seq_cst);
        quiesceRtCallbacks();
        inputDevice_->stop();
        outputDevice_->stop();
        newCallback->audioDeviceError(lastError_);
    }
}

void SplitAudioIODevice::stop()
{
    cancelPendingUpdate();
    stopTimer();

    const ScopedTransition guard(isTransitioning_);

    auto* previous = activeCallback_.exchange(nullptr, std::memory_order_seq_cst);
    quiesceRtCallbacks();

    if (inputDevice_ != nullptr)
        inputDevice_->stop();
    if (outputDevice_ != nullptr)
        outputDevice_->stop();

    if (previous != nullptr)
        previous->audioDeviceStopped();
}

void SplitAudioIODevice::quiesceRtCallbacks() noexcept
{
    while (inputRtInFlight_.load(std::memory_order_seq_cst) != 0
           || outputRtInFlight_.load(std::memory_order_seq_cst) != 0) {
        std::this_thread::yield();
    }
}

bool SplitAudioIODevice::isPlaying()
{
    return activeCallback_.load(std::memory_order_acquire) != nullptr
        && inputDevice_ != nullptr && inputDevice_->isPlaying()
        && outputDevice_ != nullptr && outputDevice_->isPlaying();
}

juce::String SplitAudioIODevice::getLastError()
{
    return lastError_;
}

int SplitAudioIODevice::getCurrentBufferSizeSamples()
{
    return currentBufferSize_;
}

double SplitAudioIODevice::getCurrentSampleRate()
{
    return currentSampleRate_;
}

int SplitAudioIODevice::getCurrentBitDepth()
{
    if (inputDevice_ == nullptr || outputDevice_ == nullptr)
        return 32;
    return juce::jmin(32, inputDevice_->getCurrentBitDepth(), outputDevice_->getCurrentBitDepth());
}

juce::BigInteger SplitAudioIODevice::getActiveOutputChannels() const
{
    return outputDevice_ != nullptr ? outputDevice_->getActiveOutputChannels() : juce::BigInteger {};
}

juce::BigInteger SplitAudioIODevice::getActiveInputChannels() const
{
    return inputDevice_ != nullptr ? inputDevice_->getActiveInputChannels() : juce::BigInteger {};
}

int SplitAudioIODevice::getInputLatencyInSamples()
{
    return inputDevice_ != nullptr ? inputDevice_->getInputLatencyInSamples() : 0;
}

int SplitAudioIODevice::getOutputLatencyInSamples()
{
    if (outputDevice_ == nullptr)
        return 0;
    const int hwOut = outputDevice_->getOutputLatencyInSamples();
    // The device manager expresses both directions in input-clock frames.
    const double ratio = currentOutputSampleRate_ > 0.0 ? currentSampleRate_ / currentOutputSampleRate_ : 1.0;
    return static_cast<int>(std::lround(hwOut * ratio)) + bridge_.getTargetBridgeLatencySamples();
}

juce::AudioWorkgroup SplitAudioIODevice::getWorkgroup() const
{
    return inputDevice_ != nullptr ? inputDevice_->getWorkgroup() : juce::AudioWorkgroup {};
}

int SplitAudioIODevice::getXRunCount() const noexcept
{
    int total = static_cast<int>(bridge_.getStats().resyncs);
    if (inputDevice_ != nullptr)
        total += std::max(0, inputDevice_->getXRunCount());
    if (outputDevice_ != nullptr)
        total += std::max(0, outputDevice_->getXRunCount());
    return total;
}

//==============================================================================================
// RT Callbacks (lock-free, allocation-free, I/O-free)
//==============================================================================================
void SplitAudioIODevice::handleInputCallback(const float* const* inputChannelData,
                                             int numInputChannels,
                                             int numSamples,
                                             const juce::AudioIODeviceCallbackContext& context) noexcept
{
    const ScopedInFlight inFlight(inputRtInFlight_);

    if (numSamples <= 0)
        return;

    const bool hadDiscontinuity = detectHostTimeDiscontinuity(
        context, numSamples, currentSampleRate_, lastInputHostTimeNs_, lastInputNumSamples_);

    auto* cb = activeCallback_.load(std::memory_order_seq_cst);
    if (cb == nullptr)
        return;

    const int outChans = std::min(activeOutputChannelCount_, static_cast<int>(scratchPtrs_.size()));
    const int inCap = static_cast<int>(inputSlicePtrs_.size());
    const int clampedInChans = std::min(std::max(0, numInputChannels), inCap);

    int offset = 0;
    while (offset < numSamples) {
        const int chunk = std::min(scratchBlockSize_, numSamples - offset);

        const float* const* chunkInputs = inputChannelData;
        if (offset > 0 && inputChannelData != nullptr) {
            for (int ch = 0; ch < clampedInChans; ++ch) {
                inputSlicePtrs_[static_cast<std::size_t>(ch)] =
                    (inputChannelData[ch] != nullptr) ? (inputChannelData[ch] + offset) : nullptr;
            }
            chunkInputs = inputSlicePtrs_.data();
        }

        const juce::AudioIODeviceCallbackContext chunkCtx { offset == 0 ? context.hostTimeNs : nullptr };

        cb->audioDeviceIOCallbackWithContext(chunkInputs,
                                             clampedInChans,
                                             outChans > 0 ? scratchPtrs_.data() : nullptr,
                                             outChans,
                                             chunk,
                                             chunkCtx);

        if (outChans > 0) {
            const std::int64_t nowNs = clockFn_(clockCtx_);
            bridge_.pushInputBlock(scratchPtrs_.data(), outChans, chunk, nowNs,
                                   offset == 0 && hadDiscontinuity);
        }

        offset += chunk;
    }
}

void SplitAudioIODevice::handleOutputCallback(float* const* outputChannelData,
                                              int numOutputChannels,
                                              int numSamples,
                                              const juce::AudioIODeviceCallbackContext& context) noexcept
{
    const ScopedInFlight inFlight(outputRtInFlight_);

    if (outputChannelData == nullptr || numOutputChannels <= 0 || numSamples <= 0)
        return;

    const bool hadDiscontinuity = detectHostTimeDiscontinuity(
        context, numSamples, currentOutputSampleRate_, lastOutputHostTimeNs_, lastOutputNumSamples_);

    if (activeCallback_.load(std::memory_order_seq_cst) == nullptr) {
        zeroChannelBuffers(outputChannelData, numOutputChannels, numSamples);
        return;
    }

    const std::int64_t nowNs = clockFn_(clockCtx_);
    bridge_.pullOutputBlock(outputChannelData, numOutputChannels, numSamples, nowNs, hadDiscontinuity);
}

//==============================================================================================
// Subdevice lifecycle & external rate/buffer reconciliation
//==============================================================================================
void SplitAudioIODevice::handleSubdeviceAboutToStart(bool /*isInput*/)
{
    if (isTransitioning_ || !isOpen_)
        return;

    // A subdevice restarted asynchronously (e.g. external sample rate or buffer size change).
    triggerAsyncUpdate();
}

void SplitAudioIODevice::handleSubdeviceStopped(bool /*isInput*/)
{
    if (isTransitioning_ || !isOpen_)
        return;

    triggerAsyncUpdate();
}

void SplitAudioIODevice::handleSubdeviceError(bool /*isInput*/, const juce::String& errorMessage)
{
    if (errorMessage.isNotEmpty())
        lastError_ = errorMessage;

    if (isTransitioning_)
        return;

    if (auto* cb = activeCallback_.load(std::memory_order_acquire))
        cb->audioDeviceError(lastError_.isNotEmpty() ? lastError_ : juce::String("Split audio device error."));
}

void SplitAudioIODevice::handleAsyncUpdate()
{
    if (!isOpen_ || isTransitioning_)
        return;

    // Coalesce back-to-back CoreAudio property notifications before reopening both subdevices.
    startTimer(80);
}

void SplitAudioIODevice::timerCallback()
{
    stopTimer();
    reconcileExternalChange();
}

void SplitAudioIODevice::reconcileExternalChange()
{
    if (!isOpen_ || isTransitioning_ || inputDevice_ == nullptr || outputDevice_ == nullptr)
        return;

    const double inRate = inputDevice_->getCurrentSampleRate();
    const double outRate = outputDevice_->getCurrentSampleRate();
    const int inBuf = inputDevice_->getCurrentBufferSizeSamples();
    const int outBuf = outputDevice_->getCurrentBufferSizeSamples();

    const bool ratesMatchCurrent =
        std::abs(inRate - currentSampleRate_) < 0.5
        && std::abs(outRate - currentOutputSampleRate_) < 0.5;
    const bool bufsMatchCurrent =
        inBuf == currentBufferSize_
        && outBuf == currentOutputBufferSize_;
    const bool bothPlaying =
        inputDevice_->isPlaying() && outputDevice_->isPlaying();

    if (ratesMatchCurrent && bufsMatchCurrent && bothPlaying)
        return;

    const auto commonRates = getAvailableSampleRates();
    double nextRate = currentSampleRate_;
    if (std::abs(inRate - currentSampleRate_) > 0.5 && commonRates.contains(inRate))
        nextRate = inRate;
    else if (std::abs(outRate - currentOutputSampleRate_) > 0.5 && commonRates.contains(outRate))
        nextRate = outRate;
    else if (!commonRates.contains(nextRate))
        nextRate = pickClosestRate(commonRates, inRate > 0.0 ? inRate : requestedSampleRate_);

    const auto commonBufs = getAvailableBufferSizes();
    int nextBuf = currentBufferSize_;
    if (inBuf != currentBufferSize_ && commonBufs.contains(inBuf))
        nextBuf = inBuf;
    else if (outBuf != currentOutputBufferSize_ && commonBufs.contains(outBuf))
        nextBuf = outBuf;
    else if (!commonBufs.contains(nextBuf))
        nextBuf = pickClosestBufferSize(commonBufs, requestedBufferSize_);

    auto* savedCallback = activeCallback_.load(std::memory_order_acquire);
    if (savedCallback == nullptr)
        savedCallback = lastActiveCallback_;

    const auto err = open(requestedInputChannels_, requestedOutputChannels_, nextRate, nextBuf);
    if (err.isEmpty() && savedCallback != nullptr)
        start(savedCallback);
    else if (err.isNotEmpty() && savedCallback != nullptr)
        savedCallback->audioDeviceError(err);

    if (onExternalReconfigure_)
        onExternalReconfigure_();
}

} // namespace choralim::app
