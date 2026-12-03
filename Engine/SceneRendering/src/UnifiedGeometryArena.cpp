#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>

#include <algorithm>
#include <cstring>

namespace Kite {
    namespace {
        uint32_t FloatAsUIntBits(float value) {
            uint32_t bits = 0u;
            std::memcpy(&bits, &value, sizeof(bits));
            return bits;
        }
    }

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

    bool UnifiedGeometryArena::UploadFallbackInternal(const std::shared_ptr<const RHI::RHIMeshView>& meshView,
                                                      RHI::RHICommandBuffer* activeCmd,
                                                      bool simulateFailure,
                                                      ArenaGeometryHandle& outHandle,
                                                      uint64_t& outStagingBytes,
                                                      GeometryAdmissionStatus& outFailStatus,
                                                      std::string& outFailReason) {
        outHandle = {};
        outStagingBytes = 0ull;
        if (!meshView || !meshView->IsValid() ||
            !meshView->GetVertexBufferNative() || !meshView->GetIndexBufferNative()) {
            outFailStatus = GeometryAdmissionStatus::RejectedInvalidFallback;
            outFailReason = "Invalid or empty fallback RHIMeshView.";
            return false;
        }

        const uint32_t vCount = meshView->GetTotalVertexCount();
        const uint32_t iCount = meshView->GetTotalIndexCount();
        const uint64_t vBytes = static_cast<uint64_t>(vCount) * sizeof(RHI::RHIVertex3D);
        const uint64_t iBytes = static_cast<uint64_t>(iCount) * sizeof(uint32_t);
        const uint64_t lodRecBytes = sizeof(GPUGeometryLODRecord);
        if (vBytes == 0ull || iBytes == 0ull) {
            outFailStatus = GeometryAdmissionStatus::RejectedInvalidFallback;
            outFailReason = "Fallback mesh view has zero vertices or indices.";
            return false;
        }

        const uint64_t vAligned = AlignUp64(vBytes);
        const uint64_t iAligned = AlignUp64(iBytes);
        const uint64_t lAligned = AlignUp64(lodRecBytes);
        const uint64_t totalDeviceAligned = vAligned + iAligned + lAligned;
        const uint64_t stagingNeeded = lAligned;

        if (!CheckDeviceBudget(totalDeviceAligned)) {
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::RejectedDeviceBudgetExceeded;
            outFailReason = "Device VRAM budget exceeded before fallback upload.";
            m_LastDiagnostic = "UNIFIED_ARENA_BUDGET_EXCEEDED: " + outFailReason;
            return false;
        }
        if (!CheckStagingBudget(stagingNeeded)) {
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::RejectedStagingBudgetExceeded;
            outFailReason = "Staging memory domain budget exceeded before fallback upload.";
            m_LastDiagnostic = "UNIFIED_ARENA_STAGING_BUDGET_EXCEEDED: " + outFailReason;
            return false;
        }
        if (simulateFailure) {
            ++m_FailedUploadCount;
            outFailStatus = GeometryAdmissionStatus::RejectedUploadFailed;
            outFailReason = "Fallback geometry upload failed (simulated failure).";
            m_LastDiagnostic = "UNIFIED_ARENA_UPLOAD_FAILED: " + outFailReason;
            return false;
        }

        uint64_t vOff = 0ull, iOff = 0ull, lOff = 0ull;
        if (!AllocateRange(vAligned, MemoryDomain::Fallback, vOff, activeCmd)) {
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::RejectedDeviceBudgetExceeded;
            outFailReason = "Failed allocating fallback vertex range.";
            return false;
        }
        if (!AllocateRange(iAligned, MemoryDomain::Fallback, iOff, activeCmd)) {
            RollbackRange(vOff, vAligned, MemoryDomain::Fallback);
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::RejectedDeviceBudgetExceeded;
            outFailReason = "Failed allocating fallback index range.";
            return false;
        }
        if (!AllocateRange(lAligned, MemoryDomain::Fallback, lOff, activeCmd)) {
            RollbackRange(vOff, vAligned, MemoryDomain::Fallback);
            RollbackRange(iOff, iAligned, MemoryDomain::Fallback);
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::RejectedDeviceBudgetExceeded;
            outFailReason = "Failed allocating fallback LOD descriptor range.";
            return false;
        }

        const int32_t baseVertex = static_cast<int32_t>(vOff / sizeof(RHI::RHIVertex3D));
        const uint32_t baseIndex = static_cast<uint32_t>(iOff / sizeof(uint32_t));

        GPUGeometryLODRecord lodRecord{};
        const auto& slices = meshView->GetLODSlices();
        const uint32_t lodCount = std::max(1u, std::min<uint32_t>(meshView->GetLODCount(), 4u));
        if (slices.empty()) {
            lodRecord.LODSlices[0] = glm::uvec4(baseIndex, iCount, static_cast<uint32_t>(baseVertex), 0u);
        } else {
            const uint32_t count = static_cast<uint32_t>(std::min<size_t>(slices.size(), 4u));
            for (uint32_t li = 0u; li < count; ++li) {
                const auto& sl = slices[li];
                const uint32_t sliceBaseIdx = baseIndex + sl.IndexOffset;
                const int32_t sliceBaseVert = baseVertex + static_cast<int32_t>(sl.VertexOffset);
                const float packedSignedErr = (sl.ObjectSpaceError > 0.0f)
                    ? sl.ObjectSpaceError
                    : ((sl.RelativeError > 0.0f) ? -sl.RelativeError : 0.0f);
                lodRecord.LODSlices[li] = glm::uvec4(
                    sliceBaseIdx,
                    sl.IndexCount,
                    static_cast<uint32_t>(sliceBaseVert),
                    FloatAsUIntBits(packedSignedErr));
            }
        }

        const size_t stagingCountBefore = m_StagingAllocations.size();
        RHI::RHIBuffer* stagingLOD = AcquireStagingBuffer(sizeof(lodRecord), &lodRecord, true, {});
        if (!stagingLOD) {
            RollbackRange(vOff, vAligned, MemoryDomain::Fallback);
            RollbackRange(iOff, iAligned, MemoryDomain::Fallback);
            RollbackRange(lOff, lAligned, MemoryDomain::Fallback);
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::RejectedStagingBudgetExceeded;
            outFailReason = "Failed acquiring HostUpload staging buffer for LOD descriptor.";
            return false;
        }

        UploadCommandSlot* immSlot = nullptr;
        RHI::RHICommandBuffer* cmd = activeCmd ? activeCmd : BeginImmediateUpload(immSlot);
        if (!cmd) {
            m_StagingAllocations.resize(stagingCountBefore);
            RollbackRange(vOff, vAligned, MemoryDomain::Fallback);
            RollbackRange(iOff, iAligned, MemoryDomain::Fallback);
            RollbackRange(lOff, lAligned, MemoryDomain::Fallback);
            ++m_FailedUploadCount;
            outFailStatus = GeometryAdmissionStatus::RejectedUploadFailed;
            outFailReason = "Failed starting command buffer for fallback upload.";
            return false;
        }

        cmd->KeepAlive(meshView->AcquireVertexLease());
        cmd->KeepAlive(meshView->AcquireIndexLease());
        cmd->KeepAlive(stagingLOD->AcquireLease());
        cmd->KeepAlive(m_Buffer.AcquireLease());

        cmd->CopyBuffer(*m_Buffer.GetNative(), vOff, *meshView->GetVertexBufferNative(), 0ull, vBytes);
        cmd->CopyBuffer(*m_Buffer.GetNative(), iOff, *meshView->GetIndexBufferNative(), 0ull, iBytes);
        cmd->CopyBuffer(*m_Buffer.GetNative(), lOff, *stagingLOD->GetNative(), 0ull, sizeof(lodRecord));
        cmd->TransitionBuffer(
            meshView->GetVertexBufferNative(),
            RHI::RHIAccess::CopySource,
            RHI::RHIAccess::VertexBuffer,
            RHI::RHIPipelineStage::Copy,
            RHI::RHIPipelineStage::IndexInput);
        cmd->TransitionBuffer(
            meshView->GetIndexBufferNative(),
            RHI::RHIAccess::CopySource,
            RHI::RHIAccess::IndexBuffer,
            RHI::RHIPipelineStage::Copy,
            RHI::RHIPipelineStage::IndexInput);

        if (!activeCmd && !FinishImmediateUpload(immSlot)) {
            m_StagingAllocations.resize(stagingCountBefore);
            RollbackRange(vOff, vAligned, MemoryDomain::Fallback);
            RollbackRange(iOff, iAligned, MemoryDomain::Fallback);
            RollbackRange(lOff, lAligned, MemoryDomain::Fallback);
            ++m_FailedUploadCount;
            outFailStatus = GeometryAdmissionStatus::RejectedUploadFailed;
            outFailReason = "Immediate GPU submission failed during fallback upload.";
            return false;
        }

        outHandle.GeometryGeneration = meshView->GetGeometryGeneration();
        outHandle.DeviceEpoch = m_DeviceEpoch;
        outHandle.ArenaGeneration = m_ArenaGeneration;
        outHandle.VertexByteOffset = vOff;
        outHandle.VertexByteSize = vBytes;
        outHandle.IndexByteOffset = iOff;
        outHandle.IndexByteSize = iBytes;
        outHandle.LODRecordByteOffset = lOff;
        outHandle.LODRecordByteSize = sizeof(lodRecord);
        outHandle.VertexCount = vCount;
        outHandle.IndexCount = iCount;
        outHandle.LODCount = lodCount;
        outHandle.BaseVertex = baseVertex;
        outHandle.BaseIndex = baseIndex;
        outHandle.Valid = true;
        outStagingBytes = stagingLOD->GetSize();
        return true;
    }

