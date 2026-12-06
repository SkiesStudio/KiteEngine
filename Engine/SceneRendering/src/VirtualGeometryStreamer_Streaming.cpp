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

    void VirtualGeometryStreamer::EnqueuePageInstallFixups(const StreamingAssetEntry& asset,
                                                           uint32_t pageIndex,
                                                           uint16_t physicalSlot) {
        if (pageIndex >= asset.PageTableCount) {
            return;
        }
        const bool isRoot = (asset.Stream && pageIndex < asset.Stream->Directory.RootPageCount);
        const uint32_t globalPageIdx = asset.PageTableBase + pageIndex;
        const uint32_t slotAndFlags =
            (static_cast<uint32_t>(physicalSlot) & kVGPageTableSlotMask) |
            kVGPageTableFlagResident |
            (isRoot ? kVGPageTableFlagRoot : 0u);
        const uint32_t assetUpper = (asset.AssetID & 0xFFFFu) << 16u;

        m_PendingPageTableUpdates[globalPageIdx] = GPUPageFixupCommand{
            globalPageIdx,
            slotAndFlags,
            kVGInvalidGroupBitIndex,
            assetUpper
        };

        if (pageIndex < asset.OwnedUniqueGroups.size()) {
            for (const uint32_t localGroup : asset.OwnedUniqueGroups[pageIndex]) {
                const uint32_t globalBit = asset.GroupBitBase + localGroup;
                m_PendingGroupBitUpdates[globalBit] = GPUPageFixupCommand{
                    kVGInvalidPageTableIndex,
                    kVGInvalidPhysicalSlot,
                    globalBit,
                    assetUpper | 1u
                };
            }
        }
    }

    void VirtualGeometryStreamer::EnqueuePageUninstallFixups(const StreamingAssetEntry& asset,
                                                             uint32_t pageIndex) {
        if (pageIndex >= asset.PageTableCount) {
            return;
        }
        const uint32_t globalPageIdx = asset.PageTableBase + pageIndex;
        const uint32_t assetUpper = (asset.AssetID & 0xFFFFu) << 16u;

        m_PendingPageTableUpdates[globalPageIdx] = GPUPageFixupCommand{
            globalPageIdx,
            kVGInvalidPhysicalSlot,
            kVGInvalidGroupBitIndex,
            assetUpper
        };

        if (pageIndex < asset.OwnedUniqueGroups.size()) {
            for (const uint32_t localGroup : asset.OwnedUniqueGroups[pageIndex]) {
                const uint32_t globalBit = asset.GroupBitBase + localGroup;
                m_PendingGroupBitUpdates[globalBit] = GPUPageFixupCommand{
                    kVGInvalidPageTableIndex,
                    kVGInvalidPhysicalSlot,
                    globalBit,
                    assetUpper
                };
            }
        }
    }

    void VirtualGeometryStreamer::TouchPageAndAncestors(StreamingAssetEntry& asset,
                                                        uint32_t pageIndex,
                                                        uint32_t priorityScore) {
        if (!asset.Stream || pageIndex >= asset.PageStates.size()) {
            return;
        }
        const auto& dir = asset.Stream->Directory;
        asset.PageLastTouchedClock[pageIndex] = m_FrameClock;
        asset.PagePriorityWeights[pageIndex] = (std::max)(asset.PagePriorityWeights[pageIndex], (std::max)(priorityScore, 1u));

        // Walk topological DAG dependencies (dep < pageIndex guaranteed by VPAG builder).
        std::vector<uint32_t> stack;
        stack.push_back(pageIndex);
        while (!stack.empty()) {
            const uint32_t cur = stack.back();
            stack.pop_back();
            if (cur >= dir.PageDescs.size()) continue;
            const auto& pDesc = dir.PageDescs[cur];
            const uint32_t clampedPrio = (std::max)(priorityScore, 1u);
            for (uint32_t di = 0u; di < pDesc.DependencyCount; ++di) {
                const uint32_t depIdx = pDesc.FirstDependencyIndex + di;
                if (depIdx >= dir.DependencyPageIndices.size()) break;
                const uint16_t dep = dir.DependencyPageIndices[depIdx];
                if (dep < asset.PageStates.size() && dep < cur) {
                    asset.PagePriorityWeights[dep] = (std::max)(asset.PagePriorityWeights[dep], clampedPrio);
                    stack.push_back(dep);
                }
            }
        }
    }

    void VirtualGeometryStreamer::TouchPageForTest(uint32_t assetID,
                                                   uint32_t pageIndex,
                                                   uint32_t priorityScore,
                                                   uint32_t frameIndex) {
        m_LastFrameIndex = frameIndex;
        auto it = m_Assets.find(assetID);
        if (it == m_Assets.end()) {
            return;
        }
        TouchPageAndAncestors(it->second, pageIndex, priorityScore);
    }

    bool VirtualGeometryStreamer::RecordClearPageRequests(RHI::RHICommandBuffer& cmd, uint32_t frameIndex) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RecordClearPageRequests");
        if (m_Initialized && !EnsureDeviceEpoch()) {
            return false;
        }
        if (!IsValid() || !cmd.IsRecording()) {
            return false;
        }
        m_LastFrameIndex = frameIndex;

        auto toUAV = [&](RHI::RHIBuffer& buf) {
            cmd.TransitionBuffer(
                buf.GetNative(),
                RHI::RHIAccess::None,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::None,
                RHI::RHIPipelineStage::ComputeShader);
        };
        toUAV(m_PageReqHeaderBuf);
        toUAV(m_PageReqRecordsBuf);
        toUAV(m_PageReqHashKeysBuf);
        toUAV(m_PageReqHashPrioritiesBuf);

        const VGPageRequestPushConstants push{
            m_Desc.MaxPageRequestsPerFrame,
            m_Desc.HashCapacity,
            frameIndex,
            0u
        };

        m_DescriptorPool.Bind(cmd.GetNative());
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ClearLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, m_Space2Set, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_ClearPSO);
        cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
        cmd.Dispatch((m_Desc.HashCapacity + 63u) / 64u, 1u, 1u);

        auto uavBarrier = [&](RHI::RHIBuffer& buf) {
            cmd.TransitionBuffer(
                buf.GetNative(),
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::ComputeShader,
                RHI::RHIPipelineStage::ComputeShader);
        };
        uavBarrier(m_PageReqHeaderBuf);
        uavBarrier(m_PageReqHashKeysBuf);
        uavBarrier(m_PageReqHashPrioritiesBuf);
        return cmd.IsRecording();
    }

    bool VirtualGeometryStreamer::RecordSyntheticPageRequestsForTest(RHI::RHICommandBuffer& cmd,
                                                                       std::span<const GPUPageRequestRecord> requests,
                                                                       uint32_t frameIndex) {
        if (!IsValid() || !cmd.IsRecording() || requests.empty()) {
            return requests.empty();
        }
        auto& slot = m_ReadbackRing[m_ActiveReadbackSlot];
        if (slot.PendingReadback) {
            return false;
        }
        const uint32_t maxSynthElems = static_cast<uint32_t>(
            slot.SyntheticInputBuffer.GetSize() / sizeof(GPUPageRequestRecord));
        const uint32_t count = static_cast<uint32_t>(
            (std::min<size_t>)(requests.size(), maxSynthElems));
        if (!slot.SyntheticInputBuffer.UpdateData(
                requests.data(), static_cast<uint64_t>(count) * sizeof(GPUPageRequestRecord), 0ull)) {
            return false;
        }
        cmd.TransitionBuffer(
            slot.SyntheticInputBuffer.GetNative(),
            RHI::RHIAccess::HostWrite,
            RHI::RHIAccess::ShaderResourceRead,
            RHI::RHIPipelineStage::Host,
            RHI::RHIPipelineStage::ComputeShader);

        const VGPageRequestPushConstants push{
            m_Desc.MaxPageRequestsPerFrame,
            m_Desc.HashCapacity,
            frameIndex,
            count
        };

        m_DescriptorPool.Bind(cmd.GetNative());
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_SyntheticLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(
            cmd.GetNative(), 0u, slot.SyntheticSpace2Set, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_SyntheticPSO);
        cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
        cmd.Dispatch((count + 63u) / 64u, 1u, 1u);
        return cmd.IsRecording();
    }

    bool VirtualGeometryStreamer::RecordCompactAndReadbackPageRequests(RHI::RHICommandBuffer& cmd,
                                                                         uint32_t frameIndex) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RecordCompactAndReadback");
        if (!IsValid() || !cmd.IsRecording()) {
            return false;
        }
        m_LastRecordedReadbackSlot = UINT32_MAX;

        auto uavBarrier = [&](RHI::RHIBuffer& buf) {
            cmd.TransitionBuffer(
                buf.GetNative(),
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::ComputeShader,
                RHI::RHIPipelineStage::ComputeShader);
        };
        uavBarrier(m_PageReqHeaderBuf);
        uavBarrier(m_PageReqRecordsBuf);
        uavBarrier(m_PageReqHashKeysBuf);
        uavBarrier(m_PageReqHashPrioritiesBuf);

        const VGPageRequestPushConstants push{
            m_Desc.MaxPageRequestsPerFrame,
            m_Desc.HashCapacity,
            frameIndex,
            0u
        };

        m_DescriptorPool.Bind(cmd.GetNative());
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ClearLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, m_Space2Set, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_CompactPSO);
        cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
        cmd.Dispatch((m_Desc.HashCapacity + 63u) / 64u, 1u, 1u);

        auto& rbSlot = m_ReadbackRing[m_ActiveReadbackSlot];
        if (!rbSlot.PendingReadback) {
            auto transitionReq = [&](RHI::RHIAccess before, RHI::RHIAccess after,
                                     RHI::RHIPipelineStage srcStage, RHI::RHIPipelineStage dstStage) {
                cmd.TransitionBuffer(m_PageReqHeaderBuf.GetNative(), before, after, srcStage, dstStage);
                cmd.TransitionBuffer(m_PageReqRecordsBuf.GetNative(), before, after, srcStage, dstStage);
            };
            transitionReq(RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::CopySource,
                          RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::Copy);
            cmd.CopyBuffer(
                *rbSlot.ReadbackBuffer.GetNative(), 0ull,
                *m_PageReqHeaderBuf.GetNative(), 0ull,
                sizeof(GPUPageRequestHeader));
            cmd.CopyBuffer(
                *rbSlot.ReadbackBuffer.GetNative(), sizeof(GPUPageRequestHeader),
                *m_PageReqRecordsBuf.GetNative(), 0ull,
                static_cast<uint64_t>(m_Desc.MaxPageRequestsPerFrame) * sizeof(GPUPageRequestRecord));
            transitionReq(RHI::RHIAccess::CopySource, RHI::RHIAccess::ShaderResourceStorage,
                          RHI::RHIPipelineStage::Copy, RHI::RHIPipelineStage::ComputeShader);
            m_LastRecordedReadbackSlot = m_ActiveReadbackSlot;
        }
        return cmd.IsRecording();
    }

    void VirtualGeometryStreamer::SubmitManualPageRequests(std::span<const GPUPageRequestRecord> requests) {
        m_QueuedRequests.insert(m_QueuedRequests.end(), requests.begin(), requests.end());
    }

    void VirtualGeometryStreamer::DrainCompletedAsyncDecodes() {
        if (!m_AsyncSink) {
            return;
        }
        std::vector<DecodedReadyPage> done;
        {
            std::lock_guard<std::mutex> lock(m_AsyncSink->Mutex);
            done.swap(m_AsyncSink->CompletedPages);
        }

        for (auto& decoded : done) {
            auto assetIt = m_Assets.find(decoded.AssetID);
            if (assetIt == m_Assets.end() ||
                assetIt->second.Generation != decoded.AssetGeneration ||
                decoded.PageIndex >= assetIt->second.PageStates.size()) {
                continue;
            }
            if (!decoded.Success) {
                if (assetIt->second.PageStates[decoded.PageIndex] == PageResidencyState::IORequested) {
                    assetIt->second.PageStates[decoded.PageIndex] = PageResidencyState::Missing;
                }
                continue;
            }
            if (assetIt->second.PageStates[decoded.PageIndex] == PageResidencyState::IORequested) {
                assetIt->second.PageStates[decoded.PageIndex] = PageResidencyState::UploadQueued;
                m_ReadyToUpload.push_back(std::move(decoded));
            }
        }
    }

    bool VirtualGeometryStreamer::PollAndDispatchPageLoads(std::vector<GPUPageRequestRecord>* outLastReadback) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::PollAndDispatchPageLoads");
        if (outLastReadback) outLastReadback->clear();
        if (m_Initialized && !EnsureDeviceEpoch()) {
            return false;
        }
        if (!IsValid()) {
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        device.PollCompletedSubmissions();

        // 1. Drain completed GPU PageRequest readbacks and retire finished ring flags without blocking.
        for (auto& rbSlot : m_ReadbackRing) {
            if (rbSlot.PendingFixup && (!rbSlot.FixupToken || device.IsCompleted(rbSlot.FixupToken))) {
                rbSlot.PendingFixup = false;
                rbSlot.FixupToken = {};
            }
            if (rbSlot.PendingCut && (!rbSlot.CutToken || device.IsCompleted(rbSlot.CutToken))) {
                rbSlot.PendingCut = false;
                rbSlot.CutToken = {};
            }
            if (!rbSlot.PendingReadback) continue;
            if (rbSlot.Token && !device.IsCompleted(rbSlot.Token)) continue;

            const uint64_t rbBytes = rbSlot.ReadbackBuffer.GetSize();
            if (void* mapped = rbSlot.ReadbackBuffer.Map(0ull, rbBytes)) {
                GPUPageRequestHeader hdr{};
                std::memcpy(&hdr, mapped, sizeof(hdr));
                m_TotalOverflowDroppedRequests += hdr.DroppedOverflowCount;
                const uint32_t validCount = (std::min)(hdr.RequestCount, m_Desc.MaxPageRequestsPerFrame);
                if (validCount > 0u) {
                    const auto* recs = reinterpret_cast<const GPUPageRequestRecord*>(
                        static_cast<const uint8_t*>(mapped) + sizeof(GPUPageRequestHeader));
                    m_QueuedRequests.insert(m_QueuedRequests.end(), recs, recs + validCount);
                    if (outLastReadback) {
                        outLastReadback->assign(recs, recs + validCount);
                    }
                }
                rbSlot.ReadbackBuffer.Unmap();
            }
            rbSlot.PendingReadback = false;
            rbSlot.Token = {};
            m_TotalReadbackCompleted += 1ull;
        }

        // 2. Drain finished worker decodes into upload queue.
        DrainCompletedAsyncDecodes();

        // 3. Deduplicate requests, update hot timestamps + priority weights, and auto-request missing ancestors.
        if (m_QueuedRequests.empty()) {
            return true;
        }

        std::unordered_map<uint64_t, uint32_t> mergedPrio;
        mergedPrio.reserve(m_QueuedRequests.size() * 2u);
        for (const auto& req : m_QueuedRequests) {
            const uint64_t key = (static_cast<uint64_t>(req.AssetRuntimeID) << 32u) | req.PageIndex;
            auto [it, inserted] = mergedPrio.emplace(key, req.PriorityScore);
            if (!inserted) {
                it->second = (std::max)(it->second, req.PriorityScore);
            }
        }
        m_QueuedRequests.clear();

        // Touch requested pages (and their topological ancestors) + optionally enqueue missing ancestors.
        std::vector<std::pair<uint64_t, uint32_t>> ancestorAdds;
        for (const auto& [key, prio] : mergedPrio) {
            const uint32_t assetID = static_cast<uint32_t>(key >> 32u);
            const uint32_t pageIdx = static_cast<uint32_t>(key & 0xFFFFFFFFu);
            auto assetIt = m_Assets.find(assetID);
            if (assetIt == m_Assets.end() || !assetIt->second.Stream ||
                pageIdx >= assetIt->second.PageStates.size()) {
                continue;
            }
            TouchPageAndAncestors(assetIt->second, pageIdx, prio);
            if (m_Desc.EnableAutoDependencyRequests) {
                const auto& dir = assetIt->second.Stream->Directory;
                std::vector<uint32_t> stack;
                stack.push_back(pageIdx);
                uint32_t depth = 1u;
                while (!stack.empty()) {
                    const uint32_t cur = stack.back();
                    stack.pop_back();
                    if (cur >= dir.PageDescs.size()) continue;
                    const auto& pDesc = dir.PageDescs[cur];
                    for (uint32_t di = 0u; di < pDesc.DependencyCount; ++di) {
                        const uint32_t depIdx = pDesc.FirstDependencyIndex + di;
                        if (depIdx >= dir.DependencyPageIndices.size()) break;
                        const uint16_t dep = dir.DependencyPageIndices[depIdx];
                        if (dep < assetIt->second.PageStates.size() && dep < cur) {
                            const uint64_t depKey = (static_cast<uint64_t>(assetID) << 32u) | dep;
                            const uint32_t depPrio = (std::min)(prio + depth, UINT32_MAX);
                            ancestorAdds.emplace_back(depKey, depPrio);
                            stack.push_back(dep);
                        }
                    }
                    ++depth;
                }
            }
        }
        for (const auto& [depKey, depPrio] : ancestorAdds) {
            auto [it, inserted] = mergedPrio.emplace(depKey, depPrio);
            if (!inserted) {
                it->second = (std::max)(it->second, depPrio);
            }
        }

        struct PrioritizedRequest {
            uint32_t AssetID = 0u;
            uint32_t PageIndex = 0u;
            uint32_t PriorityScore = 0u;
        };
        std::vector<PrioritizedRequest> workList;
        workList.reserve(mergedPrio.size());
        for (const auto& [key, prio] : mergedPrio) {
            const uint32_t assetID = static_cast<uint32_t>(key >> 32u);
            const uint32_t pageIdx = static_cast<uint32_t>(key & 0xFFFFFFFFu);
            auto assetIt = m_Assets.find(assetID);
            if (assetIt == m_Assets.end() || pageIdx >= assetIt->second.PageStates.size()) {
                continue;
            }
            if (assetIt->second.PageStates[pageIdx] == PageResidencyState::Missing) {
                workList.push_back({ assetID, pageIdx, prio });
            }
        }

        std::sort(workList.begin(), workList.end(), [](const auto& a, const auto& b) {
            if (a.PriorityScore != b.PriorityScore) return a.PriorityScore > b.PriorityScore;
            if (a.AssetID != b.AssetID) return a.AssetID < b.AssetID;
            return a.PageIndex < b.PageIndex;
        });

        const bool useWorkers = JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext();
        for (const auto& item : workList) {
            const uint32_t currentInFlight = m_AsyncSink->InFlightJobs.load(std::memory_order_acquire);
            if (useWorkers && currentInFlight >= m_Desc.MaxInFlightIOJobs) {
                m_QueuedRequests.push_back(GPUPageRequestRecord{
                    item.AssetID, item.PageIndex, item.PriorityScore, m_LastFrameIndex
                });
                continue;
            }

            auto assetIt = m_Assets.find(item.AssetID);
            if (assetIt == m_Assets.end()) continue;
            auto& entry = assetIt->second;
            if (entry.PageStates[item.PageIndex] != PageResidencyState::Missing) continue;

            entry.PageStates[item.PageIndex] = PageResidencyState::IORequested;
            m_TotalPagesRequested += 1ull;

            const std::filesystem::path assetPath = entry.KitebinPath;
            const std::shared_ptr<const VirtualGeometryOpenedStream> streamPtr = entry.Stream;
            const std::shared_ptr<const VirtualGeometryPageData> inMemoryPages = entry.InMemoryPages;
            const uint32_t assetGen = entry.Generation;
            const bool isRoot = (item.PageIndex < streamPtr->Directory.RootPageCount);
            const OwnerToken ownerTok = m_AsyncOwner.GetToken();
            const std::shared_ptr<AsyncDecodeSink> sink = m_AsyncSink;

            auto executeDecode = [assetPath, streamPtr, inMemoryPages, ownerTok, sink, item, assetGen, isRoot]() {
                KITE_PROFILE_SCOPE("VirtualGeometryStreamer::WorkerRangeReadAndLZ4Decode");
                DecodedReadyPage outPage{};
                outPage.AssetID = item.AssetID;
                outPage.AssetGeneration = assetGen;
                outPage.PageIndex = item.PageIndex;
                outPage.PriorityScore = item.PriorityScore;
                outPage.IsRoot = isRoot;

                if (ownerTok.IsValid()) {
                    std::string ioErr;
                    if (isRoot && item.PageIndex < streamPtr->RootPagePayloads.size()) {
                        outPage.UncompressedPayload = streamPtr->RootPagePayloads[item.PageIndex];
                        outPage.Success = true;
                    } else if (inMemoryPages && item.PageIndex < inMemoryPages->PagePayloads.size()) {
                        outPage.Success = VirtualGeometryPageBuilder::DecodePagePayload(
                            inMemoryPages->Directory,
                            item.PageIndex,
                            inMemoryPages->PagePayloads[item.PageIndex],
                            outPage.UncompressedPayload,
                            &ioErr);
                    } else {
                        outPage.Success = VirtualGeometryPageBuilder::ReadAndDecodePageFromFile(
                            assetPath, *streamPtr, item.PageIndex, outPage.UncompressedPayload, &ioErr);
                    }
                }

                if (sink) {
                    std::lock_guard<std::mutex> lock(sink->Mutex);
                    if (outPage.Success) {
                        sink->DecodedCount += 1ull;
                    } else {
                        sink->FailedCount += 1ull;
                    }
                    if (ownerTok.IsValid()) {
                        sink->CompletedPages.push_back(std::move(outPage));
                    }
                    sink->InFlightJobs.fetch_sub(1u, std::memory_order_release);
                }
            };

            m_AsyncSink->InFlightJobs.fetch_add(1u, std::memory_order_release);
            if (useWorkers) {
                JobHandle handle = JobSystem::Dispatch(std::move(executeDecode));
                handle.Detach();
            } else {
                executeDecode();
            }
        }

        if (!useWorkers) {
            DrainCompletedAsyncDecodes();
        }
        return true;
    }

    void VirtualGeometryStreamer::PromoteReadyDependentPages() {
        for (auto& [assetID, asset] : m_Assets) {
            if (!asset.Stream) continue;
            const auto& dir = asset.Stream->Directory;
            const uint32_t pageCount = static_cast<uint32_t>(asset.PageStates.size());
            // Topological order guaranteed by VPAG (all DependencyPageIndices[p] < p).
            for (uint32_t p = 0u; p < pageCount && p < dir.PageDescs.size(); ++p) {
                if (asset.PageStates[p] != PageResidencyState::UploadedWaitingDeps) {
                    continue;
                }
                const auto& pDesc = dir.PageDescs[p];
                bool depsReady = true;
                for (uint32_t di = 0u; di < pDesc.DependencyCount; ++di) {
                    const uint32_t depIdx = pDesc.FirstDependencyIndex + di;
                    if (depIdx >= dir.DependencyPageIndices.size()) {
                        depsReady = false;
                        break;
                    }
                    const uint16_t depPage = dir.DependencyPageIndices[depIdx];
                    if (depPage >= pageCount || asset.PageStates[depPage] != PageResidencyState::Resident) {
                        depsReady = false;
                        break;
                    }
                }
                if (depsReady) {
                    asset.PageStates[p] = PageResidencyState::Resident;
                    asset.PageActivatedClock[p] = m_FrameClock;
                    asset.PageLastTouchedClock[p] = (std::max)(asset.PageLastTouchedClock[p], m_FrameClock);
                    EnqueuePageInstallFixups(asset, p, asset.PagePhysicalSlots[p]);
                    m_TotalPagesActivated += 1ull;
                } else {
                    m_TotalDependencyHolds += 1ull;
                }
            }
        }
    }

    bool VirtualGeometryStreamer::TryEvictOneWeightedLRUPage(bool incomingIsRoot, uint32_t incomingPriority) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::TryEvictOneWeightedLRU");
        double bestScore = std::numeric_limits<double>::infinity();
        uint64_t bestTouched = UINT64_MAX;
        uint32_t bestAssetID = UINT32_MAX;
        uint32_t bestPageIdx = 0u;

        for (const auto& [assetID, asset] : m_Assets) {
            if (!asset.Stream) continue;
            const uint32_t rootCount = asset.Stream->Directory.RootPageCount;
            const uint32_t pageCount = static_cast<uint32_t>(asset.PageStates.size());
            for (uint32_t p = rootCount; p < pageCount; ++p) {
                const auto st = asset.PageStates[p];
                if (st != PageResidencyState::Resident && st != PageResidencyState::UploadedWaitingDeps) {
                    continue;
                }
                if (asset.PagePhysicalSlots[p] == kVGInvalidPhysicalSlot) {
                    continue;
                }

                // Never evict an ancestor while any dependent child is still UploadInFlight/WaitingDeps/Resident.
                bool hasLiveDependent = false;
                if (p < asset.ReverseDependents.size()) {
                    for (const uint16_t childPage : asset.ReverseDependents[p]) {
                        if (childPage < pageCount) {
                            const auto cst = asset.PageStates[childPage];
                            if (cst == PageResidencyState::UploadInFlight ||
                                cst == PageResidencyState::UploadedWaitingDeps ||
                                cst == PageResidencyState::Resident) {
                                hasLiveDependent = true;
                                break;
                            }
                        }
                    }
                }
                if (hasLiveDependent) {
                    continue;
                }

                // Anti-thrashing guard: protect freshly activated pages (2-frame grace window)
                // and protect same-frame pages that have strictly higher priority than incoming work.
                const uint64_t activatedAt = (p < asset.PageActivatedClock.size()) ? asset.PageActivatedClock[p] : 0ull;
                if (!incomingIsRoot && st == PageResidencyState::Resident &&
                    m_FrameClock >= activatedAt && (m_FrameClock - activatedAt) < 2ull) {
                    continue;
                }
                const uint64_t lastTouched = asset.PageLastTouchedClock[p];
                const uint32_t prioWeight = (std::max)(asset.PagePriorityWeights[p], 1u);
                if (!incomingIsRoot && lastTouched >= m_FrameClock && prioWeight > incomingPriority) {
                    continue;
                }

                const uint64_t ageFrames = (m_FrameClock >= lastTouched) ? (m_FrameClock - lastTouched) : 0ull;
                const double logPriority = 1.0 + std::log2(static_cast<double>(prioWeight));
                const double recencyDecay = std::exp2(-0.25 * static_cast<double>((std::min<uint64_t>)(ageFrames, 120ull)));
                const double score = logPriority * recencyDecay;

                const bool better =
                    (score < bestScore - 1e-12) ||
                    (std::abs(score - bestScore) <= 1e-12 &&
                     (lastTouched < bestTouched ||
                      (lastTouched == bestTouched && (p > bestPageIdx || (p == bestPageIdx && assetID < bestAssetID)))));
                if (better) {
                    bestScore = score;
                    bestTouched = lastTouched;
                    bestAssetID = assetID;
                    bestPageIdx = p;
                }
            }
        }

        if (bestAssetID == UINT32_MAX) {
            return false;
        }

        auto assetIt = m_Assets.find(bestAssetID);
        if (assetIt == m_Assets.end()) {
            return false;
        }
        auto& victimAsset = assetIt->second;
        const uint16_t victimSlot = victimAsset.PagePhysicalSlots[bestPageIdx];
        victimAsset.PageStates[bestPageIdx] = PageResidencyState::Missing;
        victimAsset.PagePhysicalSlots[bestPageIdx] = static_cast<uint16_t>(kVGInvalidPhysicalSlot);

        // Defer physical slot retirement behind the frame's RHICompletionToken in StampFrameCompletion.
        m_CurrentFrameRetiredSlots.push_back(victimSlot);
        EnqueuePageUninstallFixups(victimAsset, bestPageIdx);
        m_TotalPagesEvicted += 1ull;
        return true;
    }

    bool VirtualGeometryStreamer::RecordPendingPageUploads(RHI::RHICommandBuffer& cmd) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RecordPendingPageUploads");
        if (m_Initialized && !EnsureDeviceEpoch()) {
            m_Diagnostic = "VG_STREAMER_UPLOAD: EnsureDeviceEpoch failed.";
            return false;
        }
        if (!IsValid() || !cmd.IsRecording()) {
            m_Diagnostic = !IsValid()
                ? "VG_STREAMER_UPLOAD: streamer invalid before RecordPendingPageUploads."
                : "VG_STREAMER_UPLOAD: cmd not recording before RecordPendingPageUploads.";
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        device.PollCompletedSubmissions();
        m_PagePool.ReclaimCompletedSlots();

        // 1. Move completed GPU copy batches into UploadedWaitingDeps and stamp physical slots.
        bool anyCompletedUpload = false;
        size_t writeIdx = 0u;
        for (size_t i = 0u; i < m_InFlightGPUUploads.size(); ++i) {
            const PendingGPUUpload& up = m_InFlightGPUUploads[i];
            if (!up.Token || device.IsCompleted(up.Token)) {
                anyCompletedUpload = true;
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

        // 2. Activate UploadedWaitingDeps pages whose topological dependencies are all Resident.
        PromoteReadyDependentPages();

        // 3. Stage ready uploads (preferring AsyncCopy DMA when available).
        // Run AsyncCopy before cmd touches m_PagePool so CopyQueue state commits don't stale-version cmd.
        bool emittedShaderBarrierInStep3 = false;
        const bool cmdTouchedPagePool = m_PagePool.GetBuffer() && m_PagePool.GetBuffer()->IsValid() &&
            device.GetResources().HasPendingState(cmd.GetNative(), m_PagePool.GetBuffer()->AcquireLease());
        if (!m_ReadyToUpload.empty() && m_Desc.UseAsyncCopyQueue && device.HasHardwareCopyQueue() && !cmdTouchedPagePool) {
            (void)SubmitPendingPageUploadsAsyncCopy();
        } else if (!m_ReadyToUpload.empty() && m_UploadStreamer.CanEndFrameAsync()) {
            for (auto& page : m_ReadyToUpload) {
                const auto assetIt = m_Assets.find(page.AssetID);
                if (assetIt != m_Assets.end() && page.PageIndex < assetIt->second.PagePriorityWeights.size()) {
                    page.PriorityScore = (std::max)(
                        page.PriorityScore, assetIt->second.PagePriorityWeights[page.PageIndex]);
                }
            }
            std::stable_sort(m_ReadyToUpload.begin(), m_ReadyToUpload.end(),
                [](const DecodedReadyPage& a, const DecodedReadyPage& b) {
                    if (a.IsRoot != b.IsRoot) return a.IsRoot > b.IsRoot;
                    if (a.PriorityScore != b.PriorityScore) return a.PriorityScore > b.PriorityScore;
                    if (a.AssetID != b.AssetID) return a.AssetID < b.AssetID;
                    return a.PageIndex < b.PageIndex;
                });

            const RHI::RHICopyBatch copyBatch = m_UploadStreamer.BeginCopyBatch();
            if (copyBatch == 0ull) {
                m_Diagnostic = "VG_STREAMER_UPLOAD: NRIStreamer::BeginCopyBatch returned 0.";
                return false;
            }

            uint32_t stagedCount = 0u;
            uint32_t evictionsTriggered = 0u;
            std::vector<DecodedReadyPage> deferred;
            for (size_t i = 0u; i < m_ReadyToUpload.size(); ++i) {
                auto& page = m_ReadyToUpload[i];
                if (stagedCount >= m_Desc.MaxPageUploadsPerFrame) {
                    deferred.push_back(std::move(page));
                    continue;
                }

                auto assetIt = m_Assets.find(page.AssetID);
                if (assetIt == m_Assets.end() ||
                    assetIt->second.Generation != page.AssetGeneration ||
                    page.PageIndex >= assetIt->second.PageStates.size() ||
                    assetIt->second.PageStates[page.PageIndex] != PageResidencyState::UploadQueued) {
                    continue;
                }

                if (page.UncompressedPayload.empty() ||
                    page.UncompressedPayload.size() > m_PagePool.GetSlotSizeBytes()) {
                    assetIt->second.PageStates[page.PageIndex] = PageResidencyState::Missing;
                    continue;
                }

                uint16_t physicalSlot = static_cast<uint16_t>(kVGInvalidPhysicalSlot);
                if (!m_PagePool.AllocateSlot(physicalSlot, page.IsRoot)) {
                    if (evictionsTriggered < m_Desc.MaxPageUploadsPerFrame &&
                        TryEvictOneWeightedLRUPage(page.IsRoot, page.PriorityScore)) {
                        ++evictionsTriggered;
                    }
                    deferred.push_back(std::move(page));
                    continue;
                }

                const RHI::RHIStreamedBuffer sb = m_UploadStreamer.StreamBufferUpload(
                    copyBatch,
                    *m_PagePool.GetBuffer(),
                    m_PagePool.GetSlotByteOffset(physicalSlot),
                    page.UncompressedPayload.data(),
                    page.UncompressedPayload.size(),
                    16u);
                if (!sb.IsValid()) {
                    m_PagePool.RetireSlot(physicalSlot, {});
                    deferred.push_back(std::move(page));
                    for (size_t rem = i + 1u; rem < m_ReadyToUpload.size(); ++rem) {
                        deferred.push_back(std::move(m_ReadyToUpload[rem]));
                    }
                    m_TotalUploadBackpressureFrames += 1ull;
                    break;
                }

                assetIt->second.PageStates[page.PageIndex] = PageResidencyState::UploadInFlight;
                PendingGPUUpload pending{};
                pending.AssetID = page.AssetID;
                pending.AssetGeneration = page.AssetGeneration;
                pending.PageIndex = page.PageIndex;
                pending.PhysicalSlot = physicalSlot;
                pending.IsRoot = page.IsRoot;
                m_CurrentFrameUploads.push_back(pending);
                ++stagedCount;
            }
            m_ReadyToUpload = std::move(deferred);

            if (stagedCount > 0u) {
                m_UploadStreamer.CmdCopyStreamedData(cmd, copyBatch);
                if (!cmd.IsRecording()) {
                    m_Diagnostic = "VG_STREAMER_UPLOAD: CmdCopyStreamedData abandoned command buffer.";
                    return false;
                }
                cmd.TransitionBuffer(
                    m_PagePool.GetBuffer()->GetNative(),
                    RHI::RHIAccess::CopyDest,
                    RHI::RHIAccess::ShaderResourceRead,
                    RHI::RHIPipelineStage::Copy,
                    RHI::RHIPipelineStage::AllShaders);
                if (!cmd.IsRecording()) {
                    m_Diagnostic = "VG_STREAMER_UPLOAD: TransitionBuffer(PagePool) after copy abandoned command buffer.";
                    return false;
                }
                emittedShaderBarrierInStep3 = true;
            }
        } else if (!m_ReadyToUpload.empty() && !m_UploadStreamer.CanEndFrameAsync()) {
            m_TotalUploadBackpressureFrames += 1ull;
        }

        if (!emittedShaderBarrierInStep3 && anyCompletedUpload && m_PagePoolNeedsShaderBarrier &&
            m_PagePool.GetBuffer() && m_PagePool.GetBuffer()->IsValid()) {
            cmd.TransitionBuffer(
                m_PagePool.GetBuffer()->GetNative(),
                RHI::RHIAccess::CopyDest,
                RHI::RHIAccess::ShaderResourceRead,
                RHI::RHIPipelineStage::Copy,
                RHI::RHIPipelineStage::AllShaders);
            m_PagePoolNeedsShaderBarrier = !m_InFlightGPUUploads.empty();
        }

        // 4. Flush initial GPU table clear and coalesced PageTable/GroupResidencyMask fixup patches.
        return RecordApplyPageFixups(cmd);
    }

    bool VirtualGeometryStreamer::RecordApplyPageFixups(RHI::RHICommandBuffer& cmd) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RecordApplyPageFixups");
        if (m_Initialized && !EnsureDeviceEpoch()) {
            m_Diagnostic = "VG_STREAMER_FIXUP: EnsureDeviceEpoch failed.";
            return false;
        }
        if (!IsValid() || !cmd.IsRecording()) {
            m_Diagnostic = !IsValid()
                ? "VG_STREAMER_FIXUP: streamer invalid."
                : "VG_STREAMER_FIXUP: cmd not recording on entry to RecordApplyPageFixups.";
            return false;
        }

        if (!m_TablesNeedInitialClear &&
            !m_HasStagedFixupsForGraph &&
            m_PendingPageTableUpdates.empty() &&
            m_PendingGroupBitUpdates.empty()) {
            return cmd.IsRecording();
        }

        auto& device = RHI::RHIDevice::Get();
        device.PollCompletedSubmissions();
        for (auto& s : m_ReadbackRing) {
            if (s.PendingFixup && (!s.FixupToken || device.IsCompleted(s.FixupToken))) {
                s.PendingFixup = false;
                s.FixupToken = {};
            }
        }

        auto& slot = m_ReadbackRing[m_ActiveFixupSlot];
        const bool usePreStaged = m_HasStagedFixupsForGraph;
        const uint32_t preStagedCount = usePreStaged ? m_StagedFixupCount : 0u;
        m_StagedFixupCount = 0u;
        m_HasStagedFixupsForGraph = false;

        const bool canApplyFixupBatch = !usePreStaged &&
            (!m_PendingPageTableUpdates.empty() || !m_PendingGroupBitUpdates.empty()) &&
            !slot.PendingFixup &&
            (m_LastRecordedFixupSlot != m_ActiveFixupSlot);

        if (!m_TablesNeedInitialClear && !(usePreStaged && preStagedCount > 0u) && !canApplyFixupBatch) {
            return cmd.IsRecording();
        }

        uint32_t batchCount = preStagedCount;
        std::vector<GPUPageFixupCommand> batch;
        if (canApplyFixupBatch) {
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

            batch.reserve((std::min<size_t>)(
                m_Desc.MaxFixupCommandsPerFrame, sortedPages.size() + sortedGroups.size()));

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

            // Must upload HostUpload buffer BEFORE BindDescriptorSet pins FixupSpace2Set in RHIResourceService.
            if (!batch.empty()) {
                batchCount = static_cast<uint32_t>(batch.size());
                if (!slot.FixupCommandsBuffer.UpdateData(
                        batch.data(), static_cast<uint64_t>(batchCount) * sizeof(GPUPageFixupCommand), 0ull)) {
                    for (const auto& c : batch) {
                        if (c.GlobalPageTableIndex != kVGInvalidPageTableIndex) {
                            m_PendingPageTableUpdates[c.GlobalPageTableIndex] = c;
                        }
                        if (c.GlobalGroupBitIndex != kVGInvalidGroupBitIndex) {
                            m_PendingGroupBitUpdates[c.GlobalGroupBitIndex] = c;
                        }
                    }
                    m_Diagnostic = "VG_STREAMER_FIXUP: FixupCommandsBuffer.UpdateData failed.";
                    return false;
                }
            }
        }

        if (batchCount > 0u) {
            cmd.TransitionBuffer(
                slot.FixupCommandsBuffer.GetNative(),
                RHI::RHIAccess::HostWrite,
                RHI::RHIAccess::ShaderResourceRead,
                RHI::RHIPipelineStage::Host,
                RHI::RHIPipelineStage::ComputeShader);
        }

        cmd.TransitionBuffer(
            m_PageTableBuf.GetNative(),
            RHI::RHIAccess::None,
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIPipelineStage::None,
            RHI::RHIPipelineStage::ComputeShader);
        cmd.TransitionBuffer(
            m_GroupResidencyMaskBuf.GetNative(),
            RHI::RHIAccess::None,
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIPipelineStage::None,
            RHI::RHIPipelineStage::ComputeShader);

        m_DescriptorPool.Bind(cmd.GetNative());
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_FixupLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(
            cmd.GetNative(), 0u, slot.FixupSpace2Set, nri::BindPoint::COMPUTE);

        if (m_TablesNeedInitialClear) {
            const VGPageFixupPushConstants clearPush{
                0u,
                0u,
                m_Desc.MaxPageTableEntries,
                m_GroupMaskWordCount
            };
            const uint32_t maxElems = (std::max)(m_Desc.MaxPageTableEntries, m_GroupMaskWordCount);
            cmd.SetPipeline(m_ClearTablesPSO);
            cmd.SetRootConstants(0u, &clearPush, sizeof(clearPush), nri::BindPoint::COMPUTE);
            cmd.Dispatch((maxElems + 63u) / 64u, 1u, 1u);

            cmd.TransitionBuffer(
                m_PageTableBuf.GetNative(),
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::ComputeShader,
                RHI::RHIPipelineStage::ComputeShader);
            cmd.TransitionBuffer(
                m_GroupResidencyMaskBuf.GetNative(),
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::ComputeShader,
                RHI::RHIPipelineStage::ComputeShader);
            m_TablesNeedInitialClear = false;
        }

        if (batchCount > 0u) {
            const VGPageFixupPushConstants fixupPush{
                0u,
                batchCount,
                m_Desc.MaxPageTableEntries,
                m_GroupMaskWordCount
            };
            cmd.SetPipeline(m_ApplyFixupsPSO);
            cmd.SetRootConstants(0u, &fixupPush, sizeof(fixupPush), nri::BindPoint::COMPUTE);
            cmd.Dispatch((batchCount + 63u) / 64u, 1u, 1u);

            m_LastRecordedFixupSlot = m_ActiveFixupSlot;
            m_TotalFixupCommandsApplied += batchCount;
        }

        cmd.TransitionBuffer(
            m_PageTableBuf.GetNative(),
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIAccess::ShaderResourceRead,
            RHI::RHIPipelineStage::ComputeShader,
            RHI::RHIPipelineStage::AllShaders);
        cmd.TransitionBuffer(
            m_GroupResidencyMaskBuf.GetNative(),
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIAccess::ShaderResourceRead,
            RHI::RHIPipelineStage::ComputeShader,
            RHI::RHIPipelineStage::AllShaders);
        if (!cmd.IsRecording()) {
            m_Diagnostic = "VG_STREAMER_FIXUP: cmd abandoned during fixup dispatch.";
            return false;
        }
        return true;
    }
} // namespace Kite
