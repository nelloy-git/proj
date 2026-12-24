cmake_minimum_required(VERSION 4.0)

set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${CMAKE_CURRENT_LIST_DIR}/cmake/")

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(VERIFY_INTERFACE_HEADER_SETS ON)

project(EventBasedExecution LANGUAGES C CXX)

# Third-party dependencies
set(FLATBUFFERS_INSTALL OFF CACHE BOOL "" FORCE)
set(FLATBUFFERS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
# Only the compiler is needed: the runtime is header-only, so nothing links libflatbuffers.
set(FLATBUFFERS_BUILD_FLATLIB OFF CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/3rd_party/flatbuffers" "${CMAKE_BINARY_DIR}/flatbuffers")

set(BUILD_GMOCK ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/3rd_party/googletest" "${CMAKE_BINARY_DIR}/googletest")

# Assumed cache line size used to pad hot atomics (see include/detail/Config.hpp). Must be a power of two.
# This is a build-time constant, not a runtime setting: it feeds alignas() and static_assert().
set(EBE_CACHE_LINE_SIZE 64 CACHE STRING "Assumed cache line size in bytes (power of two)")

# Header-only part of the library: targets that only need the headers link this instead of `ebe`.
# The flatbuffers headers are exposed here because the core verifies payloads against a binary schema without
# linking libflatbuffers.
add_library(ebe_headers INTERFACE)
target_include_directories(ebe_headers
    INTERFACE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/3rd_party/flatbuffers/include"
)
target_compile_definitions(ebe_headers
    INTERFACE
        EBE_CACHE_LINE_SIZE=${EBE_CACHE_LINE_SIZE}
)

enable_testing()

# Generate the binary schema next to the C++ headers (`*_bfbs_generated.h`). The core uses it to identify
# schemas by content, so every schema target needs it. Set here so all subdirectories inherit the flags.
set(FLATBUFFERS_FLATC_SCHEMA_EXTRA_ARGS "--cpp-std=C++17" "--cpp-static-reflection" "--bfbs-gen-embed")

add_subdirectory(schema)
add_subdirectory(src)
add_subdirectory(examples)
add_subdirectory(test)
add_subdirectory(bench)
