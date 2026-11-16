#include "impl/EventRegistry.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>

namespace {

using ebe::impl::EventRegistry;

TEST(EventRegistry, InternsAndFindsEvent) {
    EventRegistry table;

    const auto event = table.add(ModuleId{1u}, StringId{2u}, EventInternalId{3u});
    ASSERT_TRUE(event.has_value());
    EXPECT_EQ(table.size(), 1u);

    const auto found = table.find(ModuleId{1u}, StringId{2u}, EventInternalId{3u});
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, event->value);
}

TEST(EventRegistry, RejectsDuplicateTriple) {
    EventRegistry table;

    ASSERT_TRUE(table.add(ModuleId{1u}, StringId{2u}, EventInternalId{3u}).has_value());
    EXPECT_FALSE(table.add(ModuleId{1u}, StringId{2u}, EventInternalId{3u}).has_value());
    EXPECT_EQ(table.size(), 1u);
}

TEST(EventRegistry, AllowsDistinctInternalIds) {
    EventRegistry table;

    const auto first  = table.add(ModuleId{1u}, StringId{2u}, EventInternalId{3u});
    const auto second = table.add(ModuleId{1u}, StringId{2u}, EventInternalId{4u});
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(table.size(), 2u);

    const auto foundFirst  = table.find(ModuleId{1u}, StringId{2u}, EventInternalId{3u});
    const auto foundSecond = table.find(ModuleId{1u}, StringId{2u}, EventInternalId{4u});
    ASSERT_TRUE(foundFirst.has_value());
    ASSERT_TRUE(foundSecond.has_value());
    EXPECT_EQ(foundFirst->value, first->value);
    EXPECT_EQ(foundSecond->value, second->value);
}

TEST(EventRegistry, AllowsDistinctModulesAndNames) {
    EventRegistry table;

    const auto a = table.add(ModuleId{1u}, StringId{2u}, EventInternalId{3u});
    const auto b = table.add(ModuleId{1u}, StringId{9u}, EventInternalId{3u});
    const auto c = table.add(ModuleId{9u}, StringId{2u}, EventInternalId{3u});
    ASSERT_TRUE(a.has_value());
    ASSERT_TRUE(b.has_value());
    ASSERT_TRUE(c.has_value());
    EXPECT_EQ(table.size(), 3u);
}

TEST(EventRegistry, DescribesEvent) {
    EventRegistry table;

    const auto event = table.add(ModuleId{1u}, StringId{2u}, EventInternalId{3u});
    ASSERT_TRUE(event.has_value());

    const auto descriptor = table.describe(*event);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->eventId.value, event->value);
    EXPECT_EQ(descriptor->moduleId.value, 1u);
    EXPECT_EQ(descriptor->name.value, 2u);
    EXPECT_EQ(descriptor->internalId.value, 3u);
}

TEST(EventRegistry, ReleasesEvent) {
    EventRegistry table;

    const auto event = table.add(ModuleId{1u}, StringId{2u}, EventInternalId{3u});
    ASSERT_TRUE(event.has_value());

    const auto released = table.release(*event);
    ASSERT_TRUE(released.has_value());
    EXPECT_EQ(released->eventId.value, event->value);

    EXPECT_FALSE(table.release(*event).has_value());
    EXPECT_EQ(table.size(), 0u);
    EXPECT_FALSE(table.find(ModuleId{1u}, StringId{2u}, EventInternalId{3u}).has_value());
    EXPECT_FALSE(table.describe(*event).has_value());
}

TEST(EventRegistry, ReleaseOnlyDropsMatchingTriple) {
    EventRegistry table;

    const auto first  = table.add(ModuleId{1u}, StringId{2u}, EventInternalId{3u});
    const auto second = table.add(ModuleId{1u}, StringId{2u}, EventInternalId{4u});
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());

    ASSERT_TRUE(table.release(*first).has_value());
    EXPECT_EQ(table.size(), 1u);
    EXPECT_FALSE(table.find(ModuleId{1u}, StringId{2u}, EventInternalId{3u}).has_value());
    EXPECT_TRUE(table.find(ModuleId{1u}, StringId{2u}, EventInternalId{4u}).has_value());
}

TEST(EventRegistry, NeverReusesReleasedIds) {
    EventRegistry table;

    const auto first = table.add(ModuleId{1u}, StringId{2u}, EventInternalId{3u});
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(table.release(*first).has_value());

    const auto second = table.add(ModuleId{1u}, StringId{2u}, EventInternalId{3u});
    ASSERT_TRUE(second.has_value());
    EXPECT_GT(second->value, first->value);
}

TEST(EventRegistry, DescribesUnknownEvent) {
    EventRegistry table;

    EXPECT_FALSE(table.describe(EventId{42u}).has_value());
}

TEST(EventRegistry, FindsUnknownTriple) {
    EventRegistry table;

    EXPECT_FALSE(table.find(ModuleId{1u}, StringId{2u}, EventInternalId{3u}).has_value());
}

}  // namespace