    bool UnifiedGeometryArena::UploadOptionalInternal(const ArenaGeometryHandle& fallbackHandle,
                                                      const StaticMeshletData* meshlets,
                                                      const void* hierarchyData,
                                                      uint64_t hierarchyBytes,
                                                      RHI::RHICommandBuffer* activeCmd,
                                                      bool simulateFailure,
                                                      ArenaGeometryHandle& inOutHandle,
                                                      uint64_t& outStagingBytes,
                                                      GeometryAdmissionStatus& outFailStatus,
                                                      std::string& outFailReason) {
        outStagingBytes = 0ull;
        const bool hasMeshletsInput = (meshlets != nullptr && !meshlets->Empty());
        const bool hasHierarchyInput = (hierarchyData != nullptr && hierarchyBytes > 0ull);
        if (!hasMeshletsInput && !hasHierarchyInput) {
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyNoMeshletsProvided;
            outFailReason = "No optional meshlet or hierarchy payload supplied.";
            return false;
        }

        std::vector<uint32_t> expandedIndices;
        if (hasMeshletsInput) {
            std::string valErr;
            if (!StaticMeshletBuilder::Validate(*meshlets, nullptr, &valErr)) {
                outFailStatus = GeometryAdmissionStatus::FallbackOnlyMeshletInvalid;
                outFailReason = "Meshlet data failed validation: " + valErr;
                return false;
            }
            if (meshlets->SourceVertexCount > fallbackHandle.VertexCount) {
                outFailStatus = GeometryAdmissionStatus::FallbackOnlyMeshletInvalid;
                outFailReason = "Meshlet source vertex count exceeds resident fallback vertex count.";
                return false;
            }
            meshlets->BuildExpandedIndices(expandedIndices);
            if (expandedIndices.empty()) {
                outFailStatus = GeometryAdmissionStatus::FallbackOnlyMeshletInvalid;
                outFailReason = "Meshlet expanded index array is empty.";
                return false;
            }
        }

        const uint64_t descBytes = hasMeshletsInput ? (static_cast<uint64_t>(meshlets->Meshlets.size()) * sizeof(GPUMeshletDescriptor)) : 0ull;
        const uint64_t idxBytes = hasMeshletsInput ? (static_cast<uint64_t>(expandedIndices.size()) * sizeof(uint32_t)) : 0ull;
        const uint64_t hierBytes = hasHierarchyInput ? hierarchyBytes : 0ull;

        const uint64_t descAligned = AlignUp64(descBytes);
        const uint64_t idxAligned = AlignUp64(idxBytes);
        const uint64_t hierAligned = AlignUp64(hierBytes);
        const uint64_t optDeviceAligned = descAligned + idxAligned + hierAligned;
        const uint64_t optStagingAligned = descAligned + idxAligned + hierAligned;

        if (!CheckDeviceBudget(optDeviceAligned)) {
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyMeshletBudgetExceeded;
            outFailReason = "Device VRAM budget exceeded for optional meshlet/hierarchy product; using indexed fallback.";
            m_LastDiagnostic = "UNIFIED_ARENA_BUDGET_EXCEEDED: " + outFailReason;
            return false;
        }
        if (m_Desc.OptionalProductBudgetBytes > 0ull &&
            (m_MeshletUsedBytes + m_HierarchyUsedBytes + optDeviceAligned > m_Desc.OptionalProductBudgetBytes)) {
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyOptionalBudgetExceeded;
            outFailReason = "Optional geometry budget exceeded for meshlet/hierarchy product; using indexed fallback.";
            m_LastDiagnostic = "UNIFIED_ARENA_OPTIONAL_BUDGET_EXCEEDED: " + outFailReason;
            return false;
        }
        if (!CheckStagingBudget(optStagingAligned)) {
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyStagingBudgetExceeded;
            outFailReason = "Staging memory domain budget exceeded for optional meshlet/hierarchy upload; using indexed fallback.";
            m_LastDiagnostic = "UNIFIED_ARENA_STAGING_BUDGET_EXCEEDED: " + outFailReason;
            return false;
        }
        if (simulateFailure) {
            ++m_FailedUploadCount;
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyUploadFailed;
            outFailReason = "Optional meshlet/hierarchy upload failed (simulated failure); retained indexed fallback.";
            m_LastDiagnostic = "UNIFIED_ARENA_OPTIONAL_UPLOAD_FAILED: " + outFailReason;
            return false;
        }

        uint64_t descOff = 0ull, idxOff = 0ull, hierOff = 0ull;
        if (descAligned > 0ull && !AllocateRange(descAligned, MemoryDomain::Meshlet, descOff, activeCmd)) {
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyMeshletBudgetExceeded;
            outFailReason = "Failed allocating meshlet descriptor range.";
            return false;
        }
        if (idxAligned > 0ull && !AllocateRange(idxAligned, MemoryDomain::Meshlet, idxOff, activeCmd)) {
            if (descAligned > 0ull) RollbackRange(descOff, descAligned, MemoryDomain::Meshlet);
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyMeshletBudgetExceeded;
            outFailReason = "Failed allocating meshlet expanded index range.";
            return false;
        }
        if (hierAligned > 0ull && !AllocateRange(hierAligned, MemoryDomain::Hierarchy, hierOff, activeCmd)) {
            if (descAligned > 0ull) RollbackRange(descOff, descAligned, MemoryDomain::Meshlet);
            if (idxAligned > 0ull) RollbackRange(idxOff, idxAligned, MemoryDomain::Meshlet);
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyOptionalBudgetExceeded;
            outFailReason = "Failed allocating hierarchy payload range.";
            return false;
        }

        std::vector<GPUMeshletDescriptor> gpuDescs;
        if (hasMeshletsInput) {
            const uint32_t expBaseIndex = static_cast<uint32_t>(idxOff / sizeof(uint32_t));
            gpuDescs.reserve(meshlets->Meshlets.size());
            for (const auto& m : meshlets->Meshlets) {
                GPUMeshletDescriptor gd{};
                gd.BoundingSphere = glm::vec4(m.BoundingSphereCenter, m.BoundingSphereRadius);
                gd.ConeApexAndCutoff = glm::vec4(m.ConeApex, m.ConeCutoff);
                const uint32_t gpuFlags = ((m.Flags & kStaticMeshletFlagConeCullable) != 0u) ? kGPUMeshletFlagConeCullable : 0u;
                float flagFloat = 0.0f;
                std::memcpy(&flagFloat, &gpuFlags, sizeof(flagFloat));
                gd.ConeAxisAndFlags = glm::vec4(m.ConeAxis, flagFloat);
                gd.IndexRangeAndMeta = glm::uvec4(
                    expBaseIndex + m.TriangleOffset,
                    m.TriangleCount * 3u,
                    static_cast<uint32_t>(fallbackHandle.BaseVertex),
                    m.MaterialSlot);
                gpuDescs.push_back(gd);
            }
        }

        const size_t stagingCountBefore = m_StagingAllocations.size();
        auto rollbackAll = [&]() {
            m_StagingAllocations.resize(stagingCountBefore);
            if (descAligned > 0ull) RollbackRange(descOff, descAligned, MemoryDomain::Meshlet);
            if (idxAligned > 0ull) RollbackRange(idxOff, idxAligned, MemoryDomain::Meshlet);
            if (hierAligned > 0ull) RollbackRange(hierOff, hierAligned, MemoryDomain::Hierarchy);
        };

        RHI::RHIBuffer* stDesc = descBytes > 0ull ? AcquireStagingBuffer(descBytes, gpuDescs.data(), true, {}) : nullptr;
        RHI::RHIBuffer* stIdx = (idxBytes > 0ull && (!hasMeshletsInput || stDesc)) ? AcquireStagingBuffer(idxBytes, expandedIndices.data(), true, {}) : nullptr;
        RHI::RHIBuffer* stHier = (hierBytes > 0ull && (!hasMeshletsInput || stIdx)) ? AcquireStagingBuffer(hierBytes, hierarchyData, true, {}) : nullptr;
        if ((descBytes > 0ull && !stDesc) || (idxBytes > 0ull && !stIdx) || (hierBytes > 0ull && !stHier)) {
            rollbackAll();
            ++m_BudgetRejectionCount;
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyStagingBudgetExceeded;
            outFailReason = "Failed acquiring staging buffers within StagingBudgetBytes for optional products.";
            return false;
        }

        UploadCommandSlot* immSlot = nullptr;
        RHI::RHICommandBuffer* cmd = activeCmd ? activeCmd : BeginImmediateUpload(immSlot);
        if (!cmd) {
            rollbackAll();
            ++m_FailedUploadCount;
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyUploadFailed;
            outFailReason = "Failed beginning command buffer for optional products.";
            return false;
        }

        cmd->KeepAlive(m_Buffer.AcquireLease());
        if (stDesc) {
            cmd->KeepAlive(stDesc->AcquireLease());
            cmd->CopyBuffer(*m_Buffer.GetNative(), descOff, *stDesc->GetNative(), 0ull, descBytes);
        }
        if (stIdx) {
            cmd->KeepAlive(stIdx->AcquireLease());
            cmd->CopyBuffer(*m_Buffer.GetNative(), idxOff, *stIdx->GetNative(), 0ull, idxBytes);
        }
        if (stHier) {
            cmd->KeepAlive(stHier->AcquireLease());
            cmd->CopyBuffer(*m_Buffer.GetNative(), hierOff, *stHier->GetNative(), 0ull, hierBytes);
        }

        if (!activeCmd && !FinishImmediateUpload(immSlot)) {
            rollbackAll();
            ++m_FailedUploadCount;
            outFailStatus = GeometryAdmissionStatus::FallbackOnlyUploadFailed;
            outFailReason = "Immediate GPU submission failed during optional product upload.";
            return false;
        }

        inOutHandle.MeshletDescByteOffset = descOff;
        inOutHandle.MeshletDescByteSize = descBytes;
        inOutHandle.MeshletIndexByteOffset = idxOff;
        inOutHandle.MeshletIndexByteSize = idxBytes;
        inOutHandle.HierarchyByteOffset = hierOff;
        inOutHandle.HierarchyByteSize = hierBytes;
        inOutHandle.MeshletCount = hasMeshletsInput ? static_cast<uint32_t>(meshlets->Meshlets.size()) : 0u;
        inOutHandle.MeshletExpandedIndexCount = hasMeshletsInput ? static_cast<uint32_t>(expandedIndices.size()) : 0u;
        inOutHandle.HasMeshlets = hasMeshletsInput;
        inOutHandle.HasHierarchy = hasHierarchyInput;

        outStagingBytes = (stDesc ? stDesc->GetSize() : 0ull) +
                          (stIdx ? stIdx->GetSize() : 0ull) +
                          (stHier ? stHier->GetSize() : 0ull);
        return true;
    }

