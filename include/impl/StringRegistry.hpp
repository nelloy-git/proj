#pragma once

#include "Id.h"
#include "TransparentStringHash.hpp"

#include <cstddef>
#include <cstring>
#include <limits>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ebe::impl {

/// Append-only string interner backed by a monotonic arena.
///
/// Each distinct string is copied once into the arena; the lookup table stores views into it, so a view
/// returned by name() stays valid for the lifetime of the registry. There is deliberately no release():
/// ids are stable forever, which the routing snapshots rely on.
class StringRegistry {
public:
    using Value = decltype(StringId::value);

    struct InternResult {
        StringId id;
        bool     inserted;
    };

    StringRegistry() {
        idToName_.push_back({});
    }

    StringRegistry(const StringRegistry&)            = delete;
    StringRegistry& operator=(const StringRegistry&) = delete;
    StringRegistry(StringRegistry&&)                 = delete;
    StringRegistry& operator=(StringRegistry&&)      = delete;

    /// Idempotent: interning a known string returns its id with `inserted == false`.
    /// @return std::nullopt for an empty string or an exhausted id space.
    [[nodiscard]] std::optional<InternResult> intern(std::string_view str) {
        if (str.empty()) {
            return std::nullopt;
        }

        std::lock_guard lg{mutex_};
        if (const auto it = nameToId_.find(str); it != nameToId_.end()) {
            return InternResult{it->second, false};
        }

        if (nextId_ == std::numeric_limits<Value>::max()) {
            return std::nullopt;
        }

        auto* const bytes = static_cast<char*>(arena_.allocate(str.size(), alignof(char)));
        std::memcpy(bytes, str.data(), str.size());
        const std::string_view stored{bytes, str.size()};

        const StringId id{nextId_};
        idToName_.push_back(stored);

        const auto [it, inserted] = nameToId_.emplace(stored, id);
        if (not inserted) {
            idToName_.pop_back();
            return InternResult{it->second, false};
        }

        ++nextId_;
        return InternResult{id, true};
    }

    /// @return the id of an already interned string, or std::nullopt.
    [[nodiscard]] std::optional<StringId> find(std::string_view str) const {
        std::lock_guard lg{mutex_};

        const auto it = nameToId_.find(str);
        if (it == nameToId_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    /// @return the interned string behind `id`, or std::nullopt.
    [[nodiscard]] std::optional<std::string_view> name(StringId id) const {
        std::lock_guard lg{mutex_};

        const auto index = static_cast<std::size_t>(id.value);
        if (index == 0 or index >= idToName_.size()) {
            return std::nullopt;
        }
        return idToName_[index];
    }

    [[nodiscard]] bool contains(StringId id) const {
        std::lock_guard lg{mutex_};

        const auto index = static_cast<std::size_t>(id.value);
        return index > 0 and index < idToName_.size();
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lg{mutex_};

        return nameToId_.size();
    }

private:
    mutable std::mutex mutex_;

    // Declared first so that it outlives the containers holding views into it.
    std::pmr::monotonic_buffer_resource arena_;

    std::pmr::unordered_map<std::string_view, StringId, detail::TransparentStringHash, std::equal_to<>> nameToId_{
        &arena_};
    std::pmr::vector<std::string_view> idToName_{&arena_};

    Value nextId_{1u};
};

}  // namespace ebe::impl
