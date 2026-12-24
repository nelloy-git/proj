#pragma once

#include <cstdint>

namespace ebe::impl {

struct Payload {
    const std::uint8_t* data{nullptr};
    std::uint32_t       size{0};

    constexpr Payload() noexcept = default;

    constexpr Payload(const std::uint8_t* bytes, std::uint32_t length) noexcept : data{bytes}, size{length} { }

    [[nodiscard]] constexpr bool empty() const noexcept {
        return size == 0;
    }
};

}  // namespace ebe::impl