    ArenaGeometryHandle UnifiedGeometryArena::AdmitAssetGeneration(const AssetGeometryAdmissionRequest& request,
                                                                   RHI::RHICommandBuffer* activeCmd,
                                                                   AssetAdmissionReport* outReport) {
        ArenaGeometryHandle invalid{};
        AssetAdmissionReport report{};
        report.AssetKey = request.AssetKey;
        report.AssetName = request.AssetName;

        auto finish = [&](const ArenaGeometryHandle& h) -> ArenaGeometryHandle {
            if (request.AssetKey != 0ull) {
                auto it = m_ActiveAssets.find(request.AssetKey);
                if (it != m_ActiveAssets.end() && it->second.Handle.Valid) {
                    it->second.Report = report;
                }
            }
            if (outReport) *outReport = report;
            return h;
        };

        if (!EnsureDeviceEpoch()) {
            report.Status = GeometryAdmissionStatus::RejectedUploadFailed;
            report.Reason = "UnifiedGeometryArena device epoch unavailable.";
            return finish(invalid);
        }
        ReclaimCompletedAllocations();

        if (!request.FallbackMeshView || !request.FallbackMeshView->IsValid() ||
            !request.FallbackMeshView->GetVertexBufferNative() ||
            !request.FallbackMeshView->GetIndexBufferNative()) {
            report.Status = GeometryAdmissionStatus::RejectedInvalidFallback;
            report.Reason = "Invalid or unready FallbackMeshView.";
            return finish(invalid);
        }

        const MeshCacheKey reqKey = MakeCacheKey(*request.FallbackMeshView);
        const auto activeIt = (request.AssetKey != 0ull) ? m_ActiveAssets.find(request.AssetKey) : m_ActiveAssets.end();
        const bool hasPrev = (activeIt != m_ActiveAssets.end() &&
                              activeIt->second.Handle.Valid &&
                              activeIt->second.Handle.DeviceEpoch == m_DeviceEpoch);
        const bool sameFallbackGen = hasPrev && (activeIt->second.CacheKey == reqKey);

        ArenaGeometryHandle activeHandle{};
        uint64_t fbStaging = 0ull;
        bool uploadedNewFallback = false;

        if (sameFallbackGen) {
            activeHandle = activeIt->second.Handle;
            if (activeHandle.HasMeshlets || activeHandle.HasHierarchy) {
                RetireHandleBlocks(activeHandle, request.PreviousInFlightToken, false, true);
                activeHandle.MeshletDescByteOffset = 0ull;
                activeHandle.MeshletDescByteSize = 0ull;
                activeHandle.MeshletIndexByteOffset = 0ull;
                activeHandle.MeshletIndexByteSize = 0ull;
                activeHandle.HierarchyByteOffset = 0ull;
                activeHandle.HierarchyByteSize = 0ull;
                activeHandle.MeshletCount = 0u;
                activeHandle.MeshletExpandedIndexCount = 0u;
                activeHandle.HasMeshlets = false;
                activeHandle.HasHierarchy = false;
            }
        } else {
            GeometryAdmissionStatus fbFailStatus = GeometryAdmissionStatus::RejectedUploadFailed;
            std::string fbFailReason;
            if (!UploadFallbackInternal(request.FallbackMeshView,
                                        activeCmd,
                                        request.SimulateFallbackUploadFailure,
                                        activeHandle,
                                        fbStaging,
                                        fbFailStatus,
                                        fbFailReason)) {
                report.Status = fbFailStatus;
                report.AcceptedNewGeneration = false;
                report.Reason = fbFailReason;
                if (hasPrev) {
                    const auto& prevH = activeIt->second.Handle;
                    report.FallbackResident = true;
                    report.MeshletsResident = prevH.HasMeshlets;
                    report.HierarchyResident = prevH.HasHierarchy;
                    report.RetainedPreviousGeneration = true;
                    report.ActiveGeometryGeneration = prevH.GeometryGeneration;
                    report.FallbackBytes = AlignUp64(prevH.VertexByteSize) + AlignUp64(prevH.IndexByteSize) + AlignUp64(prevH.LODRecordByteSize);
                    report.MeshletBytes = AlignUp64(prevH.MeshletDescByteSize) + AlignUp64(prevH.MeshletIndexByteSize);
                    report.HierarchyBytes = AlignUp64(prevH.HierarchyByteSize);
                    return finish(prevH);
                }
                return finish(invalid);
            }
            activeHandle.AssetKey = request.AssetKey;
            uploadedNewFallback = true;
        }

        // Preflighted indexed fallback is now resident; safely retire previous asset generation if replaced.
        if (hasPrev && uploadedNewFallback) {
            const MeshCacheKey prevKey = activeIt->second.CacheKey;
            const ArenaGeometryHandle prevHandle = activeIt->second.Handle;
            RetireHandleBlocks(prevHandle, request.PreviousInFlightToken, true, true);
            m_CachedMeshes.erase(prevKey);
        }

        uint64_t optStaging = 0ull;
        const bool hasValidMeshletReq = (request.OptionalMeshlets && !request.OptionalMeshlets->Empty());
        const bool hasHierReq = (request.OptionalHierarchyData != nullptr && request.OptionalHierarchyBytes > 0ull);
        if (hasValidMeshletReq || hasHierReq) {
            GeometryAdmissionStatus optFailStatus = GeometryAdmissionStatus::FallbackOnlyUploadFailed;
            std::string optFailReason;
            if (UploadOptionalInternal(activeHandle,
                                       hasValidMeshletReq ? request.OptionalMeshlets : nullptr,
                                       request.OptionalHierarchyData,
                                       request.OptionalHierarchyBytes,
                                       activeCmd,
                                       request.SimulateOptionalUploadFailure,
                                       activeHandle,
                                       optStaging,
                                       optFailStatus,
                                       optFailReason)) {
                report.Status = GeometryAdmissionStatus::AdmittedFallbackAndMeshlets;
                report.Reason = activeHandle.HasHierarchy
                    ? "Admitted indexed fallback, flat meshlets, and cluster DAG hierarchy."
                    : "Admitted indexed fallback and flat meshlet product.";
            } else {
                report.Status = optFailStatus;
                report.Reason = optFailReason;
            }
        } else if (request.OptionalMeshlets && request.OptionalMeshlets->Empty()) {
            report.Status = GeometryAdmissionStatus::FallbackOnlyMeshletInvalid;
            report.Reason = "Optional meshlet payload is empty; routed to indexed discrete LOD fallback.";
        } else {
            report.Status = GeometryAdmissionStatus::FallbackOnlyNoMeshletsProvided;
            report.Reason = "No meshlet payload supplied; admitted indexed discrete LOD fallback.";
        }

        report.AcceptedNewGeneration = true;
        report.FallbackResident = true;
        report.MeshletsResident = activeHandle.HasMeshlets;
        report.HierarchyResident = activeHandle.HasHierarchy;
        report.RetainedPreviousGeneration = false;
        report.ActiveGeometryGeneration = activeHandle.GeometryGeneration;
        report.FallbackBytes = AlignUp64(activeHandle.VertexByteSize) + AlignUp64(activeHandle.IndexByteSize) + AlignUp64(activeHandle.LODRecordByteSize);
        report.MeshletBytes = AlignUp64(activeHandle.MeshletDescByteSize) + AlignUp64(activeHandle.MeshletIndexByteSize);
        report.HierarchyBytes = AlignUp64(activeHandle.HierarchyByteSize);
        report.StagingBytes = fbStaging + optStaging;

        m_CachedMeshes[reqKey] = activeHandle;
        if (request.AssetKey != 0ull) {
            ActiveAssetRecord rec{};
            rec.CacheKey = reqKey;
            rec.Handle = activeHandle;
            rec.Report = report;
            m_ActiveAssets[request.AssetKey] = std::move(rec);
        }
        return finish(activeHandle);
    }

