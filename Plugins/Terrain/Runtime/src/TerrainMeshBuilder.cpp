#include <KiteTerrain/TerrainMeshBuilder.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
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

    // Right-handed tangent pointing along +X slope; orthogonal to normal.
    const std::uint32_t x0 = (gx > 0u) ? (gx - 1u) : gx;
    const std::uint32_t x1 = (gx + 1u < w) ? (gx + 1u) : gx;
    const float dx = static_cast<float>(x1 - x0) * terrain.Spacing;
    const float slopeX = (dx > 1e-6f)
        ? ((terrain.Heights[static_cast<std::size_t>(gz) * w + x1] -
            terrain.Heights[static_cast<std::size_t>(gz) * w + x0]) / dx)
        : 0.0f;
    float tx = 1.0f;
    float ty = slopeX;
    float tz = 0.0f;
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
    v.Tangent[2] = tz;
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
    for (std::uint32_t qz = z0; qz < z1; ++qz) {
        const std::size_t row = static_cast<std::size_t>(qz) * quadStride;
        for (std::uint32_t qx = x0; qx < x1; ++qx) {
            if (terrain.HoleQuads[row + qx] != 0u) {
                return true;
            }
        }
    }
    return false;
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
    bool South = false; // startZ > 0
    bool North = false; // endZ + 1 < terrainDepth
    bool West = false;  // startX > 0
    bool East = false;  // endX + 1 < terrainWidth
    bool Any() const noexcept { return South || North || West || East; }
};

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
            // CCW winding facing +Y up.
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
        // Emit downward skirts strictly along interior seams shared with neighboring chunks.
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

std::uint8_t FloatToByte(float v) noexcept {
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return static_cast<std::uint8_t>(std::lround(clamped * 255.0f));
}

bool TryCreateOrFallbackMaterialArray(const Kite::SDK::ProceduralGeometryService* procGeo,
                                      std::uint64_t owner,
                                      std::uint64_t sceneId,
                                      std::uint64_t& inOutTextureId,
                                      const std::vector<std::string>& paths,
                                      bool srgb,
                                      const std::vector<std::array<std::uint8_t, 4>>& fallbackPixels) {
    if (!procGeo || sceneId == 0u || paths.empty() || fallbackPixels.size() != paths.size()) {
        return false;
    }
    bool allPathsValid = procGeo->CreateTextureArrayFromAssets != nullptr;
    std::vector<const char*> cpaths;
    if (allPathsValid) {
        cpaths.reserve(paths.size());
        for (const auto& p : paths) {
            if (p.empty()) {
                allPathsValid = false;
                break;
            }
            cpaths.push_back(p.c_str());
        }
    }
    if (allPathsValid) {
        const auto st = procGeo->CreateTextureArrayFromAssets(
            procGeo->User,
            owner,
            sceneId,
            inOutTextureId,
            cpaths.data(),
            static_cast<std::uint32_t>(cpaths.size()),
            srgb,
            &inOutTextureId);
        if (st == Kite::SDK::ProceduralGeometryStatus::Ok && inOutTextureId != 0u) {
            return true;
        }
    }
    if (!procGeo->UpsertProceduralTexture) {
        return false;
    }

    std::vector<std::uint8_t> packed;
    packed.reserve(fallbackPixels.size() * 4u);
    for (const auto& px : fallbackPixels) {
        packed.push_back(px[0]);
        packed.push_back(px[1]);
        packed.push_back(px[2]);
        packed.push_back(px[3]);
    }
    Kite::SDK::ProceduralTextureDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    desc.Width = 1u;
    desc.Height = 1u;
    desc.ArrayLayers = static_cast<std::uint32_t>(fallbackPixels.size());
    desc.Format = Kite::SDK::ProceduralTextureFormat::RGBA8_UNORM;
    desc.IsTextureArray = 1u;
    desc.SRGB = srgb ? 1u : 0u;
    desc.PixelData = packed.data();
    desc.ByteSize = packed.size();
    return procGeo->UpsertProceduralTexture(
               procGeo->User, owner, sceneId, inOutTextureId, &desc, &inOutTextureId) ==
           Kite::SDK::ProceduralGeometryStatus::Ok;
}

