#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <type_traits>

namespace Kite {

    inline constexpr uint32_t kRTInstanceFlagCutout          = (1u << 0);
    inline constexpr uint32_t kRTInstanceFlagTwoSided        = (1u << 1);
    inline constexpr uint32_t kRTInstanceFlagDynamicSkinned  = (1u << 2);
    inline constexpr uint32_t kRTInstanceFlagAllowCameraDecal = (1u << 3);
    inline constexpr uint32_t kRTInstanceFlagUsedRTPRProxy   = (1u << 4);
    inline constexpr uint32_t kRTInstanceFlagFoliage         = (1u << 5);

    // Hardware TLAS instance inclusion mask bits (8-bit NRI/DXR/VK instanceMask)
    inline constexpr uint8_t kRTMaskShadowCaster      = (1u << 0);
    inline constexpr uint8_t kRTMaskReflectionVisible = (1u << 1);
    inline constexpr uint8_t kRTMaskGIContributor     = (1u << 2);
    inline constexpr uint8_t kRTMaskPrimaryDebug      = (1u << 3);
    inline constexpr uint8_t kRTMaskAll               = 0xFFu;

    enum class RTParticipationMode : uint8_t {
        Default       = 0,
        ForceInclude  = 1,
        ExcludeFromRT = 2
    };

    struct alignas(16) GPURayTracingInstanceMeta {
        uint32_t MaterialIndex = 0u;
        uint32_t InstanceFlags = 0u;
        float    AlphaCutoff = 0.5f;
        uint32_t EntityID = 0u;

        uint32_t TriVertexOffset = 0u;
        uint32_t TriIndexOffset = 0u;
        uint32_t VertexCount = 0u;
        uint32_t TriangleCount = 0u;
    };
    static_assert(sizeof(GPURayTracingInstanceMeta) == 32 &&
                  std::is_standard_layout_v<GPURayTracingInstanceMeta> &&
                  std::is_trivially_copyable_v<GPURayTracingInstanceMeta>);

    struct alignas(8) GPURayTracingVertexAttr {
        glm::vec2 TexCoord{ 0.0f };
        uint32_t  PackedNormalOct = 0u;
        uint32_t  PackedColor = 0xFFFFFFFFu;
    };
    static_assert(sizeof(GPURayTracingVertexAttr) == 16 &&
                  std::is_standard_layout_v<GPURayTracingVertexAttr> &&
                  std::is_trivially_copyable_v<GPURayTracingVertexAttr>);

    struct RayTracingBuildConfig {
        uint32_t MaxTLASInstances = 8192u;
        uint32_t MaxStaticBLASBuildsPerFrame = 32u;
        uint32_t MaxCompactionsPerFrame = 8u;
        float    MaxRayDistanceMeters = 250.0f;
        float    FoliageCullDistanceMeters = 90.0f;
        bool     PreferRTPRProxy = true;
        bool     EnableCompaction = true;
        bool     IncludeSkeletalRefit = true;
        bool     IncludeFoliageInstances = true;
    };

    struct RayTracingASTelemetry {
        bool     Active = false;
        bool     TLASBuilt = false;
        bool     FallbackToRaster = false;
        uint32_t CachedStaticBLASCount = 0u;
        uint32_t StaticBLASBuildsThisFrame = 0u;
        uint32_t UsedRTPRProxyCount = 0u;
        uint32_t FallbackToBaseCount = 0u;
        uint32_t PendingCompactionCount = 0u;
        uint32_t CompletedCompactionCount = 0u;
        uint32_t ActiveDynamicBLASRefits = 0u;
        uint32_t OmittedVertexSkinnedCount = 0u;
        uint32_t TLASInstanceCount = 0u;
        uint32_t CulledInstanceCount = 0u;
        uint32_t FoliageInstanceCount = 0u;
        uint32_t MaterialLUTEntryCount = 0u;
        uint64_t BLASMemoryBytes = 0ull;
        uint64_t TLASMemoryBytes = 0ull;
        uint64_t ScratchMemoryBytes = 0ull;
        uint64_t FrameIndex = 0ull;
        std::string Diagnostic;
    };

} // namespace Kite
