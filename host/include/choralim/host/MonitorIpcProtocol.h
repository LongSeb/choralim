// SPDX-License-Identifier: GPL-3.0-or-later
//
// MonitorIpcProtocol — lock-free shared-memory layout and control/status protocol shared
// between Choralim Studio (MonitorHostClient) and the crash-isolated Tap B worker process
// (choralim-plugin-host).
//
// Pure C++20 header with zero JUCE dependency so it compiles in both full JUCE builds and
// core-only CI builds.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace choralim::host {

inline constexpr std::uint64_t kMonitorShmMagic = 0x43484D4E54523031ULL; // "CHMNTR01"
inline constexpr std::uint32_t kMonitorShmVersion = 3u;
inline constexpr std::size_t kMonitorCacheLineSize = 64u;
inline constexpr std::uint32_t kMonitorMaxBlockSamples = 8192u;
inline constexpr std::size_t kMonitorMaxSlots = 6u;
inline constexpr std::uint32_t kMonitorAllSlots = 0xFFFFFFFFu;
inline constexpr std::size_t kMonitorMaxPathBytes = 4096u;
inline constexpr std::size_t kMonitorMaxNameBytes = 256u;
inline constexpr std::size_t kMonitorMaxErrorBytes = 1024u;
/// Full-scale clamp for third-party plugin wet output.
inline constexpr float kMonitorOutputSafetyCeiling = 1.0f;

static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "atomic<uint64_t> must be lock-free for cross-process SHM");
static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "atomic<uint32_t> must be lock-free for cross-process SHM");
static_assert(std::atomic<std::int32_t>::is_always_lock_free, "atomic<int32_t> must be lock-free for cross-process SHM");

enum class MonitorCommandType : std::uint32_t {
    None = 0,
    LoadPlugin = 1,
    UnloadPlugin = 2,
    ConfigureStream = 3,
    ShowEditor = 4,
    HideEditor = 5,
    Shutdown = 6,
    SetSlotBypass = 7,
    MoveSlot = 8
};

enum class MonitorStatusCode : std::uint32_t {
    Empty = 0,
    Loading = 1,
    Active = 2,
    Error = 3
};

[[nodiscard]] inline constexpr const char* monitorStatusToString(MonitorStatusCode code) noexcept
{
    switch (code) {
        case MonitorStatusCode::Empty:   return "empty";
        case MonitorStatusCode::Loading: return "loading";
        case MonitorStatusCode::Active:  return "active";
        case MonitorStatusCode::Error:   return "error";
    }
    return "error";
}

[[nodiscard]] inline std::uint64_t steadyClockMillis() noexcept
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

inline void copyCString(char* dst, std::size_t dstSize, std::string_view src) noexcept
{
    if (dst == nullptr || dstSize == 0)
        return;
    const std::size_t toCopy = std::min(src.size(), dstSize - 1u);
    if (toCopy > 0)
        std::memcpy(dst, src.data(), toCopy);
    dst[toCopy] = '\0';
}

[[nodiscard]] inline std::string readCString(const char* src, std::size_t maxBytes)
{
    if (src == nullptr || maxBytes == 0)
        return {};
    const void* nul = std::memchr(src, '\0', maxBytes);
    const std::size_t len = (nul != nullptr)
        ? static_cast<std::size_t>(static_cast<const char*>(nul) - src)
        : maxBytes;
    return std::string(src, len);
}

/// Replaces NaN/Inf with 0 without clipping, preserving headroom between serial chain effects.
[[nodiscard]] inline float sanitizeMonitorInternalSample(float sample) noexcept
{
    return std::isfinite(sample) ? sample : 0.0f;
}

/// Replaces NaN/Inf with 0 and bounds extreme runaway outputs from third-party plugins.
[[nodiscard]] inline float sanitizeMonitorSample(float sample) noexcept
{
    if (!std::isfinite(sample))
        return 0.0f;
    return std::clamp(sample, -kMonitorOutputSafetyCeiling, kMonitorOutputSafetyCeiling);
}

struct MonitorSlotStatusRaw {
    std::int32_t latencySamples = 0;
    std::uint32_t bypassed = 0;
    std::uint32_t editorVisible = 0;
    std::uint32_t reserved = 0;
    char name[kMonitorMaxNameBytes] {};
    char path[kMonitorMaxPathBytes] {};
};

#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4324) // structure padded due to alignment specifier (intended)
#endif

