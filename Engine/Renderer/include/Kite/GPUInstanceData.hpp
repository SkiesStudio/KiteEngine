#pragma once

#include <Kite/Types.hpp>
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>

namespace Kite {

    inline constexpr uint32_t kGPUInstanceFlagVisible          = 1u << 0;
    inline constexpr uint32_t kGPUInstanceFlagCastsShadows     = 1u << 1;
    inline constexpr uint32_t kGPUInstanceFlagHasMotionHistory = 1u << 2;
    inline constexpr uint32_t kGPUInstanceFlagIsSkinned        = 1u << 3;
    inline constexpr uint32_t kGPUInstanceFlagTwoSided         = 1u << 4;
    inline constexpr uint32_t kGPUInstanceFlagHasMeshlets      = 1u << 5;
    inline constexpr uint32_t kGPUInstanceFlagCutout           = 1u << 6;
    inline constexpr uint32_t kGPUInstanceFlagForceLOD0        = 1u << 7;
    inline constexpr uint32_t kGPUInstanceFlagArenaResident    = 1u << 8;
    inline constexpr uint32_t kGPUInstanceFlagHasClusterDAG    = 1u << 9;
    inline constexpr uint32_t kGPUInstanceFlagHasWPO           = 1u << 10;
    inline constexpr uint32_t kGPUInstanceFlagShadowNearOnly   = 1u << 11;
    inline constexpr uint32_t kGPUInstanceFlagInstancedFoliage     = 1u << 12;
    inline constexpr uint32_t kGPUInstanceFlagDeformedArena        = 1u << 13;
    inline constexpr uint32_t kGPUInstanceFlagHasVPAGStreaming     = 1u << 14;
    inline constexpr uint32_t kGPUInstanceFlagHasDisplacement      = 1u << 15;
    inline constexpr uint32_t kGPUInstanceFlagHasLightChannelMask  = 1u << 16;

    inline constexpr uint32_t kGPUPipelineBucketOpaqueCullNone  = 0u;
    inline constexpr uint32_t kGPUPipelineBucketOpaqueCullBack  = 1u;
    inline constexpr uint32_t kGPUPipelineBucketOpaqueCullFront = 2u;
    inline constexpr uint32_t kGPUPipelineBucketCutoutCullNone  = 3u;
    inline constexpr uint32_t kGPUPipelineBucketCutoutCullBack  = 4u;
    inline constexpr uint32_t kGPUPipelineBucketCutoutCullFront = 5u;
    inline constexpr uint32_t kGPUPipelineBucketWPOBase         = 6u;
    inline constexpr uint32_t kMaxActiveWPOPassSlots            = 16u;
    inline constexpr uint32_t kGPUPipelineBucketWildcard        = 0xFFFFFFFEu;
    inline constexpr uint32_t kGPUPipelineBucketFallbackDirect  = 0xFFFFFFFFu;
    inline constexpr uint32_t kDefaultGPUInstanceDecalReceiverMask = 0xFFFFFFFFu;

    /// Byte-locked 256-byte per-instance GPU descriptor shared with `GPUInstanceCommon.hlsli` (`space8`).
    struct alignas(16) GPUInstanceData {
        glm::vec4 WorldCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 WorldCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 WorldCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 WorldCol3{ 0.0f, 0.0f, 0.0f, 1.0f };

        glm::vec4 PrevWorldCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 PrevWorldCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 PrevWorldCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 PrevWorldCol3{ 0.0f, 0.0f, 0.0f, 1.0f };

        glm::vec4 WorldBoundsSphere{ 0.0f };      // xyz = center, w = radius
        glm::vec4 LocalBoundsMinAndScale{ 0.0f }; // xyz = localMin, w = maxAxisScale
        glm::vec4 LocalBoundsMaxAndPad{ 0.0f };   // xyz = localMax, w = maxWPOExtent (world space inflation)

