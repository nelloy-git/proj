#include "impl/SchemaRegistry.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>

namespace {

using ebe::SchemaId;
using ebe::impl::SchemaRegistry;

TEST(SchemaRegistry, RegistersSchema) {
    SchemaRegistry registry;

    const auto schema = registry.add("Ping", 1u, "PING");
    ASSERT_TRUE(schema.has_value());
    EXPECT_EQ(registry.size(), 1u);

    const auto descriptor = registry.describe(*schema);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->name, "Ping");
    EXPECT_EQ(descriptor->version, 1u);
    EXPECT_EQ(descriptor->fileIdentifier, "PING");
}

TEST(SchemaRegistry, RejectsDuplicateSchema) {
    SchemaRegistry registry;

    const auto first  = registry.add("Ping", 1u, "PING");
    const auto second = registry.add("Ping", 1u, "PING");

    ASSERT_TRUE(first.has_value());
    EXPECT_FALSE(second.has_value());
    EXPECT_EQ(registry.size(), 1u);

    const auto found = registry.find("Ping", 1u);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, first->value);
}

TEST(SchemaRegistry, RejectsConflictingFileIdentifier) {
    SchemaRegistry registry;

    ASSERT_TRUE(registry.add("Ping", 1u, "PING").has_value());
    EXPECT_FALSE(registry.add("Ping", 1u, "PONG").has_value());
    EXPECT_EQ(registry.size(), 1u);
}

TEST(SchemaRegistry, AllowsDifferentVersions) {
    SchemaRegistry registry;

    const auto first  = registry.add("Ping", 1u, "PING");
    const auto second = registry.add("Ping", 2u, "PING");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(registry.size(), 2u);
}

TEST(SchemaRegistry, RejectsEmptyName) {
    SchemaRegistry registry;

    EXPECT_FALSE(registry.add("", 1u, "PING").has_value());
    EXPECT_EQ(registry.size(), 0u);
}

TEST(SchemaRegistry, FindsByNameAndVersion) {
    SchemaRegistry registry;

    const auto schema = registry.add("Ping", 3u, "PING");
    ASSERT_TRUE(schema.has_value());

    const auto found = registry.find("Ping", 3u);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, schema->value);

    EXPECT_FALSE(registry.find("Ping", 4u).has_value());
    EXPECT_FALSE(registry.find("Pong", 3u).has_value());
}

TEST(SchemaRegistry, DescribesUnknownSchema) {
    SchemaRegistry registry;

    EXPECT_FALSE(registry.describe(SchemaId{42u}).has_value());
    EXPECT_FALSE(registry.contains(SchemaId{42u}));
}

TEST(SchemaRegistry, RemovesSchema) {
    SchemaRegistry registry;

    const auto schema = registry.add("Ping", 1u, "PING");
    ASSERT_TRUE(schema.has_value());

    EXPECT_TRUE(registry.remove(*schema));
    EXPECT_FALSE(registry.remove(*schema));
    EXPECT_EQ(registry.size(), 0u);
    EXPECT_FALSE(registry.contains(*schema));
    EXPECT_FALSE(registry.find("Ping", 1u).has_value());
    EXPECT_FALSE(registry.describe(*schema).has_value());
}

TEST(SchemaRegistry, RejectsUnknownSchema) {
    SchemaRegistry registry;

    EXPECT_FALSE(registry.remove(SchemaId{42u}));
}

}  // namespace
