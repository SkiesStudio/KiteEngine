#include <Kite/VirtualGeometryStreamer.hpp>
#include <Kite/Profiler.hpp>
#include "VirtualGeometryStreamerInternal.hpp"

#include <algorithm>
#include <cstring>

namespace Kite {

    using namespace Detail::VG;

    bool VirtualGeometryStreamer::RegisterOpenedStreamEntry(
        const std::filesystem::path& kitebinPath,
        std::shared_ptr<const VirtualGeometryOpenedStream> stream,
        std::shared_ptr<const VirtualGeometryPageData> inMemoryPages,
        uint32_t& outAssetID,
        std::string* outError) {
        outAssetID = 0u;
        if (!stream || stream->Directory.Empty()) {
            if (outError) *outError = "VirtualGeometryStreamer: empty VPAG stream.";
            return false;
        }

        const uint32_t pageCount = stream->Directory.PageCount();
        const uint32_t groupCount = stream->Directory.TotalGroupCount;
        uint32_t pageBase = 0u;
        uint32_t groupBase = 0u;
        if (!AllocateFreeRange(m_PageTableFreeRanges, pageCount, pageBase)) {
            if (outError) *outError = "VirtualGeometryStreamer PageTable capacity exhausted";
            return false;
        }
        if (!AllocateFreeRange(m_GroupMaskFreeRanges, groupCount, groupBase)) {
            ReleaseFreeRange(m_PageTableFreeRanges, pageBase, pageCount);
            if (outError) *outError = "VirtualGeometryStreamer GroupResidencyMask capacity exhausted";
            return false;
        }

        const uint32_t assetID = m_NextAssetID++;
        const uint32_t assetGen = m_NextAssetGeneration++;

        StreamingAssetEntry entry{};
        entry.AssetID = assetID;
        entry.Generation = assetGen;
        entry.PageTableBase = pageBase;
        entry.PageTableCount = pageCount;
        entry.GroupBitBase = groupBase;
        entry.GroupBitCount = groupCount;
        entry.KitebinPath = kitebinPath;
        entry.Stream = stream;
        entry.InMemoryPages = std::move(inMemoryPages);
        entry.PageStates.assign(pageCount, PageResidencyState::Missing);
        entry.PagePhysicalSlots.assign(pageCount, static_cast<uint16_t>(kVGInvalidPhysicalSlot));
        entry.PageLastTouchedClock.assign(pageCount, m_FrameClock);
        entry.PageActivatedClock.assign(pageCount, 0ull);
        entry.PagePriorityWeights.assign(pageCount, 1u);
        entry.ReverseDependents.resize(pageCount);
        entry.OwnedUniqueGroups.resize(pageCount);

        for (uint32_t p = 0u; p < pageCount; ++p) {
            const auto& pDesc = stream->Directory.PageDescs[p];
            for (uint32_t di = 0u; di < pDesc.DependencyCount; ++di) {
                const uint32_t depIdx = pDesc.FirstDependencyIndex + di;
                if (depIdx >= stream->Directory.DependencyPageIndices.size()) break;
                const uint16_t depPage = stream->Directory.DependencyPageIndices[depIdx];
                if (depPage < pageCount && depPage != p) {
                    entry.ReverseDependents[depPage].push_back(static_cast<uint16_t>(p));
                }
            }
        }
        for (auto& rev : entry.ReverseDependents) {
            std::sort(rev.begin(), rev.end());
            rev.erase(std::unique(rev.begin(), rev.end()), rev.end());
        }

        for (uint32_t gi = 0u; gi < stream->Directory.GroupPageMap.size(); ++gi) {
            const uint16_t ownerPage = stream->Directory.GroupPageMap[gi].ChildPageIndex;
            if (ownerPage < pageCount) {
                entry.OwnedUniqueGroups[ownerPage].push_back(gi);
            }
        }

        for (uint32_t p = 0u; p < pageCount; ++p) {
            const uint32_t globalIdx = entry.PageTableBase + p;
            m_PendingPageTableUpdates[globalIdx] = GPUPageFixupCommand{
                globalIdx,
                kVGInvalidPhysicalSlot,
                kVGInvalidGroupBitIndex,
                (assetID & 0xFFFFu) << 16u
            };
        }

        for (uint32_t r = 0u; r < stream->Directory.RootPageCount && r < stream->RootPagePayloads.size(); ++r) {
            entry.PageStates[r] = PageResidencyState::UploadQueued;
            entry.PageLastTouchedClock[r] = m_FrameClock;
            entry.PagePriorityWeights[r] = UINT32_MAX;
            DecodedReadyPage rootReady{};
            rootReady.AssetID = assetID;
            rootReady.AssetGeneration = assetGen;
            rootReady.PageIndex = r;
            rootReady.PriorityScore = UINT32_MAX;
            rootReady.IsRoot = true;
            rootReady.Success = true;
            rootReady.UncompressedPayload = stream->RootPagePayloads[r];
            m_ReadyToUpload.push_back(std::move(rootReady));
        }

        if (!RegisterAssetSceneMaps(entry)) {
            ReleaseFreeRange(m_PageTableFreeRanges, entry.PageTableBase, entry.PageTableCount);
            ReleaseFreeRange(m_GroupMaskFreeRanges, entry.GroupBitBase, entry.GroupBitCount);
            if (outError) {
                *outError = "VG_STREAMER_REGISTER: ClusterPageMap/GroupPageMap allocation failed";
            }
            m_Diagnostic = "VG_STREAMER_REGISTER: failed uploading asset scene maps.";
            return false;
        }

        m_Assets.emplace(assetID, std::move(entry));
        outAssetID = assetID;
        return true;
    }

