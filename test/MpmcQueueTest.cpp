
#include "detail/MpmcQueue.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <barrier>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

/// Counts live instances so that the tests can verify that the queue really destroys what it owns.
struct Counted {
    static inline std::atomic<int> alive{0};

    Counted() noexcept {
        alive.fetch_add(1, std::memory_order_relaxed);
    }

    explicit Counted(int initialValue) noexcept : value{initialValue} {
        alive.fetch_add(1, std::memory_order_relaxed);
    }

    Counted(const Counted&) = delete;

    Counted(Counted&& other) noexcept : value{other.value} {
        alive.fetch_add(1, std::memory_order_relaxed);
    }

    Counted& operator=(Counted&& other) noexcept {
        value = other.value;
        return *this;
    }

    ~Counted() {
        alive.fetch_sub(1, std::memory_order_relaxed);
    }

    int value{0};
};

/// Records the address of the object the queue constructs in its slot, so that the tests can verify alignment.
struct alignas(64) AlignedPayload {
    static inline std::uintptr_t lastSlotAddress{0};

    AlignedPayload() noexcept = default;

    explicit AlignedPayload(std::uint64_t initialValue) noexcept : value{initialValue} { }

    AlignedPayload(AlignedPayload&& other) noexcept : value{other.value} {
        lastSlotAddress = reinterpret_cast<std::uintptr_t>(this);
    }

    AlignedPayload& operator=(AlignedPayload&& other) noexcept {
        value = other.value;
        return *this;
    }

    std::uint64_t value{0};
};

/// Mimics ebe::Event: only constructible from a value, and a const member makes it non-assignable.
struct ImmutablePayload {
    explicit ImmutablePayload(int initialValue) noexcept : value{initialValue} { }

    ImmutablePayload(ImmutablePayload&&) noexcept   = default;
    ImmutablePayload& operator=(ImmutablePayload&&) = delete;

    const int value;
};

static_assert(not std::is_default_constructible_v<ImmutablePayload>, "the test type must not be default constructible");
static_assert(std::is_nothrow_move_constructible_v<ImmutablePayload>, "the test type must be nothrow movable");
static_assert(not std::is_move_assignable_v<ImmutablePayload>, "the test type must not be move assignable");

TEST(MpmcQueueStaticProperties, ReportsCapacityAndLockFree) {
    using Queue = ebe::detail::MpmcQueue<int, 4>;

    static_assert(Queue::capacity() == 4);
    static_assert(Queue::isAlwaysLockFree());
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "32-bit atomics must be lock-free");

    EXPECT_EQ(Queue::capacity(), 4u);
    EXPECT_TRUE(Queue::isAlwaysLockFree());
}

TEST(MpmcQueueStaticProperties, IsNeitherCopyableNorMovable) {
    using Queue = ebe::detail::MpmcQueue<int, 4>;

    static_assert(not std::is_copy_constructible_v<Queue>);
    static_assert(not std::is_copy_assignable_v<Queue>);
    static_assert(not std::is_move_constructible_v<Queue>);
    static_assert(not std::is_move_assignable_v<Queue>);
}

/// Detection idiom: a constraint failure inside `decltype` is a substitution failure, not a hard error.
template <typename Queue, typename U, typename = void>
struct CanPush : std::false_type { };

template <typename Queue, typename U>
struct CanPush<Queue, U, std::void_t<decltype(std::declval<Queue&>().tryPush(std::declval<U>()))>> : std::true_type { };

template <typename Queue, typename U>
inline constexpr bool CAN_PUSH = CanPush<Queue, U>::value;

TEST(MpmcQueueStaticProperties, TryPushAcceptsOnlyThePayloadType) {
    using Queue = ebe::detail::MpmcQueue<int, 4>;

    static_assert(CAN_PUSH<Queue, int>, "an int rvalue must be pushable");
    static_assert(CAN_PUSH<Queue, int&>, "an int lvalue must be pushable");
    static_assert(not CAN_PUSH<Queue, double>, "a double must not be silently converted");
    static_assert(not CAN_PUSH<Queue, const char*>, "an unrelated type must be rejected");
}

