#include <KiteTerrain/TerrainNaniteBridge.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace KiteTerrain {
namespace {

std::array<float, 3> ComputeNormalAt(const NativeTerrain& terrain,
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
    const float sx = (dx > 1e-6f) ? ((hR - hL) / dx) : 0.0f;
    const float sz = (dz > 1e-6f) ? ((hU - hD) / dz) : 0.0f;
    float nx = -sx, ny = 1.0f, nz = -sz;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len > 1e-6f) {
        nx /= len;
        ny /= len;
        nz /= len;
    } else {
        nx = 0.0f; ny = 1.0f; nz = 0.0f;
    }
    return {nx, ny, nz};
}

} // namespace

bool TerrainNaniteBridge::SubmitChunkAsNaniteTile(
    const Kite::SDK::ProceduralGeometryService* procGeo,
    std::uint64_t owner,
    const NativeTerrain& terrain,
    std::uint32_t chunkX,
    std::uint32_t chunkZ,
    const double terrainOriginD[3],
    const TerrainNaniteTileSubmission& submission) {
    if (!procGeo || !procGeo->RegisterVirtualGeometryTile || owner == 0ull || terrain.SceneId == 0ull ||
        terrain.Heights.empty() || chunkX >= terrain.ChunksX() || chunkZ >= terrain.ChunksZ()) {
        return false;
    }

    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t startX = chunkX * step;
    const std::uint32_t startZ = chunkZ * step;
    if (startX >= terrain.Width || startZ >= terrain.Depth) {
        return false;
    }
    const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
    const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
    const std::uint32_t localW = (endX >= startX) ? (endX - startX + 1u) : 0u;
    const std::uint32_t localD = (endZ >= startZ) ? (endZ - startZ + 1u) : 0u;
    if (localW < 2u || localD < 2u) {
        return false;
    }

    const double baseOriginX = (terrainOriginD ? terrainOriginD[0] : 0.0) +
                               static_cast<double>(startX) * terrain.Spacing;
    const double baseOriginY = (terrainOriginD ? terrainOriginD[1] : 0.0) +
                               static_cast<double>(terrain.Elevation);
    const double baseOriginZ = (terrainOriginD ? terrainOriginD[2] : 0.0) +
                               static_cast<double>(startZ) * terrain.Spacing;

    std::vector<Kite::SDK::ProceduralVertexPOD> verts(static_cast<std::size_t>(localW) * localD);
    std::vector<std::uint8_t> lockMask(verts.size(), 0u);
    float bMin[3]{1e20f, 1e20f, 1e20f};
    float bMax[3]{-1e20f, -1e20f, -1e20f};
    const float invU = 1.0f / static_cast<float>(localW - 1u);
    const float invV = 1.0f / static_cast<float>(localD - 1u);

    for (std::uint32_t lz = 0u; lz < localD; ++lz) {
        for (std::uint32_t lx = 0u; lx < localW; ++lx) {
            const std::uint32_t gx = startX + lx;
            const std::uint32_t gz = startZ + lz;
            const std::size_t idx = static_cast<std::size_t>(lz) * localW + lx;
            const float h = terrain.Heights[static_cast<std::size_t>(gz) * terrain.Width + gx];
            const auto nrm = ComputeNormalAt(terrain, gx, gz);

            Kite::SDK::ProceduralVertexPOD v{};
            v.Position[0] = static_cast<float>(lx) * terrain.Spacing;
            v.Position[1] = h;
            v.Position[2] = static_cast<float>(lz) * terrain.Spacing;
            v.Normal[0] = nrm[0];
            v.Normal[1] = nrm[1];
            v.Normal[2] = nrm[2];
            v.Tangent[0] = 1.0f;
            v.Tangent[1] = 0.0f;
            v.Tangent[2] = 0.0f;
            v.Tangent[3] = 1.0f;
            v.TexCoord[0] = static_cast<float>(lx) * invU;
            v.TexCoord[1] = static_cast<float>(lz) * invV;
            v.Color[0] = 1.0f;
            v.Color[1] = 1.0f;
            v.Color[2] = 1.0f;
            v.Color[3] = 1.0f;
            verts[idx] = v;

            if (lx == 0u || lz == 0u || lx + 1u == localW || lz + 1u == localD) {
                lockMask[idx] = 1u;
            }
            bMin[0] = std::min(bMin[0], v.Position[0]);
            bMin[1] = std::min(bMin[1], v.Position[1]);
            bMin[2] = std::min(bMin[2], v.Position[2]);
            bMax[0] = std::max(bMax[0], v.Position[0]);
            bMax[1] = std::max(bMax[1], v.Position[1]);
            bMax[2] = std::max(bMax[2], v.Position[2]);
        }
    }

    std::vector<std::uint32_t> indices;
    indices.reserve(static_cast<std::size_t>(localW - 1u) * (localD - 1u) * 6u);
    const std::uint32_t holeStride = (terrain.Width > 1u) ? (terrain.Width - 1u) : 0u;
    for (std::uint32_t qz = 0u; qz + 1u < localD; ++qz) {
        for (std::uint32_t qx = 0u; qx + 1u < localW; ++qx) {
            if (holeStride > 0u && !terrain.HoleQuads.empty()) {
                const std::size_t hIdx = static_cast<std::size_t>(startZ + qz) * holeStride + (startX + qx);
                if (hIdx < terrain.HoleQuads.size() && terrain.HoleQuads[hIdx] != 0u) {
                    continue;
                }
            }
            const std::uint32_t i00 = qz * localW + qx;
            const std::uint32_t i10 = i00 + 1u;
            const std::uint32_t i01 = i00 + localW;
            const std::uint32_t i11 = i01 + 1u;
            // CCW +Y-up winding
            indices.push_back(i00);
            indices.push_back(i01);
            indices.push_back(i10);
            indices.push_back(i10);
            indices.push_back(i01);
            indices.push_back(i11);
        }
    }
    if (indices.empty()) {
        return false;
    }

    Kite::SDK::ProceduralVirtualGeometryTileDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    const std::uint32_t chunkIdx = chunkZ * terrain.ChunksX() + chunkX;
    desc.TileId = (submission.TileId != 0ull) ? submission.TileId : MakeTileId(terrain.EntityId, chunkIdx);
    desc.TileX = submission.TileX;
    desc.TileZ = submission.TileZ;
    desc.ContentRevision = std::max<std::uint64_t>(1ull, submission.ContentRevision);
    desc.Mode = submission.PreviewMode
        ? Kite::SDK::ProceduralVirtualGeometryTileMode::PatchLODPreview
        : Kite::SDK::ProceduralVirtualGeometryTileMode::NaniteVirtualTile;
    desc.Flags = Kite::SDK::ProceduralVGTileFlagVisible | Kite::SDK::ProceduralVGTileFlagBorderLocked;
    if (submission.CastsShadows) {
        desc.Flags |= Kite::SDK::ProceduralVGTileFlagCastsShadows;
    }
    if (!submission.CookedVPAGVfsPath.empty()) {
        desc.Flags |= Kite::SDK::ProceduralVGTileFlagStreamingVfsBacked;
    }
    desc.WorldOriginD[0] = baseOriginX;
    desc.WorldOriginD[1] = baseOriginY;
    desc.WorldOriginD[2] = baseOriginZ;
    std::copy_n(bMin, 3, desc.LocalBoundsMin);
    std::copy_n(bMax, 3, desc.LocalBoundsMax);
    desc.QuantizeStepShift = submission.QuantizeStepShift;
    desc.GridWidth = localW;
    desc.GridDepth = localD;
    desc.MaterialPath = !submission.MaterialPath.empty()
        ? submission.MaterialPath.c_str()
        : terrain.MaterialPath.c_str();
    desc.CookedVPAGVfsPath = submission.CookedVPAGVfsPath.empty() ? nullptr : submission.CookedVPAGVfsPath.c_str();
    desc.InlineVertices = verts.data();
    desc.InlineVertexCount = static_cast<std::uint32_t>(verts.size());
    desc.InlineIndices = indices.data();
    desc.InlineIndexCount = static_cast<std::uint32_t>(indices.size());
    desc.LockedVertexMask = lockMask.data();
    desc.LockedVertexMaskCount = static_cast<std::uint32_t>(lockMask.size());

    return procGeo->RegisterVirtualGeometryTile(procGeo->User, owner, terrain.SceneId, &desc) ==
           Kite::SDK::ProceduralGeometryStatus::Ok;
}

