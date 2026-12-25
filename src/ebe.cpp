#include "ebe_internal.hpp"

#include <ebe/ebe.h>

#include <cstddef>
#include <new>

namespace {

thread_local ebe_status  tls_last_error         = EBE_OK;
thread_local const char* tls_last_error_message = "no error";

void set_error(ebe_status status, const char* message) noexcept {
    tls_last_error         = status;
    tls_last_error_message = message;
}

void clear_error() noexcept {
    tls_last_error         = EBE_OK;
    tls_last_error_message = "no error";
}

void* default_alloc(std::size_t size, std::size_t alignment, void* /*user_data*/) noexcept {
    if (alignment <= alignof(std::max_align_t)) {
        return ::operator new(size, std::nothrow);
    }
    return ::operator new(size, std::align_val_t(alignment), std::nothrow);
}

void default_free(void* ptr, std::size_t alignment, void* /*user_data*/) noexcept {
    if (alignment <= alignof(std::max_align_t)) {
        ::operator delete(ptr);
        return;
    }
    ::operator delete(ptr, std::align_val_t(alignment));
}

}  // namespace

extern "C" {

ebe_status ebe_create(const char* name, const ebe_allocator* allocator, ebe_handle** out_handle) {
    if (out_handle == nullptr) {
        set_error(EBE_ERR_INVALID_ARG, "out_handle must not be NULL");
        return EBE_ERR_INVALID_ARG;
    }
    *out_handle = nullptr;

    if (name == nullptr) {
        set_error(EBE_ERR_INVALID_ARG, "name must not be NULL");
        return EBE_ERR_INVALID_ARG;
    }

    ebe_allocator effective = {default_alloc, default_free, nullptr};
    if (allocator != nullptr) {
        if (allocator->alloc == nullptr || allocator->free == nullptr) {
            set_error(EBE_ERR_INVALID_ARG, "allocator must provide both alloc and free");
            return EBE_ERR_INVALID_ARG;
        }
        effective = *allocator;
    }

    void* memory = effective.alloc(sizeof(ebe_handle), alignof(ebe_handle), effective.user_data);
    if (memory == nullptr) {
        set_error(EBE_ERR_OUT_OF_MEMORY, "failed to allocate handle");
        return EBE_ERR_OUT_OF_MEMORY;
    }

    ebe_handle* handle = new (memory) ebe_handle();
    try {
        handle->name      = name;
        handle->allocator = effective;
    } catch (...) {
        handle->~ebe_handle();
        effective.free(memory, alignof(ebe_handle), effective.user_data);
        set_error(EBE_ERR_OUT_OF_MEMORY, "failed to initialize handle");
        return EBE_ERR_OUT_OF_MEMORY;
    }

    *out_handle = handle;
    clear_error();
    return EBE_OK;
}

void ebe_destroy(ebe_handle* handle) {
    if (handle == nullptr) {
        return;
    }
    const ebe_allocator allocator = handle->allocator;
    handle->~ebe_handle();
    allocator.free(handle, alignof(ebe_handle), allocator.user_data);
    clear_error();
}

const char* ebe_get_name(const ebe_handle* handle) {
    if (handle == nullptr) {
        set_error(EBE_ERR_INVALID_ARG, "handle must not be NULL");
        return nullptr;
    }
    clear_error();
    return handle->name.c_str();
}

ebe_status ebe_set_value(ebe_handle* handle, int value) {
    if (handle == nullptr) {
        set_error(EBE_ERR_INVALID_ARG, "handle must not be NULL");
        return EBE_ERR_INVALID_ARG;
    }
    handle->value = value;
    clear_error();
    return EBE_OK;
}

ebe_status ebe_get_value(const ebe_handle* handle, int* out_value) {
    if (handle == nullptr) {
        set_error(EBE_ERR_INVALID_ARG, "handle must not be NULL");
        return EBE_ERR_INVALID_ARG;
    }
    if (out_value == nullptr) {
        set_error(EBE_ERR_INVALID_ARG, "out_value must not be NULL");
        return EBE_ERR_INVALID_ARG;
    }
    *out_value = handle->value;
    clear_error();
    return EBE_OK;
}

ebe_status ebe_do_something(ebe_handle* handle, int input, int* out_result) {
    if (handle == nullptr) {
        set_error(EBE_ERR_INVALID_ARG, "handle must not be NULL");
        return EBE_ERR_INVALID_ARG;
    }
    if (out_result == nullptr) {
        set_error(EBE_ERR_INVALID_ARG, "out_result must not be NULL");
        return EBE_ERR_INVALID_ARG;
    }
    *out_result = handle->value + input;
    clear_error();
    return EBE_OK;
}

ebe_status ebe_last_error(void) {
    return tls_last_error;
}

const char* ebe_last_error_message(void) {
    return tls_last_error_message;
}

}  // extern "C"