TEST(MpmcQueueBasics, StartsEmpty) {
    ebe::detail::MpmcQueue<int, 4> queue;

    int value = 0;
    EXPECT_FALSE(queue.tryPop(value));
    EXPECT_EQ(queue.size(), 0u);
}

TEST(MpmcQueueBasics, ReportsSize) {
    ebe::detail::MpmcQueue<int, 4> queue;

    EXPECT_TRUE(queue.tryPush(1));
    EXPECT_EQ(queue.size(), 1u);

    EXPECT_TRUE(queue.tryPush(2));
    EXPECT_EQ(queue.size(), 2u);

    int value = 0;
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(queue.size(), 1u);

    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(queue.size(), 0u);
}

TEST(MpmcQueueBasics, RoundTripsSingleElement) {
    ebe::detail::MpmcQueue<int, 4> queue;

    EXPECT_TRUE(queue.tryPush(42));

    int value = 0;
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, 42);
    EXPECT_FALSE(queue.tryPop(value)) << "drained queue must be empty";
}

TEST(MpmcQueueBasics, AcceptsLvaluePayload) {
    ebe::detail::MpmcQueue<int, 4> queue;

    int source = 7;
    EXPECT_TRUE(queue.tryPush(source));

    int value = 0;
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, 7);
}

TEST(MpmcQueueBasics, FillsToCapacityThenRejectsPush) {
    ebe::detail::MpmcQueue<int, 4> queue;

    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(queue.tryPush(i)) << "slot " << i << " must be writable";
    }
    EXPECT_FALSE(queue.tryPush(4)) << "queue must report full at capacity";
}

TEST(MpmcQueueBasics, PreservesFifoOrder) {
    ebe::detail::MpmcQueue<int, 8> queue;

    for (int i = 0; i < 8; ++i) {
        ASSERT_TRUE(queue.tryPush(i));
    }

    for (int i = 0; i < 8; ++i) {
        int value = 0;
        ASSERT_TRUE(queue.tryPop(value));
        EXPECT_EQ(value, i) << "elements must be popped in FIFO order";
    }
}

TEST(MpmcQueueBasics, ReusesSlotAfterPop) {
    ebe::detail::MpmcQueue<int, 2> queue;

    ASSERT_TRUE(queue.tryPush(1));
    ASSERT_TRUE(queue.tryPush(2));
    EXPECT_FALSE(queue.tryPush(3));

    int value = 0;
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, 1);

    EXPECT_TRUE(queue.tryPush(3)) << "a released slot must become writable again";

    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, 2);
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, 3);
    EXPECT_FALSE(queue.tryPop(value));
}

TEST(MpmcQueueBasics, SupportsSmallestCapacity) {
    ebe::detail::MpmcQueue<int, 2> queue;

    ASSERT_TRUE(queue.tryPush(1));
    ASSERT_TRUE(queue.tryPush(2));
    EXPECT_FALSE(queue.tryPush(3));

    int value = 0;
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, 1);
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, 2);
}

TEST(MpmcQueueBasics, SurvivesManyWraparounds) {
    ebe::detail::MpmcQueue<int, 8> queue;

    int value = 0;
    for (int lap = 0; lap < 1000; ++lap) {
        for (int i = 0; i < 8; ++i) {
            ASSERT_TRUE(queue.tryPush(lap * 8 + i)) << "lap " << lap << ", slot " << i;
        }
        EXPECT_FALSE(queue.tryPush(-1)) << "queue must be full before draining lap " << lap;

        for (int i = 0; i < 8; ++i) {
            ASSERT_TRUE(queue.tryPop(value)) << "lap " << lap << ", slot " << i;
            EXPECT_EQ(value, lap * 8 + i) << "wraparound must preserve FIFO order";
        }
    }
}

