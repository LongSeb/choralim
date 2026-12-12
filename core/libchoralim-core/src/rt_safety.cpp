// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/rt_safety.hpp"

#include <atomic>

#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE__) || \
    (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
#  define CHORALIM_FP_X86_SSE 1
#  include <xmmintrin.h>
#elif defined(_M_ARM64) || defined(__aarch64__)
#  define CHORALIM_FP_ARM64 1
#  if defined(_MSC_VER) && !defined(__clang__)
#    include <intrin.h>
#  endif
#endif

namespace choralim::core {

namespace {

#if defined(CHORALIM_FP_X86_SSE)
constexpr unsigned int kMxcsrDenormalsAreZero = 1u << 6;
constexpr unsigned int kMxcsrFlushToZero = 1u << 15;
#elif defined(CHORALIM_FP_ARM64)
constexpr std::uint64_t kFpcrFlushToZero = std::uint64_t{1} << 24;

#  if defined(_MSC_VER) && !defined(__clang__)
// ARM64_SYSREG(3, 3, 4, 4, 0) == FPCR. Spelled out to avoid depending on
// <winnt.h> for the ARM64_FPCR helper macro.
constexpr int kMsvcFpcrRegister = (1 << 14) | (3 << 11) | (4 << 7) | (4 << 3) | 0;

inline std::uint64_t readFpcr() noexcept
{
    return static_cast<std::uint64_t>(_ReadStatusReg(kMsvcFpcrRegister));
}

inline void writeFpcr(std::uint64_t value) noexcept
{
    _WriteStatusReg(kMsvcFpcrRegister, static_cast<__int64>(value));
}
#  else
inline std::uint64_t readFpcr() noexcept CHORALIM_NONBLOCKING
{
    std::uint64_t value = 0;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(value));
    return value;
}

inline void writeFpcr(std::uint64_t value) noexcept CHORALIM_NONBLOCKING
{
    __asm__ __volatile__("msr fpcr, %0" : : "r"(value));
}
#  endif
#endif

// Plain int, constant-initialised: no dynamic TLS initialisation is required.
thread_local int tlsRealTimeSectionDepth = 0;

constinit std::atomic<std::uint64_t> gRealTimeAllocationCount{0};
constinit std::atomic<RTAllocViolationHandler> gViolationHandler{nullptr};

} // namespace

// -----------------------------------------------------------------------------
// ScopedNoDenormals
// -----------------------------------------------------------------------------

ScopedNoDenormals::ScopedNoDenormals() noexcept CHORALIM_NONBLOCKING
{
#if defined(CHORALIM_FP_X86_SSE)
    const unsigned int csr = _mm_getcsr();
    previousState_ = csr;
    _mm_setcsr(csr | kMxcsrFlushToZero | kMxcsrDenormalsAreZero);
#elif defined(CHORALIM_FP_ARM64)
    const std::uint64_t fpcr = readFpcr();
    previousState_ = fpcr;
    writeFpcr(fpcr | kFpcrFlushToZero);
#endif
}

ScopedNoDenormals::~ScopedNoDenormals() noexcept CHORALIM_NONBLOCKING
{
#if defined(CHORALIM_FP_X86_SSE)
    _mm_setcsr(static_cast<unsigned int>(previousState_));
#elif defined(CHORALIM_FP_ARM64)
    writeFpcr(previousState_);
#endif
}

// -----------------------------------------------------------------------------
// Real-time allocation guard
// -----------------------------------------------------------------------------

void enterRealTimeSection() noexcept
{
    ++tlsRealTimeSectionDepth;
}

void exitRealTimeSection() noexcept
{
    if (tlsRealTimeSectionDepth > 0)
        --tlsRealTimeSectionDepth;
}

bool isInRealTimeSection() noexcept
{
    return tlsRealTimeSectionDepth > 0;
}

void setRTAllocViolationHandler(RTAllocViolationHandler handler) noexcept
{
    gViolationHandler.store(handler, std::memory_order_release);
}

void notifyAllocationOnCurrentThread() noexcept
{
    if (!isInRealTimeSection())
        return;

    gRealTimeAllocationCount.fetch_add(1, std::memory_order_relaxed);

    if (const RTAllocViolationHandler handler = gViolationHandler.load(std::memory_order_acquire))
        handler();
}

std::uint64_t getRealTimeAllocationCount() noexcept
{
    return gRealTimeAllocationCount.load(std::memory_order_relaxed);
}

void resetRealTimeAllocationCount() noexcept
{
    gRealTimeAllocationCount.store(0, std::memory_order_relaxed);
}

} // namespace choralim::core
