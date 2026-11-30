#pragma once

#include "../Id.hpp"
#include "SchemaCanonical.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ebe::impl {

/// Interns (module, schema name) pairs into dense `SchemaId`s and stores the binary schema behind each.
///
/// This mirrors EventRegistry: the pair is the key, the handle is the value, and a duplicate pair is
/// rejected. The binary schema is the payload; its canonical content hash is available for comparisons.
///
/// The registry serialises access with its own mutex, like EventRegistry.
class SchemaRegistry {
public:
    struct Descriptor {
        ::SchemaId                                       schemaId;
        ::ModuleId                                       moduleId;
        ::StringId                                       name;
        std::shared_ptr<const std::vector<std::uint8_t>> binarySchema;
        std::uint64_t                                    fingerprint{0};
    };

    /// Interns the pair and stores the binary schema.
    ///
    /// Not idempotent: an already interned (module, name) pair is rejected. Callers that only need the
    /// existing handle must use find().
    ///
    /// @return std::nullopt if the pair is already interned, `binarySchema` is empty or invalid, or the
    ///         identifier space is exhausted.
    [[nodiscard]] std::optional<::SchemaId> add(::ModuleId                    moduleId,
                                                ::StringId                    schemaName,
                                                std::span<const std::uint8_t> binarySchema) {
        std::lock_guard lg{mutex_};

        if (not schema_canonical::verify(binarySchema)) {
            return std::nullopt;
        }

        if (nextId == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        auto moduleIt = desc2id.find(moduleId);
        if (moduleIt == desc2id.end()) {
            moduleIt = desc2id.emplace(moduleId, Name2IdMap{}).first;
        }

        if (moduleIt->second.contains(schemaName)) {
            return std::nullopt;
        }

        const auto canonical = schema_canonical::canonicalize(binarySchema);
        const auto hash      = schema_canonical::fingerprint(canonical);
        const auto id        = ::SchemaId{nextId++};

        auto bytes = std::make_shared<const std::vector<std::uint8_t>>(binarySchema.begin(), binarySchema.end());

        moduleIt->second.emplace(schemaName, id);
        id2desc.emplace(id,
                        Descriptor{
                            .schemaId     = id,
                            .moduleId     = moduleId,
                            .name         = schemaName,
                            .binarySchema = std::move(bytes),
                            .fingerprint  = hash,
                        });
        return id;
    }

    /// Releases the schema and returns its descriptor.
    ///
    /// Ids are never reused: `nextId` keeps increasing, so a released handle stays invalid forever.
    ///
    /// @return std::nullopt if the schema is unknown.
    [[nodiscard]] std::optional<Descriptor> release(::SchemaId schema) {
        std::lock_guard lg{mutex_};

        const auto it = id2desc.find(schema);
        if (it == id2desc.end()) {
            return std::nullopt;
        }

        auto desc = std::move(it->second);
        id2desc.erase(it);

        const auto moduleIt = desc2id.find(desc.moduleId);
        if (moduleIt != desc2id.end()) {
            moduleIt->second.erase(desc.name);
            if (moduleIt->second.empty()) {
                desc2id.erase(moduleIt);
            }
        }

        return desc;
    }

    [[nodiscard]] std::vector<::StringId> listSchemaNames(::ModuleId moduleId) const {
        std::lock_guard lg{mutex_};

        const auto moduleIt = desc2id.find(moduleId);
        if (moduleIt == desc2id.end()) {
            return {};
        }

        std::vector<::StringId> list;
        list.reserve(moduleIt->second.size());
        for (const auto& [name, id] : moduleIt->second) {
            static_cast<void>(id);
            list.emplace_back(name);
        }
        return list;
    }

    [[nodiscard]] std::optional<::SchemaId> find(::ModuleId moduleId, ::StringId schemaName) const {
        std::lock_guard lg{mutex_};

        const auto moduleIt = desc2id.find(moduleId);
        if (moduleIt == desc2id.end()) {
            return std::nullopt;
        }

        const auto nameIt = moduleIt->second.find(schemaName);
        if (nameIt == moduleIt->second.end()) {
            return std::nullopt;
        }
        return nameIt->second;
    }

    [[nodiscard]] std::optional<Descriptor> describe(::SchemaId schema) const {
        std::lock_guard lg{mutex_};

        const auto it = id2desc.find(schema);
        if (it == id2desc.end()) {
            return std::nullopt;
        }
        return it->second;
    } 

    /// Compares two schemas by canonical content.
    ///
    /// @return std::nullopt if either schema is unknown, otherwise whether they describe the same schema.
    [[nodiscard]] std::optional<bool> equal(::SchemaId lhs, ::SchemaId rhs) const {
        std::lock_guard lg{mutex_};

        if (lhs == rhs) {
            return id2desc.contains(lhs) ? std::optional<bool>{true} : std::nullopt;
        }

        const auto lhsIt = id2desc.find(lhs);
        const auto rhsIt = id2desc.find(rhs);
        if (lhsIt == id2desc.end() or rhsIt == id2desc.end() or lhsIt->second.binarySchema == nullptr or
            rhsIt->second.binarySchema == nullptr) {
            return std::nullopt;
        }

        if (lhsIt->second.fingerprint != rhsIt->second.fingerprint) {
            return false;
        }

        return schema_canonical::canonicalize(*lhsIt->second.binarySchema) ==
               schema_canonical::canonicalize(*rhsIt->second.binarySchema);
    }

    /// @return the first schema whose canonical content hash equals `fingerprint`, or std::nullopt.
    [[nodiscard]] std::optional<::SchemaId> findByFingerprint(std::uint64_t fingerprint) const {
        std::lock_guard lg{mutex_};

        for (const auto& [id, descriptor] : id2desc) {
            if (descriptor.fingerprint == fingerprint) {
                return id;
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] bool contains(::SchemaId schema) const {
        std::lock_guard lg{mutex_};
        return id2desc.contains(schema);
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lg{mutex_};
        return id2desc.size();
    }

private:
    mutable std::mutex mutex_;
    std::uint64_t      nextId{1u};

    using Name2IdMap           = std::unordered_map<::StringId, ::SchemaId>;
    using ModuleId2SchemaIdMap = std::unordered_map<::ModuleId, Name2IdMap>;

    ModuleId2SchemaIdMap                       desc2id;
    std::unordered_map<::SchemaId, Descriptor> id2desc;
};

}  // namespace ebe::impl
