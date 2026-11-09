#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace ebe::detail {

/// Untyped bounded MPMC ring buffer: owns the positions, the sequence numbers and the raw slot storage, but
/// knows nothing about the lifetime of the elements stored in the slots.
///
/// The element type is replaced by its size and alignment, so the algorithm is instantiated once per
/// (ElementSize, ElementAlign, Capacity, CacheLineSize) instead of once per payload type. The typed wrapper
/// (ebe::detail::MpmcQueue) constructs and destroys the objects in the slots handed out by the acquire calls.
///
/// Every operation is split into two phases:
///   * tryAcquireWrite / tryAcquireRead claim a slot and return a Ticket;
///   * publishWrite / publishRead hand the slot over to the other side.
/// Between the two phases the slot is owned exclusively by the caller, which is exactly the window in which the
/// wrapper constructs or destroys the element. A ticket that is never published wedges the slot forever, so the
/// two-phase API is intentionally kept in `detail` and must not be exposed to users.
///
/// Progress guarantee: lock-free, NOT wait-free. The acquire calls either complete in a bounded number of steps
/// or return `false` because the ring is full / empty, but an individual call may retry while competing
/// producers or consumers win the position CAS. A stalled thread therefore never blocks the whole ring.
///
/// Portability: the algorithm relies only on the C++ memory model (acquire/release on slot sequence numbers),
/// never on x86 TSO, on the width of std::uint32_t or on a particular cache line size. Positions use fixed-width
/// 32-bit atomics, comparisons are done with unsigned modular arithmetic, and CAS loops tolerate spurious
/// failures, which makes the ring correct on weakly ordered targets (ARM, AArch64, POWER, RISC-V, s390x) as
/// well as on 32-bit platforms. Targets without native lock-free 32-bit atomics are rejected at compile time.
///
/// Requirements:
///   * Capacity must be a power of two in [2, 2^30].
///   * ElementSize must be positive and ElementAlign must be the alignment of the payload type.
template <std::uint32_t ElementSize,
          std::uint32_t ElementAlign,
          std::uint32_t Capacity,
          std::uint32_t CacheLineSize = 64>
    requires(Capacity >= 2) && ((Capacity & (Capacity - 1)) == 0)
class MpmcRing {
    /// Positions and cell sequence numbers are 32-bit on every target: unlike std::uint32_t they have the same
    /// width (and therefore the same wraparound behaviour) on 32-bit and 64-bit architectures.
    using Index                       = std::uint32_t;
    static constexpr Index CAPACITY   = static_cast<Index>(Capacity);
    static constexpr Index INDEX_MASK = static_cast<Index>(CAPACITY - 1);

    static constexpr std::uint32_t SLOT_ALIGNMENT = CacheLineSize < ElementAlign ? ElementAlign : CacheLineSize;

    static_assert(ElementSize > 0, "MpmcRing element size must be positive");
    static_assert(Capacity <= (std::uint32_t{1} << 30),
                  "MpmcRing capacity must not exceed 2^30: positions wrap modulo 2^32 and the slot classification "
                  "must stay unambiguous");
    static_assert(CacheLineSize >= alignof(std::atomic<Index>) && (CacheLineSize & (CacheLineSize - 1)) == 0,
                  "MpmcRing CacheLineSize must be a power of two and at least alignof(std::atomic<Index>)");
    static_assert(std::atomic<Index>::is_always_lock_free,
                  "MpmcRing requires lock-free 32-bit atomics on this target; otherwise the ring would silently "
                  "fall back to a runtime lock and lose its non-blocking guarantee");

public:
    /// A claimed slot: the raw storage plus the position it was claimed at. The position is needed by the
    /// matching publish call, which must not be derived from the current counters: another thread may have
    /// advanced them in the meantime.
    struct Ticket {
        std::byte* data{nullptr};
        Index      pos{0};
    };

    MpmcRing() noexcept {
        for (std::uint32_t i = 0; i < Capacity; ++i) {
            buffer_[i].sequence.store(i, std::memory_order_relaxed);
        }
    }

    MpmcRing(const MpmcRing&)            = delete;
    MpmcRing& operator=(const MpmcRing&) = delete;

    static constexpr std::uint32_t capacity() noexcept {
        return Capacity;
    }

    /// @return the number of slots claimed by producers but not yet claimed by consumers.
    ///
    /// The value is a snapshot: concurrent producers and consumers may change it immediately after the call.
    /// It is derived from the two positions, so it costs no extra bookkeeping on the hot path.
    [[nodiscard]] Index size() const noexcept {
        return enqueuePos_.load(std::memory_order_acquire) - dequeuePos_.load(std::memory_order_acquire);
    }

    /// True when the atomic operations used by the ring are native on this target, i.e. the ring is really
    /// lock-free. Guaranteed at compile time by the static_assert above.
    static constexpr bool isAlwaysLockFree() noexcept {
        return std::atomic<Index>::is_always_lock_free;
    }

