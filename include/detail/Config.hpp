#pragma once

#include <cstdint>

/// Assumed cache line size in bytes, used to pad hot atomics and per-subscriber state (false sharing).
///
/// Compile-time on purpose: it feeds `alignas()`/`static_assert()` and is part of the ABI. Override with
/// `-DEBE_CACHE_LINE_SIZE=<bytes>`; the value must be a power of two.
#ifndef EBE_CACHE_LINE_SIZE
#define EBE_CACHE_LINE_SIZE 64
#endif

namespace ebe::detail {

inline constexpr std::uint32_t kCacheLineSize = EBE_CACHE_LINE_SIZE;

}  // namespace ebe::detail
