#include "impl/SchemaRegistry.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>

namespace {

using ebe::SchemaId;
using ebe::impl::SchemaRegistry;

TEST(SchemaRegistry, RegistersSchema) {
    SchemaRegistry registry;

    const auto schema = registry.registerSchema("Ping", 1u, "PING");
    ASSERT_TRUE(schema.has_value());
    EXPECT_EQ(registry.size(), 1u);

    const auto descriptor = registry.describeSchema(*schema);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->name, "Ping");
    EXPECT_EQ(descriptor->version, 1u);
    EXPECT_EQ(descriptor->fileIdentifier, "PING");
}

TEST(SchemaRegistry, IsIdempotent) {
    SchemaRegistry registry;

    const auto first  = registry.registerSchema("Ping", 1u, "PING");
    const auto second = registry.registerSchema("Ping", 1u, "PING");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(first->value, second->value);
    EXPECT_EQ(registry.size(), 1u);
}

TEST(SchemaRegistry, RejectsConflictingFileIdentifier) {
    SchemaRegistry registry;

    ASSERT_TRUE(registry.registerSchema("Ping", 1u, "PING").has_value());
    EXPECT_FALSE(registry.registerSchema("Ping", 1u, "PONG").has_value());
    EXPECT_EQ(registry.size(), 1u);
}

TEST(SchemaRegistry, AllowsDifferentVersions) {
    SchemaRegistry registry;

    const auto first  = registry.registerSchema("Ping", 1u, "PING");
    const auto second = registry.registerSchema("Ping", 2u, "PING");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(registry.size(), 2u);
}

TEST(SchemaRegistry, RejectsEmptyName) {
    SchemaRegistry registry;

    EXPECT_FALSE(registry.registerSchema("", 1u, "PING").has_value());
    EXPECT_EQ(registry.size(), 0u);
}

TEST(SchemaRegistry, FindsByNameAndVersion) {
    SchemaRegistry registry;

    const auto schema = registry.registerSchema("Ping", 3u, "PING");
    ASSERT_TRUE(schema.has_value());

    const auto found = registry.findSchema("Ping", 3u);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, schema->value);

    EXPECT_FALSE(registry.findSchema("Ping", 4u).has_value());
    EXPECT_FALSE(registry.findSchema("Pong", 3u).has_value());
}

TEST(SchemaRegistry, DescribesUnknownSchema) {
    SchemaRegistry registry;

    EXPECT_FALSE(registry.describeSchema(SchemaId{42u}).has_value());
    EXPECT_FALSE(registry.contains(SchemaId{42u}));
}

TEST(SchemaRegistry, RefusesToUnregisterInUse) {
    SchemaRegistry registry;

    const auto schema = registry.registerSchema("Ping", 1u, "PING");
    ASSERT_TRUE(schema.has_value());
    ASSERT_TRUE(registry.acquire(*schema));
    EXPECT_EQ(registry.refCount(*schema), 1u);

    EXPECT_FALSE(registry.unregisterSchema(*schema));
    EXPECT_EQ(registry.size(), 1u);

    ASSERT_TRUE(registry.release(*schema));
    EXPECT_EQ(registry.refCount(*schema), 0u);
    EXPECT_TRUE(registry.unregisterSchema(*schema));
    EXPECT_EQ(registry.size(), 0u);
}

TEST(SchemaRegistry, AcquireReleaseUnknownSchema) {
    SchemaRegistry registry;

    EXPECT_FALSE(registry.acquire(SchemaId{42u}));
    EXPECT_FALSE(registry.release(SchemaId{42u}));
    EXPECT_EQ(registry.refCount(SchemaId{42u}), 0u);
}

}  // namespace
