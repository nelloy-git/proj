#include "detail/MpmcRing.hpp"

#include <atomic>
#include <barrier>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <thread>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

namespace {

using Payload = std::uint32_t;

template <std::uint32_t Capacity>
using Ring = ebe::detail::MpmcRing<sizeof(Payload), alignof(Payload), Capacity>;

/// Writes `value` through the two-phase API: claim a slot, construct the payload, publish it.
template <typename RingType>
bool write(RingType& ring, Payload value) {
    typename RingType::Ticket ticket;
    if (not ring.tryAcquireWrite(ticket)) {
        return false;
    }
    std::construct_at(reinterpret_cast<Payload*>(ticket.data), value);
    ring.publishWrite(ticket);
    return true;
}

/// Reads one element through the two-phase API: claim a slot, move the payload out, release the slot.
template <typename RingType>
bool read(RingType& ring, Payload& value) {
    typename RingType::Ticket ticket;
    if (not ring.tryAcquireRead(ticket)) {
        return false;
    }
    Payload* element = std::launder(reinterpret_cast<Payload*>(ticket.data));
    value            = *element;
    std::destroy_at(element);
    ring.publishRead(ticket);
    return true;
}

TEST(MpmcRingStaticProperties, ReportsCapacityAndLockFree) {
    static_assert(Ring<8>::capacity() == 8);
    static_assert(Ring<8>::isAlwaysLockFree());
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "32-bit atomics must be lock-free");

    EXPECT_EQ(Ring<8>::capacity(), 8u);
    EXPECT_TRUE(Ring<8>::isAlwaysLockFree());
}

TEST(MpmcRingStaticProperties, TicketIsValueInitialised) {
    Ring<8>::Ticket ticket;

    EXPECT_EQ(ticket.data, nullptr);
    EXPECT_EQ(ticket.pos, 0u);
}

TEST(MpmcRingStaticProperties, IsNeitherCopyableNorMovable) {
    static_assert(not std::is_copy_constructible_v<Ring<8>>);
    static_assert(not std::is_copy_assignable_v<Ring<8>>);
    static_assert(not std::is_move_constructible_v<Ring<8>>);
    static_assert(not std::is_move_assignable_v<Ring<8>>);
}

TEST(MpmcRingBasics, StartsEmpty) {
    Ring<8>         ring;
    Ring<8>::Ticket ticket;

    EXPECT_FALSE(ring.tryAcquireRead(ticket));
    EXPECT_EQ(ring.size(), 0u);
}

TEST(MpmcRingBasics, ReportsSizeFromPositions) {
    Ring<8>         ring;
    Ring<8>::Ticket ticket;

    ASSERT_TRUE(ring.tryAcquireWrite(ticket));
    EXPECT_EQ(ring.size(), 1u) << "a claimed slot counts as enqueued";
    ring.publishWrite(ticket);

    ASSERT_TRUE(ring.tryAcquireWrite(ticket));
    EXPECT_EQ(ring.size(), 2u);
    ring.publishWrite(ticket);

    ASSERT_TRUE(ring.tryAcquireRead(ticket));
    EXPECT_EQ(ring.size(), 1u) << "a claimed read slot no longer counts";
    ring.publishRead(ticket);

    ASSERT_TRUE(ring.tryAcquireRead(ticket));
    EXPECT_EQ(ring.size(), 0u);
    ring.publishRead(ticket);
}

TEST(MpmcRingBasics, RoundTripsSingleElement) {
    Ring<8>         ring;
    Ring<8>::Ticket ticket;

    ASSERT_TRUE(ring.tryAcquireWrite(ticket));
    EXPECT_EQ(ticket.pos, 0u);
    EXPECT_NE(ticket.data, nullptr);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(ticket.data) % alignof(Payload), 0u)
        << "slot storage must be aligned for the payload";

    std::construct_at(reinterpret_cast<Payload*>(ticket.data), 42u);
    ring.publishWrite(ticket);

    ASSERT_TRUE(ring.tryAcquireRead(ticket));
    EXPECT_EQ(ticket.pos, 0u);

    Payload* element = std::launder(reinterpret_cast<Payload*>(ticket.data));
    EXPECT_EQ(*element, 42u);
    std::destroy_at(element);
    ring.publishRead(ticket);

    EXPECT_FALSE(ring.tryAcquireRead(ticket)) << "drained ring must be empty";
}

