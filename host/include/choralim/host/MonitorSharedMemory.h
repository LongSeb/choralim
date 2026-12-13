// SPDX-License-Identifier: GPL-3.0-or-later
// Only control threads map and unmap memory. Audio uses the shared sequence counters.
#pragma once

#include "MonitorIpcProtocol.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <string_view>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <cerrno>
#  include <csignal>
#  include <fcntl.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <unistd.h>
#  if defined(__APPLE__)
#    include <pthread.h>
#  endif
#endif

namespace choralim::host {

[[nodiscard]] inline std::uint32_t currentProcessId() noexcept
{
#if defined(_WIN32)
    return static_cast<std::uint32_t>(::GetCurrentProcessId());
#else
    return static_cast<std::uint32_t>(::getpid());
#endif
}

[[nodiscard]] inline bool isProcessAlive(std::uint32_t pid) noexcept
{
    if (pid == 0)
        return false;
#if defined(_WIN32)
    HANDLE proc = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (proc == nullptr) {
        // ERROR_ACCESS_DENIED means the process exists with stricter ACL.
        return ::GetLastError() == ERROR_ACCESS_DENIED;
    }
    const DWORD waitRes = ::WaitForSingleObject(proc, 0);
    ::CloseHandle(proc);
    return waitRes == WAIT_TIMEOUT;
#else
    if (::kill(static_cast<pid_t>(pid), 0) == 0)
        return true;
    return errno == EPERM;
#endif
}

/// Generates a compact cross-platform session ID (<= 16 chars, safely under macOS's
/// 31-char shm_open limit even with leading '/' and suffixes).
[[nodiscard]] inline std::string makeMonitorSessionId()
{
    static std::atomic<std::uint32_t> counter { 0 };
    const std::uint32_t seq = counter.fetch_add(1u, std::memory_order_relaxed) + 1u;
    const std::uint32_t pid = currentProcessId();
    char buf[32] {};
    std::snprintf(buf, sizeof(buf), "cm_%08x_%04x", pid, seq & 0xffffu);
    return std::string(buf);
}

/// RAII helper to elevate the worker's audio processing thread to Pro Audio / RT priority.
class ScopedWorkerAudioPriority {
public:
    ScopedWorkerAudioPriority() noexcept
    {
#if defined(_WIN32)
        avrtModule_ = ::LoadLibraryW(L"avrt.dll");
        if (avrtModule_ != nullptr) {
            using SetFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
            auto setFn = reinterpret_cast<SetFn>(
                reinterpret_cast<void*>(::GetProcAddress(avrtModule_, "AvSetMmThreadCharacteristicsW")));
            if (setFn != nullptr) {
                DWORD taskIndex = 0;
                avrtHandle_ = setFn(L"Pro Audio", &taskIndex);
            }
        }
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
#elif defined(__APPLE__)
        (void) ::pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    }

    ~ScopedWorkerAudioPriority() noexcept
    {
#if defined(_WIN32)
        if (avrtModule_ != nullptr) {
            if (avrtHandle_ != nullptr) {
                using RevertFn = BOOL(WINAPI*)(HANDLE);
                auto revertFn = reinterpret_cast<RevertFn>(
                    reinterpret_cast<void*>(::GetProcAddress(avrtModule_, "AvRevertMmThreadCharacteristics")));
                if (revertFn != nullptr)
                    revertFn(avrtHandle_);
            }
            ::FreeLibrary(avrtModule_);
        }
#endif
    }

    ScopedWorkerAudioPriority(const ScopedWorkerAudioPriority&) = delete;
    ScopedWorkerAudioPriority& operator=(const ScopedWorkerAudioPriority&) = delete;

private:
#if defined(_WIN32)
    HMODULE avrtModule_ = nullptr;
    HANDLE avrtHandle_ = nullptr;
#endif
};

class MonitorSharedChannel {
public:
    MonitorSharedChannel() = default;
    ~MonitorSharedChannel() { close(); }
    MonitorSharedChannel(const MonitorSharedChannel&) = delete;
    MonitorSharedChannel& operator=(const MonitorSharedChannel&) = delete;

    bool create(std::string_view id, std::string* error = nullptr) { return attach(id, true, error); }
    bool open(std::string_view id, std::string* error = nullptr) { return attach(id, false, error); }
    [[nodiscard]] MonitorShmBlock* block() noexcept { return shm_; }
    [[nodiscard]] const MonitorShmBlock* block() const noexcept { return shm_; }
    [[nodiscard]] const std::string& sessionId() const noexcept { return id_; }

    void close() noexcept
    {
#if defined(_WIN32)
        if (shm_) ::UnmapViewOfFile(shm_);
        if (mapping_) ::CloseHandle(mapping_);
        mapping_ = nullptr;
#else
        if (shm_) ::munmap(shm_, sizeof(MonitorShmBlock));
        if (owner_) ::shm_unlink(name_.c_str());
        owner_ = false;
#endif
        shm_ = nullptr;
        id_.clear();
    }

private:
    bool attach(std::string_view id, bool createNew, std::string* error)
    {
        close();
        const auto fail = [&](const char* reason) {
            close();
            if (error) *error = reason;
            return false;
        };
        if (id.empty() || id.size() > 24 ||
            id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-") != id.npos)
            return fail("Invalid monitor session name.");
        id_ = id;
        constexpr auto bytes = sizeof(MonitorShmBlock);
#if defined(_WIN32)
        const auto name = L"Local\\ChoralimMon_" + std::wstring(id.begin(), id.end());
        if (createNew) {
            mapping_ = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                            static_cast<DWORD>(bytes), name.c_str());
            if (mapping_ && ::GetLastError() == ERROR_ALREADY_EXISTS)
                return fail("Monitor session is already in use.");
        } else {
            mapping_ = ::OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
        }
        if (!mapping_) return fail("Cannot open monitor shared memory.");
        void* view = ::MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, bytes);
        if (!view) return fail("Cannot map monitor shared memory.");
#else
        name_ = "/chor_" + id_;
        const int fd = ::shm_open(name_.c_str(), O_RDWR | (createNew ? O_CREAT | O_EXCL : 0), 0600);
        if (fd < 0) return fail("Cannot open monitor shared memory.");
        owner_ = createNew;
        struct stat info {};
        // Darwin reports a page-rounded allocation for POSIX shared memory.
        // Map only our block and check its exact protocol size below.
        const bool valid = createNew ? ::ftruncate(fd, static_cast<off_t>(bytes)) == 0
            : ::fstat(fd, &info) == 0 && info.st_size >= static_cast<off_t>(bytes);
        void* view = valid ? ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
        ::close(fd);
        if (view == MAP_FAILED) return fail("Cannot map monitor shared memory.");
#endif
        if (createNew) {
            shm_ = new (view) MonitorShmBlock();
            shm_->hostPid = currentProcessId();
            shm_->hostHeartbeatMs.store(steadyClockMillis(), std::memory_order_release);
        } else {
            shm_ = static_cast<MonitorShmBlock*>(view);
            if (shm_->magic != kMonitorShmMagic || shm_->version != kMonitorShmVersion ||
                shm_->structSize != bytes) return fail("Incompatible monitor host version.");
            shm_->workerPid = currentProcessId();
            shm_->workerHeartbeatMs.store(steadyClockMillis(), std::memory_order_release);
        }
        return true;
    }

    MonitorShmBlock* shm_ = nullptr;
    std::string id_;
#if defined(_WIN32)
    HANDLE mapping_ = nullptr;
#else
    std::string name_;
    bool owner_ = false;
#endif
};

} // namespace choralim::host
