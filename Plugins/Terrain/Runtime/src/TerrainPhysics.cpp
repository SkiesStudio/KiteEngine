#include <KiteTerrain/TerrainPhysics.hpp>
#include <KiteTerrain/TerrainQuery.hpp>
#include <KiteTerrain/TerrainWorldGrid.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace KiteTerrain {

namespace {

bool IsAxisAlignedPositiveScale(const Kite::SDK::Transform& xf) noexcept {
    const float rotXYZ = std::abs(xf.Rotation[1]) + std::abs(xf.Rotation[2]) + std::abs(xf.Rotation[3]);
    return rotXYZ < 1e-4f &&
           xf.Scale[0] > 1e-4f &&
           xf.Scale[1] > 1e-4f &&
           xf.Scale[2] > 1e-4f;
}

void DestroyChunkBody(const Kite::SDK::PhysicsService* physics,
                      std::uint64_t owner,
                      std::uint64_t sceneId,
                      TerrainChunkRuntimeState& chunk) noexcept {
    if (chunk.PhysicsBodyId != 0u && physics && physics->DestroyPluginBody && sceneId != 0u) {
        physics->DestroyPluginBody(physics->User, owner, sceneId, chunk.PhysicsBodyId);
    }
    chunk.PhysicsBodyId = 0u;
    chunk.PhysicsIsMesh = false;
    chunk.PhysicsHasHoles = false;
}

void CreateFallbackChunkMeshCollider(const Kite::SDK::PhysicsService* physics,
                                     std::uint64_t owner,
                                     const NativeTerrain& terrain,
                                     const Kite::SDK::Transform& xf,
                                     std::uint32_t startX,
                                     std::uint32_t endX,
                                     std::uint32_t startZ,
                                     std::uint32_t endZ,
                                     TerrainChunkRuntimeState& chunk) {
    DestroyChunkBody(physics, owner, terrain.SceneId, chunk);
    if (!physics || !physics->CreateStaticMeshBody || endX <= startX || endZ <= startZ) {
        return;
    }

    const std::uint32_t nx = (endX - startX) + 1u;
    const std::uint32_t nz = (endZ - startZ) + 1u;
    std::vector<float> vertsXYZ;
    vertsXYZ.reserve(static_cast<std::size_t>(nx) * nz * 3u);

    for (std::uint32_t gz = startZ; gz <= endZ; ++gz) {
        const std::size_t row = static_cast<std::size_t>(gz) * terrain.Width;
        for (std::uint32_t gx = startX; gx <= endX; ++gx) {
            const float h = terrain.Elevation + terrain.Heights[row + gx];
            vertsXYZ.push_back(static_cast<float>(gx) * terrain.Spacing * xf.Scale[0]);
            vertsXYZ.push_back(h * xf.Scale[1]);
            vertsXYZ.push_back(static_cast<float>(gz) * terrain.Spacing * xf.Scale[2]);
        }
    }

    const std::uint32_t quadStride = terrain.Width - 1u;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint32_t> triTags;
    indices.reserve(static_cast<std::size_t>(nx - 1u) * (nz - 1u) * 6u);
    triTags.reserve(static_cast<std::size_t>(nx - 1u) * (nz - 1u) * 2u);

    for (std::uint32_t lz = 0u; lz + 1u < nz; ++lz) {
        const std::uint32_t qz = startZ + lz;
        for (std::uint32_t lx = 0u; lx + 1u < nx; ++lx) {
            const std::uint32_t qx = startX + lx;
            const std::size_t holeIdx = static_cast<std::size_t>(qz) * quadStride + qx;
            if (!terrain.HoleQuads.empty() && holeIdx < terrain.HoleQuads.size() && terrain.HoleQuads[holeIdx] != 0u) {
                continue;
            }
            const std::uint32_t i00 = lz * nx + lx;
            const std::uint32_t i10 = i00 + 1u;
            const std::uint32_t i01 = i00 + nx;
            const std::uint32_t i11 = i01 + 1u;
            const std::uint32_t tagId = SampleQuadDominantLayer(terrain, qx, qz).SurfaceTagId;

            // CCW +Y-up triangles
            indices.push_back(i00);
            indices.push_back(i01);
            indices.push_back(i10);
            indices.push_back(i10);
            indices.push_back(i01);
            indices.push_back(i11);
            triTags.push_back(tagId);
            triTags.push_back(tagId);
        }
    }

    if (indices.empty()) {
        return;
    }

    Kite::SDK::StaticMeshBodyDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    std::memcpy(desc.Position, xf.Position, sizeof(desc.Position));
    std::memcpy(desc.RotationWxyz, xf.Rotation, sizeof(desc.RotationWxyz));
    desc.VerticesXYZ = vertsXYZ.data();
    desc.VertexCount = nx * nz;
    desc.Indices = indices.data();
    desc.IndexCount = static_cast<std::uint32_t>(indices.size());
    desc.PerTriangleSurfaceTagIds = triTags.data();
    desc.TriangleTagCount = static_cast<std::uint32_t>(triTags.size());
    desc.ActiveEdgeCosThreshold = TerrainPhysics::kTerrainActiveEdgeCosThreshold;
    desc.Friction = terrain.Friction;
    desc.Restitution = terrain.Restitution;
    desc.UserData = terrain.EntityId;

    if (physics->CreateStaticMeshBody(physics->User, owner, terrain.SceneId, &desc, &chunk.PhysicsBodyId) ==
        Kite::SDK::PhysicsStatus::Ok && chunk.PhysicsBodyId != 0u) {
        chunk.PhysicsIsMesh = true;
        chunk.PhysicsHasHoles = false;
    } else {
        chunk.PhysicsBodyId = 0u;
    }
}

void CreateFallbackPayloadMeshCollider(const Kite::SDK::PhysicsService* physics,
                                              std::uint64_t owner,
                                              const NativeTerrain& terrain,
                                              const Kite::SDK::Transform& xf,
                                              std::uint32_t startX,
                                              std::uint32_t endX,
                                              std::uint32_t startZ,
                                              std::uint32_t endZ,
                                              const StreamedChunkPayload& payload,
                                              TerrainChunkRuntimeState& chunk) {
    DestroyChunkBody(physics, owner, terrain.SceneId, chunk);
    if (!physics || !physics->CreateStaticMeshBody || endX <= startX || endZ <= startZ ||
        payload.ChunkSide < 2u || payload.LocalHeights.size() != static_cast<std::size_t>(payload.ChunkSide) * payload.ChunkSide) {
        return;
    }

    const std::uint32_t nx = (endX - startX) + 1u;
    const std::uint32_t nz = (endZ - startZ) + 1u;
    std::vector<float> vertsXYZ;
    vertsXYZ.reserve(static_cast<std::size_t>(nx) * nz * 3u);

    for (std::uint32_t lz = 0u; lz < nz; ++lz) {
        const std::uint32_t gz = startZ + lz;
        for (std::uint32_t lx = 0u; lx < nx; ++lx) {
            const std::uint32_t gx = startX + lx;
            const float h = terrain.Elevation + payload.LocalHeights[static_cast<std::size_t>(lz) * payload.ChunkSide + lx];
            vertsXYZ.push_back(static_cast<float>(gx) * terrain.Spacing * xf.Scale[0]);
            vertsXYZ.push_back(h * xf.Scale[1]);
            vertsXYZ.push_back(static_cast<float>(gz) * terrain.Spacing * xf.Scale[2]);
        }
    }

    const std::uint32_t srcQSide = payload.ChunkSide - 1u;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint32_t> triTags;
    indices.reserve(static_cast<std::size_t>(nx - 1u) * (nz - 1u) * 6u);
    triTags.reserve(static_cast<std::size_t>(nx - 1u) * (nz - 1u) * 2u);

    for (std::uint32_t lz = 0u; lz + 1u < nz; ++lz) {
        for (std::uint32_t lx = 0u; lx + 1u < nx; ++lx) {
            const std::size_t holeIdx = static_cast<std::size_t>(lz) * srcQSide + lx;
            if (holeIdx < payload.LocalHoles.size() && payload.LocalHoles[holeIdx] != 0u) {
                continue;
            }
            const std::uint32_t i00 = lz * nx + lx;
            const std::uint32_t i10 = i00 + 1u;
            const std::uint32_t i01 = i00 + nx;
            const std::uint32_t i11 = i01 + 1u;
            const std::uint32_t tagId = SamplePayloadQuadDominantLayer(terrain, payload, lx, lz).SurfaceTagId;

            indices.push_back(i00);
            indices.push_back(i01);
            indices.push_back(i10);
            indices.push_back(i10);
            indices.push_back(i01);
            indices.push_back(i11);
            triTags.push_back(tagId);
            triTags.push_back(tagId);
        }
    }

    if (indices.empty()) {
        return;
    }

    Kite::SDK::StaticMeshBodyDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    std::memcpy(desc.Position, xf.Position, sizeof(desc.Position));
    std::memcpy(desc.RotationWxyz, xf.Rotation, sizeof(desc.RotationWxyz));
    desc.VerticesXYZ = vertsXYZ.data();
    desc.VertexCount = nx * nz;
    desc.Indices = indices.data();
    desc.IndexCount = static_cast<std::uint32_t>(indices.size());
    desc.PerTriangleSurfaceTagIds = triTags.data();
    desc.TriangleTagCount = static_cast<std::uint32_t>(triTags.size());
    desc.ActiveEdgeCosThreshold = TerrainPhysics::kTerrainActiveEdgeCosThreshold;
    desc.Friction = terrain.Friction;
    desc.Restitution = terrain.Restitution;
    desc.UserData = terrain.EntityId;

    if (physics->CreateStaticMeshBody(physics->User, owner, terrain.SceneId, &desc, &chunk.PhysicsBodyId) ==
        Kite::SDK::PhysicsStatus::Ok && chunk.PhysicsBodyId != 0u) {
        chunk.PhysicsIsMesh = true;
        chunk.PhysicsHasHoles = false;
    } else {
        chunk.PhysicsBodyId = 0u;
    }
}

} // namespace

