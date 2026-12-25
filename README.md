# EventBasedExecution

C++26 library skeleton with a stable C API.

## Layout

```
include/ebe/ebe.h      public C API (valid C17)
include/ebe/ebe.hpp    header-only C++ RAII wrapper
include/details/StringInterner.hpp  header-only string interner (internal C++ utility)
include/details/StrongType.hpp      distinct-type wrapper for scalar ids
include/details/StrongType*.hpp     optional IO/hash/format integrations for StrongType
include/details/Allocator.hpp       std::pmr::memory_resource over ebe_allocator
src/ebe.cpp            implementation (C++26, extern "C" facade)
src/ebe_internal.hpp   internal handle definition
tests/                 GoogleTest suite (ClassNameTest.cpp) + C17 header compile check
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
  for the default allocator. `alloc(size, alignment, user_data)` must return
  memory aligned to `alignment` (a power of two); `free(ptr, alignment,
  user_data)` receives the same alignment. Handles are freed with
  `ebe_destroy()`.
- PMR: `include/details/Allocator.hpp` (`ebe::details::Allocator`) adapts an
  `ebe_allocator` to `std::pmr::memory_resource`, so `std::pmr` containers and
  `std::pmr::polymorphic_allocator` can use the same custom memory source.
- Thread safety: only the last-error slot is thread-local; a handle must
  not be shared between threads concurrently.
- Version macros live in `ebe.h` (`EBE_VERSION_MAJOR/MINOR/PATCH/STRING`).
- Interner: `include/details/StringInterner.hpp`
  (`ebe::details::StringInterner`) maps strings to stable ids
  (`StringInterner::INVALID_ID` = 0), is thread-safe via one fine-grained
  lock, and never removes
  entries, so ids and `lookup()` strings stay valid for its lifetime. Its
  `IdType` is a `StrongType` (`include/details/StrongType.hpp`), so string ids
  cannot be mixed with other integer ids. All storage is `std::pmr`-based: the
  constructor accepts a `std::pmr::memory_resource*` (default resource when
  omitted), so it can share the same custom memory source as the rest of the
  system.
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

Thread sanitizer (separate build directory, mutually exclusive with ASan):

```sh
cmake --preset dev-tsan
cmake --build --preset dev-tsan
ctest --preset dev-tsan
```

## Static analysis and formatting

```sh
clang-tidy -p build tests/*.cpp
cmake --build --preset dev --target format-check   # requires clang-format
```

The `format-check` target is created only when `clang-format` is found.

