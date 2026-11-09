#include "ebe_extension.h"

#include "Ping_generated.h"
#include "Pong_generated.h"

#include <flatbuffers/flatbuffers.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <syncstream>

namespace {

struct PingExtensionState {
    ebe_bus*     bus{nullptr};
    ebe_event_id ping{0};
    ebe_event_id pong{0};
};

PingExtensionState g_state;

ebe_result EBE_CALL onPing(void* user, ebe_event_id event, ebe_buffer payload) {
    static_cast<void>(user);
    static_cast<void>(event);

    // The host verifies the payload against the registered binary schema before dispatching it; the identifier
    // check here is a cheap guard for a host that registered the schema without one.
    if (payload.data == nullptr or payload.size < 2 * sizeof(std::uint32_t)
        or not flatbuffers::BufferHasIdentifier(payload.data, "PING")) {
        return EBE_RESULT_REJECTED;
    }

    const auto* ping  = flatbuffers::GetRoot<ebe::demo::Ping>(payload.data);
    const auto  value = ping->value();

    // osyncstream emits the whole line atomically, so the workers never interleave their output and no
    // user-level mutex is needed.
    std::osyncstream(std::cout) << "[ping] Ping(" << value << ") -> Pong(" << value << ")\n";

    flatbuffers::FlatBufferBuilder builder;
    ebe::demo::FinishPongBuffer(builder, ebe::demo::CreatePong(builder, value));

    const auto          buffer = builder.Release();
    ebe_dispatch_report report{};
    const auto          status = ebe_publish(
        g_state.bus,
        g_state.pong,
        ebe_buffer{buffer.data(), static_cast<std::uint64_t>(buffer.size())},
        &report);
    return status == EBE_STATUS_OK ? EBE_RESULT_COMPLETE : EBE_RESULT_REJECTED;
}

}  // namespace

extern "C" EBE_API ebe_status EBE_CALL ebe_extension_init(ebe_bus* bus) {
    if (bus == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    g_state.bus = bus;

    // Resolve the documented events by name; the host registered them.
    auto status = ebe_find_event(bus, "Ping", &g_state.ping);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    status = ebe_find_event(bus, "Pong", &g_state.pong);
    if (status != EBE_STATUS_OK) {
        return status;
    }

    ebe_subscriber_id subscriber = 0;
    status = ebe_register_subscriber(bus, &onPing, nullptr, &subscriber);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    return ebe_subscribe(bus, g_state.ping, subscriber);
}
