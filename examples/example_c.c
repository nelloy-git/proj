#include <ebe/ebe.h>

#include <stdio.h>

int main(void) {
    ebe_handle* handle = NULL;
    if (ebe_create("example-c", NULL, &handle) != EBE_OK) {
        fprintf(stderr, "ebe_create failed: %s\n", ebe_last_error_message());
        return 1;
    }

    if (ebe_set_value(handle, 41) != EBE_OK) {
        fprintf(stderr, "ebe_set_value failed: %s\n", ebe_last_error_message());
        ebe_destroy(handle);
        return 1;
    }

    int result = 0;
    if (ebe_do_something(handle, 1, &result) != EBE_OK) {
        fprintf(stderr, "ebe_do_something failed: %s\n", ebe_last_error_message());
        ebe_destroy(handle);
        return 1;
    }

    printf("name: %s\n", ebe_get_name(handle));
    printf("do_something(1) -> %d\n", result);

    ebe_destroy(handle);
    return 0;
}
