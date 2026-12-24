# EventBasedExecution

C++26 library skeleton with a stable C API.

## Layout

```
include/ebe/ebe.h      public C API (valid C17)
include/ebe/ebe.hpp    header-only C++ RAII wrapper
src/ebe.cpp            implementation (C++26, extern "C" facade)
src/ebe_internal.hpp   internal handle definition
tests/                 GoogleTest suite + C17 header compile check
examples/              example_c (C17) and example_cpp (RAII wrapper)
```

## Design decisions

- Implementation is C++26; the public header is plain C17 and is verified
  by a compile-only OBJECT target (`tests/header_check.c`, `-pedantic-errors`).
- `BUILD_SHARED_LIBS` selects static (default) or shared; symbols are
  exported via a generated `ebe_export.h` (`EBE_API` macro).
- Errors: `enum ebe_status` return codes plus a thread-local last error
  (`ebe_last_error()`, `ebe_last_error_message()`).
- Memory: `ebe_create()` accepts an optional `ebe_allocator`; pass `NULL`
  for the default allocator. Handles are freed with `ebe_destroy()`.
- Thread safety: only the last-error slot is thread-local; a handle must
  not be shared between threads concurrently.
- Version macros live in `ebe.h` (`EBE_VERSION_MAJOR/MINOR/PATCH/STRING`).
- No install rules yet; the library is consumed from the build tree via
  the `ebe::ebe` CMake alias.

## Build

```sh
cmake --preset dev
cmake --build --preset dev
```

## Test

```sh
ctest --preset dev
```

## Run examples

```sh
./build/examples/example_c
./build/examples/example_cpp
```

## Sanitizers

```sh
cmake --preset dev-asan
cmake --build --preset dev-asan
ctest --preset dev-asan
```

