#include "impl/EventNameRegistry.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <vector>

namespace {

using ebe::EventNameId;
using ebe::impl::EventNameRegistry;

TEST(EventNameRegistry, InternsDistinctNames) {
    EventNameRegistry registry;

    const auto first  = registry.add("ping");
    const auto second = registry.add("pong");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(registry.size(), 2u);
}

TEST(EventNameRegistry, RejectsDuplicateName) {
    EventNameRegistry registry;

    const auto first  = registry.add("ping");
    const auto second = registry.add("ping");

    ASSERT_TRUE(first.has_value());
    EXPECT_FALSE(second.has_value());
    EXPECT_EQ(registry.size(), 1u);

    const auto found = registry.find("ping");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, first->value);
}

TEST(EventNameRegistry, RejectsEmptyName) {
    EventNameRegistry registry;

    EXPECT_FALSE(registry.add("").has_value());
    EXPECT_EQ(registry.size(), 0u);
}

TEST(EventNameRegistry, FindsInternedName) {
    EventNameRegistry registry;

    const auto id = registry.add("ping");
    ASSERT_TRUE(id.has_value());

    const auto found = registry.find("ping");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, id->value);

    EXPECT_FALSE(registry.find("pong").has_value());
}

TEST(EventNameRegistry, ReturnsNameById) {
    EventNameRegistry registry;

    const auto id = registry.add("ping");
    ASSERT_TRUE(id.has_value());

    const auto name = registry.name(*id);
    ASSERT_TRUE(name.has_value());
    EXPECT_EQ(*name, "ping");

    EXPECT_FALSE(registry.name(EventNameId{42u}).has_value());
}

TEST(EventNameRegistry, ReleasesById) {
    EventNameRegistry registry;

    const auto id = registry.add("ping");
    ASSERT_TRUE(id.has_value());

    EXPECT_TRUE(registry.remove(*id));
    EXPECT_FALSE(registry.remove(*id));
    EXPECT_EQ(registry.size(), 0u);
    EXPECT_FALSE(registry.find("ping").has_value());
}

TEST(EventNameRegistry, RejectsUnknownId) {
    EventNameRegistry registry;

    EXPECT_FALSE(registry.remove(EventNameId{42u}));
}

TEST(EventNameRegistry, NamesSurviveRehash) {
    EventNameRegistry registry;

    constexpr int NAMES = 1000;

    std::vector<EventNameId> ids;
    ids.reserve(NAMES);
    for (int i = 0; i < NAMES; ++i) {
        const auto id = registry.add("event-" + std::to_string(i));
        ASSERT_TRUE(id.has_value());
        ids.push_back(*id);
    }

    for (int i = 0; i < NAMES; ++i) {
        const auto name = registry.name(ids[static_cast<std::size_t>(i)]);
        ASSERT_TRUE(name.has_value());
        EXPECT_EQ(*name, "event-" + std::to_string(i));
    }
}

}  // namespace
