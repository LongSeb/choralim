// SPDX-License-Identifier: Apache-2.0
//
// Wait-free single-producer / single-consumer ring buffer.
//
//  * Storage is allocated exactly once, in the constructor (heap, so large audio
//    rings never land on the stack). No allocation happens afterwards.
//  * 64-bit monotonic cursors: all CapacityPow2 slots are usable and the
//    cursors never wrap in practice (2^64 samples ~ 12 million years @ 48 kHz).
//  * Producer publishes with release, consumer observes with acquire (and vice
//    versa for slot reuse). Cursors live on separate cache lines.
//
// Threading contract: exactly one producer thread calls tryPush()/pushBatch(),
// exactly one consumer thread calls tryPop()/popBatch(). availableToRead() and
// availableToWrite() may be called from any thread (snapshot semantics).
// reset() must only be called while both sides are quiescent.
#pragma once

#include "choralim/core/rt_safety.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <type_traits>

namespace choralim::core {

#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4324) // structure was padded due to alignment specifier (intended)
#endif

template <typename T, std::size_t CapacityPow2>
class SpscRingBuffer {
    static_assert(std::is_trivially_copyable_v<T>, "SpscRingBuffer requires a trivially copyable T");
    static_assert(CapacityPow2 >= 2 && (CapacityPow2 & (CapacityPow2 - 1)) == 0,
                  "SpscRingBuffer capacity must be a power of two >= 2");
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
                  "SpscRingBuffer requires lock-free 64-bit atomics");

public:
    SpscRingBuffer() : buffer_(std::make_unique<T[]>(CapacityPow2)) {}

    SpscRingBuffer(const SpscRingBuffer&) = delete;
    SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;
    SpscRingBuffer(SpscRingBuffer&&) = delete;
    SpscRingBuffer& operator=(SpscRingBuffer&&) = delete;

    static constexpr std::size_t capacity() noexcept { return CapacityPow2; }

    std::size_t availableToRead() const noexcept CHORALIM_NONBLOCKING
    {
        const std::uint64_t r = readIdx_.load(std::memory_order_acquire);
        const std::uint64_t w = writeIdx_.load(std::memory_order_acquire);
        const std::uint64_t used = w - r;
        return static_cast<std::size_t>(std::min<std::uint64_t>(used, CapacityPow2));
    }

    std::size_t availableToWrite() const noexcept CHORALIM_NONBLOCKING
    {
        return CapacityPow2 - availableToRead();
    }

    // ---- Producer side ------------------------------------------------------

    bool tryPush(const T& item) noexcept CHORALIM_NONBLOCKING
    {
        const std::uint64_t w = writeIdx_.load(std::memory_order_relaxed);
        const std::uint64_t r = readIdx_.load(std::memory_order_acquire);
        if (w - r >= CapacityPow2)
            return false;

        buffer_[static_cast<std::size_t>(w & kMask)] = item;
        writeIdx_.store(w + 1, std::memory_order_release);
        return true;
    }

    /// Pushes as many leading elements of `src` as fit. Returns the count pushed.
    std::size_t pushBatch(std::span<const T> src) noexcept CHORALIM_NONBLOCKING
    {
        const std::uint64_t w = writeIdx_.load(std::memory_order_relaxed);
        const std::uint64_t r = readIdx_.load(std::memory_order_acquire);
        const std::size_t freeSlots = CapacityPow2 - static_cast<std::size_t>(w - r);
        const std::size_t count = std::min(src.size(), freeSlots);
        if (count == 0)
            return 0;

        const std::size_t start = static_cast<std::size_t>(w & kMask);
        const std::size_t first = std::min(count, CapacityPow2 - start);
        T* const storage = buffer_.get();

        std::memcpy(storage + start, src.data(), first * sizeof(T));
        if (count > first)
            std::memcpy(storage, src.data() + first, (count - first) * sizeof(T));

        writeIdx_.store(w + count, std::memory_order_release);
        return count;
    }

    // ---- Consumer side ------------------------------------------------------

    bool tryPop(T& out) noexcept CHORALIM_NONBLOCKING
    {
        const std::uint64_t r = readIdx_.load(std::memory_order_relaxed);
        const std::uint64_t w = writeIdx_.load(std::memory_order_acquire);
        if (r == w)
            return false;

        out = buffer_[static_cast<std::size_t>(r & kMask)];
        readIdx_.store(r + 1, std::memory_order_release);
        return true;
    }

    /// Pops up to dst.size() elements into `dst`. Returns the count popped.
    std::size_t popBatch(std::span<T> dst) noexcept CHORALIM_NONBLOCKING
    {
        const std::uint64_t r = readIdx_.load(std::memory_order_relaxed);
        const std::uint64_t w = writeIdx_.load(std::memory_order_acquire);
        const std::size_t count = std::min(dst.size(), static_cast<std::size_t>(w - r));
        if (count == 0)
            return 0;

        const std::size_t start = static_cast<std::size_t>(r & kMask);
        const std::size_t first = std::min(count, CapacityPow2 - start);
        const T* const storage = buffer_.get();

        std::memcpy(dst.data(), storage + start, first * sizeof(T));
        if (count > first)
            std::memcpy(dst.data() + first, storage, (count - first) * sizeof(T));

        readIdx_.store(r + count, std::memory_order_release);
        return count;
    }

    /// Discards all content. Only call while producer and consumer are idle.
    void reset() noexcept
    {
        writeIdx_.store(0, std::memory_order_release);
        readIdx_.store(0, std::memory_order_release);
    }

private:
    static constexpr std::uint64_t kMask = static_cast<std::uint64_t>(CapacityPow2 - 1);

    std::unique_ptr<T[]> buffer_;
    alignas(kCacheLineSize) std::atomic<std::uint64_t> writeIdx_{0};
    // The class is over-aligned to kCacheLineSize, so sizeof() rounds up and
    // whatever follows this object never shares the consumer's cache line.
    alignas(kCacheLineSize) std::atomic<std::uint64_t> readIdx_{0};
};

#if defined(_MSC_VER)
#  pragma warning(pop)
#endif

} // namespace choralim::core
