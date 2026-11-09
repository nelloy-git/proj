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

TEST(EventRegistry, AllowsDistinctNames) {
    EventRegistry table;

    const auto first  = table.add(EventNameId{1u}, std::nullopt);
    const auto second = table.add(EventNameId{2u}, std::nullopt);
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(table.size(), 2u);

    const auto foundFirst  = table.find(EventNameId{1u});
    const auto foundSecond = table.find(EventNameId{2u});
    ASSERT_TRUE(foundFirst.has_value());
    ASSERT_TRUE(foundSecond.has_value());
    EXPECT_EQ(foundFirst->value, first->value);
    EXPECT_EQ(foundSecond->value, second->value);
}

TEST(EventRegistry, StoresSchema) {
    EventRegistry table;

    const auto event = table.add(EventNameId{1u}, SchemaId{7u});
    ASSERT_TRUE(event.has_value());

    const auto descriptor = table.describe(*event);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->nameId.value, 1u);
    ASSERT_TRUE(descriptor->schemaId.has_value());
    EXPECT_EQ(descriptor->schemaId->value, 7u);
}

TEST(EventRegistry, RemovesEvent) {
    EventRegistry table;

    const auto event = table.add(EventNameId{1u}, SchemaId{7u});
    ASSERT_TRUE(event.has_value());

    const auto removed = table.remove(*event);
    ASSERT_TRUE(removed.has_value());
    EXPECT_EQ(removed->nameId.value, 1u);
    ASSERT_TRUE(removed->schemaId.has_value());
    EXPECT_EQ(removed->schemaId->value, 7u);

    EXPECT_FALSE(table.remove(*event).has_value());
    EXPECT_EQ(table.size(), 0u);
    EXPECT_FALSE(table.find(EventNameId{1u}).has_value());
}

TEST(EventRegistry, RemoveOnlyDropsMatchingName) {
    EventRegistry table;

    const auto first  = table.add(EventNameId{1u}, std::nullopt);
    const auto second = table.add(EventNameId{2u}, std::nullopt);
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());

    ASSERT_TRUE(table.remove(*first).has_value());
    EXPECT_EQ(table.size(), 1u);
    EXPECT_FALSE(table.find(EventNameId{1u}).has_value());
    EXPECT_TRUE(table.find(EventNameId{2u}).has_value());
}

TEST(EventRegistry, ReportsNameUsage) {
    EventRegistry table;

    EXPECT_FALSE(table.contains(EventNameId{1u}));

    const auto event = table.add(EventNameId{1u}, std::nullopt);
    ASSERT_TRUE(event.has_value());
    EXPECT_TRUE(table.contains(EventNameId{1u}));

    ASSERT_TRUE(table.remove(*event).has_value());
    EXPECT_FALSE(table.contains(EventNameId{1u}));
}

TEST(EventRegistry, ReportsSchemaUsage) {
    EventRegistry table;

    EXPECT_FALSE(table.usesSchema(SchemaId{7u}));

    const auto first  = table.add(EventNameId{1u}, SchemaId{7u});
    const auto second = table.add(EventNameId{2u}, SchemaId{8u});
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());

    EXPECT_TRUE(table.usesSchema(SchemaId{7u}));
    EXPECT_TRUE(table.usesSchema(SchemaId{8u}));
    EXPECT_FALSE(table.usesSchema(SchemaId{9u}));

    ASSERT_TRUE(table.remove(*first).has_value());
    EXPECT_FALSE(table.usesSchema(SchemaId{7u}));
    EXPECT_TRUE(table.usesSchema(SchemaId{8u}));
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
