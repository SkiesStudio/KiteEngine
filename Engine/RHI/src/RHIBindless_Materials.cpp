#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Log.hpp>

#include <algorithm>
#include <cstring>

namespace Kite::RHI {

    BindlessResourceHandle RHIBindlessRegistry::RegisterMaterialRecord(const GPUBindlessMaterialRecord& record) {
        return RegisterMaterialRecord(record, GPUMaterialReliefRecord{});
    }

    BindlessResourceHandle RHIBindlessRegistry::RegisterMaterialRecord(const GPUBindlessMaterialRecord& record,
                                                                         const GPUMaterialReliefRecord& reliefRecord) {
        if (!IsInitialized()) return {};
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();
        if (m_MaterialFreeList.empty()) {
            ++m_Diagnostics.CapacityExhaustions;
            return { 0u, 1u, BindlessResourceDomain::MaterialRecord };
        }
        const uint32_t idx = m_MaterialFreeList.back();
        m_MaterialFreeList.pop_back();
        MaterialSlot& slot = m_MaterialSlots[idx];
        slot.Record = record;
        slot.Record.TextureIndices1AndMeta.w = slot.Generation;
        slot.ReliefRecord = reliefRecord;
        slot.Occupied = true;
        slot.PendingRetire = false;
        ++m_Diagnostics.ActiveMaterials;
        m_MaterialHeapDirty = true;
        return { idx, slot.Generation, BindlessResourceDomain::MaterialRecord };
    }

    bool RHIBindlessRegistry::UpdateMaterialRecord(BindlessResourceHandle handle, const GPUBindlessMaterialRecord& record) {
        return UpdateMaterialRecord(handle, record, GPUMaterialReliefRecord{});
    }

    bool RHIBindlessRegistry::UpdateMaterialRecord(BindlessResourceHandle handle,
                                                   const GPUBindlessMaterialRecord& record,
                                                   const GPUMaterialReliefRecord& reliefRecord) {
        if (!IsInitialized() || handle.Domain != BindlessResourceDomain::MaterialRecord ||
            handle.Index >= m_MaterialSlots.size()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        MaterialSlot& slot = m_MaterialSlots[handle.Index];
        if (!slot.Occupied || slot.PendingRetire || slot.Generation != handle.Generation) {
            ++m_Diagnostics.StaleHandleLookups;
            return false;
        }
        slot.Record = record;
        slot.Record.TextureIndices1AndMeta.w = slot.Generation;
        slot.ReliefRecord = reliefRecord;
        m_MaterialHeapDirty = true;
        return true;
    }

    uint32_t RHIBindlessRegistry::ResolveMaterialIndex(BindlessResourceHandle handle) {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_Initialized || handle.Domain != BindlessResourceDomain::MaterialRecord || handle.Generation == 0u) {
            ++m_Diagnostics.MissingHandleLookups;
            return 0u;
        }
        if (handle.Index >= m_MaterialSlots.size() || !m_MaterialSlots[handle.Index].Occupied ||
            m_MaterialSlots[handle.Index].PendingRetire || m_MaterialSlots[handle.Index].Generation != handle.Generation) {
            ++m_Diagnostics.StaleHandleLookups;
            return 0u;
        }
        return handle.Index;
    }

