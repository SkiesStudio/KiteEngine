#include <Kite/FixedSlotPagePool.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Profiler.hpp>

#include <algorithm>

namespace Kite {

    FixedSlotPagePool::~FixedSlotPagePool() {
        Shutdown();
    }

    bool FixedSlotPagePool::Init(const FixedSlotPagePoolDesc& desc) {
        Shutdown();

        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_LastDiagnostic = "FIXED_SLOT_PAGE_POOL_INIT: RHIDevice cannot create buffers.";
            return false;
        }

        m_Desc = desc;
        m_SlotSizeBytes = std::max<uint32_t>(desc.SlotSizeBytes, 4096u);
        m_SlotSizeBytes = (m_SlotSizeBytes + 255u) & ~255u;

        const uint64_t effectiveBudget = std::max<uint64_t>(desc.PoolBudgetBytes, m_SlotSizeBytes);
        const uint64_t rawSlots = effectiveBudget / static_cast<uint64_t>(m_SlotSizeBytes);
        const uint32_t slotCount = static_cast<uint32_t>(std::clamp<uint64_t>(rawSlots, 1ull, 65534ull));
        const uint64_t capacityBytes = static_cast<uint64_t>(slotCount) * static_cast<uint64_t>(m_SlotSizeBytes);

        RHI::RHIBufferDesc bufDesc{};
        bufDesc.Size = capacityBytes;
        bufDesc.StructureStride = 0u;
        bufDesc.Usage = RHI::RHIBufferUsage::ShaderResource | RHI::RHIBufferUsage::ShaderResourceStorage;
        bufDesc.MemoryLocation = RHI::RHIMemoryLocation::Device;
        bufDesc.ByteAddress = true;
        bufDesc.DebugName = m_Desc.DebugName.empty() ? "NaniteFixedSlotPagePool" : m_Desc.DebugName;
        if (!m_PoolBuffer.Init(bufDesc)) {
            m_LastDiagnostic = "FIXED_SLOT_PAGE_POOL_INIT: failed allocating Device ByteAddressBuffer.";
            return false;
        }

