#pragma once

#include <Kite/Export.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/VirtualGeometryStreamingData.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct FixedSlotPagePoolDesc {
        uint64_t PoolBudgetBytes = kVGDefaultPoolBudgetBytes; // Default 256 MB (2,048 x 128 KB slots)
        uint32_t SlotSizeBytes = kVGPhysicalSlotBytes;      // Fixed 128 KB physical slot
        std::string DebugName = "NaniteFixedSlotPagePool";
    };

    struct FixedSlotPagePoolStats {
        uint64_t CapacityBytes = 0ull;
        uint64_t UsedBytes = 0ull;
        uint64_t FreeBytes = 0ull;
        uint64_t RetiredPendingBytes = 0ull;
        uint64_t ExternalFragmentationBytes = 0ull; // Invariant: always 0 for fixed-slot pools
        uint32_t TotalSlotCount = 0u;
        uint32_t AllocatedSlotCount = 0u;
        uint32_t PinnedSlotCount = 0u;
        uint32_t FreeSlotCount = 0u;
        uint32_t RetiredPendingSlotCount = 0u;
        uint64_t TotalAllocations = 0ull;
        uint64_t TotalFrees = 0ull;
        uint64_t TotalReclaims = 0ull;
        uint64_t PoolGeneration = 0ull;
        uint64_t DeviceEpoch = 0ull;
        uint32_t DeviceResetCount = 0u;
    };

    /**
     * @brief Dedicated zero-fragmentation VRAM buffer partitioned into fixed 128 KB slots
     *        for virtual geometry VPAG page streaming. Strictly separate from UnifiedGeometryArena
     *        and reported to M24 MemoryTelemetryRegistry under NaniteFixedSlotPagePool.
     */
    class FixedSlotPagePool {
    public:
        FixedSlotPagePool() = default;
        KITE_API ~FixedSlotPagePool();

        FixedSlotPagePool(const FixedSlotPagePool&) = delete;
        FixedSlotPagePool& operator=(const FixedSlotPagePool&) = delete;

        KITE_API bool Init(const FixedSlotPagePoolDesc& desc = {});
        KITE_API void Shutdown();
        KITE_API bool EnsureDeviceEpoch();

        bool IsValid() const { return m_Initialized && m_PoolBuffer.IsValid(); }
        uint64_t GetDeviceEpoch() const { return m_DeviceEpoch; }
        uint64_t GetPoolGeneration() const { return m_PoolGeneration; }
        uint32_t GetSlotSizeBytes() const { return m_SlotSizeBytes; }
        uint32_t GetTotalSlotCount() const { return m_TotalSlotCount; }

        /// Allocates one fixed-size physical slot in O(1), reclaiming completed retired slots first.
        KITE_API bool AllocateSlot(uint16_t& outPhysicalSlot, bool pinned = false);

        /// Marks a previously allocated non-pinned (or unloading) slot retired behind `inFlightToken`.
        KITE_API bool RetireSlot(uint16_t physicalSlot, RHI::RHICompletionToken inFlightToken = {});

        /// Non-blocking check reclaiming all retired slots whose GPU completion tokens have finished.
        KITE_API uint32_t ReclaimCompletedSlots();

        /// Re-syncs the M24 MemoryTelemetryRegistry gauge without allocating or freeing.
        KITE_API void RefreshTelemetry() const;

        uint64_t GetSlotByteOffset(uint16_t physicalSlot) const {
            return static_cast<uint64_t>(physicalSlot) * static_cast<uint64_t>(m_SlotSizeBytes);
        }

        KITE_API bool DeclareRead(RenderGraph& graph, std::string_view passName) const;
        KITE_API bool DeclareWrite(RenderGraph& graph, std::string_view passName) const;

        const RHI::RHIBuffer* GetBuffer() const { return IsValid() ? &m_PoolBuffer : nullptr; }
        RHI::RHIBuffer* GetBuffer() { return IsValid() ? &m_PoolBuffer : nullptr; }
        nri::Descriptor* GetSRV() const { return IsValid() ? m_PoolBuffer.GetSRV() : nullptr; }
        nri::Descriptor* GetUAV() const { return IsValid() ? m_PoolBuffer.GetUAV() : nullptr; }
        RHI::RHIResourceLease AcquireBufferLease() const {
            return IsValid() ? m_PoolBuffer.AcquireLease() : RHI::RHIResourceLease{};
        }

        KITE_API FixedSlotPagePoolStats GetStats() const;
        const std::string& GetLastDiagnostic() const { return m_LastDiagnostic; }

    private:
        enum class SlotState : uint8_t {
            Free = 0,
            Allocated = 1,
            Pinned = 2,
            RetiredPending = 3
        };

        struct RetiredSlotEntry {
            uint16_t PhysicalSlot = 0u;
            RHI::RHICompletionToken Token{};
        };

        FixedSlotPagePoolDesc m_Desc{};
        RHI::RHIBuffer m_PoolBuffer;
        uint32_t m_SlotSizeBytes = kVGPhysicalSlotBytes;
        uint32_t m_TotalSlotCount = 0u;
        uint32_t m_AllocatedSlotCount = 0u;
        uint32_t m_PinnedSlotCount = 0u;
        uint64_t m_TotalAllocations = 0ull;
        uint64_t m_TotalFrees = 0ull;
        uint64_t m_TotalReclaims = 0ull;
        uint64_t m_PoolGeneration = 0ull;
        uint64_t m_DeviceEpoch = 0ull;
        uint32_t m_DeviceResetCount = 0u;
        bool m_Initialized = false;

        std::vector<SlotState> m_SlotStates;
        std::vector<uint16_t> m_FreeSlots;
        std::vector<RetiredSlotEntry> m_RetiredSlots;
        std::string m_LastDiagnostic;
    };

} // namespace Kite
