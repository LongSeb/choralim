// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
//
// choralim::core::SpscRingBuffer — boundary, wrap-around, batch, overflow and
// concurrent producer/consumer tests. This ring carries the Tap A Dry DI stream
// from the audio thread to the analysis thread, so lossless, in-order delivery
// is a hard product requirement.

#include <choralim/core/spsc_ring_buffer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <random>
#include <span>
#include <thread>
#include <vector>

using choralim::core::SpscRingBuffer;

namespace
{

template <typename Ring, typename T>
bool popOne(Ring& ring, T& out)
{
    return ring.tryPop(out);
}

template <typename Ring>
std::size_t capacityOf(const Ring& ring)
{
    return static_cast<std::size_t>(ring.capacity());
}

template <typename Ring>
std::size_t readable(const Ring& ring)
{
    return static_cast<std::size_t>(ring.availableToRead());
}

template <typename Ring>
std::size_t writable(const Ring& ring)
{
    return static_cast<std::size_t>(ring.availableToWrite());
}

// Rings can be large (cache-line padded cursors + inline storage); keep them
// off the test thread's stack.
template <typename T, std::size_t N>
std::unique_ptr<SpscRingBuffer<T, N>> makeRing()
{
    return std::make_unique<SpscRingBuffer<T, N>>();
}

} // namespace

TEST_CASE("SpscRingBuffer starts empty with a power-of-two backed capacity", "[spsc][boundary]")
{
    auto ring = makeRing<int, 16>();

    // 64-bit monotonic cursors: every one of the CapacityPow2 slots is usable.
    const std::size_t cap = capacityOf(*ring);
    STATIC_CHECK(SpscRingBuffer<int, 16>::capacity() == 16);
    CHECK(cap == 16);

    CHECK(readable(*ring) == 0);
    CHECK(writable(*ring) == cap);

    int out = -1;
    CHECK_FALSE(popOne(*ring, out));
    CHECK(out == -1); // a failed pop must not write to the destination

    std::array<int, 4> dst{ -7, -7, -7, -7 };
    CHECK(static_cast<std::size_t>(ring->popBatch(std::span<int>(dst))) == 0);
    CHECK(std::all_of(dst.begin(), dst.end(), [](int v) { return v == -7; }));
}

TEST_CASE("SpscRingBuffer fills exactly to capacity, refuses overflow, drains in order", "[spsc][boundary]")
{
    auto ring = makeRing<int, 32>();
    const std::size_t cap = capacityOf(*ring);

    for (std::size_t i = 0; i < cap; ++i)
    {
        INFO("push index " << i);
        REQUIRE(ring->tryPush(static_cast<int>(i)));
        CHECK(readable(*ring) == i + 1);
        CHECK(writable(*ring) == cap - i - 1);
    }

    // Full: every further push is refused and nothing already queued changes.
    for (int attempt = 0; attempt < 8; ++attempt)
        CHECK_FALSE(ring->tryPush(-999));

    CHECK(readable(*ring) == cap);
    CHECK(writable(*ring) == 0);

    for (std::size_t i = 0; i < cap; ++i)
    {
        int out = -1;
        REQUIRE(popOne(*ring, out));
        CHECK(out == static_cast<int>(i));
    }

    int out = -1;
    CHECK_FALSE(popOne(*ring, out));
    CHECK(readable(*ring) == 0);
    CHECK(writable(*ring) == cap);
}

TEST_CASE("SpscRingBuffer overflow refusal never corrupts queued data", "[spsc][overflow]")
{
    auto ring = makeRing<std::uint32_t, 64>();
    const std::size_t cap = capacityOf(*ring);

    // Advance cursors so the full region straddles the physical wrap point.
    for (std::uint32_t i = 0; i < 40; ++i)
        REQUIRE(ring->tryPush(i));
    for (std::uint32_t i = 0; i < 40; ++i)
    {
        std::uint32_t v = 0;
        REQUIRE(popOne(*ring, v));
    }

    for (std::size_t i = 0; i < cap; ++i)
        REQUIRE(ring->tryPush(static_cast<std::uint32_t>(1000 + i)));

    constexpr std::uint32_t kSentinel = 0xDEADBEEFu;
    for (int i = 0; i < 100; ++i)
        CHECK_FALSE(ring->tryPush(kSentinel));

    // A batch push into a full ring must write nothing.
    const std::array<std::uint32_t, 8> sentinels{ kSentinel, kSentinel, kSentinel, kSentinel,
                                                  kSentinel, kSentinel, kSentinel, kSentinel };
    CHECK(static_cast<std::size_t>(ring->pushBatch(std::span<const std::uint32_t>(sentinels))) == 0);

    for (std::size_t i = 0; i < cap; ++i)
    {
        std::uint32_t v = 0;
        REQUIRE(popOne(*ring, v));
        INFO("slot " << i);
        CHECK(v == static_cast<std::uint32_t>(1000 + i));
    }
    std::uint32_t v = 0;
    CHECK_FALSE(popOne(*ring, v));
}

