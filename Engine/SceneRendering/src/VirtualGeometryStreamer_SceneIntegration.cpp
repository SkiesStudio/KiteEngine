#include <Kite/VirtualGeometryStreamer.hpp>
#include "VirtualGeometryStreamerInternal.hpp"

#include <algorithm>
#include <cstring>

namespace Kite {

    bool VirtualGeometryStreamer::InitSceneMapBuffers() {
        const uint32_t initialClusterCap = std::max(65536u, m_ClusterPageMapCapacity);
        const uint32_t initialGroupCap = std::max(32768u, m_GroupPageMapCapacity);
        const uint32_t initialInstCap = std::max(256u, m_InstanceStreamingCapacity);

        if (!m_ClusterPageMapBuf.Init(RHI::RHIBufferDesc::Structured(
                initialClusterCap, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_ClusterPageMap"))) {
            m_Diagnostic = "VG_STREAMER_INIT: failed allocating ClusterPageMap buffer.";
            return false;
        }
        if (!m_GroupPageMapBuf.Init(RHI::RHIBufferDesc::Structured(
                initialGroupCap, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_GroupPageMap"))) {
            m_Diagnostic = "VG_STREAMER_INIT: failed allocating GroupPageMap buffer.";
            return false;
        }

        m_ClusterPageMapCapacity = initialClusterCap;
        m_GroupPageMapCapacity = initialGroupCap;
        if (m_ClusterPageMapCPU.size() < initialClusterCap) {
            m_ClusterPageMapCPU.resize(initialClusterCap, 0xFFFFFFFFu);
        }
        if (m_GroupPageMapCPU.size() < initialGroupCap) {
            m_GroupPageMapCPU.resize(initialGroupCap, 0xFFFFFFFFu);
        }
        if (m_ClusterMapFreeRanges.empty() && m_Assets.empty()) {
            m_ClusterMapFreeRanges = { FreeRangeBlock{ 0u, initialClusterCap } };
        }
        if (m_GroupMapFreeRanges.empty() && m_Assets.empty()) {
            m_GroupMapFreeRanges = { FreeRangeBlock{ 0u, initialGroupCap } };
        }

        m_InstanceStreamingCapacity = initialInstCap;
        const uint32_t ringSlots = std::clamp<uint32_t>(m_Desc.ReadbackRingSlots, 2u, 4u);
        for (uint32_t i = 0u; i < ringSlots; ++i) {
            if (!m_InstanceStreamingBufs[i].Init(RHI::RHIBufferDesc::Structured(
                    initialInstCap, sizeof(GPUInstanceStreamingDesc), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_InstStream_" + std::to_string(i)))) {
                m_Diagnostic = "VG_STREAMER_INIT: failed allocating InstanceStreaming ring buffer.";
                return false;
            }
        }
        m_ActiveInstanceStreamingSlot = 0u;
        return SyncSceneMapBuffersAfterReset();
    }

    void VirtualGeometryStreamer::ReleaseSceneMapBuffers() {
        m_ClusterPageMapBuf.Shutdown();
        m_GroupPageMapBuf.Shutdown();
        for (auto& b : m_InstanceStreamingBufs) {
            b.Shutdown();
        }
        m_ActiveInstanceStreamingSlot = 0u;
    }

    bool VirtualGeometryStreamer::SyncSceneMapBuffersAfterReset() {
        if (!m_ClusterPageMapBuf.IsValid() || !m_GroupPageMapBuf.IsValid()) {
            return false;
        }
        if (!m_ClusterPageMapCPU.empty()) {
            if (!m_ClusterPageMapBuf.UpdateData(
                    m_ClusterPageMapCPU.data(),
                    static_cast<uint64_t>(m_ClusterPageMapCapacity) * sizeof(uint32_t))) {
                return false;
            }
        }
        if (!m_GroupPageMapCPU.empty()) {
            if (!m_GroupPageMapBuf.UpdateData(
                    m_GroupPageMapCPU.data(),
                    static_cast<uint64_t>(m_GroupPageMapCapacity) * sizeof(uint32_t))) {
                return false;
            }
        }
        return true;
    }

    bool VirtualGeometryStreamer::RegisterAssetSceneMaps(StreamingAssetEntry& entry) {
        if (!entry.Stream) {
            return false;
        }
        const auto& dir = entry.Stream->Directory;
        const uint32_t clusterCount = static_cast<uint32_t>(dir.ClusterPageMap.size());
        const uint32_t groupCount = static_cast<uint32_t>(dir.GroupPageMap.size());

        uint32_t clusterBase = 0u;
        if (!AllocateFreeRange(m_ClusterMapFreeRanges, clusterCount, clusterBase)) {
            const uint32_t oldCap = m_ClusterPageMapCapacity;
            uint32_t newCap = std::max(65536u, oldCap * 2u);
            while (newCap < oldCap + clusterCount) {
                newCap *= 2u;
            }
            RHI::RHIBuffer grown;
            if (!grown.Init(RHI::RHIBufferDesc::Structured(
                    newCap, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_ClusterPageMap"))) {
                return false;
            }
            m_ClusterPageMapCPU.resize(newCap, 0xFFFFFFFFu);
            if (!grown.UpdateData(m_ClusterPageMapCPU.data(), static_cast<uint64_t>(newCap) * sizeof(uint32_t))) {
                return false;
            }
            RHI::RHIDevice::Get().WaitIdle();
            m_ClusterPageMapBuf = std::move(grown);
            ReleaseFreeRange(m_ClusterMapFreeRanges, oldCap, newCap - oldCap);
            m_ClusterPageMapCapacity = newCap;
            if (!AllocateFreeRange(m_ClusterMapFreeRanges, clusterCount, clusterBase)) {
                return false;
            }
        }

        uint32_t groupBase = 0u;
        if (!AllocateFreeRange(m_GroupMapFreeRanges, groupCount, groupBase)) {
            const uint32_t oldCap = m_GroupPageMapCapacity;
            uint32_t newCap = std::max(32768u, oldCap * 2u);
            while (newCap < oldCap + groupCount) {
                newCap *= 2u;
            }
            RHI::RHIBuffer grown;
            if (!grown.Init(RHI::RHIBufferDesc::Structured(
                    newCap, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_GroupPageMap"))) {
                ReleaseFreeRange(m_ClusterMapFreeRanges, clusterBase, clusterCount);
                return false;
            }
            m_GroupPageMapCPU.resize(newCap, 0xFFFFFFFFu);
            if (!grown.UpdateData(m_GroupPageMapCPU.data(), static_cast<uint64_t>(newCap) * sizeof(uint32_t))) {
                ReleaseFreeRange(m_ClusterMapFreeRanges, clusterBase, clusterCount);
                return false;
            }
            RHI::RHIDevice::Get().WaitIdle();
            m_GroupPageMapBuf = std::move(grown);
            ReleaseFreeRange(m_GroupMapFreeRanges, oldCap, newCap - oldCap);
            m_GroupPageMapCapacity = newCap;
            if (!AllocateFreeRange(m_GroupMapFreeRanges, groupCount, groupBase)) {
                ReleaseFreeRange(m_ClusterMapFreeRanges, clusterBase, clusterCount);
                return false;
            }
        }

        entry.ClusterMapBase = clusterBase;
        entry.ClusterMapCount = clusterCount;
        entry.GroupMapBase = groupBase;
        entry.GroupMapCount = groupCount;

        for (uint32_t i = 0u; i < clusterCount; ++i) {
            const auto& ref = dir.ClusterPageMap[i];
            m_ClusterPageMapCPU[clusterBase + i] =
                (static_cast<uint32_t>(ref.PageIndex) & 0xFFFFu) |
                ((static_cast<uint32_t>(ref.LocalClusterIndex) & 0xFFFFu) << 16u);
        }
        for (uint32_t i = 0u; i < groupCount; ++i) {
            const auto& ref = dir.GroupPageMap[i];
            m_GroupPageMapCPU[groupBase + i] =
                (static_cast<uint32_t>(ref.ChildPageIndex) & 0xFFFFu) |
                ((static_cast<uint32_t>(ref.ChildClusterCount) & 0xFFFFu) << 16u);
        }

        if (clusterCount > 0u) {
            if (!m_ClusterPageMapBuf.UpdateData(
                    m_ClusterPageMapCPU.data() + clusterBase,
                    static_cast<uint64_t>(clusterCount) * sizeof(uint32_t),
                    static_cast<uint64_t>(clusterBase) * sizeof(uint32_t))) {
                return false;
            }
        }
        if (groupCount > 0u) {
            if (!m_GroupPageMapBuf.UpdateData(
                    m_GroupPageMapCPU.data() + groupBase,
                    static_cast<uint64_t>(groupCount) * sizeof(uint32_t),
                    static_cast<uint64_t>(groupBase) * sizeof(uint32_t))) {
                return false;
            }
        }
        return true;
    }

    void VirtualGeometryStreamer::UnregisterAssetSceneMaps(const StreamingAssetEntry& entry) {
        ReleaseFreeRange(m_ClusterMapFreeRanges, entry.ClusterMapBase, entry.ClusterMapCount);
        ReleaseFreeRange(m_GroupMapFreeRanges, entry.GroupMapBase, entry.GroupMapCount);
    }

    const RHI::RHIBuffer* VirtualGeometryStreamer::GetPagePoolBuffer() const {
        return IsValid() ? m_PagePool.GetBuffer() : nullptr;
    }

    const RHI::RHIBuffer* VirtualGeometryStreamer::GetActiveInstanceStreamingBuffer() const {
        if (!IsValid() || m_ActiveInstanceStreamingSlot >= m_InstanceStreamingBufs.size()) {
            return nullptr;
        }
        const auto& buf = m_InstanceStreamingBufs[m_ActiveInstanceStreamingSlot];
        return buf.IsValid() ? &buf : nullptr;
    }

    bool VirtualGeometryStreamer::GetAssetStreamingDesc(uint32_t assetID, GPUInstanceStreamingDesc& outDesc) const {
        auto it = m_Assets.find(assetID);
        if (it == m_Assets.end() || !it->second.Stream) {
            return false;
        }
        const auto& e = it->second;
        outDesc.AssetRuntimeID = e.AssetID;
        outDesc.PageTableOffset = e.PageTableBase;
        outDesc.GroupBitOffset = e.GroupBitBase;
        outDesc.ClusterPageMapOffset = e.ClusterMapBase;
        outDesc.GroupPageMapOffset = e.GroupMapBase;
        outDesc.ClusterCount = e.ClusterMapCount;
        outDesc.GroupCount = e.GroupMapCount;
        bool rootResident = (e.Stream->Directory.RootPageCount > 0u) &&
                            (!e.PageStates.empty()) &&
                            (e.PageStates[0] == PageResidencyState::Resident);
        outDesc.Flags = rootResident ? kVGInstanceStreamingFlagResidentRoot : 0u;
        return true;
    }

    bool VirtualGeometryStreamer::UploadInstanceStreamingTable(std::span<const GPUInstanceStreamingDesc> descs) {
        if (!IsValid()) {
            return false;
        }
        const uint32_t ringSlots = std::clamp<uint32_t>(m_Desc.ReadbackRingSlots, 2u, 4u);
        m_ActiveInstanceStreamingSlot = (m_ActiveInstanceStreamingSlot + 1u) % ringSlots;
        auto& buf = m_InstanceStreamingBufs[m_ActiveInstanceStreamingSlot];
        const uint32_t needCap = std::max<uint32_t>(1u, static_cast<uint32_t>(descs.size()));
        const uint64_t requiredBytes = static_cast<uint64_t>(needCap) * sizeof(GPUInstanceStreamingDesc);
        if (!buf.IsValid() || buf.GetSize() < requiredBytes) {
            if (buf.IsValid()) {
                RHI::RHIDevice::Get().WaitIdle();
            }
            uint32_t nextCap = std::max(256u, m_InstanceStreamingCapacity);
            while (nextCap < needCap) {
                nextCap *= 2u;
            }
            if (!buf.Init(RHI::RHIBufferDesc::Structured(
                    nextCap, sizeof(GPUInstanceStreamingDesc), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_InstStream_" + std::to_string(m_ActiveInstanceStreamingSlot)))) {
                return false;
            }
            m_InstanceStreamingCapacity = nextCap;
        }
        if (descs.empty()) {
            const GPUInstanceStreamingDesc zeroDesc{};
            return buf.UpdateData(&zeroDesc, sizeof(zeroDesc));
        }
        return buf.UpdateData(descs.data(), static_cast<uint64_t>(descs.size()) * sizeof(GPUInstanceStreamingDesc));
    }

    VirtualGeometrySceneBindings VirtualGeometryStreamer::GetSceneBindings() const {
        VirtualGeometrySceneBindings b{};
        if (!IsValid() || m_Assets.empty()) {
            return b;
        }
        const auto* poolBuf = GetPagePoolBuffer();
        const auto* instBuf = GetActiveInstanceStreamingBuffer();
        if (!poolBuf || !instBuf ||
            !m_PageTableBuf.IsValid() ||
            !m_GroupResidencyMaskBuf.IsValid() ||
            !m_ClusterPageMapBuf.IsValid() ||
            !m_GroupPageMapBuf.IsValid() ||
            !m_PageReqHashKeysBuf.IsValid() ||
            !m_PageReqHashPrioritiesBuf.IsValid()) {
            return b;
        }
        b.PagePool = poolBuf;
        b.PageTable = &m_PageTableBuf;
        b.GroupResidencyMask = &m_GroupResidencyMaskBuf;
        b.ClusterPageMap = &m_ClusterPageMapBuf;
        b.GroupPageMap = &m_GroupPageMapBuf;
        b.InstanceStreaming = instBuf;
        b.PageReqHashKeys = &m_PageReqHashKeysBuf;
        b.PageReqHashPriorities = &m_PageReqHashPrioritiesBuf;
        b.HashMask = m_Desc.HashCapacity - 1u;
        b.Active = true;
        return b;
    }

} // namespace Kite
