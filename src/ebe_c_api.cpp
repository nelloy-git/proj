#include "ebe_c_api.h"

#include "EventBus.hpp"

#include <memory>
#include <new>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace {

/// Adapter that turns a C callback into the type-erased entry point the bus expects.
struct CSubscriber {
    ebe_process_fn process{nullptr};
    void*          user{nullptr};
};

std::optional<ebe::Result> cProcessThunk(void* raw, ebe::EventId event, ebe::Payload payload) {
    auto* self = static_cast<CSubscriber*>(raw);
    if (self == nullptr or self->process == nullptr) {
        return std::nullopt;
    }

    const auto result = self->process(self->user, event.value, ebe_buffer{payload.data, payload.size});
    switch (result) {
        case EBE_RESULT_COMPLETE:
            return ebe::Result::COMPLETE;
        case EBE_RESULT_RESCHEDULE:
            return ebe::Result::RESCHEDULE;
        case EBE_RESULT_REPEAT:
            return ebe::Result::REPEAT;
        default:
            return std::nullopt;
    }
}

/// Runs `fn` and converts every escaping exception into a status code: nothing may cross the C boundary.
template <typename Fn>
ebe_status guard(Fn&& fn) noexcept {
    try {
        return fn();
    } catch (const std::bad_alloc&) {
        return EBE_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return EBE_STATUS_INTERNAL;
    }
}

}  // namespace

struct ebe_bus {
    ebe::EventBus                             bus;
    std::vector<std::unique_ptr<CSubscriber>> adapters;
};

extern "C" {

uint32_t EBE_CALL ebe_abi_version(void) {
    return EBE_ABI_VERSION;
}

ebe_bus* EBE_CALL ebe_bus_create(void) {
    try {
        return new ebe_bus{};
    } catch (...) {
        return nullptr;
    }
}

void EBE_CALL ebe_bus_destroy(ebe_bus* bus) {
    delete bus;
}

ebe_status EBE_CALL ebe_register_event(ebe_bus*      bus,
                                       const char*   schema_name,
                                       uint32_t      schema_version,
                                       const char*   file_identifier,
                                       ebe_event_id* out_event) {
    if (bus == nullptr or schema_name == nullptr or out_event == nullptr or schema_name[0] == '\0') {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto id = bus->bus.registerEvent(schema_name,
                                               schema_version,
                                               file_identifier == nullptr ? std::string_view{} : file_identifier);
        *out_event    = id.value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_register_subscriber(ebe_bus*           bus,
                                            ebe_process_fn     process,
                                            void*              user,
                                            ebe_subscriber_id* out_subscriber) {
    if (bus == nullptr or process == nullptr or out_subscriber == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        auto adapter = std::make_unique<CSubscriber>(CSubscriber{process, user});
        const auto id = bus->bus.registerSubscriberErased(adapter.get(), &cProcessThunk);
        bus->adapters.push_back(std::move(adapter));
        *out_subscriber = id.value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_subscribe(ebe_bus* bus, ebe_event_id event, ebe_subscriber_id subscriber) {
    if (bus == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        if (not bus->bus.hasEvent(ebe::EventId{event})) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }
        if (not bus->bus.hasSubscriber(ebe::SubscriberId{subscriber})) {
            return EBE_STATUS_UNKNOWN_SUBSCRIBER;
        }
        if (not bus->bus.subscribe(ebe::EventId{event}, ebe::SubscriberId{subscriber})) {
            return EBE_STATUS_ALREADY_SUBSCRIBED;
        }
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_unsubscribe(ebe_bus* bus, ebe_event_id event, ebe_subscriber_id subscriber) {
    if (bus == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        if (not bus->bus.hasEvent(ebe::EventId{event})) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }
        if (not bus->bus.hasSubscriber(ebe::SubscriberId{subscriber})) {
            return EBE_STATUS_UNKNOWN_SUBSCRIBER;
        }
        if (not bus->bus.unsubscribe(ebe::EventId{event}, ebe::SubscriberId{subscriber})) {
            return EBE_STATUS_NOT_SUBSCRIBED;
        }
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_publish(ebe_bus*             bus,
                                ebe_event_id         event,
                                ebe_buffer           payload,
                                ebe_dispatch_report* out_report) {
    if (bus == nullptr or out_report == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }
    if (payload.data == nullptr and payload.size != 0) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto report = bus->bus.publish(ebe::EventId{event},
                                             ebe::Payload{payload.data, static_cast<std::size_t>(payload.size)});
        if (not report.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }

        out_report->completed   = report->completed;
        out_report->repeated    = report->repeated;
        out_report->rescheduled = report->rescheduled;
        out_report->rejected    = report->rejected;
        return EBE_STATUS_OK;
    });
}

}  // extern "C"
