#pragma once

#include "../detail/MpmcQueue.hpp"
#include "BinarySchemaVerify.hpp"
#include "Payload.hpp"
#include "Registry.hpp"
#include "SubscriberRegistry.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace ebe::impl {

/// Aggregated outcome of EventBus::publish().
struct PublishReport {
    std::size_t queued{0};    ///< Entries appended to the queue.
    std::size_t dropped{0};   ///< Entries lost because the queue was full.
    std::size_t rejected{0};  ///< Entries rejected before they reached the queue.

    [[nodiscard]] constexpr bool ok() const noexcept {
        return dropped == 0 and rejected == 0;
    }

    [[nodiscard]] constexpr std::size_t total() const noexcept {
        return queued + dropped + rejected;
    }
};

/// Aggregated outcome of EventBus::executeAll().
struct DispatchReport {
    std::size_t completed{0};  ///< Subscribers that returned Result::COMPLETE.
    std::size_t rejected{0};   ///< Subscribers that returned Result::REJECTED or disappeared.

    [[nodiscard]] constexpr bool ok() const noexcept {
        return rejected == 0;
    }

    [[nodiscard]] constexpr std::size_t total() const noexcept {
        return completed + rejected;
    }
};

/// Event bus: registration, routing and a bounded deferred-delivery queue.
///
/// Registration is delegated to Registry, so the bus exposes the same name, schema and event API. Subscribers
/// are registered separately and attached to events with subscribe(). publish() appends one queue entry per
/// subscriber, which lets several worker threads call executeNext() concurrently and process different
/// subscribers in parallel.
///
/// Payload storage: payloads up to INLINE_PAYLOAD_CAPACITY bytes are copied into the queue slot itself, so the
/// common small event costs no heap allocation and the consumer reads the bytes from the same cache line as the
/// queue entry. Larger payloads are copied once into a shared, immutable buffer that every subscriber entry
/// references, so a fan-out never duplicates a large payload. Callers that already own such a buffer can pass it
/// to the shared_ptr overload of publish() and skip the copy entirely.
///
/// The queue is bounded (4096 entries). publish() never blocks: when the queue is full the affected entries are
/// counted in PublishReport::dropped.
class EventBus {
public:
    using SchemaDescriptor = Registry::SchemaDescriptor;
    using EventDescriptor  = Registry::EventDescriptor;

    EventBus()  = default;
    ~EventBus() = default;

    EventBus(const EventBus&)            = delete;
    EventBus& operator=(const EventBus&) = delete;
    EventBus(EventBus&&)                 = delete;
    EventBus& operator=(EventBus&&)      = delete;

    // --- event names -------------------------------------------------------------------------------

    [[nodiscard]] std::optional<EventNameId> registerEventName(std::string_view eventName) {
        return registry_.registerEventName(eventName);
    }

    [[nodiscard]] bool unregisterEventName(EventNameId eventNameId) {
        return registry_.unregisterEventName(eventNameId);
    }

    [[nodiscard]] std::optional<EventNameId> findEventName(std::string_view eventName) const {
        return registry_.findEventName(eventName);
    }

    [[nodiscard]] std::size_t eventNameCount() const {
        return registry_.eventNameCount();
    }

    // --- schemas -----------------------------------------------------------------------------------

    [[nodiscard]] std::optional<SchemaId> registerSchema(std::string_view name,
                                                         std::uint32_t    version,
                                                         std::string_view fileIdentifier) {
        return registry_.registerSchema(name, version, fileIdentifier);
    }

