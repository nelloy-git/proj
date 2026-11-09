#include "ebe_c_api.h"

#include "impl/EventBus.hpp"

#include <flatbuffers/flatbuffers.h>
#include <flatbuffers/reflection.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string_view>
#include <unordered_map>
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

/// A FlatBuffers file identifier is optional, but when present it must be exactly four characters.
bool validFileIdentifier(const char* identifier) noexcept {
    return identifier == nullptr or std::strlen(identifier) == 4;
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

    /// Owned binary schemas (BFBS) per schema id. std::unordered_map is node-based, so references to the mapped
    /// vectors stay valid across rehash; the parsed reflection::Schema points into these bytes.
    std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> schemaBytes;
    std::unordered_map<std::uint64_t, const reflection::Schema*> schemaRoots;

    std::shared_ptr<MessagePool> messagePool{std::make_shared<MessagePool>()};
};

/// Reference-counted, immutable payload buffer exposed to extensions as an opaque handle.
struct ebe_message {
    std::shared_ptr<const std::vector<std::uint8_t>> bytes;
    std::atomic<std::uint32_t>                      refs{1};
};

namespace {

/// True when `bfbs` is absent or is a structurally valid binary schema.
bool validBfbs(const std::uint8_t* bfbs, std::uint64_t bfbsSize) noexcept {
    if (bfbs == nullptr or bfbsSize == 0) {
        return true;
    }
    if (bfbsSize > std::numeric_limits<std::size_t>::max()) {
        return false;
    }
    flatbuffers::Verifier verifier(bfbs, static_cast<std::size_t>(bfbsSize));
    return verifier.VerifyBuffer<reflection::Schema>(reflection::SchemaIdentifier());
}

/// Copies `bfbs` into the bus and parses it.
///
/// @return false when the schema already carries different bytes, i.e. two callers disagree about the layout
///         behind the same (name, version).
bool attachBfbs(ebe_bus& bus, std::uint64_t schemaId, const std::uint8_t* bfbs, std::uint64_t bfbsSize) {
    if (bfbs == nullptr or bfbsSize == 0) {
        return true;
    }
    const auto size = static_cast<std::size_t>(bfbsSize);

    const auto existing = bus.schemaBytes.find(schemaId);
    if (existing != bus.schemaBytes.end()) {
        return existing->second.size() == size and std::memcmp(existing->second.data(), bfbs, size) == 0;
    }

    auto& bytes = bus.schemaBytes[schemaId];
    bytes.assign(bfbs, bfbs + size);
    bus.schemaRoots.emplace(schemaId, flatbuffers::GetRoot<reflection::Schema>(bytes.data()));
    return true;
}

/// Verifies `data`/`size` against the schema bound to `descriptor`.
///
/// @return true when the payload may be dispatched.
bool verifyPayload(const ebe_bus&                              bus,
                   const ebe::impl::EventBus::EventDescriptor& descriptor,
                   const std::uint8_t*                         data,
                   std::uint64_t                               size) {
    if (not descriptor.schemaId.has_value()) {
        return true;
    }

    const auto schema = bus.bus.describeSchema(*descriptor.schemaId);
    if (schema.has_value() and not schema->fileIdentifier.empty()) {
        constexpr std::size_t IDENTIFIER_END = 2 * sizeof(std::uint32_t);
        if (data == nullptr or size < IDENTIFIER_END
            or not flatbuffers::BufferHasIdentifier(data, schema->fileIdentifier.c_str())) {
            return false;
        }
    }

    // When the schema was registered with its binary schema, verify the payload against it. This is the only
    // check that catches a payload produced by a different layout behind the same file identifier, and it runs
    // once per publish instead of once per subscriber.
    const auto rootIt = bus.schemaRoots.find(descriptor.schemaId->value);
    if (rootIt != bus.schemaRoots.end()) {
        const auto* reflectionSchema = rootIt->second;
        const auto* root             = reflectionSchema->root_table();
        if (root == nullptr or data == nullptr
            or not flatbuffers::Verify(*reflectionSchema, *root, data, static_cast<std::size_t>(size))) {
            return false;
        }
    }

    return true;
}

}  // namespace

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