TEST(MpmcRingBasics, UnpublishedSlotIsInvisibleToConsumers) {
    Ring<8>         ring;
    Ring<8>::Ticket writeTicket;

    ASSERT_TRUE(ring.tryAcquireWrite(writeTicket));
    std::construct_at(reinterpret_cast<Payload*>(writeTicket.data), 7u);

    Ring<8>::Ticket readTicket;
    EXPECT_FALSE(ring.tryAcquireRead(readTicket)) << "a claimed but unpublished slot must not be readable";

    ring.publishWrite(writeTicket);

    ASSERT_TRUE(ring.tryAcquireRead(readTicket));
    Payload* element = std::launder(reinterpret_cast<Payload*>(readTicket.data));
    EXPECT_EQ(*element, 7u);
    std::destroy_at(element);
    ring.publishRead(readTicket);
}

TEST(MpmcRingBasics, FillsToCapacityThenReportsFull) {
    Ring<4> ring;

    for (Payload i = 0; i < 4; ++i) {
        EXPECT_TRUE(write(ring, i)) << "slot " << i << " must be writable";
    }
    EXPECT_FALSE(write(ring, 4)) << "ring must report full at capacity";
}

TEST(MpmcRingBasics, PreservesFifoOrder) {
    Ring<8> ring;

    for (Payload i = 0; i < 8; ++i) {
        ASSERT_TRUE(write(ring, i));
    }

    for (Payload i = 0; i < 8; ++i) {
        Payload value = 0;
        ASSERT_TRUE(read(ring, value));
        EXPECT_EQ(value, i) << "elements must be read in FIFO order";
    }
}

TEST(MpmcRingBasics, ReusesSlotAfterPublishRead) {
    Ring<2> ring;

    ASSERT_TRUE(write(ring, 1));
    ASSERT_TRUE(write(ring, 2));
    EXPECT_FALSE(write(ring, 3));

    Payload value = 0;
    ASSERT_TRUE(read(ring, value));
    EXPECT_EQ(value, 1u);

    EXPECT_TRUE(write(ring, 3)) << "a released slot must become writable again";

    ASSERT_TRUE(read(ring, value));
    EXPECT_EQ(value, 2u);
    ASSERT_TRUE(read(ring, value));
    EXPECT_EQ(value, 3u);
    EXPECT_FALSE(read(ring, value));
}

TEST(MpmcRingBasics, SurvivesManyWraparounds) {
    Ring<8> ring;

    Payload value = 0;
    for (Payload lap = 0; lap < 1000; ++lap) {
        for (Payload i = 0; i < 8; ++i) {
            ASSERT_TRUE(write(ring, lap * 8 + i)) << "lap " << lap << ", slot " << i;
        }
        EXPECT_FALSE(write(ring, 0)) << "ring must be full before draining lap " << lap;

        for (Payload i = 0; i < 8; ++i) {
            ASSERT_TRUE(read(ring, value)) << "lap " << lap << ", slot " << i;
            EXPECT_EQ(value, lap * 8 + i) << "wraparound must preserve FIFO order";
        }
    }
}

TEST(MpmcRingLayout, AlignsToConfiguredCacheLineSize) {
    using RingType = Ring<4>;

    static_assert(alignof(RingType) >= ebe::detail::kCacheLineSize,
                  "ring must be aligned to the configured cache line size");
    EXPECT_EQ(alignof(RingType) % ebe::detail::kCacheLineSize, 0u);
}

TEST(MpmcRingLayout, AlignsSlotStorageForThePayload) {
    using AlignedRing = ebe::detail::MpmcRing<8, 64, 4>;

    AlignedRing         ring;
    AlignedRing::Ticket ticket;

    ASSERT_TRUE(ring.tryAcquireWrite(ticket));
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(ticket.data) % 64, 0u)
        << "slot storage must honour the requested element alignment";
}

