#include "ebe_extension.h"

#include "Done_generated.h"
#include "Ping_generated.h"
#include "Pong_generated.h"

#include <flatbuffers/flatbuffers.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <syncstream>

namespace {

struct PongExtensionState {
    ebe_bus*     bus{nullptr};
    ebe_event_id ping{0};
    ebe_event_id pong{0};
    ebe_event_id done{0};
};

PongExtensionState g_state;

constexpr std::int32_t MAX_ROUNDS = 3;

ebe_result EBE_CALL onPong(void* user, ebe_event_id event, ebe_buffer payload) {
    static_cast<void>(user);
    static_cast<void>(event);

    // The host verifies the payload against the registered binary schema before dispatching it; the identifier
    // check here is a cheap guard for a host that registered the schema without one.
    if (payload.data == nullptr or payload.size < 2 * sizeof(std::uint32_t)
        or not flatbuffers::BufferHasIdentifier(payload.data, "PONG")) {
        return EBE_RESULT_REJECTED;
    }

    const auto* pong  = flatbuffers::GetRoot<ebe::demo::Pong>(payload.data);
    const auto  value = pong->value();

    flatbuffers::FlatBufferBuilder builder;
    ebe_event_id                   target = 0;

    if (value + 1 < MAX_ROUNDS) {
        std::osyncstream(std::cout) << "[pong] Pong(" << value << ") -> Ping(" << (value + 1) << ")\n";
        ebe::demo::FinishPingBuffer(builder, ebe::demo::CreatePing(builder, value + 1));
        target = g_state.ping;
    } else {
        std::osyncstream(std::cout) << "[pong] Pong(" << value << ") -> Done(" << value << ")\n";
        ebe::demo::FinishDoneBuffer(builder, ebe::demo::CreateDone(builder, value));
        target = g_state.done;
    }

    const auto          buffer = builder.Release();
    ebe_dispatch_report report{};
    const auto          status = ebe_publish(
        g_state.bus,
        target,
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

    auto status = ebe_find_event(bus, "Pong", &g_state.pong);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    status = ebe_find_event(bus, "Ping", &g_state.ping);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    status = ebe_find_event(bus, "Done", &g_state.done);
    if (status != EBE_STATUS_OK) {
        return status;
    }

    ebe_subscriber_id subscriber = 0;
    status = ebe_register_subscriber(bus, &onPong, nullptr, &subscriber);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    return ebe_subscribe(bus, g_state.pong, subscriber);
}
