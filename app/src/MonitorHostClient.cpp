// SPDX-License-Identifier: GPL-3.0-or-later

#include "MonitorHostClient.h"

#if CHORALIM_WITH_MONITOR

#include <choralim/host/MonitorIpcProtocol.h>
#include <choralim/host/MonitorSharedMemory.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace choralim::app {

namespace {

using host::MonitorCommandType;
using host::MonitorShmBlock;
using host::MonitorStatusCode;
using host::MonitorStatusSnapshot;

constexpr int kTimerIntervalMs = 10;
/// Worker audio thread wakes at least every 20 ms; this much silence means it is hung.
constexpr std::uint64_t kHeartbeatTimeoutMs = 2500;
constexpr std::uint64_t kAttachTimeoutMs = 10000;
constexpr std::uint64_t kLoadTimeoutMs = 60000;
constexpr int kShutdownWaitMs = 1500;

} // namespace

//==============================================================================================
MonitorHostClient::MonitorHostClient() = default;

MonitorHostClient::~MonitorHostClient()
{
    stopTimer();
    shutdownWorker(true);
}

//==============================================================================================
// Message thread API
//==============================================================================================
void MonitorHostClient::load(const juce::File& pluginFile)
{
    const auto pendingName = pluginFile.getFileNameWithoutExtension();
    const auto pendingPath = pluginFile.getFullPathName();

    if (!pluginFile.hasFileExtension("vst3") || !pluginFile.exists()) {
        error_ = "Select an installed VST3 effect.";
        localError_ = true;
        if (slots_.empty() && pendingLoads_ == 0) {
            status_ = Status::Error;
            name_ = pendingName;
            path_ = pendingPath;
            latencySamples_ = 0;
            editorVisible_ = false;
        }
        return;
    }

    if (slots_.size() + static_cast<std::size_t>(pendingLoads_) >= host::kMonitorMaxSlots) {
        error_ = "Monitor chain is full (maximum 6 effects).";
        localError_ = true;
        if (slots_.empty() && pendingLoads_ == 0) {
            status_ = Status::Error;
            name_ = pendingName;
            path_ = pendingPath;
        }
        return;
    }

    juce::String error;
    if (!ensureWorker(error)) {
        error_ = error;
        localError_ = true;
        if (slots_.empty() && pendingLoads_ == 0) {
            status_ = Status::Error;
            name_ = pendingName;
            path_ = pendingPath;
            latencySamples_ = 0;
            editorVisible_ = false;
        }
        return;
    }

    error_.clear();
    localError_ = false;
    loadingName_ = pendingName;
    loadingPath_ = pendingPath;
    ++pendingLoads_;
    loadStartedMs_ = host::steadyClockMillis();

    if (slots_.empty()) {
        status_ = Status::Loading;
        name_ = pendingName;
        path_ = pendingPath;
        latencySamples_ = 0;
        editorVisible_ = false;
        // First load carries the current stream format, superseding any queued reconfigure.
        formatDirty_.store(false, std::memory_order_relaxed);
        ++generation_;
    } else if (formatDirty_.exchange(false, std::memory_order_acq_rel)) {
        disengageRt();
        ++generation_;
        queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                    [](const PendingCommand& c) { return c.type == Command::Configure; }),
                     queue_.end());
        enqueue(Command::Configure);
    }

    enqueue(Command::Load, pendingPath);
    pumpCommands();
}

void MonitorHostClient::unload()
{
    disengageRt();
    queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                [](const PendingCommand& c) { return c.type != Command::Shutdown; }),
                 queue_.end());
    slots_.clear();
    pendingLoads_ = 0;
    status_ = Status::Empty;
    name_.clear();
    path_.clear();
    loadingName_.clear();
    loadingPath_.clear();
    error_.clear();
    localError_ = false;
    latencySamples_ = 0;
    editorVisible_ = false;
    allSlotsBypassed_.store(false, std::memory_order_release);

    if (channel_ != nullptr) {
        enqueue(Command::Unload, {}, host::kMonitorAllSlots);
        pumpCommands();
    }
}