TEST(MpmcRingDrain, DestroysEveryPublishedSlot) {
    Ring<8> ring;

    ASSERT_TRUE(write(ring, 1));
    ASSERT_TRUE(write(ring, 2));
    ASSERT_TRUE(write(ring, 3));

    int destroyed = 0;
    ring.drain([&destroyed](std::byte*) noexcept { ++destroyed; });

    EXPECT_EQ(destroyed, 3);
}

TEST(MpmcRingDrain, EmptiesTheRing) {
    Ring<8> ring;

    ASSERT_TRUE(write(ring, 1));
    ASSERT_TRUE(write(ring, 2));

    ring.drain([](std::byte*) noexcept {});

    Ring<8>::Ticket ticket;
    EXPECT_FALSE(ring.tryAcquireRead(ticket)) << "drained ring must be empty";
}

TEST(MpmcRingDrain, IgnoresEmptyRing) {
    Ring<8> ring;

    int destroyed = 0;
    ring.drain([&destroyed](std::byte*) noexcept { ++destroyed; });

    EXPECT_EQ(destroyed, 0);
}

TEST(MpmcRingDrain, LeavesRingUsable) {
    Ring<4> ring;

    ASSERT_TRUE(write(ring, 1));
    ASSERT_TRUE(write(ring, 2));
    ring.drain([](std::byte*) noexcept {});

    ASSERT_TRUE(write(ring, 3)) << "a drained ring must hand out slots again";

    Payload value = 0;
    ASSERT_TRUE(read(ring, value));
    EXPECT_EQ(value, 3u);
    EXPECT_FALSE(read(ring, value));
}

TEST(MpmcRingConcurrency, DeliversEveryElementExactlyOnce) {
    constexpr std::uint32_t capacity    = 64;
    constexpr int           producers   = 4;
    constexpr int           consumers   = 4;
    constexpr int           perProducer = 25'000;
    constexpr int           total       = producers * perProducer;

    Ring<capacity>                 ring;
    std::vector<std::atomic<bool>> seen(total);
    for (auto& flag : seen) {
        flag.store(false, std::memory_order_relaxed);
    }

    std::atomic<int>       received{0};
    std::atomic<bool>      duplicated{false};
    std::atomic<bool>      outOfRange{false};
    std::atomic<long long> sum{0};
    std::barrier           start{producers + consumers};

    std::vector<std::thread> threads;
    threads.reserve(producers + consumers);

    for (int p = 0; p < producers; ++p) {
        threads.emplace_back([&, p] {
            start.arrive_and_wait();
            for (int i = 0; i < perProducer; ++i) {
                const auto value = static_cast<Payload>(p * perProducer + i);
                while (not write(ring, value)) {
                    std::this_thread::yield();
                }
            }
        });
    }

    for (int c = 0; c < consumers; ++c) {
        threads.emplace_back([&] {
            start.arrive_and_wait();
            Payload value = 0;
            while (received.load(std::memory_order_acquire) < total) {
                if (not read(ring, value)) {
                    std::this_thread::yield();
                    continue;
                }
                if (value >= static_cast<Payload>(total)) {
                    outOfRange.store(true, std::memory_order_relaxed);
                    return;
                }
                if (seen[value].exchange(true, std::memory_order_relaxed)) {
                    duplicated.store(true, std::memory_order_relaxed);
                }
                sum.fetch_add(value, std::memory_order_relaxed);
                received.fetch_add(1, std::memory_order_acq_rel);
            }
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    const long long expectedSum = static_cast<long long>(total) * (total - 1) / 2;
    EXPECT_FALSE(duplicated.load()) << "no element may be delivered twice";
    EXPECT_FALSE(outOfRange.load()) << "no corrupted value may be delivered";
    EXPECT_EQ(received.load(), total) << "every written element must be read";
    EXPECT_EQ(sum.load(), expectedSum) << "sum of read elements must match the written values";
}

}  // namespace
