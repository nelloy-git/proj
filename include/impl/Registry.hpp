#pragma once

#include "../Id.hpp"
#include "EventNameRegistry.hpp"
#include "EventRegistry.hpp"
#include "RoutingSnapshot.hpp"
#include "SchemaRegistry.hpp"
#include "SubscriberRegistry.hpp"
#include "SubscriberRoutes.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string_view>
#include <vector>

namespace ebe::impl {

/// Composition root for event names, schemas, events and subscribers.
///
/// `EventNameRegistry`, `SchemaRegistry`, `EventRegistry`, `SubscriberRegistry` and `SubscriberRoutes`
/// are unsynchronised data structures; this class serialises access to them with a single
/// `shared_mutex`.
/// Keeping one lock here makes the cross-cutting invariants atomic: a name cannot be released while an event
/// uses it, a schema cannot be released while an event references it, and a subscription cannot outlive its
/// event or subscriber. The schema invariant is checked by scanning the registered events, because
/// SchemaRegistry keeps no reference counts.
class Registry {
public:
    using EventDescriptor      = EventRegistry::EventDescriptor;
    using SchemaDescriptor     = SchemaRegistry::SchemaDescriptor;

    Registry() {
        auto initial = std::make_unique<RoutingSnapshot>();
        snapshot_.store(initial.get(), std::memory_order_relaxed);
        snapshots_.push_back(std::move(initial));
    }

    /// @return the current immutable routing snapshot.
    ///
    /// The pointer stays valid for the lifetime of the registry, so the delivery path can read it without a
    /// lock and without copying anything.
    [[nodiscard]] const RoutingSnapshot* snapshot() const noexcept {
        return snapshot_.load(std::memory_order_acquire);
    }

    // --- names -------------------------------------------------------------------------------------

    /// Interns `eventName` and returns its handle.
    ///
    /// Not idempotent: registering an already interned name is rejected, so callers must check the
    /// result. Use findEventName() to look up the handle of a name that is already registered.
    ///
    /// @return std::nullopt if `eventName` is empty, already interned, or the identifier space is
    ///         exhausted.
    [[nodiscard]] std::optional<EventNameId> registerEventName(std::string_view eventName) {
        std::unique_lock lock{mutex};
        return eventNames_.add(eventName);
    }

    /// Removes an interned name.
    ///
    /// @return false if the name is unknown or an event is still registered under it. Unregister the
    ///         event first with unregisterEvent().
    [[nodiscard]] bool unregisterEventName(EventNameId eventNameId) {
        std::unique_lock lock{mutex};

        if (events_.contains(eventNameId)) {
            return false;
        }
        return eventNames_.remove(eventNameId);
    }

    /// @return the handle of an already interned name, or std::nullopt.
    [[nodiscard]] std::optional<EventNameId> findEventName(std::string_view eventName) const {
        std::shared_lock lock{mutex};
        return eventNames_.find(eventName);
    }

    [[nodiscard]] std::size_t eventNameCount() const {
        std::shared_lock lock{mutex};
        return eventNames_.size();
    }

    // --- schemas -----------------------------------------------------------------------------------

    /// Registers a schema identified by the pair (name, version).
    ///
    /// Not idempotent: an already registered (name, version) pair is rejected, even when
    /// `fileIdentifier` matches the registered one. Use findSchema() to look up the handle of a
    /// schema that is already registered.
    ///
    /// @return std::nullopt if `name` is empty, the (name, version) pair is already registered, or
    ///         the identifier space is exhausted.
    [[nodiscard]] std::optional<SchemaId> registerSchema(std::string_view name,
                                                         std::uint32_t    version,
                                                         std::string_view fileIdentifier) {
        std::unique_lock lock{mutex};
        return schemas_.add(name, version, fileIdentifier);
    }

    /// Removes a schema.
    ///
    /// @return false if the schema is unknown or an event still references it. Unregister the events
    ///         first with unregisterEvent().
    [[nodiscard]] bool unregisterSchema(SchemaId schema) {
        std::unique_lock lock{mutex};

        if (events_.usesSchema(schema)) {
            return false;
        }
        return schemas_.remove(schema);
    }

    /// @return the handle of the schema registered under (name, version), or std::nullopt.
    [[nodiscard]] std::optional<SchemaId> findSchema(std::string_view name, std::uint32_t version) const {
        std::shared_lock lock{mutex};
        return schemas_.find(name, version);
    }

    /// @return a copy of the schema descriptor, or std::nullopt if the schema is unknown.
    [[nodiscard]] std::optional<SchemaDescriptor> describeSchema(SchemaId schema) const {
        std::shared_lock lock{mutex};
        return schemas_.describe(schema);
    }

