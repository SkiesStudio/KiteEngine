#include <Axle/UnifiedGeometryArena.hpp>
#include <Axle/GeometryVisibilityPolicy.hpp>
#include <Axle/Log.hpp>

#include <algorithm>
#include <cstring>

namespace Axle {
    namespace {
        uint32_t FloatAsUIntBits(float value) {
            uint32_t bits = 0u;
            std::memcpy(&bits, &value, sizeof(bits));
            return bits;
        }
    }

    uint64_t UnifiedGeometryArena::AlignUp64(uint64_t value) {
        return (value + (kArenaAlignmentBytes - 1ull)) & ~(kArenaAlignmentBytes - 1ull);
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

    bool UnifiedGeometryArena::Init(const UnifiedGeometryArenaDesc& desc) {
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_LastDiagnostic = "UNIFIED_ARENA_DEVICE_UNREADY: RHIDevice cannot create buffers.";
            return false;
        }

        m_Desc = desc;
        m_Desc.InitialCapacityBytes = AlignUp64(std::max<uint64_t>(desc.InitialCapacityBytes, 4096ull));
        m_Desc.MaxCapacityBytes = AlignUp64(std::max(desc.MaxCapacityBytes, m_Desc.InitialCapacityBytes));

        if (!CreateArenaBuffer(m_Desc.InitialCapacityBytes, m_Buffer)) {
            m_LastDiagnostic = "UNIFIED_ARENA_INIT_FAILED: failed to allocate initial ByteAddressBuffer arena.";
            return false;
        }

        m_DeviceEpoch = device.GetEpoch();
        m_CapacityBytes = m_Buffer.GetSize();
        m_HighWaterBytes = 0ull;
        m_UsedBytes = 0ull;
        m_ArenaGeneration = 1ull;
        m_Initialized = true;
        m_LastDiagnostic.clear();
        return true;
    }

    void UnifiedGeometryArena::Shutdown() {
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
                if (m_UsedBytes >= r.Size) {
                    m_UsedBytes -= r.Size;
                } else {
                    m_UsedBytes = 0ull;
                }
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
        auto& device = RHI::RHIDevice::Get();
        if (!token || (device.IsNativeReady() && device.IsCompleted(token))) {
            m_UsedBytes = (m_UsedBytes >= alignedSize) ? (m_UsedBytes - alignedSize) : 0ull;
            InsertFreeBlock(offset, alignedSize);
            return;
        }
        m_RetiredBlocks.push_back({ offset, alignedSize, token });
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
        StagingAllocation alloc{};
        RHI::RHIBufferDesc desc{};
        desc.Size = AlignUp64(sizeBytes);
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
        return &m_StagingAllocations.back().Buffer;
    }

