#pragma once

#include "StrongType.hpp"

#include <cstddef>
#include <functional>

/*
 * std::hash support for StrongType, so wrapped ids can be used as keys in
 * unordered containers. Kept separate from StrongType.hpp to avoid pulling
 * <functional> into every translation unit.
 */
namespace std {

template <typename T, typename Tag>
struct hash<ebe::details::StrongType<T, Tag>> {
    std::size_t operator()(const ebe::details::StrongType<T, Tag>& value) const
        noexcept(noexcept(std::hash<T>{}(value.value()))) {
        return std::hash<T>{}(value.value());
    }
};

}  // namespace std
