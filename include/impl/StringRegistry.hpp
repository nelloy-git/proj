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
/// Every distinct string is copied exactly once into a `std::pmr::monotonic_buffer_resource`; the
/// lookup table stores `std::string_view`s into that arena. The arena never moves or frees a block
/// it has handed out, so a view returned by name() stays valid for the lifetime of the registry,
/// even when the map rehashes or the arena grows.
///
/// There is deliberately no release(): ids are stable forever, which is what the routing snapshots
/// rely on. If a string must be reclaimed, use a refcounted registry instead.
///
/// This is a plain data structure: it performs no locking. Callers that share an instance between
/// threads must serialize access themselves.
class StringRegistry {
public:
    using Value = decltype(StringId::value);

    struct InternResult {
        StringId id;
        bool     inserted;
    };

    StringRegistry() {
        // Id 0 is never handed out, so index 0 of id2string_ stays empty.
        id2string_.push_back({});
    }

    // The arena is neither copyable nor movable, so the registry is not either.
    StringRegistry(const StringRegistry&)            = delete;
    StringRegistry& operator=(const StringRegistry&) = delete;
    StringRegistry(StringRegistry&&)                 = delete;
    StringRegistry& operator=(StringRegistry&&)      = delete;

    /// Interns `str` and returns its id.
    ///
    /// Idempotent: interning an already known string returns the existing id with `inserted ==
    /// false`. `std::nullopt` means `str` is empty or the identifier space is exhausted.
    [[nodiscard]] std::optional<InternResult> intern(std::string_view str) {
        if (str.empty()) {
            return std::nullopt;
        }

        std::lock_guard lg{mutex_};
        if (const auto it = string2id_.find(str); it != string2id_.end()) {
            return InternResult{it->second, false};
        }

        if (nextId_ == std::numeric_limits<Value>::max()) {
            return std::nullopt;
        }

        // Copy the bytes into the arena exactly once. monotonic_buffer_resource never moves or
        // frees a block it has handed out, so `stored` stays valid for the registry's lifetime.
        auto* const bytes = static_cast<char*>(arena_.allocate(str.size(), alignof(char)));
        std::memcpy(bytes, str.data(), str.size());
        const std::string_view stored{bytes, str.size()};

        const auto id = StringId{nextId_};

        // Grow the reverse index first: if it throws, the lookup table is untouched. If the
        // emplace below throws or reports a duplicate, pop_back() rolls the vector back.
        id2string_.push_back(stored);

        const auto [it, success] = string2id_.emplace(stored, id);
        if (not success) {
            // Unreachable: the lookup above already ruled out a duplicate and this structure is
            // not thread-safe.
            id2string_.pop_back();
            return InternResult{it->second, false};
        }

        ++nextId_;
        return InternResult{id, true};
    }

    /// @return the id of an already interned string, or std::nullopt.
    [[nodiscard]] std::optional<StringId> find(std::string_view str) const {
        std::lock_guard lg{mutex_};

        const auto it = string2id_.find(str);
        if (it == string2id_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    /// @return the interned string behind `id`, or std::nullopt.
    ///
    /// The returned view points into the arena and stays valid for the registry's lifetime.
    [[nodiscard]] std::optional<std::string_view> name(StringId id) const {
        std::lock_guard lg{mutex_};

        const auto index = static_cast<std::size_t>(id.value);
        if (index == 0 or index >= id2string_.size()) {
            return std::nullopt;
        }
        return id2string_[index];
    }

    [[nodiscard]] bool contains(StringId id) const {
        std::lock_guard lg{mutex_};
        return id.value > 0 and id.value < id2string_.size();
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lg{mutex_};
        return string2id_.size();
    }

private:
    mutable std::mutex mutex_;

    // Declared before the containers so that it outlives them: they hold views into its memory.
    std::pmr::monotonic_buffer_resource arena_;

    std::pmr::unordered_map<std::string_view, StringId, detail::TransparentStringHash, std::equal_to<>> string2id_{
        &arena_};
    std::pmr::vector<std::string_view> id2string_{&arena_};

    Value nextId_{1u};
};

}  // namespace ebe::impl