TEST_CASE("SpscRingBuffer partial-space pushBatch only writes what fits, preserving order", "[spsc][overflow][batch]")
{
    auto ring = makeRing<int, 16>();
    const std::size_t cap = capacityOf(*ring);

    const std::size_t prefill = cap - 5;
    for (std::size_t i = 0; i < prefill; ++i)
        REQUIRE(ring->tryPush(static_cast<int>(i)));

    const std::size_t freeBefore = writable(*ring);
    REQUIRE(freeBefore == 5);

    std::vector<int> batch(12);
    for (std::size_t i = 0; i < batch.size(); ++i)
        batch[i] = 500 + static_cast<int>(i);

    const auto written = static_cast<std::size_t>(ring->pushBatch(std::span<const int>(batch)));

    // pushBatch writes the leading elements that fit, never past the free space.
    CHECK(written == freeBefore);
    CHECK(readable(*ring) == prefill + written);

    std::vector<int> drained(cap + 4, -1);
    const auto popped = static_cast<std::size_t>(ring->popBatch(std::span<int>(drained)));
    REQUIRE(popped == prefill + written);

    for (std::size_t i = 0; i < prefill; ++i)
        CHECK(drained[i] == static_cast<int>(i));
    for (std::size_t i = 0; i < written; ++i)
        CHECK(drained[prefill + i] == batch[i]);
}

TEST_CASE("SpscRingBuffer wraps around correctly across many cycles", "[spsc][wrap]")
{
    auto ring = makeRing<std::uint64_t, 8>();
    const std::size_t cap = capacityOf(*ring);

    std::deque<std::uint64_t> model;
    std::mt19937 rng(0xC40A11Fu); // deterministic
    std::uniform_int_distribution<int> opCount(0, static_cast<int>(cap));

    std::uint64_t nextValue = 0;
    std::uint64_t totalPushed = 0;
    std::uint64_t totalPopped = 0;

    // Thousands of cursor revolutions around an 8-slot ring.
    for (int cycle = 0; cycle < 5000; ++cycle)
    {
        const int pushes = opCount(rng);
        for (int p = 0; p < pushes; ++p)
        {
            const bool accepted = ring->tryPush(nextValue);
            const bool shouldAccept = model.size() < cap;
            REQUIRE(accepted == shouldAccept);
            if (accepted)
            {
                model.push_back(nextValue);
                ++totalPushed;
            }
            ++nextValue;
        }

        const int pops = opCount(rng);
        for (int p = 0; p < pops; ++p)
        {
            std::uint64_t out = 0;
            const bool got = popOne(*ring, out);
            REQUIRE(got == !model.empty());
            if (got)
            {
                REQUIRE(out == model.front());
                model.pop_front();
                ++totalPopped;
            }
        }

        REQUIRE(readable(*ring) == model.size());
        REQUIRE(writable(*ring) == cap - model.size());
    }

    // The test must actually have exercised many full revolutions.
    CHECK(totalPopped > cap * 1000);
    CHECK(totalPushed - totalPopped == model.size());
}

TEST_CASE("SpscRingBuffer batch push/pop straddles the wrap boundary", "[spsc][batch][wrap]")
{
    auto ring = makeRing<float, 16>();
    const std::size_t cap = capacityOf(*ring);

    // Move both cursors to physical index 10 so a 12-element batch must wrap.
    for (int i = 0; i < 10; ++i)
        REQUIRE(ring->tryPush(0.0f));
    std::array<float, 10> scratch{};
    REQUIRE(static_cast<std::size_t>(ring->popBatch(std::span<float>(scratch))) == 10);
    REQUIRE(readable(*ring) == 0);

    for (int round = 0; round < 50; ++round)
    {
        INFO("round " << round);
        const std::size_t n = std::min<std::size_t>(12, cap);

        std::vector<float> src(n);
        for (std::size_t i = 0; i < n; ++i)
            src[i] = static_cast<float>(round * 100) + static_cast<float>(i) * 0.25f;

        REQUIRE(static_cast<std::size_t>(ring->pushBatch(std::span<const float>(src))) == n);
        REQUIRE(readable(*ring) == n);

        // Pop in two uneven chunks so the read side also crosses the boundary.
        std::vector<float> dstA(5, -1.0f);
        std::vector<float> dstB(n, -1.0f); // larger than what remains
        const auto gotA = static_cast<std::size_t>(ring->popBatch(std::span<float>(dstA)));
        const auto gotB = static_cast<std::size_t>(ring->popBatch(std::span<float>(dstB)));

        REQUIRE(gotA == 5);
        REQUIRE(gotB == n - 5); // popBatch returns only what was available

        for (std::size_t i = 0; i < 5; ++i)
            CHECK(dstA[i] == src[i]);
        for (std::size_t i = 0; i < n - 5; ++i)
            CHECK(dstB[i] == src[5 + i]);
        for (std::size_t i = n - 5; i < dstB.size(); ++i)
            CHECK(dstB[i] == -1.0f); // untouched beyond the popped count

        REQUIRE(readable(*ring) == 0);
    }
}