void MonitorHostClient::unloadSlot(int slotIndex)
{
    if (slotIndex < 0 || static_cast<std::size_t>(slotIndex) >= slots_.size())
        return;

    error_.clear();
    localError_ = false;
    slots_.erase(slots_.begin() + slotIndex);
    if (slots_.empty()) {
        disengageRt();
        name_.clear();
        path_.clear();
        latencySamples_ = 0;
        editorVisible_ = false;
        allSlotsBypassed_.store(false, std::memory_order_release);
        status_ = (pendingLoads_ > 0) ? Status::Loading : Status::Empty;
    } else {
        recomputeChainSummary();
    }

    if (channel_ != nullptr) {
        enqueue(Command::Unload, {}, static_cast<std::uint32_t>(slotIndex));
        pumpCommands();
    }
}

void MonitorHostClient::showEditor(int slotIndex)
{
    if (channel_ == nullptr || slotIndex < 0)
        return;
    const bool validLoaded = static_cast<std::size_t>(slotIndex) < slots_.size();
    const bool validPendingFirst = slots_.empty() && pendingLoads_ > 0 && slotIndex == 0;
    if (!validLoaded && !validPendingFirst)
        return;

#if defined(_WIN32)
    // Let the helper's editor window take the foreground from the studio window.
    if (const auto* shm = channel_->block(); shm != nullptr && shm->workerPid != 0)
        (void) ::AllowSetForegroundWindow(static_cast<DWORD>(shm->workerPid));
#endif
    const auto idx = static_cast<std::uint32_t>(slotIndex);
    if (std::none_of(queue_.begin(), queue_.end(),
                     [idx](const PendingCommand& c) {
                         return c.type == Command::ShowEditor && c.slotIndex == idx;
                     })) {
        enqueue(Command::ShowEditor, {}, idx);
    }
    pumpCommands();
}

void MonitorHostClient::hideEditor(int slotIndex)
{
    if (channel_ == nullptr)
        return;
    const std::uint32_t idx = (slotIndex < 0) ? host::kMonitorAllSlots : static_cast<std::uint32_t>(slotIndex);
    if (slotIndex >= 0 && static_cast<std::size_t>(slotIndex) < slots_.size()) {
        slots_[static_cast<std::size_t>(slotIndex)].editorVisible = false;
        recomputeChainSummary();
    } else if (slotIndex < 0) {
        for (auto& slot : slots_)
            slot.editorVisible = false;
        recomputeChainSummary();
    }
    enqueue(Command::HideEditor, {}, idx);
    pumpCommands();
}

void MonitorHostClient::setSlotBypassed(int slotIndex, bool bypassed)
{
    if (slotIndex < 0 || static_cast<std::size_t>(slotIndex) >= slots_.size())
        return;

    error_.clear();
    localError_ = false;
    slots_[static_cast<std::size_t>(slotIndex)].bypassed = bypassed;
    recomputeChainSummary();

    if (channel_ != nullptr) {
        enqueue(Command::SetSlotBypass, {}, static_cast<std::uint32_t>(slotIndex), 0u, bypassed ? 1u : 0u);
        pumpCommands();
    }
}

void MonitorHostClient::moveSlot(int fromIndex, int toIndex)
{
    if (fromIndex < 0 || toIndex < 0
        || static_cast<std::size_t>(fromIndex) >= slots_.size()
        || static_cast<std::size_t>(toIndex) >= slots_.size()
        || fromIndex == toIndex)
        return;

    error_.clear();
    localError_ = false;
    const auto itFrom = slots_.begin() + fromIndex;
    const auto itTo = slots_.begin() + toIndex;
    if (fromIndex < toIndex)
        std::rotate(itFrom, itFrom + 1, itTo + 1);
    else
        std::rotate(itTo, itFrom, itFrom + 1);
    recomputeChainSummary();

    if (channel_ != nullptr) {
        enqueue(Command::MoveSlot, {}, static_cast<std::uint32_t>(fromIndex),
                static_cast<std::uint32_t>(toIndex));
        pumpCommands();
    }
}

void MonitorHostClient::clearError()
{
    error_.clear();
    localError_ = false;
    if (slots_.empty() && pendingLoads_ == 0 && status_ == Status::Error) {
        status_ = Status::Empty;
        name_.clear();
        path_.clear();
    }
}

double MonitorHostClient::insertDelayMs() const noexcept
{
    if (!rtEngaged_.load(std::memory_order_acquire)
        || isBypassed()
        || allSlotsBypassed_.load(std::memory_order_acquire))
        return 0.0;
    return 1000.0 * (static_cast<double>(latencySamples_) + rtDelay_ + guardSamples_.load(std::memory_order_relaxed))
         / sampleRate_.load(std::memory_order_relaxed);
}

