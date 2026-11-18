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

class ModuleRegistry {
public:
    [[nodiscard]] std::optional<ModuleId> intern(StringId moduleName) {
        std::lock_guard lg{mutex_};

        if (name2id_.contains(moduleName)) {
            return std::nullopt;
        }

        if (nextId_ == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }

        const auto moduleId = ModuleId{nextId_++};
        name2id_.emplace(moduleName, moduleId);
        id2name_.emplace(moduleId, moduleName);
        return moduleId;
    }

    std::optional<StringId> release(ModuleId moduleId) {
        std::lock_guard lg{mutex_};

        const auto      it = id2name_.find(moduleId);
        if (it == id2name_.end()) {
            return std::nullopt;
        }

        StringId moduleName = it->second;
        name2id_.erase(moduleName);
        id2name_.erase(it);
        return moduleName;
    }

    [[nodiscard]] std::optional<ModuleId> find(StringId moduleName) const {
        std::lock_guard lg{mutex_};
        
        const auto      it = name2id_.find(moduleName);
        if (it == name2id_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lg{mutex_};
        return name2id_.size();
    }

private:
    mutable std::mutex mutex_;

    std::uint64_t                          nextId_{1u};
    std::unordered_map<StringId, ModuleId> name2id_;
    std::unordered_map<ModuleId, StringId> id2name_;
};

}  // namespace ebe::impl
