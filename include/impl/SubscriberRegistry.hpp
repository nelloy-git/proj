#pragma once

#include "Id.h"
#include "Subscriber.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace ebe::impl {

/// Stores registered subscribers.
///
/// This is a plain data structure: it performs no locking and does not know about the event, name or
/// schema registries. Registry coordinates those and owns the mutex. The event -> subscribers index
/// lives in SubscriberRoutes.
template <std::uint32_t CacheLineSize = 64>
class SubscriberRegistry {
public:
    using Subscriber = ebe::impl::Subscriber<CacheLineSize>;

    /// Adds a subscriber.
    ///
    /// `object` is not owned: it must outlive every callback. Call remove() (which blocks until quiescence)
    /// before destroying it.
    ///
    /// @return std::nullopt if `object` or `process` is null or the identifier space is exhausted.
    [[nodiscard]] std::optional<SubscriberId> add(void* object, SubscriberProcessFn process) {
        if (object == nullptr or process == nullptr) {
            return std::nullopt;
        }

        std::lock_guard lg{mutex_};
        if (nextId_ == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto id = SubscriberId{nextId_++};
        subscribers_.emplace(id, std::make_shared<Subscriber>(object, process));
        return id;
    }

    /// Removes the subscriber and marks its state dead.
    ///
    /// Blocks until no callback is running (die()), so the caller may destroy the subscriber's `object` once
    /// this returns. Entries already in the queue observe DEAD and are rejected.
    ///
    /// @return false if the subscriber is unknown. Callers that also own the event -> subscribers
    ///         index must drop the subscriber's routes themselves.
    [[nodiscard]] bool remove(SubscriberId subscriberId) {
        std::shared_ptr<Subscriber> removed;
        {
            std::lock_guard lg{mutex_};

            const auto it = subscribers_.find(subscriberId);
            if (it == subscribers_.end()) {
                return false;
            }
            removed = std::move(it->second);
            subscribers_.erase(it);
        }

        // Block outside the registry lock: a callback that is still running may call back into the bus (for
        // example publish()), and holding the lock here would deadlock with it.
        removed->die();
        return true;
    }

    /// @return the shared state of the subscriber, or nullptr if the subscriber is unknown.
    [[nodiscard]] std::shared_ptr<const Subscriber> describe(SubscriberId subscriber) const {
        std::lock_guard lg{mutex_};

        const auto      it = subscribers_.find(subscriber);
        return it == subscribers_.end() ? nullptr : it->second;
    }

    [[nodiscard]] bool contains(SubscriberId subscriber) const {
        std::lock_guard lg{mutex_};

        return subscribers_.contains(subscriber);
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lg{mutex_};
        
        return subscribers_.size();
    }

private:
    mutable std::mutex mutex_;

    std::uint64_t                                                 nextId_{1u};
    std::unordered_map<SubscriberId, std::shared_ptr<Subscriber>> subscribers_;
};

}  // namespace ebe::impl