juce::var MonitorHostClient::state() const
{
    auto* obj = new juce::DynamicObject();
    const juce::var result(obj);

    const bool hasSlots = !slots_.empty();
    const char* status = "empty";
    if (pendingLoads_ > 0) {
        status = "loading";
    } else if (hasSlots) {
        status = "active";
    } else if (status_ == Status::Error) {
        status = "error";
    }

    const bool chainAudible = hasSlots && !isBypassed() && !allSlotsBypassed_.load(std::memory_order_relaxed);
    const juce::String displayName = (pendingLoads_ > 0) ? loadingName_
                                                         : (hasSlots ? slots_.front().name : name_);
    const juce::String displayPath = (pendingLoads_ > 0) ? loadingPath_
                                                         : (hasSlots ? slots_.front().path : path_);

    juce::Array<juce::var> slotArray;
    slotArray.ensureStorageAllocated(static_cast<int>(slots_.size()));
    for (const auto& slot : slots_) {
        auto* slotObj = new juce::DynamicObject();
        slotObj->setProperty("name", slot.name);
        slotObj->setProperty("path", slot.path);
        slotObj->setProperty("bypassed", slot.bypassed);
        slotObj->setProperty("latencySamples", std::max(0, slot.latencySamples));
        slotObj->setProperty("editorVisible", slot.editorVisible);
        slotArray.add(juce::var(slotObj));
    }

    obj->setProperty("status", status);
    obj->setProperty("name", displayName);
    obj->setProperty("path", displayPath);
    obj->setProperty("bypassed", isBypassed());
    const int guard = guardSamples_.load(std::memory_order_relaxed);
    obj->setProperty("guardSamples", guard);
    obj->setProperty("resetting", hasSlots && !rtEngaged_.load(std::memory_order_relaxed));
    obj->setProperty("pipelineSamples", chainAudible ? maxBlockSize_.load(std::memory_order_relaxed) + guard : 0);
    obj->setProperty("latencySamples", hasSlots ? latencySamples_ : 0);
    obj->setProperty("error", error_);
    obj->setProperty("editorVisible", hasSlots && editorVisible_);
    obj->setProperty("lateBlocks", static_cast<juce::int64>(lateBlocks_.load(std::memory_order_relaxed)));
    obj->setProperty("processedBlocks", static_cast<juce::int64>(processedBlocks_.load(std::memory_order_relaxed)));
    obj->setProperty("maxSlots", kMaxSlots);
    obj->setProperty("slots", slotArray);
    return result;
}

void MonitorHostClient::resetEffects()
{
    if (slots_.empty() || pendingLoads_ != 0)
        return;
    // Use the normal generation barrier. Old responses cannot enter the new stream.
    disengageRt();
    lateBlocks_.store(0, std::memory_order_relaxed);
    formatDirty_.store(true, std::memory_order_release);
    timerCallback();
}

void MonitorHostClient::setStreamFormat(double sampleRate, int maxBlockSize) noexcept
{
    // Any thread: atomics only. The message-thread timer re-prepares the worker.
    rtEngaged_.store(false, std::memory_order_seq_cst);
    if (std::isfinite(sampleRate) && sampleRate > 0.0)
        sampleRate_.store(sampleRate, std::memory_order_relaxed);
    if (maxBlockSize > 0)
        maxBlockSize_.store(std::min(maxBlockSize, static_cast<int>(host::kMonitorMaxBlockSamples)),
                            std::memory_order_relaxed);
    formatDirty_.store(true, std::memory_order_release);
}

//==============================================================================================
// Worker lifecycle (message thread)
//==============================================================================================
juce::File MonitorHostClient::findWorkerExecutable()
{
#if JUCE_WINDOWS
    const juce::String fileName { "choralim-plugin-host.exe" };
#else
    const juce::String fileName { "choralim-plugin-host" };
#endif
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    const juce::File candidates[] = {
        exe.getSiblingFile(fileName),
        juce::File::getSpecialLocation(juce::File::currentApplicationFile).getSiblingFile(fileName),
    };
    for (const auto& candidate : candidates) {
        if (candidate.existsAsFile())
            return candidate;
    }
    return {};
}

