#include "impl/EventNameRegistry.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>

namespace {

using ebe::EventNameId;
using ebe::impl::EventNameRegistry;

TEST(EventNameRegistry, InternsDistinctNames) {
    EventNameRegistry registry;

    const auto first  = registry.intern("ping");
    const auto second = registry.intern("pong");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(registry.size(), 2u);
}

TEST(EventNameRegistry, InternIsIdempotent) {
    EventNameRegistry registry;

    const auto first  = registry.intern("ping");
    const auto second = registry.intern("ping");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(first->value, second->value);
    EXPECT_EQ(registry.size(), 1u);
}

TEST(EventNameRegistry, RejectsEmptyName) {
    EventNameRegistry registry;

    EXPECT_FALSE(registry.intern("").has_value());
    EXPECT_EQ(registry.size(), 0u);
}

TEST(EventNameRegistry, FindsInternedName) {
    EventNameRegistry registry;

    const auto id = registry.intern("ping");
    ASSERT_TRUE(id.has_value());

    const auto found = registry.find("ping");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, id->value);

    EXPECT_FALSE(registry.find("pong").has_value());
}

TEST(EventNameRegistry, ReturnsNameById) {
    EventNameRegistry registry;

    const auto id = registry.intern("ping");
    ASSERT_TRUE(id.has_value());

    const auto name = registry.name(*id);
    ASSERT_TRUE(name.has_value());
    EXPECT_EQ(*name, "ping");

    EXPECT_FALSE(registry.name(EventNameId{42u}).has_value());
}

TEST(EventNameRegistry, ReleasesById) {
    EventNameRegistry registry;

    const auto id = registry.intern("ping");
    ASSERT_TRUE(id.has_value());

    EXPECT_TRUE(registry.release(*id));
    EXPECT_FALSE(registry.release(*id));
    EXPECT_EQ(registry.size(), 0u);
    EXPECT_FALSE(registry.find("ping").has_value());
}

TEST(EventNameRegistry, RejectsUnknownId) {
    EventNameRegistry registry;

    EXPECT_FALSE(registry.release(EventNameId{42u}));
}

}  // namespace
