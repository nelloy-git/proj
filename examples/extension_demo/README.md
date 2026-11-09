# Extension demo

This example shows the C ABI in action:

- the host creates an `ebe_bus`, registers its schemas and the `Ping`, `Pong` and `Done` events;
- three shared libraries are loaded with `dlopen` and register their subscribers through
  `ebe_extension_init`;
- the host starts four worker threads that call `ebe_execute_next`;
- the extensions interact by publishing events back into the bus.

## Interaction

```
Ping(0) -> Pong(0) -> Ping(1) -> Pong(1) -> Ping(2) -> Pong(2) -> Done(2)
```

- `ping_extension` turns `Ping(v)` into `Pong(v)`;
- `pong_extension` turns `Pong(v)` into `Ping(v + 1)` while `v + 1 < 3`, otherwise into `Done(v)`;
- `logger_extension` logs every event.

## Event resolution

There is no context passed to extensions. The host registers the events, and each extension resolves the
events it needs by name through the C API:

```c
 ebe_find_event(bus, "Ping", &ping_event);
```

The event names (`Ping`, `Pong`, `Done`) are the documented contract between the host and its extensions.

## Schema verification

The host registers each schema together with its binary schema, which `flatc --bfbs-gen-embed` embeds in the
generated header:

```cpp
ebe_schema_info info{};
info.name            = "Ping";
info.version         = 1;
info.file_identifier = "PING";
info.bfbs            = ebe::demo::Ping::BinarySchema::data();
info.bfbs_size       = ebe::demo::Ping::BinarySchema::size();
ebe_register_schema(bus, &info, &ping_schema);
```

`ebe_publish` then verifies every payload against that binary schema before it reaches the queue, so a payload
produced by a different layout is rejected once, in the host, instead of being re-verified by every subscriber.
Extensions keep a cheap `flatbuffers::BufferHasIdentifier` check as a guard for a host that registered the
schema without a binary schema.

## Large payloads

`ebe_publish` copies the payload into the bus. For large payloads, or when the same payload is published to
several events, build it once and publish it through a reference-counted message instead:

```c
ebe_message* message = NULL;
ebe_message_create(bus, buffer, size, &message);
ebe_publish_message(bus, event, message, &report);
ebe_message_release(message);   /* the bus keeps its own reference until dispatch */
```

The bus retains the message for every queue entry and releases it after the subscriber has run, so the publisher
may drop its own reference as soon as `ebe_publish_message` returns. The bytes come from the bus's buffer pool,
so a steady publish rate does not allocate on every message.

## Build and run

```sh
cmake --preset dev
cmake --build build --target ExtensionDemo
./build/examples/extension_demo/ExtensionDemo
```

or via CTest:

```sh
ctest --test-dir build -R ExtensionDemo --output-on-failure
```

## Extension ABI

Every extension exports:

```cpp
extern "C" EBE_API ebe_status EBE_CALL ebe_extension_init(ebe_bus* bus);
```

The extension must stay loaded until the bus is destroyed; the demo keeps the `dlopen` handles alive until
after `ebe_bus_destroy`.
