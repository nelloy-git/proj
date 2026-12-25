#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>

/*
 * Thread-safe string interner: maps strings to stable numeric ids.
 *
 * This is the "string -> numeric id" table
 * - Ids are dense, start at 1 and never change; 0 is reserved as invalid_id.
 * - Entries are never removed, so ids and the strings returned by lookup()
 *   stay valid for the lifetime of the interner.
 * - All operations are thread-safe and share one fine-grained lock.
 */
namespace ebe::details {

class StringInterner {
public:
    using IdType = std::uint32_t;

    StringInterner() = default;

    StringInterner(const StringInterner&)            = delete;
    StringInterner& operator=(const StringInterner&) = delete;

    /*
     * Returns the stable id for text, interning it on first use.
     *
     * Throws std::length_error when the id space is exhausted and
     * std::bad_alloc when storage cannot be allocated; in both cases the
     * interner is left unchanged.
     */
    IdType intern(std::string_view text) {
        std::lock_guard lock(mutex_);
        if (const auto it = index_.find(text); it != index_.end()) {
            return it->second;
        }
        if (strings_.size() >= std::numeric_limits<IdType>::max()) {
            throw std::length_error("ebe::interner id space exhausted");
        }
        const IdType id = static_cast<IdType>(strings_.size()) + 1;
        strings_.emplace_back(text);
        try {
            index_.emplace(std::string_view(strings_.back()), id);
        } catch (...) {
            strings_.pop_back();
            throw;
        }
        return id;
    }

    /* Returns the id of text if it is already interned. */
    std::optional<IdType> find(std::string_view text) const {
        std::lock_guard lock(mutex_);
        if (const auto it = index_.find(text); it != index_.end()) {
            return it->second;
        }
        return std::nullopt;
    }

    /*
     * Returns the string interned under id, or nullptr when was never handed out.
     */
    const std::string* lookup(IdType id) const {
        std::lock_guard lock(mutex_);
        if (id > strings_.size()) {
            return nullptr;
        }
        return &strings_[id - 1];
    }

    /* Number of interned strings. */
    std::size_t size() const {
        std::lock_guard lock(mutex_);
        return strings_.size();
    }

private:
    mutable std::mutex                           mutex_;
    std::deque<std::string>                      strings_;
    std::unordered_map<std::string_view, IdType> index_;
};

}  // namespace ebe::details