TEST(MpmcQueueLayout, AlignsToConfiguredCacheLineSize) {
    using Queue = ebe::detail::MpmcQueue<int, 4>;

    static_assert(alignof(Queue) >= ebe::detail::kCacheLineSize,
                  "queue must be aligned to the configured cache line size");
    EXPECT_EQ(alignof(Queue) % ebe::detail::kCacheLineSize, 0u);
}

TEST(MpmcQueueTypes, TransfersNonTrivialPayload) {
    ebe::detail::MpmcQueue<std::string, 2> queue;

    ASSERT_TRUE(queue.tryPush(std::string{"hello"}));
    ASSERT_TRUE(queue.tryPush(std::string{"world"}));

    std::string value;
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, "hello");
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, "world");
}

TEST(MpmcQueueTypes, TransfersMoveOnlyPayload) {
    ebe::detail::MpmcQueue<std::unique_ptr<int>, 2> queue;

    ASSERT_TRUE(queue.tryPush(std::make_unique<int>(5)));

    std::unique_ptr<int> value;
    ASSERT_TRUE(queue.tryPop(value));
    ASSERT_NE(value, nullptr);
    EXPECT_EQ(*value, 5);
}

TEST(MpmcQueueTypes, AlignsSlotStorageForOverAlignedPayload) {
    AlignedPayload::lastSlotAddress = 0;

    ebe::detail::MpmcQueue<AlignedPayload, 4> queue;
    ASSERT_TRUE(queue.tryPush(AlignedPayload{7}));

    EXPECT_EQ(AlignedPayload::lastSlotAddress % 64, 0u) << "slot storage must honour alignof(T)";

    AlignedPayload value;
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value.value, 7u);
}

TEST(MpmcQueueLifetime, DestroysPoppedElement) {
    Counted::alive.store(0, std::memory_order_relaxed);

    ebe::detail::MpmcQueue<Counted, 4> queue;
    ASSERT_TRUE(queue.tryPush(Counted{1}));
    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 1);

    Counted value;
    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 2);

    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value.value, 1);
    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 1) << "the popped element must be destroyed";
}

TEST(MpmcQueueLifetime, DestructorDestroysEnqueuedElements) {
    Counted::alive.store(0, std::memory_order_relaxed);

    {
        ebe::detail::MpmcQueue<Counted, 8> queue;

        ASSERT_TRUE(queue.tryPush(Counted{1}));
        ASSERT_TRUE(queue.tryPush(Counted{2}));
        ASSERT_TRUE(queue.tryPush(Counted{3}));
        EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 3) << "the queue must own three elements";

        Counted value;
        ASSERT_TRUE(queue.tryPop(value));
        EXPECT_EQ(value.value, 1);
        EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 3);
    }

    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 0)
        << "the destructor must destroy elements that are still enqueued";
}

TEST(MpmcQueueOptionalPop, ReturnsNulloptWhenEmpty) {
    ebe::detail::MpmcQueue<int, 4> queue;

    EXPECT_FALSE(queue.tryPop().has_value());
}

TEST(MpmcQueueOptionalPop, TransfersValue) {
    ebe::detail::MpmcQueue<int, 4> queue;

    ASSERT_TRUE(queue.tryPush(42));

    auto value = queue.tryPop();
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, 42);
    EXPECT_FALSE(queue.tryPop().has_value()) << "drained queue must be empty";
}

TEST(MpmcQueueOptionalPop, PreservesFifoOrder) {
    ebe::detail::MpmcQueue<int, 8> queue;

    for (int i = 0; i < 8; ++i) {
        ASSERT_TRUE(queue.tryPush(i));
    }

    for (int i = 0; i < 8; ++i) {
        auto value = queue.tryPop();
        ASSERT_TRUE(value.has_value());
        EXPECT_EQ(*value, i) << "elements must be popped in FIFO order";
    }
    EXPECT_FALSE(queue.tryPop().has_value());
}

TEST(MpmcQueueOptionalPop, WorksForTypeWithoutDefaultConstructorOrAssignment) {
    ebe::detail::MpmcQueue<ImmutablePayload, 4> queue;

    ASSERT_TRUE(queue.tryPush(ImmutablePayload{7}));

    auto value = queue.tryPop();
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(value->value, 7);
    EXPECT_FALSE(queue.tryPop().has_value());
}

