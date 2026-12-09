#include "TerrainRuntimeInternal.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace KiteTerrain::detail {

namespace {

bool SampleSceneTerrainSurfaceD(std::uint64_t sceneId,
                                double worldX,
                                double worldZ,
                                Kite::SDK::Contracts::TerrainSurfaceSampleV1& outSample) {
    auto& st = RuntimeState();
    outSample = {};
    outSample.StructSize = sizeof(outSample);
    outSample.Version = Kite::SDK::Version;
    if (!st.Services || !st.Services->GetTransform || sceneId == 0u) return false;

    double worldOriginD[3]{0.0, 0.0, 0.0};
    bool hasOrigin = false;
    if (st.WorldQueryService && st.WorldQueryService->GetWorldOriginD &&
        st.WorldQueryService->StructSize >= sizeof(Kite::SDK::WorldQueryService)) {
        hasOrigin = (st.WorldQueryService->GetWorldOriginD(
            st.WorldQueryService->User, st.Owner, sceneId, worldOriginD) == Kite::SDK::WorldQueryStatus::Ok);
    }

    struct Candidate {
        Kite::SDK::EntityRef Entity{};
        Data* Instance = nullptr;
        const KiteTerrain::TerrainStreamPager* Pager = nullptr;
        const KiteTerrain::TerrainWorldGrid* Grid = nullptr;
    };
    std::vector<Candidate> candidates;
    {
        std::lock_guard<std::mutex> lock(st.InstancesMutex);
        for (const auto& entry : st.TrackedInstances) {
            if (entry.Entity.Scene == sceneId && entry.Instance && entry.Instance->Valid()) {
                candidates.push_back(Candidate{
                    entry.Entity,
                    entry.Instance,
                    FindStreamPager(entry.Instance),
                    FindWorldGrid(entry.Instance)
                });
            }
        }
    }

    for (const auto& c : candidates) {
        Kite::SDK::Transform xf{{0.f, 0.f, 0.f}, {1.f, 0.f, 0.f, 0.f}, {1.f, 1.f, 1.f}};
        if (!st.Services->GetTransform(st.Services->User, st.Owner, c.Entity, &xf)) continue;
        // GetTransform already returns world-space Translation (not rebased by WorldOriginFrame::OriginD).
        const double originForEnt[3]{
            static_cast<double>(xf.Position[0]),
            static_cast<double>(xf.Position[1]),
            static_cast<double>(xf.Position[2])
        };
        (void)hasOrigin;
        (void)worldOriginD;
        Kite::SDK::Contracts::TerrainSurfaceSampleV1 sample{};
        if (KiteTerrain::SampleTerrainSurfaceAtWorldXZWithFallback(
                *c.Instance, xf, originForEnt, worldX, worldZ, c.Pager, c.Grid, sample)) {
            sample.Height += st.DeformCoupling.SampleDeformDeltaAtD(sceneId, worldX, worldZ);
            outSample = sample;
            return true;
        }
    }
    return false;
}

void FillWorldTerrainSamplePOD(const Kite::SDK::Contracts::TerrainSurfaceSampleV1& s,
                               Kite::SDK::WorldTerrainSamplePOD& out) noexcept {
    out.Valid = s.Found;
    out.IsHole = s.IsHole;
    out.Height = s.Height;
    out.Normal[0] = s.Normal[0];
    out.Normal[1] = s.Normal[1];
    out.Normal[2] = s.Normal[2];
    out.SurfaceTagId = s.DominantSurfaceTagId;
    out.DominantLayerIndex = s.LayerIndices[0];
}

} // namespace

bool WorldQuerySampleTerrain(void*,
                             std::uint64_t sceneId,
                             float worldX,
                             float worldZ,
                             Kite::SDK::WorldTerrainSamplePOD* outSample) {
    if (!outSample) return false;
    *outSample = {};
    outSample->StructSize = sizeof(*outSample);
    outSample->Version = Kite::SDK::Version;
    Kite::SDK::Contracts::TerrainSurfaceSampleV1 s{};
    if (!SampleSceneTerrainSurfaceD(sceneId, static_cast<double>(worldX), static_cast<double>(worldZ), s)) {
        return false;
    }
    FillWorldTerrainSamplePOD(s, *outSample);
    return true;
}

