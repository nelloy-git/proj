#pragma once

#include <ebe/ebe.h>

#include <string>

/*
 * Internal definition of the opaque handle. Never exposed to C consumers.
 */
struct ebe_handle {
    std::string   name;
    int           value = 0;
    ebe_allocator allocator{};
};
