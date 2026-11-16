#include "impl/EventBus.hpp"

#include "Ping_generated.h"
#include "Pong_generated.h"
#include "Nested_generated.h"

#include <flatbuffers/flatbuffers.h>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

namespace {

using ebe::EventId;
using ebe::SchemaId;
using ebe::impl::EventBus;
using ebe::impl::Payload;
using ebe::impl::Result;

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

/// Registers the Ping schema and the Ping event.
struct Fixture {
    EventBus bus;
    SchemaId schema{0};
    EventId  event{0};

    Fixture() {
        schema = bus.registerSchema("Ping", 1u, "PING").value();
        event  = bus.registerEvent("Ping", schema).value();
    }
};

}  // namespace

TEST(EventBus, RegistersEventNames) {
    EventBus bus;

    const auto name = bus.registerEventName("Ping");
    ASSERT_TRUE(name.has_value());
    EXPECT_EQ(bus.eventNameCount(), 1u);
    ASSERT_TRUE(bus.findEventName("Ping").has_value());
    EXPECT_EQ(bus.findEventName("Ping")->value, name->value);
}

TEST(EventBus, RegistersSchemaAndEvent) {
    Fixture fixture;

    EXPECT_EQ(fixture.bus.schemaCount(), 1u);
    EXPECT_EQ(fixture.bus.eventCount(), 1u);
    EXPECT_TRUE(fixture.bus.hasEvent(fixture.event));

    const auto descriptor = fixture.bus.describe(fixture.event);
    ASSERT_TRUE(descriptor.has_value());
    EXPECT_EQ(descriptor->nameId, *fixture.bus.findEventName("Ping"));
    ASSERT_TRUE(descriptor->schemaId.has_value());
    EXPECT_EQ(descriptor->schemaId->value, fixture.schema.value);

    const auto found = fixture.bus.findEvent("Ping");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value, fixture.event.value);
}

TEST(EventBus, RejectsDuplicateEvent) {
    Fixture fixture;

    EXPECT_FALSE(fixture.bus.registerEvent("Ping", fixture.schema).has_value());
    EXPECT_EQ(fixture.bus.eventCount(), 1u);
}

TEST(EventBus, RejectsSameEventNameTwice) {
    EventBus bus;

    const auto first  = bus.registerEvent("Ping");
    const auto second = bus.registerEvent("Ping");
    ASSERT_TRUE(first.has_value());
    EXPECT_FALSE(second.has_value());
    EXPECT_EQ(bus.eventCount(), 1u);
    EXPECT_EQ(bus.eventNameCount(), 1u);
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
    EXPECT_EQ(report->dropped, 0u);
    EXPECT_EQ(report->rejected, 0u);
    EXPECT_TRUE(sink.values.empty());

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.completed, 1u);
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
    EXPECT_EQ(fixture.bus.pendingCount(), 1u);

    const auto result = fixture.bus.executeNext();
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(*result, Result::COMPLETE);
    ASSERT_EQ(sink.values.size(), 1u);
    EXPECT_EQ(sink.values.front(), 7);
    EXPECT_EQ(fixture.bus.pendingCount(), 0u);

    EXPECT_FALSE(fixture.bus.executeNext().has_value());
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
    EXPECT_EQ(fixture.bus.pendingCount(), 2u);

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.completed, 2u);
    EXPECT_EQ(first.values.size(), 1u);
    EXPECT_EQ(second.values.size(), 1u);
}

TEST(EventBus, RejectsEmptyPayloadForSchemaEvent) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto report = fixture.bus.publish(fixture.event, Payload{});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 0u);
    EXPECT_EQ(report->rejected, 1u);
    EXPECT_EQ(fixture.bus.pendingCount(), 0u);
}

TEST(EventBus, PublishesSchemaLessEventWithEmptyPayload) {
    EventBus bus;

    const auto event = bus.registerEvent("Tick").value();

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

    // A valid Ping payload reaches the subscriber, which rejects it.
    const auto buffer = makePing(1);
    ASSERT_TRUE(fixture.bus.publish(fixture.event, asPayload(buffer)).has_value());

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.completed, 0u);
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
    EXPECT_EQ(dispatched.completed, 0u);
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
    const auto event = bus.registerEvent("Ping").value();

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
        (void)bus.executeNext();  // enters the callback and blocks there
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

    const auto event = bus.registerEvent("Bytes").value();

    ByteSink   sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onBytes).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    const std::vector<std::uint8_t> payload(16, 0xABu);
    const auto report = bus.publish(event, Payload{payload.data(), static_cast<std::uint32_t>(payload.size())});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 1u);

    const auto dispatched = bus.executeAll();
    EXPECT_EQ(dispatched.completed, 1u);
    EXPECT_EQ(sink.bytes, payload);
}