bool UploadPackedSplatArray(const Kite::SDK::ProceduralGeometryService* procGeo,
                            std::uint64_t owner,
                            std::uint64_t sceneId,
                            std::uint64_t& inOutTextureId,
                            const NativeTerrain& terrain,
                            bool secondBank) {
    if (!procGeo || !procGeo->UpsertProceduralTexture || sceneId == 0u || terrain.Chunks.empty()) {
        return false;
    }
    const std::uint32_t res = terrain.SplatResolutionPerChunk;
    const std::uint32_t layerCount = static_cast<std::uint32_t>(terrain.Chunks.size());
    const std::size_t sliceBytes = static_cast<std::size_t>(res) * res * 4u;
    std::vector<std::uint8_t> packed(sliceBytes * layerCount, 0u);
    for (std::uint32_t i = 0u; i < layerCount; ++i) {
        const auto& src = secondBank ? terrain.Chunks[i].Splat1RGBA : terrain.Chunks[i].Splat0RGBA;
        if (src.size() == sliceBytes) {
            std::memcpy(packed.data() + static_cast<std::size_t>(i) * sliceBytes, src.data(), sliceBytes);
        } else if (!secondBank) {
            for (std::size_t p = 0u; p < sliceBytes; p += 4u) {
                packed[static_cast<std::size_t>(i) * sliceBytes + p] = 255u;
            }
        }
    }
    Kite::SDK::ProceduralTextureDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    desc.Width = res;
    desc.Height = res;
    desc.ArrayLayers = layerCount;
    desc.Format = Kite::SDK::ProceduralTextureFormat::RGBA8_UNORM;
    desc.IsTextureArray = 1u;
    desc.SRGB = 0u;
    desc.PixelData = packed.data();
    desc.ByteSize = packed.size();
    return procGeo->UpsertProceduralTexture(
               procGeo->User, owner, sceneId, inOutTextureId, &desc, &inOutTextureId) ==
           Kite::SDK::ProceduralGeometryStatus::Ok;
}

