#pragma once

#include "../detail/Config.hpp"
#include "Id.h"
#include "Payload.hpp"

#include <atomic>
#include <bit>
#include <cassert>
#include <cstdint>
#include <optional>
#include <utility>

namespace ebe::impl {

/// Outcome of a single subscriber invocation.
enum class Result
{
    COMPLETE,     ///< Handled, stay subscribed.
    REJECTED,     ///< Payload rejected or processing failed.
    UNSUBSCRIBE,  ///< Handled, remove the route.
};

/// Exclusive access to `userData` plus one-shot destruction.
///
/// `state_` packs LOCKED (a holder owns `userData`), FREE (`free()` requested) and DESTROYED
/// (`onDestroy` ran). `onDestroy` runs once: from `free()` when no lock is held, otherwise from the
/// `unlock()` that drains the lock. The memory outlives that call and may be released only after
/// `is_destroyed()`; publishing the object pointer is the caller's responsibility.
class alignas(::ebe::detail::kCacheLineSize) Subscriber {
    using Flags = std::atomic<std::uint8_t>;

    static_assert(std::has_single_bit(::ebe::detail::kCacheLineSize), "cache line size must be a power of two");
    static_assert(Flags::is_always_lock_free, "Subscriber requires lock-free 8-bit atomics");
    static_assert(sizeof(Flags) <= ::ebe::detail::kCacheLineSize, "control block must fit into one cache line");

public:
    using ProcessFn = Result (*)(void* userData, EventId event, Payload payload);
    using DestroyFn = void (*)(void* userData);

    /// Move-only proof of the exclusive lock; unlocks on destruction.
    class Lock {
    public:
        Lock(Lock&& other) noexcept : self_{std::exchange(other.self_, nullptr)} { }

        Lock& operator=(Lock&& other) noexcept {
            if (this != &other) {
                reset();
                self_ = std::exchange(other.self_, nullptr);
            }
            return *this;
        }

        Lock(const Lock&)            = delete;
        Lock& operator=(const Lock&) = delete;

        ~Lock() {
            reset();
        }

    private:
        friend class Subscriber;

        explicit Lock(Subscriber& self) noexcept : self_{&self} { }

        void reset() noexcept {
            if (self_ != nullptr) {
                self_->unlock();
                self_ = nullptr;
            }
        }

        Subscriber* self_{nullptr};
    };

    Subscriber(void* userData, ProcessFn process, DestroyFn onDestroy) noexcept
        : info_(userData, process, onDestroy) { }

    Subscriber(const Subscriber&)            = delete;
    Subscriber& operator=(const Subscriber&) = delete;
    Subscriber(Subscriber&&)                 = delete;
    Subscriber& operator=(Subscriber&&)      = delete;

    ~Subscriber() {
        assert(is_destroyed() and "Subscriber released before free()/onDestroy()");
    }

    /// Never blocks. @return the lock, or nullopt when locked, freed or destroyed.
    [[nodiscard]] std::optional<Lock> try_lock() noexcept {
        auto expected = std::uint8_t{0};
        if (not state_.compare_exchange_strong(
                expected, LOCKED, std::memory_order_acq_rel, std::memory_order_acquire)) {
            return std::nullopt;
        }
        return Lock{*this};
    }

    /// Invokes the callback; `lock` proves exclusive access to `userData`.
    [[nodiscard]] Result execute([[maybe_unused]] Lock& lock, EventId event, Payload payload) {
        assert(lock.self_ == this and "execute() requires a lock of this subscriber");

        if (info_.process_ == nullptr) {
            return Result::REJECTED;
        }

        return info_.process_(info_.userData_, event, payload);
    }

    /// Runs `onDestroy` now unless a lock is held, in which case `unlock()` runs it. Idempotent.
    void free() noexcept {
        // Only the caller that observes a pristine state runs onDestroy; others defer to the holder.
        if (state_.fetch_or(FREE, std::memory_order_acq_rel) != 0u) {
            return;
        }
        destroy();
    }

    /// @return true once `onDestroy` has run.
    [[nodiscard]] bool is_destroyed() const noexcept {
        return (state_.load(std::memory_order_acquire) & DESTROYED) != 0u;
    }

private:
    static constexpr std::uint8_t LOCKED       = 1u << 0;  ///< `userData` is owned by one holder.
    static constexpr std::uint8_t FREE         = 1u << 1;  ///< `free()` requested.
    static constexpr std::uint8_t DESTROYED    = 1u << 2;  ///< `onDestroy` ran.
    static constexpr std::uint8_t CLEAR_LOCKED = static_cast<std::uint8_t>(~LOCKED);

    struct Info {
        void*     userData_{nullptr};
        ProcessFn process_{nullptr};
        DestroyFn onDestroy_{nullptr};
    };

    void unlock() noexcept {
        if ((state_.fetch_and(CLEAR_LOCKED, std::memory_order_acq_rel) & FREE) != 0u) {
            destroy();
        }
    }

    void destroy() noexcept {
        // The claim RMW lets exactly one caller through.
        if ((state_.fetch_or(DESTROYED, std::memory_order_acq_rel) & DESTROYED) != 0u) {
            return;
        }

        if (info_.onDestroy_ != nullptr) {
            info_.onDestroy_(info_.userData_);
        }
    }

    alignas(::ebe::detail::kCacheLineSize) Flags state_;
    alignas(::ebe::detail::kCacheLineSize) Info info_;
};

/// Alias for the C API and the tests.
using SubscriberProcessFn = Subscriber::ProcessFn;

}  // namespace ebe::impl