    bool RHIBindlessRegistry::UnregisterMaterialRecord(BindlessResourceHandle handle, RHICompletionToken inFlightToken) {
        if (!IsInitialized() || handle.Domain != BindlessResourceDomain::MaterialRecord ||
            handle.Index < 1u || handle.Index >= m_MaterialSlots.size()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        MaterialSlot& slot = m_MaterialSlots[handle.Index];
        if (!slot.Occupied || slot.Generation != handle.Generation || slot.PendingRetire) {
            ++m_Diagnostics.StaleHandleLookups;
            KITE_CORE_WARN("RHIBindlessRegistry: stale UnregisterMaterialRecord index={0} gen={1}", handle.Index, handle.Generation);
            return false;
        }
        if (!inFlightToken || RHIDevice::Get().IsCompleted(inFlightToken)) {
            slot.Record = {};
            slot.ReliefRecord = {};
            slot.Occupied = false;
            ++slot.Generation;
            if (m_Diagnostics.ActiveMaterials > 1u) --m_Diagnostics.ActiveMaterials;
            m_MaterialFreeList.push_back(handle.Index);
            m_MaterialHeapDirty = true;
            ++m_Diagnostics.ReclaimedRetirements;
            return true;
        }
        slot.PendingRetire = true;
        m_PendingRetirements.push_back({ BindlessResourceDomain::MaterialRecord, handle.Index, inFlightToken, {} });
        return true;
    }

    BindlessResourceHandle RHIBindlessRegistry::AllocateMaterialGraphParamBlock(const void* data, uint32_t byteSize) {
        if (!IsInitialized() || byteSize == 0u || (!data && byteSize > 0u)) {
            return {};
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();
        const uint32_t alignedSize = std::max(16u, (byteSize + 15u) & ~15u);

        for (auto& range : m_ParamBlockRanges) {
            if (!range.Occupied && !range.PendingRetire && range.Size >= alignedSize) {
                range.Occupied = true;
                ++range.Generation;
                if (range.Generation == 0u) range.Generation = 1u;
                std::fill(m_ParamHeapShadow.begin() + range.Offset,
                          m_ParamHeapShadow.begin() + range.Offset + range.Size,
                          0u);
                std::memcpy(m_ParamHeapShadow.data() + range.Offset, data, byteSize);
                m_ParamHeapDirty = true;
                ++m_Diagnostics.ActiveParamBlocks;
                return { range.Offset, range.Generation, BindlessResourceDomain::MaterialGraphParamBlock };
            }
        }

        if (alignedSize > m_ParamHeapShadow.size() ||
            m_ParamHeapCursor > static_cast<uint32_t>(m_ParamHeapShadow.size()) - alignedSize) {
            ++m_Diagnostics.CapacityExhaustions;
            return {};
        }

        const uint32_t offset = m_ParamHeapCursor;
        m_ParamHeapCursor += alignedSize;
        std::memcpy(m_ParamHeapShadow.data() + offset, data, byteSize);
        const size_t rangeIdx = m_ParamBlockRanges.size();
        m_ParamBlockRanges.push_back({ offset, alignedSize, 1u, true, false });
        m_ParamBlockByOffset[offset] = rangeIdx;
        m_ParamHeapDirty = true;
        ++m_Diagnostics.ActiveParamBlocks;
        return { offset, 1u, BindlessResourceDomain::MaterialGraphParamBlock };
    }

    bool RHIBindlessRegistry::UpdateMaterialGraphParamBlock(BindlessResourceHandle handle, const void* data, uint32_t byteSize) {
        if (!IsInitialized() || handle.Domain != BindlessResourceDomain::MaterialGraphParamBlock ||
            !data || byteSize == 0u) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto it = m_ParamBlockByOffset.find(handle.Index);
        if (it == m_ParamBlockByOffset.end()) {
            ++m_Diagnostics.MissingHandleLookups;
            return false;
        }
        ParamBlockRange& range = m_ParamBlockRanges[it->second];
        if (!range.Occupied || range.PendingRetire || range.Generation != handle.Generation || byteSize > range.Size) {
            ++m_Diagnostics.StaleHandleLookups;
            return false;
        }
        std::fill(m_ParamHeapShadow.begin() + range.Offset,
                  m_ParamHeapShadow.begin() + range.Offset + range.Size,
                  0u);
        std::memcpy(m_ParamHeapShadow.data() + range.Offset, data, byteSize);
        m_ParamHeapDirty = true;
        return true;
    }

    bool RHIBindlessRegistry::FreeMaterialGraphParamBlock(BindlessResourceHandle handle, RHICompletionToken inFlightToken) {
        if (!IsInitialized() || handle.Domain != BindlessResourceDomain::MaterialGraphParamBlock) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto it = m_ParamBlockByOffset.find(handle.Index);
        if (it == m_ParamBlockByOffset.end()) {
            ++m_Diagnostics.MissingHandleLookups;
            return false;
        }
        const size_t rangeIdx = it->second;
        ParamBlockRange& range = m_ParamBlockRanges[rangeIdx];
        if (!range.Occupied || range.Generation != handle.Generation || range.PendingRetire) {
            ++m_Diagnostics.StaleHandleLookups;
            KITE_CORE_WARN("RHIBindlessRegistry: stale FreeMaterialGraphParamBlock offset={0} gen={1}", handle.Index, handle.Generation);
            return false;
        }
        if (!inFlightToken || RHIDevice::Get().IsCompleted(inFlightToken)) {
            std::fill(m_ParamHeapShadow.begin() + range.Offset,
                      m_ParamHeapShadow.begin() + range.Offset + range.Size,
                      0u);
            range.Occupied = false;
            ++range.Generation;
            if (range.Generation == 0u) range.Generation = 1u;
            if (m_Diagnostics.ActiveParamBlocks > 0u) --m_Diagnostics.ActiveParamBlocks;
            m_ParamHeapDirty = true;
            ++m_Diagnostics.ReclaimedRetirements;
            return true;
        }
        range.PendingRetire = true;
        m_PendingRetirements.push_back({ BindlessResourceDomain::MaterialGraphParamBlock, static_cast<uint32_t>(rangeIdx), inFlightToken, {} });
        return true;
    }

    bool RHIBindlessRegistry::UpdateMaterialCollectionHeader(const void* data, uint32_t byteSize) {
        if (!IsInitialized() || !data || byteSize == 0u ||
            byteSize > kMaterialCollectionHeaderBytes || byteSize > m_ParamHeapShadow.size()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (std::memcmp(m_ParamHeapShadow.data(), data, byteSize) != 0) {
            std::memcpy(m_ParamHeapShadow.data(), data, byteSize);
            m_ParamHeapDirty = true;
        }
        return true;
    }

    bool RHIBindlessRegistry::FlushMaterialHeapLocked() {
        bool ok = true;
        if (m_MaterialHeapDirty) {
            std::vector<GPUBindlessMaterialRecord> packed(m_MaterialSlots.size());
            std::vector<GPUMaterialReliefRecord> packedRelief(m_MaterialSlots.size());
            for (size_t i = 0u; i < m_MaterialSlots.size(); ++i) {
                packed[i] = m_MaterialSlots[i].Record;
                packedRelief[i] = m_MaterialSlots[i].ReliefRecord;
            }
            if (!m_MaterialHeapBuffer.UpdateData(packed.data(), packed.size() * sizeof(GPUBindlessMaterialRecord)) ||
                !m_MaterialReliefHeapBuffer.UpdateData(packedRelief.data(), packedRelief.size() * sizeof(GPUMaterialReliefRecord))) {
                ok = false;
            } else {
                m_MaterialHeapDirty = false;
                ++m_Diagnostics.MaterialHeapUploads;
            }
        }
        if (ok && m_ParamHeapDirty && m_ParamHeapCursor > 0u) {
            const uint32_t uploadBytes = std::min<uint32_t>(
                static_cast<uint32_t>(m_ParamHeapShadow.size()),
                std::max(256u, (m_ParamHeapCursor + 255u) & ~255u));
            // Partial HostUpload updates fail when a prior command list still holds m_Lease;
            // publishing the full shadow buffer creates an immutable next generation cleanly.
            if (!m_MaterialGraphParamHeapBuffer.UpdateData(m_ParamHeapShadow.data(), uploadBytes) &&
                !m_MaterialGraphParamHeapBuffer.UpdateData(m_ParamHeapShadow.data(),
                                                           static_cast<uint64_t>(m_ParamHeapShadow.size()))) {
                ok = false;
            } else {
                m_ParamHeapDirty = false;
                ++m_Diagnostics.ParamHeapUploads;
            }
        }
        return ok;
    }

    bool RHIBindlessRegistry::FlushMaterialHeap() {
        if (!IsInitialized()) return false;
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();
        return FlushMaterialHeapLocked();
    }

} // namespace Kite::RHI