void SyncSplatTextureArrays(const Kite::SDK::ProceduralGeometryService* procGeo,
                            std::uint64_t owner,
                            NativeTerrain& terrain,
                            bool forceAllChunks) {
    if (!procGeo || terrain.SceneId == 0u || terrain.Chunks.empty()) {
        return;
    }
    const std::uint32_t res = terrain.SplatResolutionPerChunk;
    const std::size_t sliceBytes = static_cast<std::size_t>(res) * res * 4u;

    auto syncOne = [&](std::uint64_t& texId, bool secondBank) {
        bool needFullUpload = forceAllChunks || texId == 0u || !procGeo->UpdateTextureRegion;
        if (!needFullUpload) {
            for (std::uint32_t i = 0u; i < terrain.Chunks.size(); ++i) {
                const auto& c = terrain.Chunks[i];
                if ((c.DirtyFlags & 0x4u) == 0u) {
                    continue;
                }
                const auto& src = secondBank ? c.Splat1RGBA : c.Splat0RGBA;
                if (src.size() != sliceBytes) {
                    needFullUpload = true;
                    break;
                }
                const auto st = procGeo->UpdateTextureRegion(
                    procGeo->User,
                    owner,
                    terrain.SceneId,
                    texId,
                    i,
                    0u,
                    0u,
                    res,
                    res,
                    src.data(),
                    src.size());
                if (st != Kite::SDK::ProceduralGeometryStatus::Ok) {
                    needFullUpload = true;
                    break;
                }
            }
        }
        if (needFullUpload) {
            (void)UploadPackedSplatArray(procGeo, owner, terrain.SceneId, texId, terrain, secondBank);
        }
    };

    syncOne(terrain.Splat0ArrayTexId, false);
    syncOne(terrain.Splat1ArrayTexId, true);
    terrain.SplatsDirty = false;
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
    for (std::uint32_t gz = startZ; gz <= endZ; ++gz) {
        const std::size_t row = static_cast<std::size_t>(gz) * terrain.Width;
        for (std::uint32_t gx = startX; gx <= endX; ++gx) {
            const float h = terrain.Elevation + terrain.Heights[row + gx];
            minY = std::min(minY, h);
            maxY = std::max(maxY, h);
        }
    }

    const ChunkInteriorSeamMask seams{
        startZ > 0u,
        (endZ + 1u) < terrain.Depth,
        startX > 0u,
        (endX + 1u) < terrain.Width,
    };
    const float skirtDrop = seams.Any() ? std::max(terrain.Spacing * 0.75f, 0.5f) : 0.0f;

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
    for (std::uint32_t lz = 0u; lz <= czLen; ++lz) {
        for (std::uint32_t lx = 0u; lx <= cxLen; ++lx) {
            const float h = payload.Elevation + payload.LocalHeights[static_cast<std::size_t>(lz) * side + lx];
            minY = std::min(minY, h);
            maxY = std::max(maxY, h);
        }
    }

    const ChunkInteriorSeamMask seams{
        startZ > 0u,
        (endZ + 1u) < terrainDepth,
        startX > 0u,
        (endX + 1u) < terrainWidth,
    };
    const float skirtDrop = seams.Any() ? std::max(payload.Spacing * 0.75f, 0.5f) : 0.0f;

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

    const std::uint32_t qSide = side - 1u;
    auto sampleLocalNormal = [&](std::uint32_t lx, std::uint32_t lz) noexcept -> std::array<float, 3> {
        const std::uint32_t x0 = (lx > 0u) ? (lx - 1u) : lx;
        const std::uint32_t x1 = (lx + 1u <= cxLen) ? (lx + 1u) : lx;
        const std::uint32_t z0 = (lz > 0u) ? (lz - 1u) : lz;
        const std::uint32_t z1 = (lz + 1u <= czLen) ? (lz + 1u) : lz;
        const float dx = static_cast<float>(x1 - x0) * payload.Spacing;
        const float dz = static_cast<float>(z1 - z0) * payload.Spacing;
        const float hL = payload.LocalHeights[static_cast<std::size_t>(lz) * side + x0];
        const float hR = payload.LocalHeights[static_cast<std::size_t>(lz) * side + x1];
        const float hD = payload.LocalHeights[static_cast<std::size_t>(z0) * side + lx];
        const float hU = payload.LocalHeights[static_cast<std::size_t>(z1) * side + lx];
        const float sx = (dx > 1e-6f) ? ((hR - hL) / dx) : 0.0f;
        const float sz = (dz > 1e-6f) ? ((hU - hD) / dz) : 0.0f;
        float nx = -sx, ny = 1.0f, nz = -sz;
        const float lenSq = nx * nx + ny * ny + nz * nz;
        if (lenSq > 1e-12f) {
            const float inv = 1.0f / std::sqrt(lenSq);
            nx *= inv; ny *= inv; nz *= inv;
        }
        return {nx, ny, nz};
    };

    auto makeLocalVert = [&](std::uint32_t lx, std::uint32_t lz, float invSpanX, float invSpanZ, float yOff) noexcept {
        const std::uint32_t x0 = (lx > 0u) ? (lx - 1u) : lx;
        const std::uint32_t x1 = (lx + 1u <= cxLen) ? (lx + 1u) : lx;
        const float dx = static_cast<float>(x1 - x0) * payload.Spacing;
        const float sx = (dx > 1e-6f)
            ? ((payload.LocalHeights[static_cast<std::size_t>(lz) * side + x1] -
                payload.LocalHeights[static_cast<std::size_t>(lz) * side + x0]) / dx)
            : 0.0f;
        float tx = 1.0f, ty = sx;
        const float tl = std::sqrt(tx * tx + ty * ty);
        if (tl > 1e-6f) { tx /= tl; ty /= tl; }
        const auto n = sampleLocalNormal(lx, lz);
        Kite::SDK::ProceduralVertexPOD v{};
        v.Position[0] = static_cast<float>(startX + lx) * payload.Spacing;
        v.Position[1] = payload.Elevation + payload.LocalHeights[static_cast<std::size_t>(lz) * side + lx] + yOff;
        v.Position[2] = static_cast<float>(startZ + lz) * payload.Spacing;
        v.Normal[0] = n[0]; v.Normal[1] = n[1]; v.Normal[2] = n[2];
        v.Tangent[0] = tx; v.Tangent[1] = ty; v.Tangent[2] = 0.0f; v.Tangent[3] = 1.0f;
        v.TexCoord[0] = static_cast<float>(lx) * invSpanX;
        v.TexCoord[1] = static_cast<float>(lz) * invSpanZ;
        v.Color[0] = v.Color[1] = v.Color[2] = v.Color[3] = 1.0f;
        return v;
    };

    auto hasLocalHole = [&](std::uint32_t x0, std::uint32_t x1, std::uint32_t z0, std::uint32_t z1) noexcept {
        if (payload.LocalHoles.size() < static_cast<std::size_t>(qSide) * qSide) return false;
        for (std::uint32_t qz = z0; qz < z1; ++qz) {
            for (std::uint32_t qx = x0; qx < x1; ++qx) {
                if (payload.LocalHoles[static_cast<std::size_t>(qz) * qSide + qx] != 0u) return true;
            }
        }
        return false;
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

void TerrainMeshBuilder::EnsureMaterialArrays(const Kite::SDK::ProceduralGeometryService* procGeo,
                                              std::uint64_t owner,
                                              NativeTerrain& terrain) {
    if (!procGeo || terrain.SceneId == 0u || terrain.Layers.empty()) return;
    if (!terrain.MaterialArraysDirty &&
        terrain.AlbedoArrayTexId != 0u &&
        terrain.NormalArrayTexId != 0u &&
        terrain.ORMArrayTexId != 0u) {
        return;
    }
    const std::size_t layerCount = terrain.Layers.size();
    std::vector<std::string> albPaths(layerCount), nrmPaths(layerCount), ormPaths(layerCount);
    std::vector<std::array<std::uint8_t, 4>> albFallback(layerCount), nrmFallback(layerCount), ormFallback(layerCount);
    for (std::size_t i = 0u; i < layerCount; ++i) {
        const auto& layer = terrain.Layers[i];
        albPaths[i] = layer.AlbedoPath;
        nrmPaths[i] = layer.NormalPath;
        ormPaths[i] = layer.ORMPath;
        albFallback[i] = {FloatToByte(layer.GroundAlbedoRGB[0]), FloatToByte(layer.GroundAlbedoRGB[1]),
                          FloatToByte(layer.GroundAlbedoRGB[2]), 255u};
        nrmFallback[i] = {128u, 128u, 255u, 255u};
        ormFallback[i] = {255u, FloatToByte(layer.RoughnessScale), FloatToByte(layer.MetallicScale), 255u};
    }
    (void)TryCreateOrFallbackMaterialArray(procGeo, owner, terrain.SceneId, terrain.AlbedoArrayTexId, albPaths, true, albFallback);
    (void)TryCreateOrFallbackMaterialArray(procGeo, owner, terrain.SceneId, terrain.NormalArrayTexId, nrmPaths, false, nrmFallback);
    (void)TryCreateOrFallbackMaterialArray(procGeo, owner, terrain.SceneId, terrain.ORMArrayTexId, ormPaths, false, ormFallback);
    terrain.MaterialArraysDirty = false;
}

std::uint64_t TerrainMeshBuilder::UploadSingleChunkProxy(const Kite::SDK::ProceduralGeometryService* procGeo,
                                                           std::uint64_t owner,
                                                           NativeTerrain& terrain,
                                                           const BuiltTerrainChunk& built,
                                                           std::uint64_t existingProxyId) {
    if (!procGeo || terrain.SceneId == 0u || terrain.EntityId == 0u) return existingProxyId;
    if (!built.HasAnyGeometry) {
        DestroySingleChunkProxy(procGeo, owner, terrain.SceneId, existingProxyId);
        return 0u;
    }

    EnsureMaterialArrays(procGeo, owner, terrain);

    std::uint64_t proxyId = existingProxyId;
    if (proxyId == 0u && procGeo->CreateMeshProxy) {
        Kite::SDK::ProceduralMeshProxyDescPOD desc{};
        desc.StructSize = sizeof(desc);
        desc.Version = Kite::SDK::Version;
        desc.AttachedEntity = {terrain.SceneId, terrain.EntityId};
        desc.RotationWxyz[0] = 1.0f;
        desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
        std::memcpy(desc.LocalBoundsMin, built.LocalBoundsMin.data(), sizeof(desc.LocalBoundsMin));
        std::memcpy(desc.LocalBoundsMax, built.LocalBoundsMax.data(), sizeof(desc.LocalBoundsMax));
        desc.UseEntityTransform = 1u;
        desc.Visible = 1u;
        desc.CastsShadows = 1u;
        desc.MaterialPath = terrain.MaterialPath.empty() ? nullptr : terrain.MaterialPath.c_str();
        (void)procGeo->CreateMeshProxy(procGeo->User, owner, terrain.SceneId, &desc, &proxyId);
    } else if (proxyId != 0u && procGeo->SetProxyTransformAndBounds) {
        const float zeroPos[3]{0.0f, 0.0f, 0.0f};
        const float identRot[4]{1.0f, 0.0f, 0.0f, 0.0f};
        const float oneScale[3]{1.0f, 1.0f, 1.0f};
        (void)procGeo->SetProxyTransformAndBounds(
            procGeo->User, owner, terrain.SceneId, proxyId,
            zeroPos, identRot, oneScale,
            built.LocalBoundsMin.data(), built.LocalBoundsMax.data(), true);
    }

    if (proxyId != 0u) {
        std::array<Kite::SDK::ProceduralMeshLODDescPOD, kLodCount> lodDescs{};
        std::uint32_t validLodCount = 0u;
        for (std::uint32_t l = 0u; l < kLodCount; ++l) {
            const auto& src = built.LODs[l];
            if (src.Vertices.empty() || src.Indices.empty()) continue;
            auto& dst = lodDescs[validLodCount++];
            dst.StructSize = sizeof(dst);
            dst.Version = Kite::SDK::Version;
            dst.Vertices = src.Vertices.data();
            dst.VertexCount = static_cast<std::uint32_t>(src.Vertices.size());
            dst.Indices = src.Indices.data();
            dst.IndexCount = static_cast<std::uint32_t>(src.Indices.size());
            dst.MaxDistance = src.MaxDistance;
        }
        if (validLodCount > 0u && procGeo->SetProxyLODChain) {
            (void)procGeo->SetProxyLODChain(procGeo->User, owner, terrain.SceneId, proxyId, lodDescs.data(), validLodCount);
        }
        if (procGeo->SetProxyMaterialAndOverrides) {
            std::array<Kite::SDK::ProceduralScalarOverridePOD, 3> scalars{};
            scalars[0].StructSize = sizeof(scalars[0]);
            scalars[0].Version = Kite::SDK::Version;
            scalars[0].Name = "ChunkSliceIndex";
            scalars[0].ComponentCount = 1u;
            scalars[0].Value[0] = static_cast<float>(built.ChunkIndex);

            scalars[1].StructSize = sizeof(scalars[1]);
            scalars[1].Version = Kite::SDK::Version;
            scalars[1].Name = "LayerCount";
            scalars[1].ComponentCount = 1u;
            scalars[1].Value[0] = static_cast<float>(terrain.Layers.size());

            std::uint32_t scalarCount = 2u;
            if (terrain.MaterialPath.empty() &&
                (terrain.Layers.empty() || terrain.Layers[0].AlbedoPath.empty())) {
                scalars[2].StructSize = sizeof(scalars[2]);
                scalars[2].Version = Kite::SDK::Version;
                scalars[2].Name = "ProceduralWorldChecker";
                scalars[2].ComponentCount = 1u;
                scalars[2].Value[0] = 1.0f / std::max(0.25f, terrain.Spacing);
                scalarCount = 3u;
            }

            std::array<Kite::SDK::ProceduralTextureBindingPOD, 5> bindings{};
            std::uint32_t bindCount = 0u;
            auto pushBind = [&](const char* slot, std::uint64_t texId) {
                if (texId == 0u) return;
                auto& b = bindings[bindCount++];
                b.StructSize = sizeof(b);
                b.Version = Kite::SDK::Version;
                b.SlotName = slot;
                b.TextureId = texId;
            };
            pushBind("AlbedoArray", terrain.AlbedoArrayTexId);
            pushBind("NormalArray", terrain.NormalArrayTexId);
            pushBind("ORMArray", terrain.ORMArrayTexId);
            pushBind("SplatWeightArray0", terrain.Splat0ArrayTexId);
            pushBind("SplatWeightArray1", terrain.Splat1ArrayTexId);

            (void)procGeo->SetProxyMaterialAndOverrides(
                procGeo->User, owner, terrain.SceneId, proxyId,
                terrain.MaterialPath.empty() ? nullptr : terrain.MaterialPath.c_str(),
                scalars.data(), scalarCount,
                bindings.data(), bindCount);
        }
    }
    return proxyId;
}

void TerrainMeshBuilder::DestroySingleChunkProxy(const Kite::SDK::ProceduralGeometryService* procGeo,
                                                 std::uint64_t owner,
                                                 std::uint64_t sceneId,
                                                 std::uint64_t& inOutProxyId) {
    if (inOutProxyId != 0u && procGeo && procGeo->DestroyMeshProxy && sceneId != 0u) {
        (void)procGeo->DestroyMeshProxy(procGeo->User, owner, sceneId, inOutProxyId);
    }
    inOutProxyId = 0u;
}

void TerrainMeshBuilder::SyncChunkMeshesAndMaterials(const Kite::SDK::RuntimeServices*,
                                                     const Kite::SDK::ProceduralGeometryService* procGeo,
                                                     std::uint64_t owner,
                                                     NativeTerrain& terrain,
                                                     bool forceAllChunks) {
    if (!procGeo || terrain.SceneId == 0u || terrain.EntityId == 0u || !terrain.Valid()) {
        return;
    }

    terrain.EnsureRuntimeStorage(false);
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    const std::uint32_t totalChunks = cxCount * czCount;
    if (totalChunks == 0u) {
        return;
    }

    if (terrain.MaterialArraysDirty ||
        terrain.AlbedoArrayTexId == 0u ||
        terrain.NormalArrayTexId == 0u ||
        terrain.ORMArrayTexId == 0u) {
        const std::size_t layerCount = terrain.Layers.size();
        std::vector<std::string> albPaths(layerCount);
        std::vector<std::string> nrmPaths(layerCount);
        std::vector<std::string> ormPaths(layerCount);
        std::vector<std::array<std::uint8_t, 4>> albFallback(layerCount);
        std::vector<std::array<std::uint8_t, 4>> nrmFallback(layerCount);
        std::vector<std::array<std::uint8_t, 4>> ormFallback(layerCount);

        for (std::size_t i = 0u; i < layerCount; ++i) {
            const auto& layer = terrain.Layers[i];
            albPaths[i] = layer.AlbedoPath;
            nrmPaths[i] = layer.NormalPath;
            ormPaths[i] = layer.ORMPath;
            albFallback[i] = {
                FloatToByte(layer.GroundAlbedoRGB[0]),
                FloatToByte(layer.GroundAlbedoRGB[1]),
                FloatToByte(layer.GroundAlbedoRGB[2]),
                255u,
            };
            nrmFallback[i] = {128u, 128u, 255u, 255u};
            ormFallback[i] = {255u, FloatToByte(layer.RoughnessScale), FloatToByte(layer.MetallicScale), 255u};
        }

        (void)TryCreateOrFallbackMaterialArray(
            procGeo, owner, terrain.SceneId, terrain.AlbedoArrayTexId, albPaths, true, albFallback);
        (void)TryCreateOrFallbackMaterialArray(
            procGeo, owner, terrain.SceneId, terrain.NormalArrayTexId, nrmPaths, false, nrmFallback);
        (void)TryCreateOrFallbackMaterialArray(
            procGeo, owner, terrain.SceneId, terrain.ORMArrayTexId, ormPaths, false, ormFallback);
        terrain.MaterialArraysDirty = false;
    }

    if (forceAllChunks || terrain.SplatsDirty || terrain.Splat0ArrayTexId == 0u || terrain.Splat1ArrayTexId == 0u) {
        SyncSplatTextureArrays(procGeo, owner, terrain, forceAllChunks);
    } else {
        for (const auto& c : terrain.Chunks) {
            if ((c.DirtyFlags & 0x4u) != 0u) {
                SyncSplatTextureArrays(procGeo, owner, terrain, false);
                break;
            }
        }
    }

    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t idx = cz * cxCount + cx;
            auto& chunkState = terrain.Chunks[idx];
            const bool needsGeometry = forceAllChunks ||
                                       chunkState.RenderProxyId == 0u ||
                                       (chunkState.DirtyFlags & 0x3u) != 0u;
            const bool needsMaterial = forceAllChunks ||
                                       (chunkState.DirtyFlags & 0x4u) != 0u;
            if (!needsGeometry && !needsMaterial) {
                continue;
            }

            if (needsGeometry) {
                const BuiltTerrainChunk built = BuildChunk(terrain, cx, cz);
                if (!built.HasAnyGeometry) {
                    if (chunkState.RenderProxyId != 0u && procGeo->DestroyMeshProxy) {
                        procGeo->DestroyMeshProxy(procGeo->User, owner, terrain.SceneId, chunkState.RenderProxyId);
                        chunkState.RenderProxyId = 0u;
                    }
                    chunkState.DirtyFlags &= ~0x7u;
                    continue;
                }

                if (chunkState.RenderProxyId == 0u && procGeo->CreateMeshProxy) {
                    Kite::SDK::ProceduralMeshProxyDescPOD desc{};
                    desc.StructSize = sizeof(desc);
                    desc.Version = Kite::SDK::Version;
                    desc.AttachedEntity = {terrain.SceneId, terrain.EntityId};
                    desc.RotationWxyz[0] = 1.0f;
                    desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
                    std::memcpy(desc.LocalBoundsMin, built.LocalBoundsMin.data(), sizeof(desc.LocalBoundsMin));
                    std::memcpy(desc.LocalBoundsMax, built.LocalBoundsMax.data(), sizeof(desc.LocalBoundsMax));
                    desc.UseEntityTransform = 1u;
                    desc.Visible = 1u;
                    desc.CastsShadows = 1u;
                    desc.MaterialPath = terrain.MaterialPath.empty() ? nullptr : terrain.MaterialPath.c_str();
                    (void)procGeo->CreateMeshProxy(
                        procGeo->User, owner, terrain.SceneId, &desc, &chunkState.RenderProxyId);
                } else if (chunkState.RenderProxyId != 0u && procGeo->SetProxyTransformAndBounds) {
                    const float zeroPos[3]{0.0f, 0.0f, 0.0f};
                    const float identRot[4]{1.0f, 0.0f, 0.0f, 0.0f};
                    const float oneScale[3]{1.0f, 1.0f, 1.0f};
                    (void)procGeo->SetProxyTransformAndBounds(
                        procGeo->User,
                        owner,
                        terrain.SceneId,
                        chunkState.RenderProxyId,
                        zeroPos,
                        identRot,
                        oneScale,
                        built.LocalBoundsMin.data(),
                        built.LocalBoundsMax.data(),
                        true);
                }

                if (chunkState.RenderProxyId != 0u) {
                    std::array<Kite::SDK::ProceduralMeshLODDescPOD, kLodCount> lodDescs{};
                    std::uint32_t validLodCount = 0u;
                    for (std::uint32_t l = 0u; l < kLodCount; ++l) {
                        const auto& src = built.LODs[l];
                        if (src.Vertices.empty() || src.Indices.empty()) {
                            continue;
                        }
                        auto& dst = lodDescs[validLodCount++];
                        dst.StructSize = sizeof(dst);
                        dst.Version = Kite::SDK::Version;
                        dst.Vertices = src.Vertices.data();
                        dst.VertexCount = static_cast<std::uint32_t>(src.Vertices.size());
                        dst.Indices = src.Indices.data();
                        dst.IndexCount = static_cast<std::uint32_t>(src.Indices.size());
                        dst.MaxDistance = src.MaxDistance;
                    }
                    if (validLodCount > 0u && procGeo->SetProxyLODChain) {
                        (void)procGeo->SetProxyLODChain(
                            procGeo->User,
                            owner,
                            terrain.SceneId,
                            chunkState.RenderProxyId,
                            lodDescs.data(),
                            validLodCount);
                    }
                }
            }

            if (chunkState.RenderProxyId != 0u && procGeo->SetProxyMaterialAndOverrides) {
                std::array<Kite::SDK::ProceduralScalarOverridePOD, 3> scalars{};
                scalars[0].StructSize = sizeof(scalars[0]);
                scalars[0].Version = Kite::SDK::Version;
                scalars[0].Name = "ChunkSliceIndex";
                scalars[0].ComponentCount = 1u;
                scalars[0].Value[0] = static_cast<float>(idx);

                scalars[1].StructSize = sizeof(scalars[1]);
                scalars[1].Version = Kite::SDK::Version;
                scalars[1].Name = "LayerCount";
                scalars[1].ComponentCount = 1u;
                scalars[1].Value[0] = static_cast<float>(terrain.Layers.size());

                std::uint32_t scalarCount = 2u;
                if (terrain.MaterialPath.empty() &&
                    (terrain.Layers.empty() || terrain.Layers[0].AlbedoPath.empty())) {
                    scalars[2].StructSize = sizeof(scalars[2]);
                    scalars[2].Version = Kite::SDK::Version;
                    scalars[2].Name = "ProceduralWorldChecker";
                    scalars[2].ComponentCount = 1u;
                    scalars[2].Value[0] = 1.0f / std::max(0.25f, terrain.Spacing);
                    scalarCount = 3u;
                }

                std::array<Kite::SDK::ProceduralTextureBindingPOD, 5> bindings{};
                std::uint32_t bindCount = 0u;
                auto pushBind = [&](const char* slot, std::uint64_t texId) {
                    if (texId == 0u) return;
                    auto& b = bindings[bindCount++];
                    b.StructSize = sizeof(b);
                    b.Version = Kite::SDK::Version;
                    b.SlotName = slot;
                    b.TextureId = texId;
                };
                pushBind("AlbedoArray", terrain.AlbedoArrayTexId);
                pushBind("NormalArray", terrain.NormalArrayTexId);
                pushBind("ORMArray", terrain.ORMArrayTexId);
                pushBind("SplatWeightArray0", terrain.Splat0ArrayTexId);
                pushBind("SplatWeightArray1", terrain.Splat1ArrayTexId);

                (void)procGeo->SetProxyMaterialAndOverrides(
                    procGeo->User,
                    owner,
                    terrain.SceneId,
                    chunkState.RenderProxyId,
                    terrain.MaterialPath.empty() ? nullptr : terrain.MaterialPath.c_str(),
                    scalars.data(),
                    scalarCount,
                    bindings.data(),
                    bindCount);
            }

            chunkState.DirtyFlags &= ~0x7u;
        }
    }
}