ebe_status EBE_CALL ebe_register_event_name(ebe_bus*           bus,
                                            const char*        name,
                                            ebe_event_name_id* out_name) {
    if (bus == nullptr or not validName(name) or out_name == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        if (bus->bus.findEventName(name).has_value()) {
            return EBE_STATUS_ALREADY_EXISTS;
        }

        const auto id = bus->bus.registerEventName(name);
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
        if (not bus->bus.unregisterEventName(ebe::EventNameId{name})) {
            return EBE_STATUS_UNKNOWN_NAME;
        }
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_find_event_name(ebe_bus*           bus,
                                        const char*        name,
                                        ebe_event_name_id* out_name) {
    if (bus == nullptr or not validName(name) or out_name == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto id = bus->bus.findEventName(name);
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
        *out_count = bus->bus.eventNameCount();
        return EBE_STATUS_OK;
    });
}

// --- schemas ---------------------------------------------------------------------------------

ebe_status EBE_CALL ebe_register_schema(ebe_bus* bus, const ebe_schema_info* info, ebe_schema_id* out_schema) {
    if (bus == nullptr or info == nullptr or not validName(info->name) or out_schema == nullptr
        or not validFileIdentifier(info->file_identifier)) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        if (not validBfbs(info->bfbs, info->bfbs_size)) {
            return EBE_STATUS_INVALID_ARGUMENT;
        }
        if (bus->bus.findSchema(info->name, info->version).has_value()) {
            return EBE_STATUS_ALREADY_EXISTS;
        }

        const auto id = bus->bus.registerSchema(
            info->name, info->version, info->file_identifier == nullptr ? std::string_view{} : info->file_identifier);
        if (not id.has_value()) {
            return EBE_STATUS_INTERNAL;
        }
        if (not attachBfbs(*bus, id->value, info->bfbs, info->bfbs_size)) {
            static_cast<void>(bus->bus.unregisterSchema(*id));
            return EBE_STATUS_INTERNAL;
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
        bus->schemaBytes.erase(schema);
        bus->schemaRoots.erase(schema);
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_find_schema(ebe_bus*       bus,
                                    const char*    name,
                                    uint32_t       version,
                                    ebe_schema_id* out_schema) {
    if (bus == nullptr or not validName(name) or out_schema == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto id = bus->bus.findSchema(name, version);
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

// --- events ----------------------------------------------------------------------------------

ebe_status EBE_CALL ebe_register_event(ebe_bus*      bus,
                                       const char*   name,
                                       ebe_schema_id schema,
                                       ebe_event_id* out_event) {
    if (bus == nullptr or not validName(name) or out_event == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        if (bus->bus.findEvent(name).has_value()) {
            return EBE_STATUS_ALREADY_EXISTS;
        }

        std::optional<ebe::EventId> id;
        if (schema == EBE_SCHEMA_NONE) {
            id = bus->bus.registerEvent(name);
        } else {
            if (not bus->bus.describeSchema(ebe::SchemaId{schema}).has_value()) {
                return EBE_STATUS_UNKNOWN_SCHEMA;
            }
            id = bus->bus.registerEvent(name, ebe::SchemaId{schema});
        }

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
    if (bus == nullptr or not validName(name) or info == nullptr or not validName(info->name)
        or out_event == nullptr or not validFileIdentifier(info->file_identifier)) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        if (not validBfbs(info->bfbs, info->bfbs_size)) {
            return EBE_STATUS_INVALID_ARGUMENT;
        }
        if (bus->bus.findEvent(name).has_value()) {
            return EBE_STATUS_ALREADY_EXISTS;
        }

        const std::string_view identifier = info->file_identifier == nullptr ? std::string_view{} : info->file_identifier;

        // An already registered schema is reused, but only when it carries the same file identifier and the same
        // binary schema: two callers that disagree about the layout behind one (name, version) must not be
        // silently merged.
        const auto existingSchema = bus->bus.findSchema(info->name, info->version);
        if (existingSchema.has_value()) {
            const auto descriptor = bus->bus.describeSchema(*existingSchema);
            if (not descriptor.has_value() or descriptor->fileIdentifier != identifier) {
                return EBE_STATUS_ALREADY_EXISTS;
            }
            if (info->bfbs != nullptr and info->bfbs_size != 0) {
                const auto bytes = bus->schemaBytes.find(existingSchema->value);
                if (bytes != bus->schemaBytes.end()
                    and (bytes->second.size() != info->bfbs_size
                         or std::memcmp(bytes->second.data(), info->bfbs, static_cast<std::size_t>(info->bfbs_size))
                                != 0)) {
                    return EBE_STATUS_ALREADY_EXISTS;
                }
            }
        }

        const auto id = bus->bus.registerEvent(name, info->name, info->version, identifier);
        if (not id.has_value()) {
            return EBE_STATUS_INTERNAL;
        }

        const auto schemaId = bus->bus.findSchema(info->name, info->version);
        if (not schemaId.has_value()) {
            static_cast<void>(bus->bus.unregisterEvent(*id));
            return EBE_STATUS_INTERNAL;
        }
        if (not attachBfbs(*bus, schemaId->value, info->bfbs, info->bfbs_size)) {
            static_cast<void>(bus->bus.unregisterEvent(*id));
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

ebe_status EBE_CALL ebe_find_event(ebe_bus*      bus,
                                   const char*   name,
                                   ebe_event_id* out_event) {
    if (bus == nullptr or not validName(name) or out_event == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto id = bus->bus.findEvent(name);
        if (not id.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }
        *out_event = id->value;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_describe_event(ebe_bus*              bus,
                                       ebe_event_id          event,
                                       ebe_event_descriptor* out_descriptor) {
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

ebe_status EBE_CALL ebe_has_subscriber(ebe_bus*          bus,
                                       ebe_subscriber_id subscriber,
                                       uint32_t*         out_present) {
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
            buffer.get(),
            [pool, buffer](const std::vector<std::uint8_t>*) {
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
    if (payload.size > std::numeric_limits<std::uint32_t>::max()) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto eventId    = ebe::EventId{event};
        const auto descriptor = bus->bus.describe(eventId);
        if (not descriptor.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }

        if (not verifyPayload(*bus, *descriptor, payload.data, payload.size)) {
            out_report->queued    = 0;
            out_report->dropped   = 0;
            out_report->completed = 0;
            out_report->rejected  = bus->bus.subscriberCount(eventId);
            return EBE_STATUS_OK;
        }

        const auto published = bus->bus.publish(
            eventId, ebe::impl::Payload{payload.data, static_cast<std::uint32_t>(payload.size)});
        if (not published.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }

        out_report->queued    = published->queued;
        out_report->dropped   = published->dropped;
        out_report->completed = 0;
        out_report->rejected  = published->rejected;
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
        const auto eventId    = ebe::EventId{event};
        const auto descriptor = bus->bus.describe(eventId);
        if (not descriptor.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }

        const auto* data = message->bytes ? message->bytes->data() : nullptr;
        const auto  size = message->bytes ? static_cast<std::uint64_t>(message->bytes->size()) : 0;
        if (not verifyPayload(*bus, *descriptor, data, size)) {
            out_report->queued    = 0;
            out_report->dropped   = 0;
            out_report->completed = 0;
            out_report->rejected  = bus->bus.subscriberCount(eventId);
            return EBE_STATUS_OK;
        }

        // The queue entries share ownership of the message bytes, so the caller may release its own reference
        // as soon as this call returns.
        const auto published = bus->bus.publish(eventId, message->bytes);
        if (not published.has_value()) {
            return EBE_STATUS_UNKNOWN_EVENT;
        }

        out_report->queued    = published->queued;
        out_report->dropped   = published->dropped;
        out_report->completed = 0;
        out_report->rejected  = published->rejected;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_execute_next(ebe_bus* bus, ebe_result* out_result) {
    if (bus == nullptr or out_result == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto result = bus->bus.executeNext();
        if (not result.has_value()) {
            return EBE_STATUS_EMPTY;
        }

        *out_result = (*result == ebe::impl::Result::COMPLETE) ? EBE_RESULT_COMPLETE : EBE_RESULT_REJECTED;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_execute_all(ebe_bus* bus, ebe_dispatch_report* out_report) {
    if (bus == nullptr or out_report == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        const auto report = bus->bus.executeAll();

        out_report->queued    = 0;
        out_report->dropped   = 0;
        out_report->completed = report.completed;
        out_report->rejected  = report.rejected;
        return EBE_STATUS_OK;
    });
}

ebe_status EBE_CALL ebe_pending_count(ebe_bus* bus, uint64_t* out_count) {
    if (bus == nullptr or out_count == nullptr) {
        return EBE_STATUS_INVALID_ARGUMENT;
    }

    return guard([&] {
        *out_count = bus->bus.pendingCount();
        return EBE_STATUS_OK;
    });
}

}  // extern "C"