TEST(MpmcQueueOptionalPop, TransfersNonTrivialPayload) {
    ebe::detail::MpmcQueue<std::string, 2> queue;

    ASSERT_TRUE(queue.tryPush(std::string{"hello"}));

    auto value = queue.tryPop();
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "hello");
}

TEST(MpmcQueueOptionalPop, DestroysPoppedElement) {
    Counted::alive.store(0, std::memory_order_relaxed);

    ebe::detail::MpmcQueue<Counted, 4> queue;
    ASSERT_TRUE(queue.tryPush(Counted{1}));
    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 1);

    {
        auto value = queue.tryPop();
        ASSERT_TRUE(value.has_value());
        EXPECT_EQ(value->value, 1);
        EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 1) << "the slot element must be destroyed";
    }

    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 0);
}

TEST(MpmcQueueOptionalPop, SurvivesManyWraparounds) {
    ebe::detail::MpmcQueue<int, 8> queue;

    for (int lap = 0; lap < 1000; ++lap) {
        for (int i = 0; i < 8; ++i) {
            ASSERT_TRUE(queue.tryPush(lap * 8 + i)) << "lap " << lap << ", slot " << i;
        }
        for (int i = 0; i < 8; ++i) {
            auto value = queue.tryPop();
            ASSERT_TRUE(value.has_value()) << "lap " << lap << ", slot " << i;
            EXPECT_EQ(*value, lap * 8 + i) << "wraparound must preserve FIFO order";
        }
    }
}

TEST(MpmcQueueOptionalPop, CoexistsWithReferenceOverload) {
    ebe::detail::MpmcQueue<int, 4> queue;

    ASSERT_TRUE(queue.tryPush(1));
    ASSERT_TRUE(queue.tryPush(2));

    int value = 0;
    ASSERT_TRUE(queue.tryPop(value));
    EXPECT_EQ(value, 1);

    auto second = queue.tryPop();
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(*second, 2);
}

/// Runs `producers` x `perProducer` concurrent pushes and drains them with `pop`, verifying exactly-once delivery.
template <typename Pop>
void runConcurrentStress(Pop&& pop) {
    constexpr std::size_t capacity    = 64;
    constexpr int         producers   = 4;
    constexpr int         consumers   = 4;
    constexpr int         perProducer = 25'000;
    constexpr int         total       = producers * perProducer;

    ebe::detail::MpmcQueue<int, capacity> queue;
    std::vector<std::atomic<bool>>       seen(total);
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
                const int value = p * perProducer + i;
                while (not queue.tryPush(value)) {
                    std::this_thread::yield();
                }
            }
        });
    }

    for (int c = 0; c < consumers; ++c) {
        threads.emplace_back([&] {
            start.arrive_and_wait();
            int value = 0;
            while (received.load(std::memory_order_acquire) < total) {
                if (not pop(queue, value)) {
                    std::this_thread::yield();
                    continue;
                }
                if (value < 0 or value >= total) {
                    outOfRange.store(true, std::memory_order_relaxed);
                    return;
                }
                if (seen[static_cast<std::size_t>(value)].exchange(true, std::memory_order_relaxed)) {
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
    EXPECT_EQ(received.load(), total) << "every pushed element must be popped";
    EXPECT_EQ(sum.load(), expectedSum) << "sum of popped elements must match the pushed values";
}

TEST(MpmcQueueConcurrency, DeliversEveryElementExactlyOnceThroughReferenceOverload) {
    runConcurrentStress([](auto& queue, int& value) { return queue.tryPop(value); });
}

TEST(MpmcQueueConcurrency, DeliversEveryElementExactlyOnceThroughOptionalOverload) {
    runConcurrentStress([](auto& queue, int& value) {
        auto result = queue.tryPop();
        if (not result) {
            return false;
        }
        value = *result;
        return true;
    });
}

}  // namespace
