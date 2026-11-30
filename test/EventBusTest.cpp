#include "impl/EventBus.hpp"

#include "Nested_bfbs_generated.h"
#include "Nested_generated.h"
#include "Ping_bfbs_generated.h"
#include "Ping_generated.h"
#include "Pong_bfbs_generated.h"
#include "Pong_generated.h"

#include <flatbuffers/flatbuffers.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

using ebe::EventId;
using ebe::EventInternalId;
using ebe::ModuleId;
using ebe::impl::EventBus;
using ebe::impl::Payload;
using ebe::impl::Result;
using ebe::impl::WorkerContext;

struct Sink {
    std::vector<std::int32_t> values;
    EventId                   lastEvent{0};
};

Result onPing(void* object, EventId event, Payload payload) {
    auto* sink      = static_cast<Sink*>(object);
    sink->lastEvent = event;

    flatbuffers::Verifier verifier(payload.data, payload.size);
    if (not verifier.VerifyBuffer<ebe::test::Ping>("PING")) {
        return Result::REJECTED;
    }

    sink->values.push_back(flatbuffers::GetRoot<ebe::test::Ping>(payload.data)->value());
    return Result::COMPLETE;
}

flatbuffers::DetachedBuffer makePing(std::int32_t value) {
    flatbuffers::FlatBufferBuilder builder;
    ebe::test::FinishPingBuffer(builder, ebe::test::CreatePing(builder, value));
    return builder.Release();
}

flatbuffers::DetachedBuffer makePong(std::int32_t value) {
    flatbuffers::FlatBufferBuilder builder;
    ebe::test::FinishPongBuffer(builder, ebe::test::CreatePong(builder, value));
    return builder.Release();
}

std::span<const std::uint8_t> pingBinarySchema() {
    return {ebe::test::PingBinarySchema::data(), ebe::test::PingBinarySchema::size()};
}

std::span<const std::uint8_t> pongBinarySchema() {
    return {ebe::test::PongBinarySchema::data(), ebe::test::PongBinarySchema::size()};
}

/// Builds a payload with a string, a vector of tables and a vector of scalars.
flatbuffers::DetachedBuffer makeNested() {
    flatbuffers::FlatBufferBuilder builder;

    const auto label = builder.CreateString("root");

    std::vector<flatbuffers::Offset<ebe::test::Item>> items;
    items.push_back(ebe::test::CreateItemDirect(builder, "first", 1));
    items.push_back(ebe::test::CreateItemDirect(builder, "second", 2));
    const auto itemsVector = builder.CreateVector(items);

    const std::vector<std::int32_t> values{1, 2, 3};
    const auto                      valuesVector = builder.CreateVector(values);

    ebe::test::FinishNestedBuffer(builder,
                                  ebe::test::CreateNested(builder, label, itemsVector, valuesVector));
    return builder.Release();
}

Payload asPayload(const flatbuffers::DetachedBuffer& buffer) {
    return Payload{buffer.data(), static_cast<std::uint32_t>(buffer.size())};
}

/// Records the raw payload bytes, so the tests can exercise both payload storage paths without a schema.
struct ByteSink {
    std::vector<std::uint8_t> bytes;
};

Result onBytes(void* object, EventId event, Payload payload) {
    static_cast<void>(event);
    auto* sink = static_cast<ByteSink*>(object);
    if (payload.size == 0) {
        sink->bytes.clear();
    } else {
        sink->bytes.assign(payload.data, payload.data + payload.size);
    }
    return Result::COMPLETE;
}

/// Rejects every payload, so the tests can exercise the rejected-subscriber path with a valid payload.
Result onReject(void* object, EventId event, Payload payload) {
    static_cast<void>(object);
    static_cast<void>(event);
    static_cast<void>(payload);
    return Result::REJECTED;
}

/// Registers a module and the Ping event in it.
struct Fixture {
    EventBus bus;
    ModuleId module{0};
    EventId  event{0};

    Fixture() {
        const auto moduleName = bus.internString("test").value();
        module                = bus.registerModule(moduleName).value();
        const auto eventName  = bus.internString("Ping").value();
        event                 = bus.registerEvent(module, eventName, EventInternalId{1}).value();
    }
};

/// Registers `name` as a string and then as an event in the default module.
[[nodiscard]] EventId registerNamedEvent(EventBus& bus, std::string_view name) {
    const auto stringId = bus.internString(name);
    return bus.registerEvent(bus.defaultModule(), *stringId, bus.defaultInternalId()).value();
}

}  // namespace

