#include "StaticClusterDAGBuilderInternal.hpp"

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <vector>

namespace Kite {
namespace Detail::ClusterDAG {

namespace {

inline double TriangleArea(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) noexcept {
    return 0.5 * static_cast<double>(glm::length(glm::cross(b - a, c - a)));
}

struct DisjointSet {
    std::vector<uint32_t> Parent;
    explicit DisjointSet(size_t n) : Parent(n) {
        std::iota(Parent.begin(), Parent.end(), 0u);
    }
    uint32_t Find(uint32_t x) {
        while (Parent[x] != x) {
            Parent[x] = Parent[Parent[x]];
            x = Parent[x];
        }
        return x;
    }
    void Unite(uint32_t a, uint32_t b) {
        const uint32_t ra = Find(a);
        const uint32_t rb = Find(b);
        if (ra != rb) Parent[rb] = ra;
    }
};

struct CardComponent {
    uint32_t RootVert = 0u;
    std::vector<uint32_t> TriIndices;
    double Area = 0.0;
    glm::vec3 Centroid{ 0.0f };
    bool HasLockedVert = false;
};

std::vector<CardComponent> ExtractTriangleComponents(
    std::span<const glm::vec3> positions,
    std::span<const uint32_t> indices,
    std::span<const uint8_t> lockMask) {
    const size_t triCount = indices.size() / 3u;
    if (triCount == 0u || positions.empty()) return {};

    DisjointSet dsu(positions.size());
    for (size_t t = 0u; t < triCount; ++t) {
        const uint32_t i0 = indices[t * 3u + 0u];
        const uint32_t i1 = indices[t * 3u + 1u];
        const uint32_t i2 = indices[t * 3u + 2u];
        if (i0 < positions.size() && i1 < positions.size() && i2 < positions.size()) {
            dsu.Unite(i0, i1);
            dsu.Unite(i1, i2);
        }
    }

    std::vector<uint32_t> rootToComp(positions.size(), UINT32_MAX);
    std::vector<CardComponent> comps;
    for (size_t t = 0u; t < triCount; ++t) {
        const uint32_t i0 = indices[t * 3u + 0u];
        const uint32_t i1 = indices[t * 3u + 1u];
        const uint32_t i2 = indices[t * 3u + 2u];
        const uint32_t r = dsu.Find(i0);
        uint32_t& slot = rootToComp[r];
        if (slot == UINT32_MAX) {
            slot = static_cast<uint32_t>(comps.size());
            comps.push_back(CardComponent{ r, {}, 0.0, glm::vec3(0.0f), false });
        }
        CardComponent& c = comps[slot];
        c.TriIndices.push_back(static_cast<uint32_t>(t));
        const double area = TriangleArea(positions[i0], positions[i1], positions[i2]);
        c.Area += area;
        c.Centroid += (positions[i0] + positions[i1] + positions[i2]) * static_cast<float>(area / 3.0);
        if (!lockMask.empty() && (lockMask[i0] != 0u || lockMask[i1] != 0u || lockMask[i2] != 0u)) {
            c.HasLockedVert = true;
        }
    }
    for (auto& c : comps) {
        if (c.Area > 1e-12) {
            c.Centroid /= static_cast<float>(c.Area);
        } else if (!c.TriIndices.empty()) {
            const uint32_t i0 = indices[c.TriIndices[0] * 3u];
            c.Centroid = positions[i0];
        }
    }
    return comps;
}

} // namespace

bool SimplifyFoliageGroupPreserveArea(
    std::span<const glm::vec3> localPositions,
    std::span<const float> localAttrs,
    size_t attrCount,
    std::span<const float> attrWeights,
    std::span<const uint32_t> localChildIndices,
    std::span<const uint8_t> interGroupLockedMask,
    float targetRatio,
    float maxAbsError,
    float preserveAreaScale,
    std::vector<uint32_t>& outSimplifiedIndices,
    std::vector<glm::vec3>& outAdjustedPositions,
    float& outAbsError) {
    outSimplifiedIndices.clear();
    outAdjustedPositions.assign(localPositions.begin(), localPositions.end());
    outAbsError = 0.0f;

    const size_t triCount = localChildIndices.size() / 3u;
    if (triCount < 2u || localPositions.empty()) {
        return false;
    }

    double childTotalArea = 0.0;
    for (size_t t = 0u; t < triCount; ++t) {
        const uint32_t i0 = localChildIndices[t * 3u + 0u];
        const uint32_t i1 = localChildIndices[t * 3u + 1u];
        const uint32_t i2 = localChildIndices[t * 3u + 2u];
        childTotalArea += TriangleArea(localPositions[i0], localPositions[i1], localPositions[i2]);
    }

    const size_t targetTris = std::max<size_t>(
        1u, static_cast<size_t>(std::floor(static_cast<double>(triCount) * targetRatio)));
    const size_t targetIdxCount = std::min(localChildIndices.size() - 3u, targetTris * 3u);

    std::vector<CardComponent> comps = ExtractTriangleComponents(
        localPositions, localChildIndices, interGroupLockedMask);

    bool simplifiedOk = false;
    if (comps.size() >= 2u && (static_cast<double>(triCount) / static_cast<double>(comps.size())) <= 16.0) {
        std::vector<uint32_t> order(comps.size());
        std::iota(order.begin(), order.end(), 0u);
        // Keep locked components and larger area / representative leaf cards first.
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            if (comps[a].HasLockedVert != comps[b].HasLockedVert) {
                return comps[a].HasLockedVert > comps[b].HasLockedVert;
            }
            if (std::abs(comps[a].Area - comps[b].Area) > 1e-7) {
                return comps[a].Area > comps[b].Area;
            }
            return a < b;
        });

