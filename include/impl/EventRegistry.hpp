#pragma once

#include "Id.h"
#include "IdHash.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ebe::impl {

/// Interns (module, event name, internal id) triples into dense `EventId`s.
///
/// This is a plain data structure: it performs no locking. Callers that share an instance between
/// threads must serialize access themselves.
class EventRegistry {
public:
    struct Descriptor {
        ::EventId         eventId;
        ::ModuleId        moduleId;
        ::StringId        name;
        ::EventInternalId internalId;
    };

    /// Interns the triple and returns its handle.
    ///
    /// Not idempotent: an already interned triple is rejected. Callers that only need the existing
    /// handle must use find().
    ///
    /// @return std::nullopt if the triple is already interned or the identifier space is exhausted.
    [[nodiscard]] std::optional<::EventId> add(::ModuleId        moduleId,
                                               ::StringId        eventName,
                                               ::EventInternalId eventInternalId) {
        std::lock_guard lg{mutex_};

        if (nextId == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        auto moduleIt = desc2id.find(moduleId);
        if (moduleIt == desc2id.end()) {
            moduleIt = desc2id.emplace(moduleId, EventName2EventIdMap{}).first;
        }

        auto nameIt = moduleIt->second.find(eventName);
        if (nameIt == moduleIt->second.end()) {
            nameIt = moduleIt->second.emplace(eventName, InternalId2EventIdMap{}).first;
        }

        const ::EventId eventId{nextId};
        const auto [internalIdIt, success] = nameIt->second.emplace(eventInternalId, eventId);
        if (not success) {
            return std::nullopt;
        }

        ++nextId;
        id2desc.emplace(eventId,
                        Descriptor{
                            .eventId    = eventId,
                            .moduleId   = moduleId,
                            .name       = eventName,
                            .internalId = eventInternalId,
                        });

        return eventId;
    }

    /// Releases the event and returns its descriptor.
    ///
    /// Ids are never reused: `nextId` keeps increasing, so a released handle stays invalid forever.
    ///
    /// @return std::nullopt if the event is unknown.
    [[nodiscard]] std::optional<Descriptor> release(::EventId event) {
        std::lock_guard lg{mutex_};

        const auto it = id2desc.find(event);
        if (it == id2desc.end()) {
            return std::nullopt;
        }

        auto desc = std::move(it->second);
        id2desc.erase(it);

        const auto moduleIt = desc2id.find(desc.moduleId);
        assert(moduleIt != desc2id.end());
        if (moduleIt == desc2id.end()) {
            return desc;
        }

        const auto nameIt = moduleIt->second.find(desc.name);
        assert(nameIt != moduleIt->second.end());
        if (nameIt == moduleIt->second.end()) {
            return desc;
        }

        nameIt->second.erase(desc.internalId);
        if (nameIt->second.empty()) {
            moduleIt->second.erase(nameIt);
            if (moduleIt->second.empty()) {
                desc2id.erase(moduleIt);
            }
        }

        return desc;
    }

    [[nodiscard]] std::vector<::StringId> listEventNames(::ModuleId moduleId) const {
        std::lock_guard lg{mutex_};

        const auto moduleIt = desc2id.find(moduleId);
        if (moduleIt == desc2id.end()) {
            return {};
        }

        std::vector<::StringId> list;
        for (const auto& [id, desc] : moduleIt->second) {
            list.emplace_back(id);
        }

        return list;
    }

    [[nodiscard]] std::optional<::EventId> find(::ModuleId        moduleId,
                                                ::StringId        eventName,
                                                ::EventInternalId eventInternalId) const {
        const auto moduleIt = desc2id.find(moduleId);
        if (moduleIt == desc2id.end()) {
            return std::nullopt;
        }

        const auto nameIt = moduleIt->second.find(eventName);
        if (nameIt == moduleIt->second.end()) {
            return std::nullopt;
        }

        const auto intIdIt = nameIt->second.find(eventInternalId);
        if (intIdIt == nameIt->second.end()) {
            return std::nullopt;
        }

        return intIdIt->second;
    }

    [[nodiscard]] std::optional<Descriptor> describe(::EventId event) const {
        const auto it = id2desc.find(event);
        if (it == id2desc.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    [[nodiscard]] std::size_t size() const {
        return id2desc.size();
    }

private:
    mutable std::mutex mutex_;
    std::uint64_t      nextId{1u};

    using InternalId2EventIdMap = std::unordered_map<::EventInternalId, ::EventId>;
    using EventName2EventIdMap  = std::unordered_map<::StringId, InternalId2EventIdMap>;
    using ModuleId2EventIdMap   = std::unordered_map<::ModuleId, EventName2EventIdMap>;

    ModuleId2EventIdMap                       desc2id;
    std::unordered_map<::EventId, Descriptor> id2desc;
};

}  // namespace ebe::impl
