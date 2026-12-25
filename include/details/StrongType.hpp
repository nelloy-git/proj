#pragma once

#include <compare>
#include <utility>

/*
 * StrongType<T, Tag> - a distinct type that wraps a T.
 *
 * Wrapping a scalar in a unique Tag prevents accidental mixing of unrelated
 * values that share the same underlying representation (e.g. a string id and
 * an entity id). The wrapped value is only reachable through value(), so
 * conversions are always explicit and the payload is immutable.
 *
 * - Default construction value-initializes the payload (T{}).
 * - Comparison operators are generated from the payload.
 * - Optional integrations live in separate headers to keep this one light:
 *   StrongTypeIO.hpp (operator<<), StrongTypeHash.hpp (std::hash),
 *   StrongTypeFormat.hpp (std::formatter).
 */
namespace ebe::details {

template <typename T, typename Tag>
class StrongType {
public:
    using value_type = T;

    constexpr StrongType() = default;

    constexpr explicit StrongType(T value) : value_(std::move(value)) { }

    constexpr const T& value() const& noexcept {
        return value_;
    }

    friend constexpr bool operator==(const StrongType&, const StrongType&)  = default;
    friend constexpr auto operator<=>(const StrongType&, const StrongType&) = default;

private:
    T value_{};
};

}  // namespace ebe::details