    [[nodiscard]] std::size_t schemaCount() const {
        std::shared_lock lock{mutex};
        return schemas_.size();
    }

    // --- events ------------------------------------------------------------------------------------

    /// Registers an event without a schema.
    ///
    /// @return std::nullopt if `name` is empty, an event is already registered under it, or the
    ///         identifier space is exhausted.
    [[nodiscard]] std::optional<EventId> registerEvent(std::string_view name) {
        std::unique_lock lock{mutex};
        return registerEventLocked(name, std::nullopt);
    }

    /// Registers an event under `name` that references an already registered `schema`.
    ///
    /// @return std::nullopt if `name` is empty, `schema` is unknown, an event is already registered
    ///         under `name`, or the identifier space is exhausted.
    [[nodiscard]] std::optional<EventId> registerEvent(std::string_view name, SchemaId schema) {
        std::unique_lock lock{mutex};
        return registerEventLocked(name, schema);
    }

    /// Registers an event together with the schema identified by (schemaName, version).
    ///
    /// Convenience overload for callers that do not need the schema handle. The schema is registered first,
    /// unless the event name is already taken: in that case nothing is modified, so a rejected duplicate does
    /// not leave a schema behind. An already registered (schemaName, version) pair is reused when its file
    /// identifier matches; a different file identifier is a conflict.
    ///
    /// @return std::nullopt if either name is empty, an event is already registered under `name`, the
    ///         (schemaName, version) pair is already registered with a different file identifier, or the
    ///         identifier space is exhausted.
    [[nodiscard]] std::optional<EventId> registerEvent(std::string_view name,
                                                       std::string_view schemaName,
                                                       std::uint32_t    version,
                                                       std::string_view fileIdentifier) {
        std::unique_lock lock{mutex};

        if (name.empty() or schemaName.empty()) {
            return std::nullopt;
        }

        const auto nameId = eventNames_.find(name);
        if (nameId.has_value() and events_.find(*nameId).has_value()) {
            return std::nullopt;
        }

        auto schema = schemas_.find(schemaName, version);
        if (schema.has_value()) {
            const auto existing = schemas_.describe(*schema);
            if (not existing.has_value() or existing->fileIdentifier != fileIdentifier) {
                return std::nullopt;
            }
        } else {
            schema = schemas_.add(schemaName, version, fileIdentifier);
            if (not schema.has_value()) {
                return std::nullopt;
            }
        }

        return registerEventLocked(name, schema);
    }

    /// Removes the event and every subscription that references it. The name stays interned and may be
    /// reused by a later registerEvent().
    ///
    /// @return the removed descriptor, or std::nullopt if the event is unknown.
    [[nodiscard]] std::optional<EventDescriptor> unregisterEvent(EventId eventId) {
        std::unique_lock lock{mutex};

        auto descriptor = events_.remove(eventId);
        if (not descriptor.has_value()) {
            return std::nullopt;
        }

        routes_.removeEvent(eventId);
        rebuildSnapshotLocked();
        return descriptor;
    }

    /// @return the event registered under `eventName`, or std::nullopt.
    [[nodiscard]] std::optional<EventId> findEvent(std::string_view eventName) const {
        std::shared_lock lock{mutex};

        const auto nameId = eventNames_.find(eventName);
        if (not nameId.has_value()) {
            return std::nullopt;
        }
        return events_.find(*nameId);
    }

    /// @return a copy of the event descriptor, or std::nullopt if the event is unknown.
    [[nodiscard]] std::optional<EventDescriptor> describeEvent(EventId event) const {
        std::shared_lock lock{mutex};
        return events_.describe(event);
    }

    [[nodiscard]] std::size_t eventCount() const {
        std::shared_lock lock{mutex};
        return events_.size();
    }

    // --- subscribers -------------------------------------------------------------------------------

    /// Registers a type-erased subscriber.
    ///
    /// @return std::nullopt if `object` or `process` is null or the identifier space is exhausted.
    [[nodiscard]] std::optional<SubscriberId> registerSubscriber(void* object, ProcessFn process) {
        std::unique_lock lock{mutex};
        return subscribers_.add(object, process);
    }

    /// Removes the subscriber and every subscription that references it.
    ///
    /// @return false if the subscriber is unknown.
    [[nodiscard]] bool unregisterSubscriber(SubscriberId subscriber) {
        std::unique_lock lock{mutex};

        if (not subscribers_.remove(subscriber)) {
            return false;
        }
        routes_.removeSubscriber(subscriber);
        rebuildSnapshotLocked();
        return true;
    }

