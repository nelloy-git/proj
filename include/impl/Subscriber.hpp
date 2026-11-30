#pragma once

#include "Id.h"
#include "Payload.hpp"

#include <atomic>
#include <bit>
#include <cstdint>
#include <new>
#include <optional>
#include <utility>

namespace ebe::impl {

/// Outcome of a single subscriber invocation.
enum class Result {
    COMPLETE,     ///< The subscriber processed the event and stays subscribed.
    REJECTED,     ///< The subscriber rejected the payload or failed to process it.
    UNSUBSCRIBE,  ///< The subscriber processed the event and wants its route removed.
};

/// Type-erased subscriber entry point.
///
/// `userData` is the pointer passed to Subscriber::create(). The callback runs under an exclusive
/// write capture, so it may mutate `userData` without further synchronisation.
using SubscriberProcessFn = Result (*)(void* userData, EventId event, Payload payload);

/// Shared subscriber state: owns `userData` and arbitrates exclusive access to it.
///
/// The access-control state lives in one byte (`state_`):
///
///   bit 0  alive
///   bit 1  locked (a write capture is active)
///
/// `tryCaptureWrite()` is a single compare-exchange `ALIVE -> ALIVE|LOCKED`, so a capture is
/// granted only while the state is alive and no other capture holds it. `storage_` is a separate
/// intrusive reference count: it tracks ownership, not access.
///
/// Lifetime protocol:
///  - `userData` is owned by the Subscriber when `onDestroy` is non-null. `onDestroy(userData)`
///    runs exactly once, when the last Storage reference is dropped and no capture is active.
///    A null `onDestroy` leaves `userData` to the caller (borrowed).
///  - Storage and WriteCapture are owning references. A capture obtained through a live Storage
///    pins the Subscriber for the whole duration of the callback, so the state cannot be destroyed
///    from under a running `process()`.
///  - `onDestroy` must not throw and must not call back into the Subscriber: it is invoked from
///    the destruction path, after the last reference is gone. The `process` callback may throw;
///    the guard releases its access in its destructor.
///
/// The capture is neither recursive nor thread-owned: taking a second capture of the same
/// Subscriber from inside its own callback fails, and die() must never be called from inside a
/// capture (self-deadlock).
template <std::uint32_t CacheLineSize = 64>
class alignas(CacheLineSize) Subscriber {
public:
    using ProcessFn   = SubscriberProcessFn;
    using OnDestroyFn = void (*)(void* userData);

    class Storage;
    class WriteCapture;

    static_assert(std::has_single_bit(CacheLineSize), "CacheLineSize must be a power of two");
    static_assert(std::atomic<std::uint8_t>::is_always_lock_free,
                  "Subscriber requires lock-free 8-bit atomics");

    Subscriber(const Subscriber&)            = delete;
    Subscriber& operator=(const Subscriber&) = delete;
    Subscriber(Subscriber&&)                 = delete;
    Subscriber& operator=(Subscriber&&)      = delete;

    /// Allocates the state and returns its first owning handle.
    ///
    /// `process` may be null; a null callback makes the guard's process() return REJECTED.
    /// `onDestroy` may be null; a null callback leaves `userData` to the caller.
    ///
    /// @return std::nullopt when the allocation fails.
    [[nodiscard]] static std::optional<Storage> create(void* userData, ProcessFn process, OnDestroyFn onDestroy) noexcept;

    /// @return a write capture, or std::nullopt when the state is dead or another capture holds it.
    [[nodiscard]] std::optional<WriteCapture> tryCaptureWrite() noexcept;

    [[nodiscard]] bool isAlive() const noexcept;

    /// Clears `alive` without blocking: every subsequent capture attempt fails. Idempotent.
    void markDead() const noexcept;

    /// Marks the state dead, then blocks until no capture is running. Idempotent.
    ///
    /// Combined with the capture protocol this means the caller may destroy memory `userData`
    /// points into once die() returns. Must not be called from inside a capture (self-deadlock).
    void die() const noexcept;

private:
    static constexpr std::uint8_t ALIVE  = 1u << 0;
    static constexpr std::uint8_t LOCKED = 1u << 1;

    Subscriber(void* userData, ProcessFn process, OnDestroyFn onDestroy) noexcept;
    ~Subscriber() = default;

    /// Releases the exclusive write capture and wakes a waiting die().
    void releaseWrite() const noexcept;

    /// Releases one owning reference; the last one destroys the state.
    void releaseStorage() const noexcept;

    /// die(), then onDestroy(userData), then `delete this`.
    void destroy() const noexcept;

    // --- hot, atomically mutated state: one cache line ----------------------------------------------
    alignas(CacheLineSize) mutable std::atomic<std::uint8_t> state_{ALIVE};
    mutable std::atomic<std::uint32_t>                       storage_{1};

    // --- immutable configuration: a separate cache line ---------------------------------------------
    alignas(CacheLineSize) void* userData_{nullptr};
    ProcessFn                    process_{nullptr};
    OnDestroyFn                  onDestroy_{nullptr};
};

/// Owning handle: keeps the Subscriber alive and releases it on destruction.
///
/// Move-only and explicitly shareable: an accidental copy cannot silently extend the lifetime. The
/// last released Storage drops `alive`, waits for the in-flight capture and runs onDestroy.
template <std::uint32_t CacheLineSize>
class Subscriber<CacheLineSize>::Storage {
public:
    Storage(Storage&& other) noexcept : self_{std::exchange(other.self_, nullptr)} { }

