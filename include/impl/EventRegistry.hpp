#pragma once

#include "../Id.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <unordered_map>
#include <utility>

namespace ebe::impl {

/// Stores registered events and the event name -> event index.
///
/// Events are keyed by EventNameId: an event name identifies at most one event.
///
/// This is a plain data structure: it performs no locking and does not know about the name or
/// schema registries. Registry coordinates those and owns the mutex.
class EventRegistry {
public:
    struct EventDescriptor {
        EventId                 id;
        EventNameId             nameId;
        std::optional<SchemaId> schemaId;
    };

    /// Adds an event for `nameId`.
    ///
    /// @return std::nullopt if an event is already registered for `nameId` or the identifier space
    ///         is exhausted.
    [[nodiscard]] std::optional<EventId> add(EventNameId nameId, std::optional<SchemaId> schemaId) {
        if (name2event.contains(nameId)) {
            return std::nullopt;
        }

        if (nextId == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto      eventId = EventId{nextId++};
        EventDescriptor desc{
            .id       = eventId,
            .nameId   = nameId,
            .schemaId = schemaId,
        };

        name2event.emplace(nameId, eventId);
        eventId2desc.emplace(eventId, std::move(desc));
        return eventId;
    }

    /// Removes the event and returns its descriptor.
    ///
    /// @return std::nullopt if the event is unknown.
    std::optional<EventDescriptor> remove(EventId event) {
        const auto it = eventId2desc.find(event);
        if (it == eventId2desc.end()) {
            return std::nullopt;
        }

        auto descriptor = std::move(it->second);
        name2event.erase(descriptor.nameId);

        eventId2desc.erase(it);
        return descriptor;
    }

    /// @return the event registered for `nameId`, or std::nullopt.
    [[nodiscard]] std::optional<EventId> find(EventNameId nameId) const {
        const auto it = name2event.find(nameId);
        if (it == name2event.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    /// @return true if an event is registered under `nameId`.
    [[nodiscard]] bool contains(EventNameId nameId) const {
        return name2event.contains(nameId);
    }

    /// @return a copy of the event descriptor, or std::nullopt if the event is unknown.
    [[nodiscard]] std::optional<EventDescriptor> describe(EventId event) const {
        const auto it = eventId2desc.find(event);
        if (it == eventId2desc.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    /// @return true if at least one registered event references `schema`.
    ///
    /// Linear in the number of events: the registry keeps no per-schema index, so callers that need
    /// this answer often should maintain their own counter.
    [[nodiscard]] bool usesSchema(SchemaId schema) const {
        for (const auto& entry : eventId2desc) {
            if (entry.second.schemaId == schema) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] std::size_t size() const {
        return eventId2desc.size();
    }

    /// Invokes `fn(const EventDescriptor&)` for every registered event.
    template <typename Fn>
    void forEach(Fn&& fn) const {
        for (const auto& entry : eventId2desc) {
            fn(entry.second);
        }
    }

private:
    std::uint64_t nextId{1u};

    std::unordered_map<EventNameId, EventId>     name2event;
    std::unordered_map<EventId, EventDescriptor> eventId2desc;
};

}  // namespace ebe::impl