TEST(EventBus, RegistersModuleAndEvent) {
    EventBus bus;

    const auto moduleName = bus.internString("test");
    ASSERT_TRUE(moduleName.has_value());
    EXPECT_EQ(bus.stringCount(), 1u);

    const auto module = bus.registerModule(*moduleName);
    ASSERT_TRUE(module.has_value());
    EXPECT_EQ(bus.moduleCount(), 1u);

    const auto eventName = bus.internString("Ping");
    ASSERT_TRUE(eventName.has_value());
    EXPECT_EQ(bus.stringCount(), 2u);

    const auto event = bus.registerEvent(*module, *eventName, EventInternalId{7});
    ASSERT_TRUE(event.has_value());
    EXPECT_EQ(bus.eventCount(), 1u);
    EXPECT_TRUE(bus.hasEvent(*event));

    const auto foundModule = bus.findModule(*moduleName);
    ASSERT_TRUE(foundModule.has_value());
    EXPECT_EQ(foundModule->value, module->value);

    const auto foundEvent = bus.findEvent(*module, *eventName, EventInternalId{7});
    ASSERT_TRUE(foundEvent.has_value());
    EXPECT_EQ(foundEvent->value, event->value);

    const auto descriptor = bus.describe(*event);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->id.value, event->value);
    EXPECT_EQ(descriptor->moduleId.value, module->value);
    EXPECT_EQ(descriptor->name.value, eventName->value);
    EXPECT_EQ(descriptor->internalId.value, 7u);
    EXPECT_FALSE(descriptor->schemaId.has_value());
}

TEST(EventBus, RejectsDuplicateModule) {
    EventBus bus;

    const auto name = bus.internString("test").value();
    ASSERT_TRUE(bus.registerModule(name).has_value());
    EXPECT_FALSE(bus.registerModule(name).has_value());
    EXPECT_EQ(bus.moduleCount(), 1u);
}

TEST(EventBus, RejectsDuplicateEventTriple) {
    Fixture fixture;

    const auto name = fixture.bus.findString("Ping").value();
    EXPECT_FALSE(fixture.bus.registerEvent(fixture.module, name, EventInternalId{1}).has_value());
    EXPECT_EQ(fixture.bus.eventCount(), 1u);
}

TEST(EventBus, AllowsSameNameWithDifferentInternalId) {
    EventBus bus;

    const auto moduleName = bus.internString("test").value();
    const auto module     = bus.registerModule(moduleName).value();
    const auto eventName  = bus.internString("Ping").value();
    const auto first      = bus.registerEvent(module, eventName, EventInternalId{1});
    const auto second     = bus.registerEvent(module, eventName, EventInternalId{2});

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->value, second->value);
    EXPECT_EQ(bus.eventCount(), 2u);
}

TEST(EventBus, UnregisterModuleSucceedsEvenWhileEventExists) {
    Fixture fixture;

    // Modules no longer track their event count: unregistering a module is independent of the
    // events registered in it.
    EXPECT_TRUE(fixture.bus.unregisterModule(fixture.module).has_value());
    EXPECT_EQ(fixture.bus.moduleCount(), 0u);
    EXPECT_TRUE(fixture.bus.unregisterEvent(fixture.event));
}

TEST(EventBus, ListsEventNamesPerModule) {
    EventBus bus;

    const auto moduleName = bus.internString("test").value();
    const auto module     = bus.registerModule(moduleName).value();
    const auto pingName   = bus.internString("Ping").value();
    const auto pongName   = bus.internString("Pong").value();

    ASSERT_TRUE(bus.registerEvent(module, pingName, EventInternalId{1}).has_value());
    ASSERT_TRUE(bus.registerEvent(module, pongName, EventInternalId{2}).has_value());

    const auto names = bus.eventNames(module);
    ASSERT_EQ(names.size(), 2u);
    EXPECT_NE(std::find(names.begin(), names.end(), pingName), names.end());
    EXPECT_NE(std::find(names.begin(), names.end(), pongName), names.end());
}

