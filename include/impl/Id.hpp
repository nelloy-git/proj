#pragma once

#include <concepts>
#include <cstdint>
#include <functional>
#include <utility>

#ifdef __cplusplus
extern "C" {
#endif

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

template <IsId T>
struct IdHash {
    std::size_t operator()(const T& id) const noexcept {
        return id.value;
    }
};

}  // namespace ebe

#ifdef __cplusplus
}  /* extern "C" */
#endif