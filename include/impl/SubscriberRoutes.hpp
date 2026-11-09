#pragma once

#include "../Id.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace ebe::impl {

/// Event -> subscribers index.
///
/// This is a plain data structure: it performs no locking and does not know about the event, name or
/// schema registries. Registry coordinates those and owns the mutex.
class SubscriberRoutes {
public:
    /// Subscribes `subscriber` to `event`.
    ///
    /// @return false if the subscription already exists.
    [[nodiscard]] bool subscribe(EventId event, SubscriberId subscriber) {
        auto&      route    = routes[event.value];
        const auto existing = std::find_if(route.begin(), route.end(), [subscriber](SubscriberId candidate) {
            return candidate.value == subscriber.value;
        });
        if (existing != route.end()) {
            return false;
        }

        route.push_back(subscriber);
        return true;
    }

    /// Removes the subscription.
    ///
    /// @return false if the subscription does not exist.
    [[nodiscard]] bool unsubscribe(EventId event, SubscriberId subscriber) {
        const auto routeIt = routes.find(event.value);
        if (routeIt == routes.end()) {
            return false;
        }

        auto&      route    = routeIt->second;
        const auto existing = std::find_if(route.begin(), route.end(), [subscriber](SubscriberId candidate) {
            return candidate.value == subscriber.value;
        });
        if (existing == route.end()) {
            return false;
        }

        route.erase(existing);
        if (route.empty()) {
            routes.erase(routeIt);
        }
        return true;
    }

    /// Removes every subscription of `event`.
    void removeEvent(EventId event) {
        routes.erase(event.value);
    }

    /// Removes every subscription that references `subscriber`.
    void removeSubscriber(SubscriberId subscriber) {
        for (auto it = routes.begin(); it != routes.end();) {
            std::erase_if(it->second, [subscriber](SubscriberId candidate) {
                return candidate.value == subscriber.value;
            });
            if (it->second.empty()) {
                it = routes.erase(it);
            } else {
                ++it;
            }
        }
    }

    /// @return a copy of the subscribers of `event`.
    [[nodiscard]] std::vector<SubscriberId> subscribersOf(EventId event) const {
        const auto it = routes.find(event.value);
        if (it == routes.end()) {
            return {};
        }
        return it->second;
    }

    /// @return a view of the subscribers of `event`, without copying them.
    ///
    /// The view is valid until the next mutation of this index.
    [[nodiscard]] std::span<const SubscriberId> subscribersOfView(EventId event) const noexcept {
        const auto it = routes.find(event.value);
        if (it == routes.end()) {
            return {};
        }
        return it->second;
    }

    [[nodiscard]] std::size_t subscriberCount(EventId event) const {
        const auto it = routes.find(event.value);
        if (it == routes.end()) {
            return 0;
        }
        return it->second.size();
    }

    /// @return the number of events that currently have at least one subscriber.
    [[nodiscard]] std::size_t routeCount() const {
        return routes.size();
    }

private:
    std::unordered_map<std::uint64_t, std::vector<SubscriberId>> routes;
};

}  // namespace ebe::impl
