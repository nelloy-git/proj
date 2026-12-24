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

/// Interns (module, schema name) pairs into dense SchemaIds and stores the binary schema behind each.
/// Mirrors EventRegistry: the pair is the key, a duplicate pair is rejected.
class SchemaRegistry {
public:
    struct Descriptor {
        ::SchemaId                                       schemaId;
        ::ModuleId                                       moduleId;
        ::StringId                                       name;
        std::shared_ptr<const std::vector<std::uint8_t>> binarySchema;
        std::uint64_t                                    fingerprint{0};
    };

    /// Not idempotent: an already interned pair is rejected; use find() for lookups.
    /// @return std::nullopt if the pair exists, the schema is invalid, or the id space is exhausted.
    [[nodiscard]] std::optional<::SchemaId> add(::ModuleId moduleId, ::StringId schemaName,
                                                std::span<const std::uint8_t> binarySchema) {
        std::lock_guard lg{mutex_};

        if (not schema_canonical::verify(binarySchema) or
            nextId_ == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        auto& byName = byModule_[moduleId];
        if (byName.contains(schemaName)) {
            return std::nullopt;
        }

        const auto hash  = schema_canonical::fingerprint(schema_canonical::canonicalize(binarySchema));
        const auto id    = ::SchemaId{nextId_++};
        auto       bytes = std::make_shared<const std::vector<std::uint8_t>>(binarySchema.begin(), binarySchema.end());

        byName.emplace(schemaName, id);
        byId_.emplace(id, Descriptor{id, moduleId, schemaName, std::move(bytes), hash});
        return id;
    }

    /// Ids are never reused, so a released handle stays invalid forever.
    /// @return the descriptor of the removed schema, or std::nullopt if it is unknown.
    [[nodiscard]] std::optional<Descriptor> release(::SchemaId schema) {
        std::lock_guard lg{mutex_};

        const auto it = byId_.find(schema);
        if (it == byId_.end()) {
            return std::nullopt;
        }

        auto descriptor = std::move(it->second);
        byId_.erase(it);
        dropFromIndex(descriptor);
        return descriptor;
    }

    [[nodiscard]] std::vector<::StringId> listSchemaNames(::ModuleId moduleId) const {
        std::lock_guard lg{mutex_};

        const auto moduleIt = byModule_.find(moduleId);
        if (moduleIt == byModule_.end()) {
            return {};
        }

        std::vector<::StringId> names;
        names.reserve(moduleIt->second.size());
        for (const auto& entry : moduleIt->second) {
            names.push_back(entry.first);
        }
        return names;
    }

    [[nodiscard]] std::optional<::SchemaId> find(::ModuleId moduleId, ::StringId schemaName) const {
        std::lock_guard lg{mutex_};

        const auto moduleIt = byModule_.find(moduleId);
        if (moduleIt == byModule_.end()) {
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

        const auto it = byId_.find(schema);
        if (it == byId_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    /// Compares two schemas by canonical content.
    /// @return std::nullopt if either schema is unknown, otherwise whether they describe the same schema.
    [[nodiscard]] std::optional<bool> equal(::SchemaId lhs, ::SchemaId rhs) const {
        std::lock_guard lg{mutex_};

        if (lhs == rhs) {
            return byId_.contains(lhs) ? std::optional<bool>{true} : std::nullopt;
        }

        const auto* left  = findById(lhs);
        const auto* right = findById(rhs);
        if (left == nullptr or right == nullptr or left->binarySchema == nullptr or right->binarySchema == nullptr) {
            return std::nullopt;
        }

        if (left->fingerprint != right->fingerprint) {
            return false;
        }

        return schema_canonical::canonicalize(*left->binarySchema) ==
               schema_canonical::canonicalize(*right->binarySchema);
    }

    /// @return the first schema whose canonical content hash equals `fingerprint`, or std::nullopt.
    [[nodiscard]] std::optional<::SchemaId> findByFingerprint(std::uint64_t fingerprint) const {
        std::lock_guard lg{mutex_};

        for (const auto& [id, descriptor] : byId_) {
            if (descriptor.fingerprint == fingerprint) {
                return id;
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] bool contains(::SchemaId schema) const {
        std::lock_guard lg{mutex_};

        return byId_.contains(schema);
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lg{mutex_};

        return byId_.size();
    }

private:
    using NameToId        = std::unordered_map<::StringId, ::SchemaId>;
    using ModuleIdToNames = std::unordered_map<::ModuleId, NameToId>;

    [[nodiscard]] const Descriptor* findById(::SchemaId schema) const {
        const auto it = byId_.find(schema);
        return it == byId_.end() ? nullptr : &it->second;
    }

    void dropFromIndex(const Descriptor& descriptor) {
        const auto moduleIt = byModule_.find(descriptor.moduleId);
        if (moduleIt == byModule_.end()) {
            return;
        }

        moduleIt->second.erase(descriptor.name);
        if (moduleIt->second.empty()) {
            byModule_.erase(moduleIt);
        }
    }

    mutable std::mutex mutex_;
    std::uint64_t      nextId_{1u};

    ModuleIdToNames                            byModule_;
    std::unordered_map<::SchemaId, Descriptor> byId_;
};

}  // namespace ebe::impl