TEST(EventBus, RegistersSchemaByModuleAndName) {
    EventBus bus;

    const auto name   = bus.internString("Ping").value();
    const auto schema = bus.registerSchema(bus.defaultModule(), name, pingBinarySchema());
    ASSERT_TRUE(schema.has_value());
    EXPECT_EQ(bus.schemaCount(), 1u);

    const auto descriptor = bus.describeSchema(*schema);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->moduleId, bus.defaultModule());
    EXPECT_EQ(descriptor->name, name);
    EXPECT_NE(descriptor->binarySchema, nullptr);

    // Duplicate (module, name) is rejected.
    EXPECT_FALSE(bus.registerSchema(bus.defaultModule(), name, pingBinarySchema()).has_value());
    EXPECT_EQ(bus.schemaCount(), 1u);

    // A different name is a distinct schema.
    const auto otherName = bus.internString("Pong").value();
    const auto other     = bus.registerSchema(bus.defaultModule(), otherName, pongBinarySchema());
    ASSERT_TRUE(other.has_value());
    EXPECT_NE(*other, *schema);
    EXPECT_EQ(bus.schemaCount(), 2u);

    EXPECT_TRUE(bus.unregisterSchema(*schema));
    EXPECT_EQ(bus.schemaCount(), 1u);
}

TEST(EventBus, ComparesSchemasByContent) {
    EventBus bus;

    const auto pingName  = bus.internString("Ping").value();
    const auto aliasName = bus.internString("PingAlias").value();
    const auto pongName  = bus.internString("Pong").value();

    const auto ping      = bus.registerSchema(bus.defaultModule(), pingName, pingBinarySchema()).value();
    const auto pingAlias = bus.registerSchema(bus.defaultModule(), aliasName, pingBinarySchema()).value();
    const auto pong      = bus.registerSchema(bus.defaultModule(), pongName, pongBinarySchema()).value();

    EXPECT_NE(ping, pingAlias);
    EXPECT_EQ(bus.schemasEqual(ping, pingAlias), std::optional<bool>{true});
    EXPECT_EQ(bus.schemasEqual(ping, pong), std::optional<bool>{false});
    EXPECT_EQ(bus.schemasEqual(ping, SchemaId{42u}), std::nullopt);

    const auto fingerprint = bus.schemaFingerprint(ping);
    ASSERT_TRUE(fingerprint.has_value());

    // ping and pingAlias share the same content, so either handle may be returned.
    const auto found = bus.findSchemaByFingerprint(*fingerprint);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(bus.schemasEqual(*found, ping), std::optional<bool>{true});
}

TEST(EventBus, SchemaIsNotAttachedToEvent) {
    EventBus bus;

    const auto schemaName = bus.internString("Ping").value();
    const auto schema     = bus.registerSchema(bus.defaultModule(), schemaName, pingBinarySchema()).value();
    const auto name       = bus.internString("Ping").value();
    const auto event      = bus.registerEvent(bus.defaultModule(), name, bus.defaultInternalId());
    ASSERT_TRUE(event.has_value());
    EXPECT_FALSE(bus.describe(*event)->schemaId.has_value());
    EXPECT_TRUE(bus.containsSchema(schema));
}

TEST(EventBus, RegistersSchemaAndEventSeparately) {
    EventBus bus;

    const auto schemaName = bus.internString("Ping").value();
    const auto schema     = bus.registerSchema(bus.defaultModule(), schemaName, pingBinarySchema());
    ASSERT_TRUE(schema.has_value());

    const auto name = bus.internString("Ping");
    ASSERT_TRUE(name.has_value());

    const auto event = bus.registerEvent(bus.defaultModule(), *name, bus.defaultInternalId());
    ASSERT_TRUE(event.has_value());
    EXPECT_EQ(bus.schemaCount(), 1u);
    EXPECT_TRUE(bus.containsSchema(*schema));
}

TEST(EventBus, RegisterEventWithEmptyNameFails) {
    EventBus bus;

    EXPECT_FALSE(bus.internString("").has_value());
    EXPECT_FALSE(bus.registerEvent(bus.defaultModule(), StringId{42u}, bus.defaultInternalId()).has_value());
    EXPECT_EQ(bus.eventCount(), 0u);
}

