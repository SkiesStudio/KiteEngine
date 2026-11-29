#pragma once

#include <Axle/GPUInstanceData.hpp>
#include <Axle/RenderGraph.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIMesh.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Axle {

    struct UnifiedGeometryArenaDesc {
        uint64_t InitialCapacityBytes = 8ull * 1024ull * 1024ull;
        uint64_t MaxCapacityBytes     = 256ull * 1024ull * 1024ull;
        std::string DebugName         = "UnifiedGeometryArena";
    };

    struct ArenaGeometryHandle {
        uint64_t GeometryGeneration = 0ull;
        uint64_t DeviceEpoch        = 0ull;
        uint64_t ArenaGeneration    = 0ull;

        uint64_t VertexByteOffset     = 0ull;
        uint64_t VertexByteSize       = 0ull;
        uint64_t IndexByteOffset      = 0ull;
        uint64_t IndexByteSize        = 0ull;
        uint64_t LODRecordByteOffset  = 0ull;
        uint64_t LODRecordByteSize    = sizeof(GPUGeometryLODRecord);

        uint32_t VertexCount          = 0u;
        uint32_t IndexCount           = 0u;
        uint32_t LODCount             = 1u;
        int32_t  BaseVertex           = 0;
        uint32_t BaseIndex            = 0u;
        bool     Valid                = false;
    };

    struct UnifiedGeometryArenaStats {
        uint64_t CapacityBytes        = 0ull;
        uint64_t UsedBytes            = 0ull;
        uint64_t FreeBytes            = 0ull;
        uint64_t RetiredPendingBytes  = 0ull;
        uint64_t StagingUsedBytes     = 0ull;
        uint32_t LiveMeshCount        = 0u;
        uint64_t ArenaGeneration      = 0ull;
        uint32_t GrowthCount          = 0u;
        uint32_t DeviceResetCount     = 0u;
        std::string LastDiagnostic;
    };

    /**
     * @brief Single ByteAddressBuffer geometry arena (`space8`) shared by GPU culling and indirect drawing.
     */
    class UnifiedGeometryArena {
    public:
        static constexpr uint64_t kArenaAlignmentBytes = 64ull; // Matches sizeof(RHI::RHIVertex3D)

        UnifiedGeometryArena() = default;
        ~UnifiedGeometryArena();

        UnifiedGeometryArena(const UnifiedGeometryArena&) = delete;
        UnifiedGeometryArena& operator=(const UnifiedGeometryArena&) = delete;

        bool Init(const UnifiedGeometryArenaDesc& desc = {});
        void Shutdown();

        bool IsValid() const { return m_Initialized && m_Buffer.IsValid(); }
        uint64_t GetDeviceEpoch() const { return m_DeviceEpoch; }
        uint64_t GetArenaGeneration() const { return m_ArenaGeneration; }

        /// Admits (or returns cached) immutable RHIMeshView vertex, index, and LOD descriptor blocks.
        ArenaGeometryHandle AdmitMeshView(const std::shared_ptr<const RHI::RHIMeshView>& meshView,
                                          RHI::RHICommandBuffer* activeCmd = nullptr);
        bool IsMeshViewAdmitted(const std::shared_ptr<const RHI::RHIMeshView>& meshView) const;

        /// Suballocates 64-byte aligned arena memory and copies raw payload into it.
        bool SuballocateAndUploadRaw(const void* data,
                                     uint64_t sizeBytes,
                                     uint64_t& outByteOffset,
                                     RHI::RHICommandBuffer* activeCmd = nullptr);

        /// Retires a raw allocation once the provided completion token has retired on the GPU.
        void RetireAllocation(uint64_t offset, uint64_t sizeBytes, RHI::RHICompletionToken token);

        /// Stamps any staging allocations recorded onto an external activeCmd with its submission token.
        void StampPendingStaging(RHI::RHICompletionToken token);

        /// Releases completed retired blocks & staging buffers back to the free list.
        void ReclaimCompletedAllocations();

        bool BindVertexAndIndexBuffers(RHI::RHICommandBuffer& commands) const;
        bool DeclareRead(RenderGraph& graph, std::string_view pass) const;

        const RHI::RHIBuffer* GetBuffer() const { return IsValid() ? &m_Buffer : nullptr; }
        RHI::RHIBuffer* GetBuffer() { return IsValid() ? &m_Buffer : nullptr; }
        nri::Descriptor* GetSRV() const { return IsValid() ? m_Buffer.GetSRV() : nullptr; }
        RHI::RHIResourceLease AcquireBufferLease() const { return IsValid() ? m_Buffer.AcquireLease() : RHI::RHIResourceLease{}; }

        UnifiedGeometryArenaStats GetStats() const;
        const std::string& GetLastDiagnostic() const { return m_LastDiagnostic; }

    private:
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

        static uint64_t AlignUp64(uint64_t value);
        bool EnsureDeviceEpoch();
        bool CreateArenaBuffer(uint64_t capacityBytes, RHI::RHIBuffer& outBuffer) const;
        bool EnsureCapacityFor(uint64_t requiredBytes, RHI::RHICommandBuffer* activeCmd);
        bool AllocateRange(uint64_t alignedSize, uint64_t& outOffset, RHI::RHICommandBuffer* activeCmd);
        void InsertFreeBlock(uint64_t offset, uint64_t size);
        RHI::RHIBuffer* AcquireStagingBuffer(uint64_t sizeBytes, const void* data, bool pendingExternalStamp, RHI::RHICompletionToken immediateToken);
        RHI::RHICommandBuffer* BeginImmediateUpload(UploadCommandSlot*& outSlot);
        bool FinishImmediateUpload(UploadCommandSlot* slot);

        UnifiedGeometryArenaDesc m_Desc{};
        RHI::RHIBuffer m_Buffer;
        uint64_t m_DeviceEpoch = 0ull;
        uint64_t m_CapacityBytes = 0ull;
        uint64_t m_HighWaterBytes = 0ull;
        uint64_t m_UsedBytes = 0ull;
        uint64_t m_ArenaGeneration = 0ull;
        uint32_t m_GrowthCount = 0u;
        uint32_t m_DeviceResetCount = 0u;
        bool m_Initialized = false;

        std::vector<FreeBlock> m_FreeBlocks;
        std::vector<RetiredBlock> m_RetiredBlocks;
        std::vector<StagingAllocation> m_StagingAllocations;
        std::vector<UploadCommandSlot> m_UploadCommandPool;
        std::vector<RHI::RHIBuffer> m_RetiredArenaBuffers;
        std::unordered_map<MeshCacheKey, ArenaGeometryHandle, MeshCacheKeyHash> m_CachedMeshes;
        std::string m_LastDiagnostic;
    };

} // namespace Axle
