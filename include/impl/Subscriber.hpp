#pragma once

#include "Id.h"
#include "Payload.hpp"

#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>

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
using SubscriberProcessFn = Result (*)(void* object, EventId event, Payload payload);

/// Shared, atomically invalidated subscriber state.
///
/// Lifetime protocol (the caller owns `object`; the Subscriber does not):
///  - `object` must outlive every callback. unregisterSubscriber() calls die(), which marks the state dead and
///    blocks until no callback is running, so destroying `object` after it returns is safe.
///  - The queue holds `std::shared_ptr<const Subscriber>`, so the Subscriber itself outlives every callback and
///    a queued entry can never observe a destroyed state.
///  - `object` and `process` are fixed at construction: workers read them without holding the lock.
///
/// The lock is neither recursive nor thread-owned: a callback that re-enters dispatch() for the same
/// subscriber gets BUSY, and die() must never be called from inside the callback.
template <std::uint32_t CacheLineSize = 64>
class alignas(CacheLineSize) Subscriber {
public:
    static constexpr std::uint32_t ALIVE  = 1u;
    static constexpr std::uint32_t LOCKED = 1u << 1;

    static_assert(std::has_single_bit(CacheLineSize), "CacheLineSize must be a power of two");
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

    Subscriber(void* object, SubscriberProcessFn process) noexcept : object_(object), process_(process) { }

    /// Invalidates the state without blocking: in-flight entries observe DEAD on their next tryLock().
    ~Subscriber() {
        markDead();
    }

    Subscriber(const Subscriber&)            = delete;
    Subscriber& operator=(const Subscriber&) = delete;
    Subscriber(Subscriber&&)                 = delete;
    Subscriber& operator=(Subscriber&&)      = delete;

    /// Clears ALIVE. Non-blocking, so it is safe to call from anywhere, including the callback itself.
    void markDead() noexcept {
        flags.fetch_and(~ALIVE, std::memory_order_acq_rel);
    }

    /// Marks the state dead, then blocks until no callback holds the lock. Idempotent.
    ///
    /// Must not be called from inside the subscriber callback (self-deadlock), nor while holding anything the
    /// callback may need.
    void die() noexcept {
        markDead();
        waitForQuiescence();
    }

    [[nodiscard]] bool isAlive() const noexcept {
        return (flags.load(std::memory_order_acquire) & ALIVE) != 0;
    }

    enum class TryLockVerdict
    {
        SUCCESS,
        BUSY,
        DEAD
    };

    /// @return SUCCESS when the caller now owns the lock, BUSY when another thread holds it, DEAD when the
    ///         state has been invalidated by markDead()/die().
    [[nodiscard]] TryLockVerdict tryLock() const noexcept {
        auto curFlags = flags.load(std::memory_order_acquire);
        while (true) {
            if (not(curFlags & ALIVE)) {
                return TryLockVerdict::DEAD;
            }

            if (curFlags & LOCKED) {
                return TryLockVerdict::BUSY;
            }

            if (flags.compare_exchange_weak(
                    curFlags, curFlags | LOCKED, std::memory_order_acq_rel, std::memory_order_acquire)) {
                return TryLockVerdict::SUCCESS;
            }
        }
    }

    /// Releases the lock taken by a successful tryLock() and wakes any waitForQuiescence() waiting for it.
    void unlock() const noexcept {
        const auto prev = flags.fetch_and(~LOCKED, std::memory_order_release);
        assert((prev & LOCKED) != 0);
        // Only a dead state can have a waiter, so the common (alive) path skips the futex wake.
        if (not(prev & ALIVE)) {
            flags.notify_all();
        }
    }

    /// Runs the callback under the lock.
    ///
    /// @return the callback's Result, or std::nullopt when the callback did not run (the state is dead or
    ///         another thread holds the lock). The lock is released even if the callback throws.
    [[nodiscard]] std::optional<Result> dispatch(EventId event, Payload payload) const {
        if (tryLock() != TryLockVerdict::SUCCESS) {
            return std::nullopt;
        }

        struct UnlockGuard {
            const Subscriber& self;
            ~UnlockGuard() {
                self.unlock();
            }
        } guard{*this};

        return process_(object_, event, payload);
    }

private:
    /// Blocks until no callback holds the lock.
    ///
    /// Only meaningful after markDead(): without it a new callback could start as soon as this returns. That is
    /// also why unlock() only notifies when ALIVE is already clear.
    void waitForQuiescence() noexcept {
        auto curFlags = flags.load(std::memory_order_acquire);
        while (curFlags & LOCKED) {
            flags.wait(curFlags, std::memory_order_acquire);
            curFlags = flags.load(std::memory_order_acquire);
        }
    }

    void*                              object_{nullptr};
    SubscriberProcessFn                process_{nullptr};
    mutable std::atomic<std::uint32_t> flags{ALIVE};
};

}  // namespace ebe::impl