void TerrainPhysics::SyncChunkPhysicsBodies(const Kite::SDK::RuntimeServices* services,
                                            const Kite::SDK::PhysicsService* physics,
                                            std::uint64_t owner,
                                            NativeTerrain& terrain,
                                            bool forceAllChunks) {
    if (!terrain.Running || !physics || terrain.SceneId == 0u || terrain.EntityId == 0u || !terrain.Valid()) {
        return;
    }

    terrain.EnsureRuntimeStorage(false);
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    if (cxCount == 0u || czCount == 0u) {
        return;
    }

    Kite::SDK::Transform xf{};
    xf.Rotation[0] = 1.0f;
    xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
    if (services && services->GetTransform) {
        (void)services->GetTransform(services->User, owner, {terrain.SceneId, terrain.EntityId}, &xf);
    }

    if (!terrain.EnableStreaming && !terrain.DataPath.empty() && !terrain.HasUnbakedRuntimeEdits &&
        physics->StructSize >= sizeof(Kite::SDK::PhysicsService) && physics->CreateCookedStaticBody) {
        bool anyChunkPhysDirty = false;
        for (const auto& c : terrain.Chunks) {
            if ((c.DirtyFlags & 0x38u) != 0u) {
                anyChunkPhysDirty = true;
                break;
            }
        }
        if (terrain.CookedPhysicsBodyId != 0u && !forceAllChunks && !anyChunkPhysDirty) {
            return;
        }
        if (terrain.CookedPhysicsBodyId == 0u && forceAllChunks) {
            Kite::SDK::CookedStaticBodyDescPOD cookedDesc{};
            cookedDesc.StructSize = sizeof(cookedDesc);
            cookedDesc.Version = Kite::SDK::Version;
            cookedDesc.AuthoredRef = terrain.DataPath.c_str();
            cookedDesc.ShapeKindTag = "TerrainMesh";
            std::memcpy(cookedDesc.Position, xf.Position, sizeof(cookedDesc.Position));
            std::memcpy(cookedDesc.RotationWxyz, xf.Rotation, sizeof(cookedDesc.RotationWxyz));
            std::memcpy(cookedDesc.Scale, xf.Scale, sizeof(cookedDesc.Scale));
            cookedDesc.Friction = terrain.Friction;
            cookedDesc.Restitution = terrain.Restitution;
            cookedDesc.LayerIndex = 0u;
            cookedDesc.UserData = terrain.EntityId;
            std::uint64_t cookedId = 0u;
            if (physics->CreateCookedStaticBody(physics->User, owner, terrain.SceneId, &cookedDesc, &cookedId) ==
                    Kite::SDK::PhysicsStatus::Ok &&
                cookedId != 0u) {
                for (auto& c : terrain.Chunks) {
                    DestroyChunkBody(physics, owner, terrain.SceneId, c);
                    c.DirtyFlags &= ~0x38u;
                }
                terrain.CookedPhysicsBodyId = cookedId;
                return;
            }
        }
    }
    if (terrain.CookedPhysicsBodyId != 0u) {
        if (physics->DestroyPluginBody && terrain.SceneId != 0u) {
            (void)physics->DestroyPluginBody(physics->User, owner, terrain.SceneId, terrain.CookedPhysicsBodyId);
        }
        terrain.CookedPhysicsBodyId = 0u;
    }

    const bool axisAligned = IsAxisAlignedPositiveScale(xf);
    const std::uint32_t fallbackTagId = ComputeSurfaceTagId(terrain.SurfaceTag);
    std::vector<std::uint32_t> surfaceTagIds;
    surfaceTagIds.reserve(std::max<std::size_t>(1u, terrain.Layers.size()));
    if (terrain.Layers.empty()) {
        surfaceTagIds.push_back(fallbackTagId);
    } else {
        for (const auto& layer : terrain.Layers) {
            surfaceTagIds.push_back(
                layer.SurfaceTag.empty() ? fallbackTagId : ComputeSurfaceTagId(layer.SurfaceTag));
        }
    }

    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t quadStride = terrain.Width - 1u;

    std::vector<float> chunkHeights;
    std::vector<std::uint8_t> holeMask;
    std::vector<std::uint8_t> materialIndices;

    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t idx = cz * cxCount + cx;
            auto& chunk = terrain.Chunks[idx];
            const bool dirty = forceAllChunks ||
                               chunk.PhysicsBodyId == 0u ||
                               (chunk.DirtyFlags & 0x38u) != 0u;
            if (!dirty) {
                continue;
            }

            const std::uint32_t startX = cx * step;
            const std::uint32_t startZ = cz * step;
            const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
            const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
            const std::uint32_t nx = (endX >= startX) ? (endX - startX + 1u) : 0u;
            const std::uint32_t nz = (endZ >= startZ) ? (endZ - startZ + 1u) : 0u;

            if (!axisAligned || nx != nz || nx < 2u || !physics->CreateStaticHeightFieldBody) {
                CreateFallbackChunkMeshCollider(
                    physics, owner, terrain, xf, startX, endX, startZ, endZ, chunk);
                chunk.DirtyFlags &= ~0x38u;
                continue;
            }

            const std::uint32_t n = nx;
            const std::uint32_t quads = n - 1u;
            chunkHeights.resize(static_cast<std::size_t>(n) * n);
            holeMask.resize(static_cast<std::size_t>(quads) * quads);
            materialIndices.resize(static_cast<std::size_t>(quads) * quads);

            float minH = terrain.Elevation + terrain.Heights[static_cast<std::size_t>(startZ) * terrain.Width + startX];
            float maxH = minH;
            for (std::uint32_t lz = 0u; lz < n; ++lz) {
                const std::size_t srcRow = static_cast<std::size_t>(startZ + lz) * terrain.Width;
                const std::size_t dstRow = static_cast<std::size_t>(lz) * n;
                for (std::uint32_t lx = 0u; lx < n; ++lx) {
                    const float h = terrain.Elevation + terrain.Heights[srcRow + startX + lx];
                    chunkHeights[dstRow + lx] = h;
                    minH = std::min(minH, h);
                    maxH = std::max(maxH, h);
                }
            }

            bool anyHole = false;
            bool allHoles = true;
            for (std::uint32_t lz = 0u; lz < quads; ++lz) {
                const std::uint32_t qz = startZ + lz;
                for (std::uint32_t lx = 0u; lx < quads; ++lx) {
                    const std::uint32_t qx = startX + lx;
                    const std::size_t dstQ = static_cast<std::size_t>(lz) * quads + lx;
                    const std::size_t srcQ = static_cast<std::size_t>(qz) * quadStride + qx;
                    const std::uint8_t isHole = (!terrain.HoleQuads.empty() && srcQ < terrain.HoleQuads.size() &&
                                                 terrain.HoleQuads[srcQ] != 0u) ? 1u : 0u;
                    holeMask[dstQ] = isHole;
                    if (isHole != 0u) {
                        anyHole = true;
                    } else {
                        allHoles = false;
                    }
                    const std::uint32_t domLayer = SampleQuadDominantLayer(terrain, qx, qz).LayerIndex;
                    materialIndices[dstQ] = static_cast<std::uint8_t>(
                        std::min<std::uint32_t>(domLayer, static_cast<std::uint32_t>(surfaceTagIds.size() - 1u)));
                }
            }

            if (allHoles) {
                DestroyChunkBody(physics, owner, terrain.SceneId, chunk);
                chunk.DirtyFlags &= ~0x38u;
                continue;
            }

            Kite::SDK::StaticHeightFieldBodyDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.Position[0] = xf.Position[0] + static_cast<float>(startX) * terrain.Spacing * xf.Scale[0];
            desc.Position[1] = xf.Position[1];
            desc.Position[2] = xf.Position[2] + static_cast<float>(startZ) * terrain.Spacing * xf.Scale[2];
            desc.Scale[0] = terrain.Spacing * xf.Scale[0];
            desc.Scale[1] = xf.Scale[1];
            desc.Scale[2] = terrain.Spacing * xf.Scale[2];
            desc.SampleCount = n;
            const bool allowDeformHeadroom =
                terrain.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap ||
                terrain.ClipmapConfig.Enabled;
            desc.MinHeight = std::min(terrain.MinHeight, minH - (allowDeformHeadroom ? 24.0f : 1.0f));
            desc.MaxHeight = std::max(terrain.MaxHeight, maxH + (allowDeformHeadroom ? 12.0f : 1.0f));
            desc.ActiveEdgeCosThreshold = kTerrainActiveEdgeCosThreshold;
            desc.Heights = chunkHeights.data();
            desc.HeightSampleCount = static_cast<std::uint32_t>(chunkHeights.size());
            desc.HoleMask = anyHole ? holeMask.data() : nullptr;
            desc.HoleQuadCount = anyHole ? static_cast<std::uint32_t>(holeMask.size()) : 0u;
            desc.MaterialIndices = materialIndices.data();
            desc.MaterialQuadCount = static_cast<std::uint32_t>(materialIndices.size());
            desc.SurfaceTagIds = surfaceTagIds.data();
            desc.SurfaceTagCount = static_cast<std::uint32_t>(surfaceTagIds.size());
            desc.Friction = terrain.Friction;
            desc.Restitution = terrain.Restitution;
            desc.UserData = terrain.EntityId;

            if (!anyHole && !chunk.PhysicsHasHoles && !chunk.PhysicsIsMesh &&
                chunk.PhysicsBodyId != 0u && physics->UpdateStaticHeightFieldRegion) {
                if (physics->UpdateStaticHeightFieldRegion(
                        physics->User, owner, terrain.SceneId, chunk.PhysicsBodyId, &desc, 0u, 0u, n, n) ==
                    Kite::SDK::PhysicsStatus::Ok) {
                    chunk.DirtyFlags &= ~0x38u;
                    continue;
                }
            }

            DestroyChunkBody(physics, owner, terrain.SceneId, chunk);
            if (physics->CreateStaticHeightFieldBody(
                    physics->User, owner, terrain.SceneId, &desc, &chunk.PhysicsBodyId) ==
                Kite::SDK::PhysicsStatus::Ok && chunk.PhysicsBodyId != 0u) {
                chunk.PhysicsIsMesh = false;
                chunk.PhysicsHasHoles = anyHole;
            } else {
                chunk.PhysicsBodyId = 0u;
            }
            chunk.DirtyFlags &= ~0x38u;
        }
    }
}