bool WorldQuerySampleTerrainD(void*,
                              std::uint64_t sceneId,
                              double worldX,
                              double worldZ,
                              Kite::SDK::WorldTerrainSamplePOD* outSample) {
    if (!outSample) return false;
    *outSample = {};
    outSample->StructSize = sizeof(*outSample);
    outSample->Version = Kite::SDK::Version;
    Kite::SDK::Contracts::TerrainSurfaceSampleV1 s{};
    if (!SampleSceneTerrainSurfaceD(sceneId, worldX, worldZ, s)) {
        return false;
    }
    FillWorldTerrainSamplePOD(s, *outSample);
    return true;
}

bool PluginBusSampleSurface(void*,
                            std::uint64_t sceneId,
                            float worldX,
                            float worldZ,
                            Kite::SDK::Contracts::TerrainSurfaceSampleV1* outSample) {
    if (!outSample) return false;
    return SampleSceneTerrainSurfaceD(sceneId, static_cast<double>(worldX), static_cast<double>(worldZ), *outSample);
}

bool PluginBusSampleFlowmap(void*,
                            std::uint64_t sceneId,
                            float worldX,
                            float worldZ,
                            Kite::SDK::Contracts::TerrainFlowmapSampleV1* outSample) {
    auto& st = RuntimeState();
    if (!outSample) return false;
    *outSample = {};
    outSample->StructSize = sizeof(*outSample);
    outSample->Version = Kite::SDK::Version;
    if (!st.Services || !st.Services->GetTransform || sceneId == 0u) return false;

    std::lock_guard<std::mutex> lock(st.InstancesMutex);
    for (const auto& entry : st.TrackedInstances) {
        if (entry.Entity.Scene != sceneId || !entry.Instance || !entry.Instance->Valid()) continue;
        const Data& tData = *entry.Instance;
        Kite::SDK::Transform xf{{0.f, 0.f, 0.f}, {1.f, 0.f, 0.f, 0.f}, {1.f, 1.f, 1.f}};
        (void)st.Services->GetTransform(st.Services->User, st.Owner, entry.Entity, &xf);
        const float lx = worldX - xf.Position[0];
        const float lz = worldZ - xf.Position[2];
        const float maxW = float(tData.Width > 1u ? tData.Width - 1u : 0u) * tData.Spacing;
        const float maxD = float(tData.Depth > 1u ? tData.Depth - 1u : 0u) * tData.Spacing;
        if (lx < 0.0f || lz < 0.0f || lx > maxW || lz > maxD) continue;
        const std::uint32_t gx = std::min<std::uint32_t>(tData.Width - 1u, static_cast<std::uint32_t>(std::lround(lx / std::max(0.01f, tData.Spacing))));
        const std::uint32_t gz = std::min<std::uint32_t>(tData.Depth - 1u, static_cast<std::uint32_t>(std::lround(lz / std::max(0.01f, tData.Spacing))));
        const std::size_t idx = std::size_t(gz) * tData.Width + gx;
        outSample->Found = 1u;
        if (idx < tData.ErosionFlowMask.size()) {
            outSample->FlowWeight = static_cast<float>(tData.ErosionFlowMask[idx]) / 255.0f;
        }
        if (idx < tData.ErosionDepositionMask.size()) {
            outSample->DepositionWeight = static_cast<float>(tData.ErosionDepositionMask[idx]) / 255.0f;
        }
        return true;
    }
    return false;
}