        glm::uvec4 IdentityAndGeneration{ 0u };   // x = EntityID, y = UUIDLo, z = UUIDHi, w = InstanceGeneration
        glm::uvec4 ArenaOffsets{ 0u };            // x = VertexByteOffset, y = IndexByteOffset, z = MeshletByteOffset, w = GeometryLODDescOffset
        glm::uvec4 MaterialAndFlags{ 0u };        // x = MaterialIndex, y = PackedLODSurfaceCull, z = VisibilityFlags, w = PipelineBucketKey
        glm::uvec4 PrimaryGeometryAndMatGen{ 0u }; // x = LOD0BaseIndex, y = LOD0IndexCount, z = asuint(LOD0BaseVertex), w = MaterialGeneration
        glm::uvec4 ClusterAndReserved{ 0u, 0u, 0u, kDefaultGPUInstanceDecalReceiverMask }; // x = MeshletCount, y = ClusterDAGRootOffset, z = ClusterDAGByteSize, w = DecalReceiverMask
    };

    static_assert(sizeof(GPUInstanceData) == 256, "GPUInstanceData must be 256 bytes");
    static_assert(offsetof(GPUInstanceData, WorldCol0) == 0);
    static_assert(offsetof(GPUInstanceData, PrevWorldCol0) == 64);
    static_assert(offsetof(GPUInstanceData, WorldBoundsSphere) == 128);
    static_assert(offsetof(GPUInstanceData, LocalBoundsMinAndScale) == 144);
    static_assert(offsetof(GPUInstanceData, LocalBoundsMaxAndPad) == 160);
    static_assert(offsetof(GPUInstanceData, IdentityAndGeneration) == 176);
    static_assert(offsetof(GPUInstanceData, ArenaOffsets) == 192);
    static_assert(offsetof(GPUInstanceData, MaterialAndFlags) == 208);
    static_assert(offsetof(GPUInstanceData, PrimaryGeometryAndMatGen) == 224);
    static_assert(offsetof(GPUInstanceData, ClusterAndReserved) == 240);

    /// Byte-locked 64-byte discrete LOD descriptor stored inside UnifiedGeometryArena (`space8`).
    /// Each uvec4 holds: x = BaseIndex (uint), y = IndexCount (uint), z = asuint(int32_t BaseVertex),
    /// w = asuint(signedError): positive float = ObjectSpaceError (scaled by MaxAxisScale),
    ///     negative float = -RelativeError (scaled by WorldBoundsSphere.Radius), 0.0f = zero error.
    struct alignas(16) GPUGeometryLODRecord {
        glm::uvec4 LODSlices[4]{};
    };

    static_assert(sizeof(GPUGeometryLODRecord) == 64, "GPUGeometryLODRecord must be 64 bytes");
    static_assert(offsetof(GPUGeometryLODRecord, LODSlices) == 0);

    inline constexpr uint32_t kGPUMeshletFlagConeCullable = 1u << 0;

    /// Byte-locked 64-byte per-meshlet GPU descriptor stored in UnifiedGeometryArena (`space8`).
    /// IndexRangeAndMeta: x = ExpandedBaseIndex, y = IndexCount (TriangleCount * 3), z = asuint(BaseVertex), w = MaterialSlot.
    struct alignas(16) GPUMeshletDescriptor {
        glm::vec4 BoundingSphere{ 0.0f };    // xyz = local center, w = local radius
        glm::vec4 ConeApexAndCutoff{ 0.0f }; // xyz = local cone apex, w = cone cutoff (>= 1.0 non-cullable)
        glm::vec4 ConeAxisAndFlags{ 0.0f };  // xyz = unit local cone axis, w = asfloat(meshletFlags)
        glm::uvec4 IndexRangeAndMeta{ 0u };  // x = ExpandedBaseIndex, y = IndexCount, z = asuint(BaseVertex), w = MaterialSlot
    };

