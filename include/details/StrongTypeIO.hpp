#pragma once

#include "StrongType.hpp"

#include <ostream>

/*
 * Stream output for StrongType. Kept separate from StrongType.hpp so the core
 * wrapper does not pull <ostream> into every translation unit.
 */
namespace ebe::details {

template <typename T, typename Tag>
std::ostream& operator<<(std::ostream& os, const StrongType<T, Tag>& value) {
    return os << value.value();
}

}  // namespace ebe::details
