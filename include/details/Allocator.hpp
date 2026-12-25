#pragma once

#include "ebe/ebe.h"

#include <cstddef>
#include <memory_resource>
#include <new>
#include <stdexcept>

/*
 * std::pmr::memory_resource adapter over the C ebe_allocator.
 *
 * The standard has no "std::pmr::allocator"; the pmr allocator is
 * std::pmr::polymorphic_allocator<T>, which forwards to a
 * std::pmr::memory_resource. This class is that resource: it routes every
 * allocation through the alloc/free callbacks of an ebe_allocator, so pmr
 * containers and std::allocate_shared can use the same custom memory source
 * as the C API.
 *
 * - do_allocate() forwards the requested alignment to ebe_allocator::alloc
 *   and throws std::bad_alloc when the C allocator returns NULL.
 * - do_deallocate() forwards the same alignment to ebe_allocator::free.
 * - Two resources compare equal when they wrap the same alloc/free callbacks
 *   and the same user_data, which lets pmr containers move memory between
 *   them safely.
 */
namespace ebe::details {

class Allocator final : public std::pmr::memory_resource {
public:
    /*
     * Wraps allocator. Both callbacks must be non-NULL (the same contract as
     * ebe_create()); std::invalid_argument is thrown otherwise.
     */
    explicit Allocator(const ebe_allocator& allocator) : allocator_(allocator) {
        if (allocator_.alloc == nullptr || allocator_.free == nullptr) {
            throw std::invalid_argument("ebe::details::Allocator requires both alloc and free");
        }
    }

    Allocator(const Allocator&)            = delete;
    Allocator& operator=(const Allocator&) = delete;
    Allocator(Allocator&&)                 = delete;
    Allocator& operator=(Allocator&&)      = delete;

    ~Allocator() override = default;

    /* The wrapped C allocator. */
    const ebe_allocator& get() const noexcept {
        return allocator_;
    }

    /*
     * Convenience: a std::pmr::polymorphic_allocator bound to this resource,
     * e.g. for std::pmr containers or std::allocate_shared.
     */
    std::pmr::polymorphic_allocator<std::byte> polymorphic() noexcept {
        return {this};
    }

private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override;
    void  do_deallocate(void* ptr, std::size_t bytes, std::size_t alignment) override;
    bool  do_is_equal(const std::pmr::memory_resource& other) const noexcept override;

    ebe_allocator allocator_;
};

inline void* Allocator::do_allocate(std::size_t bytes, std::size_t alignment) {
    if (bytes == 0) {
        bytes = 1;
    }

    void* ptr = allocator_.alloc(bytes, alignment, allocator_.user_data);
    if (ptr == nullptr) {
        throw std::bad_alloc();
    }
    return ptr;
}

inline void Allocator::do_deallocate(void* ptr, std::size_t /*bytes*/, std::size_t alignment) {
    if (ptr == nullptr) {
        return;
    }
    allocator_.free(ptr, alignment, allocator_.user_data);
}

inline bool Allocator::do_is_equal(const std::pmr::memory_resource& other) const noexcept {
    if (this == &other) {
        return true;
    }
    const auto* that = dynamic_cast<const Allocator*>(&other);
    if (that == nullptr) {
        return false;
    }
    return allocator_.alloc == that->allocator_.alloc && allocator_.free == that->allocator_.free &&
           allocator_.user_data == that->allocator_.user_data;
}

}  // namespace ebe::details
