#include "TestAllocator.hpp"

#include <details/Allocator.hpp>
#include <details/Ebe.hpp>

#include <gtest/gtest.h>

#include <string_view>

namespace {

using ebe::test::counting_alloc;
using ebe::test::counting_free;
using ebe::test::counting_state;

}  // namespace

TEST(EbeTest, DefaultConstructible) {
    ebe::details::Ebe ebe;
    EXPECT_EQ(ebe.stringInterner.size(), 0u);
}

TEST(EbeTest, ForwardsMemoryResourceToInterner) {
    counting_state          state;
    ebe::details::Allocator resource({counting_alloc, counting_free, &state});

    {
        ebe::details::Ebe ebe(&resource);
        const auto        id = ebe.stringInterner.intern("plugin");

        const std::pmr::string* text = ebe.stringInterner.lookup(id);
        ASSERT_NE(text, nullptr);
        EXPECT_EQ(std::string_view(*text), "plugin");
        EXPECT_GT(state.allocs, 0);
    }

    EXPECT_EQ(state.allocs, state.frees);
}
