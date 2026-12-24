// SPDX-License-Identifier: GPL-3.0-or-later
//
// choralim-plugin-host — crash-isolated Tap B live monitor worker.
//
// Choralim Studio spawns this helper with `--session <id>`, creates the shared-memory block
// (choralim/host/MonitorIpcProtocol.h) and sends control commands through its mailbox. The worker
// hosts an ordered serial chain of up to 6 VST3 effects from explicit paths, runs them on one
// dedicated real-time thread fed by shared memory from the studio's audio callback, and can show
// each effect's native editor. A third-party crash here only takes down the monitor bus: Tap A Dry
// DI capture lives in the studio process and never depends on this one.
//
// Threads in this process
//  * message thread : JUCE dispatch loop. Command mailbox, plugin load/prepare/unload, editor
//                     window, status publishing, host liveness checks.
//  * audio thread   : waits for a host request, runs AudioPluginInstance::processBlock on
//                     pre-allocated buffers, publishes the response. No allocations or blocking
//                     locks (only a try-lock on the plugin callback lock, as JUCE hosts do).
//
// Without JUCE (core-only configurations) this compiles to a stub that answers --version and
// --protocol only.

#include <choralim/core/version.hpp>
#include <choralim/host/MonitorIpcProtocol.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#if defined(__APPLE__) && defined(CHORALIM_HOST_WITH_JUCE) && CHORALIM_HOST_WITH_JUCE
namespace choralim::host {
void initialiseMacApplication();
void setMacMonitorActivity(bool active);
}
#endif

#if defined(CHORALIM_HOST_WITH_JUCE) && CHORALIM_HOST_WITH_JUCE
#  include <juce_audio_processors/juce_audio_processors.h>
#  include <juce_gui_basics/juce_gui_basics.h>
#  include "TabRenderIpc.h"
#  include <algorithm>
#  include <array>
#  include <atomic>
#  include <chrono>
#  include <cmath>
#  include <memory>
#  include <thread>
#  include <vector>
#  if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#    include <immintrin.h>
#  elif defined(_MSC_VER) && defined(_M_ARM64)
#    include <intrin.h>
#  endif
#  if defined(__APPLE__)
#    include <mach/mach_time.h>
#    include <mach/thread_act.h>
#    include <mach/thread_policy.h>
#    include <pthread.h>
#  endif
#  define CHORALIM_WORKER_HOSTS_PLUGINS 1
#else
#  define CHORALIM_WORKER_HOSTS_PLUGINS 0
#endif

namespace {

constexpr std::string_view kToolName = "choralim-plugin-host";
constexpr std::string_view kProtocolName = "choralim.plugin-host";
constexpr int kProtocolVersion = 3;

constexpr int kExitOk = 0;
constexpr int kExitFailure = 1;
constexpr int kExitUsage = 2;

void printUsage(std::FILE* stream)
{
    std::fprintf(stream,
                 "Usage: %.*s [--session <id> | --render-tab <id> | --version | --protocol | --help]\n"
                 "\n"
                 "Crash-isolated VST3 host for live monitoring and tab playback. Choralim Studio\n"
                 "starts a separate worker for each session or offline render.\n"
                 "\n"
                 "  --session <id>  Attach to the studio's shared-memory monitor session.\n"
                 "  --render-tab <id>  Render a single offline tab playback request.\n"
                 "  --version       Print the tool and Choralim core version.\n"
                 "  --protocol      Print the IPC handshake descriptor as one line of JSON.\n"
                 "  --help          Show this message.\n",
                 static_cast<int>(kToolName.size()),
                 kToolName.data());
}

void printVersion()
{
    std::printf("%.*s %s\n", static_cast<int>(kToolName.size()), kToolName.data(), choralim::core::kVersionString);
}

void printProtocol()
{
    std::printf("{\"tool\":\"%.*s\",\"protocol\":\"%.*s\",\"protocolVersion\":%d,"
                "\"shmVersion\":%u,\"coreVersion\":\"%s\",\"capabilities\":[%s]}\n",
                static_cast<int>(kToolName.size()),
                kToolName.data(),
                static_cast<int>(kProtocolName.size()),
                kProtocolName.data(),
                kProtocolVersion,
                static_cast<unsigned>(choralim::host::kMonitorShmVersion),
                choralim::core::kVersionString,
                CHORALIM_WORKER_HOSTS_PLUGINS ? "\"vst3\",\"editor\",\"shared-memory-audio\",\"serial-chain\",\"render-tab\"" : "");
}

#if CHORALIM_WORKER_HOSTS_PLUGINS

using namespace choralim::host;

constexpr int kCommandPollMs = 5;
constexpr std::uint64_t kHostCheckIntervalMs = 500;

inline void cpuPause() noexcept
{
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
    _mm_pause();
#elif defined(_MSC_VER) && defined(_M_ARM64)
    __yield();
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    asm volatile("yield" ::: "memory");
#else
    std::this_thread::yield();
#endif
}

#if defined(__APPLE__)
struct MacRealtimeClock {
    double nsToTicks = 1.0;

    MacRealtimeClock() noexcept
    {
        mach_timebase_info_data_t info {};
        if (::mach_timebase_info(&info) == KERN_SUCCESS && info.numer != 0u)
            nsToTicks = static_cast<double>(info.denom) / static_cast<double>(info.numer);
    }

