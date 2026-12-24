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

/// Bounded multi-producer / multi-consumer queue (Vyukov's algorithm).
///
/// The ring owns the positions, sequence numbers and slot storage; this class only constructs and
/// destroys the T instances. T must be nothrow move constructible; `tryPop(T&)` additionally requires
/// nothrow move assignability, so use `tryPop()` for types that are not (for example ebe::Event).
template <typename T, std::size_t Capacity>
    requires(Capacity >= 2) && ((Capacity & (Capacity - 1)) == 0)
class MpmcQueue {
    using Ring = MpmcRing<sizeof(T), alignof(T), Capacity>;

    static_assert(std::is_nothrow_move_constructible_v<T>, "MpmcQueue requires T to be nothrow move constructible");

public:
    MpmcQueue() noexcept = default;

    ~MpmcQueue() {
        ring_.drain([](std::byte* storage) noexcept {
            std::destroy_at(std::launder(reinterpret_cast<T*>(storage)));
        });
    }

    MpmcQueue(const MpmcQueue&)            = delete;
    MpmcQueue& operator=(const MpmcQueue&) = delete;

    static constexpr std::size_t capacity() noexcept {
        return Capacity;
    }

    /// @return a snapshot of the number of elements currently enqueued.
    [[nodiscard]] std::size_t size() const noexcept {
        return ring_.size();
    }

    static constexpr bool isAlwaysLockFree() noexcept {
        return Ring::isAlwaysLockFree();
    }

    /// @return true if the value was stored, false if the queue is full.
    template <typename U>
        requires std::same_as<std::remove_cvref_t<U>, T>
    bool tryPush(U&& value) {
        typename Ring::Ticket ticket;
        if (not ring_.tryAcquireWrite(ticket)) {
            return false;
        }
        std::construct_at(reinterpret_cast<T*>(ticket.data), std::forward<U>(value));
        ring_.publishWrite(ticket);
        return true;
    }

    /// @return the oldest element, or std::nullopt if the queue is empty.
    ///
    /// The element is move constructed straight into the optional, so neither a default constructor nor
    /// move assignment is required.
    [[nodiscard]] std::optional<T> tryPop() {
        typename Ring::Ticket ticket;
        if (not ring_.tryAcquireRead(ticket)) {
            return std::nullopt;
        }

        T*              element = std::launder(reinterpret_cast<T*>(ticket.data));
        std::optional<T> result{std::move(*element)};
        std::destroy_at(element);
        ring_.publishRead(ticket);
        return result;
    }

    /// @return true if `value` was overwritten with the oldest element, false if the queue is empty.
    ///
    /// Move assignment reuses the storage of `value` and skips the extra move into an optional, which is
    /// faster for types such as std::string or std::vector.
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
        ring_.publishRead(ticket);
        return true;
    }

private:
    Ring ring_;
};

}  // namespace ebe::detail
