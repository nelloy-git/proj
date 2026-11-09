#pragma once

#include <cstdint>
#include <vector>

// Forward declarations only: this header is included by the registry headers, which must stay free of the
// flatbuffers headers. The verification code lives in BinarySchemaVerify.hpp.
namespace reflection {
struct Schema;
struct Object;
}  // namespace reflection

namespace ebe::impl {

/// Owned binary schema (BFBS) together with the reflection roots parsed out of it.
///
/// `root` and `rootTable` point into `bytes`, so a BinarySchema must never be copied or moved after it has been
/// parsed. Registry stores it behind a shared_ptr and never mutates it again.
struct BinarySchema {
    std::vector<std::uint8_t> bytes;
    const reflection::Schema* root{nullptr};       ///< reflection::Schema parsed from `bytes`.
    const reflection::Object* rootTable{nullptr};  ///< Root table of `root`, never null for a valid schema.
};

}  // namespace ebe::impl

