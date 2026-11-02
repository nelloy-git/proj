/*
 * Compiles the public C header as C11 to prove that it contains no C++ constructs and that an extension written
 * in plain C can use the same ABI as a C++ one.
 */
#include "ebe_c_api.h"

#include <stddef.h>

static ebe_result EBE_CALL noop(void* user, ebe_event_id event, ebe_buffer payload) {
    (void)user;
    (void)event;
    (void)payload;
    return EBE_RESULT_COMPLETE;
}

int ebe_c_api_header_check(void) {
    ebe_bus* bus = ebe_bus_create();
    if (bus == NULL) {
        return 1;
    }

    ebe_event_id event = 0;
    if (ebe_register_event(bus, "ebe.test.Ping", 1, "PING", &event) != EBE_STATUS_OK) {
        ebe_bus_destroy(bus);
        return 1;
    }

    ebe_subscriber_id subscriber = 0;
    if (ebe_register_subscriber(bus, &noop, NULL, &subscriber) != EBE_STATUS_OK) {
        ebe_bus_destroy(bus);
        return 1;
    }

    if (ebe_subscribe(bus, event, subscriber) != EBE_STATUS_OK) {
        ebe_bus_destroy(bus);
        return 1;
    }

    ebe_bus_destroy(bus);
    return 0;
}
