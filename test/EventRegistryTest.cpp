#include "impl/EventRegistry.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>

namespace {

using ebe::EventId;
using ebe::EventNameId;
using ebe::SchemaId;
using ebe::impl::EventRegistry;

TEST(EventRegistry, AddsAndFindsEvent) {
    EventRegistry table;

    const auto event = table.add(EventNameId{1u}, std::nullopt);
    ASSERT_TRUE(event.has_value());
    EXPECT_EQ(table.size(), 1u);

    const auto found = table.find(EventNameId{1u});
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, event->value);
}

TEST(EventRegistry, RejectsDuplicateName) {
    EventRegistry table;

    ASSERT_TRUE(table.add(EventNameId{1u}, std::nullopt).has_value());
    EXPECT_FALSE(table.add(EventNameId{1u}, std::nullopt).has_value());
    EXPECT_EQ(table.size(), 1u);
}

TEST(EventRegistry, StoresSchema) {
    EventRegistry table;

    const auto event = table.add(EventNameId{1u}, SchemaId{7u});
    ASSERT_TRUE(event.has_value());

    const auto descriptor = table.describe(*event);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->nameId.value, 1u);
    ASSERT_TRUE(descriptor->schema.has_value());
    EXPECT_EQ(descriptor->schema->value, 7u);
}

TEST(EventRegistry, RemovesEvent) {
    EventRegistry table;

    const auto event = table.add(EventNameId{1u}, SchemaId{7u});
    ASSERT_TRUE(event.has_value());

    const auto removed = table.remove(*event);
    ASSERT_TRUE(removed.has_value());
    EXPECT_EQ(removed->nameId.value, 1u);
    ASSERT_TRUE(removed->schema.has_value());
    EXPECT_EQ(removed->schema->value, 7u);

    EXPECT_FALSE(table.remove(*event).has_value());
    EXPECT_EQ(table.size(), 0u);
    EXPECT_FALSE(table.find(EventNameId{1u}).has_value());
}

TEST(EventRegistry, DescribesUnknownEvent) {
    EventRegistry table;

    EXPECT_FALSE(table.describe(EventId{42u}).has_value());
}

TEST(EventRegistry, FindsUnknownName) {
    EventRegistry table;

    EXPECT_FALSE(table.find(EventNameId{42u}).has_value());
}

}  // namespace
