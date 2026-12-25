#pragma once

#include "StringInterner.hpp"

#include <memory_resource>

namespace ebe::details {

class Ebe {
public:
    /*
     * resource must outlive the Ebe instance. It is forwarded to the interner
     * and backs every allocation made by the system's string storage.
     */
    explicit Ebe(std::pmr::memory_resource* resource = std::pmr::get_default_resource()) : stringInterner(resource) { }

    StringInterner stringInterner;

private:
};

}  // namespace ebe::details
