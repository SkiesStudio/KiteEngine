#pragma once

#include <Kite/RHIObjectPicker.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/Log.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <algorithm>
#include <filesystem>
#include <span>
#include <unordered_set>


namespace Kite::Detail {

    constexpr uint32_t kPickFlagCutout = 1u << 0;
    constexpr uint32_t kPickFlagHasAlbedoMap = 1u << 1;
    constexpr uint32_t kPickFlagAuthoredUVTransform = 1u << 2;

    inline size_t CullModeIndex(CullMode cull) {
        switch (cull) {
            case CullMode::Back: return 1u;
            case CullMode::Front: return 2u;
            case CullMode::None:
            default: return 0u;
        }
    }

    inline nri::CullMode ToNRICullMode(size_t index) {
        switch (index) {
            case 1u: return nri::CullMode::BACK;
            case 2u: return nri::CullMode::FRONT;
            case 0u:
            default: return nri::CullMode::NONE;
        }
    }

    struct PickDrawCmd {
        uint32_t PickSlot = 0;
        glm::mat4 WorldTransform{ 1.0f };
        std::shared_ptr<const RHI::RHIMeshView> Mesh;
        std::shared_ptr<const RHI::RHISkinnedMeshView> SkinnedMesh;
        uint32_t LODIndex = 0;
        uint32_t SubmeshIndex = 0;
        uint32_t SkinDrawCBOffset = 0;
        uint32_t VFXDrawCBOffset = 0;
        uint32_t ParticleCount = 1;
        size_t CullIdx = 0;
        uint32_t Flags = 0;
        float AlphaCutoff = 0.5f;
        float BaseAlpha = 1.0f;
        glm::vec4 UVScaleOffset{ 1.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 TileOffset{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 LODDitherParams{ 0.0f };
        nri::DescriptorSet* AlbedoSet = nullptr;
        bool IsSkinned = false;
        bool IsParticleMesh = false;
    };

} // namespace Kite::Detail
