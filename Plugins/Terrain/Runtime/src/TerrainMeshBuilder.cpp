#include <KiteTerrain/TerrainMeshBuilder.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace KiteTerrain {

namespace {

std::array<float, 3> ComputeGlobalVertexNormal(const NativeTerrain& terrain,
                                               std::uint32_t gx,
                                               std::uint32_t gz) noexcept {
    const std::uint32_t w = terrain.Width;
    const std::uint32_t d = terrain.Depth;
    const std::uint32_t x0 = (gx > 0u) ? (gx - 1u) : gx;
    const std::uint32_t x1 = (gx + 1u < w) ? (gx + 1u) : gx;
    const std::uint32_t z0 = (gz > 0u) ? (gz - 1u) : gz;
    const std::uint32_t z1 = (gz + 1u < d) ? (gz + 1u) : gz;

    const float dx = static_cast<float>(x1 - x0) * terrain.Spacing;
    const float dz = static_cast<float>(z1 - z0) * terrain.Spacing;

    const float hL = terrain.Heights[static_cast<std::size_t>(gz) * w + x0];
    const float hR = terrain.Heights[static_cast<std::size_t>(gz) * w + x1];
    const float hD = terrain.Heights[static_cast<std::size_t>(z0) * w + gx];
    const float hU = terrain.Heights[static_cast<std::size_t>(z1) * w + gx];

    const float slopeX = (dx > 1e-6f) ? ((hR - hL) / dx) : 0.0f;
    const float slopeZ = (dz > 1e-6f) ? ((hU - hD) / dz) : 0.0f;

    float nx = -slopeX;
    float ny = 1.0f;
    float nz = -slopeZ;
    const float lenSq = nx * nx + ny * ny + nz * nz;
    if (lenSq > 1e-12f) {
        const float invLen = 1.0f / std::sqrt(lenSq);
        nx *= invLen;
        ny *= invLen;
        nz *= invLen;
    } else {
        nx = 0.0f;
        ny = 1.0f;
        nz = 0.0f;
    }
    return {nx, ny, nz};
}

Kite::SDK::ProceduralVertexPOD MakeSurfaceVertex(const NativeTerrain& terrain,
                                                 std::uint32_t gx,
                                                 std::uint32_t gz,
                                                 std::uint32_t startX,
                                                 std::uint32_t startZ,
                                                 float invSpanX,
                                                 float invSpanZ,
                                                 float yOffset) noexcept {
    const std::uint32_t w = terrain.Width;
    const float h = terrain.Elevation + terrain.Heights[static_cast<std::size_t>(gz) * w + gx];
    const auto normal = ComputeGlobalVertexNormal(terrain, gx, gz);

    const std::uint32_t x0 = (gx > 0u) ? (gx - 1u) : gx;
    const std::uint32_t x1 = (gx + 1u < w) ? (gx + 1u) : gx;
    const float dx = static_cast<float>(x1 - x0) * terrain.Spacing;
    const float slopeX = (dx > 1e-6f)
        ? ((terrain.Heights[static_cast<std::size_t>(gz) * w + x1] -
            terrain.Heights[static_cast<std::size_t>(gz) * w + x0]) / dx)
        : 0.0f;
    float tx = 1.0f;
    float ty = slopeX;
    const float tLenSq = tx * tx + ty * ty;
    if (tLenSq > 1e-12f) {
        const float invT = 1.0f / std::sqrt(tLenSq);
        tx *= invT;
        ty *= invT;
    }

    Kite::SDK::ProceduralVertexPOD v{};
    v.Position[0] = static_cast<float>(gx) * terrain.Spacing;
    v.Position[1] = h + yOffset;
    v.Position[2] = static_cast<float>(gz) * terrain.Spacing;
    v.Normal[0] = normal[0];
    v.Normal[1] = normal[1];
    v.Normal[2] = normal[2];
    v.Tangent[0] = tx;
    v.Tangent[1] = ty;
    v.Tangent[2] = 0.0f;
    v.Tangent[3] = 1.0f;
    v.TexCoord[0] = static_cast<float>(gx - startX) * invSpanX;
    v.TexCoord[1] = static_cast<float>(gz - startZ) * invSpanZ;
    v.Color[0] = 1.0f;
    v.Color[1] = 1.0f;
    v.Color[2] = 1.0f;
    v.Color[3] = 1.0f;
    return v;
}

bool HasHoleInRange(const NativeTerrain& terrain,
                    std::uint32_t x0,
                    std::uint32_t x1,
                    std::uint32_t z0,
                    std::uint32_t z1) noexcept {
    if (terrain.HoleQuads.empty() || terrain.Width <= 1u || terrain.Depth <= 1u) {
        return false;
    }
    const std::uint32_t quadStride = terrain.Width - 1u;
    const std::uint32_t totalSub = (x1 > x0 && z1 > z0) ? ((x1 - x0) * (z1 - z0)) : 0u;
    std::uint32_t holeCount = 0u;
    for (std::uint32_t qz = z0; qz < z1; ++qz) {
        const std::size_t row = static_cast<std::size_t>(qz) * quadStride;
        for (std::uint32_t qx = x0; qx < x1; ++qx) {
            if (terrain.HoleQuads[row + qx] != 0u) {
                ++holeCount;
            }
        }
    }
    if (totalSub <= 1u) return holeCount > 0u;
    // Majority rule at coarse LODs stops single-quad holes from expanding 64x at LOD3.
    return (holeCount * 2u) >= totalSub;
}

std::vector<std::uint32_t> BuildSampleCoords(std::uint32_t startCoord,
                                             std::uint32_t endCoord,
                                             std::uint32_t stride) {
    std::vector<std::uint32_t> coords;
    if (endCoord <= startCoord) {
        return coords;
    }
    for (std::uint32_t c = startCoord; c < endCoord; c += stride) {
        coords.push_back(c);
    }
    if (coords.empty() || coords.back() != endCoord) {
        coords.push_back(endCoord);
    }
    return coords;
}

struct ChunkInteriorSeamMask {
    bool South = false;
    bool North = false;
    bool West = false;
    bool East = false;
    bool Any() const noexcept { return South || North || West || East; }
};

float ComputeSkirtDrop(float spacing, float minY, float maxY, float maxEdgeDelta, const ChunkInteriorSeamMask& seams) noexcept {
    if (!seams.Any()) return 0.0f;
    const float raw = std::max({spacing * 2.0f, maxEdgeDelta * 2.0f, 2.0f});
    const float cap = std::max(32.0f, (maxY - minY) + 4.0f);
    return std::clamp(raw, 2.0f, cap);
}

BuiltTerrainLOD BuildSingleLOD(const NativeTerrain& terrain,
                               std::uint32_t startX,
                               std::uint32_t endX,
                               std::uint32_t startZ,
                               std::uint32_t endZ,
                               std::uint32_t stride,
                               float maxDistance,
                               float skirtDrop,
                               const ChunkInteriorSeamMask& seams) {
    BuiltTerrainLOD lod{};
    lod.MaxDistance = maxDistance;

    const std::vector<std::uint32_t> xs = BuildSampleCoords(startX, endX, stride);
    const std::vector<std::uint32_t> zs = BuildSampleCoords(startZ, endZ, stride);
    const std::uint32_t nx = static_cast<std::uint32_t>(xs.size());
    const std::uint32_t nz = static_cast<std::uint32_t>(zs.size());
    if (nx < 2u || nz < 2u) {
        return lod;
    }

    const float invSpanX = (endX > startX) ? (1.0f / static_cast<float>(endX - startX)) : 1.0f;
    const float invSpanZ = (endZ > startZ) ? (1.0f / static_cast<float>(endZ - startZ)) : 1.0f;

    lod.Vertices.reserve(static_cast<std::size_t>(nx) * nz + static_cast<std::size_t>(nx + nz) * 4u);
    for (std::uint32_t iz = 0u; iz < nz; ++iz) {
        for (std::uint32_t ix = 0u; ix < nx; ++ix) {
            lod.Vertices.push_back(MakeSurfaceVertex(
                terrain, xs[ix], zs[iz], startX, startZ, invSpanX, invSpanZ, 0.0f));
        }
    }

    const std::uint32_t qxCount = nx - 1u;
    const std::uint32_t qzCount = nz - 1u;
    std::vector<std::uint8_t> quadEmitted(static_cast<std::size_t>(qxCount) * qzCount, 0u);
    lod.Indices.reserve(static_cast<std::size_t>(qxCount) * qzCount * 6u +
                        static_cast<std::size_t>(qxCount + qzCount) * 12u);

    for (std::uint32_t qz = 0u; qz < qzCount; ++qz) {
        for (std::uint32_t qx = 0u; qx < qxCount; ++qx) {
            if (HasHoleInRange(terrain, xs[qx], xs[qx + 1u], zs[qz], zs[qz + 1u])) {
                continue;
            }
            quadEmitted[static_cast<std::size_t>(qz) * qxCount + qx] = 1u;
            const std::uint32_t i00 = qz * nx + qx;
            const std::uint32_t i10 = qz * nx + (qx + 1u);
            const std::uint32_t i01 = (qz + 1u) * nx + qx;
            const std::uint32_t i11 = (qz + 1u) * nx + (qx + 1u);
            lod.Indices.push_back(i00);
            lod.Indices.push_back(i01);
            lod.Indices.push_back(i10);
            lod.Indices.push_back(i10);
            lod.Indices.push_back(i01);
            lod.Indices.push_back(i11);
        }
    }

    if (lod.Indices.empty()) {
        lod.Vertices.clear();
        return lod;
    }

    auto appendSkirtSegment = [&](std::uint32_t topIdx0,
                                  std::uint32_t topIdx1,
                                  std::uint32_t gx0,
                                  std::uint32_t gz0,
                                  std::uint32_t gx1,
                                  std::uint32_t gz1,
                                  bool reverseWinding) {
        auto dropForGlobal = [&](std::uint32_t gx, std::uint32_t gz) noexcept -> float {
            const bool onOuterPerimeter = (gx == 0u) || (gx + 1u >= terrain.Width) ||
                                          (gz == 0u) || (gz + 1u >= terrain.Depth);
            return onOuterPerimeter ? 0.0f : -skirtDrop;
        };
        const std::uint32_t s0 = static_cast<std::uint32_t>(lod.Vertices.size());
        lod.Vertices.push_back(MakeSurfaceVertex(
            terrain, gx0, gz0, startX, startZ, invSpanX, invSpanZ, dropForGlobal(gx0, gz0)));
        const std::uint32_t s1 = static_cast<std::uint32_t>(lod.Vertices.size());
        lod.Vertices.push_back(MakeSurfaceVertex(
            terrain, gx1, gz1, startX, startZ, invSpanX, invSpanZ, dropForGlobal(gx1, gz1)));
        if (!reverseWinding) {
            lod.Indices.push_back(topIdx0);
            lod.Indices.push_back(topIdx1);
            lod.Indices.push_back(s0);
            lod.Indices.push_back(topIdx1);
            lod.Indices.push_back(s1);
            lod.Indices.push_back(s0);
        } else {
            lod.Indices.push_back(topIdx0);
            lod.Indices.push_back(s0);
            lod.Indices.push_back(topIdx1);
            lod.Indices.push_back(topIdx1);
            lod.Indices.push_back(s0);
            lod.Indices.push_back(s1);
        }
    };

    if (skirtDrop > 0.0f && seams.Any()) {
        for (std::uint32_t qx = 0u; qx < qxCount; ++qx) {
            if (seams.South && quadEmitted[qx] != 0u) {
                appendSkirtSegment(qx, qx + 1u, xs[qx], zs[0], xs[qx + 1u], zs[0], false);
            }
            if (seams.North && quadEmitted[static_cast<std::size_t>(qzCount - 1u) * qxCount + qx] != 0u) {
                const std::uint32_t base = (nz - 1u) * nx;
                appendSkirtSegment(base + qx, base + qx + 1u, xs[qx], zs[nz - 1u], xs[qx + 1u], zs[nz - 1u], true);
            }
        }
        for (std::uint32_t qz = 0u; qz < qzCount; ++qz) {
            if (seams.West && quadEmitted[static_cast<std::size_t>(qz) * qxCount] != 0u) {
                appendSkirtSegment(qz * nx, (qz + 1u) * nx, xs[0], zs[qz], xs[0], zs[qz + 1u], true);
            }
            if (seams.East && quadEmitted[static_cast<std::size_t>(qz) * qxCount + (qxCount - 1u)] != 0u) {
                const std::uint32_t rx = nx - 1u;
                appendSkirtSegment(qz * nx + rx, (qz + 1u) * nx + rx, xs[rx], zs[qz], xs[rx], zs[qz + 1u], false);
            }
        }
    }

    return lod;
}

} // namespace

