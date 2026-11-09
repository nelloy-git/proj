#pragma once

#include <concepts>
#include <cstdint>
#include <functional>
#include <utility>

namespace ebe {

struct EventNameId {
    std::uint64_t value;

    bool operator==(const EventNameId&) const = default;
};

struct SchemaId {
    std::uint64_t value;

    bool operator==(const SchemaId&) const = default;
};

struct EventId {
    std::uint64_t value;

    bool operator==(const EventId&) const = default;
};

struct SubscriberId {
    std::uint64_t value;

    bool operator==(const SubscriberId&) const = default;
};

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

}  // namespace ebe

template <>
struct std::hash<ebe::EventNameId> : ebe::IdHash<ebe::EventNameId> { };

template <>
struct std::hash<ebe::SchemaId> : ebe::IdHash<ebe::SchemaId> { };

template <>
struct std::hash<ebe::EventId> : ebe::IdHash<ebe::EventId> { };

template <>
struct std::hash<ebe::SubscriberId> : ebe::IdHash<ebe::SubscriberId> { };
