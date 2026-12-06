#pragma once

#include <Kite/Export.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct UnifiedGeometryArenaDesc {
        uint64_t InitialCapacityBytes       = 8ull * 1024ull * 1024ull;
        uint64_t MaxCapacityBytes           = 256ull * 1024ull * 1024ull;
        std::string DebugName               = "UnifiedGeometryArena";
        uint64_t DeviceMemoryBudgetBytes    = 0ull;  // 0 = use MaxCapacityBytes
        uint64_t OptionalProductBudgetBytes = 0ull;  // 0 = share DeviceMemoryBudgetBytes
        uint64_t StagingBudgetBytes         = 64ull * 1024ull * 1024ull;
    };

    enum class GeometryAdmissionStatus : uint8_t {
        AdmittedFallbackAndMeshlets = 0,
        FallbackOnlyNoMeshletsProvided,
        FallbackOnlyMeshletInvalid,
        FallbackOnlyMeshletBudgetExceeded,
        FallbackOnlyOptionalBudgetExceeded,
        FallbackOnlyStagingBudgetExceeded,
        FallbackOnlyUploadFailed,
        RejectedInvalidFallback,
        RejectedDeviceBudgetExceeded,
        RejectedStagingBudgetExceeded,
        RejectedUploadFailed
    };

    const char* GeometryAdmissionStatusName(GeometryAdmissionStatus status);

    struct ArenaGeometryHandle {
        uint64_t AssetKey                  = 0ull;
        uint64_t GeometryGeneration        = 0ull;
        uint64_t DeviceEpoch               = 0ull;
        uint64_t ArenaGeneration           = 0ull;

        uint64_t VertexByteOffset          = 0ull;
        uint64_t VertexByteSize            = 0ull;
        uint64_t IndexByteOffset           = 0ull;
        uint64_t IndexByteSize             = 0ull;
        uint64_t LODRecordByteOffset       = 0ull;
        uint64_t LODRecordByteSize         = sizeof(GPUGeometryLODRecord);

        uint64_t MeshletDescByteOffset     = 0ull;
        uint64_t MeshletDescByteSize       = 0ull;
        uint64_t MeshletIndexByteOffset    = 0ull;
        uint64_t MeshletIndexByteSize      = 0ull;
        uint64_t HierarchyByteOffset       = 0ull;
        uint64_t HierarchyByteSize         = 0ull;

        uint32_t VertexCount               = 0u;
        uint32_t IndexCount                = 0u;
        uint32_t LODCount                  = 1u;
        int32_t  BaseVertex                = 0;
        uint32_t BaseIndex                 = 0u;
        uint32_t MeshletCount              = 0u;
        uint32_t MeshletExpandedIndexCount = 0u;
        bool     HasMeshlets               = false;
        bool     HasHierarchy              = false;
        bool     Valid                     = false;
    };

    struct AssetGeometryAdmissionRequest {
        uint64_t AssetKey = 0ull;
        std::string AssetName;
        std::shared_ptr<const RHI::RHIMeshView> FallbackMeshView;
        const StaticMeshletData* OptionalMeshlets = nullptr;
        const void* OptionalHierarchyData = nullptr;
        uint64_t OptionalHierarchyBytes = 0ull;
        RHI::RHICompletionToken PreviousInFlightToken{};
        bool SimulateFallbackUploadFailure = false;
        bool SimulateOptionalUploadFailure = false;
    };

    struct AssetAdmissionReport {
        uint64_t AssetKey                  = 0ull;
        std::string AssetName;
        GeometryAdmissionStatus Status     = GeometryAdmissionStatus::RejectedInvalidFallback;
        bool AcceptedNewGeneration         = false;
        bool FallbackResident              = false;
        bool MeshletsResident              = false;
        bool HierarchyResident             = false;
        bool RetainedPreviousGeneration    = false;
        uint64_t ActiveGeometryGeneration  = 0ull;
        uint64_t FallbackBytes             = 0ull;
        uint64_t MeshletBytes              = 0ull;
        uint64_t HierarchyBytes            = 0ull;
        uint64_t StagingBytes              = 0ull;
        std::string Reason;
    };

    struct UnifiedGeometryArenaStats {
        uint64_t CapacityBytes              = 0ull;
        uint64_t DeviceBudgetBytes          = 0ull;
        uint64_t OptionalProductBudgetBytes = 0ull;
        uint64_t StagingBudgetBytes         = 0ull;
        uint64_t UsedBytes                  = 0ull;
        uint64_t FreeBytes                  = 0ull;
        uint64_t FallbackUsedBytes          = 0ull;
        uint64_t MeshletUsedBytes           = 0ull;
        uint64_t HierarchyUsedBytes         = 0ull;
        uint64_t RawUsedBytes               = 0ull;
        uint64_t OverlappingRetiredBytes    = 0ull;
        uint64_t RetiredPendingBytes        = 0ull;
        uint64_t StagingUsedBytes           = 0ull;
        uint64_t StagingPeakBytes           = 0ull;
        uint32_t LiveMeshCount              = 0u;
        uint32_t AdmittedMeshletAssetCount  = 0u;
        uint32_t FallbackOnlyAssetCount     = 0u;
        uint32_t BudgetRejectionCount       = 0u;
        uint32_t FailedUploadCount          = 0u;
        uint64_t ArenaGeneration            = 0ull;
        uint32_t GrowthCount                = 0u;
        uint32_t DeviceResetCount           = 0u;
        std::string LastDiagnostic;
    };

    /**
     * @brief Single ByteAddressBuffer geometry arena (`space8`) shared by GPU culling and indirect drawing,
     *        with preflighted discrete-LOD fallback, optional meshlet/hierarchy budget admission,
     *        separate staging memory domain accounting, and generation-safe hot-reload retention.
     */
    class UnifiedGeometryArena {
    public:
        static constexpr uint64_t kArenaAlignmentBytes = 64ull; // Matches sizeof(RHI::RHIVertex3D)

        UnifiedGeometryArena() = default;
        KITE_API ~UnifiedGeometryArena();

        UnifiedGeometryArena(const UnifiedGeometryArena&) = delete;
        UnifiedGeometryArena& operator=(const UnifiedGeometryArena&) = delete;

        KITE_API bool Init(const UnifiedGeometryArenaDesc& desc = {});
        KITE_API void Shutdown();

        bool IsValid() const { return m_Initialized && m_Buffer.IsValid(); }
        uint64_t GetDeviceEpoch() const { return m_DeviceEpoch; }
        uint64_t GetArenaGeneration() const { return m_ArenaGeneration; }

        /// Dynamically updates effective device, staging, and optional-product memory budgets.
        KITE_API void SetMemoryBudgets(uint64_t deviceBudgetBytes,
                                       uint64_t stagingBudgetBytes,
                                       uint64_t optionalProductBudgetBytes = 0ull);
        KITE_API uint64_t GetEffectiveDeviceBudgetBytes() const;
        uint64_t GetStagingBudgetBytes() const { return m_Desc.StagingBudgetBytes; }

        /// Admits a full asset generation (preflighted fallback first, then optional meshlets/hierarchy).
        KITE_API ArenaGeometryHandle AdmitAssetGeneration(const AssetGeometryAdmissionRequest& request,
                                                          RHI::RHICommandBuffer* activeCmd = nullptr,
                                                          AssetAdmissionReport* outReport = nullptr);

        /// Admits (or returns cached) immutable RHIMeshView vertex, index, and LOD descriptor blocks.
        KITE_API ArenaGeometryHandle AdmitMeshView(const std::shared_ptr<const RHI::RHIMeshView>& meshView,
                                                   RHI::RHICommandBuffer* activeCmd = nullptr);
        KITE_API bool IsMeshViewAdmitted(const std::shared_ptr<const RHI::RHIMeshView>& meshView) const;
        KITE_API bool HasMeshletsForMeshView(const std::shared_ptr<const RHI::RHIMeshView>& meshView) const;

        /// Retires a tracked asset's resident blocks behind inFlightToken.
        KITE_API void RetireAsset(uint64_t assetKey, RHI::RHICompletionToken inFlightToken = {});

        KITE_API std::optional<AssetAdmissionReport> FindAssetReport(uint64_t assetKey) const;
        KITE_API std::vector<AssetAdmissionReport> GetAllAssetReports() const;

        /// Suballocates 64-byte aligned arena memory and copies raw payload into it.
        KITE_API bool SuballocateAndUploadRaw(const void* data,
                                              uint64_t sizeBytes,
                                              uint64_t& outByteOffset,
                                              RHI::RHICommandBuffer* activeCmd = nullptr);

        /// Retires a raw allocation once the provided completion token has retired on the GPU.
        KITE_API void RetireAllocation(uint64_t offset, uint64_t sizeBytes, RHI::RHICompletionToken token);

        /// Stamps any staging allocations recorded onto an external activeCmd with its submission token.
        KITE_API void StampPendingStaging(RHI::RHICompletionToken token);

        /// Releases completed retired blocks & staging buffers back to the free list.
        KITE_API void ReclaimCompletedAllocations();

        KITE_API bool BindVertexAndIndexBuffers(RHI::RHICommandBuffer& commands) const;
        KITE_API bool DeclareRead(RenderGraph& graph, std::string_view pass) const;

        const RHI::RHIBuffer* GetBuffer() const { return IsValid() ? &m_Buffer : nullptr; }
        RHI::RHIBuffer* GetBuffer() { return IsValid() ? &m_Buffer : nullptr; }
        nri::Descriptor* GetSRV() const { return IsValid() ? m_Buffer.GetSRV() : nullptr; }
        RHI::RHIResourceLease AcquireBufferLease() const { return IsValid() ? m_Buffer.AcquireLease() : RHI::RHIResourceLease{}; }

        KITE_API UnifiedGeometryArenaStats GetStats() const;
        uint32_t GetMaxAdmittedBVHDepth() const { return m_MaxAdmittedBVHDepth; }
        const std::string& GetLastDiagnostic() const { return m_LastDiagnostic; }

    private:
        enum class MemoryDomain : uint8_t {
            Fallback = 0,
            Meshlet,
            Hierarchy,
            Raw
        };

        struct FreeBlock {
            uint64_t Offset = 0ull;
            uint64_t Size   = 0ull;
        };

        struct RetiredBlock {
            uint64_t Offset = 0ull;
            uint64_t Size   = 0ull;
            RHI::RHICompletionToken Token{};
        };

        struct StagingAllocation {
            RHI::RHIBuffer Buffer;
            RHI::RHICompletionToken Token{};
            bool PendingStamp = false;
        };

        struct UploadCommandSlot {
            RHI::RHICommandBuffer Commands;
            RHI::RHICompletionToken Token{};
        };

        struct MeshCacheKey {
            uint64_t GeometryGeneration = 0ull;
            uint32_t VertexSlot         = 0u;
            uint32_t IndexSlot          = 0u;
            bool operator==(const MeshCacheKey&) const = default;
        };

        struct MeshCacheKeyHash {
            size_t operator()(const MeshCacheKey& k) const noexcept {
                const uint64_t h0 = k.GeometryGeneration;
                const uint64_t h1 = (static_cast<uint64_t>(k.VertexSlot) << 32u) | k.IndexSlot;
                return std::hash<uint64_t>{}(h0 ^ (h1 * 0x9e3779b97f4a7c15ull));
            }
        };

        struct ActiveAssetRecord {
            MeshCacheKey CacheKey{};
            ArenaGeometryHandle Handle{};
            AssetAdmissionReport Report{};
        };

        static uint64_t AlignUp64(uint64_t value);
        static MeshCacheKey MakeCacheKey(const RHI::RHIMeshView& view);
        uint64_t ComputeStagingUsedBytes() const;
        bool CheckDeviceBudget(uint64_t additionalBytes) const;
        bool CheckStagingBudget(uint64_t additionalStagingBytes) const;
        bool EnsureDeviceEpoch();
        bool CreateArenaBuffer(uint64_t capacityBytes, RHI::RHIBuffer& outBuffer) const;
        bool EnsureCapacityFor(uint64_t requiredBytes, RHI::RHICommandBuffer* activeCmd);
        bool AllocateRange(uint64_t alignedSize, MemoryDomain domain, uint64_t& outOffset, RHI::RHICommandBuffer* activeCmd);
        void RollbackRange(uint64_t offset, uint64_t alignedSize, MemoryDomain domain);
        void MoveActiveRangeToRetired(uint64_t offset, uint64_t alignedSize, MemoryDomain domain, RHI::RHICompletionToken token);
        void RetireHandleBlocks(const ArenaGeometryHandle& handle, RHI::RHICompletionToken token, bool retireFallback, bool retireOptional);
        void InsertFreeBlock(uint64_t offset, uint64_t size);
        RHI::RHIBuffer* AcquireStagingBuffer(uint64_t sizeBytes, const void* data, bool pendingExternalStamp, RHI::RHICompletionToken immediateToken);
        RHI::RHICommandBuffer* BeginImmediateUpload(UploadCommandSlot*& outSlot);
        bool FinishImmediateUpload(UploadCommandSlot* slot);
        bool UploadFallbackInternal(const std::shared_ptr<const RHI::RHIMeshView>& meshView,
                                    RHI::RHICommandBuffer* activeCmd,
                                    bool simulateFailure,
                                    ArenaGeometryHandle& outHandle,
                                    uint64_t& outStagingBytes,
                                    GeometryAdmissionStatus& outFailStatus,
                                    std::string& outFailReason);
        bool UploadOptionalInternal(const ArenaGeometryHandle& fallbackHandle,
                                    const StaticMeshletData* meshlets,
                                    const void* hierarchyData,
                                    uint64_t hierarchyBytes,
                                    RHI::RHICommandBuffer* activeCmd,
                                    bool simulateFailure,
                                    ArenaGeometryHandle& inOutHandle,
                                    uint64_t& outStagingBytes,
                                    GeometryAdmissionStatus& outFailStatus,
                                    std::string& outFailReason);

        UnifiedGeometryArenaDesc m_Desc{};
        RHI::RHIBuffer m_Buffer;
        uint64_t m_DeviceEpoch = 0ull;
        uint64_t m_CapacityBytes = 0ull;
        uint64_t m_HighWaterBytes = 0ull;
        uint64_t m_UsedBytes = 0ull;
        uint64_t m_FallbackUsedBytes = 0ull;
        uint64_t m_MeshletUsedBytes = 0ull;
        uint64_t m_HierarchyUsedBytes = 0ull;
        uint64_t m_RawUsedBytes = 0ull;
        uint64_t m_OverlappingRetiredBytes = 0ull;
        uint64_t m_StagingPeakBytes = 0ull;
        uint32_t m_BudgetRejectionCount = 0u;
        uint32_t m_FailedUploadCount = 0u;
        uint64_t m_ArenaGeneration = 0ull;
        uint32_t m_GrowthCount = 0u;
        uint32_t m_DeviceResetCount = 0u;
        uint32_t m_MaxAdmittedBVHDepth = 0u;
        bool m_Initialized = false;

        std::vector<FreeBlock> m_FreeBlocks;
        std::vector<RetiredBlock> m_RetiredBlocks;
        std::deque<StagingAllocation> m_StagingAllocations;
        std::deque<UploadCommandSlot> m_UploadCommandPool;
        std::vector<RHI::RHIBuffer> m_RetiredArenaBuffers;
        std::unordered_map<MeshCacheKey, ArenaGeometryHandle, MeshCacheKeyHash> m_CachedMeshes;
        std::unordered_map<uint64_t, ActiveAssetRecord> m_ActiveAssets;
        std::string m_LastDiagnostic;
    };

} // namespace Kite
