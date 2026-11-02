#pragma once

#include "../Id.hpp"
#include "EventNameRegistry.hpp"
#include "EventRegistry.hpp"
#include "SchemaRegistry.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>

namespace ebe::impl {

/// Composition root for event names, schemas and events.
///
/// `EventNameRegistry`, `SchemaRegistry` and `EventRegistry` are unsynchronised data structures; this
/// class serialises access to them with a single `shared_mutex`. Keeping one lock here makes the
/// cross-cutting invariants atomic: a name cannot be released while an event uses it, and a schema
/// cannot be released while an event references it.
class Registry {
public:
    using SchemaDescriptor = SchemaRegistry::SchemaDescriptor;

    struct EventDescriptor {
        std::uint64_t           id{0};
        std::string             name;
        std::optional<SchemaId> schema;
    };

    // --- names -------------------------------------------------------------------------------------

    /// Interns `eventName` and returns its handle.
    ///
    /// Idempotent: registering the same name twice returns the same identifier, so callers may
    /// register unconditionally.
    ///
    /// @return std::nullopt if `eventName` is empty or the identifier space is exhausted.
    [[nodiscard]] std::optional<EventNameId> registerEventName(std::string_view eventName) {
        std::unique_lock lock{mutex};
        return names_.intern(eventName);
    }

    /// Removes an interned name.
    ///
    /// @return false if the name is unknown or an event is still registered under it. Unregister the
    ///         event first with unregisterEvent().
    [[nodiscard]] bool unregisterEventName(EventNameId eventNameId) {
        std::unique_lock lock{mutex};

        if (events_.find(eventNameId).has_value()) {
            return false;
        }
        return names_.release(eventNameId);
    }

    /// @return the handle of an already interned name, or std::nullopt.
    [[nodiscard]] std::optional<EventNameId> findEventName(std::string_view eventName) const {
        std::shared_lock lock{mutex};
        return names_.find(eventName);
    }

    [[nodiscard]] std::size_t eventNameCount() const {
        std::shared_lock lock{mutex};
        return names_.size();
    }

    // --- schemas -----------------------------------------------------------------------------------

    /// Registers a schema identified by the pair (name, version).
    ///
    /// Idempotent for the same `fileIdentifier`; a different `fileIdentifier` for an already
    /// registered (name, version) is a conflict and is rejected.
    ///
    /// @return std::nullopt if `name` is empty, the (name, version) pair is already registered with a
    ///         different file identifier, or the identifier space is exhausted.
    [[nodiscard]] std::optional<SchemaId> registerSchema(std::string_view name,
                                                         std::uint32_t    version,
                                                         std::string_view fileIdentifier) {
        std::unique_lock lock{mutex};
        return schemas_.registerSchema(name, version, fileIdentifier);
    }

    /// Removes a schema.
    ///
    /// @return false if the schema is unknown or an event still references it. Unregister the events
    ///         first with unregisterEvent().
    [[nodiscard]] bool unregisterSchema(SchemaId schema) {
        std::unique_lock lock{mutex};
        return schemas_.unregisterSchema(schema);
    }

    /// @return the handle of the schema registered under (name, version), or std::nullopt.
    [[nodiscard]] std::optional<SchemaId> findSchema(std::string_view name, std::uint32_t version) const {
        std::shared_lock lock{mutex};
        return schemas_.findSchema(name, version);
    }

    /// @return a copy of the schema descriptor, or std::nullopt if the schema is unknown.
    [[nodiscard]] std::optional<SchemaDescriptor> describeSchema(SchemaId schema) const {
        std::shared_lock lock{mutex};
        return schemas_.describeSchema(schema);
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
    /// not leave a schema behind.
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

        const auto nameId = names_.find(name);
        if (nameId.has_value() and events_.find(*nameId).has_value()) {
            return std::nullopt;
        }

        const auto schema = schemas_.registerSchema(schemaName, version, fileIdentifier);
        if (not schema.has_value()) {
            return std::nullopt;
        }

        return registerEventLocked(name, schema);
    }

    /// Removes the event. The name stays interned and may be reused by a later registerEvent().
    ///
    /// @return false if the event is unknown.
    [[nodiscard]] bool unregisterEvent(EventId event) {
        std::unique_lock lock{mutex};

        const auto descriptor = events_.remove(event);
        if (not descriptor.has_value()) {
            return false;
        }

        if (descriptor->schema.has_value()) {
            static_cast<void>(schemas_.release(*descriptor->schema));
        }
        return true;
    }

    /// @return the event registered under `eventName`, or std::nullopt.
    [[nodiscard]] std::optional<EventId> findEvent(std::string_view eventName) const {
        std::shared_lock lock{mutex};

        const auto nameId = names_.find(eventName);
        if (not nameId.has_value()) {
            return std::nullopt;
        }
        return events_.find(*nameId);
    }

    /// @return a copy of the event descriptor, or std::nullopt if the event is unknown.
    [[nodiscard]] std::optional<EventDescriptor> describe(EventId event) const {
        std::shared_lock lock{mutex};

        const auto descriptor = events_.describe(event);
        if (not descriptor.has_value()) {
            return std::nullopt;
        }

        const auto name = names_.name(descriptor->nameId);
        if (not name.has_value()) {
            return std::nullopt;
        }

        return EventDescriptor{
            .id     = descriptor->id,
            .name   = *name,
            .schema = descriptor->schema,
        };
    }

    [[nodiscard]] std::size_t eventCount() const {
        std::shared_lock lock{mutex};
        return events_.size();
    }

private:
    /// Caller must hold `mutex` exclusively.
    [[nodiscard]] std::optional<EventId> registerEventLocked(std::string_view        name,
                                                             std::optional<SchemaId> schema) {
        if (name.empty()) {
            return std::nullopt;
        }

        if (schema.has_value() and not schemas_.contains(*schema)) {
            return std::nullopt;
        }

        const auto nameId = names_.intern(name);
        if (not nameId.has_value()) {
            return std::nullopt;
        }

        const auto event = events_.add(*nameId, schema);
        if (not event.has_value()) {
            return std::nullopt;
        }

        if (schema.has_value()) {
            static_cast<void>(schemas_.acquire(*schema));
        }
        return event;
    }

    mutable std::shared_mutex mutex;

    EventNameRegistry names_;
    SchemaRegistry    schemas_;
    EventRegistry     events_;
};

}  // namespace ebe::impl
