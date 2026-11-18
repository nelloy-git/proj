#include "ebe_c_api.h"

#include "Ping_bfbs_generated.h"
#include "Ping_generated.h"
#include "Pong_bfbs_generated.h"
#include "Pong_generated.h"

#include <flatbuffers/flatbuffers.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

namespace {

/// Subscriber implemented against the C ABI only: no ebe:: types, no STL on the boundary.
struct PingSink {
    std::vector<std::int32_t> values;
    ebe_event_id              lastEvent{0};
};

ebe_result EBE_CALL onPing(void* user, ebe_event_id event, ebe_buffer payload) {
    auto* sink      = static_cast<PingSink*>(user);
    sink->lastEvent = event;

    flatbuffers::Verifier verifier(payload.data, static_cast<std::size_t>(payload.size));
    if (not verifier.VerifyBuffer<ebe::test::Ping>("PING")) {
        return 99;  // Outside the EBE_RESULT_* range: the host must count it as rejected.
    }

    sink->values.push_back(flatbuffers::GetRoot<ebe::test::Ping>(payload.data)->value());
    return EBE_RESULT_COMPLETE;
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

ebe_buffer asBuffer(const flatbuffers::DetachedBuffer& buffer) {
    return ebe_buffer{buffer.data(), static_cast<std::uint64_t>(buffer.size())};
}

/// Builds the schema description for a generated type.
ebe_schema_info schemaInfo(const char* name, const uint8_t* binarySchema, std::uint64_t binarySchemaSize) {
    ebe_schema_info info{};
    info.name               = name;
    info.binary_schema      = binarySchema;
    info.binary_schema_size = binarySchemaSize;
    return info;
}

ebe_schema_info makePingInfo(const char* name = "Ping") {
    return schemaInfo(name, ebe::test::PingBinarySchema::data(), ebe::test::PingBinarySchema::size());
}

ebe_schema_info makePongInfo(const char* name = "Pong") {
    return schemaInfo(name, ebe::test::PongBinarySchema::data(), ebe::test::PongBinarySchema::size());
}

/// Owns a bus for the duration of a test.
class BusHandle {
public:
    BusHandle() : bus_{ebe_bus_create()} { }

    ~BusHandle() {
        ebe_bus_destroy(bus_);
    }

    BusHandle(const BusHandle&)            = delete;
    BusHandle& operator=(const BusHandle&) = delete;

    [[nodiscard]] ebe_bus* get() const {
        return bus_;
    }

private:
    ebe_bus* bus_;
};

/// Registers the Ping schema and the Ping event.
struct Fixture {
    BusHandle     bus;
    ebe_schema_id schema{0};
    ebe_event_id  event{0};

    Fixture() {
        const auto info = makePingInfo();
        EXPECT_EQ(ebe_register_schema(bus.get(), &info, &schema), EBE_STATUS_OK);
        EXPECT_EQ(ebe_register_event(bus.get(), "Ping", schema, &event), EBE_STATUS_OK);
    }
};

}  // namespace

TEST(CApi, ReportsAbiVersion) {
    EXPECT_EQ(ebe_abi_version(), EBE_ABI_VERSION);
}

TEST(CApi, CreatesAndDestroysBus) {
    ebe_bus* bus = ebe_bus_create();
    ASSERT_NE(bus, nullptr);
    ebe_bus_destroy(bus);
}

TEST(CApi, RejectsNullArguments) {
    ebe_event_name_id     name       = 0;
    ebe_schema_id         schema     = 0;
    ebe_event_id          event      = 0;
    ebe_subscriber_id     subscriber = 0;
    ebe_dispatch_report   report{};
    ebe_event_descriptor  descriptor{};
    uint32_t              present = 0;
    uint64_t              count   = 0;

    EXPECT_EQ(ebe_register_event_name(nullptr, "Ping", &name), EBE_STATUS_INVALID_ARGUMENT);
    const auto pingInfo = makePingInfo();
    EXPECT_EQ(ebe_register_schema(nullptr, &pingInfo, &schema), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_register_event(nullptr, "Ping", EBE_SCHEMA_NONE, &event), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_register_subscriber(nullptr, &onPing, nullptr, &subscriber), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_subscribe(nullptr, 1, 1), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_unsubscribe(nullptr, 1, 1), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_publish(nullptr, 1, ebe_buffer{}, &report), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_describe_event(nullptr, 1, &descriptor), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_has_event(nullptr, 1, &present), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_has_subscriber(nullptr, 1, &present), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_subscriber_count(nullptr, 1, &count), EBE_STATUS_INVALID_ARGUMENT);

    ebe_result result = EBE_RESULT_COMPLETE;
    EXPECT_EQ(ebe_execute_next(nullptr, &result), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_execute_all(nullptr, &report), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_pending_count(nullptr, &count), EBE_STATUS_INVALID_ARGUMENT);
}

TEST(CApi, RegistersSchemaAndEvent) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    ebe_schema_id schema = 0;
    const auto    info   = makePingInfo();
    ASSERT_EQ(ebe_register_schema(bus.get(), &info, &schema), EBE_STATUS_OK);
    EXPECT_NE(schema, 0u);

