#include "TerrainRuntimeInternal.hpp"
#include <KiteTerrain/TerrainMaterialAssetSync.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

using namespace KiteTerrain::detail;

namespace {

void CopyStringSafe(const std::string& src, char* dst, std::uint32_t cap) noexcept {
    if (!dst || cap == 0u) return;
    const std::size_t n = std::min<std::size_t>(src.size(), cap - 1u);
    if (n > 0u) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

void AppendDebugCircleXZ(std::vector<Kite::SDK::DebugLineDesc>& dst,
                         float cx, float y, float cz, float radius,
                         float r, float g, float b) {
    constexpr int kSegs = 32;
    constexpr float kTwoPi = 6.28318530718f;
    for (int i = 0; i < kSegs; ++i) {
        const float a0 = (static_cast<float>(i) / static_cast<float>(kSegs)) * kTwoPi;
        const float a1 = (static_cast<float>(i + 1) / static_cast<float>(kSegs)) * kTwoPi;
        Kite::SDK::DebugLineDesc d{};
        d.From[0] = cx + std::cos(a0) * radius; d.From[1] = y; d.From[2] = cz + std::sin(a0) * radius;
        d.To[0]   = cx + std::cos(a1) * radius; d.To[1]   = y; d.To[2]   = cz + std::sin(a1) * radius;
        d.Color[0] = r; d.Color[1] = g; d.Color[2] = b; d.Color[3] = 1.0f;
        d.DepthTest = 1u;
        dst.push_back(d);
    }
}

void SyncModifiedFullTerrain(Data& data, std::uint32_t modMask) {
    auto& st = RuntimeState();
    data.HasUnbakedRuntimeEdits = true;
    if ((modMask & 0x7u) != 0u) {
        data.HeightfieldAtlasDirty = true;
    }
    SyncTerrainVisualRepresentation(data, (data.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap));
    if (data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(
            st.Services, st.PhysicsService, st.Owner, data, false);
    }
    const float localMin[3]{0.0f, data.Elevation + data.MinHeight, 0.0f};
    const float localMax[3]{
        static_cast<float>(data.Width > 0u ? data.Width - 1u : 0u) * data.Spacing,
        data.Elevation + data.MaxHeight,
        static_cast<float>(data.Depth > 0u ? data.Depth - 1u : 0u) * data.Spacing
    };
    NotifyTerrainModified(data, localMin, localMax, modMask);
}

bool SampleHeightSafeBilinear(const Data& data, float localX, float localZ,
                              float& outWorldLocalY, bool& outHole) noexcept {
    outHole = false;
    if (data.Width < 2u || data.Depth < 2u || data.Spacing <= 1e-5f) return false;
    const float fx = localX / data.Spacing;
    const float fz = localZ / data.Spacing;
    if (fx < 0.0f || fz < 0.0f ||
        fx > static_cast<float>(data.Width - 1u) ||
        fz > static_cast<float>(data.Depth - 1u)) {
        return false;
    }
    const std::uint32_t qx = std::min(static_cast<std::uint32_t>(fx), data.Width - 2u);
    const std::uint32_t qz = std::min(static_cast<std::uint32_t>(fz), data.Depth - 2u);
    const std::size_t qIdx = static_cast<std::size_t>(qz) * (data.Width - 1u) + qx;
    if (!data.HoleQuads.empty() && qIdx < data.HoleQuads.size() && data.HoleQuads[qIdx] != 0u) {
        outHole = true;
    }
    const std::uint32_t x1 = std::min(qx + 1u, data.Width - 1u);
    const std::uint32_t z1 = std::min(qz + 1u, data.Depth - 1u);
    const float tx = fx - static_cast<float>(qx);
    const float tz = fz - static_cast<float>(qz);
    auto hAt = [&](std::uint32_t x, std::uint32_t z) noexcept -> float {
        if (!data.Heights.empty() && data.Heights.size() == std::size_t(data.Width) * data.Depth) {
            return data.Elevation + data.Heights[static_cast<std::size_t>(z) * data.Width + x];
        }
        return data.Elevation;
    };
    const float h00 = hAt(qx, qz), h10 = hAt(x1, qz), h01 = hAt(qx, z1), h11 = hAt(x1, z1);
    const float hx0 = h00 + (h10 - h00) * tx;
    const float hx1 = h01 + (h11 - h01) * tx;
    outWorldLocalY = hx0 + (hx1 - hx0) * tz;
    return true;
}

} // namespace

namespace KiteTerrain::detail {

void BuildTerrainDebugOverlayLines(const Data& data,
                                   const Kite::SDK::Transform& t,
                                   const float observerWorld3[3],
                                   std::uint32_t channelMask,
                                   std::vector<Kite::SDK::DebugLineDesc>& outChunkBounds,
                                   std::vector<Kite::SDK::DebugLineDesc>& outLodColors,
                                   std::vector<Kite::SDK::DebugLineDesc>& outSlopeHeatmap,
                                   std::vector<Kite::SDK::DebugLineDesc>& outPartitionCells,
                                   std::vector<Kite::SDK::DebugLineDesc>& outStreamingRings) {
    if (!data.Valid()) return;
    auto pushColored = [&](std::vector<Kite::SDK::DebugLineDesc>& dst,
                           const float* a, const float* b, float r, float g, float bl) {
        Kite::SDK::DebugLineDesc desc{};
        TransformPoint(t, a, desc.From);
        TransformPoint(t, b, desc.To);
        desc.Color[0] = r; desc.Color[1] = g; desc.Color[2] = bl; desc.Color[3] = 1.f;
        desc.DepthTest = 1u;
        dst.push_back(desc);
    };

    const std::uint32_t cxCount = data.ChunksX();
    const std::uint32_t czCount = data.ChunksZ();
    const std::uint32_t cStep = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    const float yLo = data.Elevation + data.MinHeight;
    const float yHi = data.Elevation + data.MaxHeight;
    const float xzScale = std::max({1e-3f, std::abs(t.Scale[0]), std::abs(t.Scale[2])});
    const float lod0Max = 64.0f * data.Spacing * xzScale;
    const float lod1Max = 160.0f * data.Spacing * xzScale;
    const float lod2Max = 384.0f * data.Spacing * xzScale;

    if (!data.Heights.empty() && ((channelMask & 0x4u) != 0u)) {
        const auto stride = std::max(1u, std::max(data.Width, data.Depth) / 16u);
        for (unsigned z = 0; z < data.Depth; z += stride) {
            for (unsigned x = 0; x < data.Width; x += stride) {
                if (x + 1u < data.Width && z + 1u < data.Depth) {
                    const float a[3]{x * data.Spacing, data.Elevation + data.Heights[std::size_t(z) * data.Width + x], z * data.Spacing};
                    const float hx = (data.Heights[z * data.Width + (x + 1u)] - data.Heights[z * data.Width + x]) / std::max(1e-4f, data.Spacing);
                    const float hz = (data.Heights[(z + 1u) * data.Width + x] - data.Heights[z * data.Width + x]) / std::max(1e-4f, data.Spacing);
                    const float slopeNorm = std::min(1.0f, std::hypot(hx, hz));
                    const float top[3]{a[0], a[1] + 1.5f, a[2]};
                    pushColored(outSlopeHeatmap, a, top, slopeNorm, 1.0f - slopeNorm * 0.8f, 0.1f);
                }
            }
        }
    }

    if ((channelMask & 0x3u) != 0u) {
        const float obsX = observerWorld3 ? observerWorld3[0] : 0.0f;
        const float obsY = observerWorld3 ? observerWorld3[1] : 0.0f;
        const float obsZ = observerWorld3 ? observerWorld3[2] : 0.0f;
        for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
            for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
                const float minX = static_cast<float>(cx * cStep) * data.Spacing;
                const float minZ = static_cast<float>(cz * cStep) * data.Spacing;
                const float maxX = static_cast<float>(std::min((cx + 1u) * cStep, data.Width - 1u)) * data.Spacing;
                const float maxZ = static_cast<float>(std::min((cz + 1u) * cStep, data.Depth - 1u)) * data.Spacing;
                const float c0[3]{minX, yLo, minZ}, c1[3]{maxX, yLo, minZ}, c2[3]{maxX, yLo, maxZ}, c3[3]{minX, yLo, maxZ};
                const float u0[3]{minX, yHi, minZ}, u1[3]{maxX, yHi, minZ}, u2[3]{maxX, yHi, maxZ}, u3[3]{minX, yHi, maxZ};
                if ((channelMask & 0x1u) != 0u) {
                    pushColored(outChunkBounds, c0, c1, 0.9f, 0.7f, 0.1f);
                    pushColored(outChunkBounds, c1, c2, 0.9f, 0.7f, 0.1f);
                    pushColored(outChunkBounds, c2, c3, 0.9f, 0.7f, 0.1f);
                    pushColored(outChunkBounds, c3, c0, 0.9f, 0.7f, 0.1f);
                    pushColored(outChunkBounds, c0, u0, 0.9f, 0.7f, 0.1f);
                    pushColored(outChunkBounds, c2, u2, 0.9f, 0.7f, 0.1f);
                }
                if ((channelMask & 0x2u) != 0u) {
                    const float localCenter[3]{0.5f * (minX + maxX), 0.5f * (yLo + yHi), 0.5f * (minZ + maxZ)};
                    float worldCenter[3]{};
                    TransformPoint(t, localCenter, worldCenter);
                    const float dx = worldCenter[0] - obsX;
                    const float dy = worldCenter[1] - obsY;
                    const float dz = worldCenter[2] - obsZ;
                    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                    float r = 0.95f, g = 0.15f, b = 0.15f;
                    if (dist <= lod0Max) { r = 0.15f; g = 0.90f; b = 0.25f; }
                    else if (dist <= lod1Max) { r = 0.95f; g = 0.85f; b = 0.15f; }
                    else if (dist <= lod2Max) { r = 1.00f; g = 0.45f; b = 0.10f; }
                    pushColored(outLodColors, u0, u1, r, g, b);
                    pushColored(outLodColors, u1, u2, r, g, b);
                    pushColored(outLodColors, u2, u3, r, g, b);
                    pushColored(outLodColors, u3, u0, r, g, b);
                    pushColored(outLodColors, u0, u2, r, g, b);
                }
            }
        }
    }

