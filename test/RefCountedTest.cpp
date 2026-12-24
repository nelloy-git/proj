#include "detail/RefCounted.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <barrier>
#include <cstdint>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using ebe::impl::detail::make_ref;
using ebe::impl::detail::Ref;
using ebe::impl::detail::RefPool;

struct Counted {
    static inline std::atomic<int> alive{0};
    static inline std::atomic<int> destroyed{0};

    explicit Counted(int initialValue) noexcept : value{initialValue} {
        alive.fetch_add(1, std::memory_order_relaxed);
    }

    Counted(const Counted&)            = delete;
    Counted& operator=(const Counted&) = delete;
    Counted(Counted&&)                 = delete;
    Counted& operator=(Counted&&)      = delete;

    ~Counted() {
        alive.fetch_sub(1, std::memory_order_relaxed);
        destroyed.fetch_add(1, std::memory_order_relaxed);
    }

    int value;
};

struct Throwing {
    Throwing() {
        throw std::runtime_error{"constructor failure"};
    }

    ~Throwing() = default;
};

struct NonDefault {
    explicit NonDefault(int initialValue) noexcept : value{initialValue} { }

    int value;
};

struct alignas(128) OverAligned {
    explicit OverAligned(int initialValue) noexcept : value{initialValue} { }

    int value;
};

TEST(RefStaticProperties, IsNotDefaultConstructibleButCopyableAndMovable) {
    using Handle = Ref<int>;

    static_assert(not std::is_default_constructible_v<Handle>);
    static_assert(std::is_copy_constructible_v<Handle>);
    static_assert(std::is_copy_assignable_v<Handle>);
    static_assert(std::is_move_constructible_v<Handle>);
    static_assert(std::is_move_assignable_v<Handle>);
    static_assert(std::is_nothrow_copy_constructible_v<Handle>);
    static_assert(std::is_nothrow_move_constructible_v<Handle>);
}

TEST(RefBasics, MakeRefReturnsValidHandle) {
    RefPool<Counted, 64> pool;
    auto                 ref = make_ref<Counted>(pool, 42);

    EXPECT_NE(ref.get(), nullptr);
    EXPECT_EQ(ref->value, 42);
    EXPECT_EQ((*ref).value, 42);
    EXPECT_EQ(ref.use_count(), 1u);
    EXPECT_TRUE(ref.unique());
}

TEST(RefBasics, CopyIncrementsCount) {
    RefPool<Counted, 64> pool;
    auto                 ref = make_ref<Counted>(pool, 1);

    {
        auto copy = ref;
        EXPECT_EQ(ref.use_count(), 2u);
        EXPECT_EQ(copy.use_count(), 2u);
        EXPECT_FALSE(ref.unique());
        EXPECT_EQ(copy.get(), ref.get());
    }

    EXPECT_EQ(ref.use_count(), 1u);
    EXPECT_TRUE(ref.unique());
}

TEST(RefBasics, MoveBehavesLikeCopy) {
    RefPool<Counted, 64> pool;
    auto                 ref   = make_ref<Counted>(pool, 1);
    auto                 moved = std::move(ref);

    EXPECT_EQ(moved.get(), ref.get()) << "a moved-from handle must stay valid";
    EXPECT_EQ(ref.use_count(), 2u);
    EXPECT_EQ(moved.use_count(), 2u);
}

TEST(RefBasics, CopyAssignmentReleasesOldObject) {
    Counted::alive.store(0, std::memory_order_relaxed);

    RefPool<Counted, 64> pool;
    auto                 first  = make_ref<Counted>(pool, 1);
    auto                 second = make_ref<Counted>(pool, 2);

    first = second;

    EXPECT_EQ(first.get(), second.get());
    EXPECT_EQ(first.use_count(), 2u);
    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 1) << "the replaced object must be destroyed";
}

TEST(RefBasics, MoveAssignmentBehavesLikeCopy) {
    RefPool<Counted, 64> pool;
    auto                 first  = make_ref<Counted>(pool, 1);
    auto                 second = make_ref<Counted>(pool, 2);

    first = std::move(second);

    EXPECT_EQ(first.get(), second.get());
    EXPECT_EQ(first.use_count(), 2u);
}

