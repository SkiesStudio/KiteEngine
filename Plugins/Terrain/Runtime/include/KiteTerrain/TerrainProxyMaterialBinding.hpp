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
                                         std::uint32_t sliceIdx) {
    if (!procGeo || !procGeo->SetProxyMaterialAndOverrides || proxyId == 0u) return;

    std::array<Kite::SDK::ProceduralScalarOverridePOD, 4> scalars{};
    scalars[0].StructSize = sizeof(scalars[0]);
    scalars[0].Version = Kite::SDK::Version;
    scalars[0].Name = "ChunkSliceIndex";
    scalars[0].ComponentCount = 1u;
    scalars[0].Value[0] = static_cast<float>(sliceIdx);

    scalars[1].StructSize = sizeof(scalars[1]);
    scalars[1].Version = Kite::SDK::Version;
    scalars[1].Name = "LayerCount";
    scalars[1].ComponentCount = 1u;
    scalars[1].Value[0] = static_cast<float>(terrain.Layers.size());

    bool hasAnyLayerTexture = false;
    float baseTilingScale = !terrain.Layers.empty() ? terrain.Layers[0].TilingScale : 0.25f;
    for (const auto& layer : terrain.Layers) {
        if (!layer.AlbedoPath.empty() || !layer.NormalPath.empty() || !layer.ORMPath.empty()) {
            hasAnyLayerTexture = true;
            baseTilingScale = layer.TilingScale;
            break;
        }
    }
    if (!std::isfinite(baseTilingScale) || baseTilingScale <= 1e-4f) {
        baseTilingScale = 0.25f;
    }

    const char* effectiveMaterialPath = nullptr;
    std::uint32_t scalarCount = 2u;
    if (terrain.MaterialPath.empty() && !hasAnyLayerTexture) {
        scalars[2].StructSize = sizeof(scalars[2]);
        scalars[2].Version = Kite::SDK::Version;
        scalars[2].Name = "ProceduralWorldChecker";
        scalars[2].ComponentCount = 1u;
        scalars[2].Value[0] = 1.0f / std::max(0.25f, terrain.Spacing);
        scalarCount = 3u;
    } else {
        effectiveMaterialPath = terrain.MaterialPath.empty()
            ? "builtin://terrain/M_TerrainSplat"
            : terrain.MaterialPath.c_str();
        scalars[2].StructSize = sizeof(scalars[2]);
        scalars[2].Version = Kite::SDK::Version;
        scalars[2].Name = "TilingScale";
        scalars[2].ComponentCount = 1u;
        scalars[2].Value[0] = baseTilingScale;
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
        effectiveMaterialPath,
        scalars.data(), scalarCount, bindings.data(), bindCount);
}

} // namespace KiteTerrain
