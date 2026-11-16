#include "impl/Registry.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <thread>
#include <vector>

namespace {

using ebe::EventId;
using ebe::EventNameId;
using ebe::SchemaId;
using ebe::impl::Registry;

TEST(RegistryNames, AssignsDistinctIds) {
    Registry registry;

    const auto first  = registry.registerEventName("ping");
    const auto second = registry.registerEventName("pong");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(registry.eventNameCount(), 2u);
}

TEST(RegistryNames, RejectsDuplicateName) {
    Registry registry;

    const auto first  = registry.registerEventName("ping");
    const auto second = registry.registerEventName("ping");

    ASSERT_TRUE(first.has_value());
    EXPECT_FALSE(second.has_value());
    EXPECT_EQ(registry.eventNameCount(), 1u);

    const auto found = registry.findEventName("ping");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, first->value);
}

TEST(RegistryNames, RejectsEmptyName) {
    Registry registry;

    EXPECT_FALSE(registry.registerEventName("").has_value());
    EXPECT_EQ(registry.eventNameCount(), 0u);
}

TEST(RegistryNames, FindsRegisteredName) {
    Registry registry;

    const auto id = registry.registerEventName("ping");
    ASSERT_TRUE(id.has_value());

    const auto found = registry.findEventName("ping");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, id->value);

    EXPECT_FALSE(registry.findEventName("pong").has_value());
}

TEST(RegistryNames, UnregistersById) {
    Registry registry;

    const auto ping = registry.registerEventName("ping");
    const auto pong = registry.registerEventName("pong");
    ASSERT_TRUE(ping.has_value());
    ASSERT_TRUE(pong.has_value());

    EXPECT_TRUE(registry.unregisterEventName(*ping));
    EXPECT_FALSE(registry.unregisterEventName(*ping));
    EXPECT_TRUE(registry.unregisterEventName(*pong));
    EXPECT_FALSE(registry.unregisterEventName(*pong));
    EXPECT_EQ(registry.eventNameCount(), 0u);
}

TEST(RegistryNames, RejectsUnknownId) {
    Registry registry;

    EXPECT_FALSE(registry.unregisterEventName(EventNameId{42u}));
}

TEST(RegistrySchemas, RegistersSchemaAndReturnsId) {
    Registry registry;

    const auto schema = registry.registerSchema("Ping", 1u, "PING");
    ASSERT_TRUE(schema.has_value());
    EXPECT_EQ(registry.schemaCount(), 1u);

    const auto descriptor = registry.describeSchema(*schema);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->name, "Ping");
    EXPECT_EQ(descriptor->version, 1u);
    EXPECT_EQ(descriptor->fileIdentifier, "PING");
}

TEST(RegistrySchemas, RejectsDuplicateSchema) {
    Registry registry;

    const auto first  = registry.registerSchema("Ping", 1u, "PING");
    const auto second = registry.registerSchema("Ping", 1u, "PING");

    ASSERT_TRUE(first.has_value());
    EXPECT_FALSE(second.has_value());
    EXPECT_EQ(registry.schemaCount(), 1u);

    const auto found = registry.findSchema("Ping", 1u);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, first->value);
}

TEST(RegistrySchemas, RejectsConflictingFileIdentifier) {
    Registry registry;

    ASSERT_TRUE(registry.registerSchema("Ping", 1u, "PING").has_value());
    EXPECT_FALSE(registry.registerSchema("Ping", 1u, "PONG").has_value());
    EXPECT_EQ(registry.schemaCount(), 1u);
}

TEST(RegistrySchemas, AllowsDifferentVersions) {
    Registry registry;

    const auto first  = registry.registerSchema("Ping", 1u, "PING");
    const auto second = registry.registerSchema("Ping", 2u, "PING");

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(registry.schemaCount(), 2u);
}

TEST(RegistrySchemas, RejectsEmptyName) {
    Registry registry;

    EXPECT_FALSE(registry.registerSchema("", 1u, "PING").has_value());
    EXPECT_EQ(registry.schemaCount(), 0u);
}

TEST(RegistrySchemas, FindsByNameAndVersion) {
    Registry registry;

    const auto schema = registry.registerSchema("Ping", 3u, "PING");
    ASSERT_TRUE(schema.has_value());

    const auto found = registry.findSchema("Ping", 3u);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, schema->value);

    EXPECT_FALSE(registry.findSchema("Ping", 4u).has_value());
    EXPECT_FALSE(registry.findSchema("Pong", 3u).has_value());
}

