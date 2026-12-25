cmake_minimum_required(VERSION 4.0)

project(EventBasedExecution VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The project does not use C++ modules. Disable module dependency scanning so
# compile_commands.json stays free of GCC-only flags (-fmodules-ts,
# -fmodule-mapper=*, -fdeps-format=*) that clangd/clang-tidy cannot parse.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

option(BUILD_SHARED_LIBS "Build shared libraries instead of static ones" OFF)
option(EBE_BUILD_TESTS "Build the test suite" ON)
option(EBE_BUILD_EXAMPLES "Build the examples" ON)
option(EBE_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

function(ebe_enable_warnings target)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
endfunction()

function(ebe_enable_sanitizers target)
    if(NOT EBE_ENABLE_SANITIZERS)
        return()
    endif()
    target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    get_target_property(target_type ${target} TYPE)
    if(NOT target_type STREQUAL "OBJECT_LIBRARY")
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
endfunction()

# Optional formatting gate: `cmake --build --preset dev --target format-check`.
# The target only exists when clang-format is available.
find_program(EBE_CLANG_FORMAT NAMES clang-format clang-format-21 clang-format-20 clang-format-19)
if(EBE_CLANG_FORMAT)
    file(GLOB_RECURSE EBE_FORMAT_SOURCES
        ${PROJECT_SOURCE_DIR}/include/*.h
        ${PROJECT_SOURCE_DIR}/include/*.hpp
        ${PROJECT_SOURCE_DIR}/src/*.cpp
        ${PROJECT_SOURCE_DIR}/src/*.hpp
        ${PROJECT_SOURCE_DIR}/tests/*.c
        ${PROJECT_SOURCE_DIR}/tests/*.cpp
        ${PROJECT_SOURCE_DIR}/tests/*.hpp
        ${PROJECT_SOURCE_DIR}/examples/*.c
        ${PROJECT_SOURCE_DIR}/examples/*.cpp
    )
    add_custom_target(format-check
        COMMAND ${EBE_CLANG_FORMAT} --dry-run --Werror ${EBE_FORMAT_SOURCES}
        COMMENT "Checking formatting with clang-format"
        VERBATIM
    )
endif()

add_subdirectory(src)

if(EBE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(EBE_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
