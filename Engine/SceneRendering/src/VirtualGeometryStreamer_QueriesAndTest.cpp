#include <Kite/VirtualGeometryStreamer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>

#include "VirtualGeometryStreamerInternal.hpp"

namespace Kite {

    using namespace Detail::VG;

    void VirtualGeometryStreamer::StampFrameCompletion(RHI::RHICompletionToken frameToken) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::StampFrameCompletion");
        if (!IsValid()) {
            return;
        }

        const uint32_t ringN = static_cast<uint32_t>(m_ReadbackRing.size());
        if (m_LastRecordedReadbackSlot < ringN) {
            auto& rbSlot = m_ReadbackRing[m_LastRecordedReadbackSlot];
            rbSlot.PendingReadback = true;
            rbSlot.Token = frameToken;
            m_ActiveReadbackSlot = (m_ActiveReadbackSlot + 1u) % ringN;
            m_LastRecordedReadbackSlot = UINT32_MAX;
        }
        if (m_LastRecordedFixupSlot < ringN) {
            auto& fxSlot = m_ReadbackRing[m_LastRecordedFixupSlot];
            fxSlot.PendingFixup = true;
            fxSlot.FixupToken = frameToken;
            m_ActiveFixupSlot = (m_ActiveFixupSlot + 1u) % ringN;
            m_LastRecordedFixupSlot = UINT32_MAX;
        }
        if (m_LastRecordedCutSlot < ringN) {
            auto& cutSlot = m_ReadbackRing[m_LastRecordedCutSlot];
            cutSlot.PendingCut = true;
            cutSlot.CutToken = frameToken;
            m_ActiveCutSlot = (m_ActiveCutSlot + 1u) % ringN;
            m_LastRecordedCutSlot = UINT32_MAX;
        }

        for (const uint16_t evictedSlot : m_CurrentFrameRetiredSlots) {
            m_PagePool.RetireSlot(evictedSlot, frameToken);
        }
        m_CurrentFrameRetiredSlots.clear();

        for (auto& pending : m_CurrentFrameUploads) {
            pending.Token = frameToken;
            m_InFlightGPUUploads.push_back(pending);
        }
        m_CurrentFrameUploads.clear();

        if (!m_EndedUploadStreamerThisFrame) {
            if (!m_UploadStreamer.EndFrameAsync(frameToken)) {
                m_TotalUploadBackpressureFrames += 1ull;
            }
        }
        m_EndedUploadStreamerThisFrame = false;

