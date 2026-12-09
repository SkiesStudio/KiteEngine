#include <KiteWater/WaterGeometry.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace KiteWater {
namespace {

struct GridCoordKey {
    std::int32_t GX = 0;
    std::int32_t GZ = 0;
    std::uint32_t Ring = 0u;
    bool operator==(const GridCoordKey& o) const noexcept {
        return GX == o.GX && GZ == o.GZ && Ring == o.Ring;
    }
};

struct GridCoordKeyHash {
    std::size_t operator()(const GridCoordKey& k) const noexcept {
        const std::uint64_t h0 = static_cast<std::uint32_t>(k.GX) * 73856093ull;
        const std::uint64_t h1 = static_cast<std::uint32_t>(k.GZ) * 19349663ull;
        const std::uint64_t h2 = static_cast<std::uint64_t>(k.Ring) * 83492791ull;
        return static_cast<std::size_t>(h0 ^ h1 ^ h2);
    }
};

float ComputeRingMorphWeight(int ix, int iz, int outerHalf) noexcept {
    if (outerHalf <= 2) return 0.0f;
    const float maxCoord = static_cast<float>(std::max(std::abs(ix), std::abs(iz))) / static_cast<float>(outerHalf);
    // Geomorph zone in outer 30% of each clipmap level so coarse vertex transitions blend smoothly.
    return std::clamp((maxCoord - 0.70f) / 0.30f, 0.0f, 1.0f);
}

} // namespace