struct MonitorAudioBlock {
    std::uint32_t requestNumSamples = 0;
    std::uint32_t requestGeneration = 0;
    std::uint32_t responseNumSamples = 0;
    std::uint32_t responseGeneration = 0;
    // ---- Pre-allocated audio buffers (64-byte aligned) --------------------------------------
    alignas(kMonitorCacheLineSize) float inputMono[kMonitorMaxBlockSamples] {};
    alignas(kMonitorCacheLineSize) float outputLeft[kMonitorMaxBlockSamples] {};
    alignas(kMonitorCacheLineSize) float outputRight[kMonitorMaxBlockSamples] {};
};

struct MonitorShmBlock {
    // ---- Immutable session header -----------------------------------------------------------
    std::uint64_t magic = kMonitorShmMagic;
    std::uint32_t version = kMonitorShmVersion;
    std::uint32_t structSize = static_cast<std::uint32_t>(sizeof(MonitorShmBlock));
    std::uint32_t hostPid = 0;
    std::atomic<std::uint32_t> workerPid { 0 };

    // ---- RT audio request line (Host RT -> Worker RT) ---------------------------------------
    alignas(kMonitorCacheLineSize) std::atomic<std::uint64_t> requestSeq { 0 };

    // ---- RT audio response line (Worker RT -> Host RT) --------------------------------------
    alignas(kMonitorCacheLineSize) std::atomic<std::uint64_t> responseSeq { 0 };

    // ---- Live RT flags & liveness heartbeats ------------------------------------------------
    alignas(kMonitorCacheLineSize) std::atomic<std::uint32_t> workerReadyForAudio { 0 };
    std::atomic<std::uint32_t> workerAudioBusy { 0 };
    std::atomic<std::uint32_t> bypassed { 0 };
    std::atomic<std::int32_t> liveLatencySamples { 0 };
    std::atomic<std::uint32_t> shutdownRequested { 0 };
    std::uint32_t flagsReserved = 0;

    alignas(kMonitorCacheLineSize) std::atomic<std::uint64_t> hostHeartbeatMs { 0 };
    std::atomic<std::uint64_t> workerHeartbeatMs { 0 };

    // ---- Control mailbox (Host message thread -> Worker message thread) ---------------------
    // Host writes payload fields first, then advances commandSeq with memory_order_release.
    // Worker reads commandSeq with memory_order_acquire before reading payload fields.
    alignas(kMonitorCacheLineSize) std::atomic<std::uint64_t> commandSeq { 0 };
    std::atomic<std::uint64_t> ackCommandSeq { 0 };
    std::uint32_t commandType = 0;
    std::uint32_t streamGeneration = 1;
    double sampleRate = 48000.0;
    std::uint32_t maxBlockSize = 512;
    std::uint32_t commandSlotIndex = 0;
    std::uint32_t commandTargetSlotIndex = 0;
    std::uint32_t commandFlag = 0;
    char commandPluginPath[kMonitorMaxPathBytes] {};

    // ---- Status mailbox (Worker message thread -> Host message thread, seqlock) -------------
    // Worker increments statusVersion to odd (release), writes fields, increments to even (release).
    alignas(kMonitorCacheLineSize) std::atomic<std::uint64_t> statusVersion { 0 };
    std::uint64_t statusAckCommandSeq = 0;
    std::uint32_t statusCode = static_cast<std::uint32_t>(MonitorStatusCode::Empty);
    std::int32_t latencySamples = 0;
    std::uint32_t editorVisible = 0;
    std::uint32_t activeStreamGeneration = 0;
    std::uint32_t slotCount = 0;
    std::uint32_t statusReserved = 0;
    MonitorSlotStatusRaw slots[kMonitorMaxSlots] {};
    char pluginName[kMonitorMaxNameBytes] {};
    char pluginPath[kMonitorMaxPathBytes] {};
    char errorMessage[kMonitorMaxErrorBytes] {};

    // The client recycles a slot only after consuming its response. Both
    // sequence counters publish fully written, consecutive blocks in order.
    MonitorAudioBlock audioBlocks[2] {};
    MonitorAudioBlock& audio(std::uint64_t sequence) noexcept { return audioBlocks[sequence % 2]; }
};

#if defined(_MSC_VER)
#  pragma warning(pop)
#endif

struct MonitorSlotSnapshot {
    std::string name;
    std::string path;
    bool bypassed = false;
    std::int32_t latencySamples = 0;
    bool editorVisible = false;
};

struct MonitorStatusSnapshot {
    std::uint64_t ackCommandSeq = 0;
    MonitorStatusCode status = MonitorStatusCode::Empty;
    std::int32_t latencySamples = 0;
    bool editorVisible = false;
    std::uint32_t activeStreamGeneration = 0;
    std::string pluginName;
    std::string pluginPath;
    std::string errorMessage;
    std::vector<MonitorSlotSnapshot> slots;
};