        size_t accumTris = 0u;
        for (size_t k = 0u; k < order.size(); ++k) {
            const CardComponent& c = comps[order[k]];
            const bool mustKeep = (k == 0u) || c.HasLockedVert;
            if (!mustKeep && accumTris >= targetTris) {
                continue;
            }
            if (!mustKeep && accumTris + c.TriIndices.size() > targetTris && accumTris > 0u) {
                continue;
            }
            for (uint32_t triIdx : c.TriIndices) {
                outSimplifiedIndices.push_back(localChildIndices[triIdx * 3u + 0u]);
                outSimplifiedIndices.push_back(localChildIndices[triIdx * 3u + 1u]);
                outSimplifiedIndices.push_back(localChildIndices[triIdx * 3u + 2u]);
            }
            accumTris += c.TriIndices.size();
        }
        if (!outSimplifiedIndices.empty() && outSimplifiedIndices.size() < localChildIndices.size()) {
            simplifiedOk = true;
        }
    }

    if (!simplifiedOk) {
        outSimplifiedIndices.resize(localChildIndices.size());
        float rawErr = 0.0f;
        size_t outCount = meshopt_simplifyWithAttributes(
            outSimplifiedIndices.data(),
            localChildIndices.data(),
            localChildIndices.size(),
            &localPositions[0].x,
            localPositions.size(),
            sizeof(glm::vec3),
            attrCount > 0u ? localAttrs.data() : nullptr,
            attrCount > 0u ? attrCount * sizeof(float) : 0u,
            attrCount > 0u ? attrWeights.data() : nullptr,
            attrCount,
            interGroupLockedMask.empty() ? nullptr : interGroupLockedMask.data(),
            targetIdxCount,
            maxAbsError * 4.0f,
            meshopt_SimplifyErrorAbsolute,
            &rawErr);
        if (outCount == 0u || (outCount % 3u) != 0u || outCount >= localChildIndices.size()) {
            outCount = meshopt_simplifySloppy(
                outSimplifiedIndices.data(),
                localChildIndices.data(),
                localChildIndices.size(),
                &localPositions[0].x,
                localPositions.size(),
                sizeof(glm::vec3),
                interGroupLockedMask.empty() ? nullptr : interGroupLockedMask.data(),
                targetIdxCount,
                maxAbsError * 8.0f,
                &rawErr);
        }
        if (outCount == 0u || (outCount % 3u) != 0u || outCount >= localChildIndices.size()) {
            outSimplifiedIndices.clear();
            return false;
        }
        outSimplifiedIndices.resize(outCount);
        outAbsError = std::isfinite(rawErr) ? rawErr : 0.0f;
    }

