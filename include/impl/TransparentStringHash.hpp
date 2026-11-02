#pragma once

#include <cstddef>
#include <functional>
#include <string_view>

namespace ebe::impl::detail {

/// Hash that lets string-keyed maps be probed with a `std::string_view` without materialising a
/// temporary `std::string`.
struct TransparentStringHash {
    using is_transparent = void;

    [[nodiscard]] std::size_t operator()(std::string_view value) const noexcept {
        return std::hash<std::string_view>{}(value);
    }
};

}  // namespace ebe::impl::detail