BuiltTerrainChunk TerrainMeshBuilder::BuildChunk(const NativeTerrain& terrain,
                                                 std::uint32_t chunkX,
                                                 std::uint32_t chunkZ) {
    BuiltTerrainChunk result{};
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    if (!terrain.Valid() || chunkX >= cxCount || chunkZ >= czCount || terrain.Heights.empty()) {
        return result;
    }

    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t startX = chunkX * step;
    const std::uint32_t startZ = chunkZ * step;
    const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
    const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
    if (endX <= startX || endZ <= startZ) {
        return result;
    }

    result.ChunkX = chunkX;
    result.ChunkZ = chunkZ;
    result.ChunkIndex = chunkZ * cxCount + chunkX;

    float minY = terrain.Elevation + terrain.Heights[static_cast<std::size_t>(startZ) * terrain.Width + startX];
    float maxY = minY;
    float maxEdgeDelta = 0.0f;
    for (std::uint32_t gz = startZ; gz <= endZ; ++gz) {
        const std::size_t row = static_cast<std::size_t>(gz) * terrain.Width;
        for (std::uint32_t gx = startX; gx <= endX; ++gx) {
            const float h = terrain.Elevation + terrain.Heights[row + gx];
            minY = std::min(minY, h);
            maxY = std::max(maxY, h);
            if ((gz == startZ || gz == endZ) && gx < endX) {
                const float hn = terrain.Elevation + terrain.Heights[row + gx + 1u];
                maxEdgeDelta = std::max(maxEdgeDelta, std::abs(hn - h));
            }
            if ((gx == startX || gx == endX) && gz < endZ) {
                const float hn = terrain.Elevation + terrain.Heights[row + terrain.Width + gx];
                maxEdgeDelta = std::max(maxEdgeDelta, std::abs(hn - h));
            }
        }
    }

    const ChunkInteriorSeamMask seams{
        startZ > 0u,
        (endZ + 1u) < terrain.Depth,
        startX > 0u,
        (endX + 1u) < terrain.Width,
    };
    const float skirtDrop = ComputeSkirtDrop(terrain.Spacing, minY, maxY, maxEdgeDelta, seams);

    result.LocalBoundsMin = {
        static_cast<float>(startX) * terrain.Spacing,
        minY - skirtDrop,
        static_cast<float>(startZ) * terrain.Spacing,
    };
    result.LocalBoundsMax = {
        static_cast<float>(endX) * terrain.Spacing,
        maxY,
        static_cast<float>(endZ) * terrain.Spacing,
    };

    static constexpr std::array<std::uint32_t, kLodCount> kStrides{1u, 2u, 4u, 8u};
    const std::array<float, kLodCount> kDistances{
        64.0f * terrain.Spacing,
        160.0f * terrain.Spacing,
        384.0f * terrain.Spacing,
        100000.0f,
    };

    for (std::uint32_t lod = 0u; lod < kLodCount; ++lod) {
        result.LODs[lod] = BuildSingleLOD(
            terrain, startX, endX, startZ, endZ, kStrides[lod], kDistances[lod], skirtDrop, seams);
    }
    result.HasAnyGeometry = !result.LODs[0].Indices.empty();
    return result;
}

