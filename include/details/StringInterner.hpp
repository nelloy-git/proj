#pragma once

#include "StrongType.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory_resource>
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
 * - Ids are dense, start at 1 and never change; INVALID_ID (0) is reserved.
 * - IdType is a StrongType, so a string id cannot be confused with any other
 *   integer id in the system.
 * - Entries are never removed, so ids and the strings returned by lookup()
 *   stay valid for the lifetime of the interner.
 * - All storage is pmr-based: the interner takes a std::pmr::memory_resource*
 *   (the default resource unless one is supplied), so it can share the same
 *   custom memory source as the rest of the system (see details/Allocator.hpp).
 *   The resource must outlive the interner.
 * - All operations are thread-safe and share one fine-grained lock.
 */
namespace ebe::details {

class StringInterner {
public:
    struct IdTag { };
    using IdType = StrongType<std::uint32_t, IdTag>;

    /* Reserved id that is never handed out by intern(). */
    static constexpr IdType INVALID_ID{};
    static_assert(INVALID_ID.value() == 0, "INVALID_ID must be zero");

    /*
     * resource must outlive the interner. When nullptr is passed, the current
     * default resource is captured at construction time.
     */
    explicit StringInterner(std::pmr::memory_resource* resource = std::pmr::get_default_resource())
        : resource_(resource != nullptr ? resource : std::pmr::get_default_resource())
        , strings_(resource_)
        , index_(resource_) { }

    // Non-copyable and non-movable: the interner owns a mutex and stable
    // storage. Share it by reference or pointer instead.
    StringInterner(const StringInterner&)            = delete;
    StringInterner& operator=(const StringInterner&) = delete;
    StringInterner(StringInterner&&)                 = delete;
    StringInterner& operator=(StringInterner&&)      = delete;

    ~StringInterner() = default;

    /*
     * Returns the stable id for text, interning it on first use.
     *
     * Throws std::length_error when the id space is exhausted and
     * std::bad_alloc when storage cannot be allocated; in both cases the
     * interner is left unchanged.
     */
    IdType intern(std::string_view text) {
        std::scoped_lock lock(mutex_);
        if (const auto it = index_.find(text); it != index_.end()) {
            return it->second;
        }
        if (strings_.size() >= std::numeric_limits<IdType::value_type>::max()) {
            throw std::length_error("ebe::interner id space exhausted");
        }
        const IdType id{static_cast<IdType::value_type>(strings_.size()) + 1};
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
        std::scoped_lock lock(mutex_);
        if (const auto it = index_.find(text); it != index_.end()) {
            return it->second;
        }
        return std::nullopt;
    }

    /*
     * Returns the string interned under id, or nullptr when id was never
     * handed out. INVALID_ID always yields nullptr.
     *
     * The returned pointer stays valid for the lifetime of the interner:
     * std::deque preserves references to elements when it grows or shrinks at
     * its ends, and entries are never removed.
     */
    const std::pmr::string* lookup(IdType id) const {
        std::scoped_lock lock(mutex_);
        if (id == INVALID_ID || id.value() > strings_.size()) {
            return nullptr;
        }
        return &strings_[id.value() - 1];
    }

    /* Number of interned strings. */
    std::size_t size() const {
        std::scoped_lock lock(mutex_);
        return strings_.size();
    }

private:
    mutable std::mutex         mutex_;
    std::pmr::memory_resource* resource_;
    // std::deque keeps references stable on push_back/pop_back, so the
    // string_view keys in index_ and pointers returned by lookup() stay valid.
    std::pmr::deque<std::pmr::string>                 strings_;
    std::pmr::unordered_map<std::string_view, IdType> index_;
};

}  // namespace ebe::details
