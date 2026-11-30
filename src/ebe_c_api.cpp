#include "ebe_c_api.h"

#include "impl/EventBus.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <utility>
#include <vector>

namespace {

/// Adapter that turns a C callback into the type-erased entry point the bus expects.
struct CSubscriber {
    ebe_process_fn process{nullptr};
    void*          user{nullptr};
};

ebe::impl::Result cProcessThunk(void* raw, ebe::EventId event, ebe::impl::Payload payload) {
    auto* self = static_cast<CSubscriber*>(raw);
    if (self == nullptr or self->process == nullptr) {
        return ebe::impl::Result::REJECTED;
    }

    const auto result = self->process(self->user, event.value, ebe_buffer{payload.data, payload.size});
    switch (result) {
        case EBE_RESULT_COMPLETE:
            return ebe::impl::Result::COMPLETE;
        case EBE_RESULT_REJECTED:
            return ebe::impl::Result::REJECTED;
        case EBE_RESULT_UNSUBSCRIBE:
            return ebe::impl::Result::UNSUBSCRIBE;
        default:
            return ebe::impl::Result::REJECTED;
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

/// A name argument must be non-null and non-empty.
bool validName(const char* name) noexcept {
    return name != nullptr and name[0] != '\0';
}

}  // namespace

/// Recycles message buffers so a steady publish rate does not allocate on every message.
///
/// The pool is shared-owned: a message keeps it alive through the deleter of its byte buffer, so messages may
/// outlive the bus that created them.
struct MessagePool {
    std::mutex                                              mutex;
    std::vector<std::shared_ptr<std::vector<std::uint8_t>>> freeBuffers;
    std::size_t                                             maxFreeBuffers{64};
    std::size_t                                             maxBufferCapacity{1u << 20};
};

struct ebe_bus {
    ebe::impl::EventBus                       bus;
    std::vector<std::unique_ptr<CSubscriber>> adapters;

    std::shared_ptr<MessagePool> messagePool{std::make_shared<MessagePool>()};
};

/// Reference-counted, immutable payload buffer exposed to extensions as an opaque handle.
struct ebe_message {
    std::shared_ptr<const std::vector<std::uint8_t>> bytes;
    std::atomic<std::uint32_t>                       refs{1};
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

// --- event names -----------------------------------------------------------------------------

ebe_status EBE_CALL ebe_register_event_name(ebe_bus* bus, const char* name, ebe_event_name_id* out_name) {
    if (bus == nullptr or not validName(name) or out_name == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        if (bus->bus.findString(name).has_value()) {
            return EBE_STATUS_ALREADY_EXISTS;
        }

        const auto id = bus->bus.internString(name);
        if (not id.has_value()) {
            return EBE_STATUS_INTERNAL;
        }
        *out_name = id->value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_unregister_event_name(ebe_bus* bus, ebe_event_name_id name) {
    if (bus == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        // Strings are append-only: an interned event name cannot be released.
        static_cast<void>(name);
        return EBE_STATUS_UNKNOWN_NAME;
    });
}

ebe_status EBE_CALL ebe_find_event_name(ebe_bus* bus, const char* name, ebe_event_name_id* out_name) {
    if (bus == nullptr or not validName(name) or out_name == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto id = bus->bus.findString(name);
        if (not id.has_value()) {
            return EBE_STATUS_UNKNOWN_NAME;
        }
        *out_name = id->value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_event_name_count(ebe_bus* bus, uint64_t* out_count) {
    if (bus == nullptr or out_count == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        *out_count = bus->bus.stringCount();
        return EBE_STATUS_OK;
    });
}

// --- schemas ---------------------------------------------------------------------------------

ebe_status EBE_CALL ebe_register_schema(ebe_bus* bus, const ebe_schema_info* info, ebe_schema_id* out_schema) {
    if (bus == nullptr or info == nullptr or not validName(info->name) or out_schema == nullptr or
        info->binary_schema == nullptr or info->binary_schema_size == 0) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto nameId = bus->bus.internString(info->name);
        if (not nameId.has_value()) {
            return EBE_STATUS_INTERNAL;
        }

        if (bus->bus.findSchema(bus->bus.defaultModule(), *nameId).has_value()) {
            return EBE_STATUS_ALREADY_EXISTS;
        }

        const auto id = bus->bus.registerSchema(
            bus->bus.defaultModule(),
            *nameId,
            std::span<const std::uint8_t>{info->binary_schema, static_cast<std::size_t>(info->binary_schema_size)});
        if (not id.has_value()) {
            return EBE_STATUS_INVALID_ARGUMENT;
        }
        *out_schema = id->value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_unregister_schema(ebe_bus* bus, ebe_schema_id schema) {
    if (bus == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        if (not bus->bus.unregisterSchema(ebe::SchemaId{schema})) {
            return EBE_STATUS_UNKNOWN_SCHEMA;
        }
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_find_schema(ebe_bus* bus, const char* name, ebe_schema_id* out_schema) {
    if (bus == nullptr or not validName(name) or out_schema == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto nameId = bus->bus.findString(name);
        if (not nameId.has_value()) {
            return EBE_STATUS_UNKNOWN_SCHEMA;
        }

        const auto id = bus->bus.findSchema(bus->bus.defaultModule(), *nameId);
        if (not id.has_value()) {
            return EBE_STATUS_UNKNOWN_SCHEMA;
        }
        *out_schema = id->value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_schema_count(ebe_bus* bus, uint64_t* out_count) {
    if (bus == nullptr or out_count == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        *out_count = bus->bus.schemaCount();
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_find_schema_by_fingerprint(ebe_bus*       bus,
                                                   uint64_t       fingerprint,
                                                   ebe_schema_id* out_schema) {
    if (bus == nullptr or out_schema == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto id = bus->bus.findSchemaByFingerprint(fingerprint);
        if (not id.has_value()) {
            return EBE_STATUS_UNKNOWN_SCHEMA;
        }
        *out_schema = id->value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_schema_fingerprint(ebe_bus* bus, ebe_schema_id schema, uint64_t* out_fingerprint) {
    if (bus == nullptr or out_fingerprint == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto fingerprint = bus->bus.schemaFingerprint(ebe::SchemaId{schema});
        if (not fingerprint.has_value()) {
            return EBE_STATUS_UNKNOWN_SCHEMA;
        }
        *out_fingerprint = *fingerprint;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_schemas_equal(ebe_bus*      bus,
                                      ebe_schema_id lhs,
                                      ebe_schema_id rhs,
                                      uint32_t*     out_equal) {
    if (bus == nullptr or out_equal == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto equal = bus->bus.schemasEqual(ebe::SchemaId{lhs}, ebe::SchemaId{rhs});
        if (not equal.has_value()) {
            return EBE_STATUS_UNKNOWN_SCHEMA;
        }
        *out_equal = *equal ? 1u : 0u;
        return EBE_STATUS_OK;
    });
}

// --- events ----------------------------------------------------------------------------------

ebe_status EBE_CALL ebe_register_event(ebe_bus* bus, const char* name, ebe_schema_id schema, ebe_event_id* out_event) {
    if (bus == nullptr or not validName(name) or out_event == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        // Strings are registered separately from entities: intern the event name first, then register the
        // event under the reserved default module.
        const auto stringId = bus->bus.internString(name);
        if (not stringId.has_value()) {
            return EBE_STATUS_INTERNAL;
        }

        if (bus->bus.findEvent(bus->bus.defaultModule(), *stringId, bus->bus.defaultInternalId()).has_value()) {
            return EBE_STATUS_ALREADY_EXISTS;
        }

        if (schema != EBE_SCHEMA_NONE and not bus->bus.containsSchema(ebe::SchemaId{schema})) {
            return EBE_STATUS_UNKNOWN_SCHEMA;
        }

        const auto id = bus->bus.registerEvent(bus->bus.defaultModule(), *stringId, bus->bus.defaultInternalId());
        if (not id.has_value()) {
            return EBE_STATUS_INTERNAL;
        }
        *out_event = id->value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_register_event_with_schema(ebe_bus*               bus,
                                                   const char*            name,
                                                   const ebe_schema_info* info,
                                                   ebe_event_id*          out_event) {
    if (bus == nullptr or not validName(name) or info == nullptr or not validName(info->name) or
        out_event == nullptr or info->binary_schema == nullptr or info->binary_schema_size == 0) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        // Strings are registered separately from entities: intern the event name first, then register the
        // event under the reserved default module.
        const auto stringId = bus->bus.internString(name);
        if (not stringId.has_value()) {
            return EBE_STATUS_INTERNAL;
        }

        if (bus->bus.findEvent(bus->bus.defaultModule(), *stringId, bus->bus.defaultInternalId()).has_value()) {
            return EBE_STATUS_ALREADY_EXISTS;
        }

        // An already registered (module, name) schema is reused; otherwise it is registered now.
        const auto schemaNameId = bus->bus.internString(info->name);
        if (not schemaNameId.has_value()) {
            return EBE_STATUS_INTERNAL;
        }

        if (not bus->bus.findSchema(bus->bus.defaultModule(), *schemaNameId).has_value()) {
            const auto schema = bus->bus.registerSchema(
                bus->bus.defaultModule(),
                *schemaNameId,
                std::span<const std::uint8_t>{info->binary_schema,
                                              static_cast<std::size_t>(info->binary_schema_size)});
            if (not schema.has_value()) {
                return EBE_STATUS_INVALID_ARGUMENT;
            }
        }

        const auto id = bus->bus.registerEvent(bus->bus.defaultModule(), *stringId, bus->bus.defaultInternalId());
        if (not id.has_value()) {
            return EBE_STATUS_INTERNAL;
        }

        *out_event = id->value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_unregister_event(ebe_bus* bus, ebe_event_id event) {
    if (bus == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        if (not bus->bus.unregisterEvent(ebe::EventId{event})) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_find_event(ebe_bus* bus, const char* name, ebe_event_id* out_event) {
    if (bus == nullptr or not validName(name) or out_event == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto stringId = bus->bus.findString(name);
        if (not stringId.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }

        const auto id = bus->bus.findEvent(bus->bus.defaultModule(), *stringId, bus->bus.defaultInternalId());
        if (not id.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }
        *out_event = id->value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_describe_event(ebe_bus* bus, ebe_event_id event, ebe_event_descriptor* out_descriptor) {
    if (bus == nullptr or out_descriptor == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto descriptor = bus->bus.describe(ebe::EventId{event});
        if (not descriptor.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }
        out_descriptor->id     = descriptor->id.value;
        out_descriptor->schema = descriptor->schemaId.has_value() ? descriptor->schemaId->value : EBE_SCHEMA_NONE;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_event_count(ebe_bus* bus, uint64_t* out_count) {
    if (bus == nullptr or out_count == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        *out_count = bus->bus.eventCount();
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_has_event(ebe_bus* bus, ebe_event_id event, uint32_t* out_present) {
    if (bus == nullptr or out_present == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        *out_present = bus->bus.hasEvent(ebe::EventId{event}) ? 1u : 0u;
        return EBE_STATUS_OK;
    });
}

// --- subscribers -----------------------------------------------------------------------------

ebe_status EBE_CALL ebe_register_subscriber(ebe_bus*           bus,
                                            ebe_process_fn     process,
                                            void*              user,
                                            ebe_subscriber_id* out_subscriber) {
    if (bus == nullptr or process == nullptr or out_subscriber == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        auto adapter = std::make_unique<CSubscriber>(CSubscriber{process, user});
        bus->adapters.push_back(std::move(adapter));

        const auto id = bus->bus.registerSubscriber(bus->adapters.back().get(), &cProcessThunk);
        if (not id.has_value()) {
            bus->adapters.pop_back();
            return EBE_STATUS_INTERNAL;
        }

        *out_subscriber = id->value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_unregister_subscriber(ebe_bus* bus, ebe_subscriber_id subscriber) {
    if (bus == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        if (not bus->bus.unregisterSubscriber(ebe::SubscriberId{subscriber})) {
            return EBE_STATUS_UNKNOWN_SUBSCRIBER;
        }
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

ebe_status EBE_CALL ebe_has_subscriber(ebe_bus* bus, ebe_subscriber_id subscriber, uint32_t* out_present) {
    if (bus == nullptr or out_present == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        *out_present = bus->bus.hasSubscriber(ebe::SubscriberId{subscriber}) ? 1u : 0u;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_subscriber_count(ebe_bus* bus, ebe_event_id event, uint64_t* out_count) {
    if (bus == nullptr or out_count == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        *out_count = bus->bus.subscriberCount(ebe::EventId{event});
        return EBE_STATUS_OK;
    });
}

// --- messages --------------------------------------------------------------------------------

ebe_status EBE_CALL ebe_message_create(ebe_bus*            bus,
                                       const std::uint8_t* data,
                                       std::uint64_t       size,
                                       ebe_message**       out_message) {
    if (bus == nullptr or out_message == nullptr or (data == nullptr and size != 0)) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }
    if (size > std::numeric_limits<std::uint32_t>::max()) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto pool = bus->messagePool;

        std::shared_ptr<std::vector<std::uint8_t>> buffer;
        {
            std::lock_guard lock{pool->mutex};
            if (not pool->freeBuffers.empty()) {
                buffer = std::move(pool->freeBuffers.back());
                pool->freeBuffers.pop_back();
            }
        }
        if (not buffer) {
            buffer = std::make_shared<std::vector<std::uint8_t>>();
        }
        if (size != 0) {
            buffer->assign(data, data + size);
        } else {
            buffer->clear();
        }

        auto message   = std::make_unique<ebe_message>();
        message->bytes = std::shared_ptr<const std::vector<std::uint8_t>>(
            buffer.get(), [pool, buffer](const std::vector<std::uint8_t>*) {
                // Oversized buffers are not worth caching: they would pin memory for the lifetime of the pool.
                if (buffer->capacity() > pool->maxBufferCapacity) {
                    return;
                }
                std::lock_guard lock{pool->mutex};
                if (pool->freeBuffers.size() < pool->maxFreeBuffers) {
                    pool->freeBuffers.push_back(buffer);
                }
            });
        *out_message = message.release();
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_message_retain(ebe_message* message) {
    if (message == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }
    message->refs.fetch_add(1, std::memory_order_relaxed);
    return EBE_STATUS_OK;
}

ebe_status EBE_CALL ebe_message_release(ebe_message* message) {
    if (message == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }
    if (message->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete message;
    }
    return EBE_STATUS_OK;
}

const std::uint8_t* EBE_CALL ebe_message_data(const ebe_message* message) {
    return message == nullptr or not message->bytes ? nullptr : message->bytes->data();
}

std::uint64_t EBE_CALL ebe_message_size(const ebe_message* message) {
    return message == nullptr or not message->bytes ? 0 : message->bytes->size();
}

// --- delivery --------------------------------------------------------------------------------

ebe_status EBE_CALL ebe_publish(ebe_bus* bus, ebe_event_id event, ebe_buffer payload, ebe_dispatch_report* out_report) {
    if (bus == nullptr or out_report == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }
    if (payload.data == nullptr and payload.size != 0) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }
    if (payload.size > std::numeric_limits<std::uint32_t>::max()) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        // The bus verifies the payload against the event's schema before queueing it, so a payload that does not
        // match is reported as rejected instead of reaching a subscriber.
        const auto published = bus->bus.publish(
            ebe::EventId{event}, ebe::impl::Payload{payload.data, static_cast<std::uint32_t>(payload.size)});
        if (not published.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }

        out_report->queued       = published->queued;
        out_report->skipped      = published->skipped;
        out_report->completed    = 0;
        out_report->rejected     = published->rejected;
        out_report->unsubscribed = 0;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_publish_message(ebe_bus*             bus,
                                        ebe_event_id         event,
                                        ebe_message*         message,
                                        ebe_dispatch_report* out_report) {
    if (bus == nullptr or message == nullptr or out_report == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        // The bus verifies the payload against the event's schema before queueing it, so a payload that does not
        // match is reported as rejected instead of reaching a subscriber.
        //
        // The queue entries share ownership of the message bytes, so the caller may release its own reference
        // as soon as this call returns.
        const auto published = bus->bus.publish(ebe::EventId{event}, message->bytes);
        if (not published.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }

        out_report->queued       = published->queued;
        out_report->skipped      = published->skipped;
        out_report->completed    = 0;
        out_report->rejected     = published->rejected;
        out_report->unsubscribed = 0;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_execute_next(ebe_bus* bus, ebe_result* out_result) {
    if (bus == nullptr or out_result == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        thread_local ebe::impl::WorkerContext ctx;
        const auto                            report = bus->bus.executeNext(ctx);
        if (report.total() == 0) {
            return EBE_STATUS_EMPTY;
        }

        if (report.unsubscribed > 0) {
            *out_result = EBE_RESULT_UNSUBSCRIBE;
        } else if (report.rejected > 0) {
            *out_result = EBE_RESULT_REJECTED;
        } else {
            *out_result = EBE_RESULT_COMPLETE;
        }
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_execute_next_batch(ebe_bus* bus, ebe_dispatch_report* out_report) {
    if (bus == nullptr or out_report == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        thread_local ebe::impl::WorkerContext ctx;
        const auto                            report = bus->bus.executeNext(ctx);
        if (report.total() == 0) {
            return EBE_STATUS_EMPTY;
        }

        out_report->queued       = 0;
        out_report->skipped      = report.skipped;
        out_report->completed    = report.processed;
        out_report->rejected     = report.rejected;
        out_report->unsubscribed = report.unsubscribed;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_execute_all(ebe_bus* bus, ebe_dispatch_report* out_report) {
    if (bus == nullptr or out_report == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto report = bus->bus.executeAll();

        out_report->queued       = 0;
        out_report->skipped      = report.skipped;
        out_report->completed    = report.processed;
        out_report->rejected     = report.rejected;
        out_report->unsubscribed = report.unsubscribed;
        return EBE_STATUS_OK;
    });
}

}  // extern "C"
