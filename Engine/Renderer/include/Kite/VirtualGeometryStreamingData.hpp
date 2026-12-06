#pragma once

#include <cstdint>

namespace Kite {
    namespace RHI {
        class RHIBuffer;
    }

    inline constexpr uint32_t kVGPhysicalSlotBytes             = 128u * 1024u; // 128 KB fixed physical VRAM slot
    inline constexpr uint64_t kVGDefaultPoolBudgetBytes        = 256ull * 1024ull * 1024ull; // 256 MB default streaming pool
    inline constexpr uint32_t kVGInvalidPhysicalSlot           = 0xFFFFu;
    inline constexpr uint32_t kVGInvalidPageTableIndex         = 0xFFFFFFFFu;
    inline constexpr uint32_t kVGInvalidGroupBitIndex          = 0xFFFFFFFFu;
    inline constexpr uint32_t kVGDefaultMaxPageTableEntries    = 16384u;
    inline constexpr uint32_t kVGDefaultMaxGroupResidencyBits  = 262144u; // 8,192 uint32 words = 32 KB
    inline constexpr uint32_t kVGMaxFixupCommandsPerFrame      = 4096u;
    inline constexpr uint32_t kVGPageRequestCapacity           = 4096u;
    inline constexpr uint32_t kVGPageRequestHashCapacity       = 8192u; // Must remain a power of two >= 2 * capacity
    inline constexpr uint32_t kVGPageRequestHashEmptyKey       = 0xFFFFFFFFu;
    inline constexpr uint32_t kVGPageTableFlagResident         = 1u << 31;
    inline constexpr uint32_t kVGPageTableFlagRoot             = 1u << 30;
    inline constexpr uint32_t kVGPageTableSlotMask             = 0xFFFFu;

    /// Byte-locked 16-byte GPU page feedback header written atomically by CSCompactPageRequests.
    struct alignas(16) GPUPageRequestHeader {
        uint32_t RequestCount = 0u;
        uint32_t DroppedOverflowCount = 0u;
        uint32_t MaxRequests = kVGPageRequestCapacity;
        uint32_t FrameIndex = 0u;

        bool operator==(const GPUPageRequestHeader&) const = default;
    };
    static_assert(sizeof(GPUPageRequestHeader) == 16, "GPUPageRequestHeader must be 16 bytes");

    /// Byte-locked 16-byte GPU-to-CPU streaming request record emitted once per unique requested page.
    struct alignas(16) GPUPageRequestRecord {
        uint32_t AssetRuntimeID = 0u;
        uint32_t PageIndex = 0u;
        uint32_t PriorityScore = 0u;
        uint32_t FrameStamp = 0u;

        bool operator==(const GPUPageRequestRecord&) const = default;
    };
    static_assert(sizeof(GPUPageRequestRecord) == 16, "GPUPageRequestRecord must be 16 bytes");

    /// Byte-locked 16-byte GPU page table slot read by BVH traversal & SW/HW cluster fetch shaders.
    struct alignas(16) GPUPageTableEntry {
        uint32_t PhysicalSlotAndFlags = kVGInvalidPhysicalSlot; // bit31=Resident, bit30=Root, bits0..15=PhysicalSlot
        uint32_t PageByteOffset = 0u;                           // PhysicalSlot * 128 KB inside FixedSlotPagePool
        uint32_t AssetRuntimeID = 0u;
        uint32_t Generation = 0u;

        bool operator==(const GPUPageTableEntry&) const = default;
    };
    static_assert(sizeof(GPUPageTableEntry) == 16, "GPUPageTableEntry must be 16 bytes");

    /// Byte-locked 16-byte atomic GPU page-table / hierarchy fixup command staged on page load or eviction.
    struct alignas(16) GPUPageFixupCommand {
        uint32_t GlobalPageTableIndex = 0u;
        uint32_t PhysicalSlotAndFlags = kVGInvalidPhysicalSlot;
        uint32_t GlobalGroupBitIndex = 0u;
        uint32_t EnableFlag = 0u; // bit0=enable group bit, bits16..31=AssetRuntimeID

        bool operator==(const GPUPageFixupCommand&) const = default;
    };
    static_assert(sizeof(GPUPageFixupCommand) == 16, "GPUPageFixupCommand must be 16 bytes");

    /// Byte-locked 32-byte per-cluster streaming cut descriptor evaluated atomically against GPU PageTable + GroupMask.
    struct alignas(16) GPUStreamingNodeDesc {
        uint32_t ParentGroupIndex = 0xFFFFFFFFu;
        uint32_t ChildGroupIndex  = 0xFFFFFFFFu;
        uint16_t OwnPageIndex     = 0u;
        uint16_t ChildPageIndex   = 0xFFFFu;
        uint32_t LevelAndFlags    = 0u; // bits0..15=Level, bit16=IsRoot
        float    SelfError        = 0.0f;
        float    ParentError      = 1e30f;
        uint32_t AssetRuntimeID   = 0u;
        uint32_t GroupBitBase     = 0u;

        bool operator==(const GPUStreamingNodeDesc&) const = default;
    };
    static_assert(sizeof(GPUStreamingNodeDesc) == 32, "GPUStreamingNodeDesc must be 32 bytes");

    /// Byte-locked 16-byte GPU streaming cut selection record (exact leaf cut vs coarser resident ancestor fallback).
    struct alignas(16) GPUStreamingCutOutput {
        uint32_t DAGNodeIndex = 0u;
        uint32_t ResultCode   = 0u; // 1=ExactResident, 2=AncestorFallback
        uint32_t PhysicalSlot = kVGInvalidPhysicalSlot;
        uint32_t OwnPageIndex = 0u;

        bool operator==(const GPUStreamingCutOutput&) const = default;
    };
    static_assert(sizeof(GPUStreamingCutOutput) == 16, "GPUStreamingCutOutput must be 16 bytes");

    inline constexpr uint32_t kVGInstanceStreamingFlagResidentRoot = 1u << 0;

    /// Byte-locked 32-byte per-instance VPAG streaming descriptor (`space8` t-binding for BVH & VSM culls).
    struct alignas(16) GPUInstanceStreamingDesc {
        uint32_t AssetRuntimeID       = 0u;
        uint32_t PageTableOffset      = 0u;
        uint32_t GroupBitOffset       = 0u;
        uint32_t ClusterPageMapOffset = 0u;

        uint32_t GroupPageMapOffset   = 0u;
        uint32_t ClusterCount         = 0u;
        uint32_t GroupCount           = 0u;
        uint32_t Flags                = 0u;

        bool operator==(const GPUInstanceStreamingDesc&) const = default;
    };
    static_assert(sizeof(GPUInstanceStreamingDesc) == 32, "GPUInstanceStreamingDesc must be 32 bytes");

    /// Non-owning frame binding snapshot exposing live VPAG tables and feedback maps to render passes.
    struct VirtualGeometrySceneBindings {
        const RHI::RHIBuffer* PagePool              = nullptr;
        const RHI::RHIBuffer* PageTable             = nullptr;
        const RHI::RHIBuffer* GroupResidencyMask    = nullptr;
        const RHI::RHIBuffer* ClusterPageMap        = nullptr;
        const RHI::RHIBuffer* GroupPageMap          = nullptr;
        const RHI::RHIBuffer* InstanceStreaming     = nullptr;
        const RHI::RHIBuffer* PageReqHashKeys       = nullptr;
        const RHI::RHIBuffer* PageReqHashPriorities = nullptr;
        uint32_t HashMask                           = kVGPageRequestHashCapacity - 1u;
        bool Active                                 = false;
    };

} // namespace Kite
