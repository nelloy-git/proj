/*
 * C ABI of the Event Based Execution bus.
 *
 * This header is the only contract between the host and an extension. It deliberately contains no C++: no
 * std:: types, no templates, no exceptions, no RTTI. An extension may be built by a different compiler, with a
 * different standard library and with different flags, and still link against the host as long as both sides
 * agree on this header.
 *
 * Rules for extensions:
 *   - payloads are serialized FlatBuffers buffers, passed as (pointer, length) pairs;
 *   - the host never frees memory owned by the extension and vice versa;
 *   - no exception may cross the boundary: every entry point returns a status code;
 *   - the extension must call ebe_abi_version() and refuse to load on a mismatch.
 */
#ifndef EBE_C_API_H
#define EBE_C_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bumped whenever the layout or the meaning of anything below changes. */
#define EBE_ABI_VERSION 1u

#if defined(_WIN32)
#  if defined(EBE_BUILDING_LIBRARY)
#    define EBE_API __declspec(dllexport)
#  else
#    define EBE_API __declspec(dllimport)
#  endif
#  define EBE_CALL __cdecl
#else
#  define EBE_API __attribute__((visibility("default")))
#  define EBE_CALL
#endif

/* Opaque handle: the extension never sees the layout of the bus. */
typedef struct ebe_bus ebe_bus;

typedef uint64_t ebe_event_id;
typedef uint64_t ebe_subscriber_id;

/* Status of an API call. */
typedef uint32_t ebe_status;
enum {
    EBE_STATUS_OK                 = 0,
    EBE_STATUS_INVALID_ARGUMENT   = 1,
    EBE_STATUS_UNKNOWN_EVENT      = 2,
    EBE_STATUS_UNKNOWN_SUBSCRIBER = 3,
    EBE_STATUS_ALREADY_SUBSCRIBED = 4,
    EBE_STATUS_NOT_SUBSCRIBED     = 5,
    EBE_STATUS_OUT_OF_MEMORY      = 6,
    EBE_STATUS_INTERNAL           = 7
};

/* Value returned by a subscriber callback. Mirrors ebe::Result. */
typedef uint32_t ebe_result;
enum {
    EBE_RESULT_COMPLETE   = 0,
    EBE_RESULT_RESCHEDULE = 1,
    EBE_RESULT_REPEAT     = 2
};

/* A serialized FlatBuffers buffer. The callee never takes ownership of `data`. */
typedef struct ebe_buffer {
    const uint8_t* data;
    uint64_t       size;
} ebe_buffer;

/*
 * Subscriber callback.
 *
 * `user` is the pointer passed to ebe_register_subscriber(). `event` is the event being dispatched. The
 * callback may be invoked concurrently from several threads, so it must be thread-safe. Returning anything
 * other than one of the EBE_RESULT_* values marks the payload as rejected for this subscriber.
 */
typedef ebe_result(EBE_CALL* ebe_process_fn)(void* user, ebe_event_id event, ebe_buffer payload);

/* Aggregated outcome of ebe_publish(). */
typedef struct ebe_dispatch_report {
    uint64_t completed;
    uint64_t repeated;
    uint64_t rescheduled;
    uint64_t rejected;
} ebe_dispatch_report;

/* Returns EBE_ABI_VERSION of the loaded host. Extensions must compare it with their own. */
EBE_API uint32_t EBE_CALL ebe_abi_version(void);

EBE_API ebe_bus* EBE_CALL ebe_bus_create(void);
EBE_API void EBE_CALL ebe_bus_destroy(ebe_bus* bus);

EBE_API ebe_status EBE_CALL ebe_register_event(ebe_bus*      bus,
                                               const char*   schema_name,
                                               uint32_t      schema_version,
                                               const char*   file_identifier,
                                               ebe_event_id* out_event);

EBE_API ebe_status EBE_CALL ebe_register_subscriber(ebe_bus*            bus,
                                                    ebe_process_fn      process,
                                                    void*               user,
                                                    ebe_subscriber_id*  out_subscriber);

EBE_API ebe_status EBE_CALL ebe_subscribe(ebe_bus* bus, ebe_event_id event, ebe_subscriber_id subscriber);

EBE_API ebe_status EBE_CALL ebe_unsubscribe(ebe_bus* bus, ebe_event_id event, ebe_subscriber_id subscriber);

EBE_API ebe_status EBE_CALL ebe_publish(ebe_bus*             bus,
                                        ebe_event_id         event,
                                        ebe_buffer           payload,
                                        ebe_dispatch_report* out_report);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* EBE_C_API_H */
