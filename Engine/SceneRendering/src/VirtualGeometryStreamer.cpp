#include <Kite/VirtualGeometryStreamer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <unordered_map>

namespace Kite {

    namespace {
        struct VGPageRequestPushConstants {
            uint32_t MaxRequests = kVGPageRequestCapacity;
            uint32_t HashCapacity = kVGPageRequestHashCapacity;
            uint32_t FrameIndex = 0u;
            uint32_t SyntheticRequestCount = 0u;
        };
        static_assert(sizeof(VGPageRequestPushConstants) == 16,
                      "VGPageRequestPushConstants must be 16 bytes");

        uint32_t NextPowerOfTwo(uint32_t v) {
            if (v <= 1u) return 1u;
            return std::bit_ceil(v);
        }
    } // namespace

    VirtualGeometryStreamer::~VirtualGeometryStreamer() {
        Shutdown();
    }

    bool VirtualGeometryStreamer::Init(const VirtualGeometryStreamerDesc& desc) {
        Shutdown();

        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_Diagnostic = "VG_STREAMER_INIT: RHIDevice cannot create resources.";
            return false;
        }

        m_Desc = desc;
        m_Desc.MaxPageRequestsPerFrame = std::clamp(desc.MaxPageRequestsPerFrame, 64u, 65536u);
        m_Desc.HashCapacity = std::clamp(
            NextPowerOfTwo((std::max)(desc.HashCapacity, m_Desc.MaxPageRequestsPerFrame * 2u)),
            256u,
            131072u);
        m_Desc.ReadbackRingSlots = std::clamp(desc.ReadbackRingSlots, 2u, 4u);
        m_Desc.MaxInFlightIOJobs = std::clamp(desc.MaxInFlightIOJobs, 1u, 64u);
        m_Desc.MaxPageUploadsPerFrame = std::clamp(desc.MaxPageUploadsPerFrame, 1u, 128u);

        if (!m_PagePool.Init(m_Desc.PoolDesc)) {
            m_Diagnostic = "VG_STREAMER_INIT: FixedSlotPagePool init failed: " + m_PagePool.GetLastDiagnostic();
            Shutdown();
            return false;
        }

        RHI::RHIStreamerDesc streamerDesc{};
        streamerDesc.ConstantMemoryLocation = RHI::RHIMemoryLocation::HostUpload;
        streamerDesc.ConstantBufferSize = 64u * 1024u;
        streamerDesc.DynamicMemoryLocation = RHI::RHIMemoryLocation::HostUpload;
        streamerDesc.DynamicBufferUsage = RHI::RHIBufferUsage::ShaderResource;
        streamerDesc.QueuedFrameNum = m_Desc.ReadbackRingSlots;
        streamerDesc.HostDataCapacity = 256u * 1024u;
        if (!m_UploadStreamer.Init(device, streamerDesc)) {
            m_Diagnostic = "VG_STREAMER_INIT: RHIStreamer init failed.";
            Shutdown();
            return false;
        }

        if (!CreatePipelinesAndBuffers()) {
            Shutdown();
            return false;
        }