TEST(EventBus, DeliversLargePayloadFromSharedHeapBuffer) {
    EventBus bus;

    const auto event = bus.registerEvent("Bytes").value();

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
    EXPECT_EQ(dispatched.completed, 2u);
    EXPECT_EQ(first.bytes, payload);
    EXPECT_EQ(second.bytes, payload);
}

TEST(EventBus, DeliversPayloadAtInlineCapacityBoundary) {
    EventBus bus;

    const auto event = bus.registerEvent("Bytes").value();

    ByteSink   sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onBytes).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    for (const std::size_t size : {std::size_t{63}, std::size_t{64}, std::size_t{65}}) {
        const std::vector<std::uint8_t> payload(size, static_cast<std::uint8_t>(size));
        ASSERT_TRUE(bus.publish(event, Payload{payload.data(), static_cast<std::uint32_t>(payload.size())}).has_value());
        ASSERT_TRUE(bus.executeNext().has_value());
        EXPECT_EQ(sink.bytes, payload) << "size=" << size;
    }
}


TEST(EventBus, PublishesSharedPayloadWithoutCopy) {
    EventBus bus;

    const auto event = bus.registerEvent("Bytes").value();

    ByteSink   sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onBytes).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    const auto payload = std::make_shared<const std::vector<std::uint8_t>>(256, 0x5Au);
    const auto report  = bus.publish(event, payload);
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 1u);

    const auto dispatched = bus.executeAll();
    EXPECT_EQ(dispatched.completed, 1u);
    EXPECT_EQ(sink.bytes, *payload);
}


TEST(EventBus, UnregisterSubscriberRejectsQueuedEntries) {
    Fixture fixture;
    Sink    sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto buffer = makePing(5);
    ASSERT_TRUE(fixture.bus.publish(fixture.event, asPayload(buffer)).has_value());

    // The entry is already queued. Unregistering must make it rejected instead of invoking a dead subscriber.
    ASSERT_TRUE(fixture.bus.unregisterSubscriber(subscriber));

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.completed, 0u);
    EXPECT_EQ(dispatched.rejected, 1u);
    EXPECT_TRUE(sink.values.empty());
}

TEST(EventBus, SnapshotReflectsSubscriptionChanges) {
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

namespace {

/// Registers the Ping schema together with its embedded binary schema and the Ping event.
struct BinarySchemaFixture {
    EventBus bus;
    SchemaId schema{0};
    EventId  event{0};

    BinarySchemaFixture() {
        schema = bus.registerSchema("Ping",
                                    1u,
                                    "PING",
                                    ebe::test::Ping::BinarySchema::data(),
                                    ebe::test::Ping::BinarySchema::size())
                     .value();
        event = bus.registerEvent("Ping", schema).value();
    }
};

/// A buffer that carries the PING file identifier but whose root offset points far beyond the buffer, so only
/// the binary schema check can reject it.
std::vector<std::uint8_t> makeCorruptPing() {
    std::vector<std::uint8_t> payload(16, 0u);
    payload[0] = 0xFF;
    payload[1] = 0xFF;
    payload[2] = 0xFF;
    payload[3] = 0x7F;
    payload[4] = 'P';
    payload[5] = 'I';
    payload[6] = 'N';
    payload[7] = 'G';
    return payload;
}

}  // namespace

TEST(EventBus, AcceptsPayloadMatchingBinarySchema) {
    BinarySchemaFixture fixture;
    Sink                sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto buffer = makePing(42);
    const auto report = fixture.bus.publish(fixture.event, asPayload(buffer));
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 1u);
    EXPECT_EQ(report->rejected, 0u);

    const auto dispatched = fixture.bus.executeAll();
    EXPECT_EQ(dispatched.completed, 1u);
    ASSERT_EQ(sink.values.size(), 1u);
    EXPECT_EQ(sink.values.front(), 42);
}

TEST(EventBus, RejectsPayloadWithWrongFileIdentifier) {
    BinarySchemaFixture fixture;
    Sink                sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto buffer = makePong(7);
    const auto report = fixture.bus.publish(fixture.event, asPayload(buffer));
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 0u);
    EXPECT_EQ(report->rejected, 1u);
    EXPECT_EQ(fixture.bus.pendingCount(), 0u);
}