bool MonitorHostClient::ensureWorker(juce::String& error)
{
    if (channel_ != nullptr && process_ != nullptr && process_->isRunning())
        return true;

    shutdownWorker(false);

    const auto executable = findWorkerExecutable();
    if (executable == juce::File {}) {
        error = "The Choralim monitor host (choralim-plugin-host) is missing next to the app.";
        return false;
    }

    auto channel = std::make_unique<host::MonitorSharedChannel>();
    std::string channelError;
    if (!channel->create(host::makeMonitorSessionId(), &channelError)) {
        error = "Could not create the monitor audio channel: " + juce::String(channelError);
        return false;
    }

    auto process = std::make_unique<juce::ChildProcess>();
    const juce::StringArray args { executable.getFullPathName(), "--session",
                                   juce::String(channel->sessionId()) };
    // No stdout/stderr pipes: a chatty plug-in can never block the helper on a full pipe.
    if (!process->start(args, 0)) {
        error = "Could not start the Choralim monitor host.";
        return false;
    }

    channel_ = std::move(channel);
    process_ = std::move(process);
    sentSeq_ = 0;
    sentGeneration_ = 0;
    queue_.clear();
    spawnedMs_ = host::steadyClockMillis();
    lateBlocks_.store(0, std::memory_order_relaxed);
    processedBlocks_.store(0, std::memory_order_relaxed);

    // Fresh session: the audio-thread view starts from the new block's sequence numbers.
    rtShm_ = channel_->block();
    rtLastSeq_ = rtReadSeq_ = 0;

    startTimer(kTimerIntervalMs);
    return true;
}

void MonitorHostClient::shutdownWorker(bool graceful)
{
    disengageRt();
    rtShm_ = nullptr;

    if (process_ != nullptr) {
        if (graceful && process_->isRunning() && channel_ != nullptr) {
            if (auto* shm = channel_->block()) {
                shm->shutdownRequested.store(1u, std::memory_order_release);
            }
            if (!process_->waitForProcessToFinish(kShutdownWaitMs))
                (void) process_->kill();
        } else if (process_->isRunning()) {
            (void) process_->kill();
        }
        process_.reset();
    }

    if (channel_ != nullptr) {
        channel_->close();
        channel_.reset();
    }
    queue_.clear();
    sentSeq_ = 0;
    stopTimer();
}

void MonitorHostClient::failWorker(const juce::String& message)
{
    shutdownWorker(false);
    slots_.clear();
    pendingLoads_ = 0;
    allSlotsBypassed_.store(false, std::memory_order_release);
    status_ = Status::Error;
    error_ = message;
    localError_ = false;
    latencySamples_ = 0;
    editorVisible_ = false;
}

void MonitorHostClient::enqueue(Command type, const juce::String& path,
                                std::uint32_t slotIndex, std::uint32_t targetSlotIndex,
                                std::uint32_t flag)
{
    queue_.push_back({ type, path, slotIndex, targetSlotIndex, flag });
}

void MonitorHostClient::pumpCommands()
{
    if (channel_ == nullptr || queue_.empty())
        return;
    auto* shm = channel_->block();
    if (shm == nullptr)
        return;
    if (shm->ackCommandSeq.load(std::memory_order_acquire) < sentSeq_)
        return; // single-slot mailbox still busy

    const auto command = queue_.front();
    queue_.pop_front();

    MonitorCommandType type = MonitorCommandType::None;
    switch (command.type) {
        case Command::Load:          type = MonitorCommandType::LoadPlugin; break;
        case Command::Unload:        type = MonitorCommandType::UnloadPlugin; break;
        case Command::Configure:     type = MonitorCommandType::ConfigureStream; break;
        case Command::ShowEditor:    type = MonitorCommandType::ShowEditor; break;
        case Command::HideEditor:    type = MonitorCommandType::HideEditor; break;
        case Command::Shutdown:      type = MonitorCommandType::Shutdown; break;
        case Command::SetSlotBypass: type = MonitorCommandType::SetSlotBypass; break;
        case Command::MoveSlot:      type = MonitorCommandType::MoveSlot; break;
    }

    if (command.type == Command::Load)
        loadStartedMs_ = host::steadyClockMillis();

    // Payload first, then publish the sequence number with release semantics.
    shm->commandType = static_cast<std::uint32_t>(type);
    shm->sampleRate = sampleRate_.load(std::memory_order_relaxed);
    shm->maxBlockSize = static_cast<std::uint32_t>(maxBlockSize_.load(std::memory_order_relaxed));
    shm->streamGeneration = generation_;
    shm->commandSlotIndex = command.slotIndex;
    shm->commandTargetSlotIndex = command.targetSlotIndex;
    shm->commandFlag = command.flag;
    host::copyCString(shm->commandPluginPath, sizeof(shm->commandPluginPath), command.path.toStdString());
    inflight_ = command.type;
    sentGeneration_ = generation_;
    shm->commandSeq.store(++sentSeq_, std::memory_order_release);
}

