#pragma once

// Public spelling of the identifier types. The definitions live in the C-compatible impl/Id.h, which also
// declares the `ebe::` aliases, so `ebe::EventId` and `::EventId` are the same type. This header only adds the
// std::hash specialisations for them.
#include "impl/Id.h"
#include "impl/IdHash.hpp"