void TerrainMeshBuilder::DestroyRenderHandles(const Kite::SDK::ProceduralGeometryService* procGeo,
                                              std::uint64_t owner,
                                              NativeTerrain& terrain) {
    if (!procGeo || terrain.SceneId == 0u) {
        for (auto& c : terrain.Chunks) {
            c.RenderProxyId = 0u;
        }
        terrain.AlbedoArrayTexId = 0u;
        terrain.NormalArrayTexId = 0u;
        terrain.ORMArrayTexId = 0u;
        terrain.Splat0ArrayTexId = 0u;
        terrain.Splat1ArrayTexId = 0u;
        return;
    }

    if (procGeo->DestroyMeshProxy) {
        for (auto& c : terrain.Chunks) {
            if (c.RenderProxyId != 0u) {
                procGeo->DestroyMeshProxy(procGeo->User, owner, terrain.SceneId, c.RenderProxyId);
                c.RenderProxyId = 0u;
            }
        }
    }
    if (procGeo->DestroyProceduralTexture) {
        auto destroyTex = [&](std::uint64_t& id) {
            if (id != 0u) {
                procGeo->DestroyProceduralTexture(procGeo->User, owner, terrain.SceneId, id);
                id = 0u;
            }
        };
        destroyTex(terrain.AlbedoArrayTexId);
        destroyTex(terrain.NormalArrayTexId);
        destroyTex(terrain.ORMArrayTexId);
        destroyTex(terrain.Splat0ArrayTexId);
        destroyTex(terrain.Splat1ArrayTexId);
    }
}

} // namespace KiteTerrain
