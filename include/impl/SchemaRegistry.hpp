#pragma once

#include "../Id.hpp"
#include "TransparentStringHash.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ebe::impl {

/// Registry of schemas identified by the pair (name, version).
///
/// This is a plain data structure: it performs no locking. Callers that share an instance between
/// threads must serialise access themselves (EventRegistry does so with its own mutex).
class SchemaRegistry {
public:
    struct SchemaDescriptor {
        std::string   name;
        std::uint32_t version{0};
        std::string   fileIdentifier;
    };

    /// Registers a schema identified by the pair (name, version).
    ///
    /// Not idempotent: an already registered (name, version) pair is rejected, even when
    /// `fileIdentifier` matches the registered one. Callers that only need the existing handle must
    /// use findSchema().
    ///
    /// @return std::nullopt if `name` is empty, the (name, version) pair is already registered, or
    ///         the identifier space is exhausted.
    [[nodiscard]] std::optional<SchemaId> add(std::string_view name,
                                              std::uint32_t    version,
                                              std::string_view fileIdentifier) {
        if (name.empty()) {
            return std::nullopt;
        }

        auto nameIt = name2version2id.find(name);
        if (nameIt != name2version2id.end() and nameIt->second.contains(version)) {
            return std::nullopt;
        }

        if (nextId == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto id = SchemaId{nextId++};

        if (nameIt == name2version2id.end()) {
            nameIt = name2version2id.emplace(std::string{name}, SchemaVersionMap{}).first;
        }
        nameIt->second.emplace(version, id);

        id2entry.emplace(id,
                         SchemaDescriptor{
                             .name           = std::string{name},
                             .version        = version,
                             .fileIdentifier = std::string{fileIdentifier},
                         });
        return id;
    }

    /// Removes a schema.
    ///
    /// The registry does not track which events reference a schema, so it cannot refuse to remove one
    /// that is still in use. Callers that need that invariant (Registry does) must check it themselves.
    ///
    /// @return false if the schema is unknown.
    [[nodiscard]] bool remove(SchemaId schema) {
        const auto entryIt = id2entry.find(schema);
        if (entryIt == id2entry.end()) {
            return false;
        }

        const auto& descriptor = entryIt->second;
        const auto  nameIt     = name2version2id.find(descriptor.name);
        if (nameIt != name2version2id.end()) {
            nameIt->second.erase(descriptor.version);
            if (nameIt->second.empty()) {
                name2version2id.erase(nameIt);
            }
        }

        id2entry.erase(entryIt);
        return true;
    }

    /// @return the handle of the schema registered under (name, version), or std::nullopt.
    [[nodiscard]] std::optional<SchemaId> find(std::string_view name, std::uint32_t version) const {
        const auto nameIt = name2version2id.find(name);
        if (nameIt == name2version2id.end()) {
            return std::nullopt;
        }

        const auto versionIt = nameIt->second.find(version);
        if (versionIt == nameIt->second.end()) {
            return std::nullopt;
        }
        return versionIt->second;
    }

    /// @return a copy of the schema descriptor, or std::nullopt if the schema is unknown.
    [[nodiscard]] std::optional<SchemaDescriptor> describe(SchemaId schema) const {
        const auto it = id2entry.find(schema);
        if (it == id2entry.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    [[nodiscard]] bool contains(SchemaId schema) const {
        return id2entry.contains(schema);
    }

    [[nodiscard]] std::size_t size() const {
        return id2entry.size();
    }

private:
    using SchemaVersionMap = std::unordered_map<std::uint32_t, SchemaId>;

    std::uint64_t nextId{1u};

    std::unordered_map<std::string, SchemaVersionMap, detail::TransparentStringHash, std::equal_to<>> name2version2id;
    std::unordered_map<SchemaId, SchemaDescriptor>                                                    id2entry;
};

}  // namespace ebe::impl