        m_AsyncOwner.Reset();
        m_AsyncSink = std::make_shared<AsyncDecodeSink>();
        m_ActiveReadbackSlot = 0u;
        m_LastRecordedReadbackSlot = UINT32_MAX;
        m_LastFrameIndex = 0u;
        m_NextAssetID = 1u;
        m_NextAssetGeneration = 1u;
        m_TotalPagesRequested = 0ull;
        m_TotalPagesUploaded = 0ull;
        m_TotalReadbackCompleted = 0ull;
        m_TotalOverflowDroppedRequests = 0ull;
        m_TotalUploadBackpressureFrames = 0ull;
        m_Initialized = true;
        m_Diagnostic.clear();
        return true;
    }

    bool VirtualGeometryStreamer::CreatePipelinesAndBuffers() {
        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        nri::RootConstantDesc rootPush{ 0u, sizeof(VGPageRequestPushConstants), cs };

        {
            nri::DescriptorRangeDesc range{
                0u, 4u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE
            };
            nri::DescriptorSetDesc set{ 2u, &range, 1u };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rootPush;
            pl.rootConstantNum = 1u;
            pl.descriptorSets = &set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = cs;
            if (!m_ClearLayout.Init(pl)) {
                m_Diagnostic = "VG_STREAMER_INIT: failed creating Clear/Compact pipeline layout.";
                return false;
            }
        }

        {
            std::array<nri::DescriptorRangeDesc, 2> ranges{};
            ranges[0] = { 0u, 4u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            ranges[1] = { 4u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc set{ 2u, ranges.data(), static_cast<uint32_t>(ranges.size()) };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rootPush;
            pl.rootConstantNum = 1u;
            pl.descriptorSets = &set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = cs;
            if (!m_SyntheticLayout.Init(pl)) {
                m_Diagnostic = "VG_STREAMER_INIT: failed creating Synthetic pipeline layout.";
                return false;
            }
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            m_Diagnostic = "VG_STREAMER_INIT: RHIShaderCompiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VGPageRequestClear.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "VG_STREAMER_INIT: failed loading VGPageRequestClear.hlsl: " + loadErr;
            return false;
        }

        auto compile = [&](const char* entry, RHI::RHIShaderBytecode& out, bool synthetic) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            if (synthetic) {
                cd.Macros = { { "KITE_VG_SYNTHETIC_REQUESTS", "1" } };
            }
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = std::string("VG_STREAMER_SHADER(") + entry + "): " + res.ErrorMessage;
                return false;
            }
            out = res.Bytecode;
            return out.IsValid();
        };

        if (!compile("CSClearPageRequests", m_ClearCS, false) ||
            !compile("CSCompactPageRequests", m_CompactCS, false) ||
            !compile("CSGenerateSyntheticPageRequests", m_SyntheticCS, true)) {
            return false;
        }

        auto createPSO = [&](RHI::RHIPipelineLayout& layout, const RHI::RHIShaderBytecode& bc) -> nri::Pipeline* {
            RHI::RHIComputePipelineDesc pso{};
            pso.Layout = &layout;
            pso.ComputeShader = bc;
            return RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(pso);
        };

        m_ClearPSO = createPSO(m_ClearLayout, m_ClearCS);
        m_CompactPSO = createPSO(m_ClearLayout, m_CompactCS);
        m_SyntheticPSO = createPSO(m_SyntheticLayout, m_SyntheticCS);
        if (!m_ClearPSO || !m_CompactPSO || !m_SyntheticPSO) {
            m_Diagnostic = "VG_STREAMER_INIT: failed creating PageRequest compute PSOs.";
            return false;
        }

        if (!m_PageReqHeaderBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUPageRequestHeader), true, RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_ReqHeader")) ||
            !m_PageReqRecordsBuf.Init(RHI::RHIBufferDesc::Structured(
                m_Desc.MaxPageRequestsPerFrame, sizeof(GPUPageRequestRecord), true, RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_ReqRecords")) ||
            !m_PageReqHashKeysBuf.Init(RHI::RHIBufferDesc::Structured(
                m_Desc.HashCapacity, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_ReqHashKeys")) ||
            !m_PageReqHashPrioritiesBuf.Init(RHI::RHIBufferDesc::Structured(
                m_Desc.HashCapacity, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_ReqHashPrios"))) {
            m_Diagnostic = "VG_STREAMER_INIT: failed allocating GPU PageRequest buffers.";
            return false;
        }

        RHI::RHIDescriptorPoolDesc dpDesc{};
        dpDesc.MaxDescriptorSets = 1u + m_Desc.ReadbackRingSlots;
        dpDesc.MaxStorageStructuredBuffers = 4u * (1u + m_Desc.ReadbackRingSlots);
        dpDesc.MaxStructuredBuffers = m_Desc.ReadbackRingSlots;
        dpDesc.DebugName = m_Desc.DebugName + "_DescPool";
        if (!m_DescriptorPool.Init(dpDesc)) {
            m_Diagnostic = "VG_STREAMER_INIT: failed creating descriptor pool.";
            return false;
        }

        m_Space2Set = m_DescriptorPool.AllocateDescriptorSet(m_ClearLayout, 0u);
        if (!m_Space2Set) {
            m_Diagnostic = "VG_STREAMER_INIT: failed allocating space2 descriptor set.";
            return false;
        }

        const std::vector<nri::Descriptor*> uavs = {
            m_PageReqHeaderBuf.GetUAV(),
            m_PageReqRecordsBuf.GetUAV(),
            m_PageReqHashKeysBuf.GetUAV(),
            m_PageReqHashPrioritiesBuf.GetUAV()
        };
        if (!m_DescriptorPool.UpdateBufferRange(m_Space2Set, 0u, 0u, uavs)) {
            m_Diagnostic = "VG_STREAMER_INIT: failed updating space2 UAV descriptor set.";
            return false;
        }

        const uint64_t rbBytes = sizeof(GPUPageRequestHeader) +
            static_cast<uint64_t>(m_Desc.MaxPageRequestsPerFrame) * sizeof(GPUPageRequestRecord);
        m_ReadbackRing.resize(m_Desc.ReadbackRingSlots);
        for (uint32_t i = 0u; i < m_Desc.ReadbackRingSlots; ++i) {
            auto& slot = m_ReadbackRing[i];

            RHI::RHIBufferDesc rbDesc{};
            rbDesc.Size = rbBytes;
            rbDesc.Usage = RHI::RHIBufferUsage::None; // Mandatory for HostReadback
            rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = m_Desc.DebugName + "_Readback_" + std::to_string(i);
            if (!slot.ReadbackBuffer.Init(rbDesc)) {
                m_Diagnostic = "VG_STREAMER_INIT: failed allocating HostReadback ring buffer.";
                return false;
            }

            const uint32_t synthCap = (std::max)(m_Desc.MaxPageRequestsPerFrame, 256u);
            if (!slot.SyntheticInputBuffer.Init(RHI::RHIBufferDesc::Structured(
                    synthCap,
                    sizeof(GPUPageRequestRecord),
                    false,
                    RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_SyntheticIn_" + std::to_string(i)))) {
                m_Diagnostic = "VG_STREAMER_INIT: failed allocating synthetic input buffer.";
                return false;
            }

            slot.SyntheticSpace2Set = m_DescriptorPool.AllocateDescriptorSet(m_SyntheticLayout, 0u);
            if (!slot.SyntheticSpace2Set) {
                m_Diagnostic = "VG_STREAMER_INIT: failed allocating synthetic descriptor set.";
                return false;
            }

            const std::vector<nri::Descriptor*> srv = { slot.SyntheticInputBuffer.GetSRV() };
            if (!m_DescriptorPool.UpdateBufferRange(slot.SyntheticSpace2Set, 0u, 0u, uavs) ||
                !m_DescriptorPool.UpdateBufferRange(slot.SyntheticSpace2Set, 1u, 0u, srv)) {
                m_Diagnostic = "VG_STREAMER_INIT: failed updating synthetic descriptor set.";
                return false;
            }
        }

        return true;
    }

    void VirtualGeometryStreamer::Shutdown() {
        m_AsyncOwner.Invalidate();
        if (JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
            JobSystem::WaitForAll();
        }

        m_CurrentFrameUploads.clear();
        m_InFlightGPUUploads.clear();
        m_ReadyToUpload.clear();
        m_QueuedRequests.clear();
        m_Assets.clear();
        if (m_AsyncSink) {
            {
                std::lock_guard<std::mutex> lock(m_AsyncSink->Mutex);
                m_AsyncSink->CompletedPages.clear();
            }
            m_AsyncSink.reset();
        }

        m_ReadbackRing.clear();
        m_Space2Set = nullptr;
        m_DescriptorPool.Shutdown();
        m_ClearPSO = nullptr;
        m_CompactPSO = nullptr;
        m_SyntheticPSO = nullptr;
        m_ClearCS = {};
        m_CompactCS = {};
        m_SyntheticCS = {};
        m_SyntheticLayout.Shutdown();
        m_ClearLayout.Shutdown();

        m_PageReqHashPrioritiesBuf.Shutdown();
        m_PageReqHashKeysBuf.Shutdown();
        m_PageReqRecordsBuf.Shutdown();
        m_PageReqHeaderBuf.Shutdown();

        m_UploadStreamer.Shutdown();
        m_PagePool.Shutdown();
        m_Initialized = false;
    }

    bool VirtualGeometryStreamer::RegisterStreamingAsset(const std::filesystem::path& kitebinPath,
                                                         uint32_t& outAssetID,
                                                         std::string* outError) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RegisterStreamingAsset");
        outAssetID = 0u;
        if (!IsValid()) {
            if (outError) *outError = "VirtualGeometryStreamer is not initialized";
            return false;
        }

        auto stream = std::make_shared<VirtualGeometryOpenedStream>();
        if (!VirtualGeometryPageBuilder::OpenStreamFromFile(kitebinPath, *stream, outError)) {
            return false;
        }

        const uint32_t assetID = m_NextAssetID++;
        const uint32_t assetGen = m_NextAssetGeneration++;

        StreamingAssetEntry entry{};
        entry.AssetID = assetID;
        entry.Generation = assetGen;
        entry.KitebinPath = kitebinPath;
        entry.Stream = stream;
        entry.PageStates.assign(stream->Directory.PageCount(), PageResidencyState::Missing);
        entry.PagePhysicalSlots.assign(stream->Directory.PageCount(), static_cast<uint16_t>(kVGInvalidPhysicalSlot));

        // Immediately queue pinned Root Page(s) for GPU upload.
        for (uint32_t r = 0u; r < stream->Directory.RootPageCount && r < stream->RootPagePayloads.size(); ++r) {
            entry.PageStates[r] = PageResidencyState::UploadQueued;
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

        m_Assets.emplace(assetID, std::move(entry));
        outAssetID = assetID;
        return true;
    }

    bool VirtualGeometryStreamer::UnregisterStreamingAsset(uint32_t assetID,
                                                           RHI::RHICompletionToken inFlightToken) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::UnregisterStreamingAsset");
        auto it = m_Assets.find(assetID);
        if (it == m_Assets.end()) {
            return false;
        }

        for (uint16_t slot : it->second.PagePhysicalSlots) {
            if (slot != kVGInvalidPhysicalSlot) {
                m_PagePool.RetireSlot(slot, inFlightToken);
            }
        }
        m_Assets.erase(it);

        auto retireMatchingUploads = [&](std::vector<PendingGPUUpload>& uploads) {
            size_t writeIdx = 0u;
            for (size_t i = 0u; i < uploads.size(); ++i) {
                if (uploads[i].AssetID == assetID) {
                    const RHI::RHICompletionToken tok = uploads[i].Token ? uploads[i].Token : inFlightToken;
                    if (uploads[i].PhysicalSlot != kVGInvalidPhysicalSlot) {
                        m_PagePool.RetireSlot(uploads[i].PhysicalSlot, tok);
                    }
                } else {
                    uploads[writeIdx++] = uploads[i];
                }
            }
            uploads.resize(writeIdx);
        };
        retireMatchingUploads(m_CurrentFrameUploads);
        retireMatchingUploads(m_InFlightGPUUploads);

        m_ReadyToUpload.erase(
            std::remove_if(m_ReadyToUpload.begin(), m_ReadyToUpload.end(),
                [assetID](const DecodedReadyPage& p) { return p.AssetID == assetID; }),
            m_ReadyToUpload.end());

        return true;
    }

    bool VirtualGeometryStreamer::RecordClearPageRequests(RHI::RHICommandBuffer& cmd, uint32_t frameIndex) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RecordClearPageRequests");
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
            cmd.CopyBuffer(
                *rbSlot.ReadbackBuffer.GetNative(), 0ull,
                *m_PageReqHeaderBuf.GetNative(), 0ull,
                sizeof(GPUPageRequestHeader));
            cmd.CopyBuffer(
                *rbSlot.ReadbackBuffer.GetNative(), sizeof(GPUPageRequestHeader),
                *m_PageReqRecordsBuf.GetNative(), 0ull,
                static_cast<uint64_t>(m_Desc.MaxPageRequestsPerFrame) * sizeof(GPUPageRequestRecord));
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
        if (!IsValid()) {
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        device.PollCompletedSubmissions();

        // 1. Drain completed GPU PageRequest readback slots without blocking.
        for (auto& rbSlot : m_ReadbackRing) {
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

        // 3. Deduplicate pending requests and prioritize missing pages.
        if (m_QueuedRequests.empty()) {
            return true;
        }

        std::unordered_map<uint64_t, uint32_t> mergedPrio;
        mergedPrio.reserve(m_QueuedRequests.size());
        for (const auto& req : m_QueuedRequests) {
            const uint64_t key = (static_cast<uint64_t>(req.AssetRuntimeID) << 32u) | req.PageIndex;
            auto [it, inserted] = mergedPrio.emplace(key, req.PriorityScore);
            if (!inserted) {
                it->second = (std::max)(it->second, req.PriorityScore);
            }
        }
        m_QueuedRequests.clear();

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
                // Re-queue remaining lower-priority items for next frame poll.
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
            const uint32_t assetGen = entry.Generation;
            const bool isRoot = (item.PageIndex < streamPtr->Directory.RootPageCount);
            const OwnerToken ownerTok = m_AsyncOwner.GetToken();
            const std::shared_ptr<AsyncDecodeSink> sink = m_AsyncSink;

            auto executeDecode = [assetPath, streamPtr, ownerTok, sink, item, assetGen, isRoot]() {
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

        // Drain any fast/inline decodes immediately so single-threaded callers see them without extra delay.
        if (!useWorkers) {
            DrainCompletedAsyncDecodes();
        }
        return true;
    }

    bool VirtualGeometryStreamer::RecordPendingPageUploads(RHI::RHICommandBuffer& cmd) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RecordPendingPageUploads");
        if (!IsValid() || !cmd.IsRecording()) {
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        device.PollCompletedSubmissions();
        m_PagePool.ReclaimCompletedSlots();

        // 1. Promote completed GPU copy batches to Resident.
        size_t writeIdx = 0u;
        for (size_t i = 0u; i < m_InFlightGPUUploads.size(); ++i) {
            const PendingGPUUpload& up = m_InFlightGPUUploads[i];
            if (!up.Token || device.IsCompleted(up.Token)) {
                auto assetIt = m_Assets.find(up.AssetID);
                if (assetIt != m_Assets.end() &&
                    assetIt->second.Generation == up.AssetGeneration &&
                    up.PageIndex < assetIt->second.PageStates.size()) {
                    assetIt->second.PageStates[up.PageIndex] = PageResidencyState::Resident;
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

        if (m_ReadyToUpload.empty()) {
            return true;
        }

        if (!m_UploadStreamer.CanEndFrameAsync()) {
            m_TotalUploadBackpressureFrames += 1ull;
            return true; // Non-stalling backpressure: defer staging until an in-flight NRIStreamer ring slot clears
        }

        std::stable_sort(m_ReadyToUpload.begin(), m_ReadyToUpload.end(),
            [](const DecodedReadyPage& a, const DecodedReadyPage& b) {
                if (a.IsRoot != b.IsRoot) return a.IsRoot > b.IsRoot;
                return a.PriorityScore > b.PriorityScore;
            });

        const RHI::RHICopyBatch copyBatch = m_UploadStreamer.BeginCopyBatch();
        if (copyBatch == 0ull) {
            m_Diagnostic = "VG_STREAMER_UPLOAD: NRIStreamer::BeginCopyBatch returned 0.";
            return false;
        }

        uint32_t stagedCount = 0u;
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
                m_TotalUploadBackpressureFrames += 1ull;
                break;
            }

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
            cmd.TransitionBuffer(
                m_PagePool.GetBuffer()->GetNative(),
                RHI::RHIAccess::CopyDest,
                RHI::RHIAccess::ShaderResourceRead,
                RHI::RHIPipelineStage::Copy,
                RHI::RHIPipelineStage::AllShaders);
        }

        return cmd.IsRecording();
    }

    void VirtualGeometryStreamer::StampFrameCompletion(RHI::RHICompletionToken frameToken) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::StampFrameCompletion");
        if (!IsValid()) {
            return;
        }

        if (m_LastRecordedReadbackSlot < m_ReadbackRing.size()) {
            auto& rbSlot = m_ReadbackRing[m_LastRecordedReadbackSlot];
            rbSlot.PendingReadback = true;
            rbSlot.Token = frameToken;
            m_ActiveReadbackSlot = (m_ActiveReadbackSlot + 1u) % static_cast<uint32_t>(m_ReadbackRing.size());
            m_LastRecordedReadbackSlot = UINT32_MAX;
        }

        for (auto& pending : m_CurrentFrameUploads) {
            pending.Token = frameToken;
            m_InFlightGPUUploads.push_back(pending);
        }
        m_CurrentFrameUploads.clear();

        if (!m_UploadStreamer.EndFrameAsync(frameToken)) {
            m_TotalUploadBackpressureFrames += 1ull;
        }
    }

    bool VirtualGeometryStreamer::IsPageResident(uint32_t assetID, uint32_t pageIndex) const {
        const auto it = m_Assets.find(assetID);
        if (it == m_Assets.end() || pageIndex >= it->second.PageStates.size()) {
            return false;
        }
        return it->second.PageStates[pageIndex] == PageResidencyState::Resident;
    }

    uint16_t VirtualGeometryStreamer::GetPhysicalSlot(uint32_t assetID, uint32_t pageIndex) const {
        const auto it = m_Assets.find(assetID);
        if (it == m_Assets.end() || pageIndex >= it->second.PagePhysicalSlots.size()) {
            return static_cast<uint16_t>(kVGInvalidPhysicalSlot);
        }
        if (it->second.PageStates[pageIndex] != PageResidencyState::Resident) {
            return static_cast<uint16_t>(kVGInvalidPhysicalSlot);
        }
        return it->second.PagePhysicalSlots[pageIndex];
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
        stats.ResidentPageCount = GetResidentPageCount();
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
        stats.TotalReadbackCompleted = m_TotalReadbackCompleted;
        stats.TotalOverflowDroppedRequests = m_TotalOverflowDroppedRequests;
        stats.TotalUploadBackpressureFrames = m_TotalUploadBackpressureFrames;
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

} // namespace Kite
