#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <NRI.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Kite::RHI {

    static_assert(sizeof(nri::DrawIndexedDesc) == 20, "M20-C1 ABI requires 20-byte nri::DrawIndexedDesc");
    static_assert(sizeof(nri::DrawDesc) == 16, "M20-C1 ABI requires 16-byte nri::DrawDesc");
    static_assert(sizeof(nri::DispatchDesc) == 12, "M20-C1 ABI requires 12-byte nri::DispatchDesc");
    static_assert(offsetof(nri::DrawIndexedDesc, indexNum) == 0, "DrawIndexedDesc.indexNum ABI mismatch");
    static_assert(offsetof(nri::DrawIndexedDesc, instanceNum) == 4, "DrawIndexedDesc.instanceNum ABI mismatch");
    static_assert(offsetof(nri::DrawIndexedDesc, baseIndex) == 8, "DrawIndexedDesc.baseIndex ABI mismatch");
    static_assert(offsetof(nri::DrawIndexedDesc, baseVertex) == 12, "DrawIndexedDesc.baseVertex ABI mismatch");
    static_assert(offsetof(nri::DrawIndexedDesc, baseInstance) == 16, "DrawIndexedDesc.baseInstance ABI mismatch");

    inline constexpr uint32_t kIndirectDrawIndexedCommandSize = sizeof(nri::DrawIndexedDesc);
    inline constexpr uint32_t kIndirectCountStrideBytes = sizeof(uint32_t);
    inline constexpr uint32_t kIndirectInstanceLookupStrideBytes = sizeof(uint32_t);

    enum class RHIIndirectCountMode : uint8_t {
        Auto = 0,
        HardwareCountBuffer,
        FixedCount
    };

    struct RHIIndirectCommandBatchDesc {
        uint32_t MaxDrawCount = 1;
        uint32_t FrameSlotCount = 3;
        uint32_t CommandStride = sizeof(nri::DrawIndexedDesc);
        RHIIndirectCountMode RequestedMode = RHIIndirectCountMode::Auto;
        bool ByteAddress = false;
        uint32_t CountCapacity = 1;
        bool EnableInstanceLookup = false;
        uint32_t MaxInstanceLookupCount = 0;
        std::string DebugName = "IndirectCommandBatch";
    };

    /**
     * @brief Multi-slot indirect draw command and count buffer batch shared by compute-to-indirect passes.
     */
    class RHIIndirectCommandBatch {
    public:
        RHIIndirectCommandBatch() = default;
        KITE_API ~RHIIndirectCommandBatch();

        RHIIndirectCommandBatch(const RHIIndirectCommandBatch&) = delete;
        RHIIndirectCommandBatch& operator=(const RHIIndirectCommandBatch&) = delete;
        RHIIndirectCommandBatch(RHIIndirectCommandBatch&&) noexcept = default;
        RHIIndirectCommandBatch& operator=(RHIIndirectCommandBatch&&) noexcept = default;

        /**
         * @brief Allocate per-frame-in-flight indirect argument and count buffers on the active device epoch.
         */
        KITE_API bool Init(const RHIIndirectCommandBatchDesc& desc);
        KITE_API void Shutdown();

        KITE_API bool IsValid() const;
        uint32_t GetFrameSlotCount() const { return static_cast<uint32_t>(m_Slots.size()); }
        uint32_t GetMaxDrawCount() const { return m_MaxDrawCount; }
        uint32_t GetCommandStride() const { return m_CommandStride; }
        uint32_t GetCountCapacity() const { return m_CountCapacity; }
        uint32_t GetMaxInstanceLookupCount() const { return m_MaxInstanceLookupCount; }
        bool HasInstanceLookupBuffer() const { return m_MaxInstanceLookupCount > 0; }
        RHIIndirectCountMode GetResolvedMode() const { return m_ResolvedMode; }
        bool UsesHardwareCountBuffer() const { return m_ResolvedMode == RHIIndirectCountMode::HardwareCountBuffer; }

        KITE_API const RHIBuffer* GetArgumentBuffer(uint32_t slotIndex) const;
        KITE_API RHIBuffer* GetArgumentBuffer(uint32_t slotIndex);
        KITE_API const RHIBuffer* GetCountBuffer(uint32_t slotIndex) const;
        KITE_API RHIBuffer* GetCountBuffer(uint32_t slotIndex);
        KITE_API const RHIBuffer* GetInstanceLookupBuffer(uint32_t slotIndex) const;
        KITE_API RHIBuffer* GetInstanceLookupBuffer(uint32_t slotIndex);
        KITE_API RHIResourceLease AcquireArgumentLease(uint32_t slotIndex) const;
        KITE_API RHIResourceLease AcquireCountLease(uint32_t slotIndex) const;
        KITE_API RHIResourceLease AcquireInstanceLookupLease(uint32_t slotIndex) const;

        KITE_API bool IsRangeValid(uint32_t slotIndex,
                                   uint32_t drawCapOverride = 0,
                                   uint64_t argOffset = 0,
                                   uint64_t countOffset = 0) const;

        /**
         * @brief Record a graph-validated indexed indirect draw using the slot's argument and resolved count policy.
         */
        KITE_API bool RecordDrawIndexed(RHICommandBuffer& commands,
                                        uint32_t slotIndex,
                                        uint32_t drawCapOverride = 0,
                                        uint64_t argOffset = 0,
                                        uint64_t countOffset = 0) const;

    private:
        struct FrameSlot {
            RHIBuffer ArgumentBuffer;
            RHIBuffer CountBuffer;
            RHIBuffer InstanceLookupBuffer;
        };

        std::vector<FrameSlot> m_Slots;
        uint64_t m_DeviceEpoch = 0;
        uint32_t m_MaxDrawCount = 0;
        uint32_t m_CommandStride = sizeof(nri::DrawIndexedDesc);
        uint32_t m_CountCapacity = 0;
        uint32_t m_MaxInstanceLookupCount = 0;
        RHIIndirectCountMode m_ResolvedMode = RHIIndirectCountMode::FixedCount;
    };

} // namespace Kite::RHI
