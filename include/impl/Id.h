#pragma once

#include <stdint.h>

#ifdef __cplusplus
#include <compare>
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct StringId {
    uint64_t value;
#ifdef __cplusplus
    std::strong_ordering operator<=>(const StringId& other) const noexcept = default;
#endif
};

struct ModuleNameId {
    uint64_t value;
#ifdef __cplusplus
    std::strong_ordering operator<=>(const ModuleNameId& other) const noexcept = default;
#endif
};

struct ModuleId {
    uint64_t value;
#ifdef __cplusplus
    std::strong_ordering operator<=>(const ModuleId& other) const noexcept = default;
#endif
};

struct EventNameId {
    uint64_t value;
#ifdef __cplusplus
    std::strong_ordering operator<=>(const EventNameId& other) const noexcept = default;
#endif
};

struct EventInternalId {
    uint64_t value;
#ifdef __cplusplus
    std::strong_ordering operator<=>(const EventInternalId& other) const noexcept = default;
#endif
};

struct SchemaId {
    uint64_t value;
#ifdef __cplusplus
    std::strong_ordering operator<=>(const SchemaId& other) const noexcept = default;
#endif
};

struct EventId {
    uint64_t value;
#ifdef __cplusplus
    std::strong_ordering operator<=>(const EventId& other) const noexcept = default;
#endif
};

struct SubscriberId {
    uint64_t value;
#ifdef __cplusplus
    std::strong_ordering operator<=>(const SubscriberId& other) const noexcept = default;
#endif
};

#ifdef __cplusplus
} /* extern "C" */

namespace ebe {

// The public C++ API spells the identifiers in the `ebe` namespace; they are aliases of the C-compatible
// structs above, so a handle can move between the public API and the implementation without conversion.
using ::EventId;
using ::EventInternalId;
using ::EventNameId;
using ::ModuleId;
using ::ModuleNameId;
using ::SchemaId;
using ::StringId;
using ::SubscriberId;

}  // namespace ebe

#endif  // __cplusplus

