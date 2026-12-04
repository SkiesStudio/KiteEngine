#pragma once

#include <Kite/Types.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Kite {

    inline constexpr uint32_t kMaxDecalsPerView = 256u;
    inline constexpr uint32_t kMaxDecalsPerTile = 32u;
    inline constexpr uint32_t kDecalTileSizePx = 16u;
    inline constexpr uint32_t kInvalidDecalMaterialIndex = 0xFFFFFFFFu;
    inline constexpr uint32_t kDefaultDecalReceiverMask = 0xFFFFFFFFu;

    inline constexpr RHI::RHITextureFormat kDBufferBaseColorFormat = RHI::RHITextureFormat::RGBA16_FLOAT;
    inline constexpr RHI::RHITextureFormat kDBufferNormalFormat = RHI::RHITextureFormat::RGBA16_FLOAT;
    inline constexpr RHI::RHITextureFormat kDBufferRoughMetalWeightFormat = RHI::RHITextureFormat::RGBA8_UNORM;
    inline constexpr RHI::RHITextureFormat kDecalCorrespondenceHashFormat = RHI::RHITextureFormat::R32_UINT;

    /// Byte-locked 160-byte projected decal descriptor matching `GPUDecalVolume` in `DecalCommon.hlsli`.
    struct alignas(16) GPUDecalVolume {
        glm::vec4 WorldToLocalRow0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 WorldToLocalRow1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 WorldToLocalRow2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 WorldToLocalRow3{ 0.0f, 0.0f, 0.0f, 1.0f };
        glm::vec4 BoundsSphere{ 0.0f };
        glm::vec4 AlbedoTintAndOpacity{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec4 MaterialAndFadeParams{ 0.5f, 0.0f, 1.0f, 0.0f };
        glm::uvec4 TextureHandlesAndFlags{ kInvalidDecalMaterialIndex, kInvalidDecalMaterialIndex, kInvalidDecalMaterialIndex, 0u };
        glm::uvec4 MaskAndCorrespondence{ kDefaultDecalReceiverMask, 0u, 0u, 0u };
        glm::vec4 UVScaleOffset{ 1.0f, 1.0f, 0.0f, 0.0f };
    };

    static_assert(sizeof(GPUDecalVolume) == 160, "GPUDecalVolume must be 160 bytes");
    static_assert(offsetof(GPUDecalVolume, WorldToLocalRow0) == 0);
    static_assert(offsetof(GPUDecalVolume, WorldToLocalRow1) == 16);
    static_assert(offsetof(GPUDecalVolume, WorldToLocalRow2) == 32);
    static_assert(offsetof(GPUDecalVolume, WorldToLocalRow3) == 48);
    static_assert(offsetof(GPUDecalVolume, BoundsSphere) == 64);
    static_assert(offsetof(GPUDecalVolume, AlbedoTintAndOpacity) == 80);
    static_assert(offsetof(GPUDecalVolume, MaterialAndFadeParams) == 96);
    static_assert(offsetof(GPUDecalVolume, TextureHandlesAndFlags) == 112);
    static_assert(offsetof(GPUDecalVolume, MaskAndCorrespondence) == 128);
    static_assert(offsetof(GPUDecalVolume, UVScaleOffset) == 144);

    /// Byte-locked 256-byte pass constants matching `DecalPassConstants` in `DecalCommon.hlsli`.
    struct alignas(16) DecalPassConstants {
        glm::mat4 InvViewProjection{ 1.0f };
        glm::mat4 ViewProjection{ 1.0f };
        glm::vec4 CameraPosAndFade{ 0.0f, 0.0f, 0.0f, 1.0f };
        glm::vec4 ViewportAndTileParams{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::uvec4 TileGridAndCounts{ 1u, 1u, 0u, 0u };
        glm::vec4 ViewForwardAndBias{ 0.0f, 0.0f, -1.0f, 0.0005f };
        glm::vec4 Reserved0{ 0.0f };
        glm::vec4 Reserved1{ 0.0f };
        glm::vec4 Reserved2{ 0.0f };
        glm::vec4 Reserved3{ 0.0f };
    };

    static_assert(sizeof(DecalPassConstants) == 256, "DecalPassConstants must be 256 bytes");
    static_assert(offsetof(DecalPassConstants, InvViewProjection) == 0);
    static_assert(offsetof(DecalPassConstants, ViewProjection) == 64);
    static_assert(offsetof(DecalPassConstants, CameraPosAndFade) == 128);
    static_assert(offsetof(DecalPassConstants, ViewportAndTileParams) == 144);
    static_assert(offsetof(DecalPassConstants, TileGridAndCounts) == 160);
    static_assert(offsetof(DecalPassConstants, ViewForwardAndBias) == 176);

    struct DecalOverflowTelemetry {
        uint32_t ActiveViewDecals = 0u;
        uint32_t OmittedViewDecals = 0u;
        uint32_t TileOverflowCount = 0u;
        uint32_t MaxTileDecalOccupancy = 0u;
    };

    struct DecalViewCandidateRank {
        uint32_t SourceIndex = 0u;
        int32_t SortOrder = 0;
        float DistanceSq = 0.0f;
        uint32_t StableKey = 0u;
    };

    /// Selects up to `maxCount` highest-priority visible decals deterministically.
    /// Higher `SortOrder` wins; ties break toward closer distance, then lower `StableKey`.
    inline std::vector<uint32_t> SelectHighestPriorityViewDecals(
        std::vector<DecalViewCandidateRank> candidates,
        uint32_t maxCount,
        DecalOverflowTelemetry* outTelemetry = nullptr) {
        const uint32_t cap = (std::min)(maxCount, kMaxDecalsPerView);
        std::sort(candidates.begin(), candidates.end(), [](const DecalViewCandidateRank& a, const DecalViewCandidateRank& b) {
            if (a.SortOrder != b.SortOrder) return a.SortOrder > b.SortOrder;
            if (a.DistanceSq != b.DistanceSq) return a.DistanceSq < b.DistanceSq;
            if (a.StableKey != b.StableKey) return a.StableKey < b.StableKey;
            return a.SourceIndex < b.SourceIndex;
        });
        const uint32_t total = static_cast<uint32_t>(candidates.size());
        const uint32_t kept = (std::min)(total, cap);
        std::vector<uint32_t> selected;
        selected.reserve(kept);
        for (uint32_t i = 0u; i < kept; ++i) {
            selected.push_back(candidates[i].SourceIndex);
        }
        if (outTelemetry) {
            outTelemetry->ActiveViewDecals = kept;
            outTelemetry->OmittedViewDecals = total - kept;
        }
        return selected;
    }

    inline int32_t ComputeEffectiveDecalSortOrder(int32_t priority, int32_t sortOrder) {
        return (priority != 0) ? priority : sortOrder;
    }

    inline uint32_t PackDecalGPUFlags(DecalChannelMask channelMask,
                                      DecalNormalBlendMode normalBlendMode,
                                      int32_t effectiveSortOrder,
                                      bool affectStaticMeshes = true,
                                      bool affectSkeletalMeshes = true,
                                      bool overrideRoughness = false,
                                      bool overrideMetallic = false) {
        const uint32_t clampedOrder =
            static_cast<uint32_t>(std::clamp(effectiveSortOrder, -32768, 32767) + 32768) & 0xFFFFu;
        return (static_cast<uint32_t>(channelMask) & 0xFu) |
               ((static_cast<uint32_t>(normalBlendMode) & 0x1u) << 4u) |
               ((affectStaticMeshes ? 1u : 0u) << 5u) |
               ((affectSkeletalMeshes ? 1u : 0u) << 6u) |
               ((overrideRoughness ? 1u : 0u) << 7u) |
               ((overrideMetallic ? 1u : 0u) << 8u) |
               (clampedOrder << 16u);
    }

} // namespace Kite