    /// @return the shared state of the subscriber, or nullptr if the subscriber is unknown.
    [[nodiscard]] std::shared_ptr<const SubscriberState> describeSubscriber(SubscriberId subscriber) const {
        std::shared_lock lock{mutex};
        return subscribers_.describe(subscriber);
    }

    [[nodiscard]] bool hasSubscriber(SubscriberId subscriber) const {
        std::shared_lock lock{mutex};
        return subscribers_.contains(subscriber);
    }

    /// Subscribes `subscriber` to `event`.
    ///
    /// @return false if the event or the subscriber is unknown, or the subscription already exists.
    [[nodiscard]] bool subscribe(EventId event, SubscriberId subscriber) {
        std::unique_lock lock{mutex};

        if (not events_.describe(event).has_value()) {
            return false;
        }
        if (not subscribers_.contains(subscriber)) {
            return false;
        }
        if (not routes_.subscribe(event, subscriber)) {
            return false;
        }
        rebuildSnapshotLocked();
        return true;
    }

    /// Removes the subscription.
    ///
    /// @return false if the event is unknown or the subscriber is not subscribed to it.
    [[nodiscard]] bool unsubscribe(EventId event, SubscriberId subscriber) {
        std::unique_lock lock{mutex};

        if (not events_.describe(event).has_value()) {
            return false;
        }
        if (not routes_.unsubscribe(event, subscriber)) {
            return false;
        }
        rebuildSnapshotLocked();
        return true;
    }

    /// @return a copy of the subscribers of `event`.
    [[nodiscard]] std::vector<SubscriberId> subscribersOf(EventId event) const {
        std::shared_lock lock{mutex};
        return routes_.subscribersOf(event);
    }

    [[nodiscard]] std::size_t subscriberCount(EventId event) const {
        std::shared_lock lock{mutex};
        return routes_.subscriberCount(event);
    }

    [[nodiscard]] std::size_t subscriberCount() const {
        std::shared_lock lock{mutex};
        return subscribers_.size();
    }

private:
    /// Caller must hold `mutex` exclusively.
    [[nodiscard]] std::optional<EventId> registerEventLocked(std::string_view name, std::optional<SchemaId> schema) {
        if (name.empty()) {
            return std::nullopt;
        }

        if (schema.has_value() and not schemas_.contains(*schema)) {
            return std::nullopt;
        }

        // A name stays interned after its event is unregistered, so an existing handle is reused
        // instead of being registered again (which would be rejected as a duplicate).
        auto nameId = eventNames_.find(name);
        if (not nameId.has_value()) {
            nameId = eventNames_.add(name);
            if (not nameId.has_value()) {
                return std::nullopt;
            }
        }

        const auto event = events_.add(*nameId, schema);
        if (not event.has_value()) {
            return std::nullopt;
        }

        rebuildSnapshotLocked();
        return event;
    }

    /// Rebuilds the immutable routing snapshot. Caller must hold `mutex` exclusively.
    ///
    /// Every rebuild appends a new snapshot and publishes it with a single atomic store. Old snapshots are kept
    /// until the registry is destroyed, so a lock-free reader never observes a freed object. Registration
    /// happens at startup, so the total memory is bounded by the number of mutations.
    void rebuildSnapshotLocked() {
        auto snapshot = std::make_unique<RoutingSnapshot>();

        events_.forEach([&](const EventDescriptor& event) {
            RoutingSnapshot::Route route;
            route.schema = event.schemaId;
            for (const auto subscriber : routes_.subscribersOfView(event.id)) {
                auto state = subscribers_.describe(subscriber);
                if (state != nullptr) {
                    route.subscribers.push_back(std::move(state));
                }
            }
            snapshot->events.emplace(event.id.value, std::move(route));
        });

        const auto* raw = snapshot.get();
        snapshots_.push_back(std::move(snapshot));
        snapshot_.store(raw, std::memory_order_release);
    }

    mutable std::shared_mutex mutex;

    EventNameRegistry  eventNames_;
    SchemaRegistry     schemas_;
    EventRegistry      events_;
    SubscriberRegistry subscribers_;
    SubscriberRoutes   routes_;

    /// Immutable routing snapshots. Every rebuild appends a new one and publishes it with a single atomic
    /// store; old snapshots are kept until the registry is destroyed so that lock-free readers never observe a
    /// freed object.
    std::atomic<const RoutingSnapshot*>           snapshot_{nullptr};
    std::vector<std::unique_ptr<RoutingSnapshot>> snapshots_;
};

}  // namespace ebe::impl