void MonitorHostClient::timerCallback()
{
    if (channel_ == nullptr || process_ == nullptr) {
        stopTimer();
        return;
    }

    auto* shm = channel_->block();
    const std::uint64_t now = host::steadyClockMillis();
    shm->hostHeartbeatMs.store(now, std::memory_order_release);

    if (!process_->isRunning()) {
        if (!slots_.empty() || pendingLoads_ > 0 || status_ == Status::Active || status_ == Status::Loading)
            failWorker("The monitor effect stopped unexpectedly. Monitoring fell back to the dry signal.");
        else
            shutdownWorker(false);
        return;
    }

    if (shm->workerPid == 0) {
        if (now - spawnedMs_ > kAttachTimeoutMs)
            failWorker("The Choralim monitor host did not start.");
        return;
    }

    const std::uint64_t heartbeat = shm->workerHeartbeatMs.load(std::memory_order_acquire);
    if (heartbeat != 0 && now > heartbeat && now - heartbeat > kHeartbeatTimeoutMs) {
        failWorker("The monitor effect stopped responding. Monitoring fell back to the dry signal.");
        return;
    }

    if (pendingLoads_ > 0 && now - loadStartedMs_ > kLoadTimeoutMs) {
        failWorker("The effect took too long to load.");
        return;
    }

    if (formatDirty_.exchange(false, std::memory_order_acq_rel)) {
        disengageRt();
        ++generation_;
        queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                    [](const PendingCommand& c) { return c.type == Command::Configure; }),
                     queue_.end());
        enqueue(Command::Configure);
    }

    pumpCommands();
    refreshFromWorker();
}

void MonitorHostClient::recomputeChainSummary() noexcept
{
    int activeLatency = 0;
    bool anyEditor = false;
    bool allBypassed = !slots_.empty();

    for (const auto& slot : slots_) {
        if (!slot.bypassed) {
            activeLatency += std::max(0, slot.latencySamples);
            allBypassed = false;
        }
        anyEditor |= slot.editorVisible;
    }

    latencySamples_ = activeLatency;
    editorVisible_ = anyEditor;
    if (!slots_.empty()) {
        name_ = slots_.front().name;
        path_ = slots_.front().path;
    }

    const bool prevAllBypassed = allSlotsBypassed_.exchange(allBypassed, std::memory_order_acq_rel);
    if (prevAllBypassed != allBypassed)
        resetPipeline();
}

