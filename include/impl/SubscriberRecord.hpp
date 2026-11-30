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

/// One (event, subscriber) subscription.
///
/// The route is shared between the routing tables and the mailbox entries. `dead` is set when the
/// subscription is removed; a worker checks it before invoking the callback, so an entry that was
/// already queued for a removed route is skipped instead of delivered.
struct Route {
    EventId           event{};
    SubscriberId      subscriber{};
    std::weak_ptr<Record> record;
    std::atomic<bool> dead{false};
};

/// One queued event for a subscriber.
///
/// Small payloads live in the entry itself; larger ones are copied once into a shared, immutable
/// buffer that every subscriber entry references.
struct PublishData {
    static constexpr std::size_t INLINE_PAYLOAD_CAPACITY = 64;

    EventId                                          event{};
    std::shared_ptr<const Route>                     route;
    std::uint32_t                                    size{0};
    // Deliberately not zero-initialised: publish() writes exactly `size` bytes and data() only ever
    // reads those bytes, so clearing the remaining capacity on every publish is wasted work.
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
/// `queued` is true while the record is present in the injection queue or in a worker's hands. It
/// suppresses duplicate wakeups: a producer only pushes the record when the flag transitions from
/// false to true.
struct Record {
    explicit Record(Subscriber<>::Storage state) : storage{std::move(state)} { }

    Record(const Record&)            = delete;
    Record& operator=(const Record&) = delete;
    Record(Record&&)                 = delete;
    Record& operator=(Record&&)      = delete;

    Subscriber<>::Storage storage;
    Mailbox               mailbox;
    std::atomic<bool>     queued{false};
};

}  // namespace ebe::impl
