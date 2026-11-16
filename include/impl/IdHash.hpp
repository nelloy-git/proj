#pragma once

#include "Id.h"

#include <cstdint>
#include <functional>

namespace ebe::impl {

template <typename T>
concept IsId = requires(T v) {
    { v.value } -> std::same_as<std::uint64_t&>;
};

template <IsId T>
struct IdHash {
    std::size_t operator()(const T& id) const noexcept {
        return id.value;
    }
};

// template <typename T>
// inline void hash_combine(std::size_t& seed, const T& v) {
//     std::hash<T> hasher;
//     seed ^= hasher(v) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
// }

// template <typename... Args>
// inline std::size_t hash_combine(const Args&... args) {
//     std::size_t seed = 0;
//     (..., hashCombine(seed, args));
//     return seed;
// }

}  // namespace ebe::impl

template <>
struct std::hash<StringId> : ebe::impl::IdHash<StringId> { };

template <>
struct std::hash<ModuleId> : ebe::impl::IdHash<ModuleId> { };

template <>
struct std::hash<EventNameId> : ebe::impl::IdHash<EventNameId> { };

template <>
struct std::hash<EventInternalId> : ebe::impl::IdHash<EventInternalId> { };

template <>
struct std::hash<SchemaId> : ebe::impl::IdHash<SchemaId> { };

template <>
struct std::hash<EventId> : ebe::impl::IdHash<EventId> { };

template <>
struct std::hash<SubscriberId> : ebe::impl::IdHash<SubscriberId> { };
