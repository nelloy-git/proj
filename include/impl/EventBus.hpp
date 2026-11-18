#pragma once

#include "../detail/MpmcQueue.hpp"
#include "EventRegistry.hpp"
#include "ModuleRegistry.hpp"
#include "Payload.hpp"
#include "SchemaRegistry.hpp"
#include "StringRegistry.hpp"
#include "Subscriber.hpp"
#include "SubscriberRegistry.hpp"
#include "SubscriberRoutes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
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
/// The bus is the composition root for the individual registries. It owns the string, module, event name,
/// schema, event, subscriber and routing registries and serialises the operations that span more than one of
/// them with a single mutex. The registries that are safe to use on their own (StringRegistry, ModuleRegistry,
/// SubscriberRegistry, SubscriberRoutes) keep their own locks.
///
/// Events are identified by the triple (module, event name, internal id). The name-based overloads are
/// convenience wrappers that use a reserved module and internal id, so a caller that does not need modules can
/// keep using plain event names.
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
    /// Snapshot of a registered event.
    ///
    /// `schemaId` is kept for source compatibility with the previous API. Events no longer carry a schema:
    /// schema validation was removed from the bus, so the field is always std::nullopt.
    struct EventDescriptor {
        EventId                 id{};
        std::optional<SchemaId> schemaId;
        ModuleId                moduleId{};
        StringId                name{};
        EventInternalId         internalId{};
    };

    using SchemaDescriptor = SchemaRegistry::Descriptor;

    EventBus()  = default;
    ~EventBus() = default;

    EventBus(const EventBus&)            = delete;
    EventBus& operator=(const EventBus&) = delete;
    EventBus(EventBus&&)                 = delete;
    EventBus& operator=(EventBus&&)      = delete;

    /// Module used by the name-based C API, which has no module concept.
    [[nodiscard]] static constexpr ModuleId defaultModule() noexcept {
        return ModuleId{0};
    }

    /// Internal id used by the name-based C API, which has no internal-id concept.
    [[nodiscard]] static constexpr EventInternalId defaultInternalId() noexcept {
        return EventInternalId{0};
    }

    // --- strings -----------------------------------------------------------------------------------

    /// Interns `str` and returns its handle.
    ///
    /// Idempotent: registering an already interned string returns the existing handle.
    ///
    /// @return std::nullopt if `str` is empty or the identifier space is exhausted.
    [[nodiscard]] std::optional<StringId> internString(std::string_view str) {
        const auto result = strings_.intern(str);
        if (not result.has_value()) {
            return std::nullopt;
        }
        return result->id;
    }

    [[nodiscard]] std::optional<StringId> findString(std::string_view str) const {
        return strings_.find(str);
    }

    [[nodiscard]] std::size_t stringCount() const {
        return strings_.size();
    }

    // --- modules -----------------------------------------------------------------------------------

    /// Registers a module under an already interned name.
    ///
    /// @return std::nullopt if `name` is not a registered string or the module is already registered.
    [[nodiscard]] std::optional<ModuleId> registerModule(StringId name) {
        if (not strings_.contains(name)) {
            return std::nullopt;
        }
        return modules_.intern(name);
    }

    /// Removes a module.
    ///
    /// @return false if the module is unknown or an event is still registered in it. Unregister the events
    ///         first with unregisterEvent().
    [[nodiscard]] bool unregisterModule(ModuleId module) {
        std::lock_guard lg{mutex_};

        if (const auto it = moduleEventCounts_.find(module); it != moduleEventCounts_.end() and it->second != 0) {
            return false;
        }
        return modules_.release(module).has_value();
    }

    [[nodiscard]] std::optional<ModuleId> findModule(StringId name) const {
        std::lock_guard lg{mutex_};
        return modules_.find(name);
    }

    [[nodiscard]] std::size_t moduleCount() const {
        std::lock_guard lg{mutex_};
        return modules_.size();
    }

    // --- schemas -----------------------------------------------------------------------------------

    [[nodiscard]] std::optional<SchemaId> registerSchema(ModuleId                      module,
                                                         StringId                      name,
                                                         std::span<const std::uint8_t> binarySchema) {
        std::lock_guard lg{mutex_};

        const auto schema = schemas_.add(module, name, binarySchema);
        if (schema.has_value()) {
            if (const auto descriptor = schemas_.describe(*schema); descriptor.has_value()) {
                schemaByFingerprint_.emplace(descriptor->fingerprint, *schema);
            }
        }
        return schema;
    }

    [[nodiscard]] bool unregisterSchema(SchemaId schema) {
        std::lock_guard lg{mutex_};

        const auto descriptor = schemas_.release(schema);
        if (not descriptor.has_value()) {
            return false;
        }

        const auto [first, last] = schemaByFingerprint_.equal_range(descriptor->fingerprint);
        for (auto it = first; it != last; ++it) {
            if (it->second == schema) {
                schemaByFingerprint_.erase(it);
                break;
            }
        }
        return true;
    }

    [[nodiscard]] std::optional<SchemaId> findSchema(ModuleId module, StringId name) const {
        std::lock_guard lg{mutex_};
        return schemas_.find(module, name);
    }

    [[nodiscard]] std::vector<StringId> schemaNames(ModuleId module) const {
        std::lock_guard lg{mutex_};
        return schemas_.listSchemaNames(module);
    }

    [[nodiscard]] std::optional<SchemaId> findSchemaByFingerprint(std::uint64_t fingerprint) const {
        std::lock_guard lg{mutex_};

        const auto it = schemaByFingerprint_.find(fingerprint);
        if (it == schemaByFingerprint_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    [[nodiscard]] std::optional<SchemaDescriptor> describeSchema(SchemaId schema) const {
        std::lock_guard lg{mutex_};
        return schemas_.describe(schema);
    }

    [[nodiscard]] std::optional<std::uint64_t> schemaFingerprint(SchemaId schema) const {
        std::lock_guard lg{mutex_};

        const auto descriptor = schemas_.describe(schema);
        if (not descriptor.has_value()) {
            return std::nullopt;
        }
        return descriptor->fingerprint;
    }

    /// The bytes stay valid while the schema is registered and has not been released.
    [[nodiscard]] std::optional<std::span<const std::uint8_t>> schemaBinary(SchemaId schema) const {
        std::lock_guard lg{mutex_};

        const auto descriptor = schemas_.describe(schema);
        if (not descriptor.has_value() or descriptor->binarySchema == nullptr) {
            return std::nullopt;
        }
        return std::span<const std::uint8_t>{*descriptor->binarySchema};
    }

    [[nodiscard]] std::optional<bool> schemasEqual(SchemaId lhs, SchemaId rhs) const {
        std::lock_guard lg{mutex_};
        return schemas_.equal(lhs, rhs);
    }

    [[nodiscard]] bool containsSchema(SchemaId schema) const {
        std::lock_guard lg{mutex_};
        return schemas_.contains(schema);
    }

    [[nodiscard]] std::size_t schemaCount() const {
        std::lock_guard lg{mutex_};
        return schemas_.size();
    }

    // --- events ------------------------------------------------------------------------------------

    /// Registers an event identified by (module, name, internalId).
    ///
    /// `name` must already be interned with registerString().
    ///
    /// @return std::nullopt if `name` is not a registered string, the triple is already registered, or the
    ///         identifier space is exhausted.
    [[nodiscard]] std::optional<EventId> registerEvent(ModuleId module, StringId name, EventInternalId internalId) {
        std::lock_guard lg{mutex_};
        return registerEventLocked(module, name, internalId);
    }

    /// Removes the event and every subscription that references it.
    [[nodiscard]] bool unregisterEvent(EventId event) {
        std::lock_guard lg{mutex_};

        const auto descriptor = events_.release(event);
        if (not descriptor.has_value()) {
            return false;
        }

        routes_.removeEvent(event);

        if (const auto moduleIt = moduleEventCounts_.find(descriptor->moduleId); moduleIt != moduleEventCounts_.end()) {
            if (--moduleIt->second == 0) {
                moduleEventCounts_.erase(moduleIt);
            }
        }

        return true;
    }

    [[nodiscard]] std::optional<EventId> findEvent(ModuleId module, StringId name, EventInternalId internalId) const {
        std::lock_guard lg{mutex_};
        return events_.find(module, name, internalId);
    }

    [[nodiscard]] std::optional<EventDescriptor> describe(EventId event) const {
        std::lock_guard lg{mutex_};

        const auto descriptor = events_.describe(event);
        if (not descriptor.has_value()) {
            return std::nullopt;
        }

        return EventDescriptor{
            .id         = descriptor->eventId,
            .schemaId   = std::nullopt,
            .moduleId   = descriptor->moduleId,
            .name       = descriptor->name,
            .internalId = descriptor->internalId,
        };
    }

    /// @return the names of the events registered in `module`.
    [[nodiscard]] std::vector<StringId> eventNames(ModuleId module) const {
        return events_.listEventNames(module);
    }

    [[nodiscard]] std::size_t eventCount() const {
        std::lock_guard lg{mutex_};
        return events_.size();
    }

    // --- subscribers -------------------------------------------------------------------------------

    [[nodiscard]] std::optional<SubscriberId> registerSubscriber(void* object, SubscriberProcessFn process) {
        return subscribers_.add(object, process);
    }

    /// Removes the subscriber and every subscription that references it.
    ///
    /// Blocks until no callback is running, so the caller may destroy the subscriber's `object` once this
    /// returns.
    [[nodiscard]] bool unregisterSubscriber(SubscriberId subscriber) {
        if (not subscribers_.remove(subscriber)) {
            return false;
        }
        routes_.removeSubscriber(subscriber);
        return true;
    }

    [[nodiscard]] bool subscribe(EventId event, SubscriberId subscriber) {
        std::lock_guard lg{mutex_};

        if (not events_.describe(event).has_value()) {
            return false;
        }
        if (not subscribers_.contains(subscriber)) {
            return false;
        }
        return routes_.subscribe(event, subscriber);
    }

    [[nodiscard]] bool unsubscribe(EventId event, SubscriberId subscriber) {
        std::lock_guard lg{mutex_};

        if (not events_.describe(event).has_value()) {
            return false;
        }
        return routes_.unsubscribe(event, subscriber);
    }

    // --- publishing --------------------------------------------------------------------------------

    /// Copies `payload` once and appends one queue entry per subscriber of `event`.
    ///
    /// @return std::nullopt if the event is unknown; otherwise the per-subscriber outcome.
    [[nodiscard]] std::optional<PublishReport> publish(EventId event, Payload payload) {
        const auto subscriberIds = subscribersOf(event);
        if (not subscriberIds.has_value()) {
            return std::nullopt;
        }

        PublishReport report;
        if (subscriberIds->empty()) {
            return report;
        }

        if (payload.data == nullptr and payload.size != 0) {
            report.rejected = subscriberIds->size();
            return report;
        }

        // Large payloads are copied once and shared by every subscriber entry; small ones are copied into each
        // slot below, which is cheaper than a heap allocation plus a pointer chase on the consumer side.
        std::shared_ptr<const std::vector<std::uint8_t>> sharedBuffer;
        if (payload.size > INLINE_PAYLOAD_CAPACITY) {
            sharedBuffer = std::make_shared<const std::vector<std::uint8_t>>(payload.data, payload.data + payload.size);
        }

        for (const auto subscriber : *subscriberIds) {
            const auto state = subscribers_.describe(subscriber);
            if (state == nullptr) {
                ++report.rejected;
                continue;
            }

            PublishData entry;
            entry.event = event;
            entry.state = state;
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
        const auto subscriberIds = subscribersOf(event);
        if (not subscriberIds.has_value()) {
            return std::nullopt;
        }

        PublishReport report;
        if (subscriberIds->empty()) {
            return report;
        }

        const auto size = payload ? payload->size() : 0;
        if (size > std::numeric_limits<std::uint32_t>::max()) {
            report.rejected = subscriberIds->size();
            return report;
        }

        for (const auto subscriber : *subscriberIds) {
            const auto state = subscribers_.describe(subscriber);
            if (state == nullptr) {
                ++report.rejected;
                continue;
            }

            PublishData entry;
            entry.event = event;
            entry.state = state;
            entry.size  = static_cast<std::uint32_t>(size);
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

        // Keep the Subscriber alive for the whole callback: the entry owns a shared_ptr, so a concurrent
        // unregisterSubscriber() cannot destroy it under us.
        const auto state = entry->state;
        if (state == nullptr) {
            return Result::REJECTED;
        }

        const auto payload =
            entry->size == 0 ? Payload{} : Payload{entry->data(), static_cast<std::uint32_t>(entry->size)};
        return state->dispatch(entry->event, payload).value_or(Result::REJECTED);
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
        std::lock_guard lg{mutex_};
        return events_.describe(event).has_value();
    }

    [[nodiscard]] bool hasSubscriber(SubscriberId subscriber) const {
        return subscribers_.contains(subscriber);
    }

    [[nodiscard]] std::size_t subscriberCount(EventId event) const {
        return routes_.subscriberCount(event);
    }

private:
    /// Caller must hold `mutex_`.
    [[nodiscard]] std::optional<EventId> registerEventLocked(ModuleId        module,
                                                             StringId        name,
                                                             EventInternalId internalId) {
        if (not strings_.name(name).has_value()) {
            return std::nullopt;
        }

        const auto event = events_.add(module, name, internalId);
        if (not event.has_value()) {
            return std::nullopt;
        }

        ++moduleEventCounts_[module];
        return event;
    }

    /// @return the subscribers of `event`, or std::nullopt if the event is unknown.
    [[nodiscard]] std::optional<std::vector<SubscriberId>> subscribersOf(EventId event) const {
        std::lock_guard lg{mutex_};

        if (not events_.describe(event).has_value()) {
            return std::nullopt;
        }
        return routes_.subscribersOf(event);
    }

    /// Payloads up to this size live in the queue slot itself. 64 bytes covers the small control messages that
    /// dominate an event bus while keeping the slot (and therefore the whole 4096-entry queue) cache-friendly.
    static constexpr std::size_t INLINE_PAYLOAD_CAPACITY = 64;

    struct PublishData {
        EventId                                           event{};
        std::shared_ptr<const Subscriber<>>               state;
        std::uint32_t                                     size{0};
        std::array<std::uint8_t, INLINE_PAYLOAD_CAPACITY> inlineData{};
        std::shared_ptr<const std::vector<std::uint8_t>>  heap;

        /// @return the payload bytes, or nullptr for an empty payload.
        [[nodiscard]] const std::uint8_t* data() const noexcept {
            if (size == 0) {
                return nullptr;
            }
            return heap ? heap->data() : inlineData.data();
        }
    };

    mutable std::mutex mutex_;

    StringRegistry strings_;
    ModuleRegistry modules_;
    SchemaRegistry schemas_;
    EventRegistry  events_;

    SubscriberRegistry<> subscribers_;
    SubscriberRoutes     routes_;

    std::unordered_map<ModuleId, std::size_t> moduleEventCounts_;

    /// Canonical-content fingerprint to schema handle. Several schemas may share one fingerprint, so a lookup
    /// returns the first handle registered for it.
    std::unordered_multimap<std::uint64_t, SchemaId> schemaByFingerprint_;

    ebe::detail::MpmcQueue<PublishData, 4096> eventQueue_;
};

}  // namespace ebe::impl
