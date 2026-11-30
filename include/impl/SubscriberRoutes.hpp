#pragma once

#include "Id.h"
#include "IdHash.hpp"
#include "SubscriberRecord.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ebe::impl {

/// Event -> subscribers index with per-route objects.
///
/// This is a plain data structure: it performs no locking beyond its own mutex and does not know
/// about the event, name or schema registries. The bus coordinates those.
///
/// Besides the event -> routes map it keeps the reverse subscriber -> routes index, so removing a
/// subscriber touches only the routes it is actually subscribed to.
class SubscriberRoutes {
public:
    using RouteList = std::vector<std::shared_ptr<Route>>;

    /// Subscribes `subscriber` to `event`.
    ///
    /// @return false if the subscription already exists.
    [[nodiscard]] bool subscribe(EventId event, SubscriberId subscriber, std::weak_ptr<Record> record) {
        std::unique_lock lg{mutex_};

        const auto routeIt = routes_.find(event);
        if (routeIt != routes_.end() and findRoute(*routeIt->second, subscriber) != routeIt->second->end()) {
            return false;
        }

        auto route        = std::make_shared<Route>();
        route->event      = event;
        route->subscriber = subscriber;
        route->record     = std::move(record);

        // Copy-on-write: publish() iterates a shared snapshot without holding the mutex, so the table
        // entry is replaced instead of being mutated in place.
        auto updated = routeIt == routes_.end() ? std::make_shared<RouteList>()
                                                : std::make_shared<RouteList>(*routeIt->second);
        updated->push_back(route);
        routes_[event] = std::move(updated);
        subscriptions_[subscriber].push_back(std::move(route));
        return true;
    }

    /// Convenience overload for callers that only need the routing structure.
    [[nodiscard]] bool subscribe(EventId event, SubscriberId subscriber) {
        return subscribe(event, subscriber, {});
    }

    /// Removes the subscription and marks its route dead.
    ///
    /// @return false if the subscription does not exist.
    [[nodiscard]] bool unsubscribe(EventId event, SubscriberId subscriber) {
        std::unique_lock lg{mutex_};

        const auto routeIt = routes_.find(event);
        if (routeIt == routes_.end()) {
            return false;
        }

        const auto& current = *routeIt->second;
        const auto  it      = findRoute(current, subscriber);
        if (it == current.end()) {
            return false;
        }

        (*it)->dead.store(true, std::memory_order_release);

        auto updated = std::make_shared<RouteList>();
        updated->reserve(current.size() - 1);
        for (const auto& route : current) {
            if (route != *it) {
                updated->push_back(route);
            }
        }
        if (updated->empty()) {
            routes_.erase(routeIt);
        } else {
            routeIt->second = std::move(updated);
        }

        const auto subscriptionIt = subscriptions_.find(subscriber);
        if (subscriptionIt != subscriptions_.end()) {
            auto& owned = subscriptionIt->second;
            owned.erase(std::remove_if(owned.begin(),
                                       owned.end(),
                                       [event](const std::shared_ptr<Route>& route) {
                                           return route->event == event;
                                       }),
                        owned.end());
            if (owned.empty()) {
                subscriptions_.erase(subscriptionIt);
            }
        }
        return true;
    }

    /// Removes every subscription of `event` and marks their routes dead.
    void removeEvent(EventId event) {
        std::unique_lock lg{mutex_};

        const auto routeIt = routes_.find(event);
        if (routeIt == routes_.end()) {
            return;
        }

        for (const auto& route : *routeIt->second) {
            route->dead.store(true, std::memory_order_release);
            const auto subscriptionIt = subscriptions_.find(route->subscriber);
            if (subscriptionIt == subscriptions_.end()) {
                continue;
            }
            auto& owned = subscriptionIt->second;
            owned.erase(std::remove_if(owned.begin(),
                                       owned.end(),
                                       [event](const std::shared_ptr<Route>& r) {
                                           return r->event == event;
                                       }),
                        owned.end());
            if (owned.empty()) {
                subscriptions_.erase(subscriptionIt);
            }
        }
        routes_.erase(routeIt);
    }

    /// Removes every subscription that references `subscriber` and marks their routes dead.
    void removeSubscriber(SubscriberId subscriber) {
        std::unique_lock lg{mutex_};

        const auto subscriptionIt = subscriptions_.find(subscriber);
        if (subscriptionIt == subscriptions_.end()) {
            return;
        }

        for (const auto& route : subscriptionIt->second) {
            route->dead.store(true, std::memory_order_release);
            const auto routeIt = routes_.find(route->event);
            if (routeIt == routes_.end()) {
                continue;
            }
            const auto& current = *routeIt->second;
            auto        updated = std::make_shared<RouteList>();
            updated->reserve(current.size());
            for (const auto& r : current) {
                if (r->subscriber != subscriber) {
                    updated->push_back(r);
                }
            }
            if (updated->empty()) {
                routes_.erase(routeIt);
            } else {
                routeIt->second = std::move(updated);
            }
        }
        subscriptions_.erase(subscriptionIt);
    }

    /// @return an immutable snapshot of the routes of `event`, or nullptr when the event has none.
    ///
    /// The snapshot is shared with the routing table: publish() iterates it without holding the
    /// mutex, and a concurrent subscribe/unsubscribe replaces the table entry instead of mutating the
    /// snapshot in place. Route::dead is atomic, so a snapshot taken before an unsubscribe still
    /// observes the removal.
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

    /// @return the number of events that currently have at least one subscriber.
    [[nodiscard]] std::size_t routeCount() const {
        std::shared_lock lg{mutex_};

        return routes_.size();
    }

private:
    [[nodiscard]] static RouteList::const_iterator findRoute(const RouteList& routes, SubscriberId subscriber) {
        return std::find_if(routes.begin(), routes.end(), [subscriber](const std::shared_ptr<Route>& route) {
            return route->subscriber == subscriber;
        });
    }

    mutable std::shared_mutex mutex_;

    std::unordered_map<EventId, std::shared_ptr<const RouteList>> routes_;
    std::unordered_map<SubscriberId, RouteList>                   subscriptions_;
};

}  // namespace ebe::impl