bool TerrainNaniteBridge::UpdateChunkSplatPage(
    const Kite::SDK::ProceduralGeometryService* procGeo,
    std::uint64_t owner,
    const NativeTerrain& terrain,
    std::uint32_t chunkX,
    std::uint32_t chunkZ,
    std::int32_t logicalTileX,
    std::int32_t logicalTileZ,
    std::uint64_t revision) {
    if (!procGeo || !procGeo->UpdateVirtualSplatPage || owner == 0ull || terrain.SceneId == 0ull) {
        return false;
    }
    const std::uint32_t chunkIdx = chunkZ * terrain.ChunksX() + chunkX;
    if (chunkIdx >= terrain.Chunks.size()) {
        return false;
    }
    const auto& ch = terrain.Chunks[chunkIdx];
    const std::uint32_t res = terrain.SplatResolutionPerChunk;
    const std::uint64_t expectedBytes = static_cast<std::uint64_t>(res) * res * 4ull;
    if (ch.Splat0RGBA.size() < expectedBytes) {
        return false;
    }

    Kite::SDK::ProceduralVirtualSplatPageDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    desc.TileX = logicalTileX;
    desc.TileZ = logicalTileZ;
    desc.ContentRevision = std::max<std::uint64_t>(1ull, revision);
    desc.PageResolution = res;
    desc.Splat0RGBA = ch.Splat0RGBA.data();
    desc.Splat0ByteCount = ch.Splat0RGBA.size();
    desc.Splat1RGBA = ch.Splat1RGBA.size() >= expectedBytes ? ch.Splat1RGBA.data() : nullptr;
    desc.Splat1ByteCount = ch.Splat1RGBA.size() >= expectedBytes ? ch.Splat1RGBA.size() : 0ull;

    return procGeo->UpdateVirtualSplatPage(procGeo->User, owner, terrain.SceneId, &desc) ==
           Kite::SDK::ProceduralGeometryStatus::Ok;
}