TEST(RegistrySchemas, DescribesUnknownSchema) {
    Registry registry;

    EXPECT_FALSE(registry.describeSchema(SchemaId{42u}).has_value());
}

TEST(RegistrySchemas, RefusesToUnregisterSchemaInUse) {
    Registry registry;

    const auto schema = registry.registerSchema("Ping", 1u, "PING");
    ASSERT_TRUE(schema.has_value());
    const auto event = registry.registerEvent("ping", *schema);
    ASSERT_TRUE(event.has_value());

    EXPECT_FALSE(registry.unregisterSchema(*schema));
    EXPECT_EQ(registry.schemaCount(), 1u);

    ASSERT_TRUE(registry.unregisterEvent(*event));
    EXPECT_TRUE(registry.unregisterSchema(*schema));
    EXPECT_EQ(registry.schemaCount(), 0u);
}

TEST(RegistrySchemas, RefusesToUnregisterSchemaSharedByEvents) {
    Registry registry;

    const auto schema = registry.registerSchema("Ping", 1u, "PING");
    ASSERT_TRUE(schema.has_value());
    const auto ping = registry.registerEvent("ping", *schema);
    const auto pong = registry.registerEvent("pong", *schema);
    ASSERT_TRUE(ping.has_value());
    ASSERT_TRUE(pong.has_value());

    ASSERT_TRUE(registry.unregisterEvent(*ping));
    EXPECT_FALSE(registry.unregisterSchema(*schema));
    EXPECT_EQ(registry.schemaCount(), 1u);

    ASSERT_TRUE(registry.unregisterEvent(*pong));
    EXPECT_TRUE(registry.unregisterSchema(*schema));
    EXPECT_EQ(registry.schemaCount(), 0u);
}

TEST(RegistrySchemas, RejectsUnknownSchema) {
    Registry registry;

    EXPECT_FALSE(registry.registerEvent("ping", SchemaId{42u}).has_value());
    EXPECT_EQ(registry.eventCount(), 0u);
}

TEST(RegistrySchemas, EventReferencesSchemaById) {
    Registry registry;

    const auto schema = registry.registerSchema("Ping", 1u, "PING");
    ASSERT_TRUE(schema.has_value());
    const auto event = registry.registerEvent("ping", *schema);
    ASSERT_TRUE(event.has_value());

    const auto descriptor = registry.describeEvent(*event);
    ASSERT_TRUE(descriptor.has_value());
    ASSERT_TRUE(descriptor->schemaId.has_value());
    EXPECT_EQ(descriptor->schemaId->value, schema->value);
}

TEST(RegistrySchemas, RegistersEventWithoutSchema) {
    Registry registry;

    const auto event = registry.registerEvent("ping");
    ASSERT_TRUE(event.has_value());
    EXPECT_EQ(registry.eventCount(), 1u);
    EXPECT_EQ(registry.schemaCount(), 0u);

    const auto descriptor = registry.describeEvent(*event);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_FALSE(descriptor->schemaId.has_value());
}

TEST(RegistryEvents, RegistersEventAndInternsName) {
    Registry registry;

    const auto event = registry.registerEvent("ping", "Ping", 1u, "PING");
    ASSERT_TRUE(event.has_value());
    EXPECT_EQ(registry.eventCount(), 1u);
    EXPECT_EQ(registry.eventNameCount(), 1u);
    EXPECT_EQ(registry.schemaCount(), 1u);

    const auto descriptor = registry.describeEvent(*event);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->id.value, event->value);
    EXPECT_EQ(descriptor->nameId, *registry.findEventName("ping"));
    ASSERT_TRUE(descriptor->schemaId.has_value());

    const auto schema = registry.describeSchema(*descriptor->schemaId);
    ASSERT_TRUE(schema.has_value());
    EXPECT_EQ(schema->name, "Ping");
    EXPECT_EQ(schema->version, 1u);
    EXPECT_EQ(schema->fileIdentifier, "PING");
}

TEST(RegistryEvents, RejectsDuplicateName) {
    Registry registry;

    ASSERT_TRUE(registry.registerEvent("ping", "Ping", 1u, "PING").has_value());
    EXPECT_FALSE(registry.registerEvent("ping", "Ping", 2u, "PING").has_value());
    EXPECT_EQ(registry.eventCount(), 1u);
    EXPECT_EQ(registry.schemaCount(), 1u);
}

