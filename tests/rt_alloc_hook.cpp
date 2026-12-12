// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// Global replacement of the C++ allocation functions for the Choralim test
// executables. Every allocation is reported to
// choralim::core::notifyAllocationOnCurrentThread() *before* memory is obtained,
// so an RTAllocGuard scope on the audio thread can count (and fail on) any heap
// allocation made by processBlock() or by code it calls.
//
// Rules for this file:
//   * The hook itself must never allocate (no iostreams, no std::string, no
//     logging): it only touches a constant-initialised thread_local bool.
//   * Re-entrancy guarded: if a user-installed violation handler allocates, the
//     nested allocation is served without notifying again (no infinite
//     recursion).
//   * Portable across MSVC (Windows x64/ARM64) and Clang (macOS arm64/x86_64):
//     aligned allocations use _aligned_malloc/_aligned_free on Windows (where
//     std::free cannot release aligned blocks) and posix_memalign elsewhere.
//   * All replaceable forms are defined: plain, array, nothrow, sized delete
//     and the C++17 std::align_val_t overloads, so no allocation slips through
//     the implementation's default definitions.

#include <choralim/core/rt_safety.hpp>

#include <cstddef>
#include <cstdlib>
#include <new>

#if defined(_WIN32)
    #include <malloc.h> // _aligned_malloc / _aligned_free
#else
    #include <stdlib.h> // posix_memalign (POSIX, guaranteed under -std=c++20)
#endif

namespace
{

// Constant-initialised (no dynamic TLS initialiser), so touching it can never
// allocate, not even on the first access from a new thread.
thread_local bool tlInsideAllocHook = false;

struct AllocHookReentrancyScope
{
    AllocHookReentrancyScope() noexcept { tlInsideAllocHook = true; }
    ~AllocHookReentrancyScope() { tlInsideAllocHook = false; }
    AllocHookReentrancyScope(const AllocHookReentrancyScope&) = delete;
    AllocHookReentrancyScope& operator=(const AllocHookReentrancyScope&) = delete;
};

void reportAllocation()
{
    if (tlInsideAllocHook)
        return;

    // RAII so the flag is cleared even if a violation handler throws.
    const AllocHookReentrancyScope scope;
    choralim::core::notifyAllocationOnCurrentThread();
}

void* allocateUnaligned(std::size_t size)
{
    reportAllocation();

    if (size == 0)
        size = 1;

    for (;;)
    {
        if (void* const p = std::malloc(size))
            return p;

        // Standard [new.delete.single]: call the installed new_handler, or throw.
        std::new_handler handler = std::get_new_handler();
        if (handler == nullptr)
            throw std::bad_alloc{};
        handler();
    }
}

void* tryAllocateAligned(std::size_t size, std::size_t alignment) noexcept
{
    if (size == 0)
        size = 1;

#if defined(_WIN32)
    return _aligned_malloc(size, alignment);
#else
    // posix_memalign requires a power of two that is a multiple of sizeof(void*).
    if (alignment < sizeof(void*))
        alignment = sizeof(void*);

    void* p = nullptr;
    if (posix_memalign(&p, alignment, size) != 0)
        return nullptr;
    return p;
#endif
}

void* allocateAligned(std::size_t size, std::align_val_t alignment)
{
    reportAllocation();

    const auto align = static_cast<std::size_t>(alignment);
    for (;;)
    {
        if (void* const p = tryAllocateAligned(size, align))
            return p;

        std::new_handler handler = std::get_new_handler();
        if (handler == nullptr)
            throw std::bad_alloc{};
        handler();
    }
}

void releaseUnaligned(void* p) noexcept
{
    std::free(p);
}

void releaseAligned(void* p) noexcept
{
#if defined(_WIN32)
    _aligned_free(p);
#else
    std::free(p);
#endif
}

} // namespace

// -----------------------------------------------------------------------------
// operator new / new[]
// -----------------------------------------------------------------------------
void* operator new(std::size_t size)
{
    return allocateUnaligned(size);
}

void* operator new[](std::size_t size)
{
    return allocateUnaligned(size);
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    try
    {
        return allocateUnaligned(size);
    }
    catch (...)
    {
        return nullptr;
    }
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    try
    {
        return allocateUnaligned(size);
    }
    catch (...)
    {
        return nullptr;
    }
}

// -----------------------------------------------------------------------------
// C++17 over-aligned operator new / new[]
// -----------------------------------------------------------------------------
void* operator new(std::size_t size, std::align_val_t alignment)
{
    return allocateAligned(size, alignment);
}

void* operator new[](std::size_t size, std::align_val_t alignment)
{
    return allocateAligned(size, alignment);
}

void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    try
    {
        return allocateAligned(size, alignment);
    }
    catch (...)
    {
        return nullptr;
    }
}

void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    try
    {
        return allocateAligned(size, alignment);
    }
    catch (...)
    {
        return nullptr;
    }
}

// -----------------------------------------------------------------------------
// operator delete / delete[] (deallocation is not an RT violation we count:
// the matching allocation was already reported).
// -----------------------------------------------------------------------------
void operator delete(void* p) noexcept
{
    releaseUnaligned(p);
}

void operator delete[](void* p) noexcept
{
    releaseUnaligned(p);
}

void operator delete(void* p, std::size_t) noexcept
{
    releaseUnaligned(p);
}

void operator delete[](void* p, std::size_t) noexcept
{
    releaseUnaligned(p);
}

void operator delete(void* p, const std::nothrow_t&) noexcept
{
    releaseUnaligned(p);
}

void operator delete[](void* p, const std::nothrow_t&) noexcept
{
    releaseUnaligned(p);
}

void operator delete(void* p, std::align_val_t) noexcept
{
    releaseAligned(p);
}

void operator delete[](void* p, std::align_val_t) noexcept
{
    releaseAligned(p);
}

void operator delete(void* p, std::size_t, std::align_val_t) noexcept
{
    releaseAligned(p);
}

void operator delete[](void* p, std::size_t, std::align_val_t) noexcept
{
    releaseAligned(p);
}

void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept
{
    releaseAligned(p);
}

void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept
{
    releaseAligned(p);
}
