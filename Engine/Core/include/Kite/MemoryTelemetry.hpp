#pragma once
#include <Kite/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    enum class MemoryDomainKind : uint8_t {
        PhysicalBacking = 0,
        LogicalBreakdown = 1
    };

    enum class MemoryDomain : uint32_t {
        // PhysicalBacking domains (summed into TotalPhysicalBytes)
        Core = 0,
        SceneECS,
        PhysicsTempAllocator,
        AnimationScratch,
        VFXPools,
        RHI_Buffers,
        RHI_Textures,
        RHI_MemoryBlocks,
        RenderExtractionScratch,
        PoseSearchDatabase,

        // LogicalBreakdown domains (non-additive breakdown views; never summed into TotalPhysicalBytes)
        UnifiedGeometryArena,
        NaniteFixedSlotPagePool,
        VSMPhysicalPagePool,
        VirtualSplatPool,
        TessellationDiceQueue,
        TransientDeformedArena,
        MorphDeltaBuffers,
        VFXCurveLUTs,
        VFXVectorFields,
        RHITransientUnaliased,
        RHITransientAliased,
        RHIAccelerationStructures,
        WaterSimulation,
        WaterClipmap,
        TerrainClipmap,
        TerrainDeformGrid,
        StaticHLODCache,

        BuiltinCount
    };

    struct MemoryDomainStats {
        uint32_t DomainId = 0;
        std::string Name;
        MemoryDomainKind Kind = MemoryDomainKind::PhysicalBacking;
        uint64_t CurrentBytes = 0;
        uint64_t PeakBytes = 0;
        uint64_t AllocationCount = 0;
        uint64_t FreeCount = 0;
    };

    struct MemoryTelemetrySnapshot {
        uint64_t TotalPhysicalBytes = 0;
        uint64_t TotalPhysicalPeakBytes = 0;
        uint64_t TotalLogicalBytes = 0;
        uint64_t VRAMUsageBytes = 0;
        uint64_t VRAMBudgetBytes = 0;
        bool VRAMQueryValid = false;
        std::vector<MemoryDomainStats> Domains;
    };

    class MemoryTelemetryRegistry {
    public:
        KITE_API static MemoryTelemetryRegistry& Get();

        KITE_API uint32_t RegisterCustomDomain(std::string_view name, MemoryDomainKind kind);

        KITE_API void RecordAlloc(MemoryDomain domain, uint64_t bytes) noexcept;
        KITE_API void RecordAlloc(uint32_t domainId, uint64_t bytes) noexcept;

        KITE_API void RecordFree(MemoryDomain domain, uint64_t bytes) noexcept;
        KITE_API void RecordFree(uint32_t domainId, uint64_t bytes) noexcept;

        KITE_API void SetGauge(MemoryDomain domain, uint64_t bytes) noexcept;
        KITE_API void SetGauge(uint32_t domainId, uint64_t bytes) noexcept;

        KITE_API void SetVRAMInfo(uint64_t usageBytes, uint64_t budgetBytes, bool valid) noexcept;

        KITE_API MemoryDomainStats GetDomainStats(MemoryDomain domain) const;
        KITE_API MemoryDomainStats GetDomainStats(uint32_t domainId) const;
        KITE_API MemoryTelemetrySnapshot GetSnapshot() const;

        KITE_API void ResetForTests();
        KITE_API void Shutdown();

    private:
        MemoryTelemetryRegistry() = default;
        ~MemoryTelemetryRegistry() = default;
        MemoryTelemetryRegistry(const MemoryTelemetryRegistry&) = delete;
        MemoryTelemetryRegistry& operator=(const MemoryTelemetryRegistry&) = delete;
    };

} // namespace Kite
