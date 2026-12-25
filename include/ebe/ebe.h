#ifndef EBE_EBE_H
#define EBE_EBE_H

#include <stddef.h>

#include <ebe/ebe_export.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EBE_VERSION_MAJOR 0
#define EBE_VERSION_MINOR 1
#define EBE_VERSION_PATCH 0
#define EBE_VERSION_STRING "0.1.0"

/*
 * Status codes returned by the API.
 *
 * Every function that returns ebe_status also records the outcome in a
 * thread-local slot, readable via ebe_last_error() and
 * ebe_last_error_message(). The slot always reflects the most recent API
 * call made from the current thread.
 */
typedef enum ebe_status {
    EBE_OK = 0,
    EBE_ERR_INVALID_ARG = 1,
    EBE_ERR_OUT_OF_MEMORY = 2,
    EBE_ERR_INVALID_STATE = 3
} ebe_status;

/*
 * Custom memory allocator.
 *
 * Pass a pointer to this struct to ebe_create() to control how the handle
 * itself is allocated. Both callbacks must be non-NULL; user_data is passed
 * through unchanged. Pass NULL to ebe_create() to use the default allocator.
 *
 * alloc() must return a block of at least size bytes aligned to alignment
 * (a power of two), or NULL on failure. free() receives the same alignment
 * that was passed to alloc() for the block being released.
 */
typedef struct ebe_allocator {
    void* (*alloc)(size_t size, size_t alignment, void* user_data);
    void (*free)(void* ptr, size_t alignment, void* user_data);
    void* user_data;
} ebe_allocator;

/* Opaque handle. */
typedef struct ebe_handle ebe_handle;

/*
 * Creates a handle with the given name.
 *
 * On success stores the new handle in *out_handle and returns EBE_OK.
 * On failure *out_handle is set to NULL and an error status is returned.
 *
 * Thread safety: a handle must not be used from multiple threads
 * concurrently; only the last-error slot is thread-local.
 */
EBE_API ebe_status ebe_create(const char* name, const ebe_allocator* allocator,
                              ebe_handle** out_handle);

/*
 * Destroys a handle. Passing NULL is a no-op.
 */
EBE_API void ebe_destroy(ebe_handle* handle);

/*
 * Returns the handle name. The string is owned by the handle and stays
 * valid until ebe_destroy(). Returns NULL and sets the last error if
 * handle is NULL.
 */
EBE_API const char* ebe_get_name(const ebe_handle* handle);

/* Stores an integer value in the handle. */
EBE_API ebe_status ebe_set_value(ebe_handle* handle, int value);

/* Reads the integer value stored in the handle. */
EBE_API ebe_status ebe_get_value(const ebe_handle* handle, int* out_value);

/*
 * Demo operation: computes value + input and stores it in *out_result.
 */
EBE_API ebe_status ebe_do_something(ebe_handle* handle, int input, int* out_result);

/* Returns the status of the most recent API call in the current thread. */
EBE_API ebe_status ebe_last_error(void);

/*
 * Returns a human-readable description of the most recent error in the
 * current thread. The string is static and valid until the next API call
 * in the same thread.
 */
EBE_API const char* ebe_last_error_message(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* EBE_EBE_H */