void TerrainPhysics::SyncSingleChunkPhysicsBodyFromPayload(const Kite::SDK::RuntimeServices* services,
                                                          const Kite::SDK::PhysicsService* physics,
                                                          std::uint64_t owner,
                                                          NativeTerrain& terrain,
                                                          const StreamedChunkPayload& payload) {
    if (!terrain.Running || !physics || terrain.SceneId == 0u || terrain.EntityId == 0u ||
        payload.ChunkIndex >= terrain.Chunks.size() || payload.ChunkSide < 2u ||
        payload.LocalHeights.size() != static_cast<std::size_t>(payload.ChunkSide) * payload.ChunkSide) {
        return;
    }

    auto& chunk = terrain.Chunks[payload.ChunkIndex];
    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t startX = payload.ChunkX * step;
    const std::uint32_t startZ = payload.ChunkZ * step;
    const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
    const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
    const std::uint32_t nx = (endX >= startX) ? (endX - startX + 1u) : 0u;
    const std::uint32_t nz = (endZ >= startZ) ? (endZ - startZ + 1u) : 0u;
    if (nx < 2u || nz < 2u) {
        return;
    }

    Kite::SDK::Transform xf{};
    xf.Rotation[0] = 1.0f;
    xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
    if (services && services->GetTransform) {
        (void)services->GetTransform(services->User, owner, {terrain.SceneId, terrain.EntityId}, &xf);
    }

    // Streamed edge-chunk / scaled / rotated fallback to exact per-triangle MeshShape.
    if (!IsAxisAlignedPositiveScale(xf) || nx != nz || !physics->CreateStaticHeightFieldBody) {
        CreateFallbackPayloadMeshCollider(
            physics, owner, terrain, xf, startX, endX, startZ, endZ, payload, chunk);
        chunk.DirtyFlags &= ~0x38u;
        return;
    }

    const std::uint32_t fallbackTagId = ComputeSurfaceTagId(terrain.SurfaceTag);
    std::vector<std::uint32_t> surfaceTagIds;
    surfaceTagIds.reserve(std::max<std::size_t>(1u, terrain.Layers.size()));
    if (terrain.Layers.empty()) {
        surfaceTagIds.push_back(fallbackTagId);
    } else {
        for (const auto& layer : terrain.Layers) {
            surfaceTagIds.push_back(
                layer.SurfaceTag.empty() ? fallbackTagId : ComputeSurfaceTagId(layer.SurfaceTag));
        }
    }

    const std::uint32_t n = nx;
    const std::uint32_t quads = n - 1u;
    std::vector<float> chunkHeights(static_cast<std::size_t>(n) * n);
    std::vector<std::uint8_t> holeMask(static_cast<std::size_t>(quads) * quads, 0u);
    float minH = terrain.Elevation + payload.LocalHeights[0];
    float maxH = minH;
    for (std::uint32_t lz = 0u; lz < n; ++lz) {
        for (std::uint32_t lx = 0u; lx < n; ++lx) {
            const float h = terrain.Elevation + payload.LocalHeights[static_cast<std::size_t>(lz) * payload.ChunkSide + lx];
            chunkHeights[static_cast<std::size_t>(lz) * n + lx] = h;
            minH = std::min(minH, h);
            maxH = std::max(maxH, h);
        }
    }

    bool anyHole = false;
    bool allHoles = true;
    const std::uint32_t srcQSide = payload.ChunkSide - 1u;
    std::vector<std::uint8_t> matIndices(static_cast<std::size_t>(quads) * quads, 0u);
    for (std::uint32_t lz = 0u; lz < quads; ++lz) {
        for (std::uint32_t lx = 0u; lx < quads; ++lx) {
            const std::size_t dstQ = static_cast<std::size_t>(lz) * quads + lx;
            const std::size_t srcQ = static_cast<std::size_t>(lz) * srcQSide + lx;
            const std::uint8_t hFlag = (srcQ < payload.LocalHoles.size() && payload.LocalHoles[srcQ] != 0u) ? 1u : 0u;
            holeMask[dstQ] = hFlag;
            if (hFlag != 0u) anyHole = true;
            else allHoles = false;
            const std::uint32_t domLayer = SamplePayloadQuadDominantLayer(terrain, payload, lx, lz).LayerIndex;
            matIndices[dstQ] = static_cast<std::uint8_t>(
                std::min<std::uint32_t>(domLayer, static_cast<std::uint32_t>(surfaceTagIds.size() - 1u)));
        }
    }
    if (allHoles) {
        DestroyChunkBody(physics, owner, terrain.SceneId, chunk);
        return;
    }

    Kite::SDK::StaticHeightFieldBodyDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    desc.Position[0] = xf.Position[0] + static_cast<float>(startX) * terrain.Spacing * xf.Scale[0];
    desc.Position[1] = xf.Position[1];
    desc.Position[2] = xf.Position[2] + static_cast<float>(startZ) * terrain.Spacing * xf.Scale[2];
    desc.Scale[0] = terrain.Spacing * xf.Scale[0];
    desc.Scale[1] = xf.Scale[1];
    desc.Scale[2] = terrain.Spacing * xf.Scale[2];
    desc.SampleCount = n;
    const bool allowDeformHeadroom =
        terrain.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap ||
        terrain.ClipmapConfig.Enabled;
    desc.MinHeight = std::min(terrain.MinHeight, minH - (allowDeformHeadroom ? 24.0f : 1.0f));
    desc.MaxHeight = std::max(terrain.MaxHeight, maxH + (allowDeformHeadroom ? 12.0f : 1.0f));
    desc.ActiveEdgeCosThreshold = kTerrainActiveEdgeCosThreshold;
    desc.Heights = chunkHeights.data();
    desc.HeightSampleCount = static_cast<std::uint32_t>(chunkHeights.size());
    desc.HoleMask = anyHole ? holeMask.data() : nullptr;
    desc.HoleQuadCount = anyHole ? static_cast<std::uint32_t>(holeMask.size()) : 0u;
    desc.MaterialIndices = matIndices.data();
    desc.MaterialQuadCount = static_cast<std::uint32_t>(matIndices.size());
    desc.SurfaceTagIds = surfaceTagIds.data();
    desc.SurfaceTagCount = static_cast<std::uint32_t>(surfaceTagIds.size());
    desc.Friction = terrain.Friction;
    desc.Restitution = terrain.Restitution;
    desc.UserData = terrain.EntityId;

    DestroyChunkBody(physics, owner, terrain.SceneId, chunk);
    if (physics->CreateStaticHeightFieldBody(
            physics->User, owner, terrain.SceneId, &desc, &chunk.PhysicsBodyId) ==
        Kite::SDK::PhysicsStatus::Ok && chunk.PhysicsBodyId != 0u) {
        chunk.PhysicsIsMesh = false;
        chunk.PhysicsHasHoles = anyHole;
    } else {
        chunk.PhysicsBodyId = 0u;
    }
    chunk.DirtyFlags &= ~0x38u;
}