    bool VirtualGeometryStreamer::RegisterInMemoryStreamingAsset(
        std::shared_ptr<const VirtualGeometryPageData> pageData,
        uint32_t& outAssetID,
        std::string* outError) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RegisterInMemoryStreamingAsset");
        outAssetID = 0u;
        if (m_Initialized && !EnsureDeviceEpoch()) {
            if (outError) *outError = m_Diagnostic.empty() ? "VirtualGeometryStreamer device epoch recovery failed" : m_Diagnostic;
            return false;
        }
        if (!IsValid()) {
            if (outError) *outError = "VirtualGeometryStreamer is not initialized";
            return false;
        }
        if (!pageData || pageData->Empty() ||
            pageData->PagePayloads.size() != pageData->Directory.PageCount()) {
            if (outError) *outError = "VirtualGeometryStreamer: invalid in-memory VPAG page data.";
            return false;
        }

        auto stream = std::make_shared<VirtualGeometryOpenedStream>();
        stream->Directory = pageData->Directory;
        stream->VPAGSectionSizeBytes = pageData->Directory.TotalVPAGSectionBytes;
        const uint32_t rootCount = pageData->Directory.RootPageCount;
        stream->RootPagePayloads.resize(rootCount);
        for (uint32_t r = 0u; r < rootCount; ++r) {
            if (!VirtualGeometryPageBuilder::DecodePagePayload(
                    pageData->Directory,
                    r,
                    pageData->PagePayloads[r],
                    stream->RootPagePayloads[r],
                    outError)) {
                return false;
            }
        }
        return RegisterOpenedStreamEntry({}, std::move(stream), std::move(pageData), outAssetID, outError);
    }

    bool VirtualGeometryStreamer::RegisterInMemoryStreamingAssetFromBytes(
        std::span<const uint8_t> vpagSectionBytes,
        uint32_t& outAssetID,
        std::string* outError) {
        outAssetID = 0u;
        auto parsed = std::make_shared<VirtualGeometryPageData>();
        if (!VirtualGeometryPageBuilder::DeserializeVPAGSection(vpagSectionBytes, *parsed, outError)) {
            return false;
        }
        return RegisterInMemoryStreamingAsset(std::move(parsed), outAssetID, outError);
    }

} // namespace Kite
