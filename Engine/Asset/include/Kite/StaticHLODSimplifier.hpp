#pragma once
#include <Kite/StaticHLODContainer.hpp>

namespace Kite {
    KITE_API size_t SimplifyStaticHLOD(std::span<const StaticHLODVertex> vertices,
        std::span<const uint32_t> indices, size_t target, float limit, std::vector<uint32_t>& reduced, float& metric);
}
