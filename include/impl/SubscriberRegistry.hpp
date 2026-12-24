#pragma once

#include "Id.h"
#include "SubscriberRecord.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>

namespace ebe::impl {

/// Stores registered subscribers and their mailboxes. Plain data structure with its own mutex;
/// the event -> subscriber index lives in SubscriberRoutes.
class SubscriberRegistry {
public:
    /// @return std::nullopt if `process` is null or the id space is exhausted.
    ///
    /// `userData` is owned by the Subscriber when `onDestroy` is non-null; otherwise it is borrowed and
    /// must outlive every callback.
    [[nodiscard]] std::optional<SubscriberId> add(void*                 userData,
                                                  SubscriberProcessFn   process,
                                                  Subscriber::DestroyFn onDestroy) {
        if (process == nullptr) {
            return std::nullopt;
        }

        auto storage = Subscriber::create(userData, process, onDestroy);
        if (not storage.has_value()) {
            return std::nullopt;
        }

        auto record = std::make_shared<Record>(std::move(*storage));

        std::lock_guard lg{mutex_};
        if (nextId_ == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto id = SubscriberId{nextId_++};
        records_.emplace(id, std::move(record));
        return id;
    }

    /// Marks the subscriber dead, waits for a running callback and discards its mailbox.
    /// @return false if the subscriber is unknown.
    [[nodiscard]] bool remove(SubscriberId subscriberId) {
        std::shared_ptr<Record> removed;
        {
            std::lock_guard lg{mutex_};

            const auto it = records_.find(subscriberId);
            if (it == records_.end()) {
                return false;
            }
            removed = std::move(it->second);
            records_.erase(it);
        }

        // Outside the registry lock: a running callback may call back into the bus (e.g. publish()).
        removed->storage->die();

        {
            std::lock_guard lg{removed->mailbox.mutex};
            removed->mailbox.queue.clear();
        }
        return true;
    }

    /// @return the record of the subscriber, or nullptr if it is unknown.
    [[nodiscard]] std::shared_ptr<Record> find(SubscriberId subscriber) const {
        std::lock_guard lg{mutex_};

        const auto it = records_.find(subscriber);
        return it == records_.end() ? nullptr : it->second;
    }

    [[nodiscard]] bool contains(SubscriberId subscriber) const {
        std::lock_guard lg{mutex_};

        return records_.contains(subscriber);
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lg{mutex_};

        return records_.size();
    }

private:
    mutable std::mutex mutex_;

    std::uint64_t                                             nextId_{1u};
    std::unordered_map<SubscriberId, std::shared_ptr<Record>> records_;
};

}  // namespace ebe::impl
