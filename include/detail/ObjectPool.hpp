#pragma once

#include "Config.hpp"

#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <utility>

namespace ebe::impl::detail {

/// Reads the free-list link stored in a raw block.
///
/// `std::start_lifetime_as` is the standard way to start a `void*` lifetime in raw storage, but libstdc++ only
/// provides it from version 16 on. The `memcpy` fallback is equivalent: `memcpy` implicitly creates objects of
/// implicit-lifetime type in the destination, and the compiler folds it into a single load/store.
inline void* readFreeLink(void* block) noexcept {
#if defined(__cpp_lib_start_lifetime_as) && __cpp_lib_start_lifetime_as >= 202207L
    return *std::start_lifetime_as<void*>(block);
#else
    void* link = nullptr;
    std::memcpy(&link, block, sizeof(link));
    return link;
#endif
}

/// Writes the free-list link into a raw block, starting the `void*` lifetime there.
inline void writeFreeLink(void* block, void* link) noexcept {
#if defined(__cpp_lib_start_lifetime_as) && __cpp_lib_start_lifetime_as >= 202207L
    *std::start_lifetime_as<void*>(block) = link;
#else
    std::memcpy(block, &link, sizeof(link));
#endif
}

/// Futex-like lock: blocks in the kernel instead of spinning, so a contended pool does not burn a core.
class PoolLock {
public:
    PoolLock() noexcept = default;

    PoolLock(const PoolLock&)            = delete;
    PoolLock& operator=(const PoolLock&) = delete;

    void lock() noexcept {
        while (locked_.exchange(true, std::memory_order_acquire)) {
            locked_.wait(true, std::memory_order_relaxed);
        }
    }

    void unlock() noexcept {
        locked_.store(false, std::memory_order_release);
        locked_.notify_one();
    }

private:
    std::atomic<bool> locked_{false};
};

/// Fixed-capacity object pool with inline storage.
///
/// The blocks live inside the pool object, so constructing a pool never touches the heap and never throws.
/// `allocate()` constructs `T` in place and `deallocate()` destroys it, so the pool owns the object lifetime.
/// All operations are thread-safe. The pool must outlive every object it hands out.
///
/// `BlockAlign` is the *minimum* block alignment; the effective alignment is `max(BlockAlign, alignof(T))`.
/// The default isolates every block on its own cache line; pass `sizeof(void*)` for a compact layout. The pool
/// inherits the effective alignment, so an owner that embeds it becomes over-aligned as well and must be
/// created with `new`/on the stack, not with `malloc`.
///
/// `sizeof(ObjectPool)` is `Capacity * roundUp(sizeof(T), effectiveAlign)` plus the bookkeeping members,
/// rounded up to the effective alignment. Sizing the pool is the caller's responsibility.
template <typename T,
          std::size_t Capacity,
          std::size_t BlockAlign = std::max(std::alignment_of<T>(), ::ebe::detail::kCacheLineSize)>
class ObjectPool {
    static_assert(std::is_object_v<T>, "ObjectPool requires an object type");
    static_assert(not std::is_array_v<T>, "ObjectPool does not support array types");
    static_assert(std::is_nothrow_destructible_v<T>, "ObjectPool requires a nothrow destructor");
    static_assert(Capacity > 0, "ObjectPool requires a positive capacity");
    static_assert(std::has_single_bit(BlockAlign), "BlockAlign must be a power of two");
    static_assert(BlockAlign >= sizeof(void*), "BlockAlign must fit a free-list pointer");

public:
    ObjectPool() noexcept {
        void* head = nullptr;
        for (std::size_t i = Capacity; i-- > 0;) {
            void* block = storage_ + i * kBlockStride;
            writeFreeLink(block, head);
            head = block;
        }
        freeList_ = head;
    }

    ~ObjectPool() {
        assert(inUse_ == 0 && "ObjectPool destroyed while objects are still allocated");
    }

    ObjectPool(const ObjectPool&)            = delete;
    ObjectPool& operator=(const ObjectPool&) = delete;
    ObjectPool(ObjectPool&&)                 = delete;
    ObjectPool& operator=(ObjectPool&&)      = delete;

    /// Constructs a `T` from `args` in a pooled block.
    /// @throws std::bad_alloc when every block is in use; any exception from `T`'s constructor is propagated
    ///         after the block is returned to the pool.
    template <typename... Args>
    [[nodiscard]] T* allocate(Args&&... args) {
        std::byte* block = acquireBlock();
        try {
            return std::construct_at(reinterpret_cast<T*>(block), std::forward<Args>(args)...);
        } catch (...) {
            releaseBlock(block);
            throw;
        }
    }

    /// Destroys `ptr` and returns its block to the pool.
    void deallocate(T* ptr) noexcept {
        std::destroy_at(ptr);
        releaseBlock(reinterpret_cast<std::byte*>(ptr));
    }

    /// @return the fixed number of blocks.
    [[nodiscard]] static constexpr std::size_t capacity() noexcept {
        return Capacity;
    }

    /// @return the number of blocks currently handed out.
    [[nodiscard]] std::size_t inUse() const noexcept {
        std::lock_guard guard{lock_};
        return inUse_;
    }

    /// @return the number of blocks that can still be handed out.
    [[nodiscard]] std::size_t available() const noexcept {
        std::lock_guard guard{lock_};
        return Capacity - inUse_;
    }

private:
    std::byte* acquireBlock() {
        std::lock_guard guard{lock_};
        if (freeList_ == nullptr) {
            throw std::bad_alloc{};
        }

        void* node = freeList_;
        freeList_  = readFreeLink(node);
        ++inUse_;
        return static_cast<std::byte*>(node);
    }

    void releaseBlock(std::byte* block) noexcept {
        std::lock_guard guard{lock_};

        writeFreeLink(block, freeList_);
        freeList_ = block;
        --inUse_;
    }

    mutable PoolLock lock_;

    void*       freeList_{nullptr};
    std::size_t inUse_{0};

    using Block = std::aligned_storage<sizeof(T), BlockAlign>;
    

    alignas(kBlockAlign) std::byte storage_[Capacity * kBlockStride];
};

}  // namespace ebe::impl::detail
