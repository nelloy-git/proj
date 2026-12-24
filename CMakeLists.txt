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

add_subdirectory(src)

if(EBE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(EBE_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