    if ((channelMask & 0x8u) != 0u) {
        const float cellY = t.Position[1] + yHi + 0.5f;
        const auto* grid = FindWorldGrid(const_cast<Data*>(&data));
        if (grid && (data.WorldGridConfig.Procedural.Enabled || data.EnableStreaming)) {
            const double span = std::max(1.0, grid->TileWorldSpan());
            const float ox = observerWorld3 ? observerWorld3[0] : t.Position[0];
            const float oz = observerWorld3 ? observerWorld3[2] : t.Position[2];
            const auto centerCoord = grid->WorldToTileCoordD(static_cast<double>(ox), static_cast<double>(oz));
            for (std::int32_t dz = -1; dz <= 1; ++dz) {
                for (std::int32_t dx = -1; dx <= 1; ++dx) {
                    const KiteTerrain::TerrainTileCoord tc{centerCoord.X + dx, centerCoord.Z + dz};
                    double tx0 = 0.0, tz0 = 0.0;
                    grid->GetTileOriginD(tc, tx0, tz0);
                    const float fx0 = static_cast<float>(tx0);
                    const float fz0 = static_cast<float>(tz0);
                    const float fx1 = static_cast<float>(tx0 + span);
                    const float fz1 = static_cast<float>(tz0 + span);
                    const bool hasAuthored = grid->HasAuthoredTile(tc) || grid->HasSparseDeltasForTile(tc);
                    const float r = hasAuthored ? 0.95f : 0.15f;
                    const float g = hasAuthored ? 0.75f : 0.85f;
                    const float b = hasAuthored ? 0.20f : 0.95f;
                    auto pushW = [&](float x0, float z0, float x1, float z1) {
                        Kite::SDK::DebugLineDesc desc{};
                        desc.From[0] = x0; desc.From[1] = cellY; desc.From[2] = z0;
                        desc.To[0] = x1;   desc.To[1] = cellY;   desc.To[2] = z1;
                        desc.Color[0] = r; desc.Color[1] = g; desc.Color[2] = b; desc.Color[3] = 1.0f;
                        desc.DepthTest = 1u;
                        outPartitionCells.push_back(desc);
                    };
                    pushW(fx0, fz0, fx1, fz0);
                    pushW(fx1, fz0, fx1, fz1);
                    pushW(fx1, fz1, fx0, fz1);
                    pushW(fx0, fz1, fx0, fz0);
                }
            }
        } else {
            const float maxX = static_cast<float>(data.Width > 0u ? data.Width - 1u : 0u) * data.Spacing;
            const float maxZ = static_cast<float>(data.Depth > 0u ? data.Depth - 1u : 0u) * data.Spacing;
            const float p0[3]{0.0f, yHi + 0.5f, 0.0f}, p1[3]{maxX, yHi + 0.5f, 0.0f};
            const float p2[3]{maxX, yHi + 0.5f, maxZ}, p3[3]{0.0f, yHi + 0.5f, maxZ};
            pushColored(outPartitionCells, p0, p1, 0.15f, 0.85f, 0.95f);
            pushColored(outPartitionCells, p1, p2, 0.15f, 0.85f, 0.95f);
            pushColored(outPartitionCells, p2, p3, 0.15f, 0.85f, 0.95f);
            pushColored(outPartitionCells, p3, p0, 0.15f, 0.85f, 0.95f);
        }
    }