    /// Claims the next write position without blocking.
    /// @return true if a slot was claimed and `ticket` describes it, false if the ring is full.
    bool tryAcquireWrite(Ticket& ticket) noexcept {
        Index pos = enqueuePos_.load(std::memory_order_relaxed);
        for (;;) {
            Slot&       slot = buffer_[pos & INDEX_MASK];
            const Index seq  = slot.sequence.load(std::memory_order_acquire);

            switch (slotState(seq, pos)) {
                case SlotState::READY:
                    // The slot still belongs to this position: claim it. Relaxed is enough, the payload is
                    // published by the release store in publishWrite. The explicit relaxed failure order is
                    // important on weakly ordered targets (ARM, POWER, RISC-V), where the default seq_cst
                    // failure order would emit an unnecessary full fence on every spurious failure.
                    if (enqueuePos_.compare_exchange_weak(
                            pos, pos + 1u, std::memory_order_relaxed, std::memory_order_relaxed)) {
                        ticket = Ticket{slot.storage, pos};
                        return true;
                    }
                    // On LL/SC architectures a CAS may fail spuriously; `pos` has been refreshed by the CAS.
                    break;
                case SlotState::BEHIND:
                    // The slot is still occupied by the previous lap: the ring is full.
                    return false;
                case SlotState::AHEAD:
                    // Another producer advanced the position first; retry with the fresh value.
                    pos = enqueuePos_.load(std::memory_order_relaxed);
                    break;
            }
        }
    }

    /// Publishes the element constructed in the slot described by `ticket`.
    void publishWrite(const Ticket& ticket) noexcept {
        buffer_[ticket.pos & INDEX_MASK].sequence.store(ticket.pos + 1u, std::memory_order_release);
    }

    /// Claims the next read position without blocking.
    /// @return true if a slot was claimed and `ticket` describes it, false if the ring is empty.
    bool tryAcquireRead(Ticket& ticket) noexcept {
        Index pos = dequeuePos_.load(std::memory_order_relaxed);
        for (;;) {
            Slot&       slot = buffer_[pos & INDEX_MASK];
            const Index seq  = slot.sequence.load(std::memory_order_acquire);

            switch (slotState(seq, pos + 1u)) {
                case SlotState::READY:
                    // The slot holds a published element: claim it.
                    if (dequeuePos_.compare_exchange_weak(
                            pos, pos + 1u, std::memory_order_relaxed, std::memory_order_relaxed)) {
                        ticket = Ticket{slot.storage, pos};
                        return true;
                    }
                    // Spurious CAS failure on LL/SC targets; `pos` has been refreshed by the CAS.
                    break;
                case SlotState::BEHIND:
                    // The consumer of this position already took the element: the ring is empty.
                    return false;
                case SlotState::AHEAD:
                    pos = dequeuePos_.load(std::memory_order_relaxed);
                    break;
            }
        }
    }

    /// Hands the slot described by `ticket` over to the producer of the next lap.
    void publishRead(const Ticket& ticket) noexcept {
        buffer_[ticket.pos & INDEX_MASK].sequence.store(ticket.pos + CAPACITY, std::memory_order_release);
    }

    /// Invokes `destroy(storage)` for every element that is still enqueued and releases its slot.
    ///
    /// Only safe when no other thread uses the ring: it reads the positions without claiming them, so a
    /// concurrent producer or consumer would race with the traversal.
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
        // Advance the consumer position so that the ring is empty and consistent afterwards. Without this the
        // next tryAcquireRead would spin forever on a slot that has already been released.
        dequeuePos_.store(end, std::memory_order_relaxed);
    }

private:
    enum class SlotState
    {
        READY,
        AHEAD,
        BEHIND
    };

    /// Classifies a cell sequence number against the position the slot currently represents.
    ///
    /// Positions and sequences advance forever and wrap modulo 2^32. The distance between the two values is never
    /// larger than Capacity (bounded by 2^30), therefore the modular difference unambiguously tells the direction.
    /// Only unsigned modular arithmetic is used: no signed conversion, no implementation-defined casts.
    static constexpr SlotState slotState(Index sequence, Index position) noexcept {
        const Index diff = sequence - position;
        if (diff == 0) {
            return SlotState::READY;
        }
        return diff < (std::numeric_limits<Index>::max() / 2 + 1) ? SlotState::AHEAD : SlotState::BEHIND;
    }

    struct alignas(SLOT_ALIGNMENT) Slot {
        std::atomic<Index> sequence{0};
        alignas(ElementAlign) std::byte storage[ElementSize];
    };

    alignas(CacheLineSize) std::atomic<Index> enqueuePos_{0};
    alignas(CacheLineSize) std::atomic<Index> dequeuePos_{0};
    alignas(CacheLineSize) Slot buffer_[Capacity];
};

}  // namespace ebe::detail