void TerrainPhysics::SyncSingleChunkPhysicsBodyFromPayload(const Kite::SDK::RuntimeServices* services,
                                                          const Kite::SDK::PhysicsService* physics,
                                                          std::uint64_t owner,
                                                          NativeTerrain& terrain,
                                                          std::uint32_t chunkIdx,
                                                          std::uint32_t chunkX,
                                                          std::uint32_t chunkZ,
                                                          std::uint32_t chunkSide,
                                                          const std::vector<float>& localHeights,
                                                          const std::vector<std::uint8_t>& localHoles) {
    StreamedChunkPayload payload{};
    payload.ChunkIndex = chunkIdx;
    payload.ChunkX = chunkX;
    payload.ChunkZ = chunkZ;
    payload.ChunkSide = chunkSide;
    payload.SplatResolution = terrain.SplatResolutionPerChunk;
    payload.Spacing = terrain.Spacing;
    payload.Elevation = terrain.Elevation;
    payload.LocalHeights = localHeights;
    payload.LocalHoles = localHoles;
    SyncSingleChunkPhysicsBodyFromPayload(services, physics, owner, terrain, payload);
}

void TerrainPhysics::DestroySingleChunkPhysicsBody(const Kite::SDK::PhysicsService* physics,
                                                   std::uint64_t owner,
                                                   NativeTerrain& terrain,
                                                   std::uint32_t chunkIdx) noexcept {
    if (chunkIdx < terrain.Chunks.size()) {
        DestroyChunkBody(physics, owner, terrain.SceneId, terrain.Chunks[chunkIdx]);
    }
}

