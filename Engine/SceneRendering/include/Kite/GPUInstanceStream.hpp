#pragma once

#include <Kite/Export.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {

    namespace Detail {
        struct InstanceStreamViewMirror;
    }

    struct GPUInstanceBucketPatch {
        uint32_t BucketKey = UINT32_MAX;
        uint8_t  TwoSided  = 0u;
        uint8_t  Valid     = 0u;
        uint8_t  IsCutout  = 0u;
        uint8_t  IsWPO     = 0u;
    };

    class ViewContext;
    struct ComputeSkinningFrameSlice;

    struct GPUInstanceStreamDesc {
        uint32_t InitialInstanceCapacity = 256u;
        uint32_t MinSlots                = 3u;
        uint32_t MaxSlots                = 8u;
        bool     AllowWaitOnExhaustion   = false;
        std::string DebugName            = "GPUInstanceStream";
    };

    struct InstancedBatchInstanceRange {
        uint32_t FirstInstance = 0u;
        uint32_t InstanceCount = 0u;
        ArenaGeometryHandle ArenaHandle{};
    };

    struct GPUInstanceStreamSlice {
        uint32_t SlotIndex       = UINT32_MAX;
        uint64_t SliceGeneration = 0ull;
        uint32_t InstanceCount   = 0u;
        const RHI::RHIBuffer* Buffer = nullptr;
        RHI::RHIResourceLease BufferLease;
        const RHI::RHIBuffer* FoliageMetaBuffer = nullptr;
        RHI::RHIResourceLease FoliageMetaLease;
        const RHI::RHIBuffer* CullMetaBuffer = nullptr;
        RHI::RHIResourceLease CullMetaLease;
        std::vector<uint32_t> WorldMeshToInstanceIndex;
        std::vector<ArenaGeometryHandle> WorldMeshArenaHandles;
        std::vector<uint32_t> WorldSkinToInstanceIndex;
        std::vector<InstancedBatchInstanceRange> WorldInstancedBatchRanges;
        bool     Valid           = false;
        std::string Diagnostic;
    };

    struct GPUInstanceStreamStats {
        uint32_t SlotCount               = 0u;
        uint32_t InFlightSliceCount      = 0u;
        uint32_t RecordingSliceCount     = 0u;
        uint64_t ReclaimedSliceCount     = 0ull;
        uint64_t AbandonedSliceCount     = 0ull;
        uint64_t ExhaustionCount         = 0ull;
        uint32_t DeviceResetCount        = 0u;
        uint64_t TotalRetainedGenerations = 0ull;
        uint64_t FullUploadCount         = 0ull;
        uint64_t DeltaUploadCount        = 0ull;
        uint64_t LastUploadedInstanceCount = 0ull;
        uint64_t LastTotalInstanceCount  = 0ull;
        uint64_t LastUploadedBytes       = 0ull;
        uint64_t LastTotalBytes          = 0ull;
        uint64_t FoliageBatchCacheHits   = 0ull;
        uint64_t FoliageBatchCacheMisses = 0ull;
        uint64_t PatchMapCalls           = 0ull;
        uint64_t PatchUploadedBytes      = 0ull;
        uint64_t CullMetaCapacityBytes = 0ull;
        uint64_t LastCullMetaUploadedBytes = 0ull;
        std::string LastDiagnostic;
    };

    /**
     * @brief Completion-owned frame ring packing immutable RenderWorld instance descriptors into `space8`.
     * Retains referenced RHIMeshView, RHIMaterial, and UnifiedGeometryArena generations until GPU completion.
     */
    class GPUInstanceStream {
    public:
        KITE_API GPUInstanceStream();
        KITE_API ~GPUInstanceStream();

        GPUInstanceStream(const GPUInstanceStream&) = delete;
        GPUInstanceStream& operator=(const GPUInstanceStream&) = delete;

        KITE_API bool Init(const GPUInstanceStreamDesc& desc = {});
        KITE_API void Shutdown();

        bool IsValid() const { return m_Initialized && !m_Slots.empty(); }
        uint64_t GetDeviceEpoch() const { return m_DeviceEpoch; }

        KITE_API void ReclaimCompletedSlices();

        KITE_API GPUInstanceStreamSlice BeginUploadSlice(const RenderWorld& world,
                                                         UnifiedGeometryArena* arena = nullptr,
                                                         const ViewContext* viewCtx = nullptr,
                                                         RHI::RHICommandBuffer* uploadCmd = nullptr,
                                                         const ComputeSkinningFrameSlice* deformedSkins = nullptr);

        KITE_API bool PatchReservedTags(const GPUInstanceStreamSlice& slice,
                                        std::span<const uint32_t> reservedTagsByInstance);

        KITE_API bool PatchMaterialBuckets(const GPUInstanceStreamSlice& slice,
                                           std::span<const GPUInstanceBucketPatch> patchesByInstance);

        KITE_API bool PatchStreamingFlags(const GPUInstanceStreamSlice& slice,
                                          std::span<const uint8_t> hasVPAGByInstance);

        KITE_API void CommitSlice(const GPUInstanceStreamSlice& slice, RHI::RHICompletionToken token);
        KITE_API void AbandonSlice(const GPUInstanceStreamSlice& slice, std::string_view reason = "");
        KITE_API void RetireView(uint64_t viewKey);

        KITE_API GPUInstanceStreamStats GetStats() const;

        KITE_API static bool IsInstancedMemberVisible(const RenderInstancedBatch& batch, size_t instanceIndex);
        KITE_API static void BuildInstancedBatchGPUData(const RenderWorld& world,
                                                        std::vector<GPUInstanceData>& outInstances,
                                                        UnifiedGeometryArena* arena = nullptr,
                                                        RHI::RHICommandBuffer* uploadCmd = nullptr,
                                                        std::vector<GPUFoliageInstanceMeta>* outFoliageMeta = nullptr);

    private:
        struct Slot {
            RHI::RHIBuffer Buffer;
            RHI::RHIBuffer FoliageMetaBuffer;
            RHI::RHIBuffer CullMetaBuffer;
            RHI::RHICompletionToken InFlightToken{};
            uint64_t SliceGeneration = 0ull;
            uint32_t InstanceCapacity = 0u;
            uint32_t InstanceCount = 0u;
            bool Recording = false;
            uint64_t LastSyncedViewKey = UINT64_MAX;
            uint64_t LastSyncedLayoutEpoch = 0ull;
            uint32_t LastSyncedInstanceCount = 0u;
            uint64_t LastSyncedEpoch = 0ull;
            std::vector<uint32_t> BaseReservedTags;
            std::vector<uint32_t> CachedReservedTags;
            std::vector<uint32_t> CachedBucketKeys;
            std::vector<uint32_t> CachedBucketFlags;
            std::vector<std::shared_ptr<const RHI::RHIMeshView>> RetainedMeshViews;
            std::vector<std::shared_ptr<const RHI::RHISkinnedMeshView>> RetainedSkinnedViews;
            std::vector<std::shared_ptr<const RHI::RHIMaterial>> RetainedMaterials;
            std::vector<RHI::RHIResourceLease> RetainedArenaLeases;
        };

        bool EnsureDeviceEpoch();
        bool InitSlotBuffer(Slot& slot, uint32_t instanceCapacity, size_t slotIdx);
        void ReleaseSlotRetentions(Slot& slot);

        GPUInstanceStreamDesc m_Desc{};
        std::vector<Slot> m_Slots;
        std::unordered_map<uint64_t, std::shared_ptr<Detail::InstanceStreamViewMirror>> m_ViewMirrors;
        uint64_t m_DeviceEpoch = 0ull;
        uint64_t m_NextSliceGeneration = 1ull;
        uint64_t m_ReclaimedSliceCount = 0ull;
        uint64_t m_AbandonedSliceCount = 0ull;
        uint64_t m_ExhaustionCount = 0ull;
        uint32_t m_DeviceResetCount = 0u;
        uint64_t m_FullUploadCount = 0ull;
        uint64_t m_DeltaUploadCount = 0ull;
        uint64_t m_LastUploadedInstanceCount = 0ull;
        uint64_t m_LastTotalInstanceCount = 0ull;
        uint64_t m_LastUploadedBytes = 0ull;
        uint64_t m_LastCullMetaUploadedBytes = 0ull;
        uint64_t m_LastTotalBytes = 0ull;
        uint64_t m_FoliageBatchCacheHits = 0ull;
        uint64_t m_FoliageBatchCacheMisses = 0ull;
        uint64_t m_PatchMapCalls = 0ull;
        uint64_t m_PatchUploadedBytes = 0ull;
        bool m_Initialized = false;
        std::string m_LastDiagnostic;
    };

} // namespace Kite