void EmitWalkableGeometry(void*,
                          std::uint64_t sceneId,
                          const float* clipMin3,
                          const float* clipMax3,
                          Kite::SDK::NavWalkableEmitFn emit,
                          void* emitUser) {
    auto& st = RuntimeState();
    if (!emit || !st.Services || sceneId == 0u) return;
    struct Snapshot {
        Kite::SDK::EntityRef Entity{};
        Data TerrainData{};
        std::vector<KiteTerrain::StreamedChunkPayload> ResidentChunks;
    };
    std::vector<Snapshot> sceneTerrains;
    {
        std::lock_guard<std::mutex> lock(st.InstancesMutex);
        for (const auto& entry : st.TrackedInstances) {
            if (entry.Entity.Scene == sceneId && entry.Instance && entry.Instance->Valid()) {
                Snapshot s{};
                s.Entity = entry.Entity;
                if (entry.Instance->EnableStreaming) {
                    s.TerrainData.Width = entry.Instance->Width;
                    s.TerrainData.Depth = entry.Instance->Depth;
                    s.TerrainData.ChunkSize = entry.Instance->ChunkSize;
                    s.TerrainData.SplatResolutionPerChunk = entry.Instance->SplatResolutionPerChunk;
                    s.TerrainData.Spacing = entry.Instance->Spacing;
                    s.TerrainData.Elevation = entry.Instance->Elevation;
                    s.TerrainData.SurfaceTag = entry.Instance->SurfaceTag;
                    s.TerrainData.Layers = entry.Instance->Layers;
                    s.TerrainData.EnableStreaming = true;
                    if (const auto* pager = FindStreamPager(entry.Instance)) {
                        const std::uint32_t total = entry.Instance->ChunkCount();
                        for (std::uint32_t ci = 0u; ci < total; ++ci) {
                            if (const auto* slot = pager->GetChunkSlot(ci);
                                slot && slot->State == KiteTerrain::ChunkResidencyState::Resident) {
                                s.ResidentChunks.push_back(slot->Payload);
                            }
                        }
                    }
                } else {
                    s.TerrainData = *entry.Instance;
                }
                sceneTerrains.push_back(std::move(s));
            }
        }
    }

    const bool hasClip = clipMin3 && clipMax3;
    std::vector<float> verticesXYZ;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint32_t> triSurfaceTags;
    for (const auto& item : sceneTerrains) {
        const Data& data = item.TerrainData;
        Kite::SDK::Transform t{{0.f, 0.f, 0.f}, {1.f, 0.f, 0.f, 0.f}, {1.f, 1.f, 1.f}};
        (void)st.Services->GetTransform(st.Services->User, st.Owner, item.Entity, &t);
        const std::uint32_t w = data.Width;
        const std::uint32_t d = data.Depth;
        const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;

        if (data.EnableStreaming) {
            for (const auto& chunkPayload : item.ResidentChunks) {
                const std::uint32_t startX = chunkPayload.ChunkX * step;
                const std::uint32_t startZ = chunkPayload.ChunkZ * step;
                const std::uint32_t endX = std::min(startX + step, w - 1u);
                const std::uint32_t endZ = std::min(startZ + step, d - 1u);
                if (endX <= startX || endZ <= startZ || chunkPayload.LocalHeights.empty()) continue;
                const std::uint32_t nx = (endX - startX) + 1u;
                const std::uint32_t nz = (endZ - startZ) + 1u;
                const std::uint32_t side = chunkPayload.ChunkSide;
                verticesXYZ.resize(std::size_t(nx) * nz * 3u);
                float chunkMin[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
                float chunkMax[3]{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
                for (std::uint32_t lz = 0u; lz < nz; ++lz) {
                    const std::uint32_t gz = startZ + lz;
                    for (std::uint32_t lx = 0u; lx < nx; ++lx) {
                        const std::uint32_t gx = startX + lx;
                        const float h = chunkPayload.LocalHeights[std::size_t(lz) * side + lx];
                        const float localPt[3]{gx * data.Spacing, data.Elevation + h, gz * data.Spacing};
                        float worldPt[3]{};
                        TransformPoint(t, localPt, worldPt);
                        const std::size_t vIdx = (std::size_t(lz) * nx + lx) * 3u;
                        verticesXYZ[vIdx + 0u] = worldPt[0];
                        verticesXYZ[vIdx + 1u] = worldPt[1];
                        verticesXYZ[vIdx + 2u] = worldPt[2];
                        for (int a = 0; a < 3; ++a) {
                            chunkMin[a] = std::min(chunkMin[a], worldPt[a]);
                            chunkMax[a] = std::max(chunkMax[a], worldPt[a]);
                        }
                    }
                }
                if (hasClip && (chunkMax[0] < clipMin3[0] || chunkMin[0] > clipMax3[0] ||
                                chunkMax[1] < clipMin3[1] || chunkMin[1] > clipMax3[1] ||
                                chunkMax[2] < clipMin3[2] || chunkMin[2] > clipMax3[2])) {
                    continue;
                }
                indices.clear();
                triSurfaceTags.clear();
                const std::uint32_t qSide = side - 1u;
                for (std::uint32_t lz = 0u; lz + 1u < nz; ++lz) {
                    for (std::uint32_t lx = 0u; lx + 1u < nx; ++lx) {
                        const std::size_t hIdx = std::size_t(lz) * qSide + lx;
                        if (hIdx < chunkPayload.LocalHoles.size() && chunkPayload.LocalHoles[hIdx] != 0u) continue;
                        const std::uint32_t tagId = KiteTerrain::SamplePayloadQuadDominantLayer(data, chunkPayload, lx, lz).SurfaceTagId;
                        const std::uint32_t i00 = lz * nx + lx, i10 = i00 + 1u, i01 = i00 + nx, i11 = i01 + 1u;
                        indices.push_back(i00); indices.push_back(i01); indices.push_back(i10);
                        indices.push_back(i10); indices.push_back(i01); indices.push_back(i11);
                        triSurfaceTags.push_back(tagId);
                        triSurfaceTags.push_back(tagId);
                    }
                }
                if (indices.empty()) continue;
                Kite::SDK::NavTriangleChunkPOD chunk{};
                chunk.StructSize = sizeof(chunk);
                chunk.Version = Kite::SDK::Version;
                chunk.VerticesXYZ = verticesXYZ.data();
                chunk.VertexCount = static_cast<std::uint32_t>(nx * nz);
                chunk.Indices = indices.data();
                chunk.IndexCount = static_cast<std::uint32_t>(indices.size());
                chunk.PerTriangleSurfaceTags = triSurfaceTags.data();
                chunk.TriangleCount = static_cast<std::uint32_t>(triSurfaceTags.size());
                emit(emitUser, &chunk);
            }
            continue;
        }
        if (data.Heights.empty()) continue;

        const std::uint32_t cxCount = data.ChunksX();
        const std::uint32_t czCount = data.ChunksZ();
        const std::uint32_t quadStride = (w > 1u) ? (w - 1u) : 1u;
        for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
            for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
                const std::uint32_t startX = cx * step, startZ = cz * step;
                const std::uint32_t endX = std::min(startX + step, w - 1u), endZ = std::min(startZ + step, d - 1u);
                if (endX <= startX || endZ <= startZ) continue;
                const std::uint32_t nx = (endX - startX) + 1u, nz = (endZ - startZ) + 1u;
                verticesXYZ.resize(std::size_t(nx) * nz * 3u);
                float chunkMin[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
                float chunkMax[3]{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
                for (std::uint32_t lz = 0; lz < nz; ++lz) {
                    const std::uint32_t gz = startZ + lz;
                    for (std::uint32_t lx = 0; lx < nx; ++lx) {
                        const std::uint32_t gx = startX + lx;
                        const float localPt[3]{gx * data.Spacing, data.Elevation + data.Heights[std::size_t(gz) * w + gx], gz * data.Spacing};
                        float worldPt[3]{};
                        TransformPoint(t, localPt, worldPt);
                        const std::size_t vIdx = (std::size_t(lz) * nx + lx) * 3u;
                        verticesXYZ[vIdx + 0u] = worldPt[0];
                        verticesXYZ[vIdx + 1u] = worldPt[1];
                        verticesXYZ[vIdx + 2u] = worldPt[2];
                        for (int axis = 0; axis < 3; ++axis) {
                            chunkMin[axis] = std::min(chunkMin[axis], worldPt[axis]);
                            chunkMax[axis] = std::max(chunkMax[axis], worldPt[axis]);
                        }
                    }
                }
                if (hasClip && (chunkMax[0] < clipMin3[0] || chunkMin[0] > clipMax3[0] ||
                                chunkMax[1] < clipMin3[1] || chunkMin[1] > clipMax3[1] ||
                                chunkMax[2] < clipMin3[2] || chunkMin[2] > clipMax3[2])) {
                    continue;
                }
                indices.clear();
                triSurfaceTags.clear();
                for (std::uint32_t lz = 0; lz + 1u < nz; ++lz) {
                    const std::uint32_t qz = startZ + lz;
                    for (std::uint32_t lx = 0; lx + 1u < nx; ++lx) {
                        const std::uint32_t qx = startX + lx;
                        const std::size_t holeIdx = std::size_t(qz) * quadStride + qx;
                        if (!data.HoleQuads.empty() && holeIdx < data.HoleQuads.size() && data.HoleQuads[holeIdx] != 0u) continue;
                        const std::uint32_t i00 = lz * nx + lx, i10 = lz * nx + (lx + 1u), i01 = (lz + 1u) * nx + lx, i11 = (lz + 1u) * nx + (lx + 1u);
                        if (hasClip) {
                            const std::uint32_t cidx[4]{i00, i10, i01, i11};
                            float cmin[3]{verticesXYZ[i00 * 3 + 0], verticesXYZ[i00 * 3 + 1], verticesXYZ[i00 * 3 + 2]};
                            float cmax[3]{cmin[0], cmin[1], cmin[2]};
                            for (int k = 1; k < 4; ++k) {
                                for (int axis = 0; axis < 3; ++axis) {
                                    const float val = verticesXYZ[std::size_t(cidx[k]) * 3u + axis];
                                    cmin[axis] = std::min(cmin[axis], val);
                                    cmax[axis] = std::max(cmax[axis], val);
                                }
                            }
                            if (cmax[0] < clipMin3[0] || cmin[0] > clipMax3[0] ||
                                cmax[1] < clipMin3[1] || cmin[1] > clipMax3[1] ||
                                cmax[2] < clipMin3[2] || cmin[2] > clipMax3[2]) continue;
                        }
                        const std::uint32_t tagId = KiteTerrain::SampleQuadDominantLayer(data, qx, qz).SurfaceTagId;
                        indices.push_back(i00); indices.push_back(i01); indices.push_back(i10);
                        indices.push_back(i10); indices.push_back(i01); indices.push_back(i11);
                        triSurfaceTags.push_back(tagId);
                        triSurfaceTags.push_back(tagId);
                    }
                }
                if (indices.empty()) continue;
                Kite::SDK::NavTriangleChunkPOD chunk{};
                chunk.StructSize = sizeof(chunk);
                chunk.Version = Kite::SDK::Version;
                chunk.VerticesXYZ = verticesXYZ.data();
                chunk.VertexCount = static_cast<std::uint32_t>(nx * nz);
                chunk.Indices = indices.data();
                chunk.IndexCount = static_cast<std::uint32_t>(indices.size());
                chunk.PerTriangleSurfaceTags = triSurfaceTags.data();
                chunk.TriangleCount = static_cast<std::uint32_t>(triSurfaceTags.size());
                emit(emitUser, &chunk);
            }
        }
    }
}

} // namespace KiteTerrain::detail