void TerrainPhysics::DestroyPhysicsHandles(const Kite::SDK::PhysicsService* physics,
                                           std::uint64_t owner,
                                           NativeTerrain& terrain) {
    if (terrain.CookedPhysicsBodyId != 0u && physics && physics->DestroyPluginBody && terrain.SceneId != 0u) {
        (void)physics->DestroyPluginBody(physics->User, owner, terrain.SceneId, terrain.CookedPhysicsBodyId);
    }
    terrain.CookedPhysicsBodyId = 0u;
    for (auto& chunk : terrain.Chunks) {
        DestroyChunkBody(physics, owner, terrain.SceneId, chunk);
    }
}

bool TerrainPhysics::PatchChunkSubRectAsync(const Kite::SDK::RuntimeServices* services,
                                            const Kite::SDK::PhysicsService* physics,
                                            std::uint64_t owner,
                                            NativeTerrain& terrain,
                                            const TerrainWorldGrid* worldGrid,
                                            const TerrainChunkPatchRect& rect,
                                            TerrainDeformDeltaFn sampleDeformFn,
                                            void* sampleDeformUser) {
    if (!terrain.Running || !physics || terrain.SceneId == 0u || terrain.EntityId == 0u ||
        rect.ChunkIndex >= terrain.Chunks.size() || rect.SizeLocalX == 0u || rect.SizeLocalZ == 0u) {
        return false;
    }
    const auto& chunk = terrain.Chunks[rect.ChunkIndex];
    if (chunk.PhysicsBodyId == 0u || chunk.PhysicsIsMesh || chunk.PhysicsHasHoles) {
        return false;
    }

    const std::uint32_t cxCount = terrain.ChunksX();
    if (cxCount == 0u) return false;
    const std::uint32_t cx = rect.ChunkIndex % cxCount;
    const std::uint32_t cz = rect.ChunkIndex / cxCount;
    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t startX = cx * step;
    const std::uint32_t startZ = cz * step;
    const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
    const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
    const std::uint32_t nx = (endX >= startX) ? (endX - startX + 1u) : 0u;
    const std::uint32_t nz = (endZ >= startZ) ? (endZ - startZ + 1u) : 0u;
    if (nx != nz || nx < 2u) {
        return false;
    }

    Kite::SDK::Transform xf{};
    xf.Rotation[0] = 1.0f;
    xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
    if (services && services->GetTransform) {
        (void)services->GetTransform(services->User, owner, { terrain.SceneId, terrain.EntityId }, &xf);
    }
    if (!IsAxisAlignedPositiveScale(xf)) {
        return false;
    }

    const std::uint32_t n = nx;
    const float invScaleY = 1.0f / std::max(1e-4f, xf.Scale[1]);
    const std::size_t expectedVerts = static_cast<std::size_t>(terrain.Width) * terrain.Depth;
    const bool hasFlatHeights = (terrain.Heights.size() == expectedVerts);
    const bool useGrid = (!hasFlatHeights && worldGrid != nullptr);
    if (!hasFlatHeights && !useGrid) {
        return false;
    }

    std::vector<float> chunkHeights(static_cast<std::size_t>(n) * n, 0.0f);
    float minH = 1e30f;
    float maxH = -1e30f;
    for (std::uint32_t lz = 0u; lz < n; ++lz) {
        const std::uint32_t gz = startZ + lz;
        const double worldZ = static_cast<double>(xf.Position[2]) +
                              static_cast<double>(gz) * terrain.Spacing * xf.Scale[2];
        const std::size_t srcRow = static_cast<std::size_t>(gz) * terrain.Width;
        const std::size_t dstRow = static_cast<std::size_t>(lz) * n;
        for (std::uint32_t lx = 0u; lx < n; ++lx) {
            const std::uint32_t gx = startX + lx;
            const double worldX = static_cast<double>(xf.Position[0]) +
                                  static_cast<double>(gx) * terrain.Spacing * xf.Scale[0];
            float baseH = terrain.Elevation;
            if (hasFlatHeights) {
                baseH += terrain.Heights[srcRow + gx];
            } else {
                baseH += worldGrid->EvaluateProceduralHeightD(worldX, worldZ);
            }
            const float delta = sampleDeformFn
                ? sampleDeformFn(sampleDeformUser, terrain.SceneId, worldX, worldZ)
                : 0.0f;
            const float h = baseH + delta * invScaleY;
            chunkHeights[dstRow + lx] = h;
            minH = std::min(minH, h);
            maxH = std::max(maxH, h);
        }
    }

    Kite::SDK::StaticHeightFieldBodyDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    desc.Position[0] = xf.Position[0] + static_cast<float>(startX) * terrain.Spacing * xf.Scale[0];
    desc.Position[1] = xf.Position[1];
    desc.Position[2] = xf.Position[2] + static_cast<float>(startZ) * terrain.Spacing * xf.Scale[2];
    desc.Scale[0] = terrain.Spacing * xf.Scale[0];
    desc.Scale[1] = xf.Scale[1];
    desc.Scale[2] = terrain.Spacing * xf.Scale[2];
    desc.SampleCount = n;
    desc.MinHeight = std::min(terrain.MinHeight, minH - 24.0f);
    desc.MaxHeight = std::max(terrain.MaxHeight, maxH + 12.0f);
    desc.ActiveEdgeCosThreshold = kTerrainActiveEdgeCosThreshold;
    desc.Heights = chunkHeights.data();
    desc.HeightSampleCount = static_cast<std::uint32_t>(chunkHeights.size());
    desc.Friction = terrain.Friction;
    desc.Restitution = terrain.Restitution;
    desc.UserData = terrain.EntityId;

    const std::uint32_t sx = std::min(rect.StartLocalX, n - 1u);
    const std::uint32_t sz = std::min(rect.StartLocalZ, n - 1u);
    const std::uint32_t wx = std::clamp(rect.SizeLocalX, 1u, n - sx);
    const std::uint32_t wz = std::clamp(rect.SizeLocalZ, 1u, n - sz);

    if (physics->StructSize >= sizeof(Kite::SDK::PhysicsService) && physics->QueueAsyncStaticHeightFieldRegion) {
        return physics->QueueAsyncStaticHeightFieldRegion(
                   physics->User, owner, terrain.SceneId, chunk.PhysicsBodyId, &desc, sx, sz, wx, wz) ==
               Kite::SDK::PhysicsStatus::Ok;
    }
    if (physics->UpdateStaticHeightFieldRegion) {
        return physics->UpdateStaticHeightFieldRegion(
                   physics->User, owner, terrain.SceneId, chunk.PhysicsBodyId, &desc, sx, sz, wx, wz) ==
               Kite::SDK::PhysicsStatus::Ok;
    }
    return false;
}