TEST_CASE("SpscRingBuffer reset() returns to the empty state", "[spsc][boundary]")
{
    auto ring = makeRing<int, 8>();
    const std::size_t cap = capacityOf(*ring);

    for (int i = 0; i < 5; ++i)
        REQUIRE(ring->tryPush(i));

    ring->reset();

    CHECK(readable(*ring) == 0);
    CHECK(writable(*ring) == cap);
    int out = -1;
    CHECK_FALSE(popOne(*ring, out));

    // Fully usable after reset.
    for (std::size_t i = 0; i < cap; ++i)
        REQUIRE(ring->tryPush(static_cast<int>(i + 10)));
    CHECK_FALSE(ring->tryPush(-1));
    for (std::size_t i = 0; i < cap; ++i)
    {
        REQUIRE(popOne(*ring, out));
        CHECK(out == static_cast<int>(i + 10));
    }
}

namespace
{

struct StressResult
{
    std::uint32_t received = 0;
    std::uint32_t firstMismatchIndex = 0;
    std::uint32_t firstMismatchValue = 0;
    std::uint64_t mismatches = 0;
    bool timedOut = false;
};

// Consumer runs on the calling thread; Catch2 assertions are evaluated only
// after the producer has been joined (Catch2 assertions are not thread-safe).
template <typename Ring, typename Producer>
StressResult runStress(Ring& ring, std::uint32_t total, Producer&& producerBody)
{
    using namespace std::chrono;

    std::atomic<bool> abort{ false };
    std::thread producer([&] { producerBody(ring, total, abort); });

    StressResult result;
    std::array<std::uint32_t, 37> chunk{}; // odd size: exercises every wrap offset
    const auto deadline = steady_clock::now() + seconds(60);
    bool usePopBatch = false;

    while (result.received < total)
    {
        std::size_t got = 0;
        if (usePopBatch)
        {
            got = static_cast<std::size_t>(ring.popBatch(std::span<std::uint32_t>(chunk)));
        }
        else if (popOne(ring, chunk[0]))
        {
            got = 1;
        }
        usePopBatch = !usePopBatch;

        for (std::size_t i = 0; i < got; ++i)
        {
            if (chunk[i] != result.received)
            {
                if (result.mismatches == 0)
                {
                    result.firstMismatchIndex = result.received;
                    result.firstMismatchValue = chunk[i];
                }
                ++result.mismatches;
            }
            ++result.received;
        }

        if (got == 0)
        {
            if (steady_clock::now() > deadline)
            {
                result.timedOut = true;
                abort.store(true, std::memory_order_relaxed);
                break;
            }
            std::this_thread::yield();
        }
    }

    producer.join();
    return result;
}

} // namespace

TEST_CASE("SpscRingBuffer concurrent producer/consumer delivers 500,000 values losslessly in order",
          "[spsc][concurrency][stress]")
{
    constexpr std::uint32_t kTotal = 500'000;
    auto ring = makeRing<std::uint32_t, 1024>();

    SECTION("producer uses tryPush")
    {
        const StressResult r = runStress(*ring, kTotal,
            [](auto& rb, std::uint32_t total, std::atomic<bool>& abort)
            {
                for (std::uint32_t v = 0; v < total;)
                {
                    if (rb.tryPush(v))
                        ++v;
                    else if (abort.load(std::memory_order_relaxed))
                        return;
                    else
                        std::this_thread::yield();
                }
            });

        INFO("first mismatch at index " << r.firstMismatchIndex << " (got " << r.firstMismatchValue << ")");
        CHECK_FALSE(r.timedOut);
        CHECK(r.mismatches == 0);
        CHECK(r.received == kTotal);
    }

    SECTION("producer uses pushBatch with odd-sized blocks")
    {
        const StressResult r = runStress(*ring, kTotal,
            [](auto& rb, std::uint32_t total, std::atomic<bool>& abort)
            {
                std::array<std::uint32_t, 53> block{};
                std::uint32_t next = 0;
                while (next < total)
                {
                    const std::uint32_t n = std::min<std::uint32_t>(
                        static_cast<std::uint32_t>(block.size()), total - next);
                    for (std::uint32_t i = 0; i < n; ++i)
                        block[i] = next + i;

                    const auto written = static_cast<std::uint32_t>(
                        rb.pushBatch(std::span<const std::uint32_t>(block.data(), n)));
                    next += written; // supports both partial and all-or-nothing batches

                    if (written == 0)
                    {
                        if (abort.load(std::memory_order_relaxed))
                            return;
                        std::this_thread::yield();
                    }
                }
            });

        INFO("first mismatch at index " << r.firstMismatchIndex << " (got " << r.firstMismatchValue << ")");
        CHECK_FALSE(r.timedOut);
        CHECK(r.mismatches == 0);
        CHECK(r.received == kTotal);
    }

    CHECK(readable(*ring) == 0);
}