TEST(RefBasics, SwapExchangesObjects) {
    RefPool<Counted, 64> pool;
    auto                 first  = make_ref<Counted>(pool, 1);
    auto                 second = make_ref<Counted>(pool, 2);

    Counted* firstPtr  = first.get();
    Counted* secondPtr = second.get();
    first.swap(second);

    EXPECT_EQ(first.get(), secondPtr);
    EXPECT_EQ(second.get(), firstPtr);
}

TEST(RefBasics, EqualityComparesIdentity) {
    RefPool<Counted, 64> pool;
    auto                 first = make_ref<Counted>(pool, 1);
    auto                 copy  = first;
    auto                 other = make_ref<Counted>(pool, 2);

    EXPECT_TRUE(first == copy);
    EXPECT_FALSE(first == other);
    EXPECT_TRUE(first != other);
}

TEST(RefBasics, ReusesBlockAfterLastRef) {
    RefPool<Counted, 64> pool;
    auto                 keep    = make_ref<Counted>(pool, 0);
    Counted*             keepPtr = keep.get();

    Counted* freedPtr = nullptr;
    {
        auto temp = make_ref<Counted>(pool, 1);
        freedPtr  = temp.get();
        EXPECT_NE(freedPtr, keepPtr);
    }

    auto reused = make_ref<Counted>(pool, 2);
    EXPECT_EQ(reused.get(), freedPtr) << "the freed block must be reused";
}

TEST(RefBasics, PoolStatsReflectLiveRefs) {
    RefPool<Counted, 64> pool;
    EXPECT_EQ(pool.capacity(), 64u);
    EXPECT_EQ(pool.inUse(), 0u);

    auto first = make_ref<Counted>(pool, 1);
    EXPECT_EQ(pool.inUse(), 1u);

    {
        auto second = make_ref<Counted>(pool, 2);
        EXPECT_EQ(pool.inUse(), 2u);
    }

    EXPECT_EQ(pool.inUse(), 1u);
}

TEST(RefLifetime, LastRefDestroysObject) {
    Counted::alive.store(0, std::memory_order_relaxed);
    Counted::destroyed.store(0, std::memory_order_relaxed);

    RefPool<Counted, 64> pool;
    {
        auto ref = make_ref<Counted>(pool, 5);
        EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 1);

        {
            auto copy = ref;
            EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 1);
        }

        EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 1);
    }

    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 0);
    EXPECT_EQ(Counted::destroyed.load(std::memory_order_relaxed), 1);
}

TEST(RefLifetime, ReturnsBlockWhenConstructorThrows) {
    RefPool<Throwing, 4> pool;

    EXPECT_THROW(static_cast<void>(make_ref<Throwing>(pool)), std::runtime_error);
    EXPECT_EQ(pool.inUse(), 0u);
    EXPECT_EQ(pool.available(), pool.capacity());
}

TEST(RefTypes, SupportsNonDefaultType) {
    RefPool<NonDefault, 4> pool;
    auto                   ref = make_ref<NonDefault>(pool, 42);

    EXPECT_EQ(ref->value, 42);
}

TEST(RefTypes, AlignsOverAlignedType) {
    RefPool<OverAligned, 4> pool;
    auto                    ref = make_ref<OverAligned>(pool, 1);

    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(ref.get()) % 128u, 0u);
}

TEST(RefConcurrency, DestroysObjectExactlyOnce) {
    Counted::alive.store(0, std::memory_order_relaxed);
    Counted::destroyed.store(0, std::memory_order_relaxed);

    RefPool<Counted, 64> pool;
    {
        auto ref = make_ref<Counted>(pool, 42);

        constexpr int threads    = 4;
        constexpr int iterations = 10'000;

        std::atomic<bool> failed{false};
        std::barrier      start{threads};

        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (int t = 0; t < threads; ++t) {
            workers.emplace_back([&] {
                start.arrive_and_wait();
                for (int i = 0; i < iterations; ++i) {
                    auto copy = ref;
                    if (copy->value != 42) {
                        failed.store(true, std::memory_order_relaxed);
                    }
                }
            });
        }

        for (auto& worker : workers) {
            worker.join();
        }

        EXPECT_FALSE(failed.load());
        EXPECT_EQ(ref.use_count(), 1u);
    }

    EXPECT_EQ(Counted::alive.load(std::memory_order_relaxed), 0);
    EXPECT_EQ(Counted::destroyed.load(std::memory_order_relaxed), 1);
}

}  // namespace
