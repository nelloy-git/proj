#pragma once

#include "../Id.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <unordered_map>
#include <utility>

namespace ebe::impl {

/// Stores registered events and the name -> event index.
///
/// This is a plain data structure: it performs no locking and does not know about the name or
/// schema registries. Registry coordinates those and owns the mutex.
class EventRegistry {
public:
    struct EventDescriptor {
        std::uint64_t           id{0};
        EventNameId             nameId{0};
        std::optional<SchemaId> schema;
    };

    /// Adds an event for `nameId`.
    ///
    /// @return std::nullopt if an event is already registered for `nameId` or the identifier space
    ///         is exhausted.
    [[nodiscard]] std::optional<EventId> add(EventNameId nameId, std::optional<SchemaId> schema) {
        if (nameId2event.contains(nameId.value)) {
            return std::nullopt;
        }

        if (nextId == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto id = EventId{nextId++};
        nameId2event.emplace(nameId.value, id);
        events.emplace(id.value, EventDescriptor{.id = id.value, .nameId = nameId, .schema = schema});
        return id;
    }

    /// Removes the event and returns its descriptor so the caller can release the schema.
    ///
    /// @return std::nullopt if the event is unknown.
    [[nodiscard]] std::optional<EventDescriptor> remove(EventId event) {
        const auto it = events.find(event.value);
        if (it == events.end()) {
            return std::nullopt;
        }

        nameId2event.erase(it->second.nameId.value);
        auto descriptor = std::move(it->second);
        events.erase(it);
        return descriptor;
    }

    /// @return the event registered for `nameId`, or std::nullopt.
    [[nodiscard]] std::optional<EventId> find(EventNameId nameId) const {
        const auto it = nameId2event.find(nameId.value);
        if (it == nameId2event.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    /// @return a copy of the event descriptor, or std::nullopt if the event is unknown.
    [[nodiscard]] std::optional<EventDescriptor> describe(EventId event) const {
        const auto it = events.find(event.value);
        if (it == events.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    [[nodiscard]] std::size_t size() const {
        return events.size();
    }

private:
    std::uint64_t nextId{1u};

    std::unordered_map<std::uint64_t, EventId>         nameId2event;
    std::unordered_map<std::uint64_t, EventDescriptor> events;
};

}  // namespace ebe::impl