    ebe_event_id event = 0;
    ASSERT_EQ(ebe_register_event(bus.get(), "Ping", schema, &event), EBE_STATUS_OK);
    EXPECT_NE(event, 0u);

    uint32_t present = 0;
    ASSERT_EQ(ebe_has_event(bus.get(), event, &present), EBE_STATUS_OK);
    EXPECT_EQ(present, 1u);

    ebe_event_descriptor descriptor{};
    ASSERT_EQ(ebe_describe_event(bus.get(), event, &descriptor), EBE_STATUS_OK);
    EXPECT_EQ(descriptor.id, event);
    // Events no longer carry a schema: schema validation was removed from the bus.
    EXPECT_EQ(descriptor.schema, EBE_SCHEMA_NONE);

    ebe_event_id found = 0;
    ASSERT_EQ(ebe_find_event(bus.get(), "Ping", &found), EBE_STATUS_OK);
    EXPECT_EQ(found, event);

    uint64_t count = 0;
    ASSERT_EQ(ebe_event_count(bus.get(), &count), EBE_STATUS_OK);
    EXPECT_EQ(count, 1u);
    ASSERT_EQ(ebe_schema_count(bus.get(), &count), EBE_STATUS_OK);
    EXPECT_EQ(count, 1u);
}

TEST(CApi, RegistersEventWithSchemaInOneCall) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    ebe_event_id event = 0;
    const auto   info  = makePingInfo();
    ASSERT_EQ(ebe_register_event_with_schema(bus.get(), "Ping", &info, &event), EBE_STATUS_OK);
    EXPECT_NE(event, 0u);

    ebe_event_descriptor descriptor{};
    ASSERT_EQ(ebe_describe_event(bus.get(), event, &descriptor), EBE_STATUS_OK);
    // Events no longer carry a schema: schema validation was removed from the bus.
    EXPECT_EQ(descriptor.schema, EBE_SCHEMA_NONE);
}

TEST(CApi, RejectsDuplicateEvent) {
    Fixture fixture;

    ebe_event_id duplicate = 0;
    EXPECT_EQ(ebe_register_event(fixture.bus.get(), "Ping", fixture.schema, &duplicate),
              EBE_STATUS_ALREADY_EXISTS);
}

TEST(CApi, RejectsDuplicateEventName) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    ebe_event_name_id name = 0;
    ASSERT_EQ(ebe_register_event_name(bus.get(), "Ping", &name), EBE_STATUS_OK);

    ebe_event_name_id duplicate = 0;
    EXPECT_EQ(ebe_register_event_name(bus.get(), "Ping", &duplicate), EBE_STATUS_ALREADY_EXISTS);

    uint64_t count = 0;
    ASSERT_EQ(ebe_event_name_count(bus.get(), &count), EBE_STATUS_OK);
    EXPECT_EQ(count, 1u);
}

TEST(CApi, RejectsDuplicateSchema) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    ebe_schema_id schema = 0;
    const auto    info   = makePingInfo();
    ASSERT_EQ(ebe_register_schema(bus.get(), &info, &schema), EBE_STATUS_OK);

    ebe_schema_id duplicate = 0;
    EXPECT_EQ(ebe_register_schema(bus.get(), &info, &duplicate), EBE_STATUS_ALREADY_EXISTS);

    ebe_schema_id found = 0;
    ASSERT_EQ(ebe_find_schema(bus.get(), "Ping", &found), EBE_STATUS_OK);
    EXPECT_EQ(found, schema);

    uint64_t count = 0;
    ASSERT_EQ(ebe_schema_count(bus.get(), &count), EBE_STATUS_OK);
    EXPECT_EQ(count, 1u);
}