TEST(RegistryEvents, RejectsEmptyName) {
    Registry registry;

    EXPECT_FALSE(registry.registerEvent("", "Ping", 1u, "PING").has_value());
    EXPECT_EQ(registry.eventCount(), 0u);
    EXPECT_EQ(registry.eventNameCount(), 0u);
    EXPECT_EQ(registry.schemaCount(), 0u);
}

TEST(RegistryEvents, FindsEventByName) {
    Registry registry;

    const auto event = registry.registerEvent("ping", "Ping", 1u, "PING");
    ASSERT_TRUE(event.has_value());

    const auto found = registry.findEvent("ping");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, event->value);

    EXPECT_FALSE(registry.findEvent("pong").has_value());
}

TEST(RegistryEvents, DescribesUnknownEvent) {
    Registry registry;

    EXPECT_FALSE(registry.describeEvent(EventId{42u}).has_value());
}

TEST(RegistryEvents, UnregisterEventKeepsNameInterned) {
    Registry registry;

    const auto event = registry.registerEvent("ping", "Ping", 1u, "PING");
    ASSERT_TRUE(event.has_value());

    EXPECT_TRUE(registry.unregisterEvent(*event));
    EXPECT_FALSE(registry.unregisterEvent(*event));
    EXPECT_EQ(registry.eventCount(), 0u);
    EXPECT_EQ(registry.eventNameCount(), 1u);
    EXPECT_FALSE(registry.findEvent("ping").has_value());
    EXPECT_TRUE(registry.findEventName("ping").has_value());
}

TEST(RegistryEvents, RefusesToUnregisterNameInUse) {
    Registry registry;

    const auto event = registry.registerEvent("ping", "Ping", 1u, "PING");
    ASSERT_TRUE(event.has_value());

    EXPECT_FALSE(registry.unregisterEventName(*registry.findEventName("ping")));
    EXPECT_EQ(registry.eventNameCount(), 1u);

    ASSERT_TRUE(registry.unregisterEvent(*event));
    EXPECT_TRUE(registry.unregisterEventName(*registry.findEventName("ping")));
    EXPECT_EQ(registry.eventNameCount(), 0u);
}

TEST(RegistryEvents, AllowsReusingNameAfterUnregisterEvent) {
    Registry registry;

    const auto first = registry.registerEvent("ping", "Ping", 1u, "PING");
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(registry.unregisterEvent(*first));

    const auto second = registry.registerEvent("ping", "Ping", 2u, "PING");
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(registry.eventCount(), 1u);
}

TEST(RegistryEvents, RejectsSameNameTwice) {
    Registry registry;

    const auto first  = registry.registerEvent("ping");
    const auto second = registry.registerEvent("ping");
    ASSERT_TRUE(first.has_value());
    EXPECT_FALSE(second.has_value());
    EXPECT_EQ(registry.eventCount(), 1u);
    EXPECT_EQ(registry.eventNameCount(), 1u);

    const auto found = registry.findEvent("ping");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, first->value);
}

TEST(RegistryEvents, ReusesRegisteredSchema) {
    Registry registry;

    const auto first = registry.registerEvent("ping", "Ping", 1u, "PING");
    ASSERT_TRUE(first.has_value());

    const auto second = registry.registerEvent("pong", "Ping", 1u, "PING");
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(registry.eventCount(), 2u);
    EXPECT_EQ(registry.schemaCount(), 1u);

    const auto schema = registry.findSchema("Ping", 1u);
    ASSERT_TRUE(schema.has_value());

    const auto descriptor = registry.describeEvent(*second);
    ASSERT_TRUE(descriptor.has_value());
    ASSERT_TRUE(descriptor->schemaId.has_value());
    EXPECT_EQ(descriptor->schemaId->value, schema->value);
}

TEST(RegistryEvents, RejectsConflictingSchemaOnRegisterEvent) {
    Registry registry;

    ASSERT_TRUE(registry.registerEvent("ping", "Ping", 1u, "PING").has_value());
    EXPECT_FALSE(registry.registerEvent("pong", "Ping", 1u, "PONG").has_value());
    EXPECT_EQ(registry.eventCount(), 1u);
    EXPECT_EQ(registry.schemaCount(), 1u);
}

