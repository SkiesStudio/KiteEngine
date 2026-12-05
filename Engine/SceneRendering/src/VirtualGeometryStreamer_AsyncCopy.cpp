#include <Kite/VirtualGeometryStreamer.hpp>
#include <Kite/Log.hpp>
#include <Kite/Profiler.hpp>

#include <algorithm>
#include <vector>

namespace Kite {

    bool VirtualGeometryStreamer::SubmitPendingPageUploadsAsyncCopy(RHI::RHICompletionToken* outCopyToken) {
        if (outCopyToken) *outCopyToken = {};
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::SubmitPendingPageUploadsAsyncCopy");
        if (m_Initialized && !EnsureDeviceEpoch()) {
            return false;
        }
        if (!IsValid() || m_ReadyToUpload.empty()) {
            return true;
        }

        auto& device = RHI::RHIDevice::Get();
        if (!device.CanSubmit()) {
            return false;
        }
        device.PollCompletedSubmissions();
        m_PagePool.ReclaimCompletedSlots();

        if (!m_UploadStreamer.CanEndFrameAsync()) {
            m_TotalUploadBackpressureFrames += 1ull;
            return true;
        }

        nri::Queue* targetQueue = (m_Desc.UseAsyncCopyQueue && device.HasHardwareCopyQueue())
            ? device.GetCopyQueue()
            : device.GetGraphicsQueue();
        if (!targetQueue) {
            return false;
        }

        const uint32_t slotIdx = m_NextAsyncCopySlot % static_cast<uint32_t>(m_AsyncCopyCmds.size());
        auto& copyCmd = m_AsyncCopyCmds[slotIdx];
        auto& slotToken = m_AsyncCopyTokens[slotIdx];
        if (slotToken && !device.IsCompleted(slotToken)) {
            m_TotalUploadBackpressureFrames += 1ull;
            return true;
        }
        if (copyCmd.IsValid() && copyCmd.GetQueue() != targetQueue) {
            copyCmd.Shutdown();
        }
        if (!copyCmd.IsValid() && !copyCmd.Init(targetQueue)) {
            return false;
        }
        if (!copyCmd.Reset(false) || !copyCmd.Begin()) {
            return false;
        }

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
            copyCmd.End();
            m_Diagnostic = "VG_STREAMER_ASYNC_COPY: NRIStreamer::BeginCopyBatch returned 0.";
            return false;
        }

        uint32_t stagedCount = 0u;
        uint32_t evictionsTriggered = 0u;
        std::vector<DecodedReadyPage> deferred;
        std::vector<PendingGPUUpload> stagedUploads;
        stagedUploads.reserve(m_Desc.MaxPageUploadsPerFrame);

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
            stagedUploads.push_back(pending);
            ++stagedCount;
        }
        m_ReadyToUpload = std::move(deferred);

        if (stagedCount == 0u) {
            (void)copyCmd.End();
            return true;
        }

        device.StampBreadcrumbBegin(copyCmd, "VirtualGeometryAsyncCopyUpload", m_TotalAsyncCopySubmissions + 1ull);
        m_UploadStreamer.CmdCopyStreamedData(copyCmd, copyBatch);
        device.StampBreadcrumbEnd(copyCmd, "VirtualGeometryAsyncCopyUpload", m_TotalAsyncCopySubmissions + 1ull);
        if (!copyCmd.End()) {
            for (const auto& up : stagedUploads) {
                m_PagePool.RetireSlot(up.PhysicalSlot, {});
            }
            return false;
        }

        RHI::RHICompletionToken copyToken{};
        if (!device.SubmitWithWaits({copyCmd.GetNative()}, targetQueue, {}, &copyToken)) {
            for (const auto& up : stagedUploads) {
                m_PagePool.RetireSlot(up.PhysicalSlot, {});
            }
            return false;
        }

        slotToken = copyToken;
        m_NextAsyncCopySlot = (slotIdx + 1u) % static_cast<uint32_t>(m_AsyncCopyCmds.size());
        m_TotalAsyncCopySubmissions += 1ull;
        m_PagePoolNeedsShaderBarrier = true;

        for (auto& pending : stagedUploads) {
            pending.Token = copyToken;
            m_InFlightGPUUploads.push_back(pending);
        }
        if (!m_UploadStreamer.EndFrameAsync(copyToken)) {
            m_TotalUploadBackpressureFrames += 1ull;
        } else {
            m_EndedUploadStreamerThisFrame = true;
        }
        if (outCopyToken) *outCopyToken = copyToken;
        return true;
    }

} // namespace Kite
