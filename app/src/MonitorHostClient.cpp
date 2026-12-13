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
    disengageRt();
    queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                [](const PendingCommand& c) {
                                    return c.type == Command::Load || c.type == Command::Unload
                                        || c.type == Command::ShowEditor || c.type == Command::Configure;
                                }),
                 queue_.end());

    name_ = pluginFile.getFileNameWithoutExtension();
    path_ = pluginFile.getFullPathName();
    error_.clear();
    latencySamples_ = 0;
    editorVisible_ = false;

    if (!pluginFile.hasFileExtension("vst3") || !pluginFile.exists()) {
        status_ = Status::Error;
        error_ = "Select an installed VST3 effect.";
        return;
    }

    juce::String error;
    if (!ensureWorker(error)) {
        status_ = Status::Error;
        error_ = error;
        return;
    }

    status_ = Status::Loading;
    loadStartedMs_ = host::steadyClockMillis();
    // A load carries the current stream format, so it supersedes any queued reconfigure.
    formatDirty_.store(false, std::memory_order_relaxed);
    ++generation_;
    enqueue(Command::Load, path_);
    pumpCommands();
}

void MonitorHostClient::unload()
{
    disengageRt();
    queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                [](const PendingCommand& c) {
                                    return c.type == Command::Load || c.type == Command::ShowEditor;
                                }),
                 queue_.end());
    status_ = Status::Empty;
    name_.clear();
    path_.clear();
    error_.clear();
    latencySamples_ = 0;
    editorVisible_ = false;

    if (channel_ != nullptr) {
        enqueue(Command::Unload);
        pumpCommands();
    }
}

void MonitorHostClient::showEditor()
{
    if (channel_ == nullptr || (status_ != Status::Active && status_ != Status::Loading))
        return;

#if defined(_WIN32)
    // Let the helper's editor window take the foreground from the studio window.
    if (const auto* shm = channel_->block(); shm != nullptr && shm->workerPid != 0)
        (void) ::AllowSetForegroundWindow(static_cast<DWORD>(shm->workerPid));
#endif
    if (std::none_of(queue_.begin(), queue_.end(), [](const PendingCommand& c) { return c.type == Command::ShowEditor; }))
        enqueue(Command::ShowEditor);
    pumpCommands();
}

double MonitorHostClient::insertDelayMs() const noexcept
{
    if (!rtEngaged_.load(std::memory_order_acquire) || isBypassed())
        return 0.0;
    return 1000.0 * (static_cast<double>(latencySamples_) + rtDelay_)
         / sampleRate_.load(std::memory_order_relaxed);
}

juce::var MonitorHostClient::state() const
{
    auto* obj = new juce::DynamicObject();
    const juce::var result(obj);

    const char* status = "empty";
    switch (status_) {
        case Status::Empty:   status = "empty"; break;
        case Status::Loading: status = "loading"; break;
        case Status::Active:  status = "active"; break;
        case Status::Error:   status = "error"; break;
    }

    obj->setProperty("status", status);
    obj->setProperty("name", name_);
    obj->setProperty("path", path_);
    obj->setProperty("bypassed", isBypassed());
    obj->setProperty("pipelineSamples", status_ == Status::Active && !isBypassed()
                     ? maxBlockSize_.load(std::memory_order_relaxed) : 0);
    obj->setProperty("latencySamples", status_ == Status::Active ? latencySamples_ : 0);
    obj->setProperty("error", status_ == Status::Error ? error_ : juce::String {});
    obj->setProperty("editorVisible", status_ == Status::Active && editorVisible_);
    obj->setProperty("lateBlocks", static_cast<juce::int64>(lateBlocks_.load(std::memory_order_relaxed)));
    obj->setProperty("processedBlocks", static_cast<juce::int64>(processedBlocks_.load(std::memory_order_relaxed)));
    return result;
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
    rtLastSeq_ = 0;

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
    status_ = Status::Error;
    error_ = message;
    latencySamples_ = 0;
    editorVisible_ = false;
}

