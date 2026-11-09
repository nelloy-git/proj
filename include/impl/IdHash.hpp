#include "Id.hpp"

#include <functional>

namespace ebe {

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
struct std::hash<EventNameId> : ebe::IdHash<EventNameId> { };

template <>
struct std::hash<SchemaId> : ebe::IdHash<SchemaId> { };

template <>
struct std::hash<EventId> : ebe::IdHash<EventId> { };

template <>
struct std::hash<SubscriberId> : ebe::IdHash<SubscriberId> { };