bool BuildOceanClipmapMesh(const NativeOceanWater& ocean,
                           double cameraWorldX,
                           double cameraWorldZ,
                           WaterBuiltMesh& outMesh) {
    outMesh = {};
    if (!ocean.Valid() || !std::isfinite(cameraWorldX) || !std::isfinite(cameraWorldZ)) {
        return false;
    }

    const std::uint32_t ringCount = std::clamp(ocean.ClipmapRingCount, 2u, 8u);
    const float baseCell = std::clamp(ocean.ClipmapBaseCellMeters, 0.25f, 16.0f);
    const float radiusLimit = std::max(64.0f, ocean.ClipmapRadiusMeters);
    constexpr int kHalfCells = 16; // 32x32 cells per level (-16..+16 in ring cell units; inner cutout -8..+8 for ring > 0)
    constexpr int kInnerCutHalf = 8;

    // Snap origin in double precision to the coarsest ring step so all nested rings stay grid-locked as the camera moves.
    const double maxCellStep = static_cast<double>(baseCell) * static_cast<double>(1u << (ringCount - 1u));
    const double snapStep = std::min<double>(maxCellStep, 256.0);
    const double snapX = std::floor(cameraWorldX / snapStep + 0.5) * snapStep;
    const double snapZ = std::floor(cameraWorldZ / snapStep + 0.5) * snapStep;
    outMesh.SnappedOriginD[0] = snapX;
    outMesh.SnappedOriginD[1] = ocean.SeaLevelY;
    outMesh.SnappedOriginD[2] = snapZ;

    const float uvScale = 1.0f / std::max(1.0f, radiusLimit);

    std::unordered_map<GridCoordKey, std::uint32_t, GridCoordKeyHash> vertexCache;
    vertexCache.reserve(16384u);
    outMesh.Vertices.reserve(16384u);
    outMesh.Indices.reserve(49152u);

    auto getOrEmitVertex = [&](std::uint32_t ring, int ix, int iz, float cellSize, float morphWeight, float skirtDrop) -> std::uint32_t {
        const GridCoordKey key{ix, iz, ring};
        if (const auto it = vertexCache.find(key); it != vertexCache.end()) {
            return it->second;
        }
        // Double-precision offset before subtracting SnappedOrigin -> FP32 stays tight in [-ClipmapRadiusMeters, +ClipmapRadiusMeters].
        const double worldPtX = snapX + static_cast<double>(ix) * static_cast<double>(cellSize);
        const double worldPtZ = snapZ + static_cast<double>(iz) * static_cast<double>(cellSize);
        const float lx = static_cast<float>(worldPtX - snapX);
        const float lz = static_cast<float>(worldPtZ - snapZ);

        Kite::SDK::ProceduralVertexPOD pv{};
        pv.Position[0] = lx;
        pv.Position[1] = -skirtDrop;
        pv.Position[2] = lz;
        pv.Normal[0] = 0.0f;
        pv.Normal[1] = 1.0f;
        pv.Normal[2] = 0.0f;
        pv.Tangent[0] = 1.0f;
        pv.Tangent[1] = 0.0f;
        pv.Tangent[2] = 0.0f;
        pv.Tangent[3] = 1.0f;
        pv.TexCoord[0] = std::hypot(lx, lz) * uvScale;
        pv.TexCoord[1] = morphWeight;
        pv.Color[0] = morphWeight;
        pv.Color[1] = static_cast<float>(ring) / static_cast<float>(ringCount);
        pv.Color[2] = std::clamp(1.0f - pv.TexCoord[0], 0.0f, 1.0f);
        pv.Color[3] = 1.0f;

        const std::uint32_t idx = static_cast<std::uint32_t>(outMesh.Vertices.size());
        outMesh.Vertices.push_back(pv);
        vertexCache.emplace(key, idx);
        return idx;
    };

    auto pushCCWQuad = [&](std::uint32_t i00, std::uint32_t i10, std::uint32_t i01, std::uint32_t i11) {
        outMesh.Indices.push_back(i00);
        outMesh.Indices.push_back(i01);
        outMesh.Indices.push_back(i10);
        outMesh.Indices.push_back(i10);
        outMesh.Indices.push_back(i01);
        outMesh.Indices.push_back(i11);
    };

    float maxBuiltRadius = 0.0f;
    std::uint32_t lastBuiltRing = 0u;
    float lastBuiltCell = baseCell;

    for (std::uint32_t r = 0u; r < ringCount; ++r) {
        const float cellSize = baseCell * static_cast<float>(1u << r);
        const float halfExtent = cellSize * static_cast<float>(kHalfCells);
        if (r > 0u && halfExtent * 0.5f > radiusLimit) {
            break;
        }

        lastBuiltRing = r;
        lastBuiltCell = cellSize;
        maxBuiltRadius = halfExtent;

        for (int cz = -kHalfCells; cz < kHalfCells; ++cz) {
            for (int cx = -kHalfCells; cx < kHalfCells; ++cx) {
                if (r > 0u &&
                    cx >= -kInnerCutHalf && cx < kInnerCutHalf &&
                    cz >= -kInnerCutHalf && cz < kInnerCutHalf) {
                    continue;
                }
                // Snap odd-boundary T-junction vertices along ring > 0 inner perimeter?
                // Keep exact ring topology here and drive 2:1 continuity via geomorph factor Color.r + TexCoord.y.
                const std::uint32_t v00 = getOrEmitVertex(r, cx, cz, cellSize, ComputeRingMorphWeight(cx, cz, kHalfCells), 0.0f);
                const std::uint32_t v10 = getOrEmitVertex(r, cx + 1, cz, cellSize, ComputeRingMorphWeight(cx + 1, cz, kHalfCells), 0.0f);
                const std::uint32_t v01 = getOrEmitVertex(r, cx, cz + 1, cellSize, ComputeRingMorphWeight(cx, cz + 1, kHalfCells), 0.0f);
                const std::uint32_t v11 = getOrEmitVertex(r, cx + 1, cz + 1, cellSize, ComputeRingMorphWeight(cx + 1, cz + 1, kHalfCells), 0.0f);
                pushCCWQuad(v00, v10, v01, v11);
            }
        }
    }

    // Outer horizon skirt ring from lastBuiltRadius to ocean.ClipmapRadiusMeters so distant ocean reaches the horizon without gaps.
    const float horizonRadius = std::max(maxBuiltRadius + lastBuiltCell * 4.0f, radiusLimit);
    if (ocean.InfiniteHorizon || horizonRadius > maxBuiltRadius + 1.0f) {
        const std::uint32_t skirtRingInner = lastBuiltRing + 1u;
        const std::uint32_t skirtRingOuter = lastBuiltRing + 2u;
        constexpr int kSkirtSegments = 64;
        const std::uint32_t innerStart = static_cast<std::uint32_t>(outMesh.Vertices.size());
        for (int s = 0; s < kSkirtSegments; ++s) {
            const float ang = (static_cast<float>(s) / static_cast<float>(kSkirtSegments)) * 6.28318530718f;
            const float ca = std::cos(ang);
            const float sa = std::sin(ang);
            // Project onto square perimeter to hug last clipmap ring tightly, then flare outward to circular horizon radius.
            const float maxAxis = std::max(std::abs(ca), std::abs(sa));
            const float sqX = (ca / std::max(maxAxis, 1e-4f)) * maxBuiltRadius;
            const float sqZ = (sa / std::max(maxAxis, 1e-4f)) * maxBuiltRadius;

            Kite::SDK::ProceduralVertexPOD vin{};
            vin.Position[0] = sqX;
            vin.Position[1] = 0.0f;
            vin.Position[2] = sqZ;
            vin.Normal[1] = 1.0f;
            vin.Tangent[0] = 1.0f; vin.Tangent[3] = 1.0f;
            vin.TexCoord[0] = std::hypot(sqX, sqZ) * uvScale;
            vin.TexCoord[1] = 1.0f;
            vin.Color[0] = 1.0f;
            vin.Color[1] = static_cast<float>(skirtRingInner) / static_cast<float>(ringCount + 2u);
            vin.Color[2] = std::clamp(1.0f - vin.TexCoord[0], 0.0f, 1.0f);
            vin.Color[3] = 1.0f;
            outMesh.Vertices.push_back(vin);

            Kite::SDK::ProceduralVertexPOD vout{};
            vout.Position[0] = ca * horizonRadius;
            vout.Position[1] = -0.35f; // subtle downward skirt prevents sub-pixel horizon cracking
            vout.Position[2] = sa * horizonRadius;
            vout.Normal[1] = 1.0f;
            vout.Tangent[0] = 1.0f; vout.Tangent[3] = 1.0f;
            vout.TexCoord[0] = 1.0f;
            vout.TexCoord[1] = 1.0f;
            vout.Color[0] = 1.0f;
            vout.Color[1] = static_cast<float>(skirtRingOuter) / static_cast<float>(ringCount + 2u);
            vout.Color[2] = 0.0f;
            vout.Color[3] = 0.0f;
            outMesh.Vertices.push_back(vout);
        }

        for (int s = 0; s < kSkirtSegments; ++s) {
            const int next = (s + 1) % kSkirtSegments;
            const std::uint32_t in0 = innerStart + static_cast<std::uint32_t>(s) * 2u;
            const std::uint32_t out0 = in0 + 1u;
            const std::uint32_t in1 = innerStart + static_cast<std::uint32_t>(next) * 2u;
            const std::uint32_t out1 = in1 + 1u;
            pushCCWQuad(in0, in1, out0, out1);
        }
    }

    float minX = std::numeric_limits<float>::max();
    float minY = std::numeric_limits<float>::max();
    float minZ = std::numeric_limits<float>::max();
    float maxX = std::numeric_limits<float>::lowest();
    float maxY = std::numeric_limits<float>::lowest();
    float maxZ = std::numeric_limits<float>::lowest();
    for (const auto& v : outMesh.Vertices) {
        minX = std::min(minX, v.Position[0]);
        minY = std::min(minY, v.Position[1]);
        minZ = std::min(minZ, v.Position[2]);
        maxX = std::max(maxX, v.Position[0]);
        maxY = std::max(maxY, v.Position[1]);
        maxZ = std::max(maxZ, v.Position[2]);
    }
    const float wavePad = ocean.SwellAmplitude * 1.5f + 2.0f;
    outMesh.LocalBoundsMin[0] = minX;
    outMesh.LocalBoundsMin[1] = minY - wavePad;
    outMesh.LocalBoundsMin[2] = minZ;
    outMesh.LocalBoundsMax[0] = maxX;
    outMesh.LocalBoundsMax[1] = maxY + wavePad;
    outMesh.LocalBoundsMax[2] = maxZ;
    return !outMesh.Vertices.empty() && !outMesh.Indices.empty();
}

} // namespace KiteWater
