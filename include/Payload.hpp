#pragma once

#include <cstdint>
#include <span>

namespace ebe {
    
struct Payload {
    const std::uint8_t* data{nullptr};
    const std::uint32_t size{0};

    constexpr Payload() noexcept = default;

    constexpr Payload(const std::uint8_t* bytes, std::uint32_t length) noexcept : data{bytes}, size{length} { }

    /// Views an arbitrary contiguous byte range as a payload without copying it.
    ///
    /// The length is clamped to the range of std::uint32_t, which is the largest buffer FlatBuffers (and this
    /// type) can address.
    template <typename Byte>
        requires(sizeof(Byte) == 1)
    constexpr Payload(std::span<const Byte> bytes) noexcept
        : data{reinterpret_cast<const std::uint8_t*>(bytes.data())},
          size{static_cast<std::uint32_t>(bytes.size() > UINT32_MAX ? UINT32_MAX : bytes.size())} { }

    [[nodiscard]] constexpr bool empty() const noexcept {
        return size == 0;
    }
};

}  // namespace ebe