TEST(EventBus, RejectsPayloadThatFailsBinarySchemaVerification) {
    BinarySchemaFixture fixture;
    Sink                sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto payload = makeCorruptPing();
    const auto report =
        fixture.bus.publish(fixture.event, Payload{payload.data(), static_cast<std::uint32_t>(payload.size())});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 0u);
    EXPECT_EQ(report->rejected, 1u);
    EXPECT_EQ(fixture.bus.pendingCount(), 0u);
}

TEST(EventBus, RejectsSharedPayloadThatFailsBinarySchemaVerification) {
    BinarySchemaFixture fixture;
    Sink                sink;

    const auto subscriber = fixture.bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(fixture.bus.subscribe(fixture.event, subscriber));

    const auto payload = std::make_shared<const std::vector<std::uint8_t>>(16, 0u);
    const auto report  = fixture.bus.publish(fixture.event, payload);
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 0u);
    EXPECT_EQ(report->rejected, 1u);
    EXPECT_EQ(fixture.bus.pendingCount(), 0u);
}

TEST(EventBus, RejectsInvalidBinarySchemaAtRegistration) {
    EventBus bus;

    const std::uint8_t garbage[8] = {};
    EXPECT_FALSE(bus.registerSchema("Ping", 1u, "PING", garbage, sizeof(garbage)).has_value());
    EXPECT_EQ(bus.schemaCount(), 0u);
}

TEST(EventBus, RejectsConflictingBinarySchemaForReusedSchema) {
    EventBus bus;

    // Same (name, version, file identifier) but a different layout: the second registration must not silently
    // reuse the first schema.
    ASSERT_TRUE(bus.registerSchema("Ping",
                                   1u,
                                   "PING",
                                   ebe::test::Ping::BinarySchema::data(),
                                   ebe::test::Ping::BinarySchema::size())
                    .has_value());

    EXPECT_FALSE(bus.registerEvent("Pong",
                                   "Ping",
                                   1u,
                                   "PING",
                                   ebe::test::Pong::BinarySchema::data(),
                                   ebe::test::Pong::BinarySchema::size())
                     .has_value());
}

TEST(EventBus, UpgradesSchemaWithBinarySchema) {
    EventBus bus;

    const auto schema = bus.registerSchema("Ping", 1u, "PING").value();
    const auto event  = bus.registerEvent("Ping", schema).value();

    // Attaching a binary schema to an already registered (name, version) pair is allowed.
    ASSERT_TRUE(bus.registerEvent("Ping2",
                                  "Ping",
                                  1u,
                                  "PING",
                                  ebe::test::Ping::BinarySchema::data(),
                                  ebe::test::Ping::BinarySchema::size())
                    .has_value());

    Sink       sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onPing).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    // The original event now verifies against the attached binary schema.
    const auto payload = makeCorruptPing();
    const auto report  = bus.publish(event, Payload{payload.data(), static_cast<std::uint32_t>(payload.size())});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 0u);
    EXPECT_EQ(report->rejected, 1u);
}

TEST(EventBus, AcceptsNestedPayloadWithStringsAndVectors) {
    EventBus bus;

    const auto schema = bus.registerSchema("Nested",
                                           1u,
                                           "NEST",
                                           ebe::test::Nested::BinarySchema::data(),
                                           ebe::test::Nested::BinarySchema::size())
                            .value();
    const auto event = bus.registerEvent("Nested", schema).value();

    ByteSink   sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onBytes).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    const auto buffer = makeNested();
    const auto report = bus.publish(event, asPayload(buffer));
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 1u);
    EXPECT_EQ(report->rejected, 0u);

    const auto dispatched = bus.executeAll();
    EXPECT_EQ(dispatched.completed, 1u);
}

TEST(EventBus, RejectsTruncatedNestedPayload) {
    EventBus bus;

    const auto schema = bus.registerSchema("Nested",
                                           1u,
                                           "NEST",
                                           ebe::test::Nested::BinarySchema::data(),
                                           ebe::test::Nested::BinarySchema::size())
                            .value();
    const auto event = bus.registerEvent("Nested", schema).value();

    ByteSink   sink;
    const auto subscriber = bus.registerSubscriber(&sink, &onBytes).value();
    ASSERT_TRUE(bus.subscribe(event, subscriber));

    // Keep the file identifier but drop the rest: the offsets now point past the end of the buffer.
    const auto buffer = makeNested();
    const auto report = bus.publish(event, Payload{buffer.data(), 8u});
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->queued, 0u);
    EXPECT_EQ(report->rejected, 1u);
    EXPECT_EQ(bus.pendingCount(), 0u);
}

