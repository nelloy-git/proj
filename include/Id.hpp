#pragma once

#include <cstdint>

namespace ebe {

struct EventNameId {
    std::uint64_t value;
};

struct SchemaId {
    std::uint64_t value;
};

struct EventId {
    std::uint64_t value;
};

struct SubscriberId {
    std::uint64_t value;
};

}  // namespace ebe
