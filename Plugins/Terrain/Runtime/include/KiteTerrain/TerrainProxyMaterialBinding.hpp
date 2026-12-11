#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace KiteTerrain {

// Binds built-in M_TerrainSplat (or explicit MaterialPath) plus ChunkSliceIndex, LayerCount,
// TilingScale, and splat/layer Texture2DArrays; falls back to ProceduralWorldChecker until
// at least one terrain layer has an authored texture path.
inline void UploadProxyMaterialOverrides(const Kite::SDK::ProceduralGeometryService* procGeo,
                                         std::uint64_t owner,
                                         const NativeTerrain& terrain,
                                         std::uint64_t proxyId,
                                         std::uint32_t sliceIdx,
                                         std::uint32_t chunkIdx = 0u) {
    if (!procGeo || !procGeo->SetProxyMaterialAndOverrides || proxyId == 0u) return;

    std::array<Kite::SDK::ProceduralScalarOverridePOD, 8> scalars{};
    auto fillScalar = [&](std::uint32_t idx, const char* name, std::uint32_t comps,
                          float x, float y = 0.0f, float z = 0.0f, float w = 0.0f) {
        scalars[idx].StructSize = sizeof(scalars[idx]);
        scalars[idx].Version = Kite::SDK::Version;
        scalars[idx].Name = name;
        scalars[idx].ComponentCount = comps;
        scalars[idx].Value[0] = x;
        scalars[idx].Value[1] = y;
        scalars[idx].Value[2] = z;
        scalars[idx].Value[3] = w;
    };
    fillScalar(0u, "ChunkSliceIndex", 1u, static_cast<float>(sliceIdx));
    fillScalar(1u, "LayerCount", 1u, static_cast<float>(terrain.Layers.size()));

    bool hasAnyLayerTexture = false;
    float baseTilingScale = !terrain.Layers.empty() ? terrain.Layers[0].TilingScale : 0.25f;
    float maxDispMag = 0.0f;
    float maxDispCenter = 0.5f;
    for (const auto& layer : terrain.Layers) {
        if (!layer.AlbedoPath.empty() || !layer.NormalPath.empty() || !layer.ORMPath.empty() ||
            !layer.HeightPath.empty() || layer.HasSeparateMaps) {
            if (!hasAnyLayerTexture) baseTilingScale = layer.TilingScale;
            hasAnyLayerTexture = true;
        }
        if ((layer.ReliefMode == 2u || layer.ReliefMode == 3u) && layer.DisplacementMagnitude > maxDispMag) {
            maxDispMag = layer.DisplacementMagnitude;
            maxDispCenter = layer.DisplacementCenter;
        }
    }
    if (!std::isfinite(baseTilingScale) || baseTilingScale <= 1e-4f) {
        baseTilingScale = 0.25f;
    }

    const char* effectiveMaterialPath = nullptr;
    std::uint32_t scalarCount = 2u;
    if (terrain.MaterialPath.empty() && !hasAnyLayerTexture) {
        fillScalar(2u, "ProceduralWorldChecker", 1u, 1.0f / std::max(0.25f, terrain.Spacing));
        scalarCount = 3u;
    } else {
        effectiveMaterialPath = terrain.MaterialPath.empty()
            ? "builtin://terrain/M_TerrainSplat"
            : terrain.MaterialPath.c_str();
        fillScalar(2u, "TilingScale", 1u, baseTilingScale);
        scalarCount = 3u;
        if (maxDispMag > 1e-5f) {
            fillScalar(scalarCount++, "DisplacementMagnitude", 1u, maxDispMag);
            fillScalar(scalarCount++, "DisplacementCenter", 1u, maxDispCenter);
            auto tileOf = [&](std::size_t i) {
                return (i < terrain.Layers.size() && terrain.Layers[i].TilingScale > 1e-4f)
                    ? terrain.Layers[i].TilingScale : baseTilingScale;
            };
            fillScalar(scalarCount++, "TerrainLayerTiling0", 4u, tileOf(0u), tileOf(1u), tileOf(2u), tileOf(3u));
            fillScalar(scalarCount++, "TerrainLayerTiling1", 4u, tileOf(4u), tileOf(5u), tileOf(6u), tileOf(7u));
            const std::uint32_t cxCount = std::max(1u, terrain.ChunksX());
            const std::uint32_t czCount = std::max(1u, terrain.ChunksZ());
            const std::uint32_t cx = chunkIdx % cxCount;
            const std::uint32_t cz = std::min(czCount - 1u, chunkIdx / cxCount);
            const float invX = 1.0f / static_cast<float>(cxCount);
            const float invZ = 1.0f / static_cast<float>(czCount);
            fillScalar(scalarCount++, "TerrainChunkSplatRect", 4u,
                       static_cast<float>(cx) * invX, static_cast<float>(cz) * invZ, invX, invZ);
        }
    }

    std::array<Kite::SDK::ProceduralTextureBindingPOD, 8> bindings{};
    std::uint32_t bindCount = 0u;
    auto pushBind = [&](const char* slot, std::uint64_t texId) {
        if (texId == 0u || bindCount >= bindings.size()) return;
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
    if (maxDispMag > 1e-5f) {
        pushBind("TerrainTessHeightAtlas", terrain.TessHeightAtlasTexId);
        pushBind("TerrainTessSplatAtlas", terrain.Splat0Atlas2DTexId);
        pushBind("TerrainTessSplat1Atlas", terrain.Splat1Atlas2DTexId);
    }

    (void)procGeo->SetProxyMaterialAndOverrides(
        procGeo->User, owner, terrain.SceneId, proxyId,
        effectiveMaterialPath,
        scalars.data(), scalarCount, bindings.data(), bindCount);
}

} // namespace KiteTerrain