    bool UnifiedGeometryArena::EnsureCapacityFor(uint64_t requiredBytes, RHI::RHICommandBuffer* activeCmd) {
        const uint64_t alignedReq = AlignUp64(requiredBytes);
        if (m_HighWaterBytes + alignedReq <= m_CapacityBytes) {
            return true;
        }

        uint64_t nextCap = m_CapacityBytes;
        while (nextCap < m_HighWaterBytes + alignedReq) {
            if (nextCap >= m_Desc.MaxCapacityBytes) {
                m_LastDiagnostic = "UNIFIED_ARENA_BUDGET_EXCEEDED: max GPU arena capacity reached.";
                return false;
            }
            nextCap = std::min(m_Desc.MaxCapacityBytes, std::max(nextCap * 2ull, m_HighWaterBytes + alignedReq));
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

    bool UnifiedGeometryArena::AllocateRange(uint64_t alignedSize, uint64_t& outOffset, RHI::RHICommandBuffer* activeCmd) {
        if (alignedSize == 0ull) {
            outOffset = 0ull;
            return true;
        }
        for (size_t i = 0; i < m_FreeBlocks.size(); ++i) {
            if (m_FreeBlocks[i].Size >= alignedSize) {
                outOffset = m_FreeBlocks[i].Offset;
                if (m_FreeBlocks[i].Size == alignedSize) {
                    m_FreeBlocks.erase(m_FreeBlocks.begin() + static_cast<ptrdiff_t>(i));
                } else {
                    m_FreeBlocks[i].Offset += alignedSize;
                    m_FreeBlocks[i].Size -= alignedSize;
                }
                m_UsedBytes += alignedSize;
                return true;
            }
        }
        if (!EnsureCapacityFor(alignedSize, activeCmd)) {
            return false;
        }
        outOffset = m_HighWaterBytes;
        m_HighWaterBytes += alignedSize;
        m_UsedBytes += alignedSize;
        return true;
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
        uint64_t offset = 0ull;
        if (!AllocateRange(alignedSize, offset, activeCmd)) {
            return false;
        }

        UploadCommandSlot* immSlot = nullptr;
        RHI::RHICommandBuffer* cmd = activeCmd ? activeCmd : BeginImmediateUpload(immSlot);
        if (!cmd) {
            InsertFreeBlock(offset, alignedSize);
            m_UsedBytes = (m_UsedBytes >= alignedSize) ? (m_UsedBytes - alignedSize) : 0ull;
            return false;
        }

        RHI::RHIBuffer* staging = AcquireStagingBuffer(sizeBytes, data, true, {});
        if (!staging) {
            InsertFreeBlock(offset, alignedSize);
            m_UsedBytes = (m_UsedBytes >= alignedSize) ? (m_UsedBytes - alignedSize) : 0ull;
            return false;
        }

        cmd->KeepAlive(staging->AcquireLease());
        cmd->KeepAlive(m_Buffer.AcquireLease());
        cmd->CopyBuffer(*m_Buffer.GetNative(), offset, *staging->GetNative(), 0ull, sizeBytes);

        if (!activeCmd && !FinishImmediateUpload(immSlot)) {
            return false;
        }

        outByteOffset = offset;
        return true;
    }

    ArenaGeometryHandle UnifiedGeometryArena::AdmitMeshView(const std::shared_ptr<const RHI::RHIMeshView>& meshView,
                                                            RHI::RHICommandBuffer* activeCmd) {
        ArenaGeometryHandle invalid{};
        if (!EnsureDeviceEpoch() || !meshView || !meshView->IsValid() ||
            !meshView->GetVertexBufferNative() || !meshView->GetIndexBufferNative()) {
            return invalid;
        }

        ReclaimCompletedAllocations();

        const MeshCacheKey key{
            meshView->GetGeometryGeneration(),
            meshView->GetVertexHandle().Slot,
            meshView->GetIndexHandle().Slot
        };
        if (const auto it = m_CachedMeshes.find(key); it != m_CachedMeshes.end()) {
            if (it->second.DeviceEpoch == m_DeviceEpoch && it->second.Valid) {
                return it->second;
            }
        }

        const uint32_t vCount = meshView->GetTotalVertexCount();
        const uint32_t iCount = meshView->GetTotalIndexCount();
        const uint64_t vBytes = static_cast<uint64_t>(vCount) * sizeof(RHI::RHIVertex3D);
        const uint64_t iBytes = static_cast<uint64_t>(iCount) * sizeof(uint32_t);
        const uint64_t lodRecBytes = sizeof(GPUGeometryLODRecord);
        if (vBytes == 0ull || iBytes == 0ull) {
            return invalid;
        }

        const uint64_t vAligned = AlignUp64(vBytes);
        const uint64_t iAligned = AlignUp64(iBytes);
        const uint64_t lAligned = AlignUp64(lodRecBytes);

        uint64_t vOff = 0ull, iOff = 0ull, lOff = 0ull;
        if (!AllocateRange(vAligned, vOff, activeCmd)) {
            return invalid;
        }
        if (!AllocateRange(iAligned, iOff, activeCmd)) {
            InsertFreeBlock(vOff, vAligned);
            m_UsedBytes -= vAligned;
            return invalid;
        }
        if (!AllocateRange(lAligned, lOff, activeCmd)) {
            InsertFreeBlock(vOff, vAligned);
            InsertFreeBlock(iOff, iAligned);
            m_UsedBytes -= (vAligned + iAligned);
            return invalid;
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

        RHI::RHIBuffer* stagingLOD = AcquireStagingBuffer(sizeof(lodRecord), &lodRecord, true, {});
        if (!stagingLOD) {
            InsertFreeBlock(vOff, vAligned);
            InsertFreeBlock(iOff, iAligned);
            InsertFreeBlock(lOff, lAligned);
            m_UsedBytes = (m_UsedBytes >= (vAligned + iAligned + lAligned)) ? (m_UsedBytes - (vAligned + iAligned + lAligned)) : 0ull;
            return invalid;
        }

        UploadCommandSlot* immSlot = nullptr;
        RHI::RHICommandBuffer* cmd = activeCmd ? activeCmd : BeginImmediateUpload(immSlot);
        if (!cmd) {
            InsertFreeBlock(vOff, vAligned);
            InsertFreeBlock(iOff, iAligned);
            InsertFreeBlock(lOff, lAligned);
            m_UsedBytes = (m_UsedBytes >= (vAligned + iAligned + lAligned)) ? (m_UsedBytes - (vAligned + iAligned + lAligned)) : 0ull;
            return invalid;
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
            return invalid;
        }

        ArenaGeometryHandle handle{};
        handle.GeometryGeneration = meshView->GetGeometryGeneration();
        handle.DeviceEpoch = m_DeviceEpoch;
        handle.ArenaGeneration = m_ArenaGeneration;
        handle.VertexByteOffset = vOff;
        handle.VertexByteSize = vBytes;
        handle.IndexByteOffset = iOff;
        handle.IndexByteSize = iBytes;
        handle.LODRecordByteOffset = lOff;
        handle.LODRecordByteSize = sizeof(lodRecord);
        handle.VertexCount = vCount;
        handle.IndexCount = iCount;
        handle.LODCount = lodCount;
        handle.BaseVertex = baseVertex;
        handle.BaseIndex = baseIndex;
        handle.Valid = true;

        m_CachedMeshes[key] = handle;
        return handle;
    }

    bool UnifiedGeometryArena::IsMeshViewAdmitted(const std::shared_ptr<const RHI::RHIMeshView>& meshView) const {
        if (!IsValid() || !meshView || !meshView->IsValid()) return false;
        const MeshCacheKey key{
            meshView->GetGeometryGeneration(),
            meshView->GetVertexHandle().Slot,
            meshView->GetIndexHandle().Slot
        };
        const auto it = m_CachedMeshes.find(key);
        return it != m_CachedMeshes.end() && it->second.DeviceEpoch == m_DeviceEpoch && it->second.Valid;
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
        stats.UsedBytes = m_UsedBytes;
        for (const auto& b : m_FreeBlocks) {
            stats.FreeBytes += b.Size;
        }
        if (m_CapacityBytes > m_HighWaterBytes) {
            stats.FreeBytes += (m_CapacityBytes - m_HighWaterBytes);
        }
        for (const auto& r : m_RetiredBlocks) {
            stats.RetiredPendingBytes += r.Size;
        }
        for (const auto& st : m_StagingAllocations) {
            stats.StagingUsedBytes += st.Buffer.GetSize();
        }
        stats.LiveMeshCount = static_cast<uint32_t>(m_CachedMeshes.size());
        stats.ArenaGeneration = m_ArenaGeneration;
        stats.GrowthCount = m_GrowthCount;
        stats.DeviceResetCount = m_DeviceResetCount;
        stats.LastDiagnostic = m_LastDiagnostic;
        return stats;
    }

} // namespace Axle