/// Single-writer seqlock publish from the worker message thread.
inline void publishWorkerStatus(MonitorShmBlock& shm, const MonitorStatusSnapshot& snap) noexcept
{
    const std::uint64_t v0 = shm.statusVersion.load(std::memory_order_relaxed);
    shm.statusVersion.store(v0 + 1u, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_release);

    shm.statusAckCommandSeq = snap.ackCommandSeq;
    shm.statusCode = static_cast<std::uint32_t>(snap.status);
    shm.latencySamples = std::max<std::int32_t>(0, snap.latencySamples);
    shm.editorVisible = snap.editorVisible ? 1u : 0u;
    shm.activeStreamGeneration = snap.activeStreamGeneration;

    const std::size_t count = std::min(snap.slots.size(), kMonitorMaxSlots);
    shm.slotCount = static_cast<std::uint32_t>(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto& dst = shm.slots[i];
        const auto& src = snap.slots[i];
        dst.latencySamples = std::max<std::int32_t>(0, src.latencySamples);
        dst.bypassed = src.bypassed ? 1u : 0u;
        dst.editorVisible = src.editorVisible ? 1u : 0u;
        dst.reserved = 0u;
        copyCString(dst.name, sizeof(dst.name), src.name);
        copyCString(dst.path, sizeof(dst.path), src.path);
    }
    for (std::size_t i = count; i < kMonitorMaxSlots; ++i) {
        auto& dst = shm.slots[i];
        dst.latencySamples = 0;
        dst.bypassed = 0u;
        dst.editorVisible = 0u;
        dst.reserved = 0u;
        dst.name[0] = '\0';
        dst.path[0] = '\0';
    }

    copyCString(shm.pluginName, sizeof(shm.pluginName), snap.pluginName);
    copyCString(shm.pluginPath, sizeof(shm.pluginPath), snap.pluginPath);
    copyCString(shm.errorMessage, sizeof(shm.errorMessage), snap.errorMessage);
    shm.liveLatencySamples.store(std::max<std::int32_t>(0, snap.latencySamples), std::memory_order_relaxed);
    shm.ackCommandSeq.store(snap.ackCommandSeq, std::memory_order_release);

    std::atomic_thread_fence(std::memory_order_release);
    shm.statusVersion.store(v0 + 2u, std::memory_order_release);
}

/// Bounded lock-free seqlock read from the host message thread.
/// Returns false if the writer is actively mid-update or crashed mid-write after bounded retries.
[[nodiscard]] inline bool readWorkerStatus(const MonitorShmBlock& shm, MonitorStatusSnapshot& out)
{
    constexpr int kMaxAttempts = 16;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        const std::uint64_t v1 = shm.statusVersion.load(std::memory_order_acquire);
        if ((v1 & 1u) != 0u) {
            std::this_thread::yield();
            continue;
        }

        MonitorStatusSnapshot tmp;
        tmp.ackCommandSeq = shm.statusAckCommandSeq;
        const std::uint32_t rawStatus = shm.statusCode;
        tmp.status = (rawStatus <= static_cast<std::uint32_t>(MonitorStatusCode::Error))
            ? static_cast<MonitorStatusCode>(rawStatus)
            : MonitorStatusCode::Error;
        tmp.latencySamples = std::max<std::int32_t>(0, shm.latencySamples);
        tmp.editorVisible = (shm.editorVisible != 0u);
        tmp.activeStreamGeneration = shm.activeStreamGeneration;

        const std::size_t count = std::min<std::size_t>(shm.slotCount, kMonitorMaxSlots);
        tmp.slots.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& src = shm.slots[i];
            auto& dst = tmp.slots[i];
            dst.latencySamples = std::max<std::int32_t>(0, src.latencySamples);
            dst.bypassed = (src.bypassed != 0u);
            dst.editorVisible = (src.editorVisible != 0u);
            dst.name = readCString(src.name, sizeof(src.name));
            dst.path = readCString(src.path, sizeof(src.path));
        }

        tmp.pluginName = readCString(shm.pluginName, sizeof(shm.pluginName));
        tmp.pluginPath = readCString(shm.pluginPath, sizeof(shm.pluginPath));
        tmp.errorMessage = readCString(shm.errorMessage, sizeof(shm.errorMessage));

        std::atomic_thread_fence(std::memory_order_acquire);
        const std::uint64_t v2 = shm.statusVersion.load(std::memory_order_acquire);
        if (v1 == v2) {
            out = std::move(tmp);
            return true;
        }
    }
    return false;
}

} // namespace choralim::host
