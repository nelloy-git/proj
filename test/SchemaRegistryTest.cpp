#include "impl/SchemaRegistry.hpp"

#include "Ping_bfbs_generated.h"
#include "Pong_bfbs_generated.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {

using ebe::ModuleId;
using ebe::SchemaId;
using ebe::StringId;
using ebe::impl::SchemaRegistry;

std::span<const std::uint8_t> pingSchema() {
    return {ebe::test::PingBinarySchema::data(), ebe::test::PingBinarySchema::size()};
}

std::span<const std::uint8_t> pongSchema() {
    return {ebe::test::PongBinarySchema::data(), ebe::test::PongBinarySchema::size()};
}

TEST(SchemaRegistry, RegistersSchema) {
    SchemaRegistry registry;

    const auto schema = registry.add(ModuleId{1u}, StringId{10u}, pingSchema());
    ASSERT_TRUE(schema.has_value());
    EXPECT_EQ(registry.size(), 1u);

    const auto descriptor = registry.describe(*schema);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->schemaId.value, schema->value);
    EXPECT_EQ(descriptor->moduleId.value, 1u);
    EXPECT_EQ(descriptor->name.value, 10u);

    ASSERT_NE(descriptor->binarySchema, nullptr);
    EXPECT_EQ(descriptor->binarySchema->size(), pingSchema().size());
    EXPECT_NE(descriptor->fingerprint, 0u);
}

TEST(SchemaRegistry, RejectsDuplicateModuleAndName) {
    SchemaRegistry registry;

    const auto first  = registry.add(ModuleId{1u}, StringId{10u}, pingSchema());
    const auto second = registry.add(ModuleId{1u}, StringId{10u}, pongSchema());

    ASSERT_TRUE(first.has_value());
    EXPECT_FALSE(second.has_value());
    EXPECT_EQ(registry.size(), 1u);
}

TEST(SchemaRegistry, AllowsSameNameInDifferentModules) {
    SchemaRegistry registry;

    const auto first  = registry.add(ModuleId{1u}, StringId{10u}, pingSchema());
    const auto second = registry.add(ModuleId{2u}, StringId{10u}, pingSchema());

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(registry.size(), 2u);
}

TEST(SchemaRegistry, AllowsDifferentNamesInSameModule) {
    SchemaRegistry registry;

    const auto first  = registry.add(ModuleId{1u}, StringId{10u}, pingSchema());
    const auto second = registry.add(ModuleId{1u}, StringId{11u}, pongSchema());

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(registry.size(), 2u);
}

TEST(SchemaRegistry, FindsByModuleAndName) {
    SchemaRegistry registry;

    const auto schema = registry.add(ModuleId{1u}, StringId{10u}, pingSchema());
    ASSERT_TRUE(schema.has_value());

    const auto found = registry.find(ModuleId{1u}, StringId{10u});
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, schema->value);

    EXPECT_FALSE(registry.find(ModuleId{2u}, StringId{10u}).has_value());
    EXPECT_FALSE(registry.find(ModuleId{1u}, StringId{11u}).has_value());
}

TEST(SchemaRegistry, ListsSchemaNames) {
    SchemaRegistry registry;

    ASSERT_TRUE(registry.add(ModuleId{1u}, StringId{10u}, pingSchema()).has_value());
    ASSERT_TRUE(registry.add(ModuleId{1u}, StringId{11u}, pongSchema()).has_value());
    ASSERT_TRUE(registry.add(ModuleId{2u}, StringId{12u}, pingSchema()).has_value());

    const auto names = registry.listSchemaNames(ModuleId{1u});
    ASSERT_EQ(names.size(), 2u);
    EXPECT_NE(std::find(names.begin(), names.end(), StringId{10u}), names.end());
    EXPECT_NE(std::find(names.begin(), names.end(), StringId{11u}), names.end());

    EXPECT_TRUE(registry.listSchemaNames(ModuleId{3u}).empty());
}

TEST(SchemaRegistry, ComparesSchemasByContent) {
    SchemaRegistry registry;

    const auto ping      = registry.add(ModuleId{1u}, StringId{10u}, pingSchema());
    const auto pingAlias = registry.add(ModuleId{1u}, StringId{11u}, pingSchema());
    const auto pong      = registry.add(ModuleId{1u}, StringId{12u}, pongSchema());

    ASSERT_TRUE(ping.has_value());
    ASSERT_TRUE(pingAlias.has_value());
    ASSERT_TRUE(pong.has_value());

    const auto same = registry.equal(*ping, *pingAlias);
    ASSERT_TRUE(same.has_value());
    EXPECT_TRUE(*same);

    const auto different = registry.equal(*ping, *pong);
    ASSERT_TRUE(different.has_value());
    EXPECT_FALSE(*different);

    EXPECT_FALSE(registry.equal(*ping, SchemaId{42u}).has_value());
}

TEST(SchemaRegistry, RejectsMissingOrCorruptBinarySchema) {
    SchemaRegistry registry;

    EXPECT_FALSE(registry.add(ModuleId{1u}, StringId{10u}, {}).has_value());

    const std::vector<std::uint8_t> corrupt(16, 0xAB);
    EXPECT_FALSE(registry.add(ModuleId{1u}, StringId{10u}, corrupt).has_value());
    EXPECT_EQ(registry.size(), 0u);
}

TEST(SchemaRegistry, DescribesUnknownSchema) {
    SchemaRegistry registry;

    EXPECT_FALSE(registry.contains(SchemaId{42u}));
    EXPECT_FALSE(registry.describe(SchemaId{42u}).has_value());
}

TEST(SchemaRegistry, ReleasesSchema) {
    SchemaRegistry registry;

    const auto schema = registry.add(ModuleId{1u}, StringId{10u}, pingSchema());
    ASSERT_TRUE(schema.has_value());

    const auto descriptor = registry.release(*schema);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->moduleId.value, 1u);
    EXPECT_EQ(descriptor->name.value, 10u);

    EXPECT_FALSE(registry.release(*schema).has_value());
    EXPECT_EQ(registry.size(), 0u);
    EXPECT_FALSE(registry.contains(*schema));
    EXPECT_FALSE(registry.find(ModuleId{1u}, StringId{10u}).has_value());
    EXPECT_FALSE(registry.describe(*schema).has_value());
}

TEST(SchemaRegistry, RejectsUnknownSchema) {
    SchemaRegistry registry;

    EXPECT_FALSE(registry.release(SchemaId{42u}).has_value());
}

}  // namespace