void MonitorHostClient::enqueue(Command type, const juce::String& path)
{
    queue_.push_back({ type, path });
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
        case Command::Load:       type = MonitorCommandType::LoadPlugin; break;
        case Command::Unload:     type = MonitorCommandType::UnloadPlugin; break;
        case Command::Configure:  type = MonitorCommandType::ConfigureStream; break;
        case Command::ShowEditor: type = MonitorCommandType::ShowEditor; break;
        case Command::Shutdown:   type = MonitorCommandType::Shutdown; break;
    }

    // Payload first, then publish the sequence number with release semantics.
    shm->commandType = static_cast<std::uint32_t>(type);
    shm->sampleRate = sampleRate_.load(std::memory_order_relaxed);
    shm->maxBlockSize = static_cast<std::uint32_t>(maxBlockSize_.load(std::memory_order_relaxed));
    shm->streamGeneration = generation_;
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
        failWorker("The monitor effect stopped unexpectedly. Monitoring fell back to the dry signal.");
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

    if (status_ == Status::Loading && now - loadStartedMs_ > kLoadTimeoutMs) {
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

    if (status_ == Status::Empty) {
        // Unloaded on our side; nothing to adopt.
        disengageRt();
        return;
    }

    switch (snap.status) {
        case MonitorStatusCode::Active:
            status_ = Status::Active;
            if (!snap.pluginName.empty())
                name_ = juce::String::fromUTF8(snap.pluginName.c_str());
            latencySamples_ = snap.latencySamples;
            editorVisible_ = snap.editorVisible;
            error_.clear();
            if (snap.activeStreamGeneration == generation_ && !formatDirty_.load(std::memory_order_acquire)) {
                if (!rtEngaged_.load(std::memory_order_relaxed) || rtGeneration_ != generation_)
                    engageRt();
            } else {
                disengageRt();
            }
            break;

        case MonitorStatusCode::Error:
            disengageRt();
            status_ = Status::Error;
            error_ = snap.errorMessage.empty() ? juce::String("The effect could not be loaded.")
                                               : juce::String::fromUTF8(snap.errorMessage.c_str());
            latencySamples_ = 0;
            editorVisible_ = false;
            break;

        case MonitorStatusCode::Loading:
            disengageRt();
            break;

        case MonitorStatusCode::Empty:
            disengageRt();
            if (status_ == Status::Active || status_ == Status::Loading) {
                status_ = Status::Error;
                error_ = "The effect was unloaded by the monitor host.";
            }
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
    resetPipeline();
    rtEngaged_.store(true, std::memory_order_seq_cst);
}

//==============================================================================================
// Audio thread
//==============================================================================================
bool MonitorHostClient::processRt(const float* input, float* outLeft, float* outRight, int numSamples) noexcept
{
    if (input == nullptr || numSamples <= 0 || (outLeft == nullptr && outRight == nullptr)
        || numSamples > static_cast<int>(host::kMonitorMaxBlockSamples))
        return false;

    rtBusy_.store(true, std::memory_order_seq_cst);
    if (!rtEngaged_.load(std::memory_order_seq_cst) || bypassed_.load(std::memory_order_relaxed)
        || rtShm_ == nullptr) {
        rtBusy_.store(false, std::memory_order_seq_cst);
        return false;
    }

    MonitorShmBlock& shm = *rtShm_;
    const auto n = static_cast<std::size_t>(numSamples);
    const auto writeSilence = [&]() noexcept {
        if (outLeft != nullptr)
            std::memset(outLeft, 0, n * sizeof(float));
        if (outRight != nullptr)
            std::memset(outRight, 0, n * sizeof(float));
    };

    const int delay = rtDelay_;
    if (numSamples > delay || !shm.workerReadyForAudio.load(std::memory_order_acquire)
        || shm.responseSeq.load(std::memory_order_acquire) != rtLastSeq_) {
        // A late response belongs to a time slot that has already passed. Never replay it.
        resetPipeline();
        writeSilence();
        lateBlocks_.fetch_add(1, std::memory_order_relaxed);
        rtBusy_.store(false, std::memory_order_seq_cst);
        return true;
    }

    std::memcpy(shm.inputMono, input, n * sizeof(float));
    if (reset_.exchange(false, std::memory_order_acq_rel)) {
        rtHead_ = 0;
        rtPending_ = 0;
        std::fill_n(delayedLeft_.begin(), delay, 0.0f);
        std::fill_n(delayedRight_.begin(), delay, 0.0f);
    }

    if (rtPending_ > 0) {
        const bool good = shm.responseNumSamples == static_cast<std::uint32_t>(rtPending_)
                       && shm.responseGeneration == rtGeneration_;
        int write = (rtHead_ + delay - rtPending_) % delay;
        for (int i = 0; i < rtPending_; ++i) {
            const auto slot = static_cast<std::size_t>(write);
            delayedLeft_[slot] = good ? host::sanitizeMonitorSample(shm.outputLeft[i]) : 0.0f;
            delayedRight_[slot] = good ? host::sanitizeMonitorSample(shm.outputRight[i]) : 0.0f;
            if (++write == delay) write = 0;
        }
        (good ? processedBlocks_ : lateBlocks_).fetch_add(1, std::memory_order_relaxed);
    }

    // Publish only after the last read of the worker's output.
    shm.requestNumSamples = static_cast<std::uint32_t>(numSamples);
    shm.requestGeneration = rtGeneration_;
    shm.requestSeq.store(++rtLastSeq_, std::memory_order_release);
    rtPending_ = numSamples;
    for (int i = 0; i < numSamples; ++i) {
        const auto slot = static_cast<std::size_t>(rtHead_);
        if (outLeft) outLeft[i] = delayedLeft_[slot];
        if (outRight) outRight[i] = delayedRight_[slot];
        if (++rtHead_ == delay) rtHead_ = 0;
    }
    rtBusy_.store(false, std::memory_order_seq_cst);
    return true;
}

} // namespace choralim::app

#endif // CHORALIM_WITH_MONITOR
