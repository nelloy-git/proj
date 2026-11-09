#pragma once

#include "MpmcRing.hpp"

#include <concepts>
#include <cstddef>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

namespace ebe::detail {

/// Bounded multi-producer / multi-consumer queue.
///
/// The queue is a thin typed wrapper around MpmcRing: the ring owns the positions, the sequence numbers
/// and the raw slot storage and implements Dmitry Vyukov's intrusive MPSC/MPMC algorithm, while this class only
/// constructs and destroys the T instances in the slots the ring hands out. Every cell carries a sequence number
/// that tells whether the slot is ready to be written or read, so producers and consumers never share a lock and
/// never wait for each other.
///
/// Progress guarantee: lock-free, NOT wait-free. `tryPush` / `tryPop` either complete in a bounded number of
/// steps or return `false` because the queue is full / empty, but an individual call may retry while competing
/// producers or consumers win the position CAS. A stalled thread therefore never blocks the whole queue.
///
/// Portability: the algorithm relies only on the C++ memory model (acquire/release on cell sequence numbers),
/// never on x86 TSO, on the width of std::size_t or on a particular cache line size. Positions use fixed-width
/// 32-bit atomics, comparisons are done with unsigned modular arithmetic, and CAS loops tolerate spurious
/// failures, which makes the queue correct on weakly ordered targets (ARM, AArch64, POWER, RISC-V, s390x) as
/// well as on 32-bit platforms. Targets without native lock-free 32-bit atomics are rejected at compile time.
///
/// Requirements:
///   * Capacity must be a power of two in [2, 2^30].
///   * T must be nothrow move constructible: the queue changes its internal state before the value is moved, so
///     a throwing move would leave the queue inconsistent.
///   * The `tryPop(T&)` overload additionally requires T to be nothrow move assignable. Use the no-argument
///     `tryPop()` overload for types that are not (for example types with const members, such as ebe::Event).
///   * Only the queue itself synchronizes element access; the caller owns the T instances passed to tryPush.
template <typename T, std::size_t Capacity, std::size_t CACHE_LINE_SIZE = 64>
    requires(Capacity >= 2) and ((Capacity & (Capacity - 1)) == 0)
class MpmcQueue {
    using Ring = MpmcRing<sizeof(T), alignof(T), Capacity, CACHE_LINE_SIZE>;

    static_assert(std::is_nothrow_move_constructible_v<T>, "MpmcQueue requires T to be nothrow move constructible");

public:
    MpmcQueue() noexcept = default;

    ~MpmcQueue() {
        ring_.drain([](std::byte* storage) noexcept { std::destroy_at(std::launder(reinterpret_cast<T*>(storage))); });
    }

    MpmcQueue(const MpmcQueue&)            = delete;
    MpmcQueue& operator=(const MpmcQueue&) = delete;

    static constexpr std::size_t capacity() noexcept {
        return Capacity;
    }

    /// @return the number of elements currently enqueued.
    ///
    /// The value is a snapshot: concurrent producers and consumers may change it immediately after the call.
    [[nodiscard]] std::size_t size() const noexcept {
        return ring_.size();
    }

    /// True when the atomic operations used by the queue are native on this target, i.e. the queue is really
    /// lock-free. Guaranteed at compile time by the static_assert in MpmcRing.
    static constexpr bool isAlwaysLockFree() noexcept {
        return Ring::isAlwaysLockFree();
    }

    /// Tries to append `value` without blocking.
    ///
    /// `U` is constrained to exactly `T` (after removing references and cv-qualifiers), so an lvalue of T is
    /// copied/moved into the slot while an unrelated type is rejected instead of being silently converted.
    /// @return true if the value was stored, false if the queue is full.
    template <typename U>
        requires std::same_as<std::remove_cvref_t<U>, T>
    bool tryPush(U&& value) {
        typename Ring::Ticket ticket;
        if (not ring_.tryAcquireWrite(ticket)) {
            return false;
        }
        // The slot is claimed but not published yet: no consumer can observe it until publishWrite below.
        std::construct_at(reinterpret_cast<T*>(ticket.data), std::forward<U>(value));
        ring_.publishWrite(ticket);
        return true;
    }

    /// Tries to extract the oldest element without blocking.
    ///
    /// The element is move constructed straight into the returned optional, so this overload requires neither a
    /// default constructor nor move assignment. Prefer it for types without a cheap empty state, for example
    /// ebe::Event, which can only be created from an EventId.
    /// @return the popped element, or std::nullopt if the queue is empty.
    [[nodiscard]] std::optional<T> tryPop() {
        typename Ring::Ticket ticket;
        if (not ring_.tryAcquireRead(ticket)) {
            return std::nullopt;
        }
        T* element = std::launder(reinterpret_cast<T*>(ticket.data));
        // T is nothrow move constructible, so the slot is always released below.
        std::optional<T> result{std::move(*element)};
        std::destroy_at(element);
        // Hand the slot over to the producer of the next lap.
        ring_.publishRead(ticket);
        return result;
    }

    /// Tries to extract the oldest element without blocking, reusing the storage of `value`.
    ///
    /// Move assignment can reuse the capacity of `value` (std::string, std::vector) and avoids the extra move
    /// into a std::optional, which makes this overload the faster one for such types. It requires T to be
    /// nothrow move assignable; use the no-argument overload otherwise.
    /// @return true if `value` was overwritten with the popped element, false if the queue is empty.
    bool tryPop(T& value)
        requires std::is_nothrow_move_assignable_v<T>
    {
        typename Ring::Ticket ticket;
        if (not ring_.tryAcquireRead(ticket)) {
            return false;
        }
        T* element = std::launder(reinterpret_cast<T*>(ticket.data));
        value      = std::move(*element);
        std::destroy_at(element);
        // Hand the slot over to the producer of the next lap.
        ring_.publishRead(ticket);
        return true;
    }

private:
    Ring ring_;
};

}  // namespace ebe::detail