        m_FrameClock += 1ull;
    }

    bool VirtualGeometryStreamer::IsPageResident(uint32_t assetID, uint32_t pageIndex) const {
        const auto it = m_Assets.find(assetID);
        if (it == m_Assets.end() || pageIndex >= it->second.PageStates.size()) {
            return false;
        }
        return it->second.PageStates[pageIndex] == PageResidencyState::Resident;
    }

    bool VirtualGeometryStreamer::IsPageWaitingDependencies(uint32_t assetID, uint32_t pageIndex) const {
        const auto it = m_Assets.find(assetID);
        if (it == m_Assets.end() || pageIndex >= it->second.PageStates.size()) {
            return false;
        }
        return it->second.PageStates[pageIndex] == PageResidencyState::UploadedWaitingDeps;
    }

    uint16_t VirtualGeometryStreamer::GetPhysicalSlot(uint32_t assetID, uint32_t pageIndex) const {
        const auto it = m_Assets.find(assetID);
        if (it == m_Assets.end() || pageIndex >= it->second.PagePhysicalSlots.size()) {
            return static_cast<uint16_t>(kVGInvalidPhysicalSlot);
        }
        if (it->second.PageStates[pageIndex] != PageResidencyState::Resident &&
            it->second.PageStates[pageIndex] != PageResidencyState::UploadedWaitingDeps) {
            return static_cast<uint16_t>(kVGInvalidPhysicalSlot);
        }
        return it->second.PagePhysicalSlots[pageIndex];
    }

    uint32_t VirtualGeometryStreamer::GetAssetPageTableBase(uint32_t assetID) const {
        const auto it = m_Assets.find(assetID);
        return (it != m_Assets.end()) ? it->second.PageTableBase : kVGInvalidPageTableIndex;
    }

    uint32_t VirtualGeometryStreamer::GetAssetGroupBitBase(uint32_t assetID) const {
        const auto it = m_Assets.find(assetID);
        return (it != m_Assets.end()) ? it->second.GroupBitBase : kVGInvalidGroupBitIndex;
    }

    uint32_t VirtualGeometryStreamer::GetResidentPageCount() const {
        uint32_t count = 0u;
        for (const auto& [id, asset] : m_Assets) {
            for (const auto st : asset.PageStates) {
                if (st == PageResidencyState::Resident) {
                    ++count;
                }
            }
        }
        return count;
    }

    VirtualGeometryStreamerStats VirtualGeometryStreamer::GetStats() const {
        VirtualGeometryStreamerStats stats{};
        stats.PoolStats = m_PagePool.GetStats();
        stats.RegisteredAssetCount = static_cast<uint32_t>(m_Assets.size());
        uint32_t waitingDeps = 0u;
        for (const auto& [id, asset] : m_Assets) {
            for (const auto st : asset.PageStates) {
                if (st == PageResidencyState::Resident) {
                    ++stats.ResidentPageCount;
                } else if (st == PageResidencyState::UploadedWaitingDeps) {
                    ++waitingDeps;
                }
            }
        }
        stats.WaitingDependencyPageCount = waitingDeps;
        if (m_AsyncSink) {
            stats.InFlightIOJobCount = m_AsyncSink->InFlightJobs.load(std::memory_order_acquire);
            std::lock_guard<std::mutex> lock(m_AsyncSink->Mutex);
            stats.TotalPagesDecoded = m_AsyncSink->DecodedCount;
            stats.TotalPagesDecodeFailed = m_AsyncSink->FailedCount;
        }
        stats.InFlightGPUUploadCount = static_cast<uint32_t>(
            m_CurrentFrameUploads.size() + m_InFlightGPUUploads.size());
        stats.TotalPagesRequested = m_TotalPagesRequested;
        stats.TotalPagesUploaded = m_TotalPagesUploaded;
        stats.TotalPagesActivated = m_TotalPagesActivated;
        stats.TotalPagesEvicted = m_TotalPagesEvicted;
        stats.TotalDependencyHolds = m_TotalDependencyHolds;
        stats.TotalFixupCommandsApplied = m_TotalFixupCommandsApplied;
        stats.TotalReadbackCompleted = m_TotalReadbackCompleted;
        stats.TotalOverflowDroppedRequests = m_TotalOverflowDroppedRequests;
        stats.TotalUploadBackpressureFrames = m_TotalUploadBackpressureFrames;
        stats.TotalAsyncCopySubmissions = m_TotalAsyncCopySubmissions;
        stats.DeviceEpoch = m_DeviceEpoch;
        stats.DeviceResetCount = m_DeviceResetCount;
        return stats;
    }

    bool VirtualGeometryStreamer::ReadbackSlotBytesForTest(uint16_t physicalSlot,
                                                           uint32_t byteCount,
                                                           std::vector<uint8_t>& outBytes) const {
        outBytes.clear();
        if (!IsValid() || physicalSlot >= m_PagePool.GetTotalSlotCount() ||
            byteCount == 0u || byteCount > m_PagePool.GetSlotSizeBytes()) {
            return false;
        }

        RHI::RHIBuffer staging;
        RHI::RHIBufferDesc stDesc{};
        stDesc.Size = byteCount;
        stDesc.Usage = RHI::RHIBufferUsage::None;
        stDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        stDesc.DebugName = "VGStreamerTestReadback";
        if (!staging.Init(stDesc)) {
            return false;
        }

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            return false;
        }
        cmd.CopyBuffer(
            *staging.GetNative(), 0ull,
            *m_PagePool.GetBuffer()->GetNative(),
            m_PagePool.GetSlotByteOffset(physicalSlot),
            byteCount);
        cmd.TransitionBuffer(
            const_cast<RHI::RHIBuffer*>(m_PagePool.GetBuffer())->GetNative(),
            RHI::RHIAccess::CopySource,
            RHI::RHIAccess::ShaderResourceRead,
            RHI::RHIPipelineStage::Copy,
            RHI::RHIPipelineStage::AllShaders);
        if (!cmd.End()) {
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        if (!cmd.Submit()) {
            return false;
        }
        const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
        if (!device.WaitForCompletion(tok, 5000u)) {
            return false;
        }

        outBytes.resize(byteCount);
        if (void* ptr = staging.Map(0ull, byteCount)) {
            std::memcpy(outBytes.data(), ptr, byteCount);
            staging.Unmap();
            return true;
        }
        outBytes.clear();
        return false;
    }

    bool VirtualGeometryStreamer::ReadbackPageTableAndGroupMaskForTest(uint32_t assetID,
                                                                       std::vector<GPUPageTableEntry>& outPageTable,
                                                                       std::vector<uint32_t>& outGroupMaskWords) const {
        outPageTable.clear();
        outGroupMaskWords.clear();
        const auto it = m_Assets.find(assetID);
        if (!IsValid() || it == m_Assets.end()) {
            return false;
        }
        return ReadbackPageTableRangeForTest(
            it->second.PageTableBase,
            it->second.PageTableCount,
            it->second.GroupBitBase,
            it->second.GroupBitCount,
            outPageTable,
            outGroupMaskWords);
    }

    bool VirtualGeometryStreamer::ReadbackPageTableRangeForTest(uint32_t pageOffset,
                                                                uint32_t pageCount,
                                                                uint32_t groupBitOffset,
                                                                uint32_t groupBitCount,
                                                                std::vector<GPUPageTableEntry>& outPageTable,
                                                                std::vector<uint32_t>& outGroupMaskWords) const {
        outPageTable.clear();
        outGroupMaskWords.clear();
        if (!IsValid()) {
            return false;
        }
        const uint32_t clampedPageOffset = (std::min)(pageOffset, m_Desc.MaxPageTableEntries);
        const uint32_t clampedPageCount = (std::min)(pageCount, m_Desc.MaxPageTableEntries - clampedPageOffset);

        const uint32_t maxGroupBits = m_GroupMaskWordCount * 32u;
        const uint32_t clampedBitOffset = (std::min)(groupBitOffset, maxGroupBits);
        const uint32_t clampedBitCount = (std::min)(groupBitCount, maxGroupBits - clampedBitOffset);
        const uint32_t wordStart = clampedBitOffset / 32u;
        const uint32_t groupEndBit = clampedBitOffset + clampedBitCount;
        const uint32_t wordEnd = (clampedBitCount > 0u) ? ((groupEndBit + 31u) / 32u) : (wordStart + 1u);
        const uint32_t clampedWordStart = (std::min)(wordStart, m_GroupMaskWordCount);
        const uint32_t rawWordCount = (wordEnd > clampedWordStart) ? (wordEnd - clampedWordStart) : 0u;
        const uint32_t wordCount = (std::min)(
            (std::max)(rawWordCount, (m_GroupMaskWordCount > 0u) ? 1u : 0u),
            m_GroupMaskWordCount - clampedWordStart);

        const uint64_t ptBytes = static_cast<uint64_t>(clampedPageCount) * sizeof(GPUPageTableEntry);
        const uint64_t gmBytes = static_cast<uint64_t>(wordCount) * sizeof(uint32_t);
        if (ptBytes == 0ull && gmBytes == 0ull) {
            return true;
        }

        RHI::RHIBuffer staging;
        RHI::RHIBufferDesc stDesc{};
        stDesc.Size = ptBytes + gmBytes;
        stDesc.Usage = RHI::RHIBufferUsage::None;
        stDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        stDesc.DebugName = "VGStreamerPageTableReadback";
        if (!staging.Init(stDesc)) {
            return false;
        }

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            return false;
        }
        if (ptBytes > 0ull) {
            cmd.CopyBuffer(
                *staging.GetNative(), 0ull,
                *const_cast<RHI::RHIBuffer&>(m_PageTableBuf).GetNative(),
                static_cast<uint64_t>(clampedPageOffset) * sizeof(GPUPageTableEntry),
                ptBytes);
            cmd.TransitionBuffer(
                const_cast<RHI::RHIBuffer&>(m_PageTableBuf).GetNative(),
                RHI::RHIAccess::CopySource,
                RHI::RHIAccess::ShaderResourceRead,
                RHI::RHIPipelineStage::Copy,
                RHI::RHIPipelineStage::AllShaders);
        }
        if (gmBytes > 0ull) {
            cmd.CopyBuffer(
                *staging.GetNative(), ptBytes,
                *const_cast<RHI::RHIBuffer&>(m_GroupResidencyMaskBuf).GetNative(),
                static_cast<uint64_t>(clampedWordStart) * sizeof(uint32_t),
                gmBytes);
            cmd.TransitionBuffer(
                const_cast<RHI::RHIBuffer&>(m_GroupResidencyMaskBuf).GetNative(),
                RHI::RHIAccess::CopySource,
                RHI::RHIAccess::ShaderResourceRead,
                RHI::RHIPipelineStage::Copy,
                RHI::RHIPipelineStage::AllShaders);
        }
        if (!cmd.End()) {
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        if (!cmd.Submit()) {
            return false;
        }
        const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
        if (!device.WaitForCompletion(tok, 5000u)) {
            return false;
        }

        if (void* ptr = staging.Map(0ull, ptBytes + gmBytes)) {
            const auto* raw = static_cast<const uint8_t*>(ptr);
            outPageTable.resize(clampedPageCount);
            if (ptBytes > 0ull) {
                std::memcpy(outPageTable.data(), raw, static_cast<size_t>(ptBytes));
            }
            outGroupMaskWords.resize(wordCount);
            if (gmBytes > 0ull) {
                std::memcpy(outGroupMaskWords.data(), raw + ptBytes, static_cast<size_t>(gmBytes));
            }
            staging.Unmap();
            return true;
        }
        return false;
    }

    bool VirtualGeometryStreamer::RecordEvaluateStreamingCutForTest(RHI::RHICommandBuffer& cmd,
                                                                     uint32_t assetID,
                                                                     std::span<const GPUStreamingNodeDesc> nodes,
                                                                     float errorThreshold,
                                                                     uint32_t frameIndex) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RecordEvaluateStreamingCut");
        if (m_Initialized && !EnsureDeviceEpoch()) {
            return false;
        }
        const auto it = m_Assets.find(assetID);
        if (!IsValid() || !cmd.IsRecording() || it == m_Assets.end() ||
            nodes.empty() || nodes.size() > m_Desc.MaxCutEvaluationNodes) {
            return false;
        }

        if (m_TablesNeedInitialClear || !m_PendingPageTableUpdates.empty() || !m_PendingGroupBitUpdates.empty()) {
            if (!RecordApplyPageFixups(cmd)) {
                return false;
            }
        }

        auto& device = RHI::RHIDevice::Get();
        device.PollCompletedSubmissions();
        auto& slot = m_ReadbackRing[m_ActiveCutSlot];
        if (slot.PendingCut && (!slot.CutToken || device.IsCompleted(slot.CutToken))) {
            slot.PendingCut = false;
            slot.CutToken = {};
        }
        if (slot.PendingCut || m_LastRecordedCutSlot == m_ActiveCutSlot) {
            return false;
        }

        const uint32_t nodeCount = static_cast<uint32_t>(nodes.size());
        if (!slot.CutNodesBuffer.UpdateData(
                nodes.data(), static_cast<uint64_t>(nodeCount) * sizeof(GPUStreamingNodeDesc), 0ull)) {
            return false;
        }
        cmd.TransitionBuffer(
            slot.CutNodesBuffer.GetNative(),
            RHI::RHIAccess::HostWrite,
            RHI::RHIAccess::ShaderResourceRead,
            RHI::RHIPipelineStage::Host,
            RHI::RHIPipelineStage::ComputeShader);

        cmd.TransitionBuffer(
            m_PageTableBuf.GetNative(),
            RHI::RHIAccess::None,
            RHI::RHIAccess::ShaderResourceRead,
            RHI::RHIPipelineStage::None,
            RHI::RHIPipelineStage::ComputeShader);
        cmd.TransitionBuffer(
            m_GroupResidencyMaskBuf.GetNative(),
            RHI::RHIAccess::None,
            RHI::RHIAccess::ShaderResourceRead,
            RHI::RHIPipelineStage::None,
            RHI::RHIPipelineStage::ComputeShader);

        auto toUAV = [&](RHI::RHIBuffer& buf) {
            cmd.TransitionBuffer(
                buf.GetNative(),
                RHI::RHIAccess::None,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::None,
                RHI::RHIPipelineStage::ComputeShader);
        };
        toUAV(m_PageReqHashKeysBuf);
        toUAV(m_PageReqHashPrioritiesBuf);
        toUAV(m_CutOutputsBuf);
        toUAV(m_CutCountersBuf);

        const uint32_t hashMask = (m_Desc.HashCapacity > 0u) ? (m_Desc.HashCapacity - 1u) : 0u;
        VGStreamingCutPushConstants push{
            nodeCount,
            it->second.PageTableBase,
            hashMask,
            m_Desc.MaxCutEvaluationNodes,
            errorThreshold,
            1u, // ClearOutputsOnly
            frameIndex,
            0u
        };

        m_DescriptorPool.Bind(cmd.GetNative());
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_CutEvalLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(
            cmd.GetNative(), 0u, slot.CutSpace2Set, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_EvalCutPSO);
        cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
        cmd.Dispatch(1u, 1u, 1u);

        cmd.TransitionBuffer(
            m_CutCountersBuf.GetNative(),
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIPipelineStage::ComputeShader,
            RHI::RHIPipelineStage::ComputeShader);

        push.ClearOutputsOnly = 0u;
        cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
        cmd.Dispatch((nodeCount + 63u) / 64u, 1u, 1u);

        cmd.TransitionBuffer(
            m_CutOutputsBuf.GetNative(),
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIPipelineStage::ComputeShader,
            RHI::RHIPipelineStage::ComputeShader);
        cmd.TransitionBuffer(
            m_CutCountersBuf.GetNative(),
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIPipelineStage::ComputeShader,
            RHI::RHIPipelineStage::ComputeShader);

        m_LastRecordedCutSlot = m_ActiveCutSlot;
        return cmd.IsRecording();
    }

    bool VirtualGeometryStreamer::ReadbackStreamingCutOutputsForTest(std::vector<GPUStreamingCutOutput>& outSelected,
                                                                      std::array<uint32_t, 4>& outCounters) const {
        outSelected.clear();
        outCounters = {};
        if (!IsValid()) {
            return false;
        }

        // First read the 4 counter DWORDs cleanly, then read only the populated output records.
        RHI::RHIBuffer counterStaging;
        RHI::RHIBufferDesc cntDesc{};
        cntDesc.Size = 16ull;
        cntDesc.Usage = RHI::RHIBufferUsage::None;
        cntDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        cntDesc.DebugName = "VGStreamerCutCounterReadback";
        if (!counterStaging.Init(cntDesc)) {
            return false;
        }

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            return false;
        }
        cmd.CopyBuffer(*counterStaging.GetNative(), 0ull, *m_CutCountersBuf.GetNative(), 0ull, 16ull);
        cmd.TransitionBuffer(
            const_cast<RHI::RHIBuffer*>(&m_CutCountersBuf)->GetNative(),
            RHI::RHIAccess::CopySource,
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIPipelineStage::Copy,
            RHI::RHIPipelineStage::ComputeShader);
        if (!cmd.End()) {
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        if (!cmd.Submit() || !device.WaitForCompletion(device.GetLastSubmittedToken(), 5000u)) {
            return false;
        }

        if (void* ptr = counterStaging.Map(0ull, 16ull)) {
            std::memcpy(outCounters.data(), ptr, 16ull);
            counterStaging.Unmap();
        } else {
            return false;
        }

        const uint32_t validOut = (std::min)(outCounters[0], m_Desc.MaxCutEvaluationNodes);
        if (validOut == 0u) {
            return true;
        }

        const uint64_t outBytes = static_cast<uint64_t>(validOut) * sizeof(GPUStreamingCutOutput);
        RHI::RHIBuffer outStaging;
        RHI::RHIBufferDesc outDesc{};
        outDesc.Size = outBytes;
        outDesc.Usage = RHI::RHIBufferUsage::None;
        outDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        outDesc.DebugName = "VGStreamerCutOutputReadback";
        if (!outStaging.Init(outDesc)) {
            return false;
        }

        RHI::RHICommandBuffer cmdOut;
        if (!cmdOut.Init() || !cmdOut.Begin()) {
            return false;
        }
        cmdOut.CopyBuffer(*outStaging.GetNative(), 0ull, *m_CutOutputsBuf.GetNative(), 0ull, outBytes);
        cmdOut.TransitionBuffer(
            const_cast<RHI::RHIBuffer*>(&m_CutOutputsBuf)->GetNative(),
            RHI::RHIAccess::CopySource,
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIPipelineStage::Copy,
            RHI::RHIPipelineStage::ComputeShader);
        if (!cmdOut.End()) {
            return false;
        }

        if (!cmdOut.Submit() || !device.WaitForCompletion(device.GetLastSubmittedToken(), 5000u)) {
            return false;
        }

        outSelected.resize(validOut);
        if (void* ptr = outStaging.Map(0ull, outBytes)) {
            std::memcpy(outSelected.data(), ptr, static_cast<size_t>(outBytes));
            outStaging.Unmap();
            return true;
        }
        outSelected.clear();
        return false;
    }

    const RHI::RHIBuffer* VirtualGeometryStreamer::GetActiveFixupCommandsBuffer() const {
        if (!IsValid() || m_ActiveFixupSlot >= m_ReadbackRing.size()) {
            return nullptr;
        }
        return &m_ReadbackRing[m_ActiveFixupSlot].FixupCommandsBuffer;
    }

    const RHI::RHIBuffer* VirtualGeometryStreamer::GetActiveReadbackBuffer() const {
        if (!IsValid() || m_ActiveReadbackSlot >= m_ReadbackRing.size()) {
            return nullptr;
        }
        return &m_ReadbackRing[m_ActiveReadbackSlot].ReadbackBuffer;
    }

    bool VirtualGeometryStreamer::PreparePendingFixupsForGraph() {
        m_StagedFixupCount = 0u;
        m_HasStagedFixupsForGraph = false;
        if (m_Initialized && !EnsureDeviceEpoch()) {
            return false;
        }
        if (!IsValid()) {
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        device.PollCompletedSubmissions();
        m_PagePool.ReclaimCompletedSlots();

        size_t writeIdx = 0u;
        for (size_t i = 0u; i < m_InFlightGPUUploads.size(); ++i) {
            const PendingGPUUpload& up = m_InFlightGPUUploads[i];
            if (!up.Token || device.IsCompleted(up.Token)) {
                auto assetIt = m_Assets.find(up.AssetID);
                if (assetIt != m_Assets.end() &&
                    assetIt->second.Generation == up.AssetGeneration &&
                    up.PageIndex < assetIt->second.PageStates.size()) {
                    assetIt->second.PageStates[up.PageIndex] = PageResidencyState::UploadedWaitingDeps;
                    assetIt->second.PagePhysicalSlots[up.PageIndex] = up.PhysicalSlot;
                    m_TotalPagesUploaded += 1ull;
                } else {
                    m_PagePool.RetireSlot(up.PhysicalSlot, up.Token);
                }
            } else {
                m_InFlightGPUUploads[writeIdx++] = up;
            }
        }
        m_InFlightGPUUploads.resize(writeIdx);
        PromoteReadyDependentPages();

        for (auto& s : m_ReadbackRing) {
            if (s.PendingFixup && (!s.FixupToken || device.IsCompleted(s.FixupToken))) {
                s.PendingFixup = false;
                s.FixupToken = {};
            }
        }

        auto& slot = m_ReadbackRing[m_ActiveFixupSlot];
        if ((m_PendingPageTableUpdates.empty() && m_PendingGroupBitUpdates.empty()) ||
            slot.PendingFixup ||
            (m_LastRecordedFixupSlot == m_ActiveFixupSlot)) {
            return true;
        }

        std::vector<std::pair<uint32_t, GPUPageFixupCommand>> sortedPages;
        sortedPages.reserve(m_PendingPageTableUpdates.size());
        for (const auto& [k, v] : m_PendingPageTableUpdates) {
            sortedPages.emplace_back(k, v);
        }
        std::sort(sortedPages.begin(), sortedPages.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

        std::vector<std::pair<uint32_t, GPUPageFixupCommand>> sortedGroups;
        sortedGroups.reserve(m_PendingGroupBitUpdates.size());
        for (const auto& [k, v] : m_PendingGroupBitUpdates) {
            sortedGroups.emplace_back(k, v);
        }
        std::sort(sortedGroups.begin(), sortedGroups.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

        std::vector<GPUPageFixupCommand> batch;
        batch.reserve((std::min<size_t>)(m_Desc.MaxFixupCommandsPerFrame, sortedPages.size() + sortedGroups.size()));
        for (const auto& [k, v] : sortedGroups) {
            if (batch.size() >= m_Desc.MaxFixupCommandsPerFrame) break;
            batch.push_back(v);
            m_PendingGroupBitUpdates.erase(k);
        }
        for (const auto& [k, v] : sortedPages) {
            if (batch.size() >= m_Desc.MaxFixupCommandsPerFrame) break;
            batch.push_back(v);
            m_PendingPageTableUpdates.erase(k);
        }

        if (batch.empty()) {
            return true;
        }

        const uint32_t count = static_cast<uint32_t>(batch.size());
        if (!slot.FixupCommandsBuffer.UpdateData(
                batch.data(), static_cast<uint64_t>(count) * sizeof(GPUPageFixupCommand), 0ull)) {
            for (const auto& c : batch) {
                if (c.GlobalPageTableIndex != kVGInvalidPageTableIndex) {
                    m_PendingPageTableUpdates[c.GlobalPageTableIndex] = c;
                }
                if (c.GlobalGroupBitIndex != kVGInvalidGroupBitIndex) {
                    m_PendingGroupBitUpdates[c.GlobalGroupBitIndex] = c;
                }
            }
            return false;
        }

        m_StagedFixupCount = count;
        m_HasStagedFixupsForGraph = true;
        return true;
    }

} // namespace Kite