    void applyPolicy(double sampleRate, int blockSize) const noexcept
    {
        if (!(sampleRate > 0.0) || blockSize <= 0)
            return;
        // Clamp to XNU's real-time time-constraint bounds (200 us .. 40 ms).
        const double periodNs = std::clamp((static_cast<double>(blockSize) / sampleRate) * 1.0e9,
                                           200'000.0,
                                           40'000'000.0);
        const double constraintNs = periodNs;
        const double computationNs = std::clamp(periodNs * 0.85, 50'000.0, constraintNs);

        thread_time_constraint_policy_data_t policy {};
        policy.period = static_cast<std::uint32_t>(periodNs * nsToTicks);
        policy.computation = static_cast<std::uint32_t>(computationNs * nsToTicks);
        policy.constraint = static_cast<std::uint32_t>(constraintNs * nsToTicks);
        policy.preemptible = 1;
        (void) ::thread_policy_set(::pthread_mach_thread_np(::pthread_self()),
                                   THREAD_TIME_CONSTRAINT_POLICY,
                                   reinterpret_cast<thread_policy_t>(&policy),
                                   THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    }

    void sleepNs(std::int64_t ns) const noexcept
    {
        if (ns <= 0)
            return;
        const auto ticks = static_cast<std::uint64_t>(static_cast<double>(ns) * nsToTicks);
        if (ticks > 0u)
            (void) ::mach_wait_until(::mach_absolute_time() + ticks);
    }
};
#endif

//==============================================================================================
// Plugin editor window. Closing it only hides the editor; the plugin keeps processing.
class EditorWindow final : public juce::DocumentWindow {
public:
    EditorWindow(const juce::String& title, juce::AudioProcessorEditor* editor, std::function<void()> onClose)
        : juce::DocumentWindow(title,
                               juce::Colour(0xff0c0c0f),
                               juce::DocumentWindow::closeButton | juce::DocumentWindow::minimiseButton),
          onClose_(std::move(onClose))
    {
        setUsingNativeTitleBar(true);
        setContentNonOwned(editor, true);
        setResizable(editor->isResizable(), false);
        centreWithSize(getWidth(), getHeight());
    }

    void closeButtonPressed() override
    {
        if (onClose_)
            onClose_();
    }

private:
    std::function<void()> onClose_;
};

//==============================================================================================
class MonitorWorker final : private juce::Timer {
public:
    explicit MonitorWorker(MonitorSharedChannel& channel)
        : shm_(*channel.block())
    {
        slots_.reserve(kMonitorMaxSlots);
        lastCommandSeq_ = 0;
        publish(MonitorStatusCode::Empty);
        audioThread_ = std::make_unique<AudioThread>(*this);
        constexpr double kInitialPeriodMs = 1000.0 * 64.0 / 48000.0;
        const auto rtOptions = juce::Thread::RealtimeOptions {}
                                   .withPeriodMs(kInitialPeriodMs)
                                   .withProcessingTimeMs(kInitialPeriodMs * 0.85)
                                   .withMaximumProcessingTimeMs(kInitialPeriodMs);
        if (!audioThread_->startRealtimeThread(rtOptions))
            audioThread_->startThread(juce::Thread::Priority::highest);
        startTimer(kCommandPollMs);
    }

    ~MonitorWorker() override
    {
        lifetime_.reset();
        stopTimer();
#if defined(__APPLE__)
        setMacMonitorActivity(false);
#endif
        parkAudio();
        releaseDetachedSlots(slots_);

        if (audioThread_ != nullptr) {
            audioThread_->signalThreadShouldExit();
            audioThread_->stopThread(2000);
        }
    }

private:
    struct Slot {
        std::unique_ptr<juce::AudioPluginInstance> plugin;
        juce::String name;
        juce::String path;
        bool bypassed = false;
        int mainInputChannels = 0;
        int mainOutputChannels = 0;
        int totalChannels = 2;
        int latencySamples = 0;

        // Pre-allocated on the message thread (off audio path or while audio is parked).
        juce::AudioBuffer<float> buffer;
        juce::MidiBuffer midi;

        // Message thread only.
        std::unique_ptr<juce::AudioProcessorEditor> editor;
        std::unique_ptr<EditorWindow> window;
        std::shared_ptr<int> alive = std::make_shared<int>(0);
    };

    //==========================================================================================
    // Audio thread
    class AudioThread final : public juce::Thread {
    public:
        explicit AudioThread(MonitorWorker& owner) : juce::Thread("Choralim Monitor Audio"), owner_(owner) {}
        void run() override { owner_.audioLoop(*this); }

    private:
        MonitorWorker& owner_;
    };

    void audioLoop(juce::Thread& thread)
    {
#if defined(_WIN32)
        const ScopedWorkerAudioPriority priority; // MMCSS "Pro Audio"
        constexpr DWORD highResolution = 0x2;
        const auto timer = ::CreateWaitableTimerExW(nullptr, nullptr, highResolution, TIMER_ALL_ACCESS);
#elif defined(__APPLE__)
        const MacRealtimeClock macClock;
#endif
        const juce::ScopedNoDenormals noDenormals;
        // Only the isolated helper sleeps or spins. No OS waits or locks ever touch the studio RT callback.
        using Clock = std::chrono::steady_clock;
        using Ns = std::chrono::nanoseconds;

        // Wake ahead of the predicted callback by the OS timer jitter margin, then short-spin
        // with cpuPause() to observe requestSeq within a few microseconds. On macOS, sleeping
        // via mach_wait_until between blocks also keeps the RT thread well inside XNU's
        // time-constraint computation budget (avoiding RT demotion).
#if defined(_WIN32)
        // Windows WaitableTimer (even HIGH_RESOLUTION) can oversleep by ~1.0-1.4 ms under load;
        // keep a 1.5 ms margin so 32/64-frame streams avoid timer jitter and 128+ frames still sleep.
        constexpr std::int64_t kSleepMarginNs = 1'500'000;
        constexpr std::int64_t kMinSleepNs = 250'000;
#elif defined(__APPLE__)
        // macOS RT mach_wait_until wakes within ~20-150 us and sleeping between blocks keeps
        // the thread well within XNU's THREAD_TIME_CONSTRAINT_POLICY computation budget.
        constexpr std::int64_t kSleepMarginNs = 250'000;
        constexpr std::int64_t kMinSleepNs = 80'000;
#else
        constexpr std::int64_t kSleepMarginNs = 500'000;
        constexpr std::int64_t kMinSleepNs = 150'000;
#endif
        constexpr std::int64_t kPostResponseSpinNs = 30'000;
        constexpr std::int64_t kMaxActiveSleepNs = 5'000'000;
        constexpr std::int64_t kReadyIdleCapNs = 500'000;
        constexpr std::int64_t kReadyIdleFloorNs = 50'000;
        constexpr std::int64_t kUnreadyIdleSleepNs = 2'500'000;
        constexpr std::uint64_t kHeartbeatIntervalMs = 20u;

        const auto sleepNs = [&](std::int64_t ns) noexcept {
            if (ns <= 0)
                return;
#if defined(_WIN32)
            if (timer != nullptr) {
                LARGE_INTEGER due {};
                due.QuadPart = -std::max<std::int64_t>(1, ns / 100);
                if (::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                    ::WaitForSingleObject(timer, 15);
                    return;
                }
            }
#elif defined(__APPLE__)
            macClock.sleepNs(ns);
            return;
#endif
            std::this_thread::sleep_for(Ns(ns));
        };

        std::uint64_t lastSeq = 0;
        std::uint32_t seenFormatVersion = 0;
        double cachedSampleRate = 48000.0;
        int cachedBlockSize = 64;
        std::int64_t lastPeriodNs = 1'333'333;

        bool streamActive = false;
        bool phaseLocked = false;
        bool caughtInSpin = false;
        auto lastPhaseAnchor = Clock::now();
        auto lastActivityTime = lastPhaseAnchor;
        std::uint64_t lastHeartbeatMs = steadyClockMillis();
        shm_.workerHeartbeatMs.store(lastHeartbeatMs, std::memory_order_release);

        const auto maybeUpdateHeartbeat = [&]() noexcept {
            const std::uint64_t nowMs = steadyClockMillis();
            if (nowMs >= lastHeartbeatMs + kHeartbeatIntervalMs || nowMs < lastHeartbeatMs) {
                lastHeartbeatMs = nowMs;
                shm_.workerHeartbeatMs.store(nowMs, std::memory_order_release);
            }
        };

        while (!thread.threadShouldExit()) {
            const std::uint32_t fmtVer = rtFormatVersion_.load(std::memory_order_acquire);
            if (fmtVer != seenFormatVersion) {
                seenFormatVersion = fmtVer;
                cachedSampleRate = rtTargetSampleRate_.load(std::memory_order_relaxed);
                cachedBlockSize = rtTargetBlockSize_.load(std::memory_order_relaxed);
                if (cachedSampleRate > 0.0 && cachedBlockSize > 0) {
                    lastPeriodNs = std::clamp(
                        static_cast<std::int64_t>(std::llround((static_cast<double>(cachedBlockSize) / cachedSampleRate) * 1.0e9)),
                        std::int64_t { 150'000 },
                        std::int64_t { 40'000'000 });
#if defined(__APPLE__)
                    macClock.applyPolicy(cachedSampleRate, cachedBlockSize);
#endif
                }
                phaseLocked = false;
            }

            if (shm_.requestSeq.load(std::memory_order_acquire) != lastSeq) {
                // The host can publish a second request before we wake. Never skip the first.
                const auto seq = lastSeq + 1;
                auto& block = shm_.audio(seq);
                const auto arrivalTime = Clock::now();
                lastSeq = seq;
                maybeUpdateHeartbeat();

                const std::uint32_t numSamples = block.requestNumSamples;
                const std::uint32_t generation = block.requestGeneration;

                // Dekker handshake with parkAudio(): announce busy first, then check readiness.
                shm_.workerAudioBusy.store(1u, std::memory_order_seq_cst);
                bool produced = false;
                if (shm_.workerReadyForAudio.load(std::memory_order_seq_cst) != 0u
                    && generation == preparedGeneration_
                    && numSamples > 0u && numSamples <= kMonitorMaxBlockSamples) {
                    produced = processAudio(block, static_cast<int>(numSamples));
                }
                shm_.workerAudioBusy.store(0u, std::memory_order_seq_cst);

                block.responseNumSamples = produced ? numSamples : 0u;
                block.responseGeneration = generation;
                shm_.responseSeq.store(seq, std::memory_order_release);

                const auto doneTime = Clock::now();
                lastActivityTime = doneTime;
                if (produced && numSamples > 0u && cachedSampleRate > 0.0) {
                    lastPeriodNs = std::clamp(
                        static_cast<std::int64_t>(std::llround((static_cast<double>(numSamples) / cachedSampleRate) * 1.0e9)),
                        std::int64_t { 150'000 },
                        std::int64_t { 40'000'000 });
                    if (caughtInSpin) {
                        phaseLocked = true;
                        lastPhaseAnchor = arrivalTime;
                    } else {
                        // Woke from sleep into an already-pending request: spin-catch the next block
                        // so lastPhaseAnchor snaps directly to true hardware callback phase.
                        phaseLocked = false;
                    }
                    streamActive = true;
                } else {
                    streamActive = false;
                    phaseLocked = false;
                }
                caughtInSpin = false;
                continue;
            }

            maybeUpdateHeartbeat();

            if (shm_.workerReadyForAudio.load(std::memory_order_acquire) == 0u) {
                streamActive = false;
                phaseLocked = false;
                caughtInSpin = false;
                sleepNs(kUnreadyIdleSleepNs);
                continue;
            }

            if (!streamActive) {
                // Keep armed-but-idle sleep strictly below half the current block period (capped at 0.5 ms)
                // so resuming from mute/bypass/pause at 32/64 frames does not drop startup blocks.
                const auto readyIdleNs = std::clamp(lastPeriodNs / 2, kReadyIdleFloorNs, kReadyIdleCapNs);
                caughtInSpin = false;
                sleepNs(readyIdleNs);
                continue;
            }

            // Active stream: first spin briefly for immediate back-to-back arrivals (bursts/short blocks).
            const auto now = Clock::now();
            const auto expectedNext = lastPhaseAnchor + Ns(lastPeriodNs);
            if (phaseLocked) {
                const auto remNs = std::chrono::duration_cast<Ns>(expectedNext - now).count();
                if (remNs > kSleepMarginNs + kMinSleepNs) {
                    const auto postSpinEnd = lastActivityTime + Ns(kPostResponseSpinNs);
                    if (now < postSpinEnd) {
                        bool arrived = false;
                        caughtInSpin = true;
                        while (!thread.threadShouldExit()) {
                            for (int i = 0; i < 16; ++i) {
                                if (shm_.requestSeq.load(std::memory_order_acquire) != lastSeq) {
                                    arrived = true;
                                    break;
                                }
                                cpuPause();
                            }
                            if (arrived || Clock::now() >= postSpinEnd
                                || shm_.workerReadyForAudio.load(std::memory_order_acquire) == 0u)
                                break;
                        }
                        if (arrived)
                            continue;
                    }

                    const auto sleepBudgetNs = std::chrono::duration_cast<Ns>(expectedNext - Clock::now()).count()
                                             - kSleepMarginNs;
                    if (sleepBudgetNs >= kMinSleepNs) {
                        caughtInSpin = false;
                        sleepNs(std::min(sleepBudgetNs, kMaxActiveSleepNs));
                        continue;
                    }
                }
            }

            // Bounded arrival spin window: catch requestSeq within microseconds, then back off to idle
            // sleep automatically if audio stops, mutes, or bypasses.
            const auto spinBase = phaseLocked ? std::max(expectedNext, Clock::now()) : lastActivityTime;
            const auto spinWindowNs = std::clamp(
                phaseLocked ? lastPeriodNs : (lastPeriodNs * 2),
                std::int64_t { 1'500'000 },
                std::int64_t { 4'000'000 });
            const auto spinDeadline = spinBase + Ns(spinWindowNs);

            caughtInSpin = true;
            while (!thread.threadShouldExit()) {
                for (int i = 0; i < 16; ++i) {
                    if (shm_.requestSeq.load(std::memory_order_acquire) != lastSeq)
                        goto request_arrived;
                    cpuPause();
                }
                if (shm_.workerReadyForAudio.load(std::memory_order_acquire) == 0u) {
                    streamActive = false;
                    phaseLocked = false;
                    caughtInSpin = false;
                    break;
                }
                if (Clock::now() >= spinDeadline) {
                    streamActive = false;
                    phaseLocked = false;
                    caughtInSpin = false;
                    break;
                }
            }
        request_arrived:;
        }
#if defined(_WIN32)
        if (timer != nullptr)
            ::CloseHandle(timer);
#endif
    }

    /// Audio thread, only while the message thread has published workerReadyForAudio.
    bool processAudio(MonitorAudioBlock& block, int numSamples) noexcept
    {
        if (slots_.empty() || preparedBlockSize_ <= 0)
            return false;

        for (int offset = 0; offset < numSamples; offset += preparedBlockSize_) {
            const int n = std::min(preparedBlockSize_, numSamples - offset);
            const auto bytes = static_cast<std::size_t>(n) * sizeof(float);
            std::memcpy(busL_.data(), block.inputMono + offset, bytes);
            std::memcpy(busR_.data(), block.inputMono + offset, bytes);
            bool busIsMono = true;

            for (const auto& slotPtr : slots_) {
                if (slotPtr == nullptr || slotPtr->bypassed || slotPtr->plugin == nullptr)
                    continue;

                auto& slot = *slotPtr;
                auto* plugin = slot.plugin.get();
                const juce::ScopedTryLock pluginLock(plugin->getCallbackLock());
                if (!pluginLock.isLocked() || plugin->isSuspended())
                    return false;

                // Never reallocates: slot.totalChannels and preparedBlockSize_ were allocated in prepareSlot().
                slot.buffer.setSize(slot.totalChannels, n, false, false, true);
                const int writtenInputs = (slot.mainInputChannels >= 2) ? 2 : (slot.mainInputChannels == 1 ? 1 : 0);
                for (int ch = writtenInputs; ch < slot.totalChannels; ++ch)
                    slot.buffer.clear(ch, 0, n);

                if (slot.mainInputChannels == 1) {
                    float* dst = slot.buffer.getWritePointer(0);
                    if (busIsMono) {
                        std::memcpy(dst, busL_.data(), bytes);
                    } else {
                        for (int i = 0; i < n; ++i) {
                            const auto idx = static_cast<std::size_t>(i);
                            dst[i] = 0.5f * (busL_[idx] + busR_[idx]);
                        }
                    }
                } else if (slot.mainInputChannels >= 2) {
                    std::memcpy(slot.buffer.getWritePointer(0), busL_.data(), bytes);
                    std::memcpy(slot.buffer.getWritePointer(1), busR_.data(), bytes);
                }

                slot.midi.clear();
                plugin->processBlock(slot.buffer, slot.midi);

                const float* ch0 = slot.buffer.getReadPointer(0);
                if (slot.mainOutputChannels == 1) {
                    for (int i = 0; i < n; ++i) {
                        const auto idx = static_cast<std::size_t>(i);
                        const float s = sanitizeMonitorInternalSample(ch0[i]);
                        busL_[idx] = s;
                        busR_[idx] = s;
                    }
                    busIsMono = true;
                } else {
                    const float* ch1 = slot.buffer.getReadPointer(1);
                    for (int i = 0; i < n; ++i) {
                        const auto idx = static_cast<std::size_t>(i);
                        busL_[idx] = sanitizeMonitorInternalSample(ch0[i]);
                        busR_[idx] = sanitizeMonitorInternalSample(ch1[i]);
                    }
                    busIsMono = false;
                }
            }

            float* outL = block.outputLeft + offset;
            float* outR = block.outputRight + offset;
            for (int i = 0; i < n; ++i) {
                const auto idx = static_cast<std::size_t>(i);
                outL[i] = sanitizeMonitorSample(busL_[idx]);
                outR[i] = sanitizeMonitorSample(busR_[idx]);
            }
        }
        return true;
    }

    //==========================================================================================
    // Message thread
    void parkAudio() noexcept
    {
        shm_.workerReadyForAudio.store(0u, std::memory_order_seq_cst);
        while (shm_.workerAudioBusy.load(std::memory_order_seq_cst) != 0u)
            std::this_thread::yield();
    }

    void unparkAudio() noexcept
    {
        if (!slots_.empty() && preparedBlockSize_ > 0) {
            if (rtFormatVersion_.load(std::memory_order_relaxed) == 0u
                || std::abs(rtTargetSampleRate_.load(std::memory_order_relaxed) - sampleRate_) > 0.5
                || rtTargetBlockSize_.load(std::memory_order_relaxed) != preparedBlockSize_) {
                rtTargetSampleRate_.store(sampleRate_, std::memory_order_relaxed);
                rtTargetBlockSize_.store(preparedBlockSize_, std::memory_order_relaxed);
                rtFormatVersion_.fetch_add(1u, std::memory_order_release);
            }
            shm_.workerReadyForAudio.store(1u, std::memory_order_seq_cst);
        }
    }

    [[nodiscard]] static double sanitizeSampleRate(double sampleRate) noexcept
    {
        return (std::isfinite(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 768000.0) ? sampleRate : 48000.0;
    }

    [[nodiscard]] static int sanitizeMaxBlock(std::uint32_t maxBlock) noexcept
    {
        return static_cast<int>(std::clamp<std::uint32_t>(maxBlock, 16u, kMonitorMaxBlockSamples));
    }

    void timerCallback() override
    {
        const std::uint64_t now = steadyClockMillis();
        if (now - lastHostCheckMs_ >= kHostCheckIntervalMs) {
            lastHostCheckMs_ = now;
#if defined(__APPLE__)
            // The helper has no audio device of its own, so macOS can treat it as idle.
            const auto requests = shm_.requestSeq.load(std::memory_order_relaxed);
            setMacMonitorActivity(requests != lastActivitySeq_);
            lastActivitySeq_ = requests;
#endif
            if (shm_.shutdownRequested.load(std::memory_order_acquire) != 0u || !isProcessAlive(shm_.hostPid)) {
                quit();
                return;
            }
            // Effects may change their reported latency after a preset / parameter change.
            if (!slots_.empty() && preparedBlockSize_ > 0) {
                bool latencyChanged = false;
                for (const auto& slot : slots_) {
                    if (slot != nullptr && slot->plugin != nullptr) {
                        const int current = std::max(0, slot->plugin->getLatencySamples());
                        if (current != slot->latencySamples) {
                            slot->latencySamples = current;
                            latencyChanged = true;
                        }
                    }
                }
                if (latencyChanged)
                    publishCurrent();
            }
        }

        const std::uint64_t seq = shm_.commandSeq.load(std::memory_order_acquire);
        if (seq == lastCommandSeq_)
            return;

        // Copy the payload before acknowledging; the host may rewrite it right after the ack.
        const auto type = static_cast<MonitorCommandType>(shm_.commandType);
        const double sampleRate = shm_.sampleRate;
        const std::uint32_t maxBlock = shm_.maxBlockSize;
        const std::uint32_t generation = shm_.streamGeneration;
        const std::uint32_t slotIndex = shm_.commandSlotIndex;
        const std::uint32_t targetSlotIndex = shm_.commandTargetSlotIndex;
        const std::uint32_t flag = shm_.commandFlag;
        const std::string path = readCString(shm_.commandPluginPath, sizeof(shm_.commandPluginPath));
        const std::uint64_t previousSeq = lastCommandSeq_;
        lastCommandSeq_ = seq;

        switch (type) {
            case MonitorCommandType::ConfigureStream:
                configure(sampleRate, maxBlock, generation);
                break;
            case MonitorCommandType::LoadPlugin:
                load(juce::String::fromUTF8(path.c_str()), sampleRate, maxBlock, generation, previousSeq);
                break;
            case MonitorCommandType::UnloadPlugin:
                unload(slotIndex);
                break;
            case MonitorCommandType::ShowEditor:
                showEditor(slotIndex);
                break;
            case MonitorCommandType::HideEditor:
                hideEditor(slotIndex);
                break;
            case MonitorCommandType::SetSlotBypass:
                setSlotBypass(slotIndex, flag != 0u);
                break;
            case MonitorCommandType::MoveSlot:
                moveSlot(slotIndex, targetSlotIndex);
                break;
            case MonitorCommandType::Shutdown:
                publishCurrent();
                quit();
                return;
            case MonitorCommandType::None:
            default:
                publishCurrent();
                break;
        }
    }

    void applyStreamFormat(double sampleRate, std::uint32_t maxBlock, std::uint32_t generation) noexcept
    {
        sampleRate_ = sanitizeSampleRate(sampleRate);
        maxBlock_ = sanitizeMaxBlock(maxBlock);
        generation_ = generation;
    }

    void configure(double sampleRate, std::uint32_t maxBlock, std::uint32_t generation)
    {
        applyStreamFormat(sampleRate, maxBlock, generation);
        if (!slots_.empty()) {
            juce::String error;
            std::vector<std::unique_ptr<Slot>> failed;
            parkAudio();
            reprepareExistingSlotsLocked(failed, error);
            preparedBlockSize_ = slots_.empty() ? 0 : maxBlock_;
            preparedGeneration_ = slots_.empty() ? 0u : generation_;
            unparkAudio();
            releaseDetachedSlots(failed);
            if (slots_.empty() && error.isNotEmpty()) {
                publish(MonitorStatusCode::Error, error);
                return;
            }
            publishCurrent(error);
            return;
        }
        publishCurrent();
    }

    void load(const juce::String& path, double sampleRate, std::uint32_t maxBlock, std::uint32_t generation,
              std::uint64_t previousSeq)
    {
        const juce::File file(path);
        const juce::String fallbackName = file.getFileNameWithoutExtension();

        // Status "loading" acknowledges nothing yet; the studio waits for the final status.
        // Existing slots remain parked-free and active while the new plugin is probed and prepared.
        publish(MonitorStatusCode::Loading, {}, previousSeq);

        if (slots_.size() >= kMonitorMaxSlots) {
            failAppend("Monitor chain is full (maximum 6 effects).", fallbackName, path);
            return;
        }

        if (path.isEmpty() || !file.exists() || !file.hasFileExtension("vst3")) {
            failAppend("Select an installed VST3 effect.", fallbackName, path);
            return;
        }

        const double targetRate = sanitizeSampleRate(sampleRate);
        const int targetBlock = sanitizeMaxBlock(maxBlock);

        juce::VST3PluginFormat format;
        juce::OwnedArray<juce::PluginDescription> types;
        format.findAllTypesForFile(types, file.getFullPathName());

        const juce::PluginDescription* chosen = nullptr;
        for (const auto* type : types) {
            if (type != nullptr && !type->isInstrument) {
                chosen = type;
                break;
            }
        }
        if (chosen == nullptr) {
            failAppend(types.isEmpty() ? "This file does not contain a VST3 effect."
                                       : "This VST3 is an instrument, not an audio effect.",
                       fallbackName,
                       path);
            return;
        }

        juce::String error;
        auto instance = format.createInstanceFromDescription(*chosen, targetRate, targetBlock, error);
        if (instance == nullptr) {
            failAppend(error.isNotEmpty() ? error : juce::String("The effect could not be opened."),
                       fallbackName,
                       path);
            return;
        }

        auto slot = std::make_unique<Slot>();
        slot->name = instance->getName().isNotEmpty() ? instance->getName() : chosen->name;
        slot->path = path;
        slot->plugin = std::move(instance);

        if (!configureSlotBuses(*slot->plugin) || !prepareSlot(*slot, targetRate, targetBlock)) {
            slot->plugin->releaseResources();
            failAppend("The effect does not accept a mono or stereo guitar input.", slot->name, path);
            return;
        }

        const bool wasEmpty = slots_.empty();
        const bool formatChanged = !wasEmpty && (std::abs(targetRate - sampleRate_) > 0.5 || targetBlock != maxBlock_);
        juce::String warning;
        std::vector<std::unique_ptr<Slot>> failedExisting;

        parkAudio();
        if (wasEmpty || formatChanged) {
            sampleRate_ = targetRate;
            maxBlock_ = targetBlock;
        }
        if (formatChanged)
            reprepareExistingSlotsLocked(failedExisting, warning);
        generation_ = generation;
        preparedBlockSize_ = maxBlock_;
        preparedGeneration_ = generation_;
        slots_.push_back(std::move(slot));
        unparkAudio();

        releaseDetachedSlots(failedExisting);
        failedName_.clear();
        failedPath_.clear();
        publishCurrent(warning);
    }

    static bool configureSlotBuses(juce::AudioPluginInstance& plugin)
    {
        if (plugin.getBusCount(false) == 0)
            return false;

        auto layout = plugin.getBusesLayout();
        const auto tryLayout = [&](const juce::AudioChannelSet& in, const juce::AudioChannelSet& out) {
            auto candidate = layout;
            if (candidate.inputBuses.size() > 0)
                candidate.inputBuses.getReference(0) = in;
            if (candidate.outputBuses.size() > 0)
                candidate.outputBuses.getReference(0) = out;
            // Leave sidechain / aux buses disabled.
            for (int i = 1; i < candidate.inputBuses.size(); ++i)
                candidate.inputBuses.getReference(i) = juce::AudioChannelSet::disabled();
            for (int i = 1; i < candidate.outputBuses.size(); ++i)
                candidate.outputBuses.getReference(i) = juce::AudioChannelSet::disabled();
            return plugin.checkBusesLayoutSupported(candidate) && plugin.setBusesLayout(candidate);
        };

        const auto mono = juce::AudioChannelSet::mono();
        const auto stereo = juce::AudioChannelSet::stereo();
        // Prefer stereo-in/stereo-out so serial effects preserve stereo imaging across the chain
        // and never need bus reconfiguration when moved to another slot position.
        if (!(tryLayout(stereo, stereo) || tryLayout(mono, stereo) || tryLayout(mono, mono) || tryLayout(stereo, mono))) {
            // Keep whatever the plugin defaults to if it still has a usable main output.
            if (plugin.getMainBusNumOutputChannels() < 1)
                return false;
        }
        return plugin.getMainBusNumOutputChannels() >= 1;
    }

    /// Message thread, either on a not-yet-inserted slot or with audio parked.
    static bool prepareSlot(Slot& slot, double sampleRate, int maxBlock)
    {
        auto& plugin = *slot.plugin;
        plugin.releaseResources();
        plugin.setNonRealtime(false);
        plugin.setRateAndBufferSizeDetails(sampleRate, maxBlock);
        plugin.prepareToPlay(sampleRate, maxBlock);
        plugin.reset();

        slot.mainInputChannels = std::max(0, plugin.getMainBusNumInputChannels());
        slot.mainOutputChannels = std::max(0, plugin.getMainBusNumOutputChannels());
        if (slot.mainOutputChannels < 1)
            return false;

        slot.totalChannels = std::max({ plugin.getTotalNumInputChannels(), plugin.getTotalNumOutputChannels(), 2 });
        slot.buffer.setSize(slot.totalChannels, maxBlock, false, true, false);
        slot.midi.ensureSize(2048);
        slot.latencySamples = std::max(0, plugin.getLatencySamples());
        return true;
    }

    /// Message thread, with audio parked. Moves any slots that fail re-preparation into `failed`.
    void reprepareExistingSlotsLocked(std::vector<std::unique_ptr<Slot>>& failed, juce::String& errorOut)
    {
        std::vector<std::unique_ptr<Slot>> kept;
        kept.reserve(slots_.size());
        for (auto& slot : slots_) {
            if (slot == nullptr || slot->plugin == nullptr)
                continue;
            if (prepareSlot(*slot, sampleRate_, maxBlock_)) {
                kept.push_back(std::move(slot));
            } else {
                if (errorOut.isEmpty()) {
                    errorOut = slot->name + " could not be prepared for " + juce::String(sampleRate_, 0)
                             + " Hz / " + juce::String(maxBlock_) + " samples.";
                }
                failed.push_back(std::move(slot));
            }
        }
        slots_ = std::move(kept);
    }

    static void closeSlotEditor(Slot& slot)
    {
        slot.window.reset(); // the window only references the editor; delete it first
        slot.editor.reset(); // ~AudioProcessorEditor notifies the plugin
    }

    static void releaseDetachedSlots(std::vector<std::unique_ptr<Slot>>& detached)
    {
        for (auto& slot : detached) {
            if (slot == nullptr)
                continue;
            slot->alive.reset();
            closeSlotEditor(*slot);
            if (slot->plugin != nullptr)
                slot->plugin->releaseResources();
        }
        detached.clear();
    }

    void unload(std::uint32_t slotIndex)
    {
        if (slotIndex == kMonitorAllSlots) {
            std::vector<std::unique_ptr<Slot>> removed;
            parkAudio();
            removed.swap(slots_);
            preparedBlockSize_ = 0;
            preparedGeneration_ = 0;
            releaseDetachedSlots(removed);
            failedName_.clear();
            failedPath_.clear();
            publish(MonitorStatusCode::Empty);
            return;
        }

        if (slotIndex < slots_.size()) {
            parkAudio();
            auto removed = std::move(slots_[slotIndex]);
            slots_.erase(slots_.begin() + static_cast<std::ptrdiff_t>(slotIndex));
            if (slots_.empty()) {
                preparedBlockSize_ = 0;
                preparedGeneration_ = 0;
            }
            unparkAudio();

            if (removed != nullptr) {
                removed->alive.reset();
                closeSlotEditor(*removed);
                if (removed->plugin != nullptr)
                    removed->plugin->releaseResources();
                removed.reset();
            }
            failedName_.clear();
            failedPath_.clear();
        }
        publishCurrent();
    }

    void setSlotBypass(std::uint32_t slotIndex, bool bypassed)
    {
        if (slotIndex < slots_.size() && slots_[slotIndex] != nullptr) {
            parkAudio();
            slots_[slotIndex]->bypassed = bypassed;
            unparkAudio();
        }
        publishCurrent();
    }

    void moveSlot(std::uint32_t fromIndex, std::uint32_t toIndex)
    {
        if (fromIndex < slots_.size() && toIndex < slots_.size() && fromIndex != toIndex) {
            parkAudio();
            const auto itFrom = slots_.begin() + static_cast<std::ptrdiff_t>(fromIndex);
            const auto itTo = slots_.begin() + static_cast<std::ptrdiff_t>(toIndex);
            if (fromIndex < toIndex)
                std::rotate(itFrom, itFrom + 1, itTo + 1);
            else
                std::rotate(itTo, itFrom, itFrom + 1);
            unparkAudio();
        }
        publishCurrent();
    }

    void failAppend(const juce::String& message, const juce::String& failedName, const juce::String& failedPath)
    {
        if (slots_.empty()) {
            parkAudio();
            preparedBlockSize_ = 0;
            preparedGeneration_ = 0;
            failedName_ = failedName;
            failedPath_ = failedPath;
            publish(MonitorStatusCode::Error, message);
        } else {
            publishCurrent(message);
        }
    }

    void showEditor(std::uint32_t slotIndex)
    {
        if (slotIndex >= slots_.size() || slots_[slotIndex] == nullptr || slots_[slotIndex]->plugin == nullptr) {
            publishCurrent();
            return;
        }
        auto& slot = *slots_[slotIndex];
        if (slot.window == nullptr) {
            if (!slot.plugin->hasEditor()) {
                publishCurrent();
                return;
            }
            slot.editor.reset(slot.plugin->createEditorAndMakeActive());
            if (slot.editor == nullptr) {
                publishCurrent();
                return;
            }
            std::weak_ptr<int> workerAlive = lifetime_;
            std::weak_ptr<int> slotAlive = slot.alive;
            Slot* slotPtr = &slot;
            slot.window = std::make_unique<EditorWindow>(slot.name, slot.editor.get(), [this, workerAlive, slotAlive, slotPtr] {
                // Never delete the window from inside its own button callback.
                if (!slotAlive.expired() && slotPtr->window != nullptr)
                    slotPtr->window->setVisible(false);
                juce::MessageManager::callAsync([this, workerAlive, slotAlive, slotPtr] {
                    if (workerAlive.expired() || slotAlive.expired())
                        return;
                    closeSlotEditor(*slotPtr);
                    publishCurrent();
                });
            });
        }
#if JUCE_MAC
        juce::Process::setDockIconVisible(true); // unbundled helper: allow its windows to activate
#endif
        juce::Process::makeForegroundProcess();
        slot.window->setVisible(true);
        slot.window->toFront(true);
        publishCurrent();
    }

    void hideEditor(std::uint32_t slotIndex)
    {
        if (slotIndex == kMonitorAllSlots) {
            for (auto& slot : slots_) {
                if (slot != nullptr)
                    closeSlotEditor(*slot);
            }
        } else if (slotIndex < slots_.size() && slots_[slotIndex] != nullptr) {
            closeSlotEditor(*slots_[slotIndex]);
        }
        publishCurrent();
    }

    void publishCurrent(const juce::String& error = {})
    {
        publish(!slots_.empty() && preparedBlockSize_ > 0 ? MonitorStatusCode::Active : MonitorStatusCode::Empty, error);
    }

    void publish(MonitorStatusCode code, const juce::String& error = {}, std::uint64_t ack = ~0ull)
    {
        MonitorStatusSnapshot snap;
        snap.ackCommandSeq = (ack == ~0ull) ? lastCommandSeq_ : ack;
        snap.status = code;
        snap.errorMessage = error.toStdString();

        int aggregateActiveLatency = 0;
        bool anyEditorVisible = false;
        snap.slots.reserve(slots_.size());
        for (const auto& slotPtr : slots_) {
            if (slotPtr == nullptr)
                continue;
            const auto& slot = *slotPtr;
            const int slotLatency = slot.plugin != nullptr ? std::max(0, slot.plugin->getLatencySamples()) : 0;
            const bool visible = slot.window != nullptr && slot.window->isVisible();
            if (!slot.bypassed)
                aggregateActiveLatency += slotLatency;
            anyEditorVisible |= visible;

            MonitorSlotSnapshot item;
            item.name = slot.name.toStdString();
            item.path = slot.path.toStdString();
            item.bypassed = slot.bypassed;
            item.latencySamples = slotLatency;
            item.editorVisible = visible;
            snap.slots.push_back(std::move(item));
        }

        const bool hasActiveChain = !slots_.empty() && preparedBlockSize_ > 0;
        snap.latencySamples = hasActiveChain ? aggregateActiveLatency : 0;
        snap.editorVisible = hasActiveChain && anyEditorVisible;
        snap.activeStreamGeneration = hasActiveChain ? preparedGeneration_ : 0u;
        if (!slots_.empty()) {
            snap.pluginName = slots_.front()->name.toStdString();
            snap.pluginPath = slots_.front()->path.toStdString();
        } else {
            snap.pluginName = failedName_.toStdString();
            snap.pluginPath = failedPath_.toStdString();
        }
        publishWorkerStatus(shm_, snap);
    }

    void quit()
    {
        stopTimer();
        juce::MessageManager::getInstance()->stopDispatchLoop();
    }

    MonitorShmBlock& shm_;

    // Owned by the message thread; read by the audio thread only while workerReadyForAudio == 1.
    std::vector<std::unique_ptr<Slot>> slots_;
    std::array<float, kMonitorMaxBlockSamples> busL_ {};
    std::array<float, kMonitorMaxBlockSamples> busR_ {};
    int preparedBlockSize_ = 0;
    std::uint32_t preparedGeneration_ = 0;
    std::atomic<double> rtTargetSampleRate_ { 48000.0 };
    std::atomic<int> rtTargetBlockSize_ { 64 };
    std::atomic<std::uint32_t> rtFormatVersion_ { 0 };

    // Message thread only.
    double sampleRate_ = 48000.0;
    int maxBlock_ = 512;
    std::uint32_t generation_ = 0;
    std::uint64_t lastCommandSeq_ = 0;
#if defined(__APPLE__)
    std::uint64_t lastActivitySeq_ = 0;
#endif
    std::uint64_t lastHostCheckMs_ = 0;
    std::shared_ptr<int> lifetime_ = std::make_shared<int>(0);
    juce::String failedName_;
    juce::String failedPath_;

    std::unique_ptr<AudioThread> audioThread_;
};

int runSession(std::string_view sessionId)
{
    MonitorSharedChannel channel;
    std::string error;
    if (!channel.open(sessionId, &error)) {
        std::fprintf(stderr, "%.*s: %s\n", static_cast<int>(kToolName.size()), kToolName.data(), error.c_str());
        return kExitFailure;
    }

    {
        // This helper has a console main, so it bypasses JUCEApplicationBase::main.
        // On macOS the message loop sends run to NSApp, which must exist first.
#if defined(__APPLE__)
        choralim::host::initialiseMacApplication();
#endif
        const juce::ScopedJuceInitialiser_GUI juceInit;
        MonitorWorker worker(channel);
        juce::MessageManager::getInstance()->runDispatchLoop();
    }
    channel.close();
    return kExitOk;
}

#endif // CHORALIM_WORKER_HOSTS_PLUGINS

} // namespace

int main(int argc, char** argv)
{
#if CHORALIM_WORKER_HOSTS_PLUGINS
    if (argc == 3 && std::string_view { argv[1] } == "--render-tab") {
#if defined(__APPLE__)
        choralim::host::initialiseMacApplication();
#endif
        const juce::ScopedJuceInitialiser_GUI juceInit;
        return choralim::host::tab::run(argv[2]);
    }
#endif
    if (argc == 3 && std::string_view { argv[1] } == "--session") {
#if CHORALIM_WORKER_HOSTS_PLUGINS
        return runSession(std::string_view { argv[2] });
#else
        std::fprintf(stderr, "%.*s: built without JUCE; plugin hosting is unavailable.\n",
                     static_cast<int>(kToolName.size()), kToolName.data());
        return kExitFailure;
#endif
    }

    if (argc != 2) {
        printUsage(stderr);
        return kExitUsage;
    }

    const std::string_view argument { argv[1] };

    if (argument == "--version" || argument == "-v") {
        printVersion();
        return kExitOk;
    }

    if (argument == "--protocol") {
        printProtocol();
        return kExitOk;
    }

    if (argument == "--help" || argument == "-h") {
        printUsage(stdout);
        return kExitOk;
    }

    std::fprintf(stderr,
                 "%.*s: unknown argument '%.*s'\n\n",
                 static_cast<int>(kToolName.size()),
                 kToolName.data(),
                 static_cast<int>(argument.size()),
                 argument.data());
    printUsage(stderr);
    return kExitUsage;
}
