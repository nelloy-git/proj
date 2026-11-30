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

/// Stores registered subscribers and their mailboxes.
///
/// This is a plain data structure: it performs no locking beyond its own mutex and does not know
/// about the event, name or schema registries. The event -> subscribers index lives in
/// SubscriberRoutes.
class SubscriberRegistry {
public:
    /// Adds a subscriber.
    ///
    /// `userData` is owned by the Subscriber when `onDestroy` is non-null; otherwise it is
    /// borrowed and must outlive every callback.
    ///
    /// @return std::nullopt if `process` is null or the identifier space is exhausted.
    [[nodiscard]] std::optional<SubscriberId> add(void*                     userData,
                                                  SubscriberProcessFn       process,
                                                  Subscriber<>::OnDestroyFn onDestroy) {
        if (process == nullptr) {
            return std::nullopt;
        }

        auto storage = Subscriber<>::create(userData, process, onDestroy);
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

    /// Removes the subscriber, marks its state dead and discards its mailbox.
    ///
    /// Blocks until no callback is running (die()), so the caller may destroy the subscriber's
    /// `userData` once this returns. Entries already in the injection queue observe dead and are
    /// dropped by the worker.
    ///
    /// @return false if the subscriber is unknown. Callers that also own the event -> subscribers
    ///         index must drop the subscriber's routes themselves.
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

        // Block outside the registry lock: a callback that is still running may call back into the
        // bus (for example publish()), and holding the lock here would deadlock with it.
        removed->storage->die();

        {
            std::lock_guard lg{removed->mailbox.mutex};
            removed->mailbox.queue.clear();
        }
        return true;
    }

    /// @return the record of the subscriber, or nullptr if the subscriber is unknown.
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
