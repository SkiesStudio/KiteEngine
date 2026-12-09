#include "TerrainRuntimeInternal.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

using namespace KiteTerrain::detail;

namespace {

void MarkVertexChunksDirty(Data& data, std::uint32_t vx, std::uint32_t vz, std::uint32_t mask) {
    const std::uint32_t cxCount = data.ChunksX();
    const std::uint32_t czCount = data.ChunksZ();
    if (cxCount == 0u || czCount == 0u) return;
    const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    const std::uint32_t combined = (mask & 0x7u) | ((mask & 0x7u) << 3u);
    const std::uint32_t minCx = (vx > 0u && (vx % step) == 0u) ? ((vx / step) - 1u) : std::min(vx / step, cxCount - 1u);
    const std::uint32_t maxCx = std::min(vx / step, cxCount - 1u);
    const std::uint32_t minCz = (vz > 0u && (vz % step) == 0u) ? ((vz / step) - 1u) : std::min(vz / step, czCount - 1u);
    const std::uint32_t maxCz = std::min(vz / step, czCount - 1u);
    for (std::uint32_t cz = minCz; cz <= maxCz; ++cz) {
        for (std::uint32_t cx = minCx; cx <= maxCx; ++cx) {
            const std::uint32_t idx = cz * cxCount + cx;
            if (idx < data.Chunks.size()) {
                data.Chunks[idx].DirtyFlags |= combined;
            }
        }
    }
}

void CollectVertexAffectedChunks(const Data& data, std::uint32_t vx, std::uint32_t vz, std::vector<std::uint32_t>& out) {
    out.clear();
    const std::uint32_t cxCount = data.ChunksX();
    const std::uint32_t czCount = data.ChunksZ();
    if (cxCount == 0u || czCount == 0u) return;
    const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    const std::uint32_t minCx = (vx > 0u && (vx % step) == 0u) ? ((vx / step) - 1u) : std::min(vx / step, cxCount - 1u);
    const std::uint32_t maxCx = std::min(vx / step, cxCount - 1u);
    const std::uint32_t minCz = (vz > 0u && (vz % step) == 0u) ? ((vz / step) - 1u) : std::min(vz / step, czCount - 1u);
    const std::uint32_t maxCz = std::min(vz / step, czCount - 1u);
    for (std::uint32_t cz = minCz; cz <= maxCz; ++cz) {
        for (std::uint32_t cx = minCx; cx <= maxCx; ++cx) {
            out.push_back(cz * cxCount + cx);
        }
    }
}

} // namespace

KITE_PLUGIN_EXPORT float* kite_terrain_elevation(void* value) noexcept { return value ? &static_cast<Data*>(value)->Elevation : nullptr; }
KITE_PLUGIN_EXPORT float* kite_terrain_spacing(void* value) noexcept { return value ? &static_cast<Data*>(value)->Spacing : nullptr; }

