// SPDX-License-Identifier: GPL-3.0-or-later
//
// MonitorHostClient — studio side of the crash-isolated Tap B live monitor chain.
//
// Spawns `choralim-plugin-host --session <id>` next to the Choralim executable, owns the shared
// memory block (choralim/host/MonitorSharedMemory.h), drives the worker's command mailbox for an
// ordered serial chain of up to 6 VST3 effects, and exchanges one audio block per device callback
// with it.
//
//   AudioEngine RT callback ──► processRt(conditioned DI) ──► shm.audio(seq).inputMono ──► worker RT thread
//                                     ▲                                        (serial VST3 chain)
//                                     └──────── shm.audio(seq).outputLeft/Right ◄────────────┘
//
// One device buffer normally. Repeated worker misses arm a second, bounded buffer
// until the next stream preparation. No callback waits for the other process.
//
// Fallback: whenever the chain is not engaged (empty, reconfiguring, globally bypassed, all slots
// bypassed, worker crashed or hung) processRt() returns false and the caller keeps its dry Tap B
// passthrough. The caller's monitor mute is respected by not calling processRt() at all.
//
// Threading
//  * load / unload / unloadSlot / setSlotBypassed / moveSlot / showEditor / hideEditor /
//    clearError / state / ~MonitorHostClient : message thread.
//  * setBypassed / setStreamFormat : any thread (atomics only).
//  * processRt : audio thread only. Zero heap allocations, zero user-space locks, no I/O.
#pragma once

#if CHORALIM_WITH_MONITOR

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <array>
#include <atomic>
#include <choralim/host/MonitorIpcProtocol.h>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

namespace choralim::host {
class MonitorSharedChannel;
struct MonitorShmBlock;
} // namespace choralim::host

namespace choralim::app {

// Optional preallocated copy of the actual stereo return, even on a mono device.
// A zero delay marks an unavailable block. Validity distinguishes real silence
// (e.g. a noise gate) from priming, stale replies and dropout concealment.
struct MonitorCapture {
    std::array<float, host::kMonitorMaxBlockSamples> left{}, right{};
    std::array<std::uint8_t, host::kMonitorMaxBlockSamples> valid{};
    std::size_t delay = 0;
};

class MonitorHostClient final : private juce::Timer {
public:
    MonitorHostClient();
    ~MonitorHostClient() override;

    MonitorHostClient(const MonitorHostClient&) = delete;
    MonitorHostClient& operator=(const MonitorHostClient&) = delete;

    static constexpr int kMaxSlots = static_cast<int>(host::kMonitorMaxSlots);

    // ---- Message thread -------------------------------------------------------------------
    /// Appends a VST3 effect by explicit path, starting the helper process if necessary.
    void load(const juce::File& pluginFile);
    /// Removes all loaded effects from the chain.
    void unload();
    /// Removes a single effect by zero-based index without resetting other slots.
    void unloadSlot(int slotIndex);
    /// Opens the native editor window for zero-based `slotIndex` (defaults to 0).
    void showEditor(int slotIndex = 0);
    /// Closes the native editor window for zero-based `slotIndex` (or all when < 0).
    void hideEditor(int slotIndex = -1);
    /// Sets per-slot bypass for zero-based `slotIndex`.
    void setSlotBypassed(int slotIndex, bool bypassed);
    /// Moves the effect at `fromIndex` to `toIndex` without resetting plugin state.
    void moveSlot(int fromIndex, int toIndex);
    /// Clears any non-fatal error message without modifying loaded slots.
    void clearError();
    /// Re-prepare the current chain without unloading slots or changing the audio device.
    void resetEffects();
    [[nodiscard]] int slotCount() const noexcept { return static_cast<int>(slots_.size()); }
    /// {status:'empty'|'loading'|'active'|'error', name, path, bypassed, pipelineSamples,
    ///  latencySamples, error, editorVisible, lateBlocks, processedBlocks,
    ///  maxSlots:6, slots:[{name, path, bypassed, latencySamples, editorVisible}]}
    [[nodiscard]] juce::var state() const;
    [[nodiscard]] double insertDelayMs() const noexcept;

    // ---- Any thread ---------------------------------------------------------------------------
    void setBypassed(bool bypassed) noexcept
    {
        if (bypassed_.exchange(bypassed) != bypassed) resetPipeline();
    }
    void resetPipeline() noexcept { reset_.store(true, std::memory_order_release); }
    [[nodiscard]] bool isBypassed() const noexcept { return bypassed_.load(std::memory_order_relaxed); }
    /// Called from audioDeviceAboutToStart. Disengages the wet path until the worker has
    /// re-prepared the effect for the new format.
    void setStreamFormat(double sampleRate, int maxBlockSize) noexcept;