    static_assert(sizeof(GPUMeshletDescriptor) == 64, "GPUMeshletDescriptor must be 64 bytes");
    static_assert(offsetof(GPUMeshletDescriptor, BoundingSphere) == 0);
    static_assert(offsetof(GPUMeshletDescriptor, ConeApexAndCutoff) == 16);
    static_assert(offsetof(GPUMeshletDescriptor, ConeAxisAndFlags) == 32);
    static_assert(offsetof(GPUMeshletDescriptor, IndexRangeAndMeta) == 48);

    inline constexpr uint32_t kGPUCullIsHLODProxy = 1u << 0;
    inline constexpr uint32_t kGPUCullDisableHiZ = 1u << 1;
    inline constexpr uint32_t kGPUCullDisableShadowDistance = 1u << 2;

    // Indexed by the original stream index. Negative size opts out of inheritance.
    struct alignas(16) GPUInstanceCullMeta {
        float MaxDrawDistance = 0.0f;
        float MinScreenSizePx = -1.0f;
        float FadeStartDistance = 0.0f; // Atomic handoff until all depth writers support fades.
        uint32_t CullFlags = 0u;
        bool operator==(const GPUInstanceCullMeta&) const = default;
    };
    static_assert(sizeof(GPUInstanceCullMeta) == 16 && alignof(GPUInstanceCullMeta) == 16);
    static_assert(offsetof(GPUInstanceCullMeta, MaxDrawDistance) == 0);
    static_assert(offsetof(GPUInstanceCullMeta, MinScreenSizePx) == 4);
    static_assert(offsetof(GPUInstanceCullMeta, FadeStartDistance) == 8);
    static_assert(offsetof(GPUInstanceCullMeta, CullFlags) == 12);

    inline constexpr uint32_t kGPUFoliageMetaFlagActive         = 1u << 0;
    inline constexpr uint32_t kGPUFoliageMetaFlagShadowNearOnly = 1u << 1;

    /// Byte-locked 32-byte per-instance foliage metadata descriptor (`t2, space8`).
    /// Keeps GPUInstanceData::ClusterAndReserved reserved exclusively for Nanite DAG/decals.
    struct alignas(16) GPUFoliageInstanceMeta {
        float    ScaleToZeroStart = 0.0f;
        float    CullDistance = 0.0f;
        float    DitherTransitionWidth = 0.0f;
        float    PerInstanceRandom = 0.0f;
        uint32_t GroundColorTintRGBA8 = 0xFFFFFFFFu;
        uint32_t Seed = 0u;
        uint32_t FoliageFlags = 0u;
        float    NaniteMaxDistance = 0.0f;
    };

    static_assert(sizeof(GPUFoliageInstanceMeta) == 32, "GPUFoliageInstanceMeta must be 32 bytes");
    static_assert(offsetof(GPUFoliageInstanceMeta, ScaleToZeroStart) == 0);
    static_assert(offsetof(GPUFoliageInstanceMeta, GroundColorTintRGBA8) == 16);

    inline void PackMatrixColumns(const glm::mat4& m,
                                  glm::vec4& outCol0,
                                  glm::vec4& outCol1,
                                  glm::vec4& outCol2,
                                  glm::vec4& outCol3) {
        outCol0 = m[0];
        outCol1 = m[1];
        outCol2 = m[2];
        outCol3 = m[3];
    }

    inline uint32_t PackLODSurfaceCull(uint8_t lodCount,
                                         uint8_t selectedLOD,
                                         SurfaceType surface,
                                         CullMode cull) {
        return static_cast<uint32_t>(lodCount & 0xFFu) |
               (static_cast<uint32_t>(selectedLOD & 0xFFu) << 8u) |
               (static_cast<uint32_t>(static_cast<uint8_t>(surface) & 0xFFu) << 16u) |
               (static_cast<uint32_t>(static_cast<uint8_t>(cull) & 0xFFu) << 24u);
    }

} // namespace Kite
