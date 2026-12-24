#pragma once

#include "Id.h"
#include "Subscriber.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace ebe::impl {

struct Record;

/// One (event, subscriber) subscription, shared by the routing tables and the mailbox entries.
/// `dead` is set on removal so an entry already queued for the route is skipped instead of delivered.
struct Route {
    EventId               event{};
    SubscriberId          subscriber{};
    std::weak_ptr<Record> record;
    std::atomic<bool>     dead{false};
};

/// One queued event for a subscriber.
///
/// Small payloads live in the entry itself; larger ones are copied once into a shared, immutable buffer.
struct PublishData {
    static constexpr std::size_t INLINE_PAYLOAD_CAPACITY = 64;

    EventId                                          event{};
    std::shared_ptr<const Route>                     route;
    std::uint32_t                                    size{0};
    // Not zero-initialised on purpose: publish() writes exactly `size` bytes and data() reads only those.
    std::array<std::uint8_t, INLINE_PAYLOAD_CAPACITY> inlineData;
    std::shared_ptr<const std::vector<std::uint8_t>> heap;

    /// @return the payload bytes, or nullptr for an empty payload.
    [[nodiscard]] const std::uint8_t* data() const noexcept {
        if (size == 0) {
            return nullptr;
        }
        return heap ? heap->data() : inlineData.data();
    }
};

/// Per-subscriber mailbox. Unbounded: the bus never drops an event because a mailbox is full.
struct Mailbox {
    mutable std::mutex      mutex;
    std::deque<PublishData> queue;
};

/// Registry record: the subscriber state plus its mailbox and wakeup flag.
///
/// `queued` is true while the record is in the injection queue or in a worker's hands; it suppresses
/// duplicate wakeups.
struct Record {
    explicit Record(Subscriber::Storage state) : storage{std::move(state)} { }

    Record(const Record&)            = delete;
    Record& operator=(const Record&) = delete;
    Record(Record&&)                 = delete;
    Record& operator=(Record&&)      = delete;

    Subscriber::Storage storage;
    Mailbox             mailbox;
    std::atomic<bool>   queued{false};
};

}  // namespace ebe::impl
