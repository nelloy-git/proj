#pragma once

#include "../Id.hpp"
#include "Payload.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <unordered_map>

namespace ebe::impl {

/// Outcome of a single subscriber invocation.
enum class Result {
    COMPLETE,  ///< The subscriber processed the event.
    REJECTED,  ///< The subscriber rejected the payload or failed to process it.
};

/// Type-erased subscriber entry point.
///
/// `object` is the pointer passed to SubscriberRegistry::add(). The callback may be invoked concurrently
/// from several worker threads, so it must be thread-safe.
using ProcessFn = Result (*)(void* object, EventId event, Payload payload);

/// Shared, atomically invalidated subscriber state.
///
/// The routing snapshot and the queue entries hold raw pointers to it. The registry keeps every state alive
/// until the bus is destroyed, so a pointer stays valid even after the subscriber is unregistered; `alive`
/// lets an in-flight entry notice the unregistration without taking a lock.
struct SubscriberState {
    void*             object{nullptr};
    ProcessFn         process{nullptr};
    std::atomic<bool> alive{true};
};

/// Stores registered subscribers.
///
/// This is a plain data structure: it performs no locking and does not know about the event, name or
/// schema registries. Registry coordinates those and owns the mutex. The event -> subscribers index
/// lives in SubscriberRoutes.
class SubscriberRegistry {
public:
    /// Adds a subscriber.
    ///
    /// @return std::nullopt if `object` or `process` is null or the identifier space is exhausted.
    [[nodiscard]] std::optional<SubscriberId> add(void* object, ProcessFn process) {
        if (object == nullptr or process == nullptr) {
            return std::nullopt;
        }

        if (nextId == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto id    = SubscriberId{nextId++};
        auto       state = std::make_shared<SubscriberState>();
        state->object    = object;
        state->process   = process;
        subscribers.emplace(id, std::move(state));
        return id;
    }

    /// Removes the subscriber and marks its state dead, so entries already in the queue are rejected.
    ///
    /// @return false if the subscriber is unknown. Callers that also own the event -> subscribers
    ///         index must drop the subscriber's routes themselves.
    [[nodiscard]] bool remove(SubscriberId subscriber) {
        const auto it = subscribers.find(subscriber);
        if (it == subscribers.end()) {
            return false;
        }
        it->second->alive.store(false, std::memory_order_release);
        subscribers.erase(it);
        return true;
    }

    /// @return the shared state of the subscriber, or nullptr if the subscriber is unknown.
    [[nodiscard]] std::shared_ptr<const SubscriberState> describe(SubscriberId subscriber) const {
        const auto it = subscribers.find(subscriber);
        return it == subscribers.end() ? nullptr : it->second;
    }

    [[nodiscard]] bool contains(SubscriberId subscriber) const {
        return subscribers.contains(subscriber);
    }

    [[nodiscard]] std::size_t size() const {
        return subscribers.size();
    }

private:
    std::uint64_t nextId{1u};

    std::unordered_map<SubscriberId, std::shared_ptr<SubscriberState>> subscribers;
};

}  // namespace ebe::impl
