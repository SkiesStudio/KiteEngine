#include <Axle/RHI/RHIIndirectCommandBatch.hpp>
#include <Axle/RHI/RHIDevice.hpp>

#include <algorithm>
#include <limits>

namespace Axle::RHI {

    RHIIndirectCommandBatch::~RHIIndirectCommandBatch() {
        Shutdown();
    }

    bool RHIIndirectCommandBatch::Init(const RHIIndirectCommandBatchDesc& desc) {
        Shutdown();

        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources() || desc.MaxDrawCount == 0 ||
            desc.FrameSlotCount == 0 || desc.FrameSlotCount > 8u ||
            desc.CommandStride < sizeof(nri::DrawIndexedDesc) || (desc.CommandStride % 4u) != 0) {
            return false;
        }
        if (static_cast<uint64_t>(desc.MaxDrawCount) > std::numeric_limits<uint64_t>::max() / desc.CommandStride) {
            return false;
        }

        const auto& caps = device.GetCapabilities();
        if (caps.MaxDrawIndirectCount > 0 && desc.MaxDrawCount > caps.MaxDrawIndirectCount) {
            return false;
        }
        if (desc.RequestedMode == RHIIndirectCountMode::HardwareCountBuffer && !caps.SupportsDrawIndirectCount) {
            return false;
        }

        const RHIIndirectCountMode resolvedMode =
            (desc.RequestedMode == RHIIndirectCountMode::FixedCount || !caps.SupportsDrawIndirectCount)
                ? RHIIndirectCountMode::FixedCount
                : RHIIndirectCountMode::HardwareCountBuffer;

        const uint64_t argBufferBytes = static_cast<uint64_t>(desc.MaxDrawCount) * desc.CommandStride;
        const std::vector<uint8_t> zeroArgs(static_cast<size_t>(argBufferBytes), 0u);
        const uint32_t zeroCount[4] = {0u, 0u, 0u, 0u};

        std::vector<FrameSlot> candidateSlots(desc.FrameSlotCount);
        for (uint32_t i = 0; i < desc.FrameSlotCount; ++i) {
            RHIBufferDesc argDesc;
            argDesc.Size = argBufferBytes;
            argDesc.StructureStride = desc.ByteAddress ? 0u : desc.CommandStride;
            argDesc.ByteAddress = desc.ByteAddress;
            argDesc.Usage = RHIBufferUsage::Argument | RHIBufferUsage::ShaderResourceStorage | RHIBufferUsage::ShaderResource;
            argDesc.MemoryLocation = RHIMemoryLocation::Device;
            argDesc.DebugName = desc.DebugName + "_Args_Slot" + std::to_string(i);
            if (!candidateSlots[i].ArgumentBuffer.Init(argDesc, zeroArgs.data())) {
                return false;
            }

            RHIBufferDesc countDesc;
            countDesc.Size = sizeof(zeroCount);
            countDesc.StructureStride = desc.ByteAddress ? 0u : static_cast<uint32_t>(sizeof(uint32_t));
            countDesc.ByteAddress = desc.ByteAddress;
            countDesc.Usage = RHIBufferUsage::Argument | RHIBufferUsage::ShaderResourceStorage | RHIBufferUsage::ShaderResource;
            countDesc.MemoryLocation = RHIMemoryLocation::Device;
            countDesc.DebugName = desc.DebugName + "_Count_Slot" + std::to_string(i);
            if (!candidateSlots[i].CountBuffer.Init(countDesc, zeroCount)) {
                return false;
            }
        }

        m_Slots = std::move(candidateSlots);
        m_DeviceEpoch = device.GetEpoch();
        m_MaxDrawCount = desc.MaxDrawCount;
        m_CommandStride = desc.CommandStride;
        m_ResolvedMode = resolvedMode;
        return true;
    }

    void RHIIndirectCommandBatch::Shutdown() {
        for (auto& slot : m_Slots) {
            slot.ArgumentBuffer.Shutdown();
            slot.CountBuffer.Shutdown();
        }
        m_Slots.clear();
        m_DeviceEpoch = 0;
        m_MaxDrawCount = 0;
        m_CommandStride = sizeof(nri::DrawIndexedDesc);
        m_ResolvedMode = RHIIndirectCountMode::FixedCount;
    }

    bool RHIIndirectCommandBatch::IsValid() const {
        if (m_Slots.empty() || m_DeviceEpoch == 0 || m_DeviceEpoch != RHIDevice::Get().GetEpoch()) {
            return false;
        }
        for (const auto& slot : m_Slots) {
            if (!slot.ArgumentBuffer.IsValid() || !slot.CountBuffer.IsValid()) {
                return false;
            }
        }
        return true;
    }

    const RHIBuffer* RHIIndirectCommandBatch::GetArgumentBuffer(uint32_t slotIndex) const {
        return slotIndex < m_Slots.size() ? &m_Slots[slotIndex].ArgumentBuffer : nullptr;
    }

    RHIBuffer* RHIIndirectCommandBatch::GetArgumentBuffer(uint32_t slotIndex) {
        return slotIndex < m_Slots.size() ? &m_Slots[slotIndex].ArgumentBuffer : nullptr;
    }

    const RHIBuffer* RHIIndirectCommandBatch::GetCountBuffer(uint32_t slotIndex) const {
        return slotIndex < m_Slots.size() ? &m_Slots[slotIndex].CountBuffer : nullptr;
    }

    RHIBuffer* RHIIndirectCommandBatch::GetCountBuffer(uint32_t slotIndex) {
        return slotIndex < m_Slots.size() ? &m_Slots[slotIndex].CountBuffer : nullptr;
    }

    RHIResourceLease RHIIndirectCommandBatch::AcquireArgumentLease(uint32_t slotIndex) const {
        return slotIndex < m_Slots.size() ? m_Slots[slotIndex].ArgumentBuffer.AcquireLease() : RHIResourceLease{};
    }

    RHIResourceLease RHIIndirectCommandBatch::AcquireCountLease(uint32_t slotIndex) const {
        return slotIndex < m_Slots.size() ? m_Slots[slotIndex].CountBuffer.AcquireLease() : RHIResourceLease{};
    }

    bool RHIIndirectCommandBatch::RecordDrawIndexed(RHICommandBuffer& commands,
                                                    uint32_t slotIndex,
                                                    uint32_t drawCapOverride,
                                                    uint64_t argOffset,
                                                    uint64_t countOffset) const {
        if (!IsValid() || slotIndex >= m_Slots.size()) {
            return false;
        }
        const uint32_t effectiveDrawNum =
            drawCapOverride == 0 ? m_MaxDrawCount : std::min(drawCapOverride, m_MaxDrawCount);
        const FrameSlot& slot = m_Slots[slotIndex];
        const RHIBuffer* countBuf = UsesHardwareCountBuffer() ? &slot.CountBuffer : nullptr;
        const uint64_t effectiveCountOffset = UsesHardwareCountBuffer() ? countOffset : 0ull;
        return commands.RecordDrawIndexedIndirect(slot.ArgumentBuffer, argOffset, effectiveDrawNum,
                                                  m_CommandStride, countBuf, effectiveCountOffset);
    }

} // namespace Axle::RHI