    Storage& operator=(Storage&& other) noexcept {
        if (this != &other) {
            reset();
            self_ = std::exchange(other.self_, nullptr);
        }
        return *this;
    }

    Storage(const Storage&)            = delete;
    Storage& operator=(const Storage&) = delete;

    ~Storage() {
        reset();
    }

    /// @return another owning reference to the same state.
    [[nodiscard]] Storage share() const noexcept {
        if (self_ != nullptr) {
            self_->storage_.fetch_add(1, std::memory_order_relaxed);
        }
        return Storage{self_};
    }

    [[nodiscard]] Subscriber<CacheLineSize>* operator->() const noexcept {
        return self_;
    }

    [[nodiscard]] Subscriber<CacheLineSize>& operator*() const noexcept {
        return *self_;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return self_ != nullptr;
    }

private:
    friend class Subscriber<CacheLineSize>;

    explicit Storage(Subscriber<CacheLineSize>* self) noexcept : self_{self} { }

    void reset() noexcept {
        if (self_ != nullptr) {
            self_->releaseStorage();
            self_ = nullptr;
        }
    }

    Subscriber<CacheLineSize>* self_{nullptr};
};

/// Exclusive write access to `userData`. Move-only; releases the state on destruction.
template <std::uint32_t CacheLineSize>
class Subscriber<CacheLineSize>::WriteCapture {
public:
    WriteCapture(WriteCapture&& other) noexcept : self_{std::exchange(other.self_, nullptr)} { }

    WriteCapture& operator=(WriteCapture&& other) noexcept {
        if (this != &other) {
            reset();
            self_ = std::exchange(other.self_, nullptr);
        }
        return *this;
    }

    WriteCapture(const WriteCapture&)            = delete;
    WriteCapture& operator=(const WriteCapture&) = delete;

    ~WriteCapture() {
        reset();
    }

    /// @return the subscriber's user data, or nullptr for an empty guard.
    [[nodiscard]] void* data() const noexcept {
        return self_ != nullptr ? self_->userData_ : nullptr;
    }

    /// Runs process(userData, event, payload) while the write capture is held.
    ///
    /// @return the callback result, or REJECTED for an empty guard or a null callback.
    [[nodiscard]] Result process(EventId event, Payload payload) const {
        if (self_ != nullptr and self_->process_ != nullptr) {
            return self_->process_(self_->userData_, event, payload);
        }
        return Result::REJECTED;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return self_ != nullptr;
    }

private:
    friend class Subscriber<CacheLineSize>;

    explicit WriteCapture(Subscriber<CacheLineSize>& self) noexcept : self_{&self} { }

    void reset() noexcept {
        if (self_ != nullptr) {
            self_->releaseWrite();
            self_->releaseStorage();
            self_ = nullptr;
        }
    }

    Subscriber<CacheLineSize>* self_{nullptr};
};

template <std::uint32_t CacheLineSize>
Subscriber<CacheLineSize>::Subscriber(void* userData, ProcessFn process, OnDestroyFn onDestroy) noexcept
    : userData_{userData}
    , process_{process}
    , onDestroy_{onDestroy} { }

template <std::uint32_t CacheLineSize>
std::optional<typename Subscriber<CacheLineSize>::Storage> Subscriber<CacheLineSize>::create(
    void* userData, ProcessFn process, OnDestroyFn onDestroy) noexcept {
    auto* self = new (std::nothrow) Subscriber{userData, process, onDestroy};
    if (self == nullptr) {
        return std::nullopt;
    }
    return Storage{self};
}

template <std::uint32_t CacheLineSize>
std::optional<typename Subscriber<CacheLineSize>::WriteCapture> Subscriber<CacheLineSize>::tryCaptureWrite()
    noexcept {
    auto expected = ALIVE;
    if (not state_.compare_exchange_strong(
            expected, ALIVE | LOCKED, std::memory_order_acq_rel, std::memory_order_acquire)) {
        return std::nullopt;
    }

    // The caller holds a Storage, so the state cannot be destroyed while we pin it here.
    storage_.fetch_add(1, std::memory_order_relaxed);
    return WriteCapture{*this};
}

template <std::uint32_t CacheLineSize>
bool Subscriber<CacheLineSize>::isAlive() const noexcept {
    return (state_.load(std::memory_order_acquire) & ALIVE) != 0u;
}

template <std::uint32_t CacheLineSize>
void Subscriber<CacheLineSize>::markDead() const noexcept {
    state_.fetch_and(static_cast<std::uint8_t>(~ALIVE), std::memory_order_acq_rel);
    state_.notify_all();
}

template <std::uint32_t CacheLineSize>
void Subscriber<CacheLineSize>::die() const noexcept {
    markDead();

    for (;;) {
        const auto s = state_.load(std::memory_order_acquire);
        if ((s & LOCKED) == 0u) {
            return;
        }
        state_.wait(s, std::memory_order_acquire);
    }
}

template <std::uint32_t CacheLineSize>
void Subscriber<CacheLineSize>::releaseWrite() const noexcept {
    state_.fetch_and(static_cast<std::uint8_t>(~LOCKED), std::memory_order_release);
    state_.notify_all();
}

template <std::uint32_t CacheLineSize>
void Subscriber<CacheLineSize>::releaseStorage() const noexcept {
    if (storage_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        destroy();
    }
}

template <std::uint32_t CacheLineSize>
void Subscriber<CacheLineSize>::destroy() const noexcept {
    die();

    if (onDestroy_ != nullptr) {
        onDestroy_(userData_);
    }

    delete this;
}

}  // namespace ebe::impl
