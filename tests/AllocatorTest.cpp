#include "TestAllocator.hpp"

#include <details/Allocator.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <new>
#include <stdexcept>
#include <vector>

namespace {

using ebe::test::counting_alloc;
using ebe::test::counting_free;
using ebe::test::counting_state;

void* failing_alloc(std::size_t /*size*/, std::size_t /*alignment*/, void* /*user_data*/) {
    return nullptr;
}

void failing_free(void* /*ptr*/, std::size_t /*alignment*/, void* /*user_data*/) { }

struct alignas(64) over_aligned {
    std::byte data[64]{};
};

}  // namespace

TEST(AllocatorTest, ForwardsToEbeAllocator) {
    counting_state          state;
    ebe::details::Allocator allocator({counting_alloc, counting_free, &state});

    void* ptr = allocator.allocate(128, 8);
    ASSERT_NE(ptr, nullptr);
    EXPECT_EQ(state.allocs, 1);
    EXPECT_EQ(state.bytes, 128u);

    allocator.deallocate(ptr, 128, 8);
    EXPECT_EQ(state.frees, 1);
}

TEST(AllocatorTest, WorksWithPmrContainers) {
    counting_state          state;
    ebe::details::Allocator allocator({counting_alloc, counting_free, &state});

    {
        std::pmr::vector<int> values(&allocator);
        for (int i = 0; i < 100; ++i) {
            values.push_back(i);
        }
        ASSERT_EQ(values.size(), 100u);
        EXPECT_EQ(values[42], 42);
        EXPECT_GT(state.allocs, 0);
    }

    EXPECT_EQ(state.allocs, state.frees);
}

TEST(AllocatorTest, ForwardsAlignment) {
    counting_state          state;
    ebe::details::Allocator allocator({counting_alloc, counting_free, &state});

    void* ptr = allocator.allocate(64, 64);
    ASSERT_NE(ptr, nullptr);
    EXPECT_EQ(state.last_alignment, 64u);

    allocator.deallocate(ptr, 64, 64);
    EXPECT_EQ(state.last_free_alignment, 64u);
}

TEST(AllocatorTest, SupportsOverAlignedAllocations) {
    counting_state          state;
    ebe::details::Allocator allocator({counting_alloc, counting_free, &state});

    std::pmr::polymorphic_allocator<over_aligned> pa(&allocator);
    over_aligned*                                 ptr = pa.allocate(1);
    ASSERT_NE(ptr, nullptr);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(ptr) % alignof(over_aligned), 0u);

    pa.deallocate(ptr, 1);
    EXPECT_EQ(state.allocs, 1);
    EXPECT_EQ(state.frees, 1);
}

TEST(AllocatorTest, ZeroSizeAllocationReturnsUsableBlock) {
    counting_state          state;
    ebe::details::Allocator allocator({counting_alloc, counting_free, &state});

    void* ptr = allocator.allocate(0, 8);
    EXPECT_NE(ptr, nullptr);

    allocator.deallocate(ptr, 0, 8);
    EXPECT_EQ(state.allocs, 1);
    EXPECT_EQ(state.frees, 1);
}

TEST(AllocatorTest, EqualityComparesUnderlyingAllocator) {
    counting_state          state;
    ebe::details::Allocator first({counting_alloc, counting_free, &state});
    ebe::details::Allocator same({counting_alloc, counting_free, &state});
    ebe::details::Allocator other({counting_alloc, counting_free, nullptr});

    EXPECT_TRUE(first.is_equal(first));
    EXPECT_TRUE(first.is_equal(same));
    EXPECT_FALSE(first.is_equal(other));
    EXPECT_FALSE(first.is_equal(*std::pmr::new_delete_resource()));
}

TEST(AllocatorTest, PolymorphicHelperBindsResource) {
    counting_state          state;
    ebe::details::Allocator allocator({counting_alloc, counting_free, &state});

    auto pa = allocator.polymorphic();
    EXPECT_EQ(pa.resource(), &allocator);
}

TEST(AllocatorTest, ThrowsBadAllocWhenAllocatorFails) {
    ebe::details::Allocator allocator({failing_alloc, failing_free, nullptr});

    EXPECT_THROW((void) allocator.allocate(16, 8), std::bad_alloc);
    EXPECT_THROW((void) allocator.allocate(64, 64), std::bad_alloc);
}

TEST(AllocatorTest, RejectsIncompleteAllocator) {
    EXPECT_THROW(ebe::details::Allocator({nullptr, failing_free, nullptr}), std::invalid_argument);
    EXPECT_THROW(ebe::details::Allocator({failing_alloc, nullptr, nullptr}), std::invalid_argument);
}