    ArenaGeometryHandle UnifiedGeometryArena::AdmitMeshView(const std::shared_ptr<const RHI::RHIMeshView>& meshView,
                                                            RHI::RHICommandBuffer* activeCmd) {
        ArenaGeometryHandle invalid{};
        if (!EnsureDeviceEpoch() || !meshView || !meshView->IsValid() ||
            !meshView->GetVertexBufferNative() || !meshView->GetIndexBufferNative()) {
            return invalid;
        }

        ReclaimCompletedAllocations();

        const MeshCacheKey key = MakeCacheKey(*meshView);
        if (const auto it = m_CachedMeshes.find(key); it != m_CachedMeshes.end()) {
            if (it->second.DeviceEpoch == m_DeviceEpoch && it->second.Valid) {
                return it->second;
            }
        }

        ArenaGeometryHandle handle{};
        uint64_t stagingBytes = 0ull;
        GeometryAdmissionStatus failStatus{};
        std::string failReason;
        if (!UploadFallbackInternal(meshView, activeCmd, false, handle, stagingBytes, failStatus, failReason)) {
            return invalid;
        }

        m_CachedMeshes[key] = handle;
        return handle;
    }

    bool UnifiedGeometryArena::IsMeshViewAdmitted(const std::shared_ptr<const RHI::RHIMeshView>& meshView) const {
        if (!IsValid() || !meshView || !meshView->IsValid()) return false;
        const MeshCacheKey key = MakeCacheKey(*meshView);
        const auto it = m_CachedMeshes.find(key);
        return it != m_CachedMeshes.end() && it->second.DeviceEpoch == m_DeviceEpoch && it->second.Valid;
    }