    /// Registers a schema together with its binary schema (BFBS).
    ///
    /// Every payload published to an event bound to this schema is verified against `bfbs` before it is queued,
    /// so a payload produced by a different layout is rejected before any subscriber sees it.
    ///
    /// @return std::nullopt if `name` is empty, the (name, version) pair is already registered, or `bfbs` is
    ///         present but is not a valid binary schema.
    [[nodiscard]] std::optional<SchemaId> registerSchema(std::string_view    name,
                                                         std::uint32_t       version,
                                                         std::string_view    fileIdentifier,
                                                         const std::uint8_t* bfbs,
                                                         std::size_t         bfbsSize) {
        std::shared_ptr<const BinarySchema> binarySchema;
        if (bfbs != nullptr and bfbsSize != 0) {
            binarySchema = parseBinarySchema(bfbs, bfbsSize);
            if (binarySchema == nullptr) {
                return std::nullopt;
            }
        }
        return registry_.registerSchema(name, version, fileIdentifier, std::move(binarySchema));
    }

    [[nodiscard]] bool unregisterSchema(SchemaId schema) {
        return registry_.unregisterSchema(schema);
    }

    [[nodiscard]] std::optional<SchemaId> findSchema(std::string_view name, std::uint32_t version) const {
        return registry_.findSchema(name, version);
    }

    [[nodiscard]] std::optional<SchemaDescriptor> describeSchema(SchemaId schema) const {
        return registry_.describeSchema(schema);
    }

    /// @return the binary schema registered for `schema`, or nullptr when the schema is unknown or was
    ///         registered without one.
    [[nodiscard]] const BinarySchema* binarySchemaOf(SchemaId schema) const {
        return registry_.binarySchemaOf(schema);
    }

    [[nodiscard]] std::size_t schemaCount() const {
        return registry_.schemaCount();
    }

    // --- events ------------------------------------------------------------------------------------

    [[nodiscard]] std::optional<EventId> registerEvent(std::string_view name) {
        return registry_.registerEvent(name);
    }

    [[nodiscard]] std::optional<EventId> registerEvent(std::string_view name, SchemaId schema) {
        return registry_.registerEvent(name, schema);
    }

    [[nodiscard]] std::optional<EventId> registerEvent(std::string_view name,
                                                       std::string_view schemaName,
                                                       std::uint32_t    version,
                                                       std::string_view fileIdentifier) {
        return registry_.registerEvent(name, schemaName, version, fileIdentifier);
    }

    /// Registers an event together with the schema identified by (schemaName, version) and its binary schema.
    ///
    /// @return std::nullopt if either name is empty, an event is already registered under `name`, the
    ///         (schemaName, version) pair is already registered with a different file identifier or binary
    ///         schema, or `bfbs` is present but is not a valid binary schema.
    [[nodiscard]] std::optional<EventId> registerEvent(std::string_view    name,
                                                       std::string_view    schemaName,
                                                       std::uint32_t       version,
                                                       std::string_view    fileIdentifier,
                                                       const std::uint8_t* bfbs,
                                                       std::size_t         bfbsSize) {
        std::shared_ptr<const BinarySchema> binarySchema;
        if (bfbs != nullptr and bfbsSize != 0) {
            binarySchema = parseBinarySchema(bfbs, bfbsSize);
            if (binarySchema == nullptr) {
                return std::nullopt;
            }
        }
        return registry_.registerEvent(name, schemaName, version, fileIdentifier, std::move(binarySchema));
    }

    /// Removes the event and every subscription that references it.
    [[nodiscard]] bool unregisterEvent(EventId event) {
        return registry_.unregisterEvent(event).has_value();
    }

    [[nodiscard]] std::optional<EventId> findEvent(std::string_view eventName) const {
        return registry_.findEvent(eventName);
    }

    [[nodiscard]] std::optional<EventDescriptor> describe(EventId event) const {
        return registry_.describeEvent(event);
    }

    [[nodiscard]] std::size_t eventCount() const {
        return registry_.eventCount();
    }

    // --- subscribers -------------------------------------------------------------------------------

    /// Registers a type-erased subscriber.
    ///
    /// @return std::nullopt if `object` or `process` is null or the identifier space is exhausted.
    [[nodiscard]] std::optional<SubscriberId> registerSubscriber(void* object, ProcessFn process) {
        return registry_.registerSubscriber(object, process);
    }

