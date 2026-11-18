#pragma once

#include "Id.h"
#include "IdHash.hpp"

#include <cstddef>
#include <flat_set>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

namespace ebe::impl {

/// Event -> subscribers index.
///
/// This is a plain data structure: it performs no locking and does not know about the event, name or
/// schema registries. Registry coordinates those and owns the mutex.
///
/// Besides the event -> subscribers map it keeps the reverse subscriber -> events index, so removing a
/// subscriber touches only the events it is actually subscribed to instead of every event in the bus.
/// Both maps are updated together and always mirror each other.
class SubscriberRoutes {
public:
    /// Subscribes `subscriber` to `event`.
    ///
    /// @return false if the subscription already exists.
    [[nodiscard]] bool subscribe(EventId event, SubscriberId subscriber) {
        std::lock_guard lg{mutex_};

        const auto [_, success] = routes_[event].emplace(subscriber);
        if (success) {
            subscriptions_[subscriber].emplace(event);
        }
        return success;
    }

    /// Removes the subscription.
    ///
    /// @return false if the subscription does not exist.
    [[nodiscard]] bool unsubscribe(EventId event, SubscriberId subscriber) {
        std::lock_guard lg{mutex_};

        const auto routeIt = routes_.find(event);
        if (routeIt == routes_.end()) {
            return false;
        }
        if (not routeIt->second.erase(subscriber)) {
            return false;
        }

        const auto subscriptionIt = subscriptions_.find(subscriber);
        if (subscriptionIt != subscriptions_.end()) {
            subscriptionIt->second.erase(event);
            if (subscriptionIt->second.empty()) {
                subscriptions_.erase(subscriptionIt);
            }
        }
        if (routeIt->second.empty()) {
            routes_.erase(routeIt);
        }
        return true;
    }

    /// Removes every subscription of `event`.
    void removeEvent(EventId event) {
        std::lock_guard lg{mutex_};

        const auto routeIt = routes_.find(event);
        if (routeIt == routes_.end()) {
            return;
        }

        for (const auto subscriber : routeIt->second) {
            const auto subscriptionIt = subscriptions_.find(subscriber);
            if (subscriptionIt == subscriptions_.end()) {
                continue;
            }
            subscriptionIt->second.erase(event);
            if (subscriptionIt->second.empty()) {
                subscriptions_.erase(subscriptionIt);
            }
        }
        routes_.erase(routeIt);
    }

    /// Removes every subscription that references `subscriber`.
    void removeSubscriber(SubscriberId subscriber) {
        std::lock_guard lg{mutex_};

        const auto subscriptionIt = subscriptions_.find(subscriber);
        if (subscriptionIt == subscriptions_.end()) {
            return;
        }

        for (const auto event : subscriptionIt->second) {
            const auto routeIt = routes_.find(event);
            if (routeIt == routes_.end()) {
                continue;
            }
            routeIt->second.erase(subscriber);
            if (routeIt->second.empty()) {
                routes_.erase(routeIt);
            }
        }
        subscriptions_.erase(subscriptionIt);
    }

    /// @return a copy of the subscribers of `event`.
    [[nodiscard]] std::vector<SubscriberId> subscribersOf(EventId event) const {
        std::lock_guard lg{mutex_};

        const auto it = routes_.find(event);
        if (it == routes_.end()) {
            return {};
        }
        return {it->second.begin(), it->second.end()};
    }

    [[nodiscard]] std::size_t subscriberCount(EventId event) const {
        std::lock_guard lg{mutex_};

        const auto it = routes_.find(event);
        return it == routes_.end() ? 0 : it->second.size();
    }

    /// @return the number of events that currently have at least one subscriber.
    [[nodiscard]] std::size_t routeCount() const {
        std::lock_guard lg{mutex_};

        return routes_.size();
    }

private:
    mutable std::mutex mutex_;

    std::unordered_map<EventId, std::flat_set<SubscriberId>> routes_;

    /// Reverse of `routes`: the events every subscriber is subscribed to. Kept in sync with `routes` so that
    /// removeSubscriber() only visits the subscriber's own events.
    std::unordered_map<SubscriberId, std::flat_set<EventId>> subscriptions_;
};

}  // namespace ebe::impl
