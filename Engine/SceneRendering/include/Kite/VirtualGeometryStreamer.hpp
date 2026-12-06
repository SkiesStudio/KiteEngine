#pragma once

#include <Kite/Export.hpp>
#include <Kite/FixedSlotPagePool.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/VirtualGeometryStreamingData.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIStreamer.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct VirtualGeometryStreamerDesc {
        FixedSlotPagePoolDesc PoolDesc{};
        uint32_t MaxPageRequestsPerFrame = kVGPageRequestCapacity;
        uint32_t HashCapacity = kVGPageRequestHashCapacity;
        uint32_t ReadbackRingSlots = 3u;
        uint32_t MaxInFlightIOJobs = 16u;
        uint32_t MaxPageUploadsPerFrame = 16u;
        uint32_t MaxPageTableEntries = kVGDefaultMaxPageTableEntries;
        uint32_t MaxGroupResidencyBits = kVGDefaultMaxGroupResidencyBits;
        uint32_t MaxFixupCommandsPerFrame = kVGMaxFixupCommandsPerFrame;
        uint32_t MaxCutEvaluationNodes = 65536u;
        bool EnableAutoDependencyRequests = true;
        bool UseAsyncCopyQueue = true;
        std::string DebugName = "VirtualGeometryStreamer";
    };

    struct VirtualGeometryStreamerStats {
        FixedSlotPagePoolStats PoolStats{};
        uint32_t RegisteredAssetCount = 0u;
        uint32_t ResidentPageCount = 0u;
        uint32_t WaitingDependencyPageCount = 0u;
        uint32_t InFlightIOJobCount = 0u;
        uint32_t InFlightGPUUploadCount = 0u;
        uint64_t TotalPagesRequested = 0ull;
        uint64_t TotalPagesDecoded = 0ull;
        uint64_t TotalPagesUploaded = 0ull;
        uint64_t TotalPagesActivated = 0ull;
        uint64_t TotalPagesEvicted = 0ull;
        uint64_t TotalDependencyHolds = 0ull;
        uint64_t TotalFixupCommandsApplied = 0ull;
        uint64_t TotalPagesDecodeFailed = 0ull;
        uint64_t TotalReadbackCompleted = 0ull;
        uint64_t TotalOverflowDroppedRequests = 0ull;
        uint64_t TotalUploadBackpressureFrames = 0ull;
        uint64_t TotalAsyncCopySubmissions = 0ull;
        uint64_t DeviceEpoch = 0ull;
        uint32_t DeviceResetCount = 0u;
    };

    /**
     * @brief Coordinates GPU PageRequest deduplicated feedback readback, asynchronous JobSystem
     *        O(1) range-read + LZ4 page decoding, and non-blocking NRIStreamer uploads into a
     *        dedicated zero-fragmentation FixedSlotPagePool behind RHICompletionToken tracking.
     */
    class VirtualGeometryStreamer {
    public:
        VirtualGeometryStreamer() = default;
        KITE_API ~VirtualGeometryStreamer();

        VirtualGeometryStreamer(const VirtualGeometryStreamer&) = delete;
        VirtualGeometryStreamer& operator=(const VirtualGeometryStreamer&) = delete;

        KITE_API bool Init(const VirtualGeometryStreamerDesc& desc = {});
        KITE_API void Shutdown();
        KITE_API bool EnsureDeviceEpoch();

        bool IsValid() const { return m_Initialized && m_PagePool.IsValid() && m_UploadStreamer.IsValid(); }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        /// Registers a cooked `.kitebin` VPAG asset (loose disk or mounted KTPK v2), reading only header + Root Page(s).
        KITE_API bool RegisterStreamingAsset(const std::filesystem::path& kitebinPath,
                                             uint32_t& outAssetID,
                                             std::string* outError = nullptr);

        /// Registers an in-memory VirtualGeometryPageData (e.g. Nanite Landscape tile) without disk I/O.
        KITE_API bool RegisterInMemoryStreamingAsset(std::shared_ptr<const VirtualGeometryPageData> pageData,
                                                     uint32_t& outAssetID,
                                                     std::string* outError = nullptr);

        /// Registers an in-memory serialized VPAG section payload without disk I/O.
        KITE_API bool RegisterInMemoryStreamingAssetFromBytes(std::span<const uint8_t> vpagSectionBytes,
                                                              uint32_t& outAssetID,
                                                              std::string* outError = nullptr);

        /// Unregisters an asset, invalidating in-flight worker jobs and retiring all owned VRAM slots behind inFlightToken.
        KITE_API bool UnregisterStreamingAsset(uint32_t assetID, RHI::RHICompletionToken inFlightToken = {});

        /// Clears the GPU PageRequest header and hash deduplication table at frame begin.
        KITE_API bool RecordClearPageRequests(RHI::RHICommandBuffer& cmd, uint32_t frameIndex);

        /// Test/diagnostic helper: injects synthetic GPU page requests through KiteRecordPageRequest in compute.
        KITE_API bool RecordSyntheticPageRequestsForTest(RHI::RHICommandBuffer& cmd,
                                                          std::span<const GPUPageRequestRecord> requests,
                                                          uint32_t frameIndex);

        /// Compacts unique GPU PageRequests and schedules a non-stalling DMA copy into the active HostReadback ring slot.
        KITE_API bool RecordCompactAndReadbackPageRequests(RHI::RHICommandBuffer& cmd, uint32_t frameIndex);

        /// Polls completed GPU readbacks, merges requests, and dispatches bounded JobSystem worker decode jobs.
        KITE_API bool PollAndDispatchPageLoads(std::vector<GPUPageRequestRecord>* outLastReadback = nullptr);

        /// Enqueues manual CPU page requests into the next PollAndDispatchPageLoads priority queue.
        KITE_API void SubmitManualPageRequests(std::span<const GPUPageRequestRecord> requests);

        /// Reclaims finished uploads, activates dependency-ready pages, runs weighted LRU eviction under pressure,
        /// records bounded NRIStreamer copy batches, and flushes atomic GPU PageTable/GroupMask fixup patches.
        KITE_API bool RecordPendingPageUploads(RHI::RHICommandBuffer& cmd);
        KITE_API bool SubmitPendingPageUploadsAsyncCopy(RHI::RHICompletionToken* outCopyToken = nullptr);

        /// Flushes any pending GPU PageTable and GroupResidencyMask fixup commands (plus initial table clear).
        KITE_API bool RecordApplyPageFixups(RHI::RHICommandBuffer& cmd);

        /// Associates the frame's submitted RHICompletionToken with pending uploads/readbacks/fixups/retirements
        /// and advances NRIStreamer asynchronously (zero WaitIdle).
        KITE_API void StampFrameCompletion(RHI::RHICompletionToken frameToken);

        KITE_API bool IsPageResident(uint32_t assetID, uint32_t pageIndex) const;
        KITE_API bool IsPageWaitingDependencies(uint32_t assetID, uint32_t pageIndex) const;
        KITE_API uint16_t GetPhysicalSlot(uint32_t assetID, uint32_t pageIndex) const;
        KITE_API uint32_t GetAssetPageTableBase(uint32_t assetID) const;
        KITE_API uint32_t GetAssetGroupBitBase(uint32_t assetID) const;
        KITE_API uint32_t GetResidentPageCount() const;
        KITE_API VirtualGeometryStreamerStats GetStats() const;

        KITE_API void SetAutoDependencyRequests(bool enable) { m_Desc.EnableAutoDependencyRequests = enable; }
        KITE_API void TouchPageForTest(uint32_t assetID, uint32_t pageIndex, uint32_t priorityScore, uint32_t frameIndex);

        /// Test/diagnostic helper reading back VRAM contents of one 128 KB physical slot (stalls only on test call).
        KITE_API bool ReadbackSlotBytesForTest(uint16_t physicalSlot,
                                               uint32_t byteCount,
                                               std::vector<uint8_t>& outBytes) const;

        /// Test/diagnostic helper reading back live GPU PageTable & GroupResidencyMask words for one asset.
        KITE_API bool ReadbackPageTableAndGroupMaskForTest(uint32_t assetID,
                                                           std::vector<GPUPageTableEntry>& outPageTable,
                                                           std::vector<uint32_t>& outGroupMaskWords) const;

        /// Test/diagnostic helper reading back an arbitrary GPU PageTable & GroupResidencyMask range.
        KITE_API bool ReadbackPageTableRangeForTest(uint32_t pageOffset,
                                                   uint32_t pageCount,
                                                   uint32_t groupBitOffset,
                                                   uint32_t groupBitCount,
                                                   std::vector<GPUPageTableEntry>& outPageTable,
                                                   std::vector<uint32_t>& outGroupMaskWords) const;

        /// Test/diagnostic helper evaluating GPU DAG nodes against live PageTable + GroupResidencyMask
        /// with automatic ancestor fallback and PageRequest emission for missing child pages.
        KITE_API bool RecordEvaluateStreamingCutForTest(RHI::RHICommandBuffer& cmd,
                                                        uint32_t assetID,
                                                        std::span<const GPUStreamingNodeDesc> nodes,
                                                        float errorThreshold,
                                                        uint32_t frameIndex);

        /// Test/diagnostic helper reading back CSEvaluateStreamingCut outputs and counters.
        KITE_API bool ReadbackStreamingCutOutputsForTest(std::vector<GPUStreamingCutOutput>& outSelected,
                                                           std::array<uint32_t, 4>& outCounters) const;

        /// Pre-stages completed GPU upload reclamation and coalesced FixupCommandsBuffer updates BEFORE RenderGraph::BeginPass pins buffer leases.
        KITE_API bool PreparePendingFixupsForGraph();

        FixedSlotPagePool& GetPool() { return m_PagePool; }
        const FixedSlotPagePool& GetPool() const { return m_PagePool; }
        const RHI::RHIBuffer* GetPageRequestHeaderBuffer() const { return IsValid() ? &m_PageReqHeaderBuf : nullptr; }
        const RHI::RHIBuffer* GetPageRequestRecordsBuffer() const { return IsValid() ? &m_PageReqRecordsBuf : nullptr; }
        const RHI::RHIBuffer* GetPageRequestHashKeysBuffer() const { return IsValid() ? &m_PageReqHashKeysBuf : nullptr; }
        const RHI::RHIBuffer* GetPageRequestHashPrioritiesBuffer() const { return IsValid() ? &m_PageReqHashPrioritiesBuf : nullptr; }
        const RHI::RHIBuffer* GetPageTableBuffer() const { return IsValid() ? &m_PageTableBuf : nullptr; }
        const RHI::RHIBuffer* GetGroupResidencyMaskBuffer() const { return IsValid() ? &m_GroupResidencyMaskBuf : nullptr; }
        KITE_API const RHI::RHIBuffer* GetActiveFixupCommandsBuffer() const;
        KITE_API const RHI::RHIBuffer* GetActiveReadbackBuffer() const;
        KITE_API const RHI::RHIBuffer* GetPagePoolBuffer() const;
        KITE_API const RHI::RHIBuffer* GetClusterPageMapBuffer() const { return IsValid() ? &m_ClusterPageMapBuf : nullptr; }
        KITE_API const RHI::RHIBuffer* GetGroupPageMapBuffer() const { return IsValid() ? &m_GroupPageMapBuf : nullptr; }
        KITE_API const RHI::RHIBuffer* GetActiveInstanceStreamingBuffer() const;
        KITE_API bool GetAssetStreamingDesc(uint32_t assetID, GPUInstanceStreamingDesc& outDesc) const;
        KITE_API bool UploadInstanceStreamingTable(std::span<const GPUInstanceStreamingDesc> descs);
        KITE_API VirtualGeometrySceneBindings GetSceneBindings() const;

    private:
        enum class PageResidencyState : uint8_t {
            Missing = 0,
            IORequested = 1,
            UploadQueued = 2,
            UploadInFlight = 3,
            UploadedWaitingDeps = 4,
            Resident = 5
        };

        struct FreeRangeBlock {
            uint32_t Offset = 0u;
            uint32_t Count = 0u;
        };

        struct DecodedReadyPage {
            uint32_t AssetID = 0u;
            uint32_t AssetGeneration = 0u;
            uint32_t PageIndex = 0u;
            uint32_t PriorityScore = 0u;
            bool IsRoot = false;
            bool Success = false;
            std::vector<uint8_t> UncompressedPayload;
        };

        struct AsyncDecodeSink {
            std::mutex Mutex;
            std::vector<DecodedReadyPage> CompletedPages;
            std::atomic<uint32_t> InFlightJobs{ 0u };
            uint64_t DecodedCount = 0ull;
            uint64_t FailedCount = 0ull;
        };

        struct StreamingAssetEntry {
            uint32_t AssetID = 0u;
            uint32_t Generation = 0u;
            uint32_t PageTableBase = 0u;
            uint32_t PageTableCount = 0u;
            uint32_t GroupBitBase = 0u;
            uint32_t GroupBitCount = 0u;
            uint32_t ClusterMapBase = 0u;
            uint32_t ClusterMapCount = 0u;
            uint32_t GroupMapBase = 0u;
            uint32_t GroupMapCount = 0u;
            std::filesystem::path KitebinPath;
            std::shared_ptr<const VirtualGeometryOpenedStream> Stream;
            std::shared_ptr<const VirtualGeometryPageData> InMemoryPages;
            std::vector<PageResidencyState> PageStates;
            std::vector<uint16_t> PagePhysicalSlots;
            std::vector<uint64_t> PageLastTouchedClock;
            std::vector<uint64_t> PageActivatedClock;
            std::vector<uint32_t> PagePriorityWeights;
            std::vector<std::vector<uint16_t>> ReverseDependents;
            std::vector<std::vector<uint32_t>> OwnedUniqueGroups;
        };

        struct PendingGPUUpload {
            uint32_t AssetID = 0u;
            uint32_t AssetGeneration = 0u;
            uint32_t PageIndex = 0u;
            uint16_t PhysicalSlot = static_cast<uint16_t>(kVGInvalidPhysicalSlot);
            bool IsRoot = false;
            RHI::RHICompletionToken Token{};
        };

        struct ReadbackRingSlot {
            RHI::RHIBuffer ReadbackBuffer;
            RHI::RHIBuffer SyntheticInputBuffer;
            RHI::RHIBuffer FixupCommandsBuffer;
            RHI::RHIBuffer CutNodesBuffer;
            nri::DescriptorSet* SyntheticSpace2Set = nullptr;
            nri::DescriptorSet* FixupSpace2Set = nullptr;
            nri::DescriptorSet* CutSpace2Set = nullptr;
            bool PendingReadback = false;
            bool PendingFixup = false;
            bool PendingCut = false;
            RHI::RHICompletionToken Token{};
            RHI::RHICompletionToken FixupToken{};
            RHI::RHICompletionToken CutToken{};
        };

        bool RegisterOpenedStreamEntry(const std::filesystem::path& kitebinPath,
                                       std::shared_ptr<const VirtualGeometryOpenedStream> stream,
                                       std::shared_ptr<const VirtualGeometryPageData> inMemoryPages,
                                       uint32_t& outAssetID,
                                       std::string* outError);
        bool CreatePipelinesAndBuffers();
        bool InitSceneMapBuffers();
        void ReleaseSceneMapBuffers();
        bool SyncSceneMapBuffersAfterReset();
        bool RegisterAssetSceneMaps(StreamingAssetEntry& entry);
        void UnregisterAssetSceneMaps(const StreamingAssetEntry& entry);
        RHI::RHIStreamerDesc MakeUploadStreamerDesc() const;
        void ReleaseGPUResourcesOnly();
        void DrainCompletedAsyncDecodes();
        void PromoteReadyDependentPages();
        bool TryEvictOneWeightedLRUPage(bool incomingIsRoot, uint32_t incomingPriority);
        void EnqueuePageInstallFixups(const StreamingAssetEntry& asset, uint32_t pageIndex, uint16_t physicalSlot);
        void EnqueuePageUninstallFixups(const StreamingAssetEntry& asset, uint32_t pageIndex);
        void TouchPageAndAncestors(StreamingAssetEntry& asset, uint32_t pageIndex, uint32_t priorityScore);
        static bool AllocateFreeRange(std::vector<FreeRangeBlock>& freeList, uint32_t count, uint32_t& outOffset);
        static void ReleaseFreeRange(std::vector<FreeRangeBlock>& freeList, uint32_t offset, uint32_t count);

        VirtualGeometryStreamerDesc m_Desc{};
        FixedSlotPagePool m_PagePool;
        RHI::RHIStreamer m_UploadStreamer;

        RHI::RHIBuffer m_PageReqHeaderBuf;
        RHI::RHIBuffer m_PageReqRecordsBuf;
        RHI::RHIBuffer m_PageReqHashKeysBuf;
        RHI::RHIBuffer m_PageReqHashPrioritiesBuf;
        RHI::RHIBuffer m_PageTableBuf;
        RHI::RHIBuffer m_GroupResidencyMaskBuf;
        RHI::RHIBuffer m_ClusterPageMapBuf;
        RHI::RHIBuffer m_GroupPageMapBuf;
        RHI::RHIBuffer m_CutOutputsBuf;
        RHI::RHIBuffer m_CutCountersBuf;
        std::array<RHI::RHIBuffer, 4> m_InstanceStreamingBufs;

        RHI::RHIPipelineLayout m_ClearLayout;
        RHI::RHIPipelineLayout m_SyntheticLayout;
        RHI::RHIPipelineLayout m_FixupLayout;
        RHI::RHIPipelineLayout m_CutEvalLayout;
        RHI::RHIShaderBytecode m_ClearCS;
        RHI::RHIShaderBytecode m_CompactCS;
        RHI::RHIShaderBytecode m_SyntheticCS;
        RHI::RHIShaderBytecode m_ClearTablesCS;
        RHI::RHIShaderBytecode m_ApplyFixupsCS;
        RHI::RHIShaderBytecode m_EvalCutCS;
        nri::Pipeline* m_ClearPSO = nullptr;
        nri::Pipeline* m_CompactPSO = nullptr;
        nri::Pipeline* m_SyntheticPSO = nullptr;
        nri::Pipeline* m_ClearTablesPSO = nullptr;
        nri::Pipeline* m_ApplyFixupsPSO = nullptr;
        nri::Pipeline* m_EvalCutPSO = nullptr;

        RHI::RHIDescriptorPool m_DescriptorPool;
        nri::DescriptorSet* m_Space2Set = nullptr;
        std::vector<ReadbackRingSlot> m_ReadbackRing;
        uint32_t m_ActiveReadbackSlot = 0u;
        uint32_t m_LastRecordedReadbackSlot = UINT32_MAX;
        uint32_t m_ActiveFixupSlot = 0u;
        uint32_t m_LastRecordedFixupSlot = UINT32_MAX;
        uint32_t m_StagedFixupCount = 0u;
        bool m_HasStagedFixupsForGraph = false;
        uint32_t m_ActiveCutSlot = 0u;
        uint32_t m_LastRecordedCutSlot = UINT32_MAX;
        uint32_t m_LastFrameIndex = 0u;
        uint64_t m_FrameClock = 1ull;
        bool m_TablesNeedInitialClear = true;
        uint32_t m_GroupMaskWordCount = 0u;

        std::vector<FreeRangeBlock> m_PageTableFreeRanges;
        std::vector<FreeRangeBlock> m_GroupMaskFreeRanges;
        std::vector<FreeRangeBlock> m_ClusterMapFreeRanges;
        std::vector<FreeRangeBlock> m_GroupMapFreeRanges;
        std::vector<uint32_t> m_ClusterPageMapCPU;
        std::vector<uint32_t> m_GroupPageMapCPU;
        uint32_t m_ClusterPageMapCapacity = 0u;
        uint32_t m_GroupPageMapCapacity = 0u;
        uint32_t m_ActiveInstanceStreamingSlot = 0u;
        uint32_t m_InstanceStreamingCapacity = 0u;
        std::unordered_map<uint32_t, GPUPageFixupCommand> m_PendingPageTableUpdates;
        std::unordered_map<uint32_t, GPUPageFixupCommand> m_PendingGroupBitUpdates;
        std::vector<uint16_t> m_CurrentFrameRetiredSlots;

        OperationOwner m_AsyncOwner;
        std::shared_ptr<AsyncDecodeSink> m_AsyncSink;
        std::unordered_map<uint32_t, StreamingAssetEntry> m_Assets;
        uint32_t m_NextAssetID = 1u;
        uint32_t m_NextAssetGeneration = 1u;

        std::vector<GPUPageRequestRecord> m_QueuedRequests;
        std::vector<DecodedReadyPage> m_ReadyToUpload;
        std::vector<PendingGPUUpload> m_CurrentFrameUploads;
        std::vector<PendingGPUUpload> m_InFlightGPUUploads;

        uint64_t m_TotalPagesRequested = 0ull;
        uint64_t m_TotalPagesUploaded = 0ull;
        uint64_t m_TotalPagesActivated = 0ull;
        uint64_t m_TotalPagesEvicted = 0ull;
        uint64_t m_TotalDependencyHolds = 0ull;
        uint64_t m_TotalFixupCommandsApplied = 0ull;
        uint64_t m_TotalReadbackCompleted = 0ull;
        uint64_t m_TotalOverflowDroppedRequests = 0ull;
        uint64_t m_TotalUploadBackpressureFrames = 0ull;
        uint64_t m_TotalAsyncCopySubmissions = 0ull;

        std::array<RHI::RHICommandBuffer, 3> m_AsyncCopyCmds{};
        std::array<RHI::RHICompletionToken, 3> m_AsyncCopyTokens{};
        uint32_t m_NextAsyncCopySlot = 0u;
        bool m_PagePoolNeedsShaderBarrier = false;
        bool m_EndedUploadStreamerThisFrame = false;

        std::string m_Diagnostic;
        uint64_t m_DeviceEpoch = 0ull;
        uint32_t m_DeviceResetCount = 0u;
        RHI::RHIType m_CachedShaderBackend = RHI::RHIType::None;
        bool m_Initialized = false;
    };

} // namespace Kite
