#pragma once

#include "../Id.hpp"
#include "TransparentStringHash.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ebe::impl {

/// Interns event names into dense `EventNameId`s.
///
/// This is a plain data structure: it performs no locking. Callers that share an instance between
/// threads must serialize access themselves (EventRegistry does so with its own mutex).
class EventNameRegistry {
public:
    /// Adds `name` and returns its handle.
    ///
    /// Not idempotent: an already interned name is rejected. Callers that only need the existing
    /// handle must use find().
    ///
    /// @return std::nullopt if `name` is empty, already interned, or the identifier space is
    ///         exhausted.
    [[nodiscard]] std::optional<EventNameId> add(std::string_view name) {
        if (name.empty()) {
            return std::nullopt;
        }

        if (name2id.contains(name)) {
            return std::nullopt;
        }

        if (nextId == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto nameId = EventNameId{nextId++};
        const auto it     = name2id.emplace(std::string{name}, nameId).first;
        id2name.emplace(nameId, it->first);
        return nameId;
    }

    /// Removes the name by id and returns its.
    ///
    /// @return false if the name is unknown.
    [[nodiscard]] bool remove(EventNameId id) {
        const auto it = id2name.find(id);
        if (it == id2name.end()) {
            return false;
        }

        const std::string_view name = it->second;
        id2name.erase(it);

        // Heterogeneous erase is C++23; erase by iterator so this stays C++20.
        const auto nameIt = name2id.find(name);
        if (nameIt != name2id.end()) {
            name2id.erase(nameIt);
        }
        return true;
    }

    /// @return the handle of an already interned name, or std::nullopt.
    [[nodiscard]] std::optional<EventNameId> find(std::string_view name) const {
        const auto it = name2id.find(name);
        if (it == name2id.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    /// @return the interned name behind `id`, or std::nullopt.
    [[nodiscard]] std::optional<std::string> name(EventNameId id) const {
        const auto it = id2name.find(id);
        if (it == id2name.end()) {
            return std::nullopt;
        }
        return std::string{it->second};
    }

    [[nodiscard]] std::size_t size() const {
        return name2id.size();
    }

    EventNameRegistry() = default;

    // `id2name` holds non-owning views into the keys owned by `name2id`, so a copy would leave them
    // dangling. Moving is safe: node-based containers keep references valid.
    EventNameRegistry(const EventNameRegistry&)            = delete;
    EventNameRegistry& operator=(const EventNameRegistry&) = delete;
    EventNameRegistry(EventNameRegistry&&)                 = default;
    EventNameRegistry& operator=(EventNameRegistry&&)      = default;

private:
    std::uint64_t nextId{1u};

    std::unordered_map<std::string, EventNameId, detail::TransparentStringHash, std::equal_to<>> name2id;
    std::unordered_map<EventNameId, std::string_view>                                            id2name;
};

}  // namespace ebe::impl
