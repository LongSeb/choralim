// SPDX-License-Identifier: Apache-2.0
//
// Real-time safety primitives shared by every audio-thread code path.
//
//  * CHORALIM_NONBLOCKING  - Clang function-effect annotation. Place it after
//                            `noexcept` on declarations AND definitions of
//                            functions that must never block or allocate:
//                              void process() noexcept CHORALIM_NONBLOCKING;
//  * ScopedNoDenormals     - RAII flush-to-zero / denormals-are-zero guard.
//  * RT allocation guard   - thread-local "inside a real-time section" marker
//                            plus a global violation counter that a test-only
//                            allocation hook can feed.
#pragma once

#include <cstddef>
#include <cstdint>

#if defined(__has_cpp_attribute)
#  if __has_cpp_attribute(clang::nonblocking)
#    define CHORALIM_NONBLOCKING [[clang::nonblocking]]
#  endif
#endif
#if !defined(CHORALIM_NONBLOCKING)
#  define CHORALIM_NONBLOCKING
#endif

namespace choralim::core {

/// Destructive-interference granularity used to pad producer/consumer state.
/// 128 bytes covers both Apple Silicon (arm64) 128-byte coherency granules and
/// x86-64 adjacent-cache-line prefetchers.
inline constexpr std::size_t kCacheLineSize = 128;

/// RAII guard that enables flush-to-zero (and denormals-are-zero where the
/// architecture supports it) for the lifetime of the object and restores the
/// previous floating-point control state on destruction.
///
///  * x86 / x86_64 : MXCSR FTZ (bit 15) + DAZ (bit 6)
///  * ARM64        : FPCR FZ (bit 24)
///  * other        : no-op
///
/// Instantiate at the top of every audio callback, on the audio thread.
class ScopedNoDenormals {
public:
    ScopedNoDenormals() noexcept CHORALIM_NONBLOCKING;
    ~ScopedNoDenormals() noexcept CHORALIM_NONBLOCKING;

    ScopedNoDenormals(const ScopedNoDenormals&) = delete;
    ScopedNoDenormals& operator=(const ScopedNoDenormals&) = delete;
    ScopedNoDenormals(ScopedNoDenormals&&) = delete;
    ScopedNoDenormals& operator=(ScopedNoDenormals&&) = delete;

private:
    std::uint64_t previousState_ = 0;
};

// -----------------------------------------------------------------------------
// Real-time allocation guard
//
// The "real-time section" marker is thread-local and nestable. Allocation hooks
// (e.g. a replaced global operator new in a Catch2 test binary) call
// notifyAllocationOnCurrentThread(); allocations made while the calling thread
// is inside a real-time section increment a process-wide counter and invoke the
// installed violation handler, if any.
//
// Note: call enterRealTimeSection() once on a thread before relying on it from
// inside an allocation hook, so lazy TLS initialisation never recurses.
// -----------------------------------------------------------------------------

using RTAllocViolationHandler = void (*)() noexcept;

void enterRealTimeSection() noexcept;
void exitRealTimeSection() noexcept;
bool isInRealTimeSection() noexcept;

void setRTAllocViolationHandler(RTAllocViolationHandler handler) noexcept;

/// Records an allocation made by the calling thread. Only counts (and invokes
/// the violation handler) while the calling thread is in a real-time section.
void notifyAllocationOnCurrentThread() noexcept;

std::uint64_t getRealTimeAllocationCount() noexcept;
void resetRealTimeAllocationCount() noexcept;

/// RAII wrapper around enterRealTimeSection() / exitRealTimeSection().
class RTAllocGuard {
public:
    RTAllocGuard() noexcept { enterRealTimeSection(); }
    ~RTAllocGuard() noexcept { exitRealTimeSection(); }

    RTAllocGuard(const RTAllocGuard&) = delete;
    RTAllocGuard& operator=(const RTAllocGuard&) = delete;
    RTAllocGuard(RTAllocGuard&&) = delete;
    RTAllocGuard& operator=(RTAllocGuard&&) = delete;
};

} // namespace choralim::core