TEST(CApi, ReusesRegisteredSchemaForAnotherEvent) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    const auto info = makePingInfo();

    ebe_event_id ping = 0;
    ASSERT_EQ(ebe_register_event_with_schema(bus.get(), "Ping", &info, &ping), EBE_STATUS_OK);

    ebe_event_id pong = 0;
    ASSERT_EQ(ebe_register_event_with_schema(bus.get(), "Pong", &info, &pong), EBE_STATUS_OK);

    uint64_t count = 0;
    ASSERT_EQ(ebe_schema_count(bus.get(), &count), EBE_STATUS_OK);
    EXPECT_EQ(count, 1u);
}

TEST(CApi, RegistersSubscribesAndPublishes) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    EXPECT_NE(subscriber, 0u);
    ASSERT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);

    uint64_t count = 0;
    ASSERT_EQ(ebe_subscriber_count(fixture.bus.get(), fixture.event, &count), EBE_STATUS_OK);
    EXPECT_EQ(count, 1u);

    const auto          buffer = makePing(42);
    ebe_dispatch_report published{};
    ASSERT_EQ(ebe_publish(fixture.bus.get(), fixture.event, asBuffer(buffer), &published), EBE_STATUS_OK);
    EXPECT_EQ(published.queued, 1u);
    EXPECT_EQ(published.completed, 0u);
    EXPECT_TRUE(sink.values.empty());

    ebe_dispatch_report dispatched{};
    ASSERT_EQ(ebe_execute_all(fixture.bus.get(), &dispatched), EBE_STATUS_OK);
    EXPECT_EQ(dispatched.completed, 1u);
    EXPECT_EQ(dispatched.rejected, 0u);
    ASSERT_EQ(sink.values.size(), 1u);
    EXPECT_EQ(sink.values.front(), 42);
    EXPECT_EQ(sink.lastEvent, fixture.event);
}

TEST(CApi, EnqueueDefersDelivery) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);

    const auto          buffer = makePing(7);
    ebe_dispatch_report published{};
    ASSERT_EQ(ebe_publish(fixture.bus.get(), fixture.event, asBuffer(buffer), &published), EBE_STATUS_OK);
    EXPECT_EQ(published.queued, 1u);
    EXPECT_TRUE(sink.values.empty());

    ebe_result result = EBE_RESULT_REJECTED;
    ASSERT_EQ(ebe_execute_next(fixture.bus.get(), &result), EBE_STATUS_OK);
    EXPECT_EQ(result, EBE_RESULT_COMPLETE);
    ASSERT_EQ(sink.values.size(), 1u);
    EXPECT_EQ(sink.values.front(), 7);

    EXPECT_EQ(ebe_execute_next(fixture.bus.get(), &result), EBE_STATUS_EMPTY);
}

TEST(CApi, ExecuteAllDrainsQueue) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);

    const auto first  = makePing(1);
    const auto second = makePing(2);

    ebe_dispatch_report published{};
    ASSERT_EQ(ebe_publish(fixture.bus.get(), fixture.event, asBuffer(first), &published), EBE_STATUS_OK);
    ASSERT_EQ(ebe_publish(fixture.bus.get(), fixture.event, asBuffer(second), &published), EBE_STATUS_OK);

    ebe_dispatch_report dispatched{};
    ASSERT_EQ(ebe_execute_all(fixture.bus.get(), &dispatched), EBE_STATUS_OK);
    EXPECT_EQ(dispatched.completed, 2u);
    EXPECT_EQ(dispatched.rejected, 0u);
    ASSERT_EQ(sink.values.size(), 2u);
    EXPECT_EQ(sink.values[0], 1);
    EXPECT_EQ(sink.values[1], 2);
}

TEST(CApi, ReportsPendingCount) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);

    const auto          buffer = makePing(5);
    ebe_dispatch_report published{};
    ASSERT_EQ(ebe_publish(fixture.bus.get(), fixture.event, asBuffer(buffer), &published), EBE_STATUS_OK);

    uint64_t pending = 0;
    ASSERT_EQ(ebe_pending_count(fixture.bus.get(), &pending), EBE_STATUS_OK);
    EXPECT_EQ(pending, 1u);

    ebe_dispatch_report dispatched{};
    ASSERT_EQ(ebe_execute_all(fixture.bus.get(), &dispatched), EBE_STATUS_OK);

    ASSERT_EQ(ebe_pending_count(fixture.bus.get(), &pending), EBE_STATUS_OK);
    EXPECT_EQ(pending, 0u);
}

