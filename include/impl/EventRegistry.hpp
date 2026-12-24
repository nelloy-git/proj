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

/// Interns (module, event name, internal id) triples into dense EventIds.
/// Plain data structure: it locks only for its own mutations.
class EventRegistry {
public:
    struct Descriptor {
        ::EventId         eventId;
        ::ModuleId        moduleId;
        ::StringId        name;
        ::EventInternalId internalId;
    };

    /// Not idempotent: an already interned triple is rejected; use find() for lookups.
    /// @return std::nullopt if the triple exists or the id space is exhausted.
    [[nodiscard]] std::optional<::EventId> add(::ModuleId moduleId, ::StringId eventName,
                                               ::EventInternalId internalId) {
        std::lock_guard lg{mutex_};

        if (nextId_ == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        auto&            byInternalId = byModule_[moduleId][eventName];
        const ::EventId eventId{nextId_};
        if (not byInternalId.emplace(internalId, eventId).second) {
            return std::nullopt;
        }

        ++nextId_;
        byId_.emplace(eventId, Descriptor{eventId, moduleId, eventName, internalId});
        return eventId;
    }

    /// Ids are never reused, so a released handle stays invalid forever.
    /// @return the descriptor of the removed event, or std::nullopt if it is unknown.
    [[nodiscard]] std::optional<Descriptor> release(::EventId event) {
        std::lock_guard lg{mutex_};

        const auto it = byId_.find(event);
        if (it == byId_.end()) {
            return std::nullopt;
        }

        auto descriptor = std::move(it->second);
        byId_.erase(it);
        dropFromIndex(descriptor);
        return descriptor;
    }

    [[nodiscard]] std::vector<::StringId> listEventNames(::ModuleId moduleId) const {
        std::lock_guard lg{mutex_};

        const auto moduleIt = byModule_.find(moduleId);
        if (moduleIt == byModule_.end()) {
            return {};
        }

        std::vector<::StringId> names;
        names.reserve(moduleIt->second.size());
        for (const auto& entry : moduleIt->second) {
            names.push_back(entry.first);
        }
        return names;
    }

    [[nodiscard]] std::optional<::EventId> find(::ModuleId moduleId, ::StringId eventName,
                                                ::EventInternalId internalId) const {
        const auto moduleIt = byModule_.find(moduleId);
        if (moduleIt == byModule_.end()) {
            return std::nullopt;
        }

        const auto nameIt = moduleIt->second.find(eventName);
        if (nameIt == moduleIt->second.end()) {
            return std::nullopt;
        }

        const auto internalIt = nameIt->second.find(internalId);
        if (internalIt == nameIt->second.end()) {
            return std::nullopt;
        }
        return internalIt->second;
    }

    [[nodiscard]] std::optional<Descriptor> describe(::EventId event) const {
        const auto it = byId_.find(event);
        return it == byId_.end() ? std::nullopt : std::optional<Descriptor>{it->second};
    }

    [[nodiscard]] std::size_t size() const {
        return byId_.size();
    }

private:
    using InternalIdToEventId = std::unordered_map<::EventInternalId, ::EventId>;
    using NameToInternalIds   = std::unordered_map<::StringId, InternalIdToEventId>;
    using ModuleToNames       = std::unordered_map<::ModuleId, NameToInternalIds>;

    void dropFromIndex(const Descriptor& descriptor) {
        const auto moduleIt = byModule_.find(descriptor.moduleId);
        assert(moduleIt != byModule_.end());
        if (moduleIt == byModule_.end()) {
            return;
        }

        const auto nameIt = moduleIt->second.find(descriptor.name);
        assert(nameIt != moduleIt->second.end());
        if (nameIt == moduleIt->second.end()) {
            return;
        }

        nameIt->second.erase(descriptor.internalId);
        if (not nameIt->second.empty()) {
            return;
        }

        moduleIt->second.erase(nameIt);
        if (moduleIt->second.empty()) {
            byModule_.erase(moduleIt);
        }
    }

    mutable std::mutex mutex_;
    std::uint64_t      nextId_{1u};

    ModuleToNames                             byModule_;
    std::unordered_map<::EventId, Descriptor> byId_;
};

}  // namespace ebe::impl