TEST(EventBus, SubscribesAndPublishes) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing);
    ASSERT_TRUE(subscriber.has_value());
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, *subscriber));
    EXPECT_EQ(fixture.bus.subscriberCount(fixture.event), 1u);

    const auto buffer = makePing(42);
    const auto report = fixture.bus.publish(fixture.event, asPayload(buffer));
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 1u);
    EXPECT_EQ(report->skipped, 0u);
    EXPECT_EQ(report->rejected, 0u);
    EXPECT_TRUE(sink.values.empty());

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.processed, 1u);
    EXPECT_EQ(dispatched.rejected, 0u);
    ASSERT_EQ(sink.values.size(), 1u);
    EXPECT_EQ(sink.values.front(), 42);
    EXPECT_EQ(sink.lastEvent.value, fixture.event.value);
}

TEST(EventBus, PublishDefersDelivery) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto buffer = makePing(7);
    ASSERT_TRUE(fixture.bus.publish(fixture.event, asPayload(buffer)).has_value());
    EXPECT_TRUE(sink.values.empty());

    WorkerContext ctx;
    const auto    result = fixture.bus.executeNext(ctx);
    EXPECT_EQ(result.processed, 1u);
    ASSERT_EQ(sink.values.size(), 1u);
    EXPECT_EQ(sink.values.front(), 7);

    EXPECT_EQ(fixture.bus.executeNext(ctx).total(), 0u);
}

TEST(EventBus, PublishQueuesOneEntryPerSubscriber) {
    Fixture fixture;
    Sink    first;
    Sink    second;

    const auto firstSubscriber  = fixture.bus.registerSubscriber(&first, &onPing).value();
    const auto secondSubscriber = fixture.bus.registerSubscriber(&second, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, firstSubscriber));
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, secondSubscriber));

    const auto buffer = makePing(1);
    const auto report = fixture.bus.publish(fixture.event, asPayload(buffer));
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 2u);

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.processed, 2u);
    EXPECT_EQ(first.values.size(), 1u);
    EXPECT_EQ(second.values.size(), 1u);
}

TEST(EventBus, PublishesEmptyPayload) {
    EventBus bus;

    const auto event = registerNamedEvent(bus, "Tick");

    Sink       sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    const auto report = bus.publish(event, Payload{});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 1u);
    EXPECT_EQ(report->rejected, 0u);
}

TEST(EventBus, PublishUnknownEventReturnsNullopt) {
    EventBus bus;

    EXPECT_FALSE(bus.publish(ebe::EventId{42u}, Payload{}).has_value());
}

TEST(EventBus, ExecuteAllCountsRejectedSubscribers) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onReject).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto buffer = makePing(1);
    ASSERT_TRUE(fixture.bus.publish(fixture.event, asPayload(buffer)).has_value());

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.processed, 0u);
    EXPECT_EQ(dispatched.rejected, 1u);
    EXPECT_TRUE(sink.values.empty());
}

TEST(EventBus, UnsubscribeStopsDelivery) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));
    ASSERT_TRUE(fixture.bus.unsubscribe(fixture.event, subscriber));
    EXPECT_EQ(fixture.bus.subscriberCount(fixture.event), 0u);

    const auto buffer = makePing(3);
    const auto report = fixture.bus.publish(fixture.event, asPayload(buffer));
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 0u);

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.processed, 0u);
    EXPECT_TRUE(sink.values.empty());
}

TEST(EventBus, UnregisterEventRemovesSubscriptions) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    EXPECT_TRUE(fixture.bus.unregisterEvent(fixture.event));
    EXPECT_FALSE(fixture.bus.hasEvent(fixture.event));
    EXPECT_EQ(fixture.bus.subscriberCount(fixture.event), 0u);
    EXPECT_EQ(fixture.bus.eventCount(), 0u);
}

TEST(EventBus, UnregisterSubscriberRemovesSubscriptions) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    EXPECT_TRUE(fixture.bus.unregisterSubscriber(subscriber));
    EXPECT_FALSE(fixture.bus.hasSubscriber(subscriber));
    EXPECT_EQ(fixture.bus.subscriberCount(fixture.event), 0u);
}

