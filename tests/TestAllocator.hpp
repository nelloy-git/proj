#pragma once

#include <cstddef>
#include <new>

/*
 * Shared counting allocator for tests. It records allocation/free counts and
 * the last alignment so tests can assert that a component routes memory
 * through the supplied ebe_allocator.
 */
namespace ebe::test {

struct counting_state {
    int         allocs              = 0;
    int         frees               = 0;
    std::size_t bytes               = 0;
    std::size_t last_alignment      = 0;
    std::size_t last_free_alignment = 0;
};

inline void* counting_alloc(std::size_t size, std::size_t alignment, void* user_data) {
    auto* state = static_cast<counting_state*>(user_data);
    ++state->allocs;
    state->bytes += size;
    state->last_alignment = alignment;
    if (alignment <= alignof(std::max_align_t)) {
        return ::operator new(size, std::nothrow);
    }
    return ::operator new(size, std::align_val_t(alignment), std::nothrow);
}

inline void counting_free(void* ptr, std::size_t alignment, void* user_data) {
    auto* state = static_cast<counting_state*>(user_data);
    ++state->frees;
    state->last_free_alignment = alignment;
    if (alignment <= alignof(std::max_align_t)) {
        ::operator delete(ptr);
        return;
    }
    ::operator delete(ptr, std::align_val_t(alignment));
}

}  // namespace ebe::test