    if ((channelMask & 0x10u) != 0u && data.EnableStreaming) {
        if (const auto* pager = FindStreamPager(const_cast<Data*>(&data))) {
            const float ox = observerWorld3 ? observerWorld3[0] : t.Position[0];
            const float oz = observerWorld3 ? observerWorld3[2] : t.Position[2];
            const float ringY = t.Position[1] + data.Elevation + 2.0f;
            AppendDebugCircleXZ(outStreamingRings, ox, ringY, oz, pager->GetConfig().StreamInRadius, 0.2f, 0.95f, 0.3f);
            AppendDebugCircleXZ(outStreamingRings, ox, ringY, oz, pager->EffectiveStreamOutRadius(), 1.0f, 0.55f, 0.1f);
        }
    }
}

} // namespace KiteTerrain::detail

KITE_PLUGIN_EXPORT bool kite_terrain_set_elevation(void* value, float elevation) noexcept {
    if (!value || !std::isfinite(elevation) || std::abs(elevation) > 1000000.0f) return false;
    auto& data = *static_cast<Data*>(value);
    data.Elevation = elevation;
    data.MarkAllChunksDirty(0x7u);
    SyncModifiedFullTerrain(data, 0x3u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_spacing(void* value, float spacing) noexcept {
    if (!value || !std::isfinite(spacing) || spacing < 0.01f || spacing > 10000.0f) return false;
    auto& data = *static_cast<Data*>(value);
    data.Spacing = spacing;
    data.WorldGridConfig.Spacing = spacing;
    data.MarkAllChunksDirty(0x7u);
    SyncModifiedFullTerrain(data, 0x3u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_recreate_grid(void* value,
                                                  std::uint32_t width,
                                                  std::uint32_t depth,
                                                  std::uint32_t chunkSize,
                                                  std::uint32_t splatRes,
                                                  float spacing,
                                                  float elevation,
                                                  bool enableStreaming,
                                                  bool proceduralEnabled,
                                                  std::uint64_t seed,
                                                  float amplitude,
                                                  float frequency) noexcept {
    auto& st = RuntimeState();
    if (!value || width < 2u || depth < 2u || width > 8192u || depth > 8192u) return false;
    if (!std::isfinite(spacing) || spacing < 0.01f || spacing > 10000.0f) return false;
    if (!std::isfinite(elevation) || std::abs(elevation) > 1000000.0f) return false;

    auto& data = *static_cast<Data*>(value);
    if (auto it = st.StreamPagers.find(&data); it != st.StreamPagers.end()) {
        it->second->Shutdown(st.ProcGeoService, st.SimScaleService, st.Owner, data, MakeStreamingEvictCallback(data));
        st.StreamPagers.erase(it);
    }
    DestroyHeightfieldAtlas(data);
    KiteTerrain::TerrainPhysics::DestroyPhysicsHandles(st.PhysicsService, st.Owner, data);
    KiteTerrain::TerrainMeshBuilder::DestroyRenderHandles(st.ProcGeoService, st.Owner, data);

    data.Width = width;
    data.Depth = depth;
    data.ChunkSize = (chunkSize == 65u) ? 65u : 33u;
    data.SplatResolutionPerChunk = std::clamp(splatRes, 8u, 256u);
    data.Spacing = spacing;
    data.Elevation = elevation;
    data.EnableStreaming = enableStreaming;
    data.WorldGridConfig.TileVertsPerSide = width;
    data.WorldGridConfig.ChunkSize = data.ChunkSize;
    data.WorldGridConfig.SplatResPerChunk = data.SplatResolutionPerChunk;
    data.WorldGridConfig.Spacing = spacing;
    data.WorldGridConfig.Procedural.Enabled = proceduralEnabled;
    data.WorldGridConfig.Procedural.Seed = seed;
    data.WorldGridConfig.Procedural.BaseElevation = 0.0f;
    data.WorldGridConfig.Procedural.Amplitude = std::max(0.0f, amplitude);
    data.WorldGridConfig.Procedural.Frequency = std::max(1e-5f, frequency);

    st.WorldGrids.erase(&data);
    data.Chunks.clear();
    data.EnsureRuntimeStorage(true);

    if (proceduralEnabled) {
        auto* grid = GetOrCreateWorldGrid(data);
        if (!enableStreaming && grid) {
            for (std::uint32_t z = 0u; z < data.Depth; ++z) {
                for (std::uint32_t x = 0u; x < data.Width; ++x) {
                    const double wx = static_cast<double>(x) * spacing;
                    const double wz = static_cast<double>(z) * spacing;
                    data.Heights[static_cast<std::size_t>(z) * data.Width + x] =
                        grid->EvaluateProceduralHeightD(wx, wz);
                }
            }
            data.LayerStack.EnsureBaseCaptured(data);
            data.LayerStack.EnsureBaseSplatsCaptured(data);
        }
    }

    if (enableStreaming) {
        (void)GetOrCreateStreamPager(data);
        return true;
    }

    data.MaterialArraysDirty = true;
    data.HeightfieldAtlasDirty = true;
    data.MarkAllChunksDirty(0x7u);
    SyncModifiedFullTerrain(data, 0x7u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_layer_material(const void* value,
                                                      std::uint32_t layerIdx,
                                                      char* outName,
                                                      std::uint32_t nameCap,
                                                      char* outSurfaceTag,
                                                      std::uint32_t tagCap,
                                                      char* outAlbedoPath,
                                                      std::uint32_t pathCap,
                                                      char* outNormalPath,
                                                      std::uint32_t normalCap,
                                                      char* outOrmPath,
                                                      std::uint32_t ormCap,
                                                      float* outAlbedoRgb3,
                                                      float* outTiling,
                                                      float* outRoughness,
                                                      float* outMetallic) noexcept {
    if (!value) return false;
    const auto& data = *static_cast<const Data*>(value);
    if (layerIdx >= data.Layers.size()) return false;
    const auto& l = data.Layers[layerIdx];
    CopyStringSafe(l.Name, outName, nameCap);
    CopyStringSafe(l.SurfaceTag, outSurfaceTag, tagCap);
    CopyStringSafe(l.AlbedoPath, outAlbedoPath, pathCap);
    CopyStringSafe(l.NormalPath, outNormalPath, normalCap);
    CopyStringSafe(l.ORMPath, outOrmPath, ormCap);
    if (outAlbedoRgb3) {
        outAlbedoRgb3[0] = l.GroundAlbedoRGB[0];
        outAlbedoRgb3[1] = l.GroundAlbedoRGB[1];
        outAlbedoRgb3[2] = l.GroundAlbedoRGB[2];
    }
    if (outTiling) *outTiling = l.TilingScale;
    if (outRoughness) *outRoughness = l.RoughnessScale;
    if (outMetallic) *outMetallic = l.MetallicScale;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_layer_material(void* value,
                                                      std::uint32_t layerIdx,
                                                      const char* name,
                                                      const char* surfaceTag,
                                                      const char* albedoPath,
                                                      const char* normalPath,
                                                      const char* ormPath,
                                                      const float* albedoRgb3,
                                                      float tiling,
                                                      float roughness,
                                                      float metallic) noexcept {
    if (!value || layerIdx >= 8u) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if (layerIdx >= data.Layers.size()) data.Layers.resize(layerIdx + 1u);
    auto& l = data.Layers[layerIdx];
    if (name) l.Name = name;
    if (surfaceTag) l.SurfaceTag = surfaceTag;
    if (albedoPath) l.AlbedoPath = albedoPath;
    if (normalPath) l.NormalPath = normalPath;
    if (ormPath) l.ORMPath = ormPath;
    if (albedoRgb3) l.GroundAlbedoRGB = {albedoRgb3[0], albedoRgb3[1], albedoRgb3[2]};
    if (std::isfinite(tiling) && tiling > 1e-4f) l.TilingScale = tiling;
    if (std::isfinite(roughness)) l.RoughnessScale = std::clamp(roughness, 0.0f, 2.0f);
    if (std::isfinite(metallic)) l.MetallicScale = std::clamp(metallic, 0.0f, 1.0f);
    data.MaterialArraysDirty = true;
    data.HeightfieldAtlasDirty = true;
    data.MarkAllChunksDirty(0x4u);
    SyncTerrainVisualRepresentation(
        data, (data.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap || data.ClipmapConfig.Enabled));
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_get_layer_material_asset(const void* value,
                                                              std::uint32_t layerIdx,
                                                              char* outMaterialPath,
                                                              std::uint32_t pathCap,
                                                              bool* outSyncFromAsset) noexcept {
    if (!value) return false;
    const auto& data = *static_cast<const Data*>(value);
    if (layerIdx >= data.Layers.size()) return false;
    CopyStringSafe(data.Layers[layerIdx].MaterialPath, outMaterialPath, pathCap);
    if (outSyncFromAsset) *outSyncFromAsset = data.Layers[layerIdx].SyncFromMaterialAsset;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_layer_material_asset(void* value,
                                                              std::uint32_t layerIdx,
                                                              const char* materialPath,
                                                              bool syncFromAsset) noexcept {
    if (!value || layerIdx >= 8u) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if (layerIdx >= data.Layers.size()) data.Layers.resize(layerIdx + 1u);
    auto& l = data.Layers[layerIdx];
    l.MaterialPath = materialPath ? materialPath : "";
    l.SyncFromMaterialAsset = syncFromAsset;
    l.SyncedContentHash = 0ull;
    auto& st = RuntimeState();
    if (l.SyncFromMaterialAsset && !l.MaterialPath.empty() && st.AssetIOService && st.Owner != 0u) {
        (void)KiteTerrain::SyncLinkedMaterialAssets(st.AssetIOService, st.Owner, data, true);
    }
    data.MaterialArraysDirty = true;
    data.HeightfieldAtlasDirty = true;
    data.MarkAllChunksDirty(0x4u);
    SyncTerrainVisualRepresentation(
        data, (data.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap || data.ClipmapConfig.Enabled));
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_sync_linked_materials(void* value, bool forceResync) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    auto& st = RuntimeState();
    if (!st.AssetIOService || st.Owner == 0u) return false;
    const bool updated = KiteTerrain::SyncLinkedMaterialAssets(st.AssetIOService, st.Owner, data, forceResync);
    if (updated) {
        SyncTerrainVisualRepresentation(
            data, (data.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap || data.ClipmapConfig.Enabled));
    }
    return updated;
}

KITE_PLUGIN_EXPORT bool kite_terrain_apply_material_asset_to_layer(void* value,
                                                                   std::uint32_t layerIdx,
                                                                   const char* materialAssetPath,
                                                                   bool writePackedOrmPng,
                                                                   char* outStatus,
                                                                   std::uint32_t statusCap) noexcept {
    CopyStringSafe("", outStatus, statusCap);
    if (!value || layerIdx >= 8u) {
        CopyStringSafe("Invalid terrain target or layer index", outStatus, statusCap);
        return false;
    }
    auto& st = RuntimeState();
    KiteTerrain::ResolvedTerrainMaterialAsset resolved{};
    std::string err;
    if (!KiteTerrain::ResolveMaterialAssetForTerrainLayer(
            st.AssetIOService, st.Owner, materialAssetPath, writePackedOrmPng, resolved, err)) {
        CopyStringSafe(err.empty() ? "Failed resolving Material .kiteasset" : err, outStatus, statusCap);
        return false;
    }
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if (layerIdx >= data.Layers.size()) data.Layers.resize(layerIdx + 1u);
    auto& l = data.Layers[layerIdx];
    if (l.SurfaceTag.empty()) l.SurfaceTag = "Terrain";
    KiteTerrain::ApplyResolvedMaterialAssetToLayer(l, resolved);
    l.MaterialPath = materialAssetPath ? materialAssetPath : "";
    l.SyncFromMaterialAsset = true;
    data.MaterialArraysDirty = true;
    data.HeightfieldAtlasDirty = true;
    data.MarkAllChunksDirty(0x4u);
    SyncTerrainVisualRepresentation(
        data, (data.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap || data.ClipmapConfig.Enabled));
    CopyStringSafe(resolved.StatusMessage, outStatus, statusCap);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_set_layer_count(void* value, std::uint32_t count) noexcept {
    if (!value) return false;
    auto& data = *static_cast<Data*>(value);
    const std::uint32_t clamped = std::clamp(count, 1u, 8u);
    const std::size_t oldSize = data.Layers.size();
    data.Layers.resize(clamped);
    for (std::size_t i = oldSize; i < data.Layers.size(); ++i) {
        data.Layers[i].Name = "Layer " + std::to_string(i);
    }
    data.MaterialArraysDirty = true;
    data.HeightfieldAtlasDirty = true;
    data.MarkAllChunksDirty(0x4u);
    SyncTerrainVisualRepresentation(
        data, (data.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap || data.ClipmapConfig.Enabled));
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_import_heightmap_png16(void* value, const char* virtualPath,
                                                            float minHeight, float maxHeight) noexcept {
    auto& st = RuntimeState();
    if (!value || !virtualPath || !st.AssetIOService) return false;
    auto& data = *static_cast<Data*>(value);
    if (!KiteTerrain::TerrainHeightmapIO::ImportHeightmapPng16(
            st.AssetIOService, st.Owner, virtualPath, minHeight, maxHeight, data)) {
        return false;
    }
    data.LayerStack.Clear();
    data.LayerStack.EnsureBaseCaptured(data);
    data.MarkAllChunksDirty(0x7u);
    SyncModifiedFullTerrain(data, 0x3u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_export_heightmap_png16(const void* value, const char* projectRelPath) noexcept {
    auto& st = RuntimeState();
    if (!value || !projectRelPath || !st.AssetIOService) return false;
    return KiteTerrain::TerrainHeightmapIO::ExportHeightmapPng16(
        st.AssetIOService, st.Owner, projectRelPath, *static_cast<const Data*>(value));
}

KITE_PLUGIN_EXPORT bool kite_terrain_import_heightmap_raw16(void* value, const char* virtualPath,
                                                            std::uint32_t width, std::uint32_t depth,
                                                            bool bigEndian, float minHeight, float maxHeight) noexcept {
    auto& st = RuntimeState();
    if (!value || !virtualPath || !st.AssetIOService) return false;
    auto& data = *static_cast<Data*>(value);
    if (!KiteTerrain::TerrainHeightmapIO::ImportHeightmapRaw16(
            st.AssetIOService, st.Owner, virtualPath, width, depth, bigEndian, minHeight, maxHeight, data)) {
        return false;
    }
    data.LayerStack.Clear();
    data.LayerStack.EnsureBaseCaptured(data);
    data.MarkAllChunksDirty(0x7u);
    SyncModifiedFullTerrain(data, 0x3u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_export_heightmap_raw16(const void* value, const char* projectRelPath,
                                                            bool bigEndian) noexcept {
    auto& st = RuntimeState();
    if (!value || !projectRelPath || !st.AssetIOService) return false;
    return KiteTerrain::TerrainHeightmapIO::ExportHeightmapRaw16(
        st.AssetIOService, st.Owner, projectRelPath, bigEndian, *static_cast<const Data*>(value));
}

KITE_PLUGIN_EXPORT bool kite_terrain_import_splatmap_rgba8(void* value, const char* virtualPath,
                                                           std::uint32_t width, std::uint32_t height,
                                                           bool isSecondBank) noexcept {
    auto& st = RuntimeState();
    if (!value || !virtualPath || !st.AssetIOService) return false;
    auto& data = *static_cast<Data*>(value);
    if (!KiteTerrain::TerrainHeightmapIO::ImportSplatmapRGBA8(
            st.AssetIOService, st.Owner, virtualPath, width, height, isSecondBank, data)) {
        return false;
    }
    data.LayerStack.BaseSplat0.clear();
    data.LayerStack.BaseSplat1.clear();
    data.LayerStack.EnsureBaseSplatsCaptured(data);
    data.MarkAllChunksDirty(0x4u);
    SyncModifiedFullTerrain(data, 0x4u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_export_splatmap_rgba8(const void* value, const char* projectRelPath,
                                                           bool isSecondBank, std::uint32_t* outW,
                                                           std::uint32_t* outH) noexcept {
    auto& st = RuntimeState();
    if (!value || !projectRelPath || !st.AssetIOService) return false;
    std::uint32_t w = 0u, h = 0u;
    const bool ok = KiteTerrain::TerrainHeightmapIO::ExportSplatmapRGBA8(
        st.AssetIOService, st.Owner, projectRelPath, isSecondBank, *static_cast<const Data*>(value), w, h);
    if (outW) *outW = w;
    if (outH) *outH = h;
    return ok;
}

KITE_PLUGIN_EXPORT bool kite_terrain_raycast_local(const void* value,
                                                   const float* localOrigin3,
                                                   const float* localDir3,
                                                   float maxDist,
                                                   float* outLocalHit3,
                                                   float* outLocalNormal3) noexcept {
    if (!value || !localOrigin3 || !localDir3 || !outLocalHit3 || maxDist <= 0.0f) return false;
    const auto& data = *static_cast<const Data*>(value);
    if (!data.Valid() || data.Width < 2u || data.Depth < 2u) return false;

    const float dirLen = std::sqrt(localDir3[0] * localDir3[0] + localDir3[1] * localDir3[1] + localDir3[2] * localDir3[2]);
    if (dirLen <= 1e-6f) return false;
    const float dx = localDir3[0] / dirLen;
    const float dy = localDir3[1] / dirLen;
    const float dz = localDir3[2] / dirLen;

    const float boxMin[3]{0.0f, data.Elevation + data.MinHeight - 50.0f, 0.0f};
    const float boxMax[3]{
        static_cast<float>(data.Width - 1u) * data.Spacing,
        data.Elevation + data.MaxHeight + 50.0f,
        static_cast<float>(data.Depth - 1u) * data.Spacing
    };
    const float invD[3]{
        (std::abs(dx) > 1e-8f) ? (1.0f / dx) : 1e8f,
        (std::abs(dy) > 1e-8f) ? (1.0f / dy) : 1e8f,
        (std::abs(dz) > 1e-8f) ? (1.0f / dz) : 1e8f
    };
    const float dVec[3]{dx, dy, dz};
    float tMin = 0.0f;
    float tMax = maxDist;
    for (int a = 0; a < 3; ++a) {
        if (std::abs(dVec[a]) <= 1e-8f) {
            if (localOrigin3[a] < boxMin[a] || localOrigin3[a] > boxMax[a]) return false;
            continue;
        }
        float t0 = (boxMin[a] - localOrigin3[a]) * invD[a];
        float t1 = (boxMax[a] - localOrigin3[a]) * invD[a];
        if (t0 > t1) std::swap(t0, t1);
        tMin = std::max(tMin, t0);
        tMax = std::min(tMax, t1);
        if (tMax < tMin) return false;
    }

    const float step = std::max(0.25f, data.Spacing * 0.5f);
    float prevT = tMin;
    bool prevValid = false;
    bool prevAbove = true;
    for (float t = tMin; t <= tMax + step; t += step) {
        const float ct = std::min(t, tMax);
        const float px = localOrigin3[0] + dx * ct;
        const float py = localOrigin3[1] + dy * ct;
        const float pz = localOrigin3[2] + dz * ct;
        float terrainY = 0.0f;
        bool isHole = false;
        if (SampleHeightSafeBilinear(data, px, pz, terrainY, isHole) && !isHole) {
            const float diff = py - terrainY;
            if (prevValid && prevAbove && diff <= 0.0f) {
                float lo = prevT;
                float hi = ct;
                for (int it = 0; it < 8; ++it) {
                    const float mid = 0.5f * (lo + hi);
                    float my = 0.0f;
                    bool mh = false;
                    const float mx = localOrigin3[0] + dx * mid;
                    const float mz = localOrigin3[2] + dz * mid;
                    if (SampleHeightSafeBilinear(data, mx, mz, my, mh) &&
                        (localOrigin3[1] + dy * mid) > my) {
                        lo = mid;
                    } else {
                        hi = mid;
                    }
                }
                const float finalT = 0.5f * (lo + hi);
                outLocalHit3[0] = localOrigin3[0] + dx * finalT;
                outLocalHit3[2] = localOrigin3[2] + dz * finalT;
                float hy = 0.0f;
                bool hh = false;
                if (!SampleHeightSafeBilinear(data, outLocalHit3[0], outLocalHit3[2], hy, hh)) {
                    hy = localOrigin3[1] + dy * finalT;
                }
                outLocalHit3[1] = hy;
                if (outLocalNormal3) {
                    const float eps = std::max(0.1f, data.Spacing * 0.5f);
                    float hL = hy, hR = hy, hD = hy, hU = hy;
                    bool ign = false;
                    (void)SampleHeightSafeBilinear(data, outLocalHit3[0] - eps, outLocalHit3[2], hL, ign);
                    (void)SampleHeightSafeBilinear(data, outLocalHit3[0] + eps, outLocalHit3[2], hR, ign);
                    (void)SampleHeightSafeBilinear(data, outLocalHit3[0], outLocalHit3[2] - eps, hD, ign);
                    (void)SampleHeightSafeBilinear(data, outLocalHit3[0], outLocalHit3[2] + eps, hU, ign);
                    const float nx = -(hR - hL) / (2.0f * eps);
                    const float nz = -(hU - hD) / (2.0f * eps);
                    const float nLen = std::sqrt(nx * nx + 1.0f + nz * nz);
                    outLocalNormal3[0] = nx / nLen;
                    outLocalNormal3[1] = 1.0f / nLen;
                    outLocalNormal3[2] = nz / nLen;
                }
                return true;
            }
            if (!prevValid && diff <= 0.0f) {
                outLocalHit3[0] = px; outLocalHit3[1] = terrainY; outLocalHit3[2] = pz;
                if (outLocalNormal3) {
                    outLocalNormal3[0] = 0.0f; outLocalNormal3[1] = 1.0f; outLocalNormal3[2] = 0.0f;
                }
                return true;
            }
            prevAbove = (diff > 0.0f);
            prevValid = true;
            prevT = ct;
        } else {
            prevValid = false;
        }
        if (ct >= tMax) break;
    }
    return false;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_build_debug_overlay_lines(const void* value,
                                                                      const float* observerWorld3,
                                                                      std::uint32_t channelMask,
                                                                      Kite::SDK::DebugLineDesc* outLines,
                                                                      std::uint32_t maxLines) noexcept {
    auto& st = RuntimeState();
    if (!value || channelMask == 0u) return 0u;
    const auto& data = *static_cast<const Data*>(value);
    Kite::SDK::Transform t{{0, 0, 0}, {1, 0, 0, 0}, {1, 1, 1}};
    if (st.Services && st.Services->GetTransform && data.SceneId != 0u && data.EntityId != 0u) {
        (void)st.Services->GetTransform(st.Services->User, st.Owner, {data.SceneId, data.EntityId}, &t);
    }
    std::vector<Kite::SDK::DebugLineDesc> cb, lod, slope, part, ring;
    BuildTerrainDebugOverlayLines(data, t, observerWorld3, channelMask, cb, lod, slope, part, ring);
    const std::size_t total = cb.size() + lod.size() + slope.size() + part.size() + ring.size();
    if (!outLines || maxLines == 0u) {
        return static_cast<std::uint32_t>(total);
    }
    std::uint32_t written = 0u;
    auto append = [&](const std::vector<Kite::SDK::DebugLineDesc>& src) {
        for (const auto& l : src) {
            if (written >= maxLines) break;
            outLines[written++] = l;
        }
    };
    append(cb);
    append(lod);
    append(slope);
    append(part);
    append(ring);
    return written;
}

KITE_PLUGIN_EXPORT void* kite_terrain_carve_spline_ex(void* value,
                                                      std::uint64_t splineEntityId,
                                                      std::uint8_t mode,
                                                      float embankmentWidth,
                                                      std::int32_t roadLayerIndex,
                                                      std::int32_t bankLayerIndex,
                                                      float heightOffset,
                                                      float riverDepth,
                                                      float riverBankSlope,
                                                      float bridgeClearance,
                                                      std::uint8_t punchTunnelPortals) noexcept {
    auto& st = RuntimeState();
    if (!value) return nullptr;
    auto& data = *static_cast<Data*>(value);
    auto snap = std::make_unique<KiteTerrain::SplineCarveUndoSnapshot>();
    KiteTerrain::SplineCarveSettings cfg{};
    cfg.EmbankmentWidth = embankmentWidth;
    cfg.RoadLayerIndex = roadLayerIndex;
    cfg.HeightOffset = heightOffset;
    cfg.Mode = static_cast<KiteTerrain::SplineCarveMode>(std::min<std::uint8_t>(mode, 4u));
    cfg.BankLayerIndex = bankLayerIndex;
    cfg.RiverDepthMeters = std::max(0.1f, riverDepth);
    cfg.RiverBankSlopeWidth = std::max(0.25f, riverBankSlope);
    cfg.BridgeClearanceMeters = std::max(0.5f, bridgeClearance);
    cfg.PunchTunnelPortals = (punchTunnelPortals != 0u);
    if (!KiteTerrain::TerrainSplineCarver::CarveSplineIntoTerrain(
            st.Services, st.BusService, st.Owner, data, splineEntityId, cfg, *snap)) {
        return nullptr;
    }
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
        st.Services, st.ProcGeoService, st.Owner, data, false, st.AssetIOService);
    if (data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, data, false);
    }
    NotifyTerrainModified(data, snap->BoundsMin, snap->BoundsMax, snap->ModificationMask);
    return snap.release();
}

KITE_PLUGIN_EXPORT void* kite_terrain_carve_spline_tiles_only(void* value,
                                                              std::uint64_t splineEntityId,
                                                              float embankmentWidth,
                                                              std::int32_t roadLayerIndex,
                                                              float heightOffset) noexcept {
    auto& st = RuntimeState();
    if (!value) return nullptr;
    auto& data = *static_cast<Data*>(value);
    auto snap = std::make_unique<KiteTerrain::SplineCarveUndoSnapshot>();
    KiteTerrain::SplineCarveSettings cfg{};
    cfg.EmbankmentWidth = embankmentWidth;
    cfg.RoadLayerIndex = roadLayerIndex;
    cfg.HeightOffset = heightOffset;
    if (!KiteTerrain::TerrainSplineCarver::CarveSplineIntoTerrain(
            st.Services, st.BusService, st.Owner, data, splineEntityId, cfg, *snap)) {
        return nullptr;
    }
    return snap.release();
}

KITE_PLUGIN_EXPORT void* kite_terrain_carve_junction_ex(void* value,
                                                        std::uint64_t junctionEntityId,
                                                        std::uint8_t mode,
                                                        float embankmentWidth,
                                                        std::int32_t roadLayerIndex,
                                                        std::int32_t bankLayerIndex,
                                                        float heightOffset,
                                                        float riverDepth,
                                                        float riverBankSlope,
                                                        float bridgeClearance) noexcept {
    auto& st = RuntimeState();
    if (!value) return nullptr;
    auto& data = *static_cast<Data*>(value);
    auto snap = std::make_unique<KiteTerrain::SplineCarveUndoSnapshot>();
    KiteTerrain::SplineCarveSettings cfg{};
    cfg.EmbankmentWidth = embankmentWidth;
    cfg.RoadLayerIndex = roadLayerIndex;
    cfg.HeightOffset = heightOffset;
    cfg.Mode = static_cast<KiteTerrain::SplineCarveMode>(std::min<std::uint8_t>(mode, 4u));
    cfg.BankLayerIndex = bankLayerIndex;
    cfg.RiverDepthMeters = std::max(0.1f, riverDepth);
    cfg.RiverBankSlopeWidth = std::max(0.25f, riverBankSlope);
    cfg.BridgeClearanceMeters = std::max(0.5f, bridgeClearance);
    if (!KiteTerrain::TerrainSplineCarver::CarveJunctionIntoTerrain(
            st.Services, st.BusService, st.Owner, data, junctionEntityId, cfg, *snap)) {
        return nullptr;
    }
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
        st.Services, st.ProcGeoService, st.Owner, data, false, st.AssetIOService);
    if (data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, data, false);
    }
    NotifyTerrainModified(data, snap->BoundsMin, snap->BoundsMax, snap->ModificationMask);
    return snap.release();
}

KITE_PLUGIN_EXPORT void kite_terrain_set_spline_debounce_sec(float seconds) noexcept {
    RuntimeState().SplineRefreshDebounceSec = std::clamp(seconds, 0.0f, 5.0f);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_flush_pending_spline_refreshes(std::uint64_t sceneId,
                                                                           bool forceImmediate) noexcept {
    return FlushPendingSplineRefreshes(sceneId, forceImmediate);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_sync_linked_transforms(void* value) noexcept {
    if (!value) return 0u;
    return SyncLinkedSplineTransforms(*static_cast<Data*>(value));
}

KITE_PLUGIN_EXPORT void kite_terrain_get_spline_refresh_stats(std::uint64_t* outExecuted,
                                                              std::uint64_t* outCoalesced) noexcept {
    const auto& st = RuntimeState();
    if (outExecuted) *outExecuted = st.SplineRefreshExecutedCount;
    if (outCoalesced) *outCoalesced = st.SplineRefreshCoalescedCount;
}

KITE_PLUGIN_EXPORT bool kite_terrain_has_cooked_physics(const void* value) noexcept {
    return value && static_cast<const Data*>(value)->CookedPhysicsBodyId != 0u;
}

KITE_PLUGIN_EXPORT bool kite_terrain_has_loaded_hlod(void* value) noexcept {
    if (!value) return false;
    auto* pager = FindStreamPager(static_cast<Data*>(value));
    return pager && !pager->GetHlodSet().GetSuperChunks().empty();
}
