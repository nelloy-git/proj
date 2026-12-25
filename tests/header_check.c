#include <ebe/ebe.h>

/*
 * Compile-only check: the public header must be valid C17.
 * Taking the address of every function also verifies the signatures.
 */
int ebe_header_check(void) {
    ebe_status (*create_fn)(const char*, const ebe_allocator*, ebe_handle**) = &ebe_create;
    void (*destroy_fn)(ebe_handle*)                                          = &ebe_destroy;
    const char* (*get_name_fn)(const ebe_handle*)                            = &ebe_get_name;
    ebe_status (*set_value_fn)(ebe_handle*, int)                             = &ebe_set_value;
    ebe_status (*get_value_fn)(const ebe_handle*, int*)                      = &ebe_get_value;
    ebe_status (*do_something_fn)(ebe_handle*, int, int*)                    = &ebe_do_something;
    ebe_status (*last_error_fn)(void)                                        = &ebe_last_error;
    const char* (*last_error_message_fn)(void)                               = &ebe_last_error_message;

    /* The allocator callbacks take the requested alignment. */
    ebe_allocator allocator                  = {NULL, NULL, NULL};
    void* (*alloc_fn)(size_t, size_t, void*) = allocator.alloc;
    void (*free_fn)(void*, size_t, void*)    = allocator.free;

    return create_fn != NULL && destroy_fn != NULL && get_name_fn != NULL && set_value_fn != NULL &&
           get_value_fn != NULL && do_something_fn != NULL && last_error_fn != NULL && last_error_message_fn != NULL &&
           alloc_fn == NULL && free_fn == NULL;
}