BuiltTerrainChunk TerrainMeshBuilder::BuildChunkFromPayload(std::uint32_t terrainWidth,
                                                            std::uint32_t terrainDepth,
                                                            const StreamedChunkPayload& payload) {
    BuiltTerrainChunk result{};
    const std::uint32_t side = payload.ChunkSide;
    if (side < 2u || payload.LocalHeights.size() != static_cast<std::size_t>(side) * side ||
        terrainWidth < 2u || terrainDepth < 2u) {
        return result;
    }

    const std::uint32_t step = side - 1u;
    const std::uint32_t startX = payload.ChunkX * step;
    const std::uint32_t startZ = payload.ChunkZ * step;
    const std::uint32_t endX = std::min(startX + step, terrainWidth - 1u);
    const std::uint32_t endZ = std::min(startZ + step, terrainDepth - 1u);
    if (endX <= startX || endZ <= startZ) return result;

    result.ChunkX = payload.ChunkX;
    result.ChunkZ = payload.ChunkZ;
    result.ChunkIndex = payload.ChunkIndex;

    const std::uint32_t cxLen = endX - startX;
    const std::uint32_t czLen = endZ - startZ;

    float minY = payload.Elevation + payload.LocalHeights[0];
    float maxY = minY;
    float maxEdgeDelta = 0.0f;
    for (std::uint32_t lz = 0u; lz <= czLen; ++lz) {
        for (std::uint32_t lx = 0u; lx <= cxLen; ++lx) {
            const float h = payload.Elevation + payload.LocalHeights[static_cast<std::size_t>(lz) * side + lx];
            minY = std::min(minY, h);
            maxY = std::max(maxY, h);
            if ((lz == 0u || lz == czLen) && lx < cxLen) {
                const float hn = payload.Elevation + payload.LocalHeights[static_cast<std::size_t>(lz) * side + (lx + 1u)];
                maxEdgeDelta = std::max(maxEdgeDelta, std::abs(hn - h));
            }
            if ((lx == 0u || lx == cxLen) && lz < czLen) {
                const float hn = payload.Elevation + payload.LocalHeights[static_cast<std::size_t>(lz + 1u) * side + lx];
                maxEdgeDelta = std::max(maxEdgeDelta, std::abs(hn - h));
            }
        }
    }

    const ChunkInteriorSeamMask seams{
        startZ > 0u,
        (endZ + 1u) < terrainDepth,
        startX > 0u,
        (endX + 1u) < terrainWidth,
    };
    const float skirtDrop = ComputeSkirtDrop(payload.Spacing, minY, maxY, maxEdgeDelta, seams);

    result.LocalBoundsMin = {
        static_cast<float>(startX) * payload.Spacing,
        minY - skirtDrop,
        static_cast<float>(startZ) * payload.Spacing
    };
    result.LocalBoundsMax = {
        static_cast<float>(endX) * payload.Spacing,
        maxY,
        static_cast<float>(endZ) * payload.Spacing
    };

    const bool hasHaloWest = (payload.HaloWest.size() == side) && (startX > 0u);
    const bool hasHaloEast = (payload.HaloEast.size() == side) && (endX + 1u < terrainWidth);
    const bool hasHaloSouth = (payload.HaloSouth.size() == side) && (startZ > 0u);
    const bool hasHaloNorth = (payload.HaloNorth.size() == side) && (endZ + 1u < terrainDepth);

    auto sampleXSpan = [&](std::uint32_t lx, std::uint32_t lz, float& outHL, float& outHR, float& outDx) noexcept {
        if (lx > 0u) {
            outHL = payload.LocalHeights[static_cast<std::size_t>(lz) * side + (lx - 1u)];
            outDx = payload.Spacing;
        } else if (hasHaloWest) {
            outHL = payload.HaloWest[lz];
            outDx = payload.Spacing;
        } else {
            outHL = payload.LocalHeights[static_cast<std::size_t>(lz) * side];
            outDx = 0.0f;
        }
        if (lx + 1u <= cxLen) {
            outHR = payload.LocalHeights[static_cast<std::size_t>(lz) * side + (lx + 1u)];
            outDx += payload.Spacing;
        } else if (hasHaloEast) {
            outHR = payload.HaloEast[lz];
            outDx += payload.Spacing;
        } else {
            outHR = payload.LocalHeights[static_cast<std::size_t>(lz) * side + lx];
        }
    };

    auto sampleZSpan = [&](std::uint32_t lx, std::uint32_t lz, float& outHD, float& outHU, float& outDz) noexcept {
        if (lz > 0u) {
            outHD = payload.LocalHeights[static_cast<std::size_t>(lz - 1u) * side + lx];
            outDz = payload.Spacing;
        } else if (hasHaloSouth) {
            outHD = payload.HaloSouth[lx];
            outDz = payload.Spacing;
        } else {
            outHD = payload.LocalHeights[lx];
            outDz = 0.0f;
        }
        if (lz + 1u <= czLen) {
            outHU = payload.LocalHeights[static_cast<std::size_t>(lz + 1u) * side + lx];
            outDz += payload.Spacing;
        } else if (hasHaloNorth) {
            outHU = payload.HaloNorth[lx];
            outDz += payload.Spacing;
        } else {
            outHU = payload.LocalHeights[static_cast<std::size_t>(lz) * side + lx];
        }
    };

    const std::uint32_t qSide = side - 1u;
    auto makeLocalVert = [&](std::uint32_t lx, std::uint32_t lz, float invSpanX, float invSpanZ, float yOff) noexcept {
        float hL = 0.0f, hR = 0.0f, dx = 0.0f;
        float hD = 0.0f, hU = 0.0f, dz = 0.0f;
        sampleXSpan(lx, lz, hL, hR, dx);
        sampleZSpan(lx, lz, hD, hU, dz);
        const float sx = (dx > 1e-6f) ? ((hR - hL) / dx) : 0.0f;
        const float sz = (dz > 1e-6f) ? ((hU - hD) / dz) : 0.0f;
        float nx = -sx, ny = 1.0f, nz = -sz;
        const float lenSq = nx * nx + ny * ny + nz * nz;
        if (lenSq > 1e-12f) {
            const float inv = 1.0f / std::sqrt(lenSq);
            nx *= inv; ny *= inv; nz *= inv;
        } else {
            nx = 0.0f; ny = 1.0f; nz = 0.0f;
        }
        float tx = 1.0f, ty = sx;
        const float tl = std::sqrt(tx * tx + ty * ty);
        if (tl > 1e-6f) { tx /= tl; ty /= tl; }
        Kite::SDK::ProceduralVertexPOD v{};
        v.Position[0] = static_cast<float>(startX + lx) * payload.Spacing;
        v.Position[1] = payload.Elevation + payload.LocalHeights[static_cast<std::size_t>(lz) * side + lx] + yOff;
        v.Position[2] = static_cast<float>(startZ + lz) * payload.Spacing;
        v.Normal[0] = nx; v.Normal[1] = ny; v.Normal[2] = nz;
        v.Tangent[0] = tx; v.Tangent[1] = ty; v.Tangent[2] = 0.0f; v.Tangent[3] = 1.0f;
        v.TexCoord[0] = static_cast<float>(lx) * invSpanX;
        v.TexCoord[1] = static_cast<float>(lz) * invSpanZ;
        v.Color[0] = v.Color[1] = v.Color[2] = v.Color[3] = 1.0f;
        return v;
    };

    auto hasLocalHole = [&](std::uint32_t x0, std::uint32_t x1, std::uint32_t z0, std::uint32_t z1) noexcept {
        if (payload.LocalHoles.size() < static_cast<std::size_t>(qSide) * qSide) return false;
        const std::uint32_t totalSub = (x1 > x0 && z1 > z0) ? ((x1 - x0) * (z1 - z0)) : 0u;
        std::uint32_t holeCount = 0u;
        for (std::uint32_t qz = z0; qz < z1; ++qz) {
            for (std::uint32_t qx = x0; qx < x1; ++qx) {
                if (payload.LocalHoles[static_cast<std::size_t>(qz) * qSide + qx] != 0u) ++holeCount;
            }
        }
        if (totalSub <= 1u) return holeCount > 0u;
        return (holeCount * 2u) >= totalSub;
    };

    static constexpr std::array<std::uint32_t, kLodCount> kStrides{1u, 2u, 4u, 8u};
    const std::array<float, kLodCount> kDistances{
        64.0f * payload.Spacing, 160.0f * payload.Spacing, 384.0f * payload.Spacing, 100000.0f
    };

    for (std::uint32_t lodIdx = 0u; lodIdx < kLodCount; ++lodIdx) {
        BuiltTerrainLOD& lod = result.LODs[lodIdx];
        lod.MaxDistance = kDistances[lodIdx];
        const std::vector<std::uint32_t> xs = BuildSampleCoords(0u, cxLen, kStrides[lodIdx]);
        const std::vector<std::uint32_t> zs = BuildSampleCoords(0u, czLen, kStrides[lodIdx]);
        const std::uint32_t nx = static_cast<std::uint32_t>(xs.size());
        const std::uint32_t nz = static_cast<std::uint32_t>(zs.size());
        if (nx < 2u || nz < 2u) continue;

        const float invSpanX = (cxLen > 0u) ? (1.0f / static_cast<float>(cxLen)) : 1.0f;
        const float invSpanZ = (czLen > 0u) ? (1.0f / static_cast<float>(czLen)) : 1.0f;
        lod.Vertices.reserve(static_cast<std::size_t>(nx) * nz + static_cast<std::size_t>(nx + nz) * 4u);
        for (std::uint32_t iz = 0u; iz < nz; ++iz) {
            for (std::uint32_t ix = 0u; ix < nx; ++ix) {
                lod.Vertices.push_back(makeLocalVert(xs[ix], zs[iz], invSpanX, invSpanZ, 0.0f));
            }
        }

        const std::uint32_t qxCount = nx - 1u;
        const std::uint32_t qzCount = nz - 1u;
        std::vector<std::uint8_t> quadEmitted(static_cast<std::size_t>(qxCount) * qzCount, 0u);
        lod.Indices.reserve(static_cast<std::size_t>(qxCount) * qzCount * 6u + static_cast<std::size_t>(qxCount + qzCount) * 12u);

        for (std::uint32_t qz = 0u; qz < qzCount; ++qz) {
            for (std::uint32_t qx = 0u; qx < qxCount; ++qx) {
                if (hasLocalHole(xs[qx], xs[qx + 1u], zs[qz], zs[qz + 1u])) continue;
                quadEmitted[static_cast<std::size_t>(qz) * qxCount + qx] = 1u;
                const std::uint32_t i00 = qz * nx + qx;
                const std::uint32_t i10 = qz * nx + (qx + 1u);
                const std::uint32_t i01 = (qz + 1u) * nx + qx;
                const std::uint32_t i11 = (qz + 1u) * nx + (qx + 1u);
                lod.Indices.push_back(i00); lod.Indices.push_back(i01); lod.Indices.push_back(i10);
                lod.Indices.push_back(i10); lod.Indices.push_back(i01); lod.Indices.push_back(i11);
            }
        }
        if (lod.Indices.empty()) {
            lod.Vertices.clear();
            continue;
        }
        auto appendSkirt = [&](std::uint32_t top0, std::uint32_t top1,
                               std::uint32_t lx0, std::uint32_t lz0,
                               std::uint32_t lx1, std::uint32_t lz1, bool rev) {
            auto dropForLocal = [&](std::uint32_t lx, std::uint32_t lz) noexcept -> float {
                const std::uint32_t gx = startX + lx;
                const std::uint32_t gz = startZ + lz;
                const bool onOuterPerimeter = (gx == 0u) || (gx + 1u >= terrainWidth) ||
                                              (gz == 0u) || (gz + 1u >= terrainDepth);
                return onOuterPerimeter ? 0.0f : -skirtDrop;
            };
            const std::uint32_t s0 = static_cast<std::uint32_t>(lod.Vertices.size());
            lod.Vertices.push_back(makeLocalVert(lx0, lz0, invSpanX, invSpanZ, dropForLocal(lx0, lz0)));
            const std::uint32_t s1 = static_cast<std::uint32_t>(lod.Vertices.size());
            lod.Vertices.push_back(makeLocalVert(lx1, lz1, invSpanX, invSpanZ, dropForLocal(lx1, lz1)));
            if (!rev) {
                lod.Indices.push_back(top0); lod.Indices.push_back(top1); lod.Indices.push_back(s0);
                lod.Indices.push_back(top1); lod.Indices.push_back(s1);   lod.Indices.push_back(s0);
            } else {
                lod.Indices.push_back(top0); lod.Indices.push_back(s0);   lod.Indices.push_back(top1);
                lod.Indices.push_back(top1); lod.Indices.push_back(s0);   lod.Indices.push_back(s1);
            }
        };
        if (skirtDrop > 0.0f && seams.Any()) {
            for (std::uint32_t qx = 0u; qx < qxCount; ++qx) {
                if (seams.South && quadEmitted[qx] != 0u) appendSkirt(qx, qx + 1u, xs[qx], zs[0], xs[qx + 1u], zs[0], false);
                if (seams.North && quadEmitted[static_cast<std::size_t>(qzCount - 1u) * qxCount + qx] != 0u) {
                    const std::uint32_t base = (nz - 1u) * nx;
                    appendSkirt(base + qx, base + qx + 1u, xs[qx], zs[nz - 1u], xs[qx + 1u], zs[nz - 1u], true);
                }
            }
            for (std::uint32_t qz = 0u; qz < qzCount; ++qz) {
                if (seams.West && quadEmitted[static_cast<std::size_t>(qz) * qxCount] != 0u)
                    appendSkirt(qz * nx, (qz + 1u) * nx, xs[0], zs[qz], xs[0], zs[qz + 1u], true);
                if (seams.East && quadEmitted[static_cast<std::size_t>(qz) * qxCount + (qxCount - 1u)] != 0u) {
                    const std::uint32_t rx = nx - 1u;
                    appendSkirt(qz * nx + rx, (qz + 1u) * nx + rx, xs[rx], zs[qz], xs[rx], zs[qz + 1u], false);
                }
            }
        }
    }
    result.HasAnyGeometry = !result.LODs[0].Indices.empty();
    return result;
}

} // namespace KiteTerrain
