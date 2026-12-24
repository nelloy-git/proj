#include "detail/ObjectPool.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <barrier>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

using ebe::impl::detail::ObjectPool;

/// Counts live instances so the tests can verify that the pool destroys what it owns.
struct Counted {
    static inline std::atomic<int> alive{0};

    explicit Counted(int initialValue) noexcept : value{initialValue} {
        alive.fetch_add(1, std::memory_order_relaxed);
    }

    Counted(const Counted&)            = delete;
    Counted& operator=(const Counted&) = delete;
    Counted(Counted&&)                 = delete;
    Counted& operator=(Counted&&)      = delete;

    ~Counted() {
        alive.fetch_sub(1, std::memory_order_relaxed);
    }

    int value;
};

struct alignas(128) OverAligned {
    explicit OverAligned(int initialValue) noexcept : value{initialValue} { }

    int value;
};

struct NonDefault {
    explicit NonDefault(int initialValue) noexcept : value{initialValue} { }

    int value;
};

struct Immutable {
    explicit Immutable(int initialValue) noexcept : value{initialValue} { }

    Immutable(Immutable&&)            = delete;
    Immutable& operator=(Immutable&&) = delete;

    const int value;
};

struct Throwing {
    Throwing() {
        throw std::runtime_error{"constructor failure"};
    }

    ~Throwing() = default;
};

TEST(ObjectPoolStaticProperties, IsNeitherCopyableNorMovable) {
    using Pool = ObjectPool<int, 4>;

    static_assert(not std::is_copy_constructible_v<Pool>);
    static_assert(not std::is_copy_assignable_v<Pool>);
    static_assert(not std::is_move_constructible_v<Pool>);
    static_assert(not std::is_move_assignable_v<Pool>);
    static_assert(Pool::capacity() == 4);
}

TEST(ObjectPoolBasics, StartsEmpty) {
    ObjectPool<int, 64> pool;

    EXPECT_EQ(pool.capacity(), 64u);
    EXPECT_EQ(pool.inUse(), 0u);
    EXPECT_EQ(pool.available(), 64u);
}

TEST(ObjectPoolBasics, AllocatesUpToCapacity) {
    ObjectPool<int, 64> pool;

    std::vector<int*> values;
    for (int i = 0; i < 64; ++i) {
        values.push_back(pool.allocate(i));
    }

    EXPECT_EQ(pool.inUse(), 64u);
    EXPECT_EQ(pool.available(), 0u);

    for (int* value : values) {
        pool.deallocate(value);
    }
}

TEST(ObjectPoolBasics, ExhaustsAtCapacity) {
    ObjectPool<int, 4> pool;

    std::vector<int*> values;
    for (int i = 0; i < 4; ++i) {
        values.push_back(pool.allocate(i));
    }

    EXPECT_EQ(pool.available(), 0u);
    EXPECT_THROW(static_cast<void>(pool.allocate(4)), std::bad_alloc);

    for (int* value : values) {
        pool.deallocate(value);
    }
}

TEST(ObjectPoolBasics, DeallocateReturnsBlock) {
    ObjectPool<int, 64> pool;

    int* value = pool.allocate(1);
    pool.deallocate(value);

    EXPECT_EQ(pool.inUse(), 0u);
    EXPECT_EQ(pool.available(), pool.capacity());
}

TEST(ObjectPoolBasics, ReusesFreedBlock) {
    ObjectPool<int, 64> pool;

    int* keep   = pool.allocate(0);
    int* first  = pool.allocate(1);
    pool.deallocate(first);
    int* second = pool.allocate(2);

    EXPECT_EQ(second, first) << "the free list must hand the last freed block back first";

    pool.deallocate(second);
    pool.deallocate(keep);
}

TEST(ObjectPoolTypes, ConstructsWithArguments) {
    ObjectPool<NonDefault, 4> pool;

    NonDefault* value = pool.allocate(42);
    EXPECT_EQ(value->value, 42);

    pool.deallocate(value);
}

TEST(ObjectPoolTypes, SupportsNonMovableType) {
    ObjectPool<Immutable, 4> pool;

    Immutable* value = pool.allocate(7);
    EXPECT_EQ(value->value, 7);

    pool.deallocate(value);
}

TEST(ObjectPoolTypes, AlignsBlocksToCacheLineOrTypeAlignment) {
    ObjectPool<OverAligned, 4> pool;

    OverAligned* value = pool.allocate(1);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(value) % 128u, 0u)
        << "blocks must honour alignof(T) when it exceeds the cache line size";

    pool.deallocate(value);
}

TEST(ObjectPoolLifetime, DestroysObjectOnDeallocate) {
    Counted::alive.store(0, std::memory_order_relaxed);

    ObjectPool<Counted, 4> pool;
    Counted*               value = pool.allocate(5);
    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 1);

    pool.deallocate(value);
    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 0);
}

TEST(ObjectPoolLifetime, ReturnsBlockWhenConstructorThrows) {
    ObjectPool<Throwing, 4> pool;

    EXPECT_THROW(static_cast<void>(pool.allocate()), std::runtime_error);
    EXPECT_EQ(pool.inUse(), 0u);
    EXPECT_EQ(pool.available(), pool.capacity());
}

TEST(ObjectPoolConcurrency, AllocatesAndDeallocatesAcrossThreads) {
    ObjectPool<int, 64> pool;

    constexpr int threads    = 4;
    constexpr int iterations = 10'000;

    std::atomic<bool> failed{false};
    std::barrier      start{threads};

    std::vector<std::thread> workers;
    workers.reserve(threads);
    for (int t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            start.arrive_and_wait();
            for (int i = 0; i < iterations; ++i) {
                const int expected = t * iterations + i;
                int*      value    = pool.allocate(expected);
                if (*value != expected) {
                    failed.store(true, std::memory_order_relaxed);
                }
                pool.deallocate(value);
            }
        });
    }

    for (auto& worker : workers) {
        worker.join();
    }

    EXPECT_FALSE(failed.load());
    EXPECT_EQ(pool.inUse(), 0u);
    EXPECT_EQ(pool.available(), pool.capacity());
}

}  // namespace
