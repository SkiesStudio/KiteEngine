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

        struct VGPageFixupPushConstants {
            uint32_t CommandOffset = 0u;
            uint32_t CommandCount = 0u;
            uint32_t MaxPageTableEntries = kVGDefaultMaxPageTableEntries;
            uint32_t MaxGroupMaskWords = (kVGDefaultMaxGroupResidencyBits + 31u) / 32u;
        };
        static_assert(sizeof(VGPageFixupPushConstants) == 16,
                      "VGPageFixupPushConstants must be 16 bytes");

        struct VGStreamingCutPushConstants {
            uint32_t NodeCount = 0u;
            uint32_t PageTableBase = 0u;
            uint32_t HashMask = 0u;
            uint32_t MaxOutputs = 0u;
            float ErrorThreshold = 1.0f;
            uint32_t ClearOutputsOnly = 0u;
            uint32_t Pad0 = 0u;
            uint32_t Pad1 = 0u;
        };
        static_assert(sizeof(VGStreamingCutPushConstants) == 32,
                      "VGStreamingCutPushConstants must be 32 bytes");

        uint32_t NextPowerOfTwo(uint32_t v) {
            if (v <= 1u) return 1u;
            return std::bit_ceil(v);
        }
    } // namespace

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
        m_Initialized = true;
        m_Diagnostic.clear();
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

        const std::vector<nri::Descriptor*> reqUavs = {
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
        const std::vector<nri::Descriptor*> fixupUavs = {
            m_PageTableBuf.GetUAV(),
            m_GroupResidencyMaskBuf.GetUAV()
        };
        const std::vector<nri::Descriptor*> cutUavs = {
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

            const std::vector<nri::Descriptor*> synthSrv = { slot.SyntheticInputBuffer.GetSRV() };
            const std::vector<nri::Descriptor*> fixupSrv = { slot.FixupCommandsBuffer.GetSRV() };
            const std::vector<nri::Descriptor*> cutSrvs = {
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

        m_CutCountersBuf.Shutdown();
        m_CutOutputsBuf.Shutdown();
        m_GroupResidencyMaskBuf.Shutdown();
        m_PageTableBuf.Shutdown();
        m_PageReqHashPrioritiesBuf.Shutdown();
        m_PageReqHashKeysBuf.Shutdown();
        m_PageReqRecordsBuf.Shutdown();
        m_PageReqHeaderBuf.Shutdown();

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

        m_Diagnostic = "VG_STREAMER_DEVICE_RESET: rebuilt streaming resources and requeued pinned root pages.";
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

        for (uint32_t p = 0u; p < it->second.PageStates.size(); ++p) {
            EnqueuePageUninstallFixups(it->second, p);
            const uint16_t slot = it->second.PagePhysicalSlots[p];
            if (slot != kVGInvalidPhysicalSlot) {
                m_PagePool.RetireSlot(slot, inFlightToken);
            }
        }
        ReleaseFreeRange(m_PageTableFreeRanges, it->second.PageTableBase, it->second.PageTableCount);
        ReleaseFreeRange(m_GroupMaskFreeRanges, it->second.GroupBitBase, it->second.GroupBitCount);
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

        return true;
    }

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
            return false;
        }
        if (!IsValid() || !cmd.IsRecording()) {
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        device.PollCompletedSubmissions();
        m_PagePool.ReclaimCompletedSlots();

        // 1. Move completed GPU copy batches into UploadedWaitingDeps and stamp physical slots.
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

        // 2. Activate UploadedWaitingDeps pages whose topological dependencies are all Resident.
        PromoteReadyDependentPages();

        // 3. Stage ready uploads (with weighted LRU eviction when FixedSlotPagePool is full).
        if (!m_ReadyToUpload.empty() && m_UploadStreamer.CanEndFrameAsync()) {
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
                cmd.TransitionBuffer(
                    m_PagePool.GetBuffer()->GetNative(),
                    RHI::RHIAccess::CopyDest,
                    RHI::RHIAccess::ShaderResourceRead,
                    RHI::RHIPipelineStage::Copy,
                    RHI::RHIPipelineStage::AllShaders);
            }
        } else if (!m_ReadyToUpload.empty() && !m_UploadStreamer.CanEndFrameAsync()) {
            m_TotalUploadBackpressureFrames += 1ull;
        }

        // 4. Flush initial GPU table clear and coalesced PageTable/GroupResidencyMask fixup patches.
        return RecordApplyPageFixups(cmd);
    }

    bool VirtualGeometryStreamer::RecordApplyPageFixups(RHI::RHICommandBuffer& cmd) {
        KITE_PROFILE_SCOPE("VirtualGeometryStreamer::RecordApplyPageFixups");
        if (m_Initialized && !EnsureDeviceEpoch()) {
            return false;
        }
        if (!IsValid() || !cmd.IsRecording()) {
            return false;
        }

        if (!m_TablesNeedInitialClear &&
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
        const bool canApplyFixupBatch =
            (!m_PendingPageTableUpdates.empty() || !m_PendingGroupBitUpdates.empty()) &&
            !slot.PendingFixup &&
            (m_LastRecordedFixupSlot != m_ActiveFixupSlot);

        if (!m_TablesNeedInitialClear && !canApplyFixupBatch) {
            return cmd.IsRecording();
        }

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
                cmd.TransitionBuffer(
                    slot.FixupCommandsBuffer.GetNative(),
                    RHI::RHIAccess::HostWrite,
                    RHI::RHIAccess::ShaderResourceRead,
                    RHI::RHIPipelineStage::Host,
                    RHI::RHIPipelineStage::ComputeShader);
            }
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

        if (!batch.empty()) {
            const uint32_t count = static_cast<uint32_t>(batch.size());
            const VGPageFixupPushConstants fixupPush{
                0u,
                count,
                m_Desc.MaxPageTableEntries,
                m_GroupMaskWordCount
            };
            cmd.SetPipeline(m_ApplyFixupsPSO);
            cmd.SetRootConstants(0u, &fixupPush, sizeof(fixupPush), nri::BindPoint::COMPUTE);
            cmd.Dispatch((count + 63u) / 64u, 1u, 1u);

            m_LastRecordedFixupSlot = m_ActiveFixupSlot;
            m_TotalFixupCommandsApplied += count;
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
        return cmd.IsRecording();
    }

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

        if (!m_UploadStreamer.EndFrameAsync(frameToken)) {
            m_TotalUploadBackpressureFrames += 1ull;
        }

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

} // namespace Kite