    double keptArea = 0.0;
    const size_t keptTris = outSimplifiedIndices.size() / 3u;
    for (size_t t = 0u; t < keptTris; ++t) {
        const uint32_t i0 = outSimplifiedIndices[t * 3u + 0u];
        const uint32_t i1 = outSimplifiedIndices[t * 3u + 1u];
        const uint32_t i2 = outSimplifiedIndices[t * 3u + 2u];
        keptArea += TriangleArea(localPositions[i0], localPositions[i1], localPositions[i2]);
    }

    const float clampedUserScale = std::clamp(preserveAreaScale, 0.5f, 2.0f);
    if (keptArea > 1e-8 && childTotalArea > keptArea * 1.001) {
        const float areaRatio = static_cast<float>(childTotalArea / keptArea);
        const float linearScale = std::clamp(std::sqrt(areaRatio) * clampedUserScale, 1.0f, 2.25f);
        if (linearScale > 1.001f) {
            const std::vector<CardComponent> keptComps = ExtractTriangleComponents(
                localPositions, outSimplifiedIndices, interGroupLockedMask);
            std::vector<uint8_t> vertMoved(localPositions.size(), 0u);
            float maxDisp = 0.0f;
            for (const auto& kc : keptComps) {
                for (uint32_t triIdx : kc.TriIndices) {
                    for (uint32_t k = 0u; k < 3u; ++k) {
                        const uint32_t v = outSimplifiedIndices[triIdx * 3u + k];
                        if (v >= localPositions.size() || vertMoved[v] != 0u) continue;
                        if (!interGroupLockedMask.empty() && interGroupLockedMask[v] != 0u) continue;
                        const glm::vec3 shifted = kc.Centroid + (localPositions[v] - kc.Centroid) * linearScale;
                        maxDisp = std::max(maxDisp, glm::length(shifted - localPositions[v]));
                        outAdjustedPositions[v] = shifted;
                        vertMoved[v] = 1u;
                    }
                }
            }
            outAbsError = std::max(outAbsError, maxDisp);
        }
    }

    return true;
}

} // namespace Detail::ClusterDAG

double StaticClusterDAGBuilder::ComputeLevelTotalSurfaceArea(const StaticClusterDAGData& data, uint32_t level) {
    double totalArea = 0.0;
    const bool hasQuant = (data.SchemaVersion == kStaticClusterDAGSchemaVersion) &&
                          (data.QuantizedClusterHeaders.size() == data.Nodes.size()) &&
                          (data.QuantizedClusterVertices.size() == data.ClusterVertices.size());
    if (!hasQuant) {
        return 0.0;
    }
    for (uint32_t ni = 0u; ni < static_cast<uint32_t>(data.Nodes.size()); ++ni) {
        const auto& n = data.Nodes[ni];
        if (n.Level != level) continue;
        const auto& ch = data.QuantizedClusterHeaders[ni];
        for (uint32_t t = 0u; t < n.TriangleCount; ++t) {
            const uint32_t tb = n.TriangleOffset + t * 3u;
            const glm::vec3 p0 = DequantizePosition(ch, data.QuantizedClusterVertices[n.VertexOffset + data.ClusterTriangles[tb + 0u]]);
            const glm::vec3 p1 = DequantizePosition(ch, data.QuantizedClusterVertices[n.VertexOffset + data.ClusterTriangles[tb + 1u]]);
            const glm::vec3 p2 = DequantizePosition(ch, data.QuantizedClusterVertices[n.VertexOffset + data.ClusterTriangles[tb + 2u]]);
            totalArea += 0.5 * static_cast<double>(glm::length(glm::cross(p1 - p0, p2 - p0)));
        }
    }
    return totalArea;
}

} // namespace Kite