/// Protocol D: unregisterSubscriber() blocks until the in-flight callback returns, so the caller may destroy
/// the subscriber's `object` as soon as it returns.
TEST(EventBus, UnregisterSubscriberWaitsForInFlightCallback) {
    EventBus   bus;
    const auto event = registerNamedEvent(bus, "Ping");

    struct BlockingSink {
        std::atomic<bool>* entered{nullptr};
        std::atomic<bool>* release{nullptr};
    };

    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    BlockingSink      sink{&entered, &release};

    const auto blockingProcess = [](void* object, ebe::EventId, Payload) -> Result {
        auto* state = static_cast<BlockingSink*>(object);
        state->entered->store(true, std::memory_order_release);
        while (not state->release->load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        return Result::COMPLETE;
    };

    const auto subscriber = bus.registerSubscriber(&sink, +blockingProcess).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    const auto ping = makePing(1);
    ASSERT_TRUE(bus.publish(event, Payload{ping.data(), static_cast<std::uint32_t>(ping.size())}).has_value());

    std::thread worker([&] {
        WorkerContext ctx;
        (void)bus.executeNext(ctx);  // enters the callback and blocks there
    });

    while (not entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    std::atomic<bool> unregisterReturned{false};
    std::thread       unregisterer([&] {
        (void)bus.unregisterSubscriber(subscriber);
        unregisterReturned.store(true, std::memory_order_release);
    });

    // unregisterSubscriber() must not return while the callback is still running.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(unregisterReturned.load(std::memory_order_acquire));

    release.store(true, std::memory_order_release);
    worker.join();
    unregisterer.join();

    EXPECT_TRUE(unregisterReturned.load(std::memory_order_acquire));
}

TEST(EventBus, RejectsDuplicateSubscription) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    EXPECT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));
    EXPECT_FALSE(fixture.bus.subscribe(fixture.event, subscriber));
}

TEST(EventBus, DeliversSmallPayloadFromInlineStorage) {
    EventBus bus;

    const auto event = registerNamedEvent(bus, "Bytes");

    ByteSink   sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onBytes).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    const std::vector<std::uint8_t> payload(16, 0xABu);
    const auto report = bus.publish(event, Payload{payload.data(), static_cast<std::uint32_t>(payload.size())});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 1u);

    const auto dispatched = bus.executeAll();
    EXPECT_EQ(dispatched.processed, 1u);
    EXPECT_EQ(sink.bytes, payload);
}

TEST(EventBus, DeliversLargePayloadFromSharedHeapBuffer) {
    EventBus bus;

    const auto event = registerNamedEvent(bus, "Bytes");

    ByteSink   first;
    ByteSink   second;
    const auto firstSubscriber  = bus.registerSubscriber(&first, &onBytes).value();
    const auto secondSubscriber = bus.registerSubscriber(&second, &onBytes).value();
    ASSERT_TRUE(bus.subscribe(event, firstSubscriber));
    ASSERT_TRUE(bus.subscribe(event, secondSubscriber));

    std::vector<std::uint8_t> payload(1024);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>(i & 0xFFu);
    }

    const auto report = bus.publish(event, Payload{payload.data(), static_cast<std::uint32_t>(payload.size())});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 2u);

    const auto dispatched = bus.executeAll();
    EXPECT_EQ(dispatched.processed, 2u);
    EXPECT_EQ(first.bytes, payload);
    EXPECT_EQ(second.bytes, payload);
}

TEST(EventBus, DeliversPayloadAtInlineCapacityBoundary) {
    EventBus bus;

    const auto event = registerNamedEvent(bus, "Bytes");

    ByteSink   sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onBytes).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    for (const std::size_t size : {std::size_t{63}, std::size_t{64}, std::size_t{65}}) {
        const std::vector<std::uint8_t> payload(size, static_cast<std::uint8_t>(size));
        ASSERT_TRUE(bus.publish(event, Payload{payload.data(), static_cast<std::uint32_t>(payload.size())}).has_value());
        WorkerContext ctx;
        ASSERT_GT(bus.executeNext(ctx).total(), 0u);
        EXPECT_EQ(sink.bytes, payload) << "size=" << size;
    }
}

TEST(EventBus, PublishesSharedPayloadWithoutCopy) {
    EventBus bus;

    const auto event = registerNamedEvent(bus, "Bytes");

    ByteSink   sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onBytes).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    const auto payload = std::make_shared<const std::vector<std::uint8_t>>(256, 0x5Au);
    const auto report  = bus.publish(event, payload);
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 1u);

    const auto dispatched = bus.executeAll();
    EXPECT_EQ(dispatched.processed, 1u);
    EXPECT_EQ(sink.bytes, *payload);
}

