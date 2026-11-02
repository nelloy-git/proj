#pragma once

#include "TransparentStringHash.hpp"

#include "../Id.hpp"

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
    /// Idempotent for the same `fileIdentifier`: registering the same schema twice returns the same
    /// identifier. A different `fileIdentifier` for an already registered (name, version) is a
    /// conflict and is rejected.
    ///
    /// @return std::nullopt if `name` is empty, the (name, version) pair is already registered with a
    ///         different file identifier, or the identifier space is exhausted.
    [[nodiscard]] std::optional<SchemaId> registerSchema(std::string_view name,
                                                         std::uint32_t    version,
                                                         std::string_view fileIdentifier) {
        if (name.empty()) {
            return std::nullopt;
        }

        auto nameIt = name2version2id.find(name);
        if (nameIt != name2version2id.end()) {
            const auto versionIt = nameIt->second.find(version);
            if (versionIt != nameIt->second.end()) {
                const auto& existing = id2entry.at(versionIt->second.value).descriptor;
                if (existing.fileIdentifier != fileIdentifier) {
                    return std::nullopt;
                }
                return versionIt->second;
            }
        }

        if (nextId == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto id = SchemaId{nextId++};

        if (nameIt == name2version2id.end()) {
            nameIt = name2version2id.emplace(std::string{name}, SchemaVersionMap{}).first;
        }
        nameIt->second.emplace(version, id);

        id2entry.emplace(id.value,
                         SchemaEntry{
                             .descriptor =
                                 SchemaDescriptor{
                                     .name           = std::string{name},
                                     .version        = version,
                                     .fileIdentifier = std::string{fileIdentifier},
                                 },
                             .refCount = 0,
                         });
        return id;
    }

    /// Removes a schema.
    ///
    /// @return false if the schema is unknown or still referenced (see acquire()).
    [[nodiscard]] bool unregisterSchema(SchemaId schema) {
        const auto entryIt = id2entry.find(schema.value);
        if (entryIt == id2entry.end()) {
            return false;
        }
        if (entryIt->second.refCount != 0) {
            return false;
        }

        const auto& descriptor = entryIt->second.descriptor;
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
    [[nodiscard]] std::optional<SchemaId> findSchema(std::string_view name, std::uint32_t version) const {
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
    [[nodiscard]] std::optional<SchemaDescriptor> describeSchema(SchemaId schema) const {
        const auto it = id2entry.find(schema.value);
        if (it == id2entry.end()) {
            return std::nullopt;
        }
        return it->second.descriptor;
    }

    [[nodiscard]] bool contains(SchemaId schema) const {
        return id2entry.contains(schema.value);
    }

    /// Increments the reference count of `schema`.
    ///
    /// @return false if the schema is unknown.
    [[nodiscard]] bool acquire(SchemaId schema) {
        const auto it = id2entry.find(schema.value);
        if (it == id2entry.end()) {
            return false;
        }
        ++it->second.refCount;
        return true;
    }

    /// Decrements the reference count of `schema`.
    ///
    /// @return false if the schema is unknown or its reference count is already zero.
    [[nodiscard]] bool release(SchemaId schema) {
        const auto it = id2entry.find(schema.value);
        if (it == id2entry.end() or it->second.refCount == 0) {
            return false;
        }
        --it->second.refCount;
        return true;
    }

    [[nodiscard]] std::size_t refCount(SchemaId schema) const {
        const auto it = id2entry.find(schema.value);
        if (it == id2entry.end()) {
            return 0;
        }
        return it->second.refCount;
    }

    [[nodiscard]] std::size_t size() const {
        return id2entry.size();
    }

private:
    using SchemaVersionMap = std::unordered_map<std::uint32_t, SchemaId>;

    struct SchemaEntry {
        SchemaDescriptor descriptor;
        std::size_t      refCount{0};
    };

    std::uint64_t nextId{1u};

    std::unordered_map<std::string, SchemaVersionMap, detail::TransparentStringHash, std::equal_to<>>
        name2version2id;
    std::unordered_map<std::uint64_t, SchemaEntry> id2entry;
};

}  // namespace ebe::impl