        m_TotalSlotCount = slotCount;
        m_AllocatedSlotCount = 0u;
        m_PinnedSlotCount = 0u;
        m_TotalAllocations = 0ull;
        m_TotalFrees = 0ull;
        m_TotalReclaims = 0ull;
        m_DeviceEpoch = device.GetEpoch();
        m_PoolGeneration += 1ull;
        m_SlotStates.assign(slotCount, SlotState::Free);
        m_FreeSlots.clear();
        m_FreeSlots.reserve(slotCount);
        for (uint32_t i = slotCount; i > 0u; --i) {
            m_FreeSlots.push_back(static_cast<uint16_t>(i - 1u));
        }
        m_RetiredSlots.clear();
        m_Initialized = true;
        m_LastDiagnostic.clear();
        RefreshTelemetry();
        return true;
    }

    void FixedSlotPagePool::Shutdown() {
        m_RetiredSlots.clear();
        m_FreeSlots.clear();
        m_SlotStates.clear();
        m_PoolBuffer.Shutdown();
        m_TotalSlotCount = 0u;
        m_AllocatedSlotCount = 0u;
        m_PinnedSlotCount = 0u;
        m_DeviceEpoch = 0ull;
        m_DeviceResetCount = 0u;
        m_Initialized = false;
        RefreshTelemetry();
    }

    bool FixedSlotPagePool::EnsureDeviceEpoch() {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }
        const uint64_t currentEpoch = device.GetEpoch();
        if (m_Initialized && currentEpoch == m_DeviceEpoch && m_PoolBuffer.IsValid()) {
            return true;
        }
        if (!m_Initialized) {
            return false;
        }

        const uint32_t nextResets = m_DeviceResetCount +
            ((m_DeviceEpoch != 0ull && m_DeviceEpoch != currentEpoch) ? 1u : 0u);
        const uint64_t savedGen = m_PoolGeneration;
        const FixedSlotPagePoolDesc savedDesc = m_Desc;

        const bool ok = Init(savedDesc);
        m_DeviceResetCount = nextResets;
        if (ok) {
            m_PoolGeneration = savedGen + 1ull;
            m_LastDiagnostic = "FIXED_SLOT_PAGE_POOL_DEVICE_RESET: rebuilt fixed-slot VRAM pool after device epoch change.";
        }
        return ok;
    }

    void FixedSlotPagePool::RefreshTelemetry() const {
        const uint64_t activeBytes =
            static_cast<uint64_t>(m_AllocatedSlotCount) * static_cast<uint64_t>(m_SlotSizeBytes);
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::NaniteFixedSlotPagePool, activeBytes);
    }

    uint32_t FixedSlotPagePool::ReclaimCompletedSlots() {
        KITE_PROFILE_SCOPE("FixedSlotPagePool::ReclaimCompletedSlots");
        if (!m_Initialized || m_RetiredSlots.empty()) {
            return 0u;
        }

        auto& device = RHI::RHIDevice::Get();
        device.PollCompletedSubmissions();

        uint32_t reclaimed = 0u;
        size_t writeIdx = 0u;
        for (size_t i = 0u; i < m_RetiredSlots.size(); ++i) {
            const RetiredSlotEntry entry = m_RetiredSlots[i];
            const bool done = (!entry.Token) || device.IsCompleted(entry.Token);
            if (done) {
                if (entry.PhysicalSlot < m_TotalSlotCount &&
                    m_SlotStates[entry.PhysicalSlot] == SlotState::RetiredPending) {
                    m_SlotStates[entry.PhysicalSlot] = SlotState::Free;
                    m_FreeSlots.push_back(entry.PhysicalSlot);
                    m_TotalReclaims += 1ull;
                    m_TotalFrees += 1ull;
                    reclaimed += 1u;
                }
            } else {
                m_RetiredSlots[writeIdx++] = entry;
            }
        }
        m_RetiredSlots.resize(writeIdx);

        if (reclaimed > 0u) {
            RefreshTelemetry();
        }
        return reclaimed;
    }

    bool FixedSlotPagePool::AllocateSlot(uint16_t& outPhysicalSlot, bool pinned) {
        KITE_PROFILE_SCOPE("FixedSlotPagePool::AllocateSlot");
        outPhysicalSlot = static_cast<uint16_t>(kVGInvalidPhysicalSlot);
        if (!IsValid()) {
            m_LastDiagnostic = "FIXED_SLOT_PAGE_POOL_ALLOC: pool not initialized.";
            return false;
        }

        if (m_FreeSlots.empty()) {
            ReclaimCompletedSlots();
        }
        if (m_FreeSlots.empty()) {
            m_LastDiagnostic = "FIXED_SLOT_PAGE_POOL_FULL: all " + std::to_string(m_TotalSlotCount) + " slots occupied.";
            return false;
        }

        const uint16_t slot = m_FreeSlots.back();
        m_FreeSlots.pop_back();
        m_SlotStates[slot] = pinned ? SlotState::Pinned : SlotState::Allocated;
        m_AllocatedSlotCount += 1u;
        if (pinned) {
            m_PinnedSlotCount += 1u;
        }
        m_TotalAllocations += 1ull;
        outPhysicalSlot = slot;
        RefreshTelemetry();
        return true;
    }

    bool FixedSlotPagePool::RetireSlot(uint16_t physicalSlot, RHI::RHICompletionToken inFlightToken) {
        KITE_PROFILE_SCOPE("FixedSlotPagePool::RetireSlot");
        if (!m_Initialized || physicalSlot >= m_TotalSlotCount) {
            return false;
        }
        const SlotState st = m_SlotStates[physicalSlot];
        if (st == SlotState::Free || st == SlotState::RetiredPending) {
            return false;
        }

        if (st == SlotState::Pinned && m_PinnedSlotCount > 0u) {
            m_PinnedSlotCount -= 1u;
        }
        if (m_AllocatedSlotCount > 0u) {
            m_AllocatedSlotCount -= 1u;
        }

        auto& device = RHI::RHIDevice::Get();
        if (!inFlightToken || device.IsCompleted(inFlightToken)) {
            m_SlotStates[physicalSlot] = SlotState::Free;
            m_FreeSlots.push_back(physicalSlot);
            m_TotalFrees += 1ull;
        } else {
            m_SlotStates[physicalSlot] = SlotState::RetiredPending;
            m_RetiredSlots.push_back(RetiredSlotEntry{ physicalSlot, inFlightToken });
        }

        RefreshTelemetry();
        return true;
    }

    bool FixedSlotPagePool::DeclareRead(RenderGraph& graph, std::string_view passName) const {
        if (!IsValid()) return false;
        return graph.DeclareBuffer(
            passName,
            m_PoolBuffer.AcquireLease(),
            RHI::RHIAccess::ShaderResourceRead,
            RenderGraph::Access::Read,
            true,
            m_Desc.DebugName);
    }

    bool FixedSlotPagePool::DeclareWrite(RenderGraph& graph, std::string_view passName) const {
        if (!IsValid()) return false;
        return graph.DeclareBuffer(
            passName,
            m_PoolBuffer.AcquireLease(),
            RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopyDest,
            RenderGraph::Access::Write,
            false,
            m_Desc.DebugName);
    }

    FixedSlotPagePoolStats FixedSlotPagePool::GetStats() const {
        FixedSlotPagePoolStats stats{};
        stats.CapacityBytes = static_cast<uint64_t>(m_TotalSlotCount) * static_cast<uint64_t>(m_SlotSizeBytes);
        stats.UsedBytes = static_cast<uint64_t>(m_AllocatedSlotCount) * static_cast<uint64_t>(m_SlotSizeBytes);
        stats.FreeBytes = static_cast<uint64_t>(m_FreeSlots.size()) * static_cast<uint64_t>(m_SlotSizeBytes);
        stats.RetiredPendingBytes = static_cast<uint64_t>(m_RetiredSlots.size()) * static_cast<uint64_t>(m_SlotSizeBytes);
        stats.ExternalFragmentationBytes = 0ull;
        stats.TotalSlotCount = m_TotalSlotCount;
        stats.AllocatedSlotCount = m_AllocatedSlotCount;
        stats.PinnedSlotCount = m_PinnedSlotCount;
        stats.FreeSlotCount = static_cast<uint32_t>(m_FreeSlots.size());
        stats.RetiredPendingSlotCount = static_cast<uint32_t>(m_RetiredSlots.size());
        stats.TotalAllocations = m_TotalAllocations;
        stats.TotalFrees = m_TotalFrees;
        stats.TotalReclaims = m_TotalReclaims;
        stats.PoolGeneration = m_PoolGeneration;
        stats.DeviceEpoch = m_DeviceEpoch;
        stats.DeviceResetCount = m_DeviceResetCount;
        return stats;
    }

} // namespace Kite

