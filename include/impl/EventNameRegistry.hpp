#pragma once

#include "TransparentStringHash.hpp"

#include "../Id.hpp"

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
/// threads must serialise access themselves (EventRegistry does so with its own mutex).
class EventNameRegistry {
public:
    /// Interns `name` and returns its handle.
    ///
    /// Idempotent: interning the same name twice returns the same identifier.
    ///
    /// @return std::nullopt if `name` is empty or the identifier space is exhausted.
    [[nodiscard]] std::optional<EventNameId> intern(std::string_view name) {
        if (name.empty()) {
            return std::nullopt;
        }

        if (const auto it = name2id.find(name); it != name2id.end()) {
            return it->second;
        }

        if (nextId == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto id = EventNameId{nextId++};
        name2id.emplace(std::string{name}, id);
        id2name.emplace(id.value, std::string{name});
        return id;
    }

    /// Removes an interned name.
    ///
    /// @return false if the name is unknown.
    [[nodiscard]] bool release(EventNameId id) {
        const auto it = id2name.find(id.value);
        if (it == id2name.end()) {
            return false;
        }

        name2id.erase(it->second);
        id2name.erase(it);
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
        const auto it = id2name.find(id.value);
        if (it == id2name.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    [[nodiscard]] std::size_t size() const {
        return name2id.size();
    }

private:
    std::uint64_t nextId{1u};

    std::unordered_map<std::string, EventNameId, detail::TransparentStringHash, std::equal_to<>> name2id;
    std::unordered_map<std::uint64_t, std::string>                                            id2name;
};

}  // namespace ebe::impl