void MonitorHostClient::refreshFromWorker()
{
    auto* shm = channel_->block();
    MonitorStatusSnapshot snap;
    if (!host::readWorkerStatus(*shm, snap))
        return;

    const bool caughtUp = snap.ackCommandSeq >= sentSeq_ && queue_.empty();
    if (!caughtUp) {
        if (rtEngaged_.load(std::memory_order_relaxed) && sentGeneration_ != rtGeneration_)
            disengageRt();
        return;
    }

    if (status_ == Status::Empty && pendingLoads_ == 0 && slots_.empty()) {
        // Unloaded on our side; nothing to adopt.
        disengageRt();
        return;
    }

    pendingLoads_ = 0;

    slots_.clear();
    slots_.reserve(snap.slots.size());
    for (const auto& s : snap.slots) {
        SlotState item;
        item.name = juce::String::fromUTF8(s.name.c_str());
        item.path = juce::String::fromUTF8(s.path.c_str());
        item.bypassed = s.bypassed;
        item.latencySamples = std::max(0, s.latencySamples);
        item.editorVisible = s.editorVisible;
        slots_.push_back(std::move(item));
    }

    if (!slots_.empty()) {
        status_ = Status::Active;
        recomputeChainSummary();
        latencySamples_ = snap.latencySamples;
        editorVisible_ = snap.editorVisible;
        if (!snap.errorMessage.empty()) {
            error_ = juce::String::fromUTF8(snap.errorMessage.c_str());
            localError_ = false;
        } else if (!localError_) {
            error_.clear();
        }

        if (snap.activeStreamGeneration == generation_ && !formatDirty_.load(std::memory_order_acquire)) {
            if (!rtEngaged_.load(std::memory_order_relaxed) || rtGeneration_ != generation_)
                engageRt();
        } else {
            disengageRt();
        }
        return;
    }

    disengageRt();
    latencySamples_ = 0;
    editorVisible_ = false;
    allSlotsBypassed_.store(false, std::memory_order_release);

    switch (snap.status) {
        case MonitorStatusCode::Error:
            status_ = Status::Error;
            error_ = snap.errorMessage.empty() ? juce::String("The effect could not be loaded.")
                                               : juce::String::fromUTF8(snap.errorMessage.c_str());
            if (!snap.pluginName.empty())
                name_ = juce::String::fromUTF8(snap.pluginName.c_str());
            if (!snap.pluginPath.empty())
                path_ = juce::String::fromUTF8(snap.pluginPath.c_str());
            break;

        case MonitorStatusCode::Empty:
            if (inflight_ == Command::Unload) {
                status_ = Status::Empty;
                name_.clear();
                path_.clear();
                error_.clear();
            } else if (status_ == Status::Active || status_ == Status::Loading) {
                status_ = Status::Error;
                error_ = "The effect was unloaded by the monitor host.";
            }
            break;

        case MonitorStatusCode::Loading:
            break;

        case MonitorStatusCode::Active:
            status_ = Status::Empty;
            name_.clear();
            path_.clear();
            error_.clear();
            break;
    }
}

void MonitorHostClient::disengageRt() noexcept
{
    rtEngaged_.store(false, std::memory_order_seq_cst);
    // Only the control thread waits for the callback to leave shared memory.
    while (rtBusy_.load(std::memory_order_seq_cst))
        std::this_thread::yield();
}

void MonitorHostClient::engageRt() noexcept
{
    if (channel_ == nullptr || channel_->block() == nullptr)
        return;
    disengageRt();
    rtShm_ = channel_->block();
    rtGeneration_ = generation_;
    rtDelay_ = maxBlockSize_.load(std::memory_order_relaxed);
    const double sr = sampleRate_.load(std::memory_order_relaxed);
    guardSamples_.store(0, std::memory_order_relaxed);
    rtMissWindow_ = rtMissCount_ = 0;
    rtWindowSamples_ = static_cast<int>(std::clamp(sr, 8000.0, 768000.0));
    // ~0.67 ms de-click ramp (32 samples @ 48 kHz, 64 @ 96 kHz), bounded to [16, 64].
    rtFadeSamples_ = std::clamp(static_cast<int>(std::lround(sr * 0.00067)), 16, 64);
    rtFadeInTotal_ = 0;
    rtFadeInRemaining_ = 0;
    rtLastOutL_ = 0.0f;
    rtLastOutR_ = 0.0f;
    rtDropPending_ = false;
    rtNeedsFadeIn_ = false;
    resetPipeline();
    rtEngaged_.store(true, std::memory_order_seq_cst);
}

