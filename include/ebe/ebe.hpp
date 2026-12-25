#pragma once

#include <ebe/ebe.h>

#include <stdexcept>
#include <string>
#include <utility>

/*
 * Header-only C++ RAII wrapper around the C API.
 *
 * Errors are reported by throwing ebe::error, which carries the ebe_status
 * code and the message from ebe_last_error_message().
 */
namespace ebe {

class error : public std::runtime_error {
public:
    error(ebe_status status, const std::string& message) : std::runtime_error(message), status_(status) { }

    ebe_status status() const noexcept {
        return status_;
    }

private:
    ebe_status status_;
};

namespace detail {

inline void check(ebe_status status) {
    if (status != EBE_OK) {
        const char* message = ebe_last_error_message();
        throw error(status, message != nullptr ? message : "unknown error");
    }
}

}  // namespace detail

class handle {
public:
    explicit handle(const char* name, const ebe_allocator* allocator = nullptr) : handle_(nullptr) {
        detail::check(ebe_create(name, allocator, &handle_));
    }

    ~handle() {
        ebe_destroy(handle_);
    }

    handle(const handle&)            = delete;
    handle& operator=(const handle&) = delete;

    handle(handle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) { }

    handle& operator=(handle&& other) noexcept {
        if (this != &other) {
            ebe_destroy(handle_);
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    const char* name() const {
        return ebe_get_name(handle_);
    }

    void set_value(int value) {
        detail::check(ebe_set_value(handle_, value));
    }

    int value() const {
        int result = 0;
        detail::check(ebe_get_value(handle_, &result));
        return result;
    }

    int do_something(int input) {
        int result = 0;
        detail::check(ebe_do_something(handle_, input, &result));
        return result;
    }

    ebe_handle* get() const noexcept {
        return handle_;
    }

private:
    ebe_handle* handle_;
};

}  // namespace ebe
