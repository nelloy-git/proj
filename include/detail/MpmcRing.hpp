#pragma once

#include "Config.hpp"

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace ebe::detail {

/// Lock-free bounded MPMC ring over untyped slot storage.
///
/// tryAcquireWrite/tryAcquireRead claim a slot; publishWrite/publishRead hand it over to the other side.
/// A claimed slot is owned exclusively by the caller until it is published. Lock-free, not wait-free.
template <std::uint32_t ElementSize, std::uint32_t ElementAlign, std::uint32_t Capacity>
    requires(Capacity >= 2) && ((Capacity & (Capacity - 1)) == 0)
class MpmcRing {
    using Index = std::uint32_t;

    static constexpr Index CAPACITY   = static_cast<Index>(Capacity);
    static constexpr Index INDEX_MASK = CAPACITY - 1;

    static constexpr std::uint32_t SLOT_ALIGNMENT =
        kCacheLineSize < ElementAlign ? ElementAlign : kCacheLineSize;

    static_assert(ElementSize > 0, "MpmcRing element size must be positive");
    static_assert(Capacity <= (std::uint32_t{1} << 30), "MpmcRing capacity must not exceed 2^30");
    static_assert(std::has_single_bit(kCacheLineSize) && kCacheLineSize >= alignof(std::atomic<Index>),
                  "MpmcRing cache line size must be a power of two and at least alignof(std::atomic<Index>)");
    static_assert(std::atomic<Index>::is_always_lock_free, "MpmcRing requires lock-free 32-bit atomics");

public:
    /// A claimed slot and the position it was claimed at. Pass the position back to the matching publish.
    struct Ticket {
        std::byte* data{nullptr};
        Index      pos{0};
    };

    MpmcRing() noexcept {
        for (Index i = 0; i < CAPACITY; ++i) {
            buffer_[i].sequence.store(i, std::memory_order_relaxed);
        }
    }

    MpmcRing(const MpmcRing&)            = delete;
    MpmcRing& operator=(const MpmcRing&) = delete;

    static constexpr std::uint32_t capacity() noexcept {
        return Capacity;
    }

    /// @return a snapshot of the number of claimed but not yet consumed slots.
    [[nodiscard]] Index size() const noexcept {
        return enqueuePos_.load(std::memory_order_acquire) - dequeuePos_.load(std::memory_order_acquire);
    }

    static constexpr bool isAlwaysLockFree() noexcept {
        return std::atomic<Index>::is_always_lock_free;
    }

    /// @return true if `ticket` describes a claimed write slot, false if the ring is full.
    bool tryAcquireWrite(Ticket& ticket) noexcept {
        Index pos = enqueuePos_.load(std::memory_order_relaxed);
        for (;;) {
            Slot&       slot = buffer_[pos & INDEX_MASK];
            const Index seq  = slot.sequence.load(std::memory_order_acquire);

            switch (classify(seq, pos)) {
                case SlotState::READY:
                    // Relaxed is enough: the payload is published by the release store in publishWrite.
                    // Explicit relaxed failure order avoids a full fence on weakly ordered targets.
                    if (enqueuePos_.compare_exchange_weak(
                            pos, pos + 1u, std::memory_order_relaxed, std::memory_order_relaxed)) {
                        ticket = Ticket{slot.storage, pos};
                        return true;
                    }
                    break;
                case SlotState::BEHIND:
                    return false;
                case SlotState::AHEAD:
                    pos = enqueuePos_.load(std::memory_order_relaxed);
                    break;
            }
        }
    }

    void publishWrite(const Ticket& ticket) noexcept {
        buffer_[ticket.pos & INDEX_MASK].sequence.store(ticket.pos + 1u, std::memory_order_release);
    }

    /// @return true if `ticket` describes a claimed read slot, false if the ring is empty.
    bool tryAcquireRead(Ticket& ticket) noexcept {
        Index pos = dequeuePos_.load(std::memory_order_relaxed);
        for (;;) {
            Slot&       slot = buffer_[pos & INDEX_MASK];
            const Index seq  = slot.sequence.load(std::memory_order_acquire);

            switch (classify(seq, pos + 1u)) {
                case SlotState::READY:
                    if (dequeuePos_.compare_exchange_weak(
                            pos, pos + 1u, std::memory_order_relaxed, std::memory_order_relaxed)) {
                        ticket = Ticket{slot.storage, pos};
                        return true;
                    }
                    break;
                case SlotState::BEHIND:
                    return false;
                case SlotState::AHEAD:
                    pos = dequeuePos_.load(std::memory_order_relaxed);
                    break;
            }
        }
    }

    void publishRead(const Ticket& ticket) noexcept {
        buffer_[ticket.pos & INDEX_MASK].sequence.store(ticket.pos + CAPACITY, std::memory_order_release);
    }

    /// Invokes `destroy(storage)` for every element still enqueued and releases its slot.
    /// Only safe when no other thread uses the ring.
    template <typename Destroy>
    void drain(Destroy&& destroy) noexcept {
        const Index begin = dequeuePos_.load(std::memory_order_relaxed);
        const Index end   = enqueuePos_.load(std::memory_order_relaxed);

        for (Index pos = begin; pos != end; ++pos) {
            Slot& slot = buffer_[pos & INDEX_MASK];
            if (slot.sequence.load(std::memory_order_relaxed) == pos + 1u) {
                destroy(slot.storage);
                slot.sequence.store(pos + CAPACITY, std::memory_order_relaxed);
            }
        }

        dequeuePos_.store(end, std::memory_order_relaxed);
    }

private:
    enum class SlotState
    {
        READY,
        AHEAD,
        BEHIND
    };

    /// The distance is bounded by Capacity (<= 2^30), so the modular difference is unambiguous.
    static constexpr SlotState classify(Index sequence, Index position) noexcept {
        const Index distance = sequence - position;
        if (distance == 0) {
            return SlotState::READY;
        }
        return distance <= std::numeric_limits<Index>::max() / 2 ? SlotState::AHEAD : SlotState::BEHIND;
    }

    struct alignas(SLOT_ALIGNMENT) Slot {
        std::atomic<Index>    sequence{0};
        alignas(ElementAlign) std::byte storage[ElementSize];
    };

    alignas(kCacheLineSize) std::atomic<Index> enqueuePos_{0};
    alignas(kCacheLineSize) std::atomic<Index> dequeuePos_{0};
    alignas(kCacheLineSize) Slot buffer_[Capacity];
};

}  // namespace ebe::detail
