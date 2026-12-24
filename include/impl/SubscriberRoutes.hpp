#pragma once

#include "Id.h"
#include "IdHash.hpp"
#include "SubscriberRecord.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ebe::impl {

/// Event -> subscribers index with per-route objects.
///
/// Keeps both the event -> routes map and the reverse subscriber -> routes index. Route lists are
/// copy-on-write: publish() iterates a shared snapshot without holding the mutex.
class SubscriberRoutes {
public:
    using RouteList = std::vector<std::shared_ptr<Route>>;

    /// @return false if the subscription already exists.
    [[nodiscard]] bool subscribe(EventId event, SubscriberId subscriber, std::weak_ptr<Record> record) {
        std::unique_lock lg{mutex_};

        const auto routesIt = routes_.find(event);
        if (routesIt != routes_.end() and findRoute(*routesIt->second, subscriber) != routesIt->second->end()) {
            return false;
        }

        auto route        = std::make_shared<Route>();
        route->event      = event;
        route->subscriber = subscriber;
        route->record     = std::move(record);

        auto updated = routesIt == routes_.end() ? std::make_shared<RouteList>()
                                                 : std::make_shared<RouteList>(*routesIt->second);
        updated->push_back(route);
        routes_[event] = std::move(updated);
        subscriptions_[subscriber].push_back(std::move(route));
        return true;
    }

    [[nodiscard]] bool subscribe(EventId event, SubscriberId subscriber) {
        return subscribe(event, subscriber, {});
    }

    /// @return false if the subscription does not exist.
    [[nodiscard]] bool unsubscribe(EventId event, SubscriberId subscriber) {
        std::unique_lock lg{mutex_};

        const auto routesIt = routes_.find(event);
        if (routesIt == routes_.end()) {
            return false;
        }

        const auto routeIt = findRoute(*routesIt->second, subscriber);
        if (routeIt == routesIt->second->end()) {
            return false;
        }

        (*routeIt)->dead.store(true, std::memory_order_release);
        dropRoute(routesIt, subscriber);
        dropSubscriptions(subscriber, event);
        return true;
    }

    void removeEvent(EventId event) {
        std::unique_lock lg{mutex_};

        const auto routesIt = routes_.find(event);
        if (routesIt == routes_.end()) {
            return;
        }

        for (const auto& route : *routesIt->second) {
            route->dead.store(true, std::memory_order_release);
            dropSubscriptions(route->subscriber, event);
        }
        routes_.erase(routesIt);
    }

    void removeSubscriber(SubscriberId subscriber) {
        std::unique_lock lg{mutex_};

        const auto subscriptionsIt = subscriptions_.find(subscriber);
        if (subscriptionsIt == subscriptions_.end()) {
            return;
        }

        for (const auto& route : subscriptionsIt->second) {
            route->dead.store(true, std::memory_order_release);
            const auto routesIt = routes_.find(route->event);
            if (routesIt != routes_.end()) {
                dropRoute(routesIt, subscriber);
            }
        }
        subscriptions_.erase(subscriptionsIt);
    }

    /// @return an immutable snapshot of the routes of `event`, or nullptr when it has none.
    [[nodiscard]] std::shared_ptr<const RouteList> routesOf(EventId event) const {
        std::shared_lock lg{mutex_};

        const auto it = routes_.find(event);
        return it == routes_.end() ? nullptr : it->second;
    }

    /// @return a copy of the subscribers of `event`.
    [[nodiscard]] std::vector<SubscriberId> subscribersOf(EventId event) const {
        std::shared_lock lg{mutex_};

        const auto it = routes_.find(event);
        if (it == routes_.end()) {
            return {};
        }

        std::vector<SubscriberId> subscribers;
        subscribers.reserve(it->second->size());
        for (const auto& route : *it->second) {
            subscribers.push_back(route->subscriber);
        }
        return subscribers;
    }

    [[nodiscard]] std::size_t subscriberCount(EventId event) const {
        std::shared_lock lg{mutex_};

        const auto it = routes_.find(event);
        return it == routes_.end() ? 0 : it->second->size();
    }

    [[nodiscard]] std::size_t routeCount() const {
        std::shared_lock lg{mutex_};

        return routes_.size();
    }

private:
    using RouteMap = std::unordered_map<EventId, std::shared_ptr<const RouteList>>;

    [[nodiscard]] static RouteList::const_iterator findRoute(const RouteList& routes, SubscriberId subscriber) {
        return std::find_if(routes.begin(), routes.end(), [subscriber](const auto& route) {
            return route->subscriber == subscriber;
        });
    }

    /// Replaces the event's route list with a copy that omits `subscriber`.
    void dropRoute(RouteMap::iterator routesIt, SubscriberId subscriber) {
        auto updated = std::make_shared<RouteList>();
        updated->reserve(routesIt->second->size());
        std::copy_if(routesIt->second->begin(),
                     routesIt->second->end(),
                     std::back_inserter(*updated),
                     [subscriber](const auto& route) { return route->subscriber != subscriber; });

        if (updated->empty()) {
            routes_.erase(routesIt);
        } else {
            routesIt->second = std::move(updated);
        }
    }

    void dropSubscriptions(SubscriberId subscriber, EventId event) {
        const auto it = subscriptions_.find(subscriber);
        if (it == subscriptions_.end()) {
            return;
        }

        std::erase_if(it->second, [event](const auto& route) { return route->event == event; });
        if (it->second.empty()) {
            subscriptions_.erase(it);
        }
    }

    mutable std::shared_mutex mutex_;

    RouteMap                                    routes_;
    std::unordered_map<SubscriberId, RouteList> subscriptions_;
};

}  // namespace ebe::impl
