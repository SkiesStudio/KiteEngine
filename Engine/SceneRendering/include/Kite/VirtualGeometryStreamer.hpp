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
        std::string DebugName = "VirtualGeometryStreamer";
    };

    struct VirtualGeometryStreamerStats {
        FixedSlotPagePoolStats PoolStats{};
        uint32_t RegisteredAssetCount = 0u;
        uint32_t ResidentPageCount = 0u;
        uint32_t InFlightIOJobCount = 0u;
        uint32_t InFlightGPUUploadCount = 0u;
        uint64_t TotalPagesRequested = 0ull;
        uint64_t TotalPagesDecoded = 0ull;
        uint64_t TotalPagesUploaded = 0ull;
        uint64_t TotalPagesDecodeFailed = 0ull;
        uint64_t TotalReadbackCompleted = 0ull;
        uint64_t TotalOverflowDroppedRequests = 0ull;
        uint64_t TotalUploadBackpressureFrames = 0ull;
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

        bool IsValid() const { return m_Initialized && m_PagePool.IsValid() && m_UploadStreamer.IsValid(); }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        /// Registers a cooked `.kitebin` VPAG asset (loose disk or mounted KTPK v2), reading only header + Root Page(s).
        KITE_API bool RegisterStreamingAsset(const std::filesystem::path& kitebinPath,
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

        /// Reclaims finished uploads, allocates physical slots, and records bounded NRIStreamer copy batches.
        KITE_API bool RecordPendingPageUploads(RHI::RHICommandBuffer& cmd);

        /// Associates the frame's submitted RHICompletionToken with pending uploads/readbacks and advances NRIStreamer async.
        KITE_API void StampFrameCompletion(RHI::RHICompletionToken frameToken);

        KITE_API bool IsPageResident(uint32_t assetID, uint32_t pageIndex) const;
        KITE_API uint16_t GetPhysicalSlot(uint32_t assetID, uint32_t pageIndex) const;
        KITE_API uint32_t GetResidentPageCount() const;
        KITE_API VirtualGeometryStreamerStats GetStats() const;

        /// Test/diagnostic helper reading back VRAM contents of one 128 KB physical slot (stalls only on test call).
        KITE_API bool ReadbackSlotBytesForTest(uint16_t physicalSlot,
                                               uint32_t byteCount,
                                               std::vector<uint8_t>& outBytes) const;

        FixedSlotPagePool& GetPool() { return m_PagePool; }
        const FixedSlotPagePool& GetPool() const { return m_PagePool; }
        const RHI::RHIBuffer* GetPageRequestHeaderBuffer() const { return IsValid() ? &m_PageReqHeaderBuf : nullptr; }
        const RHI::RHIBuffer* GetPageRequestHashKeysBuffer() const { return IsValid() ? &m_PageReqHashKeysBuf : nullptr; }
        const RHI::RHIBuffer* GetPageRequestHashPrioritiesBuffer() const { return IsValid() ? &m_PageReqHashPrioritiesBuf : nullptr; }

    private:
        enum class PageResidencyState : uint8_t {
            Missing = 0,
            IORequested = 1,
            UploadQueued = 2,
            Resident = 3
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
            std::filesystem::path KitebinPath;
            std::shared_ptr<const VirtualGeometryOpenedStream> Stream;
            std::vector<PageResidencyState> PageStates;
            std::vector<uint16_t> PagePhysicalSlots;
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
            nri::DescriptorSet* SyntheticSpace2Set = nullptr;
            bool PendingReadback = false;
            RHI::RHICompletionToken Token{};
        };

        bool CreatePipelinesAndBuffers();
        void DrainCompletedAsyncDecodes();

        VirtualGeometryStreamerDesc m_Desc{};
        FixedSlotPagePool m_PagePool;
        RHI::RHIStreamer m_UploadStreamer;

        RHI::RHIBuffer m_PageReqHeaderBuf;
        RHI::RHIBuffer m_PageReqRecordsBuf;
        RHI::RHIBuffer m_PageReqHashKeysBuf;
        RHI::RHIBuffer m_PageReqHashPrioritiesBuf;

        RHI::RHIPipelineLayout m_ClearLayout;
        RHI::RHIPipelineLayout m_SyntheticLayout;
        RHI::RHIShaderBytecode m_ClearCS;
        RHI::RHIShaderBytecode m_CompactCS;
        RHI::RHIShaderBytecode m_SyntheticCS;
        nri::Pipeline* m_ClearPSO = nullptr;
        nri::Pipeline* m_CompactPSO = nullptr;
        nri::Pipeline* m_SyntheticPSO = nullptr;

        RHI::RHIDescriptorPool m_DescriptorPool;
        nri::DescriptorSet* m_Space2Set = nullptr;
        std::vector<ReadbackRingSlot> m_ReadbackRing;
        uint32_t m_ActiveReadbackSlot = 0u;
        uint32_t m_LastRecordedReadbackSlot = UINT32_MAX;
        uint32_t m_LastFrameIndex = 0u;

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
        uint64_t m_TotalReadbackCompleted = 0ull;
        uint64_t m_TotalOverflowDroppedRequests = 0ull;
        uint64_t m_TotalUploadBackpressureFrames = 0ull;

        std::string m_Diagnostic;
        bool m_Initialized = false;
    };

} // namespace Kite