void CreateFallbackPayloadMeshCollider(const Kite::SDK::PhysicsService* physics,
                                              std::uint64_t owner,
                                              const NativeTerrain& terrain,
                                              const Kite::SDK::Transform& xf,
                                              std::uint32_t startX,
                                              std::uint32_t endX,
                                              std::uint32_t startZ,
                                              std::uint32_t endZ,
                                              const StreamedChunkPayload& payload,
                                              TerrainChunkRuntimeState& chunk) {
    DestroyChunkBody(physics, owner, terrain.SceneId, chunk);
    if (!physics || !physics->CreateStaticMeshBody || endX <= startX || endZ <= startZ ||
        payload.ChunkSide < 2u || payload.LocalHeights.size() != static_cast<std::size_t>(payload.ChunkSide) * payload.ChunkSide) {
        return;
    }

    const std::uint32_t nx = (endX - startX) + 1u;
    const std::uint32_t nz = (endZ - startZ) + 1u;
    std::vector<float> vertsXYZ;
    vertsXYZ.reserve(static_cast<std::size_t>(nx) * nz * 3u);

    for (std::uint32_t lz = 0u; lz < nz; ++lz) {
        const std::uint32_t gz = startZ + lz;
        for (std::uint32_t lx = 0u; lx < nx; ++lx) {
            const std::uint32_t gx = startX + lx;
            const float h = terrain.Elevation + payload.LocalHeights[static_cast<std::size_t>(lz) * payload.ChunkSide + lx];
            vertsXYZ.push_back(static_cast<float>(gx) * terrain.Spacing * xf.Scale[0]);
            vertsXYZ.push_back(h * xf.Scale[1]);
            vertsXYZ.push_back(static_cast<float>(gz) * terrain.Spacing * xf.Scale[2]);
        }
    }

    const std::uint32_t srcQSide = payload.ChunkSide - 1u;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint32_t> triTags;
    indices.reserve(static_cast<std::size_t>(nx - 1u) * (nz - 1u) * 6u);
    triTags.reserve(static_cast<std::size_t>(nx - 1u) * (nz - 1u) * 2u);

    for (std::uint32_t lz = 0u; lz + 1u < nz; ++lz) {
        for (std::uint32_t lx = 0u; lx + 1u < nx; ++lx) {
            const std::size_t holeIdx = static_cast<std::size_t>(lz) * srcQSide + lx;
            if (holeIdx < payload.LocalHoles.size() && payload.LocalHoles[holeIdx] != 0u) {
                continue;
            }
            const std::uint32_t i00 = lz * nx + lx;
            const std::uint32_t i10 = i00 + 1u;
            const std::uint32_t i01 = i00 + nx;
            const std::uint32_t i11 = i01 + 1u;
            const std::uint32_t tagId = SamplePayloadQuadDominantLayer(terrain, payload, lx, lz).SurfaceTagId;

            indices.push_back(i00);
            indices.push_back(i01);
            indices.push_back(i10);
            indices.push_back(i10);
            indices.push_back(i01);
            indices.push_back(i11);
            triTags.push_back(tagId);
            triTags.push_back(tagId);
        }
    }

    if (indices.empty()) {
        return;
    }

    Kite::SDK::StaticMeshBodyDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    std::memcpy(desc.Position, xf.Position, sizeof(desc.Position));
    std::memcpy(desc.RotationWxyz, xf.Rotation, sizeof(desc.RotationWxyz));
    desc.VerticesXYZ = vertsXYZ.data();
    desc.VertexCount = nx * nz;
    desc.Indices = indices.data();
    desc.IndexCount = static_cast<std::uint32_t>(indices.size());
    desc.PerTriangleSurfaceTagIds = triTags.data();
    desc.TriangleTagCount = static_cast<std::uint32_t>(triTags.size());
    desc.ActiveEdgeCosThreshold = TerrainPhysics::kTerrainActiveEdgeCosThreshold;
    desc.Friction = terrain.Friction;
    desc.Restitution = terrain.Restitution;
    desc.UserData = terrain.EntityId;

    if (physics->CreateStaticMeshBody(physics->User, owner, terrain.SceneId, &desc, &chunk.PhysicsBodyId) ==
        Kite::SDK::PhysicsStatus::Ok && chunk.PhysicsBodyId != 0u) {
        chunk.PhysicsIsMesh = true;
        chunk.PhysicsHasHoles = false;
    } else {
        chunk.PhysicsBodyId = 0u;
    }
}

} // namespace KiteTerrain