TEST(CApi, CountsRejectedPayloads) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);

    const auto          buffer = makePong(1);
    ebe_dispatch_report published{};
    ASSERT_EQ(ebe_publish(fixture.bus.get(), fixture.event, asBuffer(buffer), &published), EBE_STATUS_OK);
    // The bus no longer validates payloads against a schema, so the Pong payload is queued. The subscriber
    // rejects it when it runs.
    EXPECT_EQ(published.rejected, 0u);
    EXPECT_EQ(published.queued, 1u);

    ebe_dispatch_report dispatched{};
    ASSERT_EQ(ebe_execute_all(fixture.bus.get(), &dispatched), EBE_STATUS_OK);
    EXPECT_EQ(dispatched.completed, 0u);
    EXPECT_EQ(dispatched.rejected, 1u);
    EXPECT_TRUE(sink.values.empty());
}

TEST(CApi, UnsubscribeStopsDelivery) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_unsubscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);

    const auto          buffer = makePing(3);
    ebe_dispatch_report published{};
    ASSERT_EQ(ebe_publish(fixture.bus.get(), fixture.event, asBuffer(buffer), &published), EBE_STATUS_OK);
    EXPECT_EQ(published.queued, 0u);

    ebe_dispatch_report dispatched{};
    ASSERT_EQ(ebe_execute_all(fixture.bus.get(), &dispatched), EBE_STATUS_OK);
    EXPECT_EQ(dispatched.completed, 0u);
    EXPECT_TRUE(sink.values.empty());
}

TEST(CApi, RejectsDuplicateSubscription) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    EXPECT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);
    EXPECT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_ALREADY_SUBSCRIBED);
}

TEST(CApi, ReportsUnknownIdentifiers) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);

    EXPECT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event + 100, subscriber), EBE_STATUS_UNKNOWN_EVENT);
    EXPECT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber + 100), EBE_STATUS_UNKNOWN_SUBSCRIBER);
    EXPECT_EQ(ebe_unsubscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_NOT_SUBSCRIBED);

    ebe_dispatch_report report{};
    EXPECT_EQ(ebe_publish(fixture.bus.get(), fixture.event + 100, ebe_buffer{}, &report), EBE_STATUS_UNKNOWN_EVENT);

    ebe_event_id found = 0;
    EXPECT_EQ(ebe_find_event(fixture.bus.get(), "Missing", &found), EBE_STATUS_UNKNOWN_EVENT);
}

TEST(CApi, UnregistersEventAndSubscriber) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);

    EXPECT_EQ(ebe_unregister_event(fixture.bus.get(), fixture.event), EBE_STATUS_OK);
    EXPECT_EQ(ebe_unregister_event(fixture.bus.get(), fixture.event), EBE_STATUS_UNKNOWN_EVENT);

    uint32_t present = 1;
    ASSERT_EQ(ebe_has_event(fixture.bus.get(), fixture.event, &present), EBE_STATUS_OK);
    EXPECT_EQ(present, 0u);

    EXPECT_EQ(ebe_unregister_subscriber(fixture.bus.get(), subscriber), EBE_STATUS_OK);
    EXPECT_EQ(ebe_unregister_subscriber(fixture.bus.get(), subscriber), EBE_STATUS_UNKNOWN_SUBSCRIBER);
}

TEST(CApi, AllowsDifferentSchemaNames) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    // (module, name) is the key: different names are distinct schemas.
    const auto pingInfo = makePingInfo();
    const auto pongInfo = makePongInfo();

    ebe_event_id ping = 0;
    ASSERT_EQ(ebe_register_event_with_schema(bus.get(), "Ping", &pingInfo, &ping), EBE_STATUS_OK);

    ebe_event_id pong = 0;
    EXPECT_EQ(ebe_register_event_with_schema(bus.get(), "Pong", &pongInfo, &pong), EBE_STATUS_OK);

    uint64_t count = 0;
    ASSERT_EQ(ebe_schema_count(bus.get(), &count), EBE_STATUS_OK);
    EXPECT_EQ(count, 2u);
}