TEST(EventBus, UnregisterSubscriberRejectsQueuedEntries) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto buffer = makePing(5);
    ASSERT_TRUE(fixture.bus.publish(fixture.event, asPayload(buffer)).has_value());

    // The entry is already queued. Unregistering discards the mailbox, so the dead subscriber is
    // never invoked.
    ASSERT_TRUE(fixture.bus.unregisterSubscriber(subscriber));

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.processed, 0u);
    EXPECT_EQ(dispatched.rejected, 0u);
    EXPECT_TRUE(sink.values.empty());
}

TEST(EventBus, SubscriptionChangesReflectedInCount) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));
    EXPECT_EQ(fixture.bus.subscriberCount(fixture.event), 1u);

    ASSERT_TRUE(fixture.bus.unsubscribe(fixture.event, subscriber));
    EXPECT_EQ(fixture.bus.subscriberCount(fixture.event), 0u);

    const auto buffer = makePing(1);
    const auto report = fixture.bus.publish(fixture.event, asPayload(buffer));
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 0u);
}

TEST(EventBus, AcceptsNestedPayload) {
    EventBus bus;

    const auto event = registerNamedEvent(bus, "Nested");

    ByteSink   sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onBytes).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    const auto buffer = makeNested();
    const auto report = bus.publish(event, asPayload(buffer));
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 1u);
    EXPECT_EQ(report->rejected, 0u);

    const auto dispatched = bus.executeAll();
    EXPECT_EQ(dispatched.processed, 1u);
}

TEST(EventBus, RejectsNullPayloadWithNonZeroSize) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto report = fixture.bus.publish(fixture.event, Payload{nullptr, 4u});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 0u);
    EXPECT_EQ(report->rejected, 1u);
}

TEST(EventBus, OneShotUnsubscribeRemovesRoute) {
    Fixture fixture;
    Sink    sink;

    const auto process = +[](void* object, EventId event, Payload payload) -> Result {
        static_cast<void>(onPing(object, event, payload));
        return Result::UNSUBSCRIBE;
    };

    const auto subscriber = fixture.bus.registerSubscriber(&sink, process).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto buffer = makePing(9);
    ASSERT_TRUE(fixture.bus.publish(fixture.event, asPayload(buffer)).has_value());

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.processed, 0u);
    EXPECT_EQ(dispatched.unsubscribed, 1u);
    EXPECT_EQ(fixture.bus.subscriberCount(fixture.event), 0u);
    ASSERT_EQ(sink.values.size(), 1u);
    EXPECT_EQ(sink.values.front(), 9);

    // The route is gone: a second publish queues nothing.
    const auto second = fixture.bus.publish(fixture.event, asPayload(buffer));
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(second->queued, 0u);
}

TEST(EventBus, OneShotDropsQueuedEventsOfSameRoute) {
    Fixture fixture;
    Sink    sink;

    const auto process = +[](void* object, EventId event, Payload payload) -> Result {
        static_cast<void>(onPing(object, event, payload));
        return Result::UNSUBSCRIBE;
    };

    const auto subscriber = fixture.bus.registerSubscriber(&sink, process).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto buffer = makePing(1);
    ASSERT_TRUE(fixture.bus.publish(fixture.event, asPayload(buffer)).has_value());
    ASSERT_TRUE(fixture.bus.publish(fixture.event, asPayload(buffer)).has_value());

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.unsubscribed, 1u);
    EXPECT_EQ(dispatched.skipped, 1u);
    EXPECT_EQ(sink.values.size(), 1u);
}

TEST(EventBus, PerSubscriberFifoOrder) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    for (int i = 1; i <= 5; ++i) {
        const auto buffer = makePing(i);
        ASSERT_TRUE(fixture.bus.publish(fixture.event, asPayload(buffer)).has_value());
    }

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.processed, 5u);
    ASSERT_EQ(sink.values.size(), 5u);
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(sink.values[static_cast<std::size_t>(i)], i + 1);
    }
}

TEST(EventBus, EachSubscriberHasItsOwnMailbox) {
    Fixture fixture;
    Sink    first;
    Sink    second;

    const auto a = fixture.bus.registerSubscriber(&first, &onPing).value();
    const auto b = fixture.bus.registerSubscriber(&second, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, a));
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, b));

    const auto buffer = makePing(3);
    ASSERT_TRUE(fixture.bus.publish(fixture.event, asPayload(buffer)).has_value());

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.processed, 2u);
    EXPECT_EQ(first.values.size(), 1u);
    EXPECT_EQ(second.values.size(), 1u);
}

