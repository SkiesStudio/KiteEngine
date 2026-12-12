#pragma once

#include <Kite/GPUInstanceStream.hpp>
#include "GPUInstanceCullMirror.hpp"
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/ViewContext.hpp>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace Kite::Detail {

    struct StaticSlotMeta {
        uint32_t EntityID = 0u;
        UUID StableUUID = 0ull;
        uint64_t LastTransformEpoch = 0ull;
        bool HasMotionHistory = false;
        bool CastsShadows = true;
        bool UseCustomShader = false;
        bool UsesDisplacement = false;
        bool WasSplineDeformed = false;
        uint32_t DecalMask = 0u;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        uint32_t MaxWPOBits = 0u;
        uint8_t SelectedLOD = 0u;
        uint64_t MatGen64 = 0ull;
        uint64_t GeomGen64 = 0ull;
        uintptr_t VertexBufNative = 0u;
        uintptr_t IndexBufNative = 0u;
        uint32_t SurfaceAndCullPacked = 0u;
        ArenaGeometryHandle ArenaHandle{};
        glm::mat4 LastWorldTransform{ 1.0f };
        glm::mat4 LastPrevWorldTransform{ 1.0f };
    };

    struct FoliageBatchKey {
        uint64_t OwnerId = 0ull;
        uint64_t BatchId = 0ull;
        bool operator==(const FoliageBatchKey&) const = default;
    };

    struct FoliageBatchKeyHasher {
        size_t operator()(const FoliageBatchKey& k) const noexcept {
            size_t h = std::hash<uint64_t>{}(k.OwnerId);
            h ^= std::hash<uint64_t>{}(k.BatchId) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            return h;
        }
    };

    inline float ComputeFoliageNaniteMaxDistance(const RenderInstancedBatch& batch) noexcept {
        const float cullDist = std::max(0.0f, batch.CullDistance);
        const bool hasValidImpostor =
            batch.ImpostorAlbedoTexture && batch.ImpostorAlbedoTexture->IsValid() &&
            batch.ImpostorNormalTexture && batch.ImpostorNormalTexture->IsValid() &&
            batch.ImpostorDepthTexture && batch.ImpostorDepthTexture->IsValid();
        const float impStartDist = (hasValidImpostor && batch.LODCount >= 2u)
            ? batch.LODDistances[std::min<uint32_t>(batch.LODCount - 1u, 3u)]
            : 0.0f;
        const float impHandoffDist = (impStartDist > 0.0f)
            ? (impStartDist + std::max(0.5f, batch.DitherTransitionWidth * 0.5f))
            : 0.0f;
        if (impHandoffDist > 0.0f) {
            return (cullDist > 0.0f) ? std::min(cullDist, impHandoffDist) : impHandoffDist;
        }
        return cullDist;
    }

    struct CachedFoliageBatch {
        uint64_t ContentRevision = 0ull;
        uint64_t VisibilityBitmaskHash = 0ull;
        uint64_t NativeViewGeomGen = 0ull;
        uint32_t MatGen = 0u;
        uint32_t ShadowPolicy = 0u;
        uint32_t ScaleStartBits = 0u;
        uint32_t CullDistBits = 0u;
        uint32_t NaniteMaxDistBits = 0u;
        ArenaGeometryHandle ArenaHandle{};
        uint64_t LastUsedFrame = 0ull;
        size_t LastShadowOffset = SIZE_MAX;
        size_t LastShadowSize = 0u;
        std::vector<GPUInstanceData> Instances;
        std::vector<GPUFoliageInstanceMeta> FoliageMeta;
    };

    struct InstanceStreamViewMirror {
        InstanceCullMirror CullMirror;
        std::vector<GPUInstanceData> ShadowInstances;
        std::vector<GPUFoliageInstanceMeta> ShadowFoliageMeta;
        std::vector<uint64_t> SlotChangedEpoch;
        std::vector<StaticSlotMeta> StaticMeta;
        std::vector<uint32_t> WorldToInst;
        std::vector<ArenaGeometryHandle> WorldArena;
        std::vector<uint32_t> WorldSkinToInst;
        std::vector<InstancedBatchInstanceRange> WorldInstancedBatchRanges;
        std::unordered_map<FoliageBatchKey, CachedFoliageBatch, FoliageBatchKeyHasher> FoliageBatches;
        uint64_t MutationEpoch = 1ull;
        uint64_t LayoutEpoch = 1ull;
        uint64_t LastTotalInstances = 0ull;
        uint64_t FrameSeq = 0ull;
        glm::dvec3 LastViewOriginD{ 0.0 };
        bool HasLastViewOrigin = false;
    };

    void BuildSingleInstancedBatchGPUData(const RenderInstancedBatch& batch,
                                          std::vector<GPUInstanceData>& outInstances,
                                          std::vector<GPUFoliageInstanceMeta>* outFoliageMeta,
                                          ArenaGeometryHandle& outArenaHandle,
                                          UnifiedGeometryArena* arena,
                                          RHI::RHICommandBuffer* uploadCmd);

    uint64_t ComputeFoliageBatchVisibilityHash(const RenderInstancedBatch& batch);

    bool UploadCullMeta(RHI::RHIBuffer& buffer, const InstanceCullMirror& mirror,
                        uint64_t syncedEpoch, uint64_t& bytes);

    bool UploadDirtyRuns(RHI::RHIBuffer& buffer,
                         RHI::RHIBuffer* foliageMetaBuffer,
                         const std::vector<GPUInstanceData>& shadow,
                         const std::vector<GPUFoliageInstanceMeta>& shadowMeta,
                         const std::vector<uint64_t>& slotChangedEpoch,
                         uint64_t slotLastSyncedEpoch,
                         std::vector<uint32_t>& baseReservedTags,
                         std::vector<uint32_t>& cachedReservedTags,
                         std::vector<uint32_t>& cachedBucketKeys,
                         std::vector<uint32_t>& cachedBucketFlags,
                         uint64_t& outUploadedInstances,
                         uint64_t& outUploadedBytes,
                         uint32_t maxGap = 16u);

    bool PatchReservedTagsDelta(RHI::RHIBuffer& buffer,
                                uint32_t instanceCount,
                                const std::vector<uint32_t>& baseReservedTags,
                                std::vector<uint32_t>& cachedReservedTags,
                                std::span<const uint32_t> reservedTagsByInstance,
                                uint64_t& outMapCalls,
                                uint64_t& outUploadedBytes,
                                uint32_t maxGap = 16u);

    bool PatchMaterialBucketsDelta(RHI::RHIBuffer& buffer,
                                   uint32_t instanceCount,
                                   std::vector<uint32_t>& cachedBucketKeys,
                                   std::vector<uint32_t>& cachedBucketFlags,
                                   std::span<const GPUInstanceBucketPatch> patchesByInstance,
                                   uint64_t& outMapCalls,
                                   uint64_t& outUploadedBytes,
                                   uint32_t maxGap = 16u);

    bool PatchStreamingFlagsDelta(RHI::RHIBuffer& buffer,
                                  uint32_t instanceCount,
                                  std::vector<uint32_t>& cachedBucketFlags,
                                  std::span<const uint8_t> hasVPAGByInstance,
                                  uint64_t& outMapCalls,
                                  uint64_t& outUploadedBytes,
                                  uint32_t maxGap = 16u);

} // namespace Kite::Detail