TEST(CApi, ComparesSchemasByContent) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    const auto pingInfo  = makePingInfo();
    const auto aliasInfo = makePingInfo("PingAlias");
    const auto pongInfo  = makePongInfo();

    ebe_schema_id ping = 0;
    ASSERT_EQ(ebe_register_schema(bus.get(), &pingInfo, &ping), EBE_STATUS_OK);

    ebe_schema_id pingAlias = 0;
    ASSERT_EQ(ebe_register_schema(bus.get(), &aliasInfo, &pingAlias), EBE_STATUS_OK);
    EXPECT_NE(pingAlias, ping);

    ebe_schema_id pong = 0;
    ASSERT_EQ(ebe_register_schema(bus.get(), &pongInfo, &pong), EBE_STATUS_OK);

    uint32_t equal = 0;
    ASSERT_EQ(ebe_schemas_equal(bus.get(), ping, pingAlias, &equal), EBE_STATUS_OK);
    EXPECT_EQ(equal, 1u);

    ASSERT_EQ(ebe_schemas_equal(bus.get(), ping, pong, &equal), EBE_STATUS_OK);
    EXPECT_EQ(equal, 0u);

    EXPECT_EQ(ebe_schemas_equal(bus.get(), ping, 42, &equal), EBE_STATUS_UNKNOWN_SCHEMA);

    uint64_t fingerprint = 0;
    ASSERT_EQ(ebe_schema_fingerprint(bus.get(), ping, &fingerprint), EBE_STATUS_OK);

    ebe_schema_id found = 0;
    ASSERT_EQ(ebe_find_schema_by_fingerprint(bus.get(), fingerprint, &found), EBE_STATUS_OK);

    // ping and pingAlias share the same content, so either handle may be returned.
    uint32_t foundEqual = 0;
    ASSERT_EQ(ebe_schemas_equal(bus.get(), found, ping, &foundEqual), EBE_STATUS_OK);
    EXPECT_EQ(foundEqual, 1u);

    EXPECT_EQ(ebe_schema_fingerprint(bus.get(), 42, &fingerprint), EBE_STATUS_UNKNOWN_SCHEMA);
}

TEST(CApi, SubscriberRejectsCorruptPayload) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);

    // Correct file identifier, root offset far beyond the buffer. The bus no longer validates the payload, so
    // it is queued; the subscriber rejects it when it runs.
    std::vector<std::uint8_t> corrupt(8, 0);
    corrupt[0] = 0xFF;
    corrupt[1] = 0xFF;
    corrupt[2] = 0xFF;
    corrupt[3] = 0x7F;
    std::memcpy(corrupt.data() + 4, "PING", 4);

    ebe_dispatch_report published{};
    ASSERT_EQ(ebe_publish(fixture.bus.get(),
                          fixture.event,
                          ebe_buffer{corrupt.data(), static_cast<std::uint64_t>(corrupt.size())},
                          &published),
              EBE_STATUS_OK);
    EXPECT_EQ(published.queued, 1u);
    EXPECT_EQ(published.rejected, 0u);

    ebe_dispatch_report dispatched{};
    ASSERT_EQ(ebe_execute_all(fixture.bus.get(), &dispatched), EBE_STATUS_OK);
    EXPECT_EQ(dispatched.completed, 0u);
    EXPECT_EQ(dispatched.rejected, 1u);
    EXPECT_TRUE(sink.values.empty());
}


TEST(CApi, CreatesAndPublishesMessage) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);

    const auto buffer = makePing(42);

    ebe_message* message = nullptr;
    ASSERT_EQ(ebe_message_create(fixture.bus.get(), buffer.data(), buffer.size(), &message), EBE_STATUS_OK);
    ASSERT_NE(message, nullptr);
    EXPECT_EQ(ebe_message_size(message), buffer.size());
    ASSERT_NE(ebe_message_data(message), nullptr);

    ebe_dispatch_report published{};
    ASSERT_EQ(ebe_publish_message(fixture.bus.get(), fixture.event, message, &published), EBE_STATUS_OK);
    EXPECT_EQ(published.queued, 1u);

    // The queue entry owns a reference, so the publisher may drop its own before dispatch.
    ASSERT_EQ(ebe_message_release(message), EBE_STATUS_OK);

    ebe_dispatch_report dispatched{};
    ASSERT_EQ(ebe_execute_all(fixture.bus.get(), &dispatched), EBE_STATUS_OK);
    EXPECT_EQ(dispatched.completed, 1u);
    ASSERT_EQ(sink.values.size(), 1u);
    EXPECT_EQ(sink.values.front(), 42);
}

