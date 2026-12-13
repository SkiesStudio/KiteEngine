#pragma once
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>

namespace Kite::Passes::Detail {
    // Displacement-only textures can disappear from fragment reflection. Preserve
    // the authored input independently of the surface shader's descriptor list.
    inline std::shared_ptr<const RHI::RHITexture> GraphHeightOverride(
        const RenderMaterialRecord& material, MaterialTextureCache* cache) {
        if (!material.UsesDisplacement && material.MaxDisplacementExtent <= 1e-5f) return {};
        for (const auto& ov : material.ProceduralTextureOverrides)
            if (ov.SlotName == "HeightMap" && ov.Texture && ov.Texture->IsValid()) return ov.Texture;
        if (cache) {
            for (const auto& ov : material.GraphTextureOverrides)
                if (ov.ParameterName == "HeightMap" && !ov.TexturePath.empty())
                    return cache->Get(ov.TexturePath, false);
        }
        return {};
    }

    inline glm::vec4 GraphHeightUV(const RenderMaterialRecord& material) {
        glm::vec4 uv(material.UVScale, material.UVOffset);
        for (const auto& ov : material.GraphOverrides) {
            if (ov.Type != RenderGraphOverrideType::Float2) continue;
            if (ov.Name == "UVTiling") { uv.x = ov.Value[0]; uv.y = ov.Value[1]; }
            if (ov.Name == "UVOffset") { uv.z = ov.Value[0]; uv.w = ov.Value[1]; }
        }
        return uv;
    }

    template<class Register>
    inline void BindTerrainHeight(const RenderMaterialRecord& material,
        RHI::GPUBindlessMaterialRecord& outMatRec, RHI::GPUMaterialReliefRecord& reliefRec, Register bind) {
        const RHI::RHITexture* terrainHAtlas = nullptr;
        const RHI::RHITexture* terrainSplat0 = nullptr;
        const RHI::RHITexture* terrainSplat1 = nullptr;
        for (const auto& pov : material.ProceduralTextureOverrides) {
            if (pov.SlotName == "TerrainTessHeightAtlas") terrainHAtlas = pov.Texture.get();
            else if (pov.SlotName == "TerrainTessSplatAtlas") terrainSplat0 = pov.Texture.get();
            else if (pov.SlotName == "TerrainTessSplat1Atlas") terrainSplat1 = pov.Texture.get();
        }
        if (terrainHAtlas && terrainSplat0) {
            const uint32_t hIdx = bind(terrainHAtlas);
            const uint32_t s0Idx = bind(terrainSplat0);
            const uint32_t s1Idx = terrainSplat1 ? bind(terrainSplat1) : 0u;
            if (hIdx != 0u && s0Idx != 0u) {
                outMatRec.TextureIndices0.x = s0Idx;
                outMatRec.TextureIndices0.y = s1Idx;
                reliefRec.HeightMapAndMeta.x = hIdx;
                reliefRec.HeightMapAndMeta.z |= RHI::kMaterialReliefFlagTerrainAtlas;
                outMatRec.BaseColor = material.HasTerrainTessMetadata
                    ? material.TerrainLayerTiling0 : glm::vec4(0.25f);
                outMatRec.SecondaryColor = material.HasTerrainTessMetadata
                    ? material.TerrainLayerTiling1 : glm::vec4(0.25f);
                outMatRec.PBRParams = material.HasTerrainTessMetadata
                    ? material.TerrainChunkSplatRect : glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
                outMatRec.ExtraMaterial.x = 1.0f;
                for (const auto& gov : material.GraphOverrides) {
                    if (gov.Name == "LayerCount") {
                        outMatRec.ExtraMaterial.x = gov.Value[0];
                        break;
                    }
                }
            }
        }
    }
}