    bool UnifiedGeometryArena::HasMeshletsForMeshView(const std::shared_ptr<const RHI::RHIMeshView>& meshView) const {
        if (!IsValid() || !meshView || !meshView->IsValid()) return false;
        const MeshCacheKey key = MakeCacheKey(*meshView);
        const auto it = m_CachedMeshes.find(key);
        return it != m_CachedMeshes.end() && it->second.DeviceEpoch == m_DeviceEpoch &&
               it->second.Valid &&
               ((it->second.HasMeshlets && it->second.MeshletCount > 0u) ||
                (it->second.HasHierarchy && it->second.HierarchyByteSize > 0ull));
    }

    void UnifiedGeometryArena::RetireAsset(uint64_t assetKey, RHI::RHICompletionToken inFlightToken) {
        const auto it = m_ActiveAssets.find(assetKey);
        if (it == m_ActiveAssets.end()) return;
        RetireHandleBlocks(it->second.Handle, inFlightToken, true, true);
        m_CachedMeshes.erase(it->second.CacheKey);
        m_ActiveAssets.erase(it);
        ReclaimCompletedAllocations();
    }

    std::optional<AssetAdmissionReport> UnifiedGeometryArena::FindAssetReport(uint64_t assetKey) const {
        const auto it = m_ActiveAssets.find(assetKey);
        if (it == m_ActiveAssets.end()) return std::nullopt;
        return it->second.Report;
    }

