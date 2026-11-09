#include "ebe_extension.h"

#include "Done_generated.h"
#include "Ping_generated.h"
#include "Pong_generated.h"

#include <flatbuffers/flatbuffers.h>

#include <cstddef>
#include <iostream>
#include <syncstream>

namespace {

struct LoggerExtensionState {
    ebe_bus*     bus{nullptr};
    ebe_event_id ping{0};
    ebe_event_id pong{0};
    ebe_event_id done{0};
};

LoggerExtensionState g_state;

/// The host verifies the payload against the registered binary schema before dispatching it; the identifier
/// check here is a cheap guard for a host that registered the schema without one.
bool hasIdentifier(ebe_buffer payload, const char* identifier) {
    return payload.data != nullptr and payload.size >= 2 * sizeof(std::uint32_t)
           and flatbuffers::BufferHasIdentifier(payload.data, identifier);
}

ebe_result EBE_CALL onPing(void*, ebe_event_id, ebe_buffer payload) {
    if (not hasIdentifier(payload, "PING")) {
        return EBE_RESULT_REJECTED;
    }

    const auto value = flatbuffers::GetRoot<ebe::demo::Ping>(payload.data)->value();
    std::osyncstream(std::cout) << "[logger] Ping(" << value << ")\n";
    return EBE_RESULT_COMPLETE;
}

ebe_result EBE_CALL onPong(void*, ebe_event_id, ebe_buffer payload) {
    if (not hasIdentifier(payload, "PONG")) {
        return EBE_RESULT_REJECTED;
    }

    const auto value = flatbuffers::GetRoot<ebe::demo::Pong>(payload.data)->value();
    std::osyncstream(std::cout) << "[logger] Pong(" << value << ")\n";
    return EBE_RESULT_COMPLETE;
}

ebe_result EBE_CALL onDone(void*, ebe_event_id, ebe_buffer payload) {
    if (not hasIdentifier(payload, "DONE")) {
        return EBE_RESULT_REJECTED;
    }

    const auto value = flatbuffers::GetRoot<ebe::demo::Done>(payload.data)->value();
    std::osyncstream(std::cout) << "[logger] Done(" << value << ")\n";
    return EBE_RESULT_COMPLETE;
}

}  // namespace

extern "C" EBE_API ebe_status EBE_CALL ebe_extension_init(ebe_bus* bus) {
    if (bus == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    g_state.bus = bus;

    auto status = ebe_find_event(bus, "Ping", &g_state.ping);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    status = ebe_find_event(bus, "Pong", &g_state.pong);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    status = ebe_find_event(bus, "Done", &g_state.done);
    if (status != EBE_STATUS_OK) {
        return status;
    }

    ebe_subscriber_id pingSubscriber = 0;
    ebe_subscriber_id pongSubscriber = 0;
    ebe_subscriber_id doneSubscriber = 0;

    status = ebe_register_subscriber(bus, &onPing, nullptr, &pingSubscriber);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    status = ebe_register_subscriber(bus, &onPong, nullptr, &pongSubscriber);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    status = ebe_register_subscriber(bus, &onDone, nullptr, &doneSubscriber);
    if (status != EBE_STATUS_OK) {
        return status;
    }

    status = ebe_subscribe(bus, g_state.ping, pingSubscriber);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    status = ebe_subscribe(bus, g_state.pong, pongSubscriber);
    if (status != EBE_STATUS_OK) {
        return status;
    }
    return ebe_subscribe(bus, g_state.done, doneSubscriber);
}
