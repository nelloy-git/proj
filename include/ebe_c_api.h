/*
 * C ABI of the Event Based Execution bus.
 *
 * This header is the only contract between the host and an extension. It deliberately contains no C++: no
 * std:: types, no templates, no exceptions, no RTTI. An extension may be built by a different compiler, with a
 * different standard library and with different flags, and still link against the host as long as both sides
 * agree on this header.
 *
 * The surface mirrors ebe::impl::EventBus one-to-one:
 *   - event names, schemas and events are registered and looked up by name;
 *   - subscribers are registered separately and attached to events with ebe_subscribe();
 *   - ebe_publish() only enqueues work; ebe_execute_next()/ebe_execute_all() run the subscribers.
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
#define EBE_ABI_VERSION 13u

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

/* Handles. All identifier spaces start at 1, so 0 is never a valid handle. */
typedef uint64_t ebe_event_name_id;
typedef uint64_t ebe_schema_id;
typedef uint64_t ebe_event_id;
typedef uint64_t ebe_subscriber_id;

/* Sentinel for "this event has no schema". */
#define EBE_SCHEMA_NONE ((ebe_schema_id)0)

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
    EBE_STATUS_INTERNAL           = 7,
    EBE_STATUS_EMPTY              = 8,
    EBE_STATUS_UNKNOWN_SCHEMA     = 10,
    EBE_STATUS_UNKNOWN_NAME       = 11,
    EBE_STATUS_ALREADY_EXISTS     = 12
};