bool TerrainNaniteBridge::BeginSculptStroke(
    const Kite::SDK::ProceduralGeometryService* procGeo,
    std::uint64_t owner,
    NativeTerrain& terrain,
    std::uint32_t chunkIdx,
    const double terrainOriginD[3]) {
    if (terrain.ChunksX() == 0u || chunkIdx >= terrain.ChunkCount()) {
        return false;
    }
    const std::uint32_t cx = chunkIdx % terrain.ChunksX();
    const std::uint32_t cz = chunkIdx / terrain.ChunksX();
    TerrainNaniteTileSubmission sub{};
    sub.TileId = MakeTileId(terrain.EntityId, chunkIdx);
    sub.TileX = static_cast<std::int32_t>(cx);
    sub.TileZ = static_cast<std::int32_t>(cz);
    sub.ContentRevision = static_cast<std::uint64_t>(chunkIdx + 1u);
    sub.PreviewMode = true;
    return SubmitChunkAsNaniteTile(procGeo, owner, terrain, cx, cz, terrainOriginD, sub);
}

bool TerrainNaniteBridge::EndSculptStroke(
    const Kite::SDK::ProceduralGeometryService* procGeo,
    std::uint64_t owner,
    NativeTerrain& terrain,
    std::uint32_t chunkIdx,
    const double terrainOriginD[3],
    std::uint64_t revision) {
    if (terrain.ChunksX() == 0u || chunkIdx >= terrain.ChunkCount()) {
        return false;
    }
    const std::uint32_t cx = chunkIdx % terrain.ChunksX();
    const std::uint32_t cz = chunkIdx / terrain.ChunksX();
    TerrainNaniteTileSubmission sub{};
    sub.TileId = MakeTileId(terrain.EntityId, chunkIdx);
    sub.TileX = static_cast<std::int32_t>(cx);
    sub.TileZ = static_cast<std::int32_t>(cz);
    sub.ContentRevision = std::max<std::uint64_t>(2ull, revision);
    sub.PreviewMode = false;
    return SubmitChunkAsNaniteTile(procGeo, owner, terrain, cx, cz, terrainOriginD, sub);
}

bool TerrainNaniteBridge::UnregisterChunkTile(
    const Kite::SDK::ProceduralGeometryService* procGeo,
    std::uint64_t owner,
    std::uint64_t sceneId,
    std::uint64_t tileId) {
    if (!procGeo || !procGeo->UnregisterVirtualGeometryTile || owner == 0ull || sceneId == 0ull || tileId == 0ull) {
        return false;
    }
    return procGeo->UnregisterVirtualGeometryTile(procGeo->User, owner, sceneId, tileId) ==
           Kite::SDK::ProceduralGeometryStatus::Ok;
}

bool TerrainNaniteBridge::TryResolveCookedTileVfsPath(
    const Kite::SDK::AssetIOService* assetIO,
    std::uint64_t owner,
    const char* keyHex16,
    std::uint32_t tileX,
    std::uint32_t tileZ,
    std::string& outVfsPath) {
    outVfsPath.clear();
    if (!assetIO || !assetIO->ReadVfsBinaryRange || owner == 0ull || !keyHex16 || keyHex16[0] == '\0') {
        return false;
    }
    const std::string candidate = std::string("derived/nanite/terrain_") + keyHex16 +
        "_t" + std::to_string(tileX) + "_" + std::to_string(tileZ) + ".kitebin";
    char magic[4]{};
    std::size_t got = 0u;
    struct Probe { char* Magic; std::size_t* Got; } probe{ magic, &got };
    const auto st = assetIO->ReadVfsBinaryRange(
        assetIO->User, owner, candidate.c_str(), 0ull, 4ull,
        [](void* u, const void* ptr, std::uint64_t sz) -> bool {
            auto* p = static_cast<Probe*>(u);
            if (!ptr || sz < 4ull) return false;
            std::memcpy(p->Magic, ptr, 4u);
            *p->Got = 4u;
            return true;
        },
        &probe);
    if (st != Kite::SDK::AssetIOStatus::Ok || got < 4u ||
        magic[0] != 'K' || magic[1] != 'T' || magic[2] != 'D' || magic[3] != 'C') {
        return false;
    }
    outVfsPath = candidate;
    return true;
}

} // namespace KiteTerrain