KITE_PLUGIN_EXPORT bool kite_terrain_set_height(void* value, std::uint32_t x, std::uint32_t z, float height) noexcept {
    if (!value || !std::isfinite(height)) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if (x >= data.Width || z >= data.Depth) return false;
    data.HasUnbakedRuntimeEdits = true;
    data.LayerStack.EnsureBaseCaptured(data);
    if (data.LayerStack.ActiveLayerId == 0u) {
        data.LayerStack.BaseHeights[std::size_t(z) * data.Width + x] = height;
        if (!data.LayerStack.EditLayers.empty()) {
            if (data.LayerStack.IsInEditBatch()) {
                data.LayerStack.MarkBatchVertexDirty(data, x, z);
            } else {
                std::vector<std::uint32_t> affected;
                CollectVertexAffectedChunks(data, x, z, affected);
                data.LayerStack.RecompositeChunks(data, affected);
            }
        } else {
            data.Heights[std::size_t(z) * data.Width + x] = height;
            MarkVertexChunksDirty(data, x, z, 0x1u);
        }
        return true;
    }

    auto* activeLayer = data.LayerStack.FindLayer(data.LayerStack.ActiveLayerId);
    if (!activeLayer || activeLayer->IsLocked()) return false;
    float writeVal = height;
    if (activeLayer->BlendMode == KiteTerrain::TerrainLayerBlendMode::Add) {
        const float curTotal = data.Heights[std::size_t(z) * data.Width + x];
        const std::uint32_t cxCount = data.ChunksX();
        const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
        const std::uint32_t cx = std::min(x / step, cxCount - 1u);
        const std::uint32_t cz = std::min(z / step, data.ChunksZ() - 1u);
        const std::uint32_t chunkIdx = cz * cxCount + cx;
        float prevContribution = 0.0f;
        const float opacity = std::clamp(activeLayer->Opacity, 0.0f, 1.0f);
        if (const auto it = activeLayer->HeightTiles.find(chunkIdx); it != activeLayer->HeightTiles.end()) {
            const std::size_t lIdx = static_cast<std::size_t>(z - cz * step) * data.ChunkSize + (x - cx * step);
            if (lIdx < it->second.Values.size()) {
                const std::uint8_t m = it->second.Masks.empty() ? 255u : (lIdx < it->second.Masks.size() ? it->second.Masks[lIdx] : 0u);
                prevContribution = it->second.Values[lIdx] * (static_cast<float>(m) / 255.0f) * opacity;
            }
        }
        const float baseBeforeActive = curTotal - prevContribution;
        writeVal = (opacity > 1e-5f) ? ((height - baseBeforeActive) / opacity) : 0.0f;
    }
    if (!data.LayerStack.WriteHeightDelta(data, data.LayerStack.ActiveLayerId, x, z, writeVal, 255u)) return false;
    if (data.LayerStack.IsInEditBatch()) {
        data.Heights[std::size_t(z) * data.Width + x] = height;
        data.LayerStack.MarkBatchVertexDirty(data, x, z);
    } else {
        std::vector<std::uint32_t> affected;
        CollectVertexAffectedChunks(data, x, z, affected);
        data.LayerStack.RecompositeChunks(data, affected);
    }
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_hole(void* value, std::uint32_t qx, std::uint32_t qz, bool isHole) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if (data.Width < 2u || data.Depth < 2u || qx >= data.Width - 1u || qz >= data.Depth - 1u) return false;
    data.HasUnbakedRuntimeEdits = true;
    data.HoleQuads[std::size_t(qz) * (data.Width - 1u) + qx] = isHole ? 1u : 0u;
    const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    const std::uint32_t cx = std::min(qx / step, data.ChunksX() - 1u);
    const std::uint32_t cz = std::min(qz / step, data.ChunksZ() - 1u);
    const std::uint32_t idx = cz * data.ChunksX() + cx;
    if (idx < data.Chunks.size()) {
        data.Chunks[idx].DirtyFlags |= (0x2u | (0x2u << 3u));
    }
    data.HeightfieldAtlasDirty = true;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_splat_weight(void* value, std::uint32_t chunkIdx, std::uint32_t px, std::uint32_t py,
                                                      std::uint32_t layerIdx, std::uint8_t weight) noexcept {
    if (!value || layerIdx >= 8u) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if (chunkIdx >= data.Chunks.size()) return false;
    const std::uint32_t res = data.SplatResolutionPerChunk;
    if (px >= res || py >= res) return false;
    auto& chunk = data.Chunks[chunkIdx];
    const std::size_t off = (std::size_t(py) * res + px) * 4u + (layerIdx % 4u);
    if (layerIdx < 4u) chunk.Splat0RGBA[off] = weight;
    else chunk.Splat1RGBA[off] = weight;
    chunk.DirtyFlags |= (0x4u | (0x4u << 3u));
    data.SplatsDirty = true;
    data.HeightfieldAtlasDirty = true;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_layer_info(void* value, std::uint32_t layerIdx, const char* name, const char* surfaceTag,
                                                    float r, float g, float b) noexcept {
    if (!value || layerIdx >= 8u) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if (layerIdx >= data.Layers.size()) data.Layers.resize(layerIdx + 1u);
    auto& layer = data.Layers[layerIdx];
    if (name) layer.Name = name;
    if (surfaceTag) layer.SurfaceTag = surfaceTag;
    layer.GroundAlbedoRGB = {r, g, b};
    data.MaterialArraysDirty = true;
    data.HeightfieldAtlasDirty = true;
    data.MarkAllChunksDirty(0x4u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_commit_dirty(void* value, std::uint32_t modMask) noexcept {
    auto& st = RuntimeState();
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    if (!data.Valid()) return false;
    const std::uint32_t cxCount = data.ChunksX();
    const std::uint32_t czCount = data.ChunksZ();
    const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    float localMin[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float localMax[3]{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
    bool anyDirtyBounds = false;
    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t idx = cz * cxCount + cx;
            if (idx >= data.Chunks.size() || (data.Chunks[idx].DirtyFlags & 0x3Fu) == 0u) continue;
            const std::uint32_t startX = cx * step, startZ = cz * step;
            const std::uint32_t endX = std::min(startX + step, data.Width - 1u);
            const std::uint32_t endZ = std::min(startZ + step, data.Depth - 1u);
            localMin[0] = std::min(localMin[0], float(startX) * data.Spacing);
            localMax[0] = std::max(localMax[0], float(endX) * data.Spacing);
            localMin[2] = std::min(localMin[2], float(startZ) * data.Spacing);
            localMax[2] = std::max(localMax[2], float(endZ) * data.Spacing);
            for (std::uint32_t gz = startZ; gz <= endZ; ++gz) {
                for (std::uint32_t gx = startX; gx <= endX; ++gx) {
                    const float h = data.Elevation + data.Heights[std::size_t(gz) * data.Width + gx];
                    localMin[1] = std::min(localMin[1], h);
                    localMax[1] = std::max(localMax[1], h);
                }
            }
            anyDirtyBounds = true;
        }
    }
    if (!anyDirtyBounds) {
        localMin[0] = 0.0f; localMin[1] = data.Elevation + data.MinHeight; localMin[2] = 0.0f;
        localMax[0] = float(data.Width > 0u ? data.Width - 1u : 0u) * data.Spacing;
        localMax[1] = data.Elevation + data.MaxHeight;
        localMax[2] = float(data.Depth > 0u ? data.Depth - 1u : 0u) * data.Spacing;
    }
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
        st.Services, st.ProcGeoService, st.Owner, data, false, st.AssetIOService);
    if (data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, data, false);
    }
    NotifyTerrainModified(data, localMin, localMax, (modMask != 0u) ? modMask : 0x7u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_save_ktdc(void* value, const char* projectRelPath) noexcept {
    auto& st = RuntimeState();
    if (!value || !projectRelPath || projectRelPath[0] == '\0' || !st.AssetIOService) return false;
    auto& data = *static_cast<Data*>(value);
    if (!KiteTerrain::TerrainContainer::SaveToVfsProject(projectRelPath, data, st.AssetIOService, st.Owner)) return false;
    data.DataPath = projectRelPath;
    data.HasUnbakedRuntimeEdits = false;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_load_ktdc(void* value, const char* virtualPath) noexcept {
    auto& st = RuntimeState();
    if (!value || !virtualPath || virtualPath[0] == '\0' || !st.AssetIOService) return false;
    auto& data = *static_cast<Data*>(value);
    if (!KiteTerrain::TerrainContainer::LoadFromVfs(virtualPath, st.AssetIOService, st.Owner, data)) return false;
    data.DataPath = virtualPath;
    data.HasUnbakedRuntimeEdits = false;
    data.MaterialArraysDirty = true;
    data.MarkAllChunksDirty(0x7u);
    return kite_terrain_commit_dirty(value, 0x7u);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_get_chunk_count(const void* value) noexcept {
    return value ? static_cast<const Data*>(value)->ChunkCount() : 0u;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_dimensions(const void* value, std::uint32_t* outWidth, std::uint32_t* outDepth,
                                                    std::uint32_t* outChunkSize, std::uint32_t* outSplatRes, std::uint32_t* outLayerCount,
                                                    float* outSpacing, float* outElevation) noexcept {
    if (!value) return false;
    const auto& data = *static_cast<const Data*>(value);
    if (outWidth) *outWidth = data.Width;
    if (outDepth) *outDepth = data.Depth;
    if (outChunkSize) *outChunkSize = data.ChunkSize;
    if (outSplatRes) *outSplatRes = data.SplatResolutionPerChunk;
    if (outLayerCount) *outLayerCount = static_cast<std::uint32_t>(data.Layers.size());
    if (outSpacing) *outSpacing = data.Spacing;
    if (outElevation) *outElevation = data.Elevation;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_height(const void* value, std::uint32_t x, std::uint32_t z, float* outHeight) noexcept {
    if (!value || !outHeight) return false;
    const auto& data = *static_cast<const Data*>(value);
    if (x >= data.Width || z >= data.Depth || data.Heights.size() != std::size_t(data.Width) * data.Depth) return false;
    *outHeight = data.Heights[std::size_t(z) * data.Width + x];
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_hole(const void* value, std::uint32_t qx, std::uint32_t qz, bool* outHole) noexcept {
    if (!value || !outHole) return false;
    const auto& data = *static_cast<const Data*>(value);
    if (data.Width < 2u || data.Depth < 2u || qx >= data.Width - 1u || qz >= data.Depth - 1u) return false;
    const std::size_t idx = std::size_t(qz) * (data.Width - 1u) + qx;
    *outHole = (!data.HoleQuads.empty() && idx < data.HoleQuads.size() && data.HoleQuads[idx] != 0u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_splat_pixel(const void* value, std::uint32_t chunkIdx, std::uint32_t px, std::uint32_t py,
                                                     std::uint8_t* outWeights8) noexcept {
    if (!value || !outWeights8) return false;
    const auto& data = *static_cast<const Data*>(value);
    if (chunkIdx >= data.Chunks.size()) return false;
    const std::uint32_t res = data.SplatResolutionPerChunk;
    if (px >= res || py >= res) return false;
    const auto& c = data.Chunks[chunkIdx];
    const std::size_t base = (std::size_t(py) * res + px) * 4u;
    if (c.Splat0RGBA.size() < base + 4u || c.Splat1RGBA.size() < base + 4u) return false;
    std::memcpy(outWeights8, c.Splat0RGBA.data() + base, 4u);
    std::memcpy(outWeights8 + 4u, c.Splat1RGBA.data() + base, 4u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_splat_pixel(void* value, std::uint32_t chunkIdx, std::uint32_t px, std::uint32_t py,
                                                     const std::uint8_t* weights8) noexcept {
    if (!value || !weights8) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if (chunkIdx >= data.Chunks.size()) return false;
    const std::uint32_t res = data.SplatResolutionPerChunk;
    if (px >= res || py >= res) return false;
    if (data.LayerStack.ActiveLayerId != 0u) {
        if (!data.LayerStack.WriteSplatDelta(data, data.LayerStack.ActiveLayerId, chunkIdx, px, py, weights8, 255u)) return false;
        if (data.LayerStack.IsInEditBatch()) {
            data.LayerStack.MarkBatchChunkDirty(chunkIdx);
        } else {
            data.LayerStack.RecompositeChunks(data, {chunkIdx});
        }
        return true;
    }
    auto& c = data.Chunks[chunkIdx];
    const std::size_t base = (std::size_t(py) * res + px) * 4u;
    std::memcpy(c.Splat0RGBA.data() + base, weights8, 4u);
    std::memcpy(c.Splat1RGBA.data() + base, weights8 + 4u, 4u);
    if (chunkIdx < data.LayerStack.BaseSplat0.size() && data.LayerStack.BaseSplat0[chunkIdx].size() == c.Splat0RGBA.size()) {
        std::memcpy(data.LayerStack.BaseSplat0[chunkIdx].data() + base, weights8, 4u);
    }
    if (chunkIdx < data.LayerStack.BaseSplat1.size() && data.LayerStack.BaseSplat1[chunkIdx].size() == c.Splat1RGBA.size()) {
        std::memcpy(data.LayerStack.BaseSplat1[chunkIdx].data() + base, weights8 + 4u, 4u);
    }
    c.DirtyFlags |= (0x4u | (0x4u << 3u));
    data.SplatsDirty = true;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_layer_rules(const void* value, std::uint32_t layerIdx, float* outSlopeMinDeg,
                                                     float* outSlopeMaxDeg, float* outHeightMin, float* outHeightMax) noexcept {
    if (!value) return false;
    const auto& data = *static_cast<const Data*>(value);
    if (layerIdx >= data.Layers.size()) return false;
    const auto& l = data.Layers[layerIdx];
    if (outSlopeMinDeg) *outSlopeMinDeg = l.SlopeMinDeg;
    if (outSlopeMaxDeg) *outSlopeMaxDeg = l.SlopeMaxDeg;
    if (outHeightMin) *outHeightMin = l.HeightMin;
    if (outHeightMax) *outHeightMax = l.HeightMax;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_layer_rules(void* value, std::uint32_t layerIdx, float slopeMinDeg, float slopeMaxDeg,
                                                     float heightMin, float heightMax) noexcept {
    if (!value || layerIdx >= 8u) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if (layerIdx >= data.Layers.size()) data.Layers.resize(layerIdx + 1u);
    auto& l = data.Layers[layerIdx];
    l.SlopeMinDeg = slopeMinDeg; l.SlopeMaxDeg = slopeMaxDeg; l.HeightMin = heightMin; l.HeightMax = heightMax;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_sync_preview_dirty(void* value) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    if (!data.Valid()) return false;
    SyncTerrainVisualRepresentation(data, false);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_commit_bounds(void* value, const float* localMin3, const float* localMax3,
                                                   std::uint32_t modMask) noexcept {
    auto& st = RuntimeState();
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    if (!data.Valid()) return false;
    SyncTerrainVisualRepresentation(data, false, localMin3, localMax3);
    if (data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, data, false);
    }
    const std::uint32_t effectiveMask = (modMask != 0u) ? modMask : 0x7u;
    if (localMin3 && localMax3) {
        NotifyTerrainModified(data, localMin3, localMax3, effectiveMask);
    } else {
        const float defMin[3]{0.0f, data.Elevation + data.MinHeight, 0.0f};
        const float defMax[3]{
            float(data.Width > 0u ? data.Width - 1u : 0u) * data.Spacing,
            data.Elevation + data.MaxHeight,
            float(data.Depth > 0u ? data.Depth - 1u : 0u) * data.Spacing
        };
        NotifyTerrainModified(data, defMin, defMax, effectiveMask);
    }
    return true;
}

KITE_PLUGIN_EXPORT void* kite_terrain_carve_spline(void* value, std::uint64_t splineEntityId, float embankmentWidth,
                                                   std::int32_t roadLayerIndex, float heightOffset) noexcept {
    auto& st = RuntimeState();
    if (!value) return nullptr;
    auto& data = *static_cast<Data*>(value);
    auto snap = std::make_unique<KiteTerrain::SplineCarveUndoSnapshot>();
    KiteTerrain::SplineCarveSettings cfg{embankmentWidth, roadLayerIndex, heightOffset};
    if (!KiteTerrain::TerrainSplineCarver::CarveSplineIntoTerrain(st.Services, st.BusService, st.Owner, data, splineEntityId, cfg, *snap)) {
        return nullptr;
    }
    SyncTerrainVisualRepresentation(data, false, snap->BoundsMin, snap->BoundsMax);
    if (data.Running) KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, data, false);
    NotifyTerrainModified(data, snap->BoundsMin, snap->BoundsMax, snap->ModificationMask);
    return snap.release();
}

KITE_PLUGIN_EXPORT void* kite_terrain_carve_junction(void* value, std::uint64_t junctionEntityId, float embankmentWidth,
                                                   std::int32_t roadLayerIndex, float heightOffset) noexcept {
    auto& st = RuntimeState();
    if (!value) return nullptr;
    auto& data = *static_cast<Data*>(value);
    auto snap = std::make_unique<KiteTerrain::SplineCarveUndoSnapshot>();
    KiteTerrain::SplineCarveSettings cfg{embankmentWidth, roadLayerIndex, heightOffset};
    if (!KiteTerrain::TerrainSplineCarver::CarveJunctionIntoTerrain(st.Services, st.BusService, st.Owner, data, junctionEntityId, cfg, *snap)) {
        return nullptr;
    }
    SyncTerrainVisualRepresentation(data, false, snap->BoundsMin, snap->BoundsMax);
    if (data.Running) KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, data, false);
    NotifyTerrainModified(data, snap->BoundsMin, snap->BoundsMax, snap->ModificationMask);
    return snap.release();
}

KITE_PLUGIN_EXPORT bool kite_terrain_carve_undo_apply(void* value, void* snapshotPtr, bool redo) noexcept {
    auto& st = RuntimeState();
    if (!value || !snapshotPtr) return false;
    auto& data = *static_cast<Data*>(value);
    auto* snap = static_cast<KiteTerrain::SplineCarveUndoSnapshot*>(snapshotPtr);
    if (!snap->Apply(data, redo)) return false;
    SyncTerrainVisualRepresentation(data, false, snap->BoundsMin, snap->BoundsMax);
    if (data.Running) KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, data, false);
    NotifyTerrainModified(data, snap->BoundsMin, snap->BoundsMax, snap->ModificationMask);
    return true;
}

KITE_PLUGIN_EXPORT void kite_terrain_carve_undo_destroy(void* snapshotPtr) noexcept {
    delete static_cast<KiteTerrain::SplineCarveUndoSnapshot*>(snapshotPtr);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_carve_undo_bytes(const void* snapshotPtr) noexcept {
    return snapshotPtr ? static_cast<const KiteTerrain::SplineCarveUndoSnapshot*>(snapshotPtr)->EstimatedBytes() : 0u;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_layer_create(void* value, const char* name, std::uint8_t kind,
                                                           std::uint8_t blendMode, float opacity) noexcept {
    if (!value) return 0u;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    data.LayerStack.EnsureBaseCaptured(data);
    const auto k = static_cast<KiteTerrain::TerrainEditLayerKind>(std::min<std::uint8_t>(kind, 4u));
    const auto bm = static_cast<KiteTerrain::TerrainLayerBlendMode>(std::min<std::uint8_t>(blendMode, 3u));
    return data.LayerStack.CreateLayer(name, k, bm, opacity, 0u);
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_remove(void* value, std::uint32_t layerId) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    const auto* existing = data.LayerStack.FindLayer(layerId);
    if (!existing || existing->IsLocked()) return false;
    const auto affected = data.LayerStack.CollectLayerAffectedChunks(data, *existing);
    if (!data.LayerStack.RemoveLayer(layerId)) return false;
    data.LayerStack.RecompositeChunks(data, affected);
    return true;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_layer_count(const void* value) noexcept {
    return value ? static_cast<std::uint32_t>(static_cast<const Data*>(value)->LayerStack.EditLayers.size()) : 0u;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_get_info(const void* value, std::uint32_t index, std::uint32_t* outId,
                                                    std::uint8_t* outKind, std::uint8_t* outBlend, float* outOpacity,
                                                    std::uint32_t* outFlags, std::uint64_t* outSplineId,
                                                    char* outName, std::uint32_t nameCap) noexcept {
    if (!value) return false;
    const auto& layers = static_cast<const Data*>(value)->LayerStack.EditLayers;
    if (index >= layers.size()) return false;
    const auto& l = layers[index];
    if (outId) *outId = l.LayerId;
    if (outKind) *outKind = static_cast<std::uint8_t>(l.Kind);
    if (outBlend) *outBlend = static_cast<std::uint8_t>(l.BlendMode);
    if (outOpacity) *outOpacity = l.Opacity;
    if (outFlags) *outFlags = l.Flags;
    if (outSplineId) *outSplineId = l.LinkedSplineUUID;
    if (outName && nameCap > 0u) {
        const std::size_t n = std::min<std::size_t>(l.Name.size(), nameCap - 1u);
        if (n > 0u) std::memcpy(outName, l.Name.data(), n);
        outName[n] = '\0';
    }
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_set_props(void* value, std::uint32_t layerId, std::uint8_t blendMode,
                                                     float opacity, std::uint32_t flags) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    auto* l = data.LayerStack.FindLayer(layerId);
    if (!l) return false;
    l->BlendMode = static_cast<KiteTerrain::TerrainLayerBlendMode>(std::min<std::uint8_t>(blendMode, 3u));
    l->Opacity = std::clamp(opacity, 0.0f, 1.0f);
    l->Flags = flags;
    data.LayerStack.RecompositeAll(data);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_set_active(void* value, std::uint32_t layerId) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    data.LayerStack.EnsureBaseCaptured(data);
    if (layerId != 0u && !data.LayerStack.FindLayer(layerId)) return false;
    data.LayerStack.ActiveLayerId = layerId;
    return true;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_layer_get_active(const void* value) noexcept {
    return value ? static_cast<const Data*>(value)->LayerStack.ActiveLayerId : 0u;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_move(void* value, std::uint32_t layerId, std::uint32_t newIndex) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    if (!data.LayerStack.MoveLayerOrder(layerId, newIndex)) return false;
    data.LayerStack.RecompositeAll(data);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_write_height(void* value, std::uint32_t layerId, std::uint32_t x, std::uint32_t z,
                                                        float val, std::uint8_t mask) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    if (!data.LayerStack.WriteHeightDelta(data, layerId, x, z, val, mask)) return false;
    if (data.LayerStack.IsInEditBatch()) {
        data.LayerStack.MarkBatchVertexDirty(data, x, z);
    } else {
        std::vector<std::uint32_t> affected;
        CollectVertexAffectedChunks(data, x, z, affected);
        data.LayerStack.RecompositeChunks(data, affected);
    }
    return true;
}

KITE_PLUGIN_EXPORT void kite_terrain_begin_edit_batch(void* value) noexcept {
    if (!value) return;
    static_cast<Data*>(value)->LayerStack.BeginEditBatch();
}

KITE_PLUGIN_EXPORT bool kite_terrain_end_edit_batch(void* value) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    return data.LayerStack.EndEditBatch(data);
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_layer_height_raw(const void* value, std::uint32_t layerId, std::uint32_t x, std::uint32_t z,
                                                            float* outVal, std::uint8_t* outMask) noexcept {
    if (!value || !outVal || !outMask) return false;
    const auto& data = *static_cast<const Data*>(value);
    return data.LayerStack.ReadLayerHeightRaw(data, layerId, x, z, *outVal, *outMask);
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_layer_height_raw(void* value, std::uint32_t layerId, std::uint32_t x, std::uint32_t z,
                                                            float val, std::uint8_t mask) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    if (!data.LayerStack.WriteHeightDelta(data, layerId, x, z, val, mask)) return false;
    if (data.LayerStack.IsInEditBatch()) {
        data.LayerStack.MarkBatchVertexDirty(data, x, z);
    } else {
        std::vector<std::uint32_t> affected;
        CollectVertexAffectedChunks(data, x, z, affected);
        data.LayerStack.RecompositeChunks(data, affected);
    }
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_layer_splat_raw(const void* value, std::uint32_t layerId, std::uint32_t chunkIdx,
                                                           std::uint32_t px, std::uint32_t py,
                                                           std::uint8_t* outWeights8, std::uint8_t* outMask) noexcept {
    if (!value || !outWeights8 || !outMask) return false;
    const auto& data = *static_cast<const Data*>(value);
    return data.LayerStack.ReadLayerSplatRaw(data, layerId, chunkIdx, px, py, outWeights8, *outMask);
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_layer_splat_raw(void* value, std::uint32_t layerId, std::uint32_t chunkIdx,
                                                           std::uint32_t px, std::uint32_t py,
                                                           const std::uint8_t* weights8, std::uint8_t mask) noexcept {
    if (!value || !weights8) return false;
    auto& data = *static_cast<Data*>(value);
    if (!data.LayerStack.WriteSplatDelta(data, layerId, chunkIdx, px, py, weights8, mask)) return false;
    if (data.LayerStack.IsInEditBatch()) {
        data.LayerStack.MarkBatchChunkDirty(chunkIdx);
    } else {
        data.LayerStack.RecompositeChunks(data, {chunkIdx});
    }
    return true;
}

KITE_PLUGIN_EXPORT void* kite_terrain_layer_stack_snapshot_capture(const void* value) noexcept {
    if (!value) return nullptr;
    auto& data = *const_cast<Data*>(static_cast<const Data*>(value));
    data.EnsureRuntimeStorage(false);
    data.LayerStack.EnsureBaseCaptured(data);
    data.LayerStack.EnsureBaseSplatsCaptured(data);
    auto* snap = new KiteTerrain::TerrainLayerStackSnapshot{};
    snap->Stack = data.LayerStack;
    snap->Stack.EditBatchDepth = 0u;
    snap->Stack.BatchDirtyChunks.clear();
    snap->ErosionFlowMask = data.ErosionFlowMask;
    snap->ErosionDepositionMask = data.ErosionDepositionMask;
    return snap;
}

static bool ApplyLayerStackSnapshotToTerrain(Data& data, const KiteTerrain::TerrainLayerStackSnapshot& snap) {
    auto& st = RuntimeState();
    data.EnsureRuntimeStorage(false);
    data.LayerStack = snap.Stack;
    data.LayerStack.EditBatchDepth = 0u;
    data.LayerStack.BatchDirtyChunks.clear();
    data.ErosionFlowMask = snap.ErosionFlowMask;
    data.ErosionDepositionMask = snap.ErosionDepositionMask;
    data.LayerStack.RecompositeAll(data);
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(st.Services, st.ProcGeoService, st.Owner, data, false, st.AssetIOService);
    if (data.Running) KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, data, false);
    const float defMin[3]{0.0f, data.Elevation + data.MinHeight, 0.0f};
    const float defMax[3]{
        float(data.Width > 0u ? data.Width - 1u : 0u) * data.Spacing,
        data.Elevation + data.MaxHeight,
        float(data.Depth > 0u ? data.Depth - 1u : 0u) * data.Spacing
    };
    NotifyTerrainModified(data, defMin, defMax, 0x7u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_stack_snapshot_restore(void* value, const void* snapshotPtr) noexcept {
    if (!value || !snapshotPtr) return false;
    return ApplyLayerStackSnapshotToTerrain(
        *static_cast<Data*>(value), *static_cast<const KiteTerrain::TerrainLayerStackSnapshot*>(snapshotPtr));
}

KITE_PLUGIN_EXPORT void kite_terrain_layer_stack_snapshot_destroy(void* snapshotPtr) noexcept {
    delete static_cast<KiteTerrain::TerrainLayerStackSnapshot*>(snapshotPtr);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_layer_stack_snapshot_bytes(const void* snapshotPtr) noexcept {
    return snapshotPtr ? static_cast<const KiteTerrain::TerrainLayerStackSnapshot*>(snapshotPtr)->EstimatedBytes() : 0u;
}

KITE_PLUGIN_EXPORT void* kite_terrain_take_last_erosion_undo_pair(void* value) noexcept {
    if (!value) return nullptr;
    auto& st = RuntimeState();
    auto* data = static_cast<Data*>(value);
    const auto it = st.PendingErosionUndo.find(data);
    if (it == st.PendingErosionUndo.end() || !it->second) return nullptr;
    void* raw = it->second.release();
    st.PendingErosionUndo.erase(it);
    return raw;
}

KITE_PLUGIN_EXPORT bool kite_terrain_erosion_undo_apply(void* value, const void* pairPtr, bool redo) noexcept {
    if (!value || !pairPtr) return false;
    const auto* pair = static_cast<const KiteTerrain::TerrainErosionUndoPair*>(pairPtr);
    return ApplyLayerStackSnapshotToTerrain(*static_cast<Data*>(value), redo ? pair->After : pair->Before);
}

KITE_PLUGIN_EXPORT void kite_terrain_erosion_undo_destroy(void* pairPtr) noexcept {
    delete static_cast<KiteTerrain::TerrainErosionUndoPair*>(pairPtr);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_erosion_undo_bytes(const void* pairPtr) noexcept {
    return pairPtr ? static_cast<const KiteTerrain::TerrainErosionUndoPair*>(pairPtr)->EstimatedBytes() : 0u;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_recomposite_all(void* value) noexcept {
    auto& st = RuntimeState();
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    data.LayerStack.RecompositeAll(data);
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(st.Services, st.ProcGeoService, st.Owner, data, false, st.AssetIOService);
    if (data.Running) KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, data, false);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_run_erosion_async(void* value, std::uint32_t seed, std::uint32_t hydraulicDroplets,
                                                       std::uint32_t thermalIterations, float talusAngleDeg) noexcept {
    auto& st = RuntimeState();
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    KiteTerrain::TerrainErosionParams params{};
    params.Seed = seed;
    params.HydraulicDroplets = hydraulicDroplets;
    params.ThermalIterations = thermalIterations;
    params.TalusAngleDeg = talusAngleDeg;
    return KiteTerrain::TerrainErosion::SubmitAsync(st.Services, st.Owner, data, params, &OnErosionCompletedMainThread);
}

KITE_PLUGIN_EXPORT bool kite_terrain_is_erosion_pending(const void* value) noexcept {
    return value ? static_cast<const Data*>(value)->ErosionPending : false;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_get_erosion_masks(const void* value, std::uint8_t* outFlowR8,
                                                                std::uint8_t* outDepositR8, std::uint32_t maxPixels) noexcept {
    if (!value) return 0u;
    const auto& data = *static_cast<const Data*>(value);
    const std::size_t expected = static_cast<std::size_t>(data.Width) * data.Depth;
    if (data.ErosionFlowMask.size() != expected || data.ErosionDepositionMask.size() != expected || expected == 0u) return 0u;
    const std::uint32_t toCopy = static_cast<std::uint32_t>(std::min<std::size_t>(expected, maxPixels));
    if (outFlowR8 && toCopy > 0u) std::memcpy(outFlowR8, data.ErosionFlowMask.data(), toCopy);
    if (outDepositR8 && toCopy > 0u) std::memcpy(outDepositR8, data.ErosionDepositionMask.data(), toCopy);
    return static_cast<std::uint32_t>(expected);
}

KITE_PLUGIN_EXPORT bool kite_terrain_configure_streaming(void* value, bool enabled, float streamInRadius, float streamOutRadius,
                                                         std::uint64_t ramBudgetBytes, std::uint64_t vramBudgetBytes,
                                                         std::uint32_t maxConcurrentLoads) noexcept {
    auto& st = RuntimeState();
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnableStreaming = enabled;
    data.StreamInRadius = std::max(16.0f, streamInRadius);
    data.StreamOutRadius = std::max(data.StreamInRadius, streamOutRadius);
    data.StreamRamBudgetBytes = ramBudgetBytes;
    data.StreamVramBudgetBytes = vramBudgetBytes;
    data.StreamMaxConcurrentLoads = std::clamp(maxConcurrentLoads, 1u, 16u);
    if (enabled) {
        auto* pager = GetOrCreateStreamPager(data);
        KiteTerrain::TerrainStreamingConfig cfg{};
        cfg.Enabled = true;
        cfg.StreamInRadius = data.StreamInRadius;
        cfg.StreamOutRadius = data.StreamOutRadius;
        cfg.RamBudgetBytes = data.StreamRamBudgetBytes;
        cfg.VramBudgetBytes = data.StreamVramBudgetBytes;
        cfg.MaxConcurrentLoads = data.StreamMaxConcurrentLoads;
        pager->Configure(cfg);
    } else if (auto it = st.StreamPagers.find(&data); it != st.StreamPagers.end()) {
        it->second->Shutdown(st.ProcGeoService, st.SimScaleService, st.Owner, data);
        st.StreamPagers.erase(it);
    }
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_tick_streaming(void* value, float obsX, float obsY, float obsZ) noexcept {
    auto& st = RuntimeState();
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    if (!data.EnableStreaming) return false;
    auto* pager = GetOrCreateStreamPager(data);
    Kite::SDK::Transform xf{{0, 0, 0}, {1, 0, 0, 0}, {1, 1, 1}};
    if (st.Services && st.Services->GetTransform && data.SceneId != 0u && data.EntityId != 0u) {
        (void)st.Services->GetTransform(st.Services->User, st.Owner, {data.SceneId, data.EntityId}, &xf);
    }
    const float obsPos[3]{obsX, obsY, obsZ};
    pager->Tick(st.Services, st.ProcGeoService, st.SimScaleService, st.AssetIOService, st.Owner, data, xf, obsPos,
                MakeStreamingMountCallback(data), MakeStreamingEvictCallback(data));
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_streaming_stats(const void* value, KiteTerrain::TerrainStreamingStats* outStats) noexcept {
    if (!value || !outStats) return false;
    auto* data = const_cast<Data*>(static_cast<const Data*>(value));
    if (const auto* pager = FindStreamPager(data)) {
        *outStats = pager->GetStats();
        return true;
    }
    *outStats = {};
    return false;
}

KITE_PLUGIN_EXPORT bool kite_terrain_save_with_hlod(void* value, const char* projectRelativePath) noexcept {
    auto& st = RuntimeState();
    if (!value || !projectRelativePath || !st.AssetIOService || st.Owner == 0u) return false;
    auto& data = *static_cast<Data*>(value);
    return KiteTerrain::TerrainContainer::SaveToVfsProjectWithHlod(projectRelativePath, data, st.AssetIOService, st.Owner);
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_render_mode(void* value, std::uint32_t renderMode) noexcept {
    auto& st = RuntimeState();
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    const auto newMode = (renderMode != 0u) ? KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap
                                            : KiteTerrain::TerrainRenderMode::MeshLODOrNanite;
    if (data.RenderMode == newMode && data.ClipmapConfig.Enabled == (renderMode != 0u)) {
        return true;
    }
    if (newMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap) {
        KiteTerrain::TerrainMeshBuilder::DestroyRenderHandles(st.ProcGeoService, st.Owner, data);
        data.RenderMode = newMode;
        data.ClipmapConfig.Enabled = true;
        data.HeightfieldAtlasDirty = true;
    } else {
        DestroyHeightfieldAtlas(data);
        data.RenderMode = newMode;
        data.ClipmapConfig.Enabled = false;
        for (auto& c : data.Chunks) c.DirtyFlags |= 0x7u;
    }
    SyncTerrainVisualRepresentation(data, true);
    return true;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_get_render_mode(const void* value) noexcept {
    if (!value) return 0u;
    const auto& data = *static_cast<const Data*>(value);
    return (data.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap || data.ClipmapConfig.Enabled) ? 1u : 0u;
}

KITE_PLUGIN_EXPORT bool kite_terrain_configure_clipmap(void* value, const KiteTerrain::TerrainClipmapConfig* cfg) noexcept {
    if (!value || !cfg) return false;
    auto& data = *static_cast<Data*>(value);
    data.ClipmapConfig = *cfg;
    data.ClipmapConfig.Enabled = true;
    data.RenderMode = KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap;
    data.HeightfieldAtlasDirty = true;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_clipmap_config(const void* value, KiteTerrain::TerrainClipmapConfig* outCfg) noexcept {
    if (!value || !outCfg) return false;
    *outCfg = static_cast<const Data*>(value)->ClipmapConfig;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_sync_clipmap_now(void* value, double obsX, double obsY, double obsZ) noexcept {
    auto& st = RuntimeState();
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    if (data.RenderMode != KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap && !data.ClipmapConfig.Enabled) {
        return false;
    }
    auto* atlas = GetOrCreateHeightfieldAtlas(data);
    Kite::SDK::Transform t{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (st.Services && st.Services->GetTransform && data.SceneId != 0u && data.EntityId != 0u) {
        (void)st.Services->GetTransform(st.Services->User, st.Owner, {data.SceneId, data.EntityId}, &t);
    }
    const double obsD[3]{obsX, obsY, obsZ};
    return atlas->Sync(st.Services, st.ProcGeoService, st.AssetIOService, st.Owner, data, FindWorldGrid(&data), t, obsD, false);
}

KITE_PLUGIN_EXPORT bool kite_terrain_mark_clipmap_dirty_rect(void* value, double minX, double minZ, double maxX, double maxZ) noexcept {
    if (!value) return false;
    auto* data = static_cast<Data*>(value);
    if (auto* atlas = FindHeightfieldAtlas(data)) {
        return atlas->MarkWorldRectDirty(minX, minZ, maxX, maxZ);
    }
    return false;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_clipmap_atlas_stats(const void* value, KiteTerrain::TerrainHeightfieldAtlasStats* outStats) noexcept {
    if (!value || !outStats) return false;
    auto* data = const_cast<Data*>(static_cast<const Data*>(value));
    if (const auto* atlas = FindHeightfieldAtlas(data)) {
        *outStats = atlas->GetStats();
        return true;
    }
    *outStats = {};
    return false;
}

KITE_PLUGIN_EXPORT void kite_terrain_set_debug_overlay_mask(std::uint32_t mask) noexcept {
    RuntimeState().DebugOverlayChannelMask = mask;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_get_debug_overlay_mask() noexcept {
    return RuntimeState().DebugOverlayChannelMask;
}

KITE_PLUGIN_EXPORT bool kite_terrain_push_deform_stamp(void* value,
                                                     double worldX,
                                                     double worldY,
                                                     double worldZ,
                                                     double prevWorldX,
                                                     double prevWorldY,
                                                     double prevWorldZ,
                                                     float radiusMeters,
                                                     float depthDeltaMeters,
                                                     float rimHeightMeters,
                                                     float scorchOrMudFactor,
                                                     std::uint32_t kind,
                                                     std::uint32_t flags,
                                                     bool flushImmediately) noexcept {
    if (!value || !std::isfinite(radiusMeters) || radiusMeters <= 0.0f) return false;
    auto& st = RuntimeState();
    auto& data = *static_cast<Data*>(value);
    if (data.SceneId == 0u) return false;
    Kite::SDK::TerrainDeformStampPOD stamp{};
    stamp.StructSize = sizeof(stamp);
    stamp.Version = Kite::SDK::Version;
    stamp.WorldPositionD[0] = worldX;
    stamp.WorldPositionD[1] = worldY;
    stamp.WorldPositionD[2] = worldZ;
    stamp.PrevWorldPositionD[0] = prevWorldX;
    stamp.PrevWorldPositionD[1] = prevWorldY;
    stamp.PrevWorldPositionD[2] = prevWorldZ;
    stamp.RadiusMeters = radiusMeters;
    stamp.DepthDeltaMeters = depthDeltaMeters;
    stamp.RimHeightMeters = rimHeightMeters;
    stamp.ScorchOrMudFactor = scorchOrMudFactor;
    stamp.Kind = static_cast<Kite::SDK::TerrainDeformStampKindPOD>(kind);
    stamp.Flags = flags;
    st.DeformCoupling.EnqueueStamp(
        st.Services, st.ProcGeoService, st.BusService, st.Owner, data.SceneId,
        &data, FindWorldGrid(&data), stamp, false);
    if (flushImmediately) {
        const double obsXZ[2]{ worldX, worldZ };
        st.DeformCoupling.FlushSceneFrame(
            st.ProcGeoService, st.Owner, data.SceneId, obsXZ, data.ClipmapConfig.DeformGridMeters);
    }
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_clear_deform_stamps(void* value) noexcept {
    if (!value) return false;
    auto& st = RuntimeState();
    auto& data = *static_cast<Data*>(value);
    if (data.SceneId == 0u) return false;
    st.DeformCoupling.ClearScene(st.ProcGeoService, st.Owner, data.SceneId);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_deform_stats(const void* value,
                                                      std::uint32_t* outPersistentCount,
                                                      std::uint32_t* outPendingCount,
                                                      std::uint32_t* outCoupledFoliageCount,
                                                      std::uint32_t* outCoupledWaterCount) noexcept {
    if (!value) return false;
    const auto& data = *static_cast<const Data*>(value);
    if (data.SceneId == 0u) return false;
    RuntimeState().DeformCoupling.GetStats(
        data.SceneId, outPersistentCount, outPendingCount, outCoupledFoliageCount, outCoupledWaterCount);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_pump_physics_deform(void* value,
                                                         std::uint32_t maxPatchesOverride,
                                                         bool waitForAsync) noexcept {
    if (!value) return false;
    auto& st = RuntimeState();
    auto& data = *static_cast<Data*>(value);
    if (data.SceneId == 0u) return false;
    st.DeformCoupling.FlushPhysicsPatches(
        st.Services, st.PhysicsService, st.Owner, data.SceneId, maxPatchesOverride, waitForAsync);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_physics_deform_stats(const void* value,
                                                              std::uint64_t* outQueued,
                                                              std::uint64_t* outDispatched,
                                                              std::uint64_t* outSkippedThreshold,
                                                              std::uint32_t* outPendingQueue,
                                                              std::uint32_t* outInFlightAsync) noexcept {
    if (!value) return false;
    const auto& st = RuntimeState();
    const auto& data = *static_cast<const Data*>(value);
    if (data.SceneId == 0u) return false;
    st.DeformCoupling.GetPhysicsDeformStats(
        st.PhysicsService, st.Owner, data.SceneId,
        outQueued, outDispatched, outSkippedThreshold, outPendingQueue, outInFlightAsync);
    return true;
}