//==============================================================================================
// Audio thread
//==============================================================================================
bool MonitorHostClient::processRt(const float* input, float* outLeft, float* outRight, int numSamples,
                                  MonitorCapture* capture) noexcept
{
    if (capture)
        capture->delay = 0;
    if (input == nullptr || numSamples <= 0 || (outLeft == nullptr && outRight == nullptr)
        || numSamples > static_cast<int>(host::kMonitorMaxBlockSamples))
        return false;

    rtBusy_.store(true, std::memory_order_seq_cst);
    if (!rtEngaged_.load(std::memory_order_seq_cst) || bypassed_.load(std::memory_order_relaxed)
        || allSlotsBypassed_.load(std::memory_order_relaxed) || rtShm_ == nullptr) {
        rtBusy_.store(false, std::memory_order_seq_cst);
        return false;
    }

    MonitorShmBlock& shm = *rtShm_;
    const auto n = static_cast<std::size_t>(numSamples);
    const int fadeCap = std::clamp(rtFadeSamples_, 1, 64);

    const auto writeFadeOutToSilence = [&](float startL, float startR) noexcept {
        if (startL == 0.0f && startR == 0.0f) {
            if (outLeft != nullptr)
                std::memset(outLeft, 0, n * sizeof(float));
            if (outRight != nullptr)
                std::memset(outRight, 0, n * sizeof(float));
            return;
        }
        const int fadeLen = std::min(numSamples, fadeCap);
        const float invFade = 1.0f / static_cast<float>(fadeLen);
        for (int i = 0; i < fadeLen; ++i) {
            const float gain = static_cast<float>(fadeLen - 1 - i) * invFade;
            if (outLeft != nullptr)
                outLeft[i] = startL * gain;
            if (outRight != nullptr)
                outRight[i] = startR * gain;
        }
        if (fadeLen < numSamples) {
            const auto tail = static_cast<std::size_t>(numSamples - fadeLen);
            if (outLeft != nullptr)
                std::memset(outLeft + fadeLen, 0, tail * sizeof(float));
            if (outRight != nullptr)
                std::memset(outRight + fadeLen, 0, tail * sizeof(float));
        }
    };

    const int guard = guardSamples_.load(std::memory_order_relaxed);
    const int delay = rtDelay_ + guard;
    const bool externalReset = reset_.exchange(false, std::memory_order_acq_rel);
    if (externalReset) {
        rtLastOutL_ = rtLastOutR_ = 0.0f;
        rtMissWindow_ = rtMissCount_ = 0;
    }
    rtMissWindow_ = std::max(0, rtMissWindow_ - numSamples);

    const auto miss = [&](bool missedDeadline) noexcept {
        // Count separate stalls, not every callback during one long stall.
        // Change latency only while already fading out; never remove the
        // extra buffer mid-phrase. No device change or Tap A discontinuity.
        if (missedDeadline && !rtDropPending_ && guard == 0) {
            if (rtMissWindow_ == 0) {
                rtMissCount_ = 0;
                rtMissWindow_ = rtWindowSamples_;
            }
            if (++rtMissCount_ >= 3)
                guardSamples_.store(rtDelay_, std::memory_order_relaxed);
        }
        writeFadeOutToSilence(rtLastOutL_, rtLastOutR_);
        rtLastOutL_ = 0.0f;
        rtLastOutR_ = 0.0f;
        rtDropPending_ = true;
        rtNeedsFadeIn_ = true;
        rtFadeInRemaining_ = 0;
        rtFadeInTotal_ = 0;
        lateBlocks_.fetch_add(1, std::memory_order_relaxed);
        rtBusy_.store(false, std::memory_order_seq_cst);
        return true;
    };

    if (rtDelay_ <= 0 || numSamples > rtDelay_ || !shm.workerReadyForAudio.load(std::memory_order_acquire))
        return miss(false);

    const auto completed = shm.responseSeq.load(std::memory_order_acquire);
    if (completed - rtReadSeq_ > rtLastSeq_ - rtReadSeq_ || rtLastSeq_ - rtReadSeq_ > 2)
        return miss(false);
    if (externalReset || rtDropPending_) {
        // Wait for outstanding slots to be returned before recycling them.
        // These samples belong to a bypassed or expired interval.
        if (completed != rtLastSeq_)
            return miss(false);
        rtReadSeq_ = completed;
        rtHead_ = 0;
        rtPending_ = 0;
        std::fill_n(delayedLeft_.begin(), delay, 0.0f);
        std::fill_n(delayedRight_.begin(), delay, 0.0f);
        std::fill_n(delayedValid_.begin(), delay, 0);
        rtDropPending_ = false;
        rtFadeInRemaining_ = 0;
        rtFadeInTotal_ = 0;
        if (externalReset) {
            rtLastOutL_ = 0.0f;
            rtLastOutR_ = 0.0f;
            rtNeedsFadeIn_ = false;
        }
    }

    // At most two responses are available. Place each at its original
    // sample position, even if it arrived a callback later than usual.
    while (rtReadSeq_ != completed) {
        const auto& reply = shm.audio(++rtReadSeq_);
        const int frames = static_cast<int>(reply.requestNumSamples);
        if (frames <= 0 || frames > rtPending_)
            return miss(false);
        const bool good = reply.responseNumSamples == reply.requestNumSamples
                       && reply.responseGeneration == rtGeneration_;
        int write = (rtHead_ + delay - rtPending_) % delay;
        rtPending_ -= frames;
        if (good) {
            if (rtNeedsFadeIn_) {
                rtNeedsFadeIn_ = false;
                rtFadeInTotal_ = std::min(delay, fadeCap);
                rtFadeInRemaining_ = rtFadeInTotal_;
            }
            for (int i = 0; i < frames; ++i) {
                const auto slot = static_cast<std::size_t>(write);
                float sampleL = host::sanitizeMonitorSample(reply.outputLeft[i]);
                float sampleR = host::sanitizeMonitorSample(reply.outputRight[i]);
                if (rtFadeInRemaining_ > 0) {
                    const int step = rtFadeInTotal_ - rtFadeInRemaining_ + 1;
                    const float gain = static_cast<float>(step) / static_cast<float>(rtFadeInTotal_);
                    sampleL *= gain;
                    sampleR *= gain;
                    --rtFadeInRemaining_;
                }
                delayedLeft_[slot] = sampleL;
                delayedRight_[slot] = sampleR;
                delayedValid_[slot] = 1;
                if (++write == delay)
                    write = 0;
            }
            processedBlocks_.fetch_add(1, std::memory_order_relaxed);
        } else {
            // Worker replied with an empty/mismatched block (e.g., brief park during slot edit):
            // fade smoothly from the preceding buffered sample to silence and ramp back in next.
            const auto prevSlot = static_cast<std::size_t>((write + delay - 1) % delay);
            const float startL = delayedLeft_[prevSlot];
            const float startR = delayedRight_[prevSlot];
            const int fadeLen = (startL != 0.0f || startR != 0.0f) ? std::min(frames, fadeCap) : 0;
            const float invFade = fadeLen > 0 ? (1.0f / static_cast<float>(fadeLen)) : 0.0f;
            for (int i = 0; i < frames; ++i) {
                const auto slot = static_cast<std::size_t>(write);
                delayedValid_[slot] = 0;
                if (i < fadeLen) {
                    const float gain = static_cast<float>(fadeLen - 1 - i) * invFade;
                    delayedLeft_[slot] = startL * gain;
                    delayedRight_[slot] = startR * gain;
                } else {
                    delayedLeft_[slot] = 0.0f;
                    delayedRight_[slot] = 0.0f;
                }
                if (++write == delay)
                    write = 0;
            }
            rtNeedsFadeIn_ = true;
            rtFadeInRemaining_ = 0;
            rtFadeInTotal_ = 0;
            lateBlocks_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    // A protected stream can keep publishing DI during a one-block
    // scheduling slip, as long as no unreturned slot would be reused.
    if (rtLastSeq_ - rtReadSeq_ >= 2 || rtPending_ + numSamples > delay
        || (guard == 0 && rtPending_ != 0))
        return miss(true);
    auto& request = shm.audio(++rtLastSeq_);
    std::memcpy(request.inputMono, input, n * sizeof(float));
    request.requestNumSamples = static_cast<std::uint32_t>(numSamples);
    request.requestGeneration = rtGeneration_;
    rtPending_ += numSamples;
    shm.requestSeq.store(rtLastSeq_, std::memory_order_release);
    if (capture)
        capture->delay = static_cast<std::size_t>(delay)
            + static_cast<std::size_t>(std::max(0, shm.liveLatencySamples.load(std::memory_order_relaxed)));
    float lastL = 0.0f;
    float lastR = 0.0f;
    for (int i = 0; i < numSamples; ++i) {
        const auto slot = static_cast<std::size_t>(rtHead_);
        lastL = delayedLeft_[slot];
        lastR = delayedRight_[slot];
        if (capture) {
            const auto frame = static_cast<std::size_t>(i);
            capture->left[frame] = lastL;
            capture->right[frame] = lastR;
            capture->valid[frame] = delayedValid_[slot];
        }
        if (outLeft != nullptr)
            outLeft[i] = lastL;
        if (outRight != nullptr)
            outRight[i] = lastR;
        if (++rtHead_ == delay)
            rtHead_ = 0;
    }
    rtLastOutL_ = lastL;
    rtLastOutR_ = lastR;
    rtBusy_.store(false, std::memory_order_seq_cst);
    return true;
}

} // namespace choralim::app

#endif // CHORALIM_WITH_MONITOR