TEST(RegistryConcurrency, RegistersNamesFromManyThreads) {
    Registry registry;

    constexpr int THREADS = 8;
    constexpr int NAMES   = 100;

    std::vector<std::thread> workers;
    workers.reserve(THREADS);
    for (int thread = 0; thread < THREADS; ++thread) {
        workers.emplace_back([&registry] {
            for (int name = 0; name < NAMES; ++name) {
                static_cast<void>(registry.registerEventName("event-" + std::to_string(name)));
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }

    EXPECT_EQ(registry.eventNameCount(), static_cast<std::size_t>(NAMES));
}

// --- subscriber routes facade ----------------------------------------------------------------------

namespace {

using ebe::SubscriberId;
using ebe::impl::SubscriberProcessFn;
using ebe::impl::Result;

Result noopProcess(void*, EventId, ebe::impl::Payload) {
    return Result::COMPLETE;
}

/// Non-null object pointer: SubscriberRegistry rejects null subscribers.
int dummyObject = 0;

/// Registers the "ping" event.
EventId registerPing(Registry& registry) {
    return registry.registerEvent("ping").value();
}

}  // namespace

TEST(RegistrySubscriberRoutes, SubscribeRequiresKnownEventAndSubscriber) {
    Registry registry;

    const auto event      = registerPing(registry);
    const auto subscriber = registry.registerSubscriber(&dummyObject, noopProcess).value();

    EXPECT_FALSE(registry.subscribe(EventId{42u}, subscriber));
    EXPECT_FALSE(registry.subscribe(event, SubscriberId{42u}));
    EXPECT_TRUE(registry.subscribe(event, subscriber));
    EXPECT_FALSE(registry.subscribe(event, subscriber));
    EXPECT_EQ(registry.subscriberCount(event), 1u);
}

TEST(RegistrySubscriberRoutes, UnsubscribeRequiresKnownEvent) {
    Registry registry;

    const auto event      = registerPing(registry);
    const auto subscriber = registry.registerSubscriber(&dummyObject, noopProcess).value();
    ASSERT_TRUE(registry.subscribe(event, subscriber));

    EXPECT_FALSE(registry.unsubscribe(EventId{42u}, subscriber));
    EXPECT_TRUE(registry.unsubscribe(event, subscriber));
    EXPECT_FALSE(registry.unsubscribe(event, subscriber));
    EXPECT_EQ(registry.subscriberCount(event), 0u);
}

TEST(RegistrySubscriberRoutes, UnregisterSubscriberDropsItsRoutes) {
    Registry registry;

    const auto event      = registerPing(registry);
    const auto subscriber = registry.registerSubscriber(&dummyObject, noopProcess).value();
    ASSERT_TRUE(registry.subscribe(event, subscriber));
    ASSERT_EQ(registry.subscriberCount(event), 1u);

    EXPECT_TRUE(registry.unregisterSubscriber(subscriber));
    EXPECT_EQ(registry.subscriberCount(event), 0u);
    EXPECT_TRUE(registry.subscribersOf(event).empty());
}

TEST(RegistrySubscriberRoutes, UnregisterEventDropsItsRoutes) {
    Registry registry;

    const auto event      = registerPing(registry);
    const auto subscriber = registry.registerSubscriber(&dummyObject, noopProcess).value();
    ASSERT_TRUE(registry.subscribe(event, subscriber));
    ASSERT_EQ(registry.subscriberCount(event), 1u);

    ASSERT_TRUE(registry.unregisterEvent(event).has_value());
    EXPECT_EQ(registry.subscriberCount(event), 0u);
    EXPECT_TRUE(registry.subscribersOf(event).empty());
}

TEST(RegistrySubscriberRoutes, SubscribersOfReturnsCopy) {
    Registry registry;

    const auto event      = registerPing(registry);
    const auto subscriber = registry.registerSubscriber(&dummyObject, noopProcess).value();
    ASSERT_TRUE(registry.subscribe(event, subscriber));

    const auto subscribers = registry.subscribersOf(event);
    ASSERT_EQ(subscribers.size(), 1u);
    EXPECT_EQ(subscribers.front().value, subscriber.value);

    ASSERT_TRUE(registry.unsubscribe(event, subscriber));
    EXPECT_EQ(subscribers.size(), 1u);
    EXPECT_TRUE(registry.subscribersOf(event).empty());
}

}  // namespace
