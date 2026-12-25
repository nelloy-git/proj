#pragma once

#include "StrongType.hpp"

#include <format>

/*
 * std::formatter support for StrongType. The wrapped value is formatted with
 * its own formatter, so format specs (e.g. "{:x}") keep working.
 * Kept separate from StrongType.hpp to avoid pulling <format> into every
 * translation unit.
 */
template <typename T, typename Tag>
struct std::formatter<ebe::details::StrongType<T, Tag>> : std::formatter<T> {
    template <typename FormatContext>
    auto format(const ebe::details::StrongType<T, Tag>& value, FormatContext& ctx) const {
        return std::formatter<T>::format(value.value(), ctx);
    }
};