    // ---- Audio thread -------------------------------------------------------------------------
    /// Runs one block of conditioned mono DI through the hosted effect. Returns false (outputs
    /// untouched) when the effect is not engaged, so the caller keeps its dry passthrough. Returns
    /// true when it wrote the outputs: the wet signal, or silence for a late block.
    bool processRt(const float* input, float* outLeft, float* outRight, int numSamples,
                   MonitorCapture* capture = nullptr) noexcept;

private:
    enum class Status { Empty, Loading, Active, Error };
    enum class Command : std::uint32_t {
        Load = 1,
        Unload = 2,
        Configure = 3,
        ShowEditor = 4,
        HideEditor = 5,
        Shutdown = 6,
        SetSlotBypass = 7,
        MoveSlot = 8
    };

    struct PendingCommand {
        Command type;
        juce::String path;
        std::uint32_t slotIndex = 0;
        std::uint32_t targetSlotIndex = 0;
        std::uint32_t flag = 0;
    };

    struct SlotState {
        juce::String name;
        juce::String path;
        bool bypassed = false;
        int latencySamples = 0;
        bool editorVisible = false;
    };

    friend struct MonitorClientTest;
    void timerCallback() override;

    bool ensureWorker(juce::String& error);
    void shutdownWorker(bool graceful);
    void failWorker(const juce::String& message);
    void enqueue(Command type, const juce::String& path = {},
                 std::uint32_t slotIndex = 0, std::uint32_t targetSlotIndex = 0,
                 std::uint32_t flag = 0);
    void pumpCommands();
    void refreshFromWorker();
    void recomputeChainSummary() noexcept;
    void disengageRt() noexcept;
    void engageRt() noexcept;
    [[nodiscard]] static juce::File findWorkerExecutable();

    // ---- Message thread state -------------------------------------------------------------------
    std::unique_ptr<host::MonitorSharedChannel> channel_;
    std::unique_ptr<juce::ChildProcess> process_;
    std::deque<PendingCommand> queue_;
    std::uint64_t sentSeq_ = 0;
    Command inflight_ = Command::Configure;
    std::uint32_t generation_ = 1;
    std::uint32_t sentGeneration_ = 0;
    std::uint64_t spawnedMs_ = 0;
    std::uint64_t loadStartedMs_ = 0;
    int pendingLoads_ = 0;

    Status status_ = Status::Empty;
    std::vector<SlotState> slots_;
    juce::String name_;
    juce::String path_;
    juce::String loadingName_;
    juce::String loadingPath_;
    juce::String error_;
    int latencySamples_ = 0;
    bool editorVisible_ = false;
    bool localError_ = false;

    // ---- Shared with the audio thread -------------------------------------------------------------
    std::atomic<double> sampleRate_ { 48000.0 };
    std::atomic<int> maxBlockSize_ { 512 };
    std::atomic<bool> formatDirty_ { true };
    std::atomic<bool> bypassed_ { false };
    std::atomic<bool> allSlotsBypassed_ { false };
    std::atomic<int> guardSamples_ { 0 };
    std::atomic<std::uint64_t> lateBlocks_ { 0 };
    std::atomic<std::uint64_t> processedBlocks_ { 0 };

    // Dekker handshake: the message thread clears rtEngaged_ and waits for rtBusy_ == false before
    // touching anything below; the audio thread sets rtBusy_ before checking rtEngaged_.
    std::atomic<bool> rtEngaged_ { false };
    std::atomic<bool> rtBusy_ { false };

    // Written by the message thread only while disengaged; otherwise audio-thread owned.
    std::atomic<bool> reset_ { true };
    // Circular delay compensates short callbacks without dropping samples.
    std::array<float, 2 * host::kMonitorMaxBlockSamples> delayedLeft_{}, delayedRight_{};
    std::array<std::uint8_t, 2 * host::kMonitorMaxBlockSamples> delayedValid_{};
    int rtHead_ = 0;
    int rtDelay_ = 0;
    int rtPending_ = 0; // Frames submitted but not copied to the delay line.
    std::uint64_t rtReadSeq_ = 0;
    int rtMissWindow_ = 0;
    int rtWindowSamples_ = 48000;
    int rtMissCount_ = 0;
    int rtFadeSamples_ = 32;
    int rtFadeInTotal_ = 0;
    int rtFadeInRemaining_ = 0;
    float rtLastOutL_ = 0.0f;
    float rtLastOutR_ = 0.0f;
    bool rtDropPending_ = false;
    bool rtNeedsFadeIn_ = false;
    host::MonitorShmBlock* rtShm_ = nullptr;
    std::uint32_t rtGeneration_ = 0;
    std::uint64_t rtLastSeq_ = 0;
};

} // namespace choralim::app

#endif // CHORALIM_WITH_MONITOR
