#include "ebe_c_api.h"

#include "Ping_generated.h"
#include "Pong_generated.h"

#include <flatbuffers/flatbuffers.h>
#include <gtest/gtest.h>

#include <cstdint>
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
    if (not verifier.VerifyBuffer<ebe::test::Ping>(nullptr)) {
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

TEST(CApi, ReportsAbiVersion) {
    EXPECT_EQ(ebe_abi_version(), EBE_ABI_VERSION);
}

TEST(CApi, CreatesAndDestroysBus) {
    ebe_bus* bus = ebe_bus_create();
    ASSERT_NE(bus, nullptr);
    ebe_bus_destroy(bus);
}

TEST(CApi, RejectsNullArguments) {
    ebe_event_id        event      = 0;
    ebe_subscriber_id   subscriber = 0;
    ebe_dispatch_report report{};

    EXPECT_EQ(ebe_register_event(nullptr, "ebe.test.Ping", 1, "PING", &event), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_register_subscriber(nullptr, &onPing, nullptr, &subscriber), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_subscribe(nullptr, 1, 1), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_unsubscribe(nullptr, 1, 1), EBE_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(ebe_publish(nullptr, 1, ebe_buffer{}, &report), EBE_STATUS_INVALID_ARGUMENT);
}

TEST(CApi, RegistersSubscribesAndPublishes) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    PingSink sink;

    ebe_event_id event = 0;
    ASSERT_EQ(ebe_register_event(bus.get(), "ebe.test.Ping", 1, "PING", &event), EBE_STATUS_OK);
    EXPECT_NE(event, 0u);

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    EXPECT_NE(subscriber, 0u);

    ASSERT_EQ(ebe_subscribe(bus.get(), event, subscriber), EBE_STATUS_OK);

    const auto          buffer = makePing(42);
    ebe_dispatch_report report{};
    ASSERT_EQ(ebe_publish(bus.get(), event, asBuffer(buffer), &report), EBE_STATUS_OK);

    EXPECT_EQ(report.completed, 1u);
    EXPECT_EQ(report.rejected, 0u);
    ASSERT_EQ(sink.values.size(), 1u);
    EXPECT_EQ(sink.values.front(), 42);
    EXPECT_EQ(sink.lastEvent, event);
}

TEST(CApi, ReportsUnknownIdentifiers) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    PingSink sink;

    ebe_event_id event = 0;
    ASSERT_EQ(ebe_register_event(bus.get(), "ebe.test.Ping", 1, "PING", &event), EBE_STATUS_OK);

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);

    EXPECT_EQ(ebe_subscribe(bus.get(), event + 100, subscriber), EBE_STATUS_UNKNOWN_EVENT);
    EXPECT_EQ(ebe_subscribe(bus.get(), event, subscriber + 100), EBE_STATUS_UNKNOWN_SUBSCRIBER);
    EXPECT_EQ(ebe_unsubscribe(bus.get(), event, subscriber), EBE_STATUS_NOT_SUBSCRIBED);

    ebe_dispatch_report report{};
    EXPECT_EQ(ebe_publish(bus.get(), event + 100, ebe_buffer{}, &report), EBE_STATUS_UNKNOWN_EVENT);
}

TEST(CApi, RejectsDuplicateSubscription) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    PingSink sink;

    ebe_event_id event = 0;
    ASSERT_EQ(ebe_register_event(bus.get(), "ebe.test.Ping", 1, "PING", &event), EBE_STATUS_OK);

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);

    EXPECT_EQ(ebe_subscribe(bus.get(), event, subscriber), EBE_STATUS_OK);
    EXPECT_EQ(ebe_subscribe(bus.get(), event, subscriber), EBE_STATUS_ALREADY_SUBSCRIBED);
}

TEST(CApi, CountsRejectedPayloads) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    PingSink sink;

    ebe_event_id event = 0;
    ASSERT_EQ(ebe_register_event(bus.get(), "ebe.test.Ping", 1, "PING", &event), EBE_STATUS_OK);

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(bus.get(), event, subscriber), EBE_STATUS_OK);

    const auto          buffer = makePong(1);
    ebe_dispatch_report report{};
    ASSERT_EQ(ebe_publish(bus.get(), event, asBuffer(buffer), &report), EBE_STATUS_OK);

    EXPECT_EQ(report.rejected, 1u);
    EXPECT_EQ(report.completed, 0u);
    EXPECT_TRUE(sink.values.empty());
}

TEST(CApi, UnsubscribeStopsDelivery) {
    BusHandle bus;
    ASSERT_NE(bus.get(), nullptr);

    PingSink sink;

    ebe_event_id event = 0;
    ASSERT_EQ(ebe_register_event(bus.get(), "ebe.test.Ping", 1, "PING", &event), EBE_STATUS_OK);

    ebe_subscriber_id subscriber = 0;
    ASSERT_EQ(ebe_register_subscriber(bus.get(), &onPing, &sink, &subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_subscribe(bus.get(), event, subscriber), EBE_STATUS_OK);
    ASSERT_EQ(ebe_unsubscribe(bus.get(), event, subscriber), EBE_STATUS_OK);

    const auto          buffer = makePing(3);
    ebe_dispatch_report report{};
    ASSERT_EQ(ebe_publish(bus.get(), event, asBuffer(buffer), &report), EBE_STATUS_OK);

    EXPECT_EQ(report.completed, 0u);
    EXPECT_TRUE(sink.values.empty());
}

}  // namespace