TEST(CApi, RetainsAndReleasesMessage) {
    BusHandle bus;

    const std::uint8_t bytes[4] = {1, 2, 3, 4};

    ebe_message* message = nullptr;
    ASSERT_EQ(ebe_message_create(bus.get(), bytes, sizeof(bytes), &message), EBE_STATUS_OK);
    ASSERT_EQ(ebe_message_retain(message), EBE_STATUS_OK);

    // The first release drops the extra reference; the bytes must still be readable.
    ASSERT_EQ(ebe_message_release(message), EBE_STATUS_OK);
    EXPECT_EQ(ebe_message_size(message), sizeof(bytes));
    ASSERT_NE(ebe_message_data(message), nullptr);
    EXPECT_EQ(ebe_message_data(message)[3], 4);

    ASSERT_EQ(ebe_message_release(message), EBE_STATUS_OK);
}

TEST(CApi, RejectsInvalidMessageArguments) {
    BusHandle bus;

    ebe_message* message = nullptr;
    EXPECT_EQ(ebe_message_create(nullptr, nullptr, 4, &message), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_message_create(bus.get(), nullptr, 4, &message), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_message_create(bus.get(), nullptr, 0, nullptr), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_message_retain(nullptr), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_message_release(nullptr), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_message_data(nullptr), nullptr);
    EXPECT_EQ(ebe_message_size(nullptr), 0u);

    ebe_dispatch_report report{};
    EXPECT_EQ(ebe_publish_message(nullptr, 1, nullptr, &report), EBE_STATUS_INVALID_ARGUMENT);
}

TEST(CApi, SubscriberRejectsCorruptMessage) {
    Fixture  fixture;
    PingSink sink;

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(fixture.bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(fixture.bus.get(), fixture.event, subscriber), EBE_STATUS_OK);

    std::vector<std::uint8_t> corrupt(8, 0);
    corrupt[0] = 0xFF;
    corrupt[1] = 0xFF;
    corrupt[2] = 0xFF;
    corrupt[3] = 0x7F;
    std::memcpy(corrupt.data() + 4, "PING", 4);

    ebe_message* message = nullptr;
    ASSERT_EQ(ebe_message_create(fixture.bus.get(), corrupt.data(), corrupt.size(), &message), EBE_STATUS_OK);

    ebe_dispatch_report published{};
    ASSERT_EQ(ebe_publish_message(fixture.bus.get(), fixture.event, message, &published), EBE_STATUS_OK);
    // The bus no longer validates the payload, so the message is queued; the subscriber rejects it when it runs.
    EXPECT_EQ(published.queued, 1u);
    EXPECT_EQ(published.rejected, 0u);

    ebe_dispatch_report dispatched{};
    ASSERT_EQ(ebe_execute_all(fixture.bus.get(), &dispatched), EBE_STATUS_OK);
    EXPECT_EQ(dispatched.completed, 0u);
    EXPECT_EQ(dispatched.rejected, 1u);

    ASSERT_EQ(ebe_message_release(message), EBE_STATUS_OK);
}


TEST(CApi, ReusesReleasedBuffers) {
    BusHandle bus;

    const std::vector<std::uint8_t> payload(128, 0x42u);

    ebe_message* first = nullptr;
    ASSERT_EQ(ebe_message_create(bus.get(), payload.data(), payload.size(), &first), EBE_STATUS_OK);
    const auto* firstData = ebe_message_data(first);
    ASSERT_NE(firstData, nullptr);
    ASSERT_EQ(ebe_message_release(first), EBE_STATUS_OK);

    // The pool is LIFO and this test is single-threaded, so the next message must reuse the released buffer.
    ebe_message* second = nullptr;
    ASSERT_EQ(ebe_message_create(bus.get(), payload.data(), payload.size(), &second), EBE_STATUS_OK);
    EXPECT_EQ(ebe_message_data(second), firstData);
    EXPECT_EQ(ebe_message_size(second), payload.size());
    ASSERT_EQ(ebe_message_release(second), EBE_STATUS_OK);
}

TEST(CApi, MessageOutlivesBus) {
    ebe_message* message = nullptr;
    {
        BusHandle bus;

        const std::uint8_t bytes[4] = {9, 8, 7, 6};
        ASSERT_EQ(ebe_message_create(bus.get(), bytes, sizeof(bytes), &message), EBE_STATUS_OK);
    }

    // The bus is gone; the message keeps the buffer pool alive and its bytes are still readable.
    ASSERT_NE(ebe_message_data(message), nullptr);
    EXPECT_EQ(ebe_message_data(message)[0], 9);
    EXPECT_EQ(ebe_message_size(message), 4u);
    ASSERT_EQ(ebe_message_release(message), EBE_STATUS_OK);
}

