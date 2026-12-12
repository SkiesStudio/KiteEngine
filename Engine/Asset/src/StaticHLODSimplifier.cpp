#include <Kite/StaticHLODSimplifier.hpp>
#include <meshoptimizer.h>

namespace Kite {
    size_t SimplifyStaticHLOD(std::span<const StaticHLODVertex> vertices,
        std::span<const uint32_t> indices, size_t target, float limit, std::vector<uint32_t>& reduced, float& metric) {
        if (vertices.empty() || indices.empty() || indices.size() % 3 || !target || !(limit >= 0)) return 0;
        for (auto i : indices) if (i >= vertices.size()) return 0;
        constexpr float weights[]{1,1,1, 0.5f,0.5f,0.5f,1, 1,1};
        reduced.resize(indices.size());
        return meshopt_simplifyWithAttributes(reduced.data(), indices.data(), indices.size(),
            &vertices[0].Position.x, vertices.size(), sizeof(StaticHLODVertex),
            &vertices[0].Normal.x, sizeof(StaticHLODVertex), weights, std::size(weights), nullptr,
            3 * target, limit, meshopt_SimplifyLockBorder | meshopt_SimplifyErrorAbsolute, &metric);
    }
}
