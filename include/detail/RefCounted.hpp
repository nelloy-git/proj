#pragma once

#include "ObjectPool.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace ebe::impl::detail {

/// Control block shared by every Ref<T> that points at the same object.
///
/// The block lives in the same pool allocation as the object (make_shared layout), so a Ref<T> is a single
/// pointer and the object is reached without a second indirection.
struct RefControlBlock {
    using DeallocFn = void (*)(void* pool, void* block) noexcept;

    std::atomic<std::uint32_t> count{1};
    DeallocFn                  dealloc{nullptr};
    void*                      pool{nullptr};
};

/// One pool block: the control block followed by the object.
template <typename T>
struct RefBlock {
    template <typename... Args>
    explicit RefBlock(RefControlBlock::DeallocFn deallocFn, void* poolPtr, Args&&... args)
        : control{1, deallocFn, poolPtr}, value{std::forward<Args>(args)...} { }

    RefControlBlock control;
    T               value;
};

/// Pool that hands out `RefBlock<T>` blocks, i.e. the storage behind `make_ref<T>()`.
template <typename T, std::size_t Capacity, std::size_t BlockAlign = ::ebe::detail::kCacheLineSize>
using RefPool = ObjectPool<RefBlock<T>, Capacity, BlockAlign>;

template <typename T>
class Ref;

template <typename T, std::size_t Capacity, std::size_t BlockAlign, typename... Args>
[[nodiscard]] Ref<T> make_ref(RefPool<T, Capacity, BlockAlign>& pool, Args&&... args);

/// Returns a block to its pool; stored in the control block so `Ref<T>` stays type-erased.
template <typename T, std::size_t Capacity, std::size_t BlockAlign>
void deallocRefBlock(void* pool, void* block) noexcept {
    static_cast<RefPool<T, Capacity, BlockAlign>*>(pool)->deallocate(static_cast<RefBlock<T>*>(block));
}

/// Non-null, reference-counted handle to a `T` allocated from a `RefPool<T, Capacity>`.
///
/// Behaves like a `std::shared_ptr<T>` obtained from `std::make_shared<T>`: the object and its control block
/// share one allocation, copies bump the count and the last handle destroys the object and returns the block
/// to the pool. A `Ref<T>` is always valid: there is no default constructor, no null state and no `reset()`.
/// Move behaves like copy, so a moved-from `Ref<T>` still refers to the same object.
///
/// The pool must outlive every `Ref<T>` created from it. Copies of different `Ref<T>` instances are safe from
/// different threads; concurrent access to the same instance is not.
template <typename T>
class Ref {
public:
    Ref(const Ref& other) noexcept : block_{other.block_} {
        block_->control.count.fetch_add(1, std::memory_order_relaxed);
    }

    Ref(Ref&& other) noexcept : block_{other.block_} {
        block_->control.count.fetch_add(1, std::memory_order_relaxed);
    }

    Ref& operator=(const Ref& other) noexcept {
        if (this != &other) {
            Ref copy{other};
            swap(copy);
        }
        return *this;
    }

    Ref& operator=(Ref&& other) noexcept {
        if (this != &other) {
            Ref copy{other};
            swap(copy);
        }
        return *this;
    }

    ~Ref() {
        if (block_->control.count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            block_->control.dealloc(block_->control.pool, block_);
        }
    }

    [[nodiscard]] T* get() const noexcept {
        return &block_->value;
    }

    [[nodiscard]] T& operator*() const noexcept {
        return block_->value;
    }

    [[nodiscard]] T* operator->() const noexcept {
        return get();
    }

    [[nodiscard]] std::uint32_t use_count() const noexcept {
        return block_->control.count.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool unique() const noexcept {
        return use_count() == 1;
    }

    void swap(Ref& other) noexcept {
        std::swap(block_, other.block_);
    }

    [[nodiscard]] friend bool operator==(const Ref& lhs, const Ref& rhs) noexcept {
        return lhs.block_ == rhs.block_;
    }

private:
    template <typename U, std::size_t Capacity, std::size_t BlockAlign, typename... Args>
    friend Ref<U> make_ref(RefPool<U, Capacity, BlockAlign>& pool, Args&&... args);

    explicit Ref(RefBlock<T>* block) noexcept : block_{block} { }

    RefBlock<T>* block_;
};

/// Allocates a `RefBlock<T>` from `pool` and constructs `T` from `args`.
/// @throws std::bad_alloc when every block is in use; any exception from `T`'s constructor is propagated after
///         the block is returned to the pool.
template <typename T, std::size_t Capacity, std::size_t BlockAlign, typename... Args>
[[nodiscard]] Ref<T> make_ref(RefPool<T, Capacity, BlockAlign>& pool, Args&&... args) {
    auto* block = pool.allocate(
        &deallocRefBlock<T, Capacity, BlockAlign>, static_cast<void*>(&pool), std::forward<Args>(args)...);
    return Ref<T>{block};
}

}  // namespace ebe::impl::detail
