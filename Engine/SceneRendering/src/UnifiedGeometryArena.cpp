#include "UnifiedGeometryArenaInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;


    const char* GeometryAdmissionStatusName(GeometryAdmissionStatus status) {
        switch (status) {
        case GeometryAdmissionStatus::AdmittedFallbackAndMeshlets: return "AdmittedFallbackAndMeshlets";
        case GeometryAdmissionStatus::FallbackOnlyNoMeshletsProvided: return "FallbackOnlyNoMeshletsProvided";
        case GeometryAdmissionStatus::FallbackOnlyMeshletInvalid: return "FallbackOnlyMeshletInvalid";
        case GeometryAdmissionStatus::FallbackOnlyMeshletBudgetExceeded: return "FallbackOnlyMeshletBudgetExceeded";
        case GeometryAdmissionStatus::FallbackOnlyOptionalBudgetExceeded: return "FallbackOnlyOptionalBudgetExceeded";
        case GeometryAdmissionStatus::FallbackOnlyStagingBudgetExceeded: return "FallbackOnlyStagingBudgetExceeded";
        case GeometryAdmissionStatus::FallbackOnlyUploadFailed: return "FallbackOnlyUploadFailed";
        case GeometryAdmissionStatus::RejectedInvalidFallback: return "RejectedInvalidFallback";
        case GeometryAdmissionStatus::RejectedDeviceBudgetExceeded: return "RejectedDeviceBudgetExceeded";
        case GeometryAdmissionStatus::RejectedStagingBudgetExceeded: return "RejectedStagingBudgetExceeded";
        case GeometryAdmissionStatus::RejectedUploadFailed: return "RejectedUploadFailed";
        }
        return "Unknown";
    }

    uint64_t UnifiedGeometryArena::AlignUp64(uint64_t value) {
        return (value + (kArenaAlignmentBytes - 1ull)) & ~(kArenaAlignmentBytes - 1ull);
    }

    UnifiedGeometryArena::MeshCacheKey UnifiedGeometryArena::MakeCacheKey(const RHI::RHIMeshView& view) {
        return {
            view.GetGeometryGeneration(),
            view.GetVertexHandle().Slot,
            view.GetIndexHandle().Slot
        };
    }

    UnifiedGeometryArena::~UnifiedGeometryArena() {
        Shutdown();
    }

    bool UnifiedGeometryArena::CreateArenaBuffer(uint64_t capacityBytes, RHI::RHIBuffer& outBuffer) const {
        RHI::RHIBufferDesc bufDesc{};
        bufDesc.Size = AlignUp64(std::max(capacityBytes, kArenaAlignmentBytes));
        bufDesc.StructureStride = 0u;
        bufDesc.Usage = RHI::RHIBufferUsage::Vertex | RHI::RHIBufferUsage::Index | RHI::RHIBufferUsage::ShaderResource;
        bufDesc.MemoryLocation = RHI::RHIMemoryLocation::Device;
        bufDesc.ByteAddress = true;
        bufDesc.DebugName = m_Desc.DebugName.empty() ? "UnifiedGeometryArena" : m_Desc.DebugName;
        return outBuffer.Init(bufDesc);
    }

    uint64_t UnifiedGeometryArena::GetEffectiveDeviceBudgetBytes() const {
        if (m_Desc.DeviceMemoryBudgetBytes > 0ull) {
            return std::min(m_Desc.MaxCapacityBytes, m_Desc.DeviceMemoryBudgetBytes);
        }
        return m_Desc.MaxCapacityBytes;
    }

    void UnifiedGeometryArena::SetMemoryBudgets(uint64_t deviceBudgetBytes,
                                                uint64_t stagingBudgetBytes,
                                                uint64_t optionalProductBudgetBytes) {
        m_Desc.DeviceMemoryBudgetBytes = deviceBudgetBytes;
        m_Desc.StagingBudgetBytes = stagingBudgetBytes;
        m_Desc.OptionalProductBudgetBytes = optionalProductBudgetBytes;
    }

    bool UnifiedGeometryArena::Init(const UnifiedGeometryArenaDesc& desc) {
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_LastDiagnostic = "UNIFIED_ARENA_DEVICE_UNREADY: RHIDevice cannot create buffers.";
            return false;
        }

        m_Desc = desc;
        m_Desc.MaxCapacityBytes = AlignUp64(std::max<uint64_t>(desc.MaxCapacityBytes, 4096ull));
        const uint64_t effBudget = GetEffectiveDeviceBudgetBytes();
        uint64_t initCap = AlignUp64(std::max<uint64_t>(desc.InitialCapacityBytes, 4096ull));
        if (effBudget > 0ull) {
            initCap = std::min(initCap, AlignUp64(std::max<uint64_t>(effBudget, kArenaAlignmentBytes)));
        }
        m_Desc.InitialCapacityBytes = initCap;

        if (!CreateArenaBuffer(m_Desc.InitialCapacityBytes, m_Buffer)) {
            m_LastDiagnostic = "UNIFIED_ARENA_INIT_FAILED: failed to allocate initial ByteAddressBuffer arena.";
            return false;
        }

        m_DeviceEpoch = device.GetEpoch();
        m_CapacityBytes = m_Buffer.GetSize();
        m_HighWaterBytes = 0ull;
        m_UsedBytes = 0ull;
        m_FallbackUsedBytes = 0ull;
        m_MeshletUsedBytes = 0ull;
        m_HierarchyUsedBytes = 0ull;
        m_RawUsedBytes = 0ull;
        m_OverlappingRetiredBytes = 0ull;
        m_StagingPeakBytes = 0ull;
        m_BudgetRejectionCount = 0u;
        m_FailedUploadCount = 0u;
        m_MaxAdmittedBVHDepth = 0u;
        m_ArenaGeneration = 1ull;
        m_Initialized = true;
        m_LastDiagnostic.clear();
        return true;
    }

    void UnifiedGeometryArena::Shutdown() {
        m_ActiveAssets.clear();
        m_CachedMeshes.clear();
        m_FreeBlocks.clear();
        m_RetiredBlocks.clear();
        m_StagingAllocations.clear();
        m_UploadCommandPool.clear();
        m_RetiredArenaBuffers.clear();
        m_Buffer.Shutdown();
        m_CapacityBytes = 0ull;
        m_HighWaterBytes = 0ull;
        m_UsedBytes = 0ull;
        m_FallbackUsedBytes = 0ull;
        m_MeshletUsedBytes = 0ull;
        m_HierarchyUsedBytes = 0ull;
        m_RawUsedBytes = 0ull;
        m_OverlappingRetiredBytes = 0ull;
        m_StagingPeakBytes = 0ull;
        m_DeviceEpoch = 0ull;
        m_MaxAdmittedBVHDepth = 0u;
        m_Initialized = false;
    }

    bool UnifiedGeometryArena::EnsureDeviceEpoch() {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }
        const uint64_t currentEpoch = device.GetEpoch();
        if (m_Initialized && currentEpoch == m_DeviceEpoch) {
            return true;
        }

        if (m_DeviceEpoch != 0ull && m_DeviceEpoch != currentEpoch) {
            ++m_DeviceResetCount;
            m_LastDiagnostic = "UNIFIED_ARENA_DEVICE_RESET: rebuilt geometry arena after device epoch change.";
        }
        const uint32_t savedGrowthCount = m_GrowthCount;
        const uint32_t savedResetCount = m_DeviceResetCount;
        const std::string savedDiag = m_LastDiagnostic;

        const bool ok = Init(m_Desc);
        m_GrowthCount = savedGrowthCount;
        m_DeviceResetCount = savedResetCount;
        if (ok && !savedDiag.empty()) {
            m_LastDiagnostic = savedDiag;
        }
        return ok;
    }

    uint64_t UnifiedGeometryArena::ComputeStagingUsedBytes() const {
        uint64_t sum = 0ull;
        for (const auto& st : m_StagingAllocations) {
            sum += st.Buffer.GetSize();
        }
        return sum;
    }

    bool UnifiedGeometryArena::CheckDeviceBudget(uint64_t additionalBytes) const {
        const uint64_t effBudget = GetEffectiveDeviceBudgetBytes();
        return (additionalBytes <= effBudget) && (m_UsedBytes + additionalBytes <= effBudget);
    }

    bool UnifiedGeometryArena::CheckStagingBudget(uint64_t additionalStagingBytes) const {
        if (m_Desc.StagingBudgetBytes == 0ull) return additionalStagingBytes == 0ull;
        const uint64_t used = ComputeStagingUsedBytes();
        return (additionalStagingBytes <= m_Desc.StagingBudgetBytes) &&
               (used + additionalStagingBytes <= m_Desc.StagingBudgetBytes);
    }

    void UnifiedGeometryArena::InsertFreeBlock(uint64_t offset, uint64_t size) {
        if (size == 0ull) return;
        FreeBlock block{ offset, size };
        auto it = std::lower_bound(m_FreeBlocks.begin(), m_FreeBlocks.end(), block.Offset,
                                   [](const FreeBlock& a, uint64_t off) { return a.Offset < off; });
        it = m_FreeBlocks.insert(it, block);

        if (it != m_FreeBlocks.begin()) {
            auto prev = std::prev(it);
            if (prev->Offset + prev->Size == it->Offset) {
                prev->Size += it->Size;
                it = m_FreeBlocks.erase(it);
                --it;
            }
        }
        if (it != m_FreeBlocks.end()) {
            auto next = std::next(it);
            if (next != m_FreeBlocks.end() && it->Offset + it->Size == next->Offset) {
                it->Size += next->Size;
                m_FreeBlocks.erase(next);
            }
        }
        if (!m_FreeBlocks.empty() && m_FreeBlocks.back().Offset + m_FreeBlocks.back().Size == m_HighWaterBytes) {
            m_HighWaterBytes = m_FreeBlocks.back().Offset;
            m_FreeBlocks.pop_back();
        }
    }

    void UnifiedGeometryArena::StampPendingStaging(RHI::RHICompletionToken token) {
        for (auto& st : m_StagingAllocations) {
            if (st.PendingStamp) {
                st.PendingStamp = false;
                st.Token = token;
            }
        }
    }

    void UnifiedGeometryArena::ReclaimCompletedAllocations() {
        auto& device = RHI::RHIDevice::Get();
        if (!device.IsNativeReady()) return;
        device.PollCompletedSubmissions();

        for (size_t i = 0; i < m_RetiredBlocks.size();) {
            const auto& r = m_RetiredBlocks[i];
            const bool done = !r.Token || device.IsCompleted(r.Token);
            if (done) {
                m_UsedBytes = (m_UsedBytes >= r.Size) ? (m_UsedBytes - r.Size) : 0ull;
                m_OverlappingRetiredBytes = (m_OverlappingRetiredBytes >= r.Size)
                    ? (m_OverlappingRetiredBytes - r.Size)
                    : 0ull;
                InsertFreeBlock(r.Offset, r.Size);
                m_RetiredBlocks.erase(m_RetiredBlocks.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }

        for (size_t i = 0; i < m_StagingAllocations.size();) {
            const auto& st = m_StagingAllocations[i];
            if (!st.PendingStamp && (!st.Token || device.IsCompleted(st.Token)) &&
                !device.GetResources().IsInUse(st.Buffer.AcquireLease())) {
                m_StagingAllocations.erase(m_StagingAllocations.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }

        for (size_t i = 0; i < m_RetiredArenaBuffers.size();) {
            if (!device.GetResources().IsInUse(m_RetiredArenaBuffers[i].AcquireLease())) {
                m_RetiredArenaBuffers.erase(m_RetiredArenaBuffers.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }

    void UnifiedGeometryArena::RetireAllocation(uint64_t offset, uint64_t sizeBytes, RHI::RHICompletionToken token) {
        const uint64_t alignedSize = AlignUp64(sizeBytes);
        if (alignedSize == 0ull) return;
        MoveActiveRangeToRetired(offset, alignedSize, MemoryDomain::Raw, token);
    }

    void UnifiedGeometryArena::MoveActiveRangeToRetired(uint64_t offset,
                                                        uint64_t alignedSize,
                                                        MemoryDomain domain,
                                                        RHI::RHICompletionToken token) {
        if (alignedSize == 0ull) return;
        auto decDomain = [&](uint64_t& counter) {
            counter = (counter >= alignedSize) ? (counter - alignedSize) : 0ull;
        };
        switch (domain) {
        case MemoryDomain::Fallback: decDomain(m_FallbackUsedBytes); break;
        case MemoryDomain::Meshlet:  decDomain(m_MeshletUsedBytes); break;
        case MemoryDomain::Hierarchy: decDomain(m_HierarchyUsedBytes); break;
        case MemoryDomain::Raw:      decDomain(m_RawUsedBytes); break;
        }

        auto& device = RHI::RHIDevice::Get();
        if (!token || (device.IsNativeReady() && device.IsCompleted(token))) {
            m_UsedBytes = (m_UsedBytes >= alignedSize) ? (m_UsedBytes - alignedSize) : 0ull;
            InsertFreeBlock(offset, alignedSize);
            return;
        }
        m_OverlappingRetiredBytes += alignedSize;
        m_RetiredBlocks.push_back({ offset, alignedSize, token });
    }

    void UnifiedGeometryArena::RetireHandleBlocks(const ArenaGeometryHandle& handle,
                                                  RHI::RHICompletionToken token,
                                                  bool retireFallback,
                                                  bool retireOptional) {
        if (!handle.Valid) return;
        if (retireFallback) {
            MoveActiveRangeToRetired(handle.VertexByteOffset, AlignUp64(handle.VertexByteSize), MemoryDomain::Fallback, token);
            MoveActiveRangeToRetired(handle.IndexByteOffset, AlignUp64(handle.IndexByteSize), MemoryDomain::Fallback, token);
            MoveActiveRangeToRetired(handle.LODRecordByteOffset, AlignUp64(handle.LODRecordByteSize), MemoryDomain::Fallback, token);
        }
        if (retireOptional) {
            if (handle.MeshletDescByteSize > 0ull) {
                MoveActiveRangeToRetired(handle.MeshletDescByteOffset, AlignUp64(handle.MeshletDescByteSize), MemoryDomain::Meshlet, token);
            }
            if (handle.MeshletIndexByteSize > 0ull) {
                MoveActiveRangeToRetired(handle.MeshletIndexByteOffset, AlignUp64(handle.MeshletIndexByteSize), MemoryDomain::Meshlet, token);
            }
            if (handle.HierarchyByteSize > 0ull) {
                MoveActiveRangeToRetired(handle.HierarchyByteOffset, AlignUp64(handle.HierarchyByteSize), MemoryDomain::Hierarchy, token);
            }
        }
    }

    RHI::RHICommandBuffer* UnifiedGeometryArena::BeginImmediateUpload(UploadCommandSlot*& outSlot) {
        outSlot = nullptr;
        auto& device = RHI::RHIDevice::Get();
        if (!device.IsNativeReady()) return nullptr;
        device.PollCompletedSubmissions();

        for (auto& slot : m_UploadCommandPool) {
            if ((!slot.Token || device.IsCompleted(slot.Token)) && slot.Commands.Reset()) {
                if (slot.Commands.Begin()) {
                    outSlot = &slot;
                    return &slot.Commands;
                }
            }
        }

        UploadCommandSlot newSlot;
        if (!newSlot.Commands.Init() || !newSlot.Commands.Begin()) {
            return nullptr;
        }
        m_UploadCommandPool.push_back(std::move(newSlot));
        outSlot = &m_UploadCommandPool.back();
        return &outSlot->Commands;
    }

    bool UnifiedGeometryArena::FinishImmediateUpload(UploadCommandSlot* slot) {
        if (!slot) return false;
        auto& device = RHI::RHIDevice::Get();
        if (m_Buffer.IsValid()) {
            slot->Commands.TransitionBuffer(
                m_Buffer.GetNative(),
                RHI::RHIAccess::None,
                RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer | RHI::RHIAccess::ShaderResourceRead,
                RHI::RHIPipelineStage::None,
                RHI::RHIPipelineStage::IndexInput | RHI::RHIPipelineStage::AllShaders);
        }
        if (!slot->Commands.End() || !slot->Commands.Submit()) {
            return false;
        }
        slot->Token = device.GetLastSubmittedToken();
        StampPendingStaging(slot->Token);
        return true;
    }

    RHI::RHIBuffer* UnifiedGeometryArena::AcquireStagingBuffer(uint64_t sizeBytes,
                                                               const void* data,
                                                               bool pendingExternalStamp,
                                                               RHI::RHICompletionToken immediateToken) {
        if (!data || sizeBytes == 0ull) return nullptr;
        const uint64_t alignedSize = AlignUp64(sizeBytes);
        if (!CheckStagingBudget(alignedSize)) {
            m_LastDiagnostic = "UNIFIED_ARENA_STAGING_BUDGET_EXCEEDED: HostUpload staging domain budget reached.";
            return nullptr;
        }
        StagingAllocation alloc{};
        RHI::RHIBufferDesc desc{};
        desc.Size = alignedSize;
        desc.Usage = RHI::RHIBufferUsage::ShaderResource;
        desc.MemoryLocation = RHI::RHIMemoryLocation::HostUpload;
        desc.DebugName = "UnifiedArenaStaging";
        if (!alloc.Buffer.Init(desc)) {
            return nullptr;
        }
        if (!alloc.Buffer.UpdateData(data, sizeBytes, 0ull)) {
            return nullptr;
        }
        alloc.PendingStamp = pendingExternalStamp;
        alloc.Token = immediateToken;
        m_StagingAllocations.push_back(std::move(alloc));
        m_StagingPeakBytes = std::max(m_StagingPeakBytes, ComputeStagingUsedBytes());
        return &m_StagingAllocations.back().Buffer;
    }

    bool UnifiedGeometryArena::EnsureCapacityFor(uint64_t requiredBytes, RHI::RHICommandBuffer* activeCmd) {
        const uint64_t alignedReq = AlignUp64(requiredBytes);
        const uint64_t effBudget = GetEffectiveDeviceBudgetBytes();
        if (m_UsedBytes + alignedReq > effBudget) {
            m_LastDiagnostic = "UNIFIED_ARENA_BUDGET_EXCEEDED: GPU device VRAM budget reached.";
            return false;
        }
        if (m_HighWaterBytes + alignedReq <= m_CapacityBytes) {
            return true;
        }

        uint64_t nextCap = m_CapacityBytes;
        while (nextCap < m_HighWaterBytes + alignedReq) {
            if (nextCap >= effBudget) {
                m_LastDiagnostic = "UNIFIED_ARENA_BUDGET_EXCEEDED: max GPU arena capacity reached.";
                return false;
            }
            nextCap = std::min(effBudget, std::max(nextCap * 2ull, m_HighWaterBytes + alignedReq));
        }

        RHI::RHIBuffer newBuffer;
        if (!CreateArenaBuffer(nextCap, newBuffer)) {
            m_LastDiagnostic = "UNIFIED_ARENA_GROW_FAILED: failed to allocate expanded GPU arena buffer.";
            return false;
        }

        if (m_HighWaterBytes > 0ull && m_Buffer.IsValid()) {
            UploadCommandSlot* slot = nullptr;
            RHI::RHICommandBuffer* cmd = activeCmd ? activeCmd : BeginImmediateUpload(slot);
            if (!cmd) {
                return false;
            }
            cmd->KeepAlive(m_Buffer.AcquireLease());
            cmd->KeepAlive(newBuffer.AcquireLease());
            cmd->CopyBuffer(*newBuffer.GetNative(), 0ull, *m_Buffer.GetNative(), 0ull, m_HighWaterBytes);
            if (!activeCmd) {
                auto& device = RHI::RHIDevice::Get();
                cmd->TransitionBuffer(
                    newBuffer.GetNative(),
                    RHI::RHIAccess::CopyDest,
                    RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer | RHI::RHIAccess::ShaderResourceRead,
                    RHI::RHIPipelineStage::Copy,
                    RHI::RHIPipelineStage::IndexInput | RHI::RHIPipelineStage::AllShaders);
                if (!cmd->End() || !cmd->Submit()) {
                    return false;
                }
                slot->Token = device.GetLastSubmittedToken();
            }
        }

        if (m_Buffer.IsValid()) {
            m_RetiredArenaBuffers.push_back(std::move(m_Buffer));
        }
        m_Buffer = std::move(newBuffer);
        m_CapacityBytes = m_Buffer.GetSize();
        ++m_ArenaGeneration;
        ++m_GrowthCount;
        return true;
    }

    bool UnifiedGeometryArena::AllocateRange(uint64_t alignedSize,
                                             MemoryDomain domain,
                                             uint64_t& outOffset,
                                             RHI::RHICommandBuffer* activeCmd) {
        if (alignedSize == 0ull) {
            outOffset = 0ull;
            return true;
        }
        if (!CheckDeviceBudget(alignedSize)) {
            m_LastDiagnostic = "UNIFIED_ARENA_BUDGET_EXCEEDED: GPU device VRAM budget reached.";
            return false;
        }

        auto creditDomain = [&]() {
            m_UsedBytes += alignedSize;
            switch (domain) {
            case MemoryDomain::Fallback:  m_FallbackUsedBytes += alignedSize; break;
            case MemoryDomain::Meshlet:   m_MeshletUsedBytes += alignedSize; break;
            case MemoryDomain::Hierarchy: m_HierarchyUsedBytes += alignedSize; break;
            case MemoryDomain::Raw:       m_RawUsedBytes += alignedSize; break;
            }
        };

        for (size_t i = 0; i < m_FreeBlocks.size(); ++i) {
            if (m_FreeBlocks[i].Size >= alignedSize) {
                outOffset = m_FreeBlocks[i].Offset;
                if (m_FreeBlocks[i].Size == alignedSize) {
                    m_FreeBlocks.erase(m_FreeBlocks.begin() + static_cast<ptrdiff_t>(i));
                } else {
                    m_FreeBlocks[i].Offset += alignedSize;
                    m_FreeBlocks[i].Size -= alignedSize;
                }
                creditDomain();
                return true;
            }
        }
        if (!EnsureCapacityFor(alignedSize, activeCmd)) {
            return false;
        }
        outOffset = m_HighWaterBytes;
        m_HighWaterBytes += alignedSize;
        creditDomain();
        return true;
    }

    void UnifiedGeometryArena::RollbackRange(uint64_t offset, uint64_t alignedSize, MemoryDomain domain) {
        if (alignedSize == 0ull) return;
        InsertFreeBlock(offset, alignedSize);
        m_UsedBytes = (m_UsedBytes >= alignedSize) ? (m_UsedBytes - alignedSize) : 0ull;
        auto dec = [&](uint64_t& c) { c = (c >= alignedSize) ? (c - alignedSize) : 0ull; };
        switch (domain) {
        case MemoryDomain::Fallback:  dec(m_FallbackUsedBytes); break;
        case MemoryDomain::Meshlet:   dec(m_MeshletUsedBytes); break;
        case MemoryDomain::Hierarchy: dec(m_HierarchyUsedBytes); break;
        case MemoryDomain::Raw:       dec(m_RawUsedBytes); break;
        }
    }

    bool UnifiedGeometryArena::SuballocateAndUploadRaw(const void* data,
                                                       uint64_t sizeBytes,
                                                       uint64_t& outByteOffset,
                                                       RHI::RHICommandBuffer* activeCmd) {
        if (!EnsureDeviceEpoch() || !data || sizeBytes == 0ull) {
            return false;
        }
        ReclaimCompletedAllocations();

        const uint64_t alignedSize = AlignUp64(sizeBytes);
        if (!CheckDeviceBudget(alignedSize)) {
            ++m_BudgetRejectionCount;
            m_LastDiagnostic = "UNIFIED_ARENA_BUDGET_EXCEEDED: GPU device VRAM budget exceeded for raw upload.";
            return false;
        }
        if (!CheckStagingBudget(alignedSize)) {
            ++m_BudgetRejectionCount;
            m_LastDiagnostic = "UNIFIED_ARENA_STAGING_BUDGET_EXCEEDED: staging budget exceeded for raw upload.";
            return false;
        }

        uint64_t offset = 0ull;
        if (!AllocateRange(alignedSize, MemoryDomain::Raw, offset, activeCmd)) {
            ++m_BudgetRejectionCount;
            return false;
        }

        UploadCommandSlot* immSlot = nullptr;
        RHI::RHICommandBuffer* cmd = activeCmd ? activeCmd : BeginImmediateUpload(immSlot);
        if (!cmd) {
            RollbackRange(offset, alignedSize, MemoryDomain::Raw);
            ++m_FailedUploadCount;
            return false;
        }

        const size_t stagingCountBefore = m_StagingAllocations.size();
        RHI::RHIBuffer* staging = AcquireStagingBuffer(sizeBytes, data, true, {});
        if (!staging) {
            RollbackRange(offset, alignedSize, MemoryDomain::Raw);
            ++m_BudgetRejectionCount;
            return false;
        }

        cmd->KeepAlive(staging->AcquireLease());
        cmd->KeepAlive(m_Buffer.AcquireLease());
        cmd->CopyBuffer(*m_Buffer.GetNative(), offset, *staging->GetNative(), 0ull, sizeBytes);

        if (!activeCmd && !FinishImmediateUpload(immSlot)) {
            if (m_StagingAllocations.size() > stagingCountBefore) {
                m_StagingAllocations.resize(stagingCountBefore);
            }
            RollbackRange(offset, alignedSize, MemoryDomain::Raw);
            ++m_FailedUploadCount;
            return false;
        }

        outByteOffset = offset;
        return true;
    }

} // namespace Kite