    std::vector<AssetAdmissionReport> UnifiedGeometryArena::GetAllAssetReports() const {
        std::vector<AssetAdmissionReport> out;
        out.reserve(m_ActiveAssets.size());
        for (const auto& [k, rec] : m_ActiveAssets) {
            out.push_back(rec.Report);
        }
        return out;
    }

    bool UnifiedGeometryArena::BindVertexAndIndexBuffers(RHI::RHICommandBuffer& commands) const {
        if (!IsValid() || !commands.KeepAlive(m_Buffer.AcquireLease())) {
            return false;
        }
        commands.SetVertexBuffer(0u, m_Buffer.GetNative(), 0ull, sizeof(RHI::RHIVertex3D));
        commands.SetIndexBuffer(m_Buffer.GetNative(), 0ull, nri::IndexType::UINT32);
        return true;
    }

    bool UnifiedGeometryArena::DeclareRead(RenderGraph& graph, std::string_view pass) const {
        if (!IsValid()) return false;
        return M23GraphContract::DeclareBufferRole(
            graph,
            pass,
            M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
            m_Buffer.AcquireLease(),
            RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer,
            RenderGraph::Access::Read,
            true);
    }

    UnifiedGeometryArenaStats UnifiedGeometryArena::GetStats() const {
        UnifiedGeometryArenaStats stats{};
        stats.CapacityBytes = m_CapacityBytes;
        stats.DeviceBudgetBytes = GetEffectiveDeviceBudgetBytes();
        stats.OptionalProductBudgetBytes = m_Desc.OptionalProductBudgetBytes;
        stats.StagingBudgetBytes = m_Desc.StagingBudgetBytes;
        stats.UsedBytes = m_UsedBytes;
        for (const auto& b : m_FreeBlocks) {
            stats.FreeBytes += b.Size;
        }
        if (m_CapacityBytes > m_HighWaterBytes) {
            stats.FreeBytes += (m_CapacityBytes - m_HighWaterBytes);
        }
        stats.FallbackUsedBytes = m_FallbackUsedBytes;
        stats.MeshletUsedBytes = m_MeshletUsedBytes;
        stats.HierarchyUsedBytes = m_HierarchyUsedBytes;
        stats.RawUsedBytes = m_RawUsedBytes;
        stats.OverlappingRetiredBytes = m_OverlappingRetiredBytes;
        for (const auto& r : m_RetiredBlocks) {
            stats.RetiredPendingBytes += r.Size;
        }
        stats.StagingUsedBytes = ComputeStagingUsedBytes();
        stats.StagingPeakBytes = m_StagingPeakBytes;
        stats.LiveMeshCount = static_cast<uint32_t>(m_CachedMeshes.size());
        for (const auto& [k, rec] : m_ActiveAssets) {
            if (rec.Handle.Valid) {
                if (rec.Handle.HasMeshlets) ++stats.AdmittedMeshletAssetCount;
                else ++stats.FallbackOnlyAssetCount;
            }
        }
        stats.BudgetRejectionCount = m_BudgetRejectionCount;
        stats.FailedUploadCount = m_FailedUploadCount;
        stats.ArenaGeneration = m_ArenaGeneration;
        stats.GrowthCount = m_GrowthCount;
        stats.DeviceResetCount = m_DeviceResetCount;
        stats.LastDiagnostic = m_LastDiagnostic;
        return stats;
    }

} // namespace Kite
