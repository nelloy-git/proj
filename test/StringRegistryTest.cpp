#include "Id.hpp"
#include "impl/StringRegistry.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace {

using ebe::StringId;
using ebe::impl::StringRegistry;

TEST(StringRegistry, InternsDistinctStrings) {
    StringRegistry registry;

    const auto first  = registry.intern("ping");
    const auto second = registry.intern("pong");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_TRUE(first->inserted);
    EXPECT_TRUE(second->inserted);
    EXPECT_NE(first->id.value, second->id.value);
    EXPECT_EQ(registry.size(), 2u);
}

TEST(StringRegistry, InternIsIdempotent) {
    StringRegistry registry;

    const auto first  = registry.intern("ping");
    const auto second = registry.intern("ping");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_TRUE(first->inserted);
    EXPECT_FALSE(second->inserted);
    EXPECT_EQ(first->id.value, second->id.value);
    EXPECT_EQ(registry.size(), 1u);
}

TEST(StringRegistry, RejectsEmptyString) {
    StringRegistry registry;

    EXPECT_FALSE(registry.intern("").has_value());
    EXPECT_EQ(registry.size(), 0u);
}

TEST(StringRegistry, InternReportsWhetherItInserted) {
    StringRegistry registry;

    const auto first  = registry.intern("ping");
    const auto second = registry.intern("ping");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_TRUE(first->inserted);
    EXPECT_FALSE(second->inserted);
    EXPECT_EQ(first->id.value, second->id.value);
    EXPECT_EQ(registry.size(), 1u);
}

TEST(StringRegistry, FindsInternedString) {
    StringRegistry registry;

    const auto id = registry.intern("ping");
    ASSERT_TRUE(id.has_value());

    const auto found = registry.find("ping");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, id->id.value);

    EXPECT_FALSE(registry.find("pong").has_value());
}

TEST(StringRegistry, ReturnsNameById) {
    StringRegistry registry;

    const auto id = registry.intern("ping");
    ASSERT_TRUE(id.has_value());

    const auto name = registry.name(id->id);
    ASSERT_TRUE(name.has_value());
    EXPECT_EQ(*name, "ping");

    EXPECT_FALSE(registry.name(StringId{42u}).has_value());
    EXPECT_FALSE(registry.name(StringId{0u}).has_value());
}

TEST(StringRegistry, ViewsSurviveRehashAndArenaGrowth) {
    StringRegistry registry;

    constexpr int NAMES = 10000;

    std::vector<StringId> ids;
    ids.reserve(NAMES);

    // Capture a view early: it must stay valid while the map rehashes and the arena grows.
    const auto first = registry.intern("event-0");
    ASSERT_TRUE(first.has_value());
    const std::string_view firstView = *registry.name(first->id);

    for (int i = 0; i < NAMES; ++i) {
        const auto id = registry.intern("event-" + std::to_string(i));
        ASSERT_TRUE(id.has_value());
        ids.push_back(id->id);
    }

    EXPECT_EQ(registry.size(), static_cast<std::size_t>(NAMES));
    EXPECT_EQ(firstView, "event-0");

    for (int i = 0; i < NAMES; ++i) {
        const auto expected = "event-" + std::to_string(i);

        const auto name = registry.name(ids[static_cast<std::size_t>(i)]);
        ASSERT_TRUE(name.has_value());
        EXPECT_EQ(*name, expected);

        const auto found = registry.find(expected);
        ASSERT_TRUE(found.has_value());
        EXPECT_EQ(found->value, ids[static_cast<std::size_t>(i)].value);
    }
}

TEST(StringRegistry, IdsAreDenseAndStartAtOne) {
    StringRegistry registry;

    for (std::uint64_t i = 1; i <= 5; ++i) {
        const auto id = registry.intern("name-" + std::to_string(i));
        ASSERT_TRUE(id.has_value());
        EXPECT_EQ(id->id.value, i);
    }
}

}  // namespace
