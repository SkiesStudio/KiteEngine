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

    VirtualGeometryStreamer::~VirtualGeometryStreamer() {
        Shutdown();
    }

    bool VirtualGeometryStreamer::AllocateFreeRange(std::vector<FreeRangeBlock>& freeList,
                                                    uint32_t count,
                                                    uint32_t& outOffset) {
        outOffset = 0u;
        if (count == 0u) {
            return true;
        }
        for (size_t i = 0u; i < freeList.size(); ++i) {
            if (freeList[i].Count >= count) {
                outOffset = freeList[i].Offset;
                if (freeList[i].Count == count) {
                    freeList.erase(freeList.begin() + static_cast<ptrdiff_t>(i));
                } else {
                    freeList[i].Offset += count;
                    freeList[i].Count -= count;
                }
                return true;
            }
        }
        return false;
    }

    void VirtualGeometryStreamer::ReleaseFreeRange(std::vector<FreeRangeBlock>& freeList,
                                                   uint32_t offset,
                                                   uint32_t count) {
        if (count == 0u) {
            return;
        }
        freeList.push_back(FreeRangeBlock{ offset, count });
        std::sort(freeList.begin(), freeList.end(), [](const FreeRangeBlock& a, const FreeRangeBlock& b) {
            return a.Offset < b.Offset;
        });
        size_t w = 0u;
        for (size_t i = 0u; i < freeList.size(); ++i) {
            if (w > 0u && freeList[w - 1u].Offset + freeList[w - 1u].Count == freeList[i].Offset) {
                freeList[w - 1u].Count += freeList[i].Count;
            } else {
                freeList[w++] = freeList[i];
            }
        }
        freeList.resize(w);
    }

    RHI::RHIStreamerDesc VirtualGeometryStreamer::MakeUploadStreamerDesc() const {
        RHI::RHIStreamerDesc streamerDesc{};
        streamerDesc.ConstantMemoryLocation = RHI::RHIMemoryLocation::HostUpload;
        streamerDesc.ConstantBufferSize = 64u * 1024u;
        streamerDesc.DynamicMemoryLocation = RHI::RHIMemoryLocation::HostUpload;
        streamerDesc.DynamicBufferUsage = RHI::RHIBufferUsage::ShaderResource;
        streamerDesc.QueuedFrameNum = m_Desc.ReadbackRingSlots;
        streamerDesc.HostDataCapacity = 256u * 1024u;
        return streamerDesc;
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
        m_Desc.MaxPageTableEntries = std::clamp(desc.MaxPageTableEntries, 64u, 262144u);
        m_Desc.MaxGroupResidencyBits = std::clamp(desc.MaxGroupResidencyBits, 64u, 4194304u);
        m_Desc.MaxFixupCommandsPerFrame = std::clamp(desc.MaxFixupCommandsPerFrame, 64u, 65536u);
        m_Desc.MaxCutEvaluationNodes = std::clamp(desc.MaxCutEvaluationNodes, 64u, 262144u);
        m_GroupMaskWordCount = (m_Desc.MaxGroupResidencyBits + 31u) / 32u;

        if (!m_PagePool.Init(m_Desc.PoolDesc)) {
            m_Diagnostic = "VG_STREAMER_INIT: FixedSlotPagePool init failed: " + m_PagePool.GetLastDiagnostic();
            Shutdown();
            return false;
        }

        if (!m_UploadStreamer.Init(device, MakeUploadStreamerDesc())) {
            m_Diagnostic = "VG_STREAMER_INIT: RHIStreamer init failed.";
            Shutdown();
            return false;
        }

        if (!CreatePipelinesAndBuffers()) {
            Shutdown();
            return false;
        }

        m_PageTableFreeRanges = { FreeRangeBlock{ 0u, m_Desc.MaxPageTableEntries } };
        m_GroupMaskFreeRanges = { FreeRangeBlock{ 0u, m_Desc.MaxGroupResidencyBits } };
        m_PendingPageTableUpdates.clear();
        m_PendingGroupBitUpdates.clear();
        m_CurrentFrameRetiredSlots.clear();

        m_AsyncOwner.Reset();
        m_AsyncSink = std::make_shared<AsyncDecodeSink>();
        m_ActiveReadbackSlot = 0u;
        m_LastRecordedReadbackSlot = UINT32_MAX;
        m_ActiveFixupSlot = 0u;
        m_LastRecordedFixupSlot = UINT32_MAX;
        m_ActiveCutSlot = 0u;
        m_LastRecordedCutSlot = UINT32_MAX;
        m_LastFrameIndex = 0u;
        m_FrameClock = 1ull;
        m_TablesNeedInitialClear = true;
        m_NextAssetID = 1u;
        m_NextAssetGeneration = 1u;
        m_DeviceEpoch = device.GetEpoch();
        m_DeviceResetCount = 0u;

        m_TotalPagesRequested = 0ull;
        m_TotalPagesUploaded = 0ull;
        m_TotalPagesActivated = 0ull;
        m_TotalPagesEvicted = 0ull;
        m_TotalDependencyHolds = 0ull;
        m_TotalFixupCommandsApplied = 0ull;
        m_TotalReadbackCompleted = 0ull;
        m_TotalOverflowDroppedRequests = 0ull;
        m_TotalUploadBackpressureFrames = 0ull;
        m_TotalAsyncCopySubmissions = 0ull;
        m_NextAsyncCopySlot = 0u;
        m_PagePoolNeedsShaderBarrier = false;
        m_EndedUploadStreamerThisFrame = false;
        m_AsyncCopyTokens = {};
        m_Initialized = true;
        m_Diagnostic.clear();
        if (!InitSceneMapBuffers()) {
            return false;
        }

        return true;
    }

    bool VirtualGeometryStreamer::CreatePipelinesAndBuffers() {
        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        const nri::RootConstantDesc reqPush{ 0u, sizeof(VGPageRequestPushConstants), cs };
        const nri::RootConstantDesc fixupPush{ 0u, sizeof(VGPageFixupPushConstants), cs };
        const nri::RootConstantDesc cutPush{ 0u, sizeof(VGStreamingCutPushConstants), cs };

        {
            nri::DescriptorRangeDesc range{
                0u, 4u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE
            };
            nri::DescriptorSetDesc set{ 2u, &range, 1u };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &reqPush;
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
            pl.rootConstants = &reqPush;
            pl.rootConstantNum = 1u;
            pl.descriptorSets = &set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = cs;
            if (!m_SyntheticLayout.Init(pl)) {
                m_Diagnostic = "VG_STREAMER_INIT: failed creating Synthetic pipeline layout.";
                return false;
            }
        }

        {
            std::array<nri::DescriptorRangeDesc, 2> ranges{};
            ranges[0] = { 0u, 2u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            ranges[1] = { 2u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc set{ 2u, ranges.data(), static_cast<uint32_t>(ranges.size()) };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &fixupPush;
            pl.rootConstantNum = 1u;
            pl.descriptorSets = &set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = cs;
            if (!m_FixupLayout.Init(pl)) {
                m_Diagnostic = "VG_STREAMER_INIT: failed creating Fixup pipeline layout.";
                return false;
            }
        }

        {
            std::array<nri::DescriptorRangeDesc, 2> ranges{};
            ranges[0] = { 0u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            ranges[1] = { 3u, 4u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc set{ 2u, ranges.data(), static_cast<uint32_t>(ranges.size()) };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &cutPush;
            pl.rootConstantNum = 1u;
            pl.descriptorSets = &set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = cs;
            if (!m_CutEvalLayout.Init(pl)) {
                m_Diagnostic = "VG_STREAMER_INIT: failed creating CutEval pipeline layout.";
                return false;
            }
        }

        const auto activeBackend = RHI::RHIDevice::Get().GetBackend();
        const bool canReuseCachedShaders =
            (m_CachedShaderBackend == activeBackend) &&
            m_ClearCS.IsValid() &&
            m_CompactCS.IsValid() &&
            m_SyntheticCS.IsValid() &&
            m_ClearTablesCS.IsValid() &&
            m_ApplyFixupsCS.IsValid() &&
            m_EvalCutCS.IsValid();

        if (!canReuseCachedShaders) {
            auto& compiler = RHI::RHIShaderCompiler::Get();
            if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
                m_Diagnostic = "VG_STREAMER_INIT: RHIShaderCompiler init failed.";
                return false;
            }
            const auto fmt = (activeBackend == RHI::RHIType::Vulkan)
                ? RHI::RHIShaderFormat::SPIRV
                : RHI::RHIShaderFormat::DXIL;

            auto compileFromSource = [&](const RHI::LoadedShaderSource& src,
                                         const char* entry,
                                         const char* macroName,
                                         RHI::RHIShaderBytecode& out) -> bool {
                RHI::RHIShaderCompileDesc cd{};
                cd.Source = src.Source;
                cd.SourcePath = src.VirtualPath;
                cd.IncludeDirs = src.IncludeDirs;
                cd.EntryPoint = entry;
                cd.Stage = RHI::RHIShaderStage::Compute;
                cd.Format = fmt;
                cd.ShaderModel = "6_0";
                cd.HLSLVersion = "2021";
                if (macroName && macroName[0] != '\0') {
                    cd.Macros = { { macroName, "1" } };
                }
                const auto res = compiler.Compile(cd);
                if (!res.Success) {
                    m_Diagnostic = std::string("VG_STREAMER_SHADER(") + entry + "): " + res.ErrorMessage;
                    return false;
                }
                out = res.Bytecode;
                if (!out.IsValid()) {
                    m_Diagnostic = std::string("VG_STREAMER_SHADER(") + entry + "): empty bytecode.";
                    return false;
                }
                return true;
            };

            RHI::LoadedShaderSource reqLoaded{};
            RHI::LoadedShaderSource fixupLoaded{};
            std::string loadErr;
            if (!RHI::RHIShaderLibrary::Get().LoadShader("VGPageRequestClear.hlsl", reqLoaded, &loadErr)) {
                m_Diagnostic = "VG_STREAMER_INIT: failed loading VGPageRequestClear.hlsl: " + loadErr;
                return false;
            }
            if (!RHI::RHIShaderLibrary::Get().LoadShader("VGPageFixupPatch.hlsl", fixupLoaded, &loadErr)) {
                m_Diagnostic = "VG_STREAMER_INIT: failed loading VGPageFixupPatch.hlsl: " + loadErr;
                return false;
            }

            if (!compileFromSource(reqLoaded, "CSClearPageRequests", nullptr, m_ClearCS) ||
                !compileFromSource(reqLoaded, "CSCompactPageRequests", nullptr, m_CompactCS) ||
                !compileFromSource(reqLoaded, "CSGenerateSyntheticPageRequests", "KITE_VG_SYNTHETIC_REQUESTS", m_SyntheticCS) ||
                !compileFromSource(fixupLoaded, "CSClearPageTables", nullptr, m_ClearTablesCS) ||
                !compileFromSource(fixupLoaded, "CSApplyPageFixups", nullptr, m_ApplyFixupsCS) ||
                !compileFromSource(fixupLoaded, "CSEvaluateStreamingCut", "KITE_VG_STREAMING_CUT_EVAL", m_EvalCutCS)) {
                return false;
            }
            m_CachedShaderBackend = activeBackend;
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
        m_ClearTablesPSO = createPSO(m_FixupLayout, m_ClearTablesCS);
        m_ApplyFixupsPSO = createPSO(m_FixupLayout, m_ApplyFixupsCS);
        m_EvalCutPSO = createPSO(m_CutEvalLayout, m_EvalCutCS);
        if (!m_ClearPSO || !m_CompactPSO || !m_SyntheticPSO ||
            !m_ClearTablesPSO || !m_ApplyFixupsPSO || !m_EvalCutPSO) {
            m_Diagnostic = "VG_STREAMER_INIT: failed creating PageRequest/Fixup compute PSOs.";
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
                m_Desc.DebugName + "_ReqHashPrios")) ||
            !m_PageTableBuf.Init(RHI::RHIBufferDesc::Structured(
                m_Desc.MaxPageTableEntries, sizeof(GPUPageTableEntry), true, RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_PageTable")) ||
            !m_GroupResidencyMaskBuf.Init(RHI::RHIBufferDesc::Structured(
                m_GroupMaskWordCount, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_GroupMask")) ||
            !m_CutOutputsBuf.Init(RHI::RHIBufferDesc::Structured(
                m_Desc.MaxCutEvaluationNodes, sizeof(GPUStreamingCutOutput), true, RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_CutOutputs")) ||
            !m_CutCountersBuf.Init(RHI::RHIBufferDesc::Structured(
                4u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_CutCounters"))) {
            m_Diagnostic = "VG_STREAMER_INIT: failed allocating GPU PageRequest/PageTable buffers.";
            return false;
        }

        const uint32_t ringN = m_Desc.ReadbackRingSlots;
        RHI::RHIDescriptorPoolDesc dpDesc{};
        dpDesc.MaxDescriptorSets = 1u + 3u * ringN;
        dpDesc.MaxStorageStructuredBuffers = 4u + 12u * ringN;
        dpDesc.MaxStructuredBuffers = 6u * ringN;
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

        const std::array<nri::Descriptor*, 4> reqUavs = {
            m_PageReqHeaderBuf.GetUAV(),
            m_PageReqRecordsBuf.GetUAV(),
            m_PageReqHashKeysBuf.GetUAV(),
            m_PageReqHashPrioritiesBuf.GetUAV()
        };
        if (!m_DescriptorPool.UpdateBufferRange(m_Space2Set, 0u, 0u, reqUavs)) {
            m_Diagnostic = "VG_STREAMER_INIT: failed updating space2 UAV descriptor set.";
            return false;
        }

        const uint64_t rbBytes = sizeof(GPUPageRequestHeader) +
            static_cast<uint64_t>(m_Desc.MaxPageRequestsPerFrame) * sizeof(GPUPageRequestRecord);
        const std::array<nri::Descriptor*, 2> fixupUavs = {
            m_PageTableBuf.GetUAV(),
            m_GroupResidencyMaskBuf.GetUAV()
        };
        const std::array<nri::Descriptor*, 4> cutUavs = {
            m_PageReqHashKeysBuf.GetUAV(),
            m_PageReqHashPrioritiesBuf.GetUAV(),
            m_CutOutputsBuf.GetUAV(),
            m_CutCountersBuf.GetUAV()
        };

        m_ReadbackRing.resize(ringN);
        for (uint32_t i = 0u; i < ringN; ++i) {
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

            if (!slot.FixupCommandsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxFixupCommandsPerFrame,
                    sizeof(GPUPageFixupCommand),
                    false,
                    RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_FixupCmds_" + std::to_string(i)))) {
                m_Diagnostic = "VG_STREAMER_INIT: failed allocating fixup command buffer.";
                return false;
            }

            if (!slot.CutNodesBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxCutEvaluationNodes,
                    sizeof(GPUStreamingNodeDesc),
                    false,
                    RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_CutNodes_" + std::to_string(i)))) {
                m_Diagnostic = "VG_STREAMER_INIT: failed allocating streaming cut node buffer.";
                return false;
            }

            slot.SyntheticSpace2Set = m_DescriptorPool.AllocateDescriptorSet(m_SyntheticLayout, 0u);
            slot.FixupSpace2Set = m_DescriptorPool.AllocateDescriptorSet(m_FixupLayout, 0u);
            slot.CutSpace2Set = m_DescriptorPool.AllocateDescriptorSet(m_CutEvalLayout, 0u);
            if (!slot.SyntheticSpace2Set || !slot.FixupSpace2Set || !slot.CutSpace2Set) {
                m_Diagnostic = "VG_STREAMER_INIT: failed allocating ring descriptor sets.";
                return false;
            }

            const std::array<nri::Descriptor*, 1> synthSrv = { slot.SyntheticInputBuffer.GetSRV() };
            const std::array<nri::Descriptor*, 1> fixupSrv = { slot.FixupCommandsBuffer.GetSRV() };
            const std::array<nri::Descriptor*, 3> cutSrvs = {
                m_PageTableBuf.GetSRV(),
                m_GroupResidencyMaskBuf.GetSRV(),
                slot.CutNodesBuffer.GetSRV()
            };

            if (!m_DescriptorPool.UpdateBufferRange(slot.SyntheticSpace2Set, 0u, 0u, reqUavs) ||
                !m_DescriptorPool.UpdateBufferRange(slot.SyntheticSpace2Set, 1u, 0u, synthSrv) ||
                !m_DescriptorPool.UpdateBufferRange(slot.FixupSpace2Set, 0u, 0u, fixupUavs) ||
                !m_DescriptorPool.UpdateBufferRange(slot.FixupSpace2Set, 1u, 0u, fixupSrv) ||
                !m_DescriptorPool.UpdateBufferRange(slot.CutSpace2Set, 0u, 0u, cutSrvs) ||
                !m_DescriptorPool.UpdateBufferRange(slot.CutSpace2Set, 1u, 0u, cutUavs)) {
                m_Diagnostic = "VG_STREAMER_INIT: failed updating ring descriptor sets.";
                return false;
            }
        }

        if (!InitSceneMapBuffers()) {
            return false;
        }

        return true;
    }

    void VirtualGeometryStreamer::ReleaseGPUResourcesOnly() {
        m_ReadbackRing.clear();
        m_Space2Set = nullptr;
        m_DescriptorPool.Shutdown();
        m_ClearPSO = nullptr;
        m_CompactPSO = nullptr;
        m_SyntheticPSO = nullptr;
        m_ClearTablesPSO = nullptr;
        m_ApplyFixupsPSO = nullptr;
        m_EvalCutPSO = nullptr;
        m_CutEvalLayout.Shutdown();
        m_FixupLayout.Shutdown();
        m_SyntheticLayout.Shutdown();
        m_ClearLayout.Shutdown();

        ReleaseSceneMapBuffers();
        m_CutCountersBuf.Shutdown();
        m_CutOutputsBuf.Shutdown();
        m_GroupResidencyMaskBuf.Shutdown();
        m_PageTableBuf.Shutdown();
        m_PageReqHashPrioritiesBuf.Shutdown();
        m_PageReqHashKeysBuf.Shutdown();
        m_PageReqRecordsBuf.Shutdown();
        m_PageReqHeaderBuf.Shutdown();

        for (auto& copyCmd : m_AsyncCopyCmds) {
            copyCmd.Shutdown();
        }
        m_AsyncCopyTokens = {};
        m_NextAsyncCopySlot = 0u;
        m_PagePoolNeedsShaderBarrier = false;
        m_EndedUploadStreamerThisFrame = false;

        m_UploadStreamer.Shutdown();
    }

    void VirtualGeometryStreamer::Shutdown() {
        m_AsyncOwner.Invalidate();
        if (JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
            JobSystem::WaitForAll();
        }

        m_CurrentFrameRetiredSlots.clear();
        m_PendingPageTableUpdates.clear();
        m_PendingGroupBitUpdates.clear();
        m_PageTableFreeRanges.clear();
        m_GroupMaskFreeRanges.clear();

        m_CurrentFrameUploads.clear();
        m_InFlightGPUUploads.clear();
        m_ReadyToUpload.clear();
        m_QueuedRequests.clear();
        m_Assets.clear();
        m_ClusterPageMapCPU.clear();
        m_GroupPageMapCPU.clear();
        m_ClusterMapFreeRanges.clear();
        m_GroupMapFreeRanges.clear();
        m_ClusterPageMapCapacity = 0u;
        m_GroupPageMapCapacity = 0u;
        m_InstanceStreamingCapacity = 0u;
        if (m_AsyncSink) {
            {
                std::lock_guard<std::mutex> lock(m_AsyncSink->Mutex);
                m_AsyncSink->CompletedPages.clear();
            }
            m_AsyncSink.reset();
        }

        ReleaseGPUResourcesOnly();
        m_ClearCS = {};
        m_CompactCS = {};
        m_SyntheticCS = {};
        m_ClearTablesCS = {};
        m_ApplyFixupsCS = {};
        m_EvalCutCS = {};
        m_CachedShaderBackend = RHI::RHIType::None;

        m_PagePool.Shutdown();
        m_DeviceEpoch = 0ull;
        m_DeviceResetCount = 0u;
        m_Initialized = false;
    }

    bool VirtualGeometryStreamer::EnsureDeviceEpoch() {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }
        const uint64_t currentEpoch = device.GetEpoch();
        if (m_Initialized && currentEpoch == m_DeviceEpoch && IsValid()) {
            return true;
        }
        if (!m_Initialized) {
            return false;
        }

        // Cancel and drain any in-flight async worker jobs before rebuilding GPU tables/slots.
        m_AsyncOwner.Invalidate();
        if (JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
            JobSystem::WaitForAll();
        }

        if (m_AsyncSink) {
            std::lock_guard<std::mutex> lock(m_AsyncSink->Mutex);
            m_AsyncSink->CompletedPages.clear();
        }
        m_CurrentFrameRetiredSlots.clear();
        m_PendingPageTableUpdates.clear();
        m_PendingGroupBitUpdates.clear();
        m_CurrentFrameUploads.clear();
        m_InFlightGPUUploads.clear();
        m_ReadyToUpload.clear();
        m_QueuedRequests.clear();

        ReleaseGPUResourcesOnly();

        if (!m_PagePool.EnsureDeviceEpoch()) {
            m_Diagnostic = "VG_STREAMER_DEVICE_RESET: FixedSlotPagePool rebuild failed: " + m_PagePool.GetLastDiagnostic();
            return false;
        }
        if (!m_UploadStreamer.Init(device, MakeUploadStreamerDesc())) {
            m_Diagnostic = "VG_STREAMER_DEVICE_RESET: RHIStreamer rebuild failed.";
            return false;
        }
        if (!CreatePipelinesAndBuffers()) {
            return false;
        }

        m_ActiveReadbackSlot = 0u;
        m_LastRecordedReadbackSlot = UINT32_MAX;
        m_ActiveFixupSlot = 0u;
        m_LastRecordedFixupSlot = UINT32_MAX;
        m_ActiveCutSlot = 0u;
        m_LastRecordedCutSlot = UINT32_MAX;
        m_TablesNeedInitialClear = true;
        m_AsyncOwner.Reset();

        if (m_DeviceEpoch != 0ull && m_DeviceEpoch != currentEpoch) {
            m_DeviceResetCount += 1u;
        }
        m_DeviceEpoch = currentEpoch;

        // Restore all registered assets in-place with original AssetIDs & GPU table ranges,
        // resetting page residency and re-queueing pinned Root Page(s) from retained CPU streams.
        std::vector<uint32_t> sortedAssetIDs;
        sortedAssetIDs.reserve(m_Assets.size());
        for (const auto& [id, asset] : m_Assets) {
            sortedAssetIDs.push_back(id);
        }
        std::sort(sortedAssetIDs.begin(), sortedAssetIDs.end());

        for (const uint32_t id : sortedAssetIDs) {
            auto& entry = m_Assets.at(id);
            entry.Generation = m_NextAssetGeneration++;
            const size_t pageCount = entry.PageStates.size();
            entry.PageStates.assign(pageCount, PageResidencyState::Missing);
            entry.PagePhysicalSlots.assign(pageCount, static_cast<uint16_t>(kVGInvalidPhysicalSlot));
            entry.PageLastTouchedClock.assign(pageCount, m_FrameClock);
            entry.PageActivatedClock.assign(pageCount, 0ull);
            entry.PagePriorityWeights.assign(pageCount, 1u);

            if (entry.Stream) {
                for (uint32_t r = 0u;
                     r < entry.Stream->Directory.RootPageCount &&
                     r < entry.Stream->RootPagePayloads.size() &&
                     r < pageCount;
                     ++r) {
                    entry.PageStates[r] = PageResidencyState::UploadQueued;
                    entry.PagePriorityWeights[r] = UINT32_MAX;
                    DecodedReadyPage rootReady{};
                    rootReady.AssetID = id;
                    rootReady.AssetGeneration = entry.Generation;
                    rootReady.PageIndex = r;
                    rootReady.PriorityScore = UINT32_MAX;
                    rootReady.IsRoot = true;
                    rootReady.Success = true;
                    rootReady.UncompressedPayload = entry.Stream->RootPagePayloads[r];
                    m_ReadyToUpload.push_back(std::move(rootReady));
                }
            }
        }

        SyncSceneMapBuffersAfterReset();
        m_Diagnostic = "VG_STREAMER_DEVICE_RESET: rebuilt streaming resources and requeued pinned root pages.";
        if (!InitSceneMapBuffers()) {
            return false;
        }

        return true;
    }

    bool VirtualGeometryStreamer::RegisterStreamingAsset(const std::filesystem::path& kitebinPath,
                                                         uint32_t& outAssetID,
                                                         std::string* outError) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RegisterStreamingAsset");
        outAssetID = 0u;
        if (m_Initialized && !EnsureDeviceEpoch()) {
            if (outError) *outError = m_Diagnostic.empty() ? "VirtualGeometryStreamer device epoch recovery failed" : m_Diagnostic;
            return false;
        }
        if (!IsValid()) {
            if (outError) *outError = "VirtualGeometryStreamer is not initialized";
            return false;
        }

        auto stream = std::make_shared<VirtualGeometryOpenedStream>();
        if (!VirtualGeometryPageBuilder::OpenStreamFromFile(kitebinPath, *stream, outError)) {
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
        entry.PageStates.assign(pageCount, PageResidencyState::Missing);
        entry.PagePhysicalSlots.assign(pageCount, static_cast<uint16_t>(kVGInvalidPhysicalSlot));
        entry.PageLastTouchedClock.assign(pageCount, m_FrameClock);
        entry.PageActivatedClock.assign(pageCount, 0ull);
        entry.PagePriorityWeights.assign(pageCount, 1u);
        entry.ReverseDependents.resize(pageCount);
        entry.OwnedUniqueGroups.resize(pageCount);

        // Precompute direct child dependents per page for safe leaf-first LRU eviction.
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

        // Precompute exact owned group bit indices per page using GroupPageMap.
        for (uint32_t gi = 0u; gi < stream->Directory.GroupPageMap.size(); ++gi) {
            const uint16_t ownerPage = stream->Directory.GroupPageMap[gi].ChildPageIndex;
            if (ownerPage < pageCount) {
                entry.OwnedUniqueGroups[ownerPage].push_back(gi);
            }
        }

        // Initialize GPU PageTable entries for this asset to missing.
        for (uint32_t p = 0u; p < pageCount; ++p) {
            const uint32_t globalIdx = entry.PageTableBase + p;
            m_PendingPageTableUpdates[globalIdx] = GPUPageFixupCommand{
                globalIdx,
                kVGInvalidPhysicalSlot,
                kVGInvalidGroupBitIndex,
                (assetID & 0xFFFFu) << 16u
            };
        }

        // Immediately queue pinned Root Page(s) for GPU upload.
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
        if (!InitSceneMapBuffers()) {
            return false;
        }

        return true;
    }

    bool VirtualGeometryStreamer::UnregisterStreamingAsset(uint32_t assetID,
                                                           RHI::RHICompletionToken inFlightToken) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::UnregisterStreamingAsset");
        auto it = m_Assets.find(assetID);
        if (it == m_Assets.end()) {
            return false;
        }

        for (uint32_t p = 0u; p < it->second.PageStates.size(); ++p) {
            EnqueuePageUninstallFixups(it->second, p);
            const uint16_t slot = it->second.PagePhysicalSlots[p];
            if (slot != kVGInvalidPhysicalSlot) {
                m_PagePool.RetireSlot(slot, inFlightToken);
            }
        }
        ReleaseFreeRange(m_PageTableFreeRanges, it->second.PageTableBase, it->second.PageTableCount);
        ReleaseFreeRange(m_GroupMaskFreeRanges, it->second.GroupBitBase, it->second.GroupBitCount);
        UnregisterAssetSceneMaps(it->second);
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

        m_QueuedRequests.erase(
            std::remove_if(m_QueuedRequests.begin(), m_QueuedRequests.end(),
                [assetID](const GPUPageRequestRecord& r) { return r.AssetRuntimeID == assetID; }),
            m_QueuedRequests.end());

        if (!InitSceneMapBuffers()) {
            return false;
        }

        return true;
    }
} // namespace Kite