    /// Removes the subscriber and every subscription that references it.
    ///
    /// @return false if the subscriber is unknown.
    [[nodiscard]] bool unregisterSubscriber(SubscriberId subscriber) {
        return registry_.unregisterSubscriber(subscriber);
    }

    /// Subscribes `subscriber` to `event`.
    ///
    /// @return false if the event or the subscriber is unknown, or the subscription already exists.
    [[nodiscard]] bool subscribe(EventId event, SubscriberId subscriber) {
        return registry_.subscribe(event, subscriber);
    }

    /// Removes the subscription.
    ///
    /// @return false if the event is unknown or the subscriber is not subscribed to it.
    [[nodiscard]] bool unsubscribe(EventId event, SubscriberId subscriber) {
        return registry_.unsubscribe(event, subscriber);
    }

    // --- publishing --------------------------------------------------------------------------------

    /// Copies `payload` once and appends one queue entry per subscriber of `event`.
    ///
    /// An empty payload is accepted only for events without a schema. For an event with a schema an empty
    /// payload is rejected for every subscriber.
    ///
    /// @return std::nullopt if the event is unknown; otherwise the per-subscriber outcome.
    [[nodiscard]] std::optional<PublishReport> publish(EventId event, Payload payload) {
        const auto* route = registry_.snapshot()->find(event);
        if (route == nullptr) {
            return std::nullopt;
        }

        PublishReport report;
        if (route->subscribers.empty()) {
            return report;
        }

        if ((payload.data == nullptr and payload.size != 0) or (route->schema.has_value() and payload.empty())
            or not payloadMatchesRoute(*route, payload.data, payload.size)) {
            report.rejected = route->subscribers.size();
            return report;
        }

        // Large payloads are copied once and shared by every subscriber entry; small ones are copied into each
        // slot below, which is cheaper than a heap allocation plus a pointer chase on the consumer side.
        std::shared_ptr<const std::vector<std::uint8_t>> sharedBuffer;
        if (payload.size > INLINE_PAYLOAD_CAPACITY) {
            sharedBuffer = std::make_shared<const std::vector<std::uint8_t>>(payload.data, payload.data + payload.size);
        }

        for (const auto& subscriber : route->subscribers) {
            PublishData entry;
            entry.event = event;
            entry.state = subscriber.get();
            entry.size  = payload.size;
            if (payload.size <= INLINE_PAYLOAD_CAPACITY) {
                if (payload.size != 0) {
                    std::memcpy(entry.inlineData.data(), payload.data, payload.size);
                }
            } else {
                entry.heap = sharedBuffer;
            }

            // A consumer may pop the entry as soon as tryPush() returns.
            if (not eventQueue_.tryPush(std::move(entry))) {
                ++report.dropped;
                continue;
            }
            ++report.queued;
        }

        return report;
    }

    /// Publishes an already immutable, shared payload without copying it.
    ///
    /// The queue entries share ownership of `payload`, so the bytes stay alive until the last subscriber has
    /// been dispatched. Use this overload for large payloads the caller already owns through a shared handle
    /// (see ebe_message in the C API).
    ///
    /// @return std::nullopt if the event is unknown; otherwise the per-subscriber outcome.
    [[nodiscard]] std::optional<PublishReport> publish(EventId                                          event,
                                                       std::shared_ptr<const std::vector<std::uint8_t>> payload) {
        const auto* route = registry_.snapshot()->find(event);
        if (route == nullptr) {
            return std::nullopt;
        }

        PublishReport report;
        if (route->subscribers.empty()) {
            return report;
        }

        const auto* data = payload ? payload->data() : nullptr;
        const auto  size = payload ? payload->size() : 0;
        if ((payload and payload->size() > std::numeric_limits<std::uint32_t>::max())
            or (route->schema.has_value() and (not payload or payload->empty()))
            or not payloadMatchesRoute(*route, data, size)) {
            report.rejected = route->subscribers.size();
            return report;
        }

        for (const auto& subscriber : route->subscribers) {
            PublishData entry;
            entry.event = event;
            entry.state = subscriber.get();
            entry.size  = payload ? static_cast<std::uint32_t>(payload->size()) : 0;
            entry.heap  = payload;

            // A consumer may pop the entry as soon as tryPush() returns.
            if (not eventQueue_.tryPush(std::move(entry))) {
                ++report.dropped;
                continue;
            }
            ++report.queued;
        }

        return report;
    }

