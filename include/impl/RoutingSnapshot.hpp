#pragma once

#include "../Id.hpp"
#include "BinarySchema.hpp"
#include "SubscriberRegistry.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ebe::impl {

/// Immutable view of everything the delivery path needs: which subscribers an event has and which schema it is
/// bound to.
///
/// Registry rebuilds the snapshot on every mutation and publishes it with a single atomic store, so publish()
/// and executeNext() never take a lock. A snapshot is never modified after it is published, and Registry keeps
/// every snapshot alive until it is destroyed, so a raw pointer into one stays valid for the lifetime of the
/// bus.
struct RoutingSnapshot {
    struct Route {
        std::optional<SchemaId>                             schema;
        std::vector<std::shared_ptr<const SubscriberState>> subscribers;

        /// Binary schema of `schema`, or nullptr when the schema was registered without one. The snapshot owns
        /// only the pointer: Registry keeps the BinarySchema alive for its whole lifetime, so the delivery path
        /// can verify a payload without a lock.
        const BinarySchema* binarySchema{nullptr};

        /// Copy of the schema's file identifier, empty when the schema has none. Copied rather than referenced
        /// because a snapshot outlives the schema it was built from.
        std::string fileIdentifier;
    };

    std::unordered_map<std::uint64_t, Route> events;

    /// @return the route of `event`, or nullptr if the event is not registered.
    [[nodiscard]] const Route* find(EventId event) const noexcept {
        const auto it = events.find(event.value);
        return it == events.end() ? nullptr : &it->second;
    }
};

}  // namespace ebe::impl
