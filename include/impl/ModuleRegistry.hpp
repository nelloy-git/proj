#pragma once

#include "Id.h"
#include "IdHash.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace ebe::impl {

/// Interns module names into dense ModuleIds. Plain data structure with its own mutex.
class ModuleRegistry {
public:
    /// @return std::nullopt if the name is already registered or the id space is exhausted.
    [[nodiscard]] std::optional<ModuleId> intern(StringId moduleName) {
        std::lock_guard lg{mutex_};

        if (nameToId_.contains(moduleName) or nextId_ == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto moduleId = ModuleId{nextId_++};
        nameToId_.emplace(moduleName, moduleId);
        idToName_.emplace(moduleId, moduleName);
        return moduleId;
    }

    /// @return the name of the removed module, or std::nullopt if it is unknown.
    [[nodiscard]] std::optional<StringId> release(ModuleId moduleId) {
        std::lock_guard lg{mutex_};

        const auto it = idToName_.find(moduleId);
        if (it == idToName_.end()) {
            return std::nullopt;
        }

        const StringId moduleName = it->second;
        nameToId_.erase(moduleName);
        idToName_.erase(it);
        return moduleName;
    }

    [[nodiscard]] std::optional<ModuleId> find(StringId moduleName) const {
        std::lock_guard lg{mutex_};

        const auto it = nameToId_.find(moduleName);
        if (it == nameToId_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lg{mutex_};

        return nameToId_.size();
    }

private:
    mutable std::mutex mutex_;

    std::uint64_t                          nextId_{1u};
    std::unordered_map<StringId, ModuleId> nameToId_;
    std::unordered_map<ModuleId, StringId> idToName_;
};

}  // namespace ebe::impl