    /// Processes exactly one queue entry.
    ///
    /// Safe to call from several worker threads at once: each call pops a different entry.
    ///
    /// @return the subscriber result, or std::nullopt if the queue is empty.
    [[nodiscard]] std::optional<Result> executeNext() {
        auto entry = eventQueue_.tryPop();
        if (not entry.has_value()) {
            return std::nullopt;
        }

        const auto* state = entry->state;
        if (state == nullptr or not state->alive.load(std::memory_order_acquire)) {
            return Result::REJECTED;
        }

        const auto payload = entry->size == 0
                                 ? Payload{}
                                 : Payload{entry->data(), static_cast<std::uint32_t>(entry->size)};
        return state->process(state->object, entry->event, payload);
    }

    /// Drains the queue, processing every entry.
    [[nodiscard]] DispatchReport executeAll() {
        DispatchReport total;

        while (const auto result = executeNext()) {
            if (*result == Result::COMPLETE) {
                ++total.completed;
            } else {
                ++total.rejected;
            }
        }

        return total;
    }

    /// @return the number of entries currently waiting in the queue.
    [[nodiscard]] std::size_t pendingCount() const noexcept {
        return eventQueue_.size();
    }

    // --- introspection -----------------------------------------------------------------------------

    [[nodiscard]] bool hasEvent(EventId event) const {
        return registry_.snapshot()->find(event) != nullptr;
    }

    [[nodiscard]] bool hasSubscriber(SubscriberId subscriber) const {
        return registry_.hasSubscriber(subscriber);
    }

    [[nodiscard]] std::size_t subscriberCount(EventId event) const {
        const auto* route = registry_.snapshot()->find(event);
        return route == nullptr ? 0 : route->subscribers.size();
    }

private:
    /// @return true when `data`/`size` may be dispatched to the subscribers of `route`.
    ///
    /// The file identifier and the binary schema are checked once per publish, not once per subscriber. Both
    /// checks are skipped when the schema does not carry them.
    [[nodiscard]] static bool payloadMatchesRoute(const RoutingSnapshot::Route& route,
                                                  const std::uint8_t*           data,
                                                  std::size_t                   size) {
        // A FlatBuffers file identifier is always four characters. Anything else is not a usable identifier, so
        // the check is skipped rather than rejecting every payload.
        constexpr std::size_t FILE_IDENTIFIER_LENGTH = 4;
        if (route.fileIdentifier.size() == FILE_IDENTIFIER_LENGTH
            and not hasFileIdentifier(data, size, route.fileIdentifier)) {
            return false;
        }
        if (route.binarySchema != nullptr and not verifyPayload(*route.binarySchema, data, size)) {
            return false;
        }
        return true;
    }

    /// Payloads up to this size live in the queue slot itself. 64 bytes covers the small control messages that
    /// dominate an event bus while keeping the slot (and therefore the whole 4096-entry queue) cache-friendly.
    static constexpr std::size_t INLINE_PAYLOAD_CAPACITY = 64;

    struct PublishData {
        EventId                event{};
        const SubscriberState* state{nullptr};
        std::uint32_t          size{0};
        std::array<std::uint8_t, INLINE_PAYLOAD_CAPACITY> inlineData{};
        std::shared_ptr<const std::vector<std::uint8_t>>   heap;

        /// @return the payload bytes, or nullptr for an empty payload.
        [[nodiscard]] const std::uint8_t* data() const noexcept {
            if (size == 0) {
                return nullptr;
            }
            return heap ? heap->data() : inlineData.data();
        }
    };

    Registry                                  registry_;
    ebe::detail::MpmcQueue<PublishData, 4096> eventQueue_;
};

}  // namespace ebe::impl