/* Value returned by a subscriber callback. Mirrors ebe::impl::Result. */
typedef uint32_t ebe_result;
enum {
    EBE_RESULT_COMPLETE    = 0,
    EBE_RESULT_REJECTED    = 1,
    EBE_RESULT_UNSUBSCRIBE = 2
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

/* Aggregated outcome of ebe_publish() / ebe_execute_all(). */
typedef struct ebe_dispatch_report {
    uint64_t queued;
    uint64_t skipped;
    uint64_t completed;
    uint64_t rejected;
    uint64_t unsubscribed;
} ebe_dispatch_report;

/* Snapshot of a registered event. */
typedef struct ebe_event_descriptor {
    ebe_event_id  id;
    ebe_schema_id schema; /* EBE_SCHEMA_NONE when the event has no schema. */
} ebe_event_descriptor;

/* Returns EBE_ABI_VERSION of the loaded host. Extensions must compare it with their own. */
EBE_API uint32_t EBE_CALL ebe_abi_version(void);

EBE_API ebe_bus* EBE_CALL ebe_bus_create(void);
EBE_API void EBE_CALL ebe_bus_destroy(ebe_bus* bus);

/* --- event names ----------------------------------------------------------------------------- */

/* Interns `name` and returns its handle. Returns EBE_STATUS_ALREADY_EXISTS when the name is already
 * interned; use ebe_find_event_name to look up the existing handle. */
EBE_API ebe_status EBE_CALL ebe_register_event_name(ebe_bus*           bus,
                                                    const char*        name,
                                                    ebe_event_name_id* out_name);

/* Strings are append-only: an interned event name cannot be released. This always returns
 * EBE_STATUS_UNKNOWN_NAME. */
EBE_API ebe_status EBE_CALL ebe_unregister_event_name(ebe_bus* bus, ebe_event_name_id name);

EBE_API ebe_status EBE_CALL ebe_find_event_name(ebe_bus*           bus,
                                                const char*        name,
                                                ebe_event_name_id* out_name);

/* Returns the number of interned strings. Event names and module names share the same string registry. */
EBE_API ebe_status EBE_CALL ebe_event_name_count(ebe_bus* bus, uint64_t* out_count);

/* --- schemas --------------------------------------------------------------------------------- */

/*
 * Description of a schema passed to ebe_register_schema() and ebe_register_event_with_schema().
 *
 * `name` and `binary_schema` are required. The pair (module, name) identifies the schema; the C API uses
 * the default module. `binary_schema` is the serialized FlatBuffers binary schema (`.bfbs`).
 */
typedef struct ebe_schema_info {
    const char*    name;                /* required, non-empty */
    const uint8_t* binary_schema;       /* required, serialized .bfbs */
    uint64_t       binary_schema_size;  /* size of binary_schema in bytes */
} ebe_schema_info;

/* Registers a schema described by `info`.
 *
 * Not idempotent: an already registered (module, name) pair is rejected with EBE_STATUS_ALREADY_EXISTS;
 * use ebe_find_schema to look up the existing handle. */
EBE_API ebe_status EBE_CALL ebe_register_schema(ebe_bus*               bus,
                                                const ebe_schema_info* info,
                                                ebe_schema_id*         out_schema);

EBE_API ebe_status EBE_CALL ebe_unregister_schema(ebe_bus* bus, ebe_schema_id schema);

/* Returns the schema registered under `name` in the default module. */
EBE_API ebe_status EBE_CALL ebe_find_schema(ebe_bus*       bus,
                                            const char*    name,
                                            ebe_schema_id* out_schema);

/* Returns the first schema whose canonical content hash equals `fingerprint`. */
EBE_API ebe_status EBE_CALL ebe_find_schema_by_fingerprint(ebe_bus*       bus,
                                                           uint64_t       fingerprint,
                                                           ebe_schema_id* out_schema);

/* Writes the canonical content hash of `schema` to `out_fingerprint`. */
EBE_API ebe_status EBE_CALL ebe_schema_fingerprint(ebe_bus*       bus,
                                                   ebe_schema_id  schema,
                                                   uint64_t*      out_fingerprint);

/* Writes 1 to `out_equal` when both schemas describe the same content, 0 otherwise. */
EBE_API ebe_status EBE_CALL ebe_schemas_equal(ebe_bus*      bus,
                                              ebe_schema_id lhs,
                                              ebe_schema_id rhs,
                                              uint32_t*     out_equal);

/* Returns the number of distinct schemas (by content), not the number of registrations. */
EBE_API ebe_status EBE_CALL ebe_schema_count(ebe_bus* bus, uint64_t* out_count);

/* --- events ---------------------------------------------------------------------------------- */

/*
 * Registers an event named `name`, optionally bound to `schema`.
 * Pass EBE_SCHEMA_NONE for an event without a schema.
 */
EBE_API ebe_status EBE_CALL ebe_register_event(ebe_bus*      bus,
                                               const char*   name,
                                               ebe_schema_id schema,
                                               ebe_event_id* out_event);

/* Registers the schema described by `info` and the event in one call.
 * An already registered schema is reused when its file identifier matches; otherwise the call fails with
 * EBE_STATUS_ALREADY_EXISTS. */
EBE_API ebe_status EBE_CALL ebe_register_event_with_schema(ebe_bus*               bus,
                                                           const char*            name,
                                                           const ebe_schema_info* info,
                                                           ebe_event_id*          out_event);

EBE_API ebe_status EBE_CALL ebe_unregister_event(ebe_bus* bus, ebe_event_id event);

EBE_API ebe_status EBE_CALL ebe_find_event(ebe_bus*      bus,
                                           const char*   name,
                                           ebe_event_id* out_event);

EBE_API ebe_status EBE_CALL ebe_describe_event(ebe_bus*              bus,
                                               ebe_event_id          event,
                                               ebe_event_descriptor* out_descriptor);

EBE_API ebe_status EBE_CALL ebe_event_count(ebe_bus* bus, uint64_t* out_count);

/* Writes 1 to `out_present` when the event exists, 0 otherwise. */
EBE_API ebe_status EBE_CALL ebe_has_event(ebe_bus* bus, ebe_event_id event, uint32_t* out_present);

/* --- subscribers ----------------------------------------------------------------------------- */

EBE_API ebe_status EBE_CALL ebe_register_subscriber(ebe_bus*           bus,
                                                    ebe_process_fn     process,
                                                    void*              user,
                                                    ebe_subscriber_id* out_subscriber);

EBE_API ebe_status EBE_CALL ebe_unregister_subscriber(ebe_bus* bus, ebe_subscriber_id subscriber);

EBE_API ebe_status EBE_CALL ebe_subscribe(ebe_bus* bus, ebe_event_id event, ebe_subscriber_id subscriber);

EBE_API ebe_status EBE_CALL ebe_unsubscribe(ebe_bus* bus, ebe_event_id event, ebe_subscriber_id subscriber);

/* Writes 1 to `out_present` when the subscriber exists, 0 otherwise. */
EBE_API ebe_status EBE_CALL ebe_has_subscriber(ebe_bus*          bus,
                                               ebe_subscriber_id subscriber,
                                               uint32_t*         out_present);

/* Writes the number of subscribers attached to `event` to `out_count`. */
EBE_API ebe_status EBE_CALL ebe_subscriber_count(ebe_bus* bus, ebe_event_id event, uint64_t* out_count);

/* --- messages -------------------------------------------------------------------------------- */

/*
 * Opaque, immutable, reference-counted payload buffer.
 *
 * A message lets a publisher build a payload once and publish it to any number of events without the bus
 * copying it again: ebe_publish_message() only retains the message for every queue entry and releases it after
 * dispatch. The caller keeps its own reference and must release it with ebe_message_release().
 *
 * A message keeps the buffer pool of the bus that created it alive, so it may outlive that bus, and the same
 * message may be published to several buses.
 */
typedef struct ebe_message ebe_message;

/* Creates a message by copying `size` bytes from `data`. The returned message carries one reference owned by
 * the caller. `data` may be NULL only when `size` is 0.
 *
 * The bytes come from the bus's buffer pool, so a steady publish rate does not allocate on every message. */
EBE_API ebe_status EBE_CALL ebe_message_create(ebe_bus*       bus,
                                               const uint8_t* data,
                                               uint64_t       size,
                                               ebe_message**  out_message);

/* Adds a reference. Every retain must be balanced by a release. */
EBE_API ebe_status EBE_CALL ebe_message_retain(ebe_message* message);

/* Drops a reference; the bytes are freed when the last reference is released. */
EBE_API ebe_status EBE_CALL ebe_message_release(ebe_message* message);

/* @return the payload bytes, or NULL for an empty message. */
EBE_API const uint8_t* EBE_CALL ebe_message_data(const ebe_message* message);

/* @return the payload size in bytes. */
EBE_API uint64_t EBE_CALL ebe_message_size(const ebe_message* message);

/* --- delivery -------------------------------------------------------------------------------- */

/*
 * Enqueues a payload for every subscriber of `event`.
 *
 * Delivery is deferred: ebe_publish() only appends entries to the bus queue. Call ebe_execute_next() from a
 * worker thread, or ebe_execute_all() to drain the queue, to invoke the subscribers.
 */
EBE_API ebe_status EBE_CALL ebe_publish(ebe_bus*             bus,
                                        ebe_event_id         event,
                                        ebe_buffer           payload,
                                        ebe_dispatch_report* out_report);

/* Publishes `message` without copying it. The bus retains the message for every queue entry and releases it
 * after dispatch, so the caller may release its own reference as soon as this call returns. The payload is
 * verified against the event's schema exactly like ebe_publish(). */
EBE_API ebe_status EBE_CALL ebe_publish_message(ebe_bus*             bus,
                                                ebe_event_id         event,
                                                ebe_message*         message,
                                                ebe_dispatch_report* out_report);

/* Processes one queued entry. Returns EBE_STATUS_EMPTY when the queue is empty. */
EBE_API ebe_status EBE_CALL ebe_execute_next(ebe_bus* bus, ebe_result* out_result);

/* Processes one subscriber's mailbox and reports the batch outcome. Returns EBE_STATUS_EMPTY when
 * there is no work. Prefer this over ebe_execute_next() when the caller needs the number of events
 * that were actually processed. */
EBE_API ebe_status EBE_CALL ebe_execute_next_batch(ebe_bus* bus, ebe_dispatch_report* out_report);

/* Drains the queue, processing every entry. */
EBE_API ebe_status EBE_CALL ebe_execute_all(ebe_bus* bus, ebe_dispatch_report* out_report);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* EBE_C_API_H */
