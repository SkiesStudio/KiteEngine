#include "VisibilityBufferPassInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;


    bool VisibilityBufferPass::InitSlots() {
        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.MinSlots = m_Desc.FrameSlotCount;
        ringDesc.MaxSlots = m_Desc.FrameSlotCount;
        ringDesc.PoolDesc = RHI::RHIDescriptorPoolDesc::Tier2Bindless(
            7u * (m_Space9Budget.MaxTextures2D + m_Space9Budget.MaxTexturesCube) + 256u,
            192u);
        ringDesc.PoolDesc.MaxStorageTextures = 64u;
        ringDesc.PoolDesc.MaxStructuredBuffers = 1024u;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 48u;
        ringDesc.PoolDesc.MaxSamplers = std::max(192u, 7u * m_Space9Budget.MaxSamplers + 16u);
        ringDesc.DebugName = m_Desc.DebugName + "_DescRing";
        if (!m_DescriptorRing.Init(ringDesc)) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed initializing descriptor ring.";
            return false;
        }

        m_Slots.resize(m_DescriptorRing.GetSlotCount());
        const uint32_t recCap = m_Desc.MaxDrawRecords;
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!m_DescriptorRing.EnsureIdleSlot(i > 0u)) return false;
            auto* pool = m_DescriptorRing.GetActivePool();
            if (!pool) return false;
            auto& s = m_Slots[m_DescriptorRing.GetActiveSlotIndex()];
            if (!s.DrawRecordsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    recCap, sizeof(VisDrawRecord), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_DrawRecords_" + std::to_string(i))) ||
                !s.MeshClustersBuffer.Init(RHI::RHIBufferDesc::Structured(
                    recCap, sizeof(GPUSelectedCluster), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_MeshClusters_" + std::to_string(i))) ||
                !s.RasterCameraCB.Init(RHI::RHIBufferDesc::Constant(
                    256u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_RasterCamCB_" + std::to_string(i))) ||
                !s.WindCB.Init(RHI::RHIBufferDesc::Constant(
                    (sizeof(RenderWindEnvironment) + 255u) & ~255u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_WindCB_" + std::to_string(i))) ||
                !s.ResolveCB.Init(RHI::RHIBufferDesc::Constant(
                    512u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_ResolveCB_" + std::to_string(i))) ||
                !s.DeferredLightCB.Init(RHI::RHIBufferDesc::Constant(
                    512u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_DeferredLightCB_" + std::to_string(i))) ||
                !s.WaveTelemetryBuffer.Init(RHI::RHIBufferDesc::Structured(
                    4u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_WaveTelemetry_" + std::to_string(i))) ||
                !s.Stage1ExtractCB.Init(RHI::RHIBufferDesc::Constant(
                    256u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_Stage1ExtractCB_" + std::to_string(i)))) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating per-slot buffers.";
                return false;
            }
            {
                std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
                if (!s.WindCB.UpdateData(paddedWind.data(), paddedWind.size())) {
                    m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed initializing WindCB.";
                    return false;
                }
            }
            s.RasterSpace8Set = pool->AllocateDescriptorSet(m_RasterLayout, 0u);
            if (m_CutoutRasterLayout.IsValid()) {
                s.CutoutRasterSpace8Set = pool->AllocateDescriptorSet(m_CutoutRasterLayout, 0u);
                s.CutoutRasterSpace9Set = pool->AllocateDescriptorSet(m_CutoutRasterLayout, 1u);
                if (!s.CutoutRasterSpace8Set || !s.CutoutRasterSpace9Set) {
                    m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating cutout raster descriptor sets.";
                    return false;
                }
            }
            if (m_MeshRasterLayout.IsValid()) {
                s.MeshRasterSpace8Set = pool->AllocateDescriptorSet(m_MeshRasterLayout, 0u);
                for (auto& varSet : s.MeshRasterIndirectSpace8Sets) {
                    varSet = pool->AllocateDescriptorSet(m_MeshRasterLayout, 0u);
                    if (!varSet) {
                        m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating mesh indirect descriptor sets.";
                        return false;
                    }
                }
                if (m_CutoutMeshRasterLayout.IsValid()) {
                    s.CutoutMeshRasterSpace9Set = pool->AllocateDescriptorSet(m_CutoutMeshRasterLayout, 1u);
                    for (auto& varSet : s.CutoutMeshRasterIndirectSpace8Sets) {
                        varSet = pool->AllocateDescriptorSet(m_CutoutMeshRasterLayout, 0u);
                        if (!varSet || !s.CutoutMeshRasterSpace9Set) {
                            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating cutout mesh indirect descriptor sets.";
                            return false;
                        }
                    }
                    for (auto& wpoSet : s.WPOMeshRasterIndirectSpace8Sets) {
                        wpoSet = pool->AllocateDescriptorSet(m_CutoutMeshRasterLayout, 0u);
                        if (!wpoSet) {
                            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating WPO mesh indirect descriptor sets.";
                            return false;
                        }
                    }
                }
            }
            s.MatEvalSpace2Set = pool->AllocateDescriptorSet(m_MatEvalLayout, 0u);
            s.MatEvalSpace4Set = pool->AllocateDescriptorSet(m_MatEvalLayout, 1u);
            s.MatEvalSpace8Set = pool->AllocateDescriptorSet(m_MatEvalLayout, 2u);
            s.MatEvalSpace9Set = pool->AllocateDescriptorSet(m_MatEvalLayout, 3u);
            s.DeferredLightSpace2Set = pool->AllocateDescriptorSet(m_DeferredLightLayout, 0u);
            s.DeferredLightSpace3Set = pool->AllocateDescriptorSet(m_DeferredLightLayout, 1u);
            s.DeferredLightSpace4Set = pool->AllocateDescriptorSet(m_DeferredLightLayout, 2u);
            s.DeferredLightSpace5Set = pool->AllocateDescriptorSet(m_DeferredLightLayout, 3u);
            s.DeferredLightSpace8Set = pool->AllocateDescriptorSet(m_DeferredLightLayout, 4u);
            s.DeferredLightSpace9Set = pool->AllocateDescriptorSet(m_DeferredLightLayout, 5u);
            s.WaveClearSpace2Set = pool->AllocateDescriptorSet(m_WaveClearLayout, 0u);
            s.BinningSpace2Set = pool->AllocateDescriptorSet(m_BinningLayout, 0u);
            s.BinningSpace8Set = pool->AllocateDescriptorSet(m_BinningLayout, 1u);
            s.BinningSpace9Set = pool->AllocateDescriptorSet(m_BinningLayout, 2u);
            s.DeferredClassifySpace2Set = pool->AllocateDescriptorSet(m_DeferredTileClassifyLayout, 0u);
            s.DeferredClassifySpace8Set = pool->AllocateDescriptorSet(m_DeferredTileClassifyLayout, 1u);
            s.Stage1ExtractSpace8Set = pool->AllocateDescriptorSet(m_Stage1ExtractLayout, 0u);
            s.Stage1ExtractSpace2Set = pool->AllocateDescriptorSet(m_Stage1ExtractLayout, 1u);
            if (m_Stage1ExtractWPOLayout.IsValid()) {
                s.Stage1ExtractWPOSpace8Set = pool->AllocateDescriptorSet(m_Stage1ExtractWPOLayout, 0u);
                s.Stage1ExtractWPOSpace2Set = pool->AllocateDescriptorSet(m_Stage1ExtractWPOLayout, 1u);
                s.Stage1ExtractWPOSpace9Set = pool->AllocateDescriptorSet(m_Stage1ExtractWPOLayout, 2u);
            }
            if (!s.RasterSpace8Set ||
                !s.MatEvalSpace2Set || !s.MatEvalSpace4Set || !s.MatEvalSpace8Set || !s.MatEvalSpace9Set ||
                !s.DeferredLightSpace2Set ||
                !s.DeferredLightSpace3Set || !s.DeferredLightSpace4Set || !s.DeferredLightSpace5Set ||
                !s.DeferredLightSpace8Set || !s.DeferredLightSpace9Set ||
                !s.WaveClearSpace2Set || !s.BinningSpace2Set || !s.BinningSpace8Set || !s.BinningSpace9Set ||
                !s.DeferredClassifySpace2Set || !s.DeferredClassifySpace8Set ||
                !s.Stage1ExtractSpace8Set || !s.Stage1ExtractSpace2Set ||
                (m_Stage1ExtractWPOLayout.IsValid() &&
                 (!s.Stage1ExtractWPOSpace8Set || !s.Stage1ExtractWPOSpace2Set || !s.Stage1ExtractWPOSpace9Set))) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating per-slot descriptor sets.";
                return false;
            }
        }
        return true;
    }

    bool VisibilityBufferPass::EnsureDrawRecordCapacity(uint32_t requiredDrawRecords) {
        if (!IsValid()) return false;
        const uint32_t clampedRecs = std::clamp<uint32_t>(requiredDrawRecords, 1u, kVisBufferMaxDrawRecords);
        if (clampedRecs <= m_Desc.MaxDrawRecords) return true;

        RHI::RHIDevice::Get().WaitIdle();
        uint32_t nextCap = std::max(4096u, m_Desc.MaxDrawRecords);
        while (nextCap < clampedRecs && nextCap < kVisBufferMaxDrawRecords) {
            nextCap = std::min(nextCap * 2u, kVisBufferMaxDrawRecords);
        }
        nextCap = std::max(nextCap, clampedRecs);

        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            auto& s = m_Slots[i];
            if (!s.DrawRecordsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    nextCap, sizeof(VisDrawRecord), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_DrawRecords_" + std::to_string(i))) ||
                !s.MeshClustersBuffer.Init(RHI::RHIBufferDesc::Structured(
                    nextCap, sizeof(GPUSelectedCluster), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_MeshClusters_" + std::to_string(i)))) {
                m_Diagnostic = "VIS_BUFFER_PASS: failed resizing DrawRecords/MeshClusters buffers.";
                return false;
            }
        }
        m_Desc.MaxDrawRecords = nextCap;
        return true;
    }

    bool VisibilityBufferPass::IsTwoStageMaterialEvalAvailable() const {
        return IsValid() && m_MatEvalLayout.IsValid() && m_MatEvalPSO != nullptr;
    }

    bool VisibilityBufferPass::IsTwoStageResolveAvailable() const {
        return IsTwoStageMaterialEvalAvailable() && m_DeferredLightLayout.IsValid() && m_DeferredLightPSO != nullptr;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateMaterialGraphPipeline(uint64_t layoutHash,
                                                                          const RHI::RHIShaderBytecode& csBytecode) {
        if (!IsTwoStageMaterialEvalAvailable() || layoutHash == 0ull || !csBytecode.IsValid()) {
            return nullptr;
        }
        const uint64_t cacheKey = layoutHash ^ (static_cast<uint64_t>(csBytecode.Data.size()) * 0x9E3779B97F4A7C15ull);
        if (auto it = m_MatGraphPSOs.find(cacheKey); it != m_MatGraphPSOs.end()) {
            return it->second;
        }
        RHI::RHIComputePipelineDesc desc{};
        desc.Layout = &m_MatEvalLayout;
        desc.ComputeShader = csBytecode;
        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        if (pso) {
            m_MatGraphPSOs.emplace(cacheKey, pso);
        }
        return pso;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateStage1ExtractWPOPipeline(uint64_t layoutHash,
                                                                              const RHI::RHIShaderBytecode& csBytecode) {
        if (!IsStage1ExtractWPOAvailable() || layoutHash == 0ull || !csBytecode.IsValid()) {
            return nullptr;
        }
        const uint64_t cacheKey = layoutHash ^ (static_cast<uint64_t>(csBytecode.Data.size()) * 0x9E3779B97F4A7C15ull);
        if (auto it = m_Stage1ExtractWPOPSOs.find(cacheKey); it != m_Stage1ExtractWPOPSOs.end()) {
            return it->second;
        }
        RHI::RHIComputePipelineDesc desc{};
        desc.Layout = &m_Stage1ExtractWPOLayout;
        desc.ComputeShader = csBytecode;
        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        if (pso) {
            m_Stage1ExtractWPOPSOs.emplace(cacheKey, pso);
        }
        return pso;
    }

    uint32_t VisibilityBufferPass::GetSpecializedFamilyPipelineCount() const {
        uint32_t count = 0u;
        for (nri::Pipeline* p : m_BinnedMatEvalPSOs) {
            if (p != nullptr) {
                ++count;
            }
        }
        return count;
    }

    bool VisibilityBufferPass::EnsureWaveClearInitialized() {
        if (m_WaveClearAvailable && m_WaveClearPSO) {
            return true;
        }
        if (!m_WaveClearLayout.IsValid()) {
            m_BinningDiagnostic = "VIS_WAVE_CLEAR_INIT: wave clear pipeline layout unavailable.";
            return false;
        }
        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            m_BinningDiagnostic = "VIS_WAVE_CLEAR_INIT: shader compiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        RHI::RHIShaderCompileDesc cd{};
        cd.Source = kVisWaveClearShaderSource;
        cd.SourcePath = "VisWaveTelemetryClear.hlsl";
        cd.EntryPoint = "CSMain";
        cd.Stage = RHI::RHIShaderStage::Compute;
        cd.Format = fmt;
        cd.ShaderModel = "6_0";
        cd.HLSLVersion = "2021";
        const auto res = compiler.Compile(cd);
        if (!res.Success || !res.Bytecode.IsValid()) {
            m_BinningDiagnostic = "VIS_WAVE_CLEAR_SHADER: " + res.ErrorMessage;
            return false;
        }
        m_WaveClearCS = res.Bytecode;

        RHI::RHIComputePipelineDesc cp{};
        cp.Layout = &m_WaveClearLayout;
        cp.ComputeShader = m_WaveClearCS;
        m_WaveClearPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        m_WaveClearAvailable = (m_WaveClearPSO != nullptr);
        if (!m_WaveClearAvailable) {
            m_BinningDiagnostic = "VIS_WAVE_CLEAR_PSO: failed creating wave telemetry clear PSO.";
        }
        return m_WaveClearAvailable;
    }

    bool VisibilityBufferPass::EnsureBinningSlotBuffers(SlotResources& slot, size_t slotIndex, uint32_t minTileCapacity) {
        const uint32_t targetCap = std::max(1u, minTileCapacity);
        if (!slot.BinCB.IsValid()) {
            if (!slot.BinCB.Init(RHI::RHIBufferDesc::Constant(
                    256u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_BinCB_" + std::to_string(slotIndex)))) {
                m_BinningDiagnostic = "VIS_BINNING_INIT: failed creating BinCB.";
                return false;
            }
        }
        if (!slot.BinArgsBuffer.IsValid()) {
            RHI::RHIBufferDesc argsDesc = RHI::RHIBufferDesc::Structured(
                kVisBinTotalDispatchSlots, sizeof(VisBinDispatchArg), true,
                RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_BinArgs_" + std::to_string(slotIndex));
            argsDesc.Usage |= RHI::RHIBufferUsage::Argument;
            if (!slot.BinArgsBuffer.Init(argsDesc)) {
                m_BinningDiagnostic = "VIS_BINNING_INIT: failed creating BinArgsBuffer.";
                return false;
            }
        }
        if (!slot.BinTelemetryBuffer.IsValid()) {
            if (!slot.BinTelemetryBuffer.Init(RHI::RHIBufferDesc::Structured(
                    16u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_BinTelemetry_" + std::to_string(slotIndex)))) {
                m_BinningDiagnostic = "VIS_BINNING_INIT: failed creating BinTelemetryBuffer.";
                return false;
            }
        }
        if (!slot.BinTileListBuffer.IsValid() || slot.BinTileCapacity < targetCap) {
            slot.BinTileListBuffer.Shutdown();
            const uint32_t allocElems = kVisBinTotalDispatchSlots * targetCap;
            if (!slot.BinTileListBuffer.Init(RHI::RHIBufferDesc::Structured(
                    allocElems, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_BinTileList_" + std::to_string(slotIndex)))) {
                m_BinningDiagnostic = "VIS_BINNING_INIT: failed creating BinTileListBuffer.";
                return false;
            }
            slot.BinTileCapacity = targetCap;
        }
        return true;
    }

    bool VisibilityBufferPass::EnsureBinnedResolveInitialized() {
        if (m_BinningAvailable && m_BinClearPSO && m_BinClassifyPSO && m_BinFinalizePSO &&
            GetSpecializedFamilyPipelineCount() == kVisBinFamilyCount) {
            return true;
        }
        if (!m_BinningLayout.IsValid() || !m_MatEvalLayout.IsValid()) {
            m_BinningDiagnostic = "VIS_BINNING_INIT: pipeline layouts unavailable.";
            return false;
        }
        if (!EnsureWaveClearInitialized()) {
            return false;
        }

        const uint32_t initTileCap = std::max(64u, m_Desc.BinningTileCapacity);
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!EnsureBinningSlotBuffers(m_Slots[i], i, initTileCap)) {
                return false;
            }
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            m_BinningDiagnostic = "VIS_BINNING_INIT: shader compiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        const bool hasWaveOps = RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute;

        RHI::LoadedShaderSource binningLoaded;
        RHI::LoadedShaderSource matEvalLoaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisBufferBinning.hlsl", binningLoaded, &loadErr)) {
            m_BinningDiagnostic = "VIS_BINNING_LOAD: " + loadErr;
            return false;
        }
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisMaterialEvaluate.hlsl", matEvalLoaded, &loadErr)) {
            m_BinningDiagnostic = "VIS_MAT_EVAL_LOAD: " + loadErr;
            return false;
        }

        static_assert(kVisBinFamilyCount + 1u <= kVisBinMaxShaderPermutations,
                      "Resolve specialized permutations + generic PSO must fit within kVisBinMaxShaderPermutations");

        const std::string cubeCapacityStr = std::to_string(std::max(4u, m_Space9Budget.MaxTexturesCube));
        std::vector<RHI::RHIShaderCompileDesc> jobs;
        jobs.reserve(3u + kVisBinFamilyCount);

        auto pushBinJob = [&](const char* entry) {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = binningLoaded.Source;
            cd.SourcePath = binningLoaded.VirtualPath;
            cd.IncludeDirs = binningLoaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            jobs.push_back(std::move(cd));
        };
        pushBinJob("CSBinClear");
        pushBinJob("CSBinClassify");
        pushBinJob("CSBinFinalize");

        for (uint32_t fam = 0u; fam < kVisBinFamilyCount; ++fam) {
            RHI::RHIShaderCompileDesc meCd{};
            meCd.Source = matEvalLoaded.Source;
            meCd.SourcePath = matEvalLoaded.VirtualPath;
            meCd.IncludeDirs = matEvalLoaded.IncludeDirs;
            meCd.EntryPoint = "CSMain";
            meCd.Stage = RHI::RHIShaderStage::Compute;
            meCd.Format = fmt;
            meCd.ShaderModel = "6_0";
            meCd.HLSLVersion = "2021";
            meCd.Macros.push_back({ "KITE_BINDLESS_CUBE_CAPACITY", cubeCapacityStr });
            meCd.Macros.push_back({ "KITE_VIS_WAVE_FAST_PATH", hasWaveOps ? "1" : "0" });
            meCd.Macros.push_back({ "KITE_VIS_FIXED_FAMILY", std::to_string(fam) });
            jobs.push_back(std::move(meCd));
        }

        std::vector<RHI::RHIShaderCompileResult> results(jobs.size());
        const bool useParallel = jobs.size() > 1 &&
                                 JobSystem::IsInitialized() &&
                                 JobSystem::IsValidSchedulerContext() &&
                                 JobSystem::GetTotalThreadCount() > 1;
        if (useParallel) {
            JobSystem::ParallelFor(static_cast<u32>(jobs.size()), [&](u32 i) {
                results[i] = compiler.Compile(jobs[i]);
            }, 1u);
        } else {
            for (size_t i = 0; i < jobs.size(); ++i) {
                results[i] = compiler.Compile(jobs[i]);
            }
        }

        for (size_t idx = 0; idx < 3u; ++idx) {
            if (!results[idx].Success || !results[idx].Bytecode.IsValid()) {
                m_BinningDiagnostic = "VIS_BINNING_SHADER(" + jobs[idx].EntryPoint + "): " + results[idx].ErrorMessage;
                return false;
            }
        }
        m_BinClearCS = std::move(results[0].Bytecode);
        m_BinClassifyCS = std::move(results[1].Bytecode);
        m_BinFinalizeCS = std::move(results[2].Bytecode);

        auto makeBinPSO = [&](const RHI::RHIShaderBytecode& cs) -> nri::Pipeline* {
            RHI::RHIComputePipelineDesc cp{};
            cp.Layout = &m_BinningLayout;
            cp.ComputeShader = cs;
            return RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        };
        m_BinClearPSO = makeBinPSO(m_BinClearCS);
        m_BinClassifyPSO = makeBinPSO(m_BinClassifyCS);
        m_BinFinalizePSO = makeBinPSO(m_BinFinalizeCS);
        if (!m_BinClearPSO || !m_BinClassifyPSO || !m_BinFinalizePSO) {
            m_BinningDiagnostic = "VIS_BINNING_PSO: failed creating binning compute pipelines.";
            return false;
        }

        for (uint32_t fam = 0u; fam < kVisBinFamilyCount; ++fam) {
            const size_t matEvalIdx = 3u + fam;

            if (!results[matEvalIdx].Success || !results[matEvalIdx].Bytecode.IsValid()) {
                m_BinningDiagnostic = "VIS_BINNED_MAT_EVAL_SHADER(fam=" + std::to_string(fam) + "): " + results[matEvalIdx].ErrorMessage;
                return false;
            }
            m_BinnedMatEvalCS[fam] = std::move(results[matEvalIdx].Bytecode);
            RHI::RHIComputePipelineDesc meCp{};
            meCp.Layout = &m_MatEvalLayout;
            meCp.ComputeShader = m_BinnedMatEvalCS[fam];
            m_BinnedMatEvalPSOs[fam] = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(meCp);
            if (!m_BinnedMatEvalPSOs[fam]) {
                m_BinningDiagnostic = "VIS_BINNED_MAT_EVAL_PSO(fam=" + std::to_string(fam) + "): pipeline creation failed.";
                return false;
            }
        }

        m_BinningAvailable = true;
        m_BinningDiagnostic.clear();
        return true;
    }

    bool VisibilityBufferPass::EnsureDeferredBinSlotBuffers(SlotResources& slot, size_t slotIndex, uint32_t minTileCapacity) {
        const uint32_t targetCap = std::max(1u, minTileCapacity);
        if (!slot.DeferredBinCB.IsValid()) {
            if (!slot.DeferredBinCB.Init(RHI::RHIBufferDesc::Constant(
                    256u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_DefBinCB_" + std::to_string(slotIndex)))) {
                m_DeferredBinningDiagnostic = "VIS_DEFERRED_BIN_INIT: failed creating DeferredBinCB.";
                return false;
            }
        }
        if (!slot.DeferredBinArgsBuffer.IsValid()) {
            RHI::RHIBufferDesc argsDesc = RHI::RHIBufferDesc::Structured(
                kVisDeferredBinTotalSlots, sizeof(VisBinDispatchArg), true,
                RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_DefBinArgs_" + std::to_string(slotIndex));
            argsDesc.Usage |= RHI::RHIBufferUsage::Argument;
            if (!slot.DeferredBinArgsBuffer.Init(argsDesc)) {
                m_DeferredBinningDiagnostic = "VIS_DEFERRED_BIN_INIT: failed creating DeferredBinArgsBuffer.";
                return false;
            }
        }
        if (!slot.DeferredBinTelemetryBuffer.IsValid()) {
            if (!slot.DeferredBinTelemetryBuffer.Init(RHI::RHIBufferDesc::Structured(
                    8u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_DefBinTelemetry_" + std::to_string(slotIndex)))) {
                m_DeferredBinningDiagnostic = "VIS_DEFERRED_BIN_INIT: failed creating DeferredBinTelemetryBuffer.";
                return false;
            }
        }
        if (!slot.DeferredBinTelemetryReadback.IsValid()) {
            RHI::RHIBufferDesc rbDesc{};
            rbDesc.Size = sizeof(VisDeferredTileTelemetry);
            rbDesc.Usage = RHI::RHIBufferUsage::None;
            rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = m_Desc.DebugName + "_DefBinTelemetryRB_" + std::to_string(slotIndex);
            if (!slot.DeferredBinTelemetryReadback.Init(rbDesc)) {
                m_DeferredBinningDiagnostic = "VIS_DEFERRED_BIN_INIT: failed creating DeferredBinTelemetryReadback.";
                return false;
            }
            slot.HasPendingDeferredTelemetryCopy = false;
        }
        if (!slot.DeferredBinTileListBuffer.IsValid() || slot.DeferredBinTileCapacity < targetCap) {
            slot.DeferredBinTileListBuffer.Shutdown();
            const uint32_t allocElems = kVisDeferredBinTotalSlots * targetCap;
            if (!slot.DeferredBinTileListBuffer.Init(RHI::RHIBufferDesc::Structured(
                    allocElems, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_DefBinTileList_" + std::to_string(slotIndex)))) {
                m_DeferredBinningDiagnostic = "VIS_DEFERRED_BIN_INIT: failed creating DeferredBinTileListBuffer.";
                return false;
            }
            slot.DeferredBinTileCapacity = targetCap;
        }
        return true;
    }

    bool VisibilityBufferPass::EnsureDeferredTileBinningInitialized() {
        if (m_DeferredBinningAvailable && m_DefBinClearPSO && m_DefBinClassifyPSO && m_DefBinFinalizePSO) {
            return true;
        }
        if (!m_DeferredTileClassifyLayout.IsValid() || !m_DeferredLightLayout.IsValid()) {
            m_DeferredBinningDiagnostic = "VIS_DEFERRED_BIN_INIT: pipeline layouts unavailable.";
            return false;
        }

        const uint32_t initTileCap = std::max(64u, m_Desc.BinningTileCapacity);
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!EnsureDeferredBinSlotBuffers(m_Slots[i], i, initTileCap)) {
                return false;
            }
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            m_DeferredBinningDiagnostic = "VIS_DEFERRED_BIN_INIT: shader compiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        const bool hasWaveOps = RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute;

        RHI::LoadedShaderSource classifyLoaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisDeferredTileClassify.hlsl", classifyLoaded, &loadErr)) {
            m_DeferredBinningDiagnostic = "VIS_DEFERRED_CLASSIFY_LOAD: " + loadErr;
            return false;
        }

        const std::array<const char*, 3> entries = { "CSDefBinClear", "CSDefBinClassify", "CSDefBinFinalize" };
        std::vector<RHI::RHIShaderCompileDesc> jobs(3u);
        for (size_t i = 0u; i < 3u; ++i) {
            jobs[i].Source = classifyLoaded.Source;
            jobs[i].SourcePath = classifyLoaded.VirtualPath;
            jobs[i].IncludeDirs = classifyLoaded.IncludeDirs;
            jobs[i].EntryPoint = entries[i];
            jobs[i].Stage = RHI::RHIShaderStage::Compute;
            jobs[i].Format = fmt;
            jobs[i].ShaderModel = "6_0";
            jobs[i].HLSLVersion = "2021";
            jobs[i].Macros.push_back({ "KITE_VIS_WAVE_FAST_PATH", hasWaveOps ? "1" : "0" });
        }

        std::vector<RHI::RHIShaderCompileResult> results(jobs.size());
        const bool useParallel = JobSystem::IsInitialized() &&
                                 JobSystem::IsValidSchedulerContext() &&
                                 JobSystem::GetTotalThreadCount() > 1;
        if (useParallel) {
            JobSystem::ParallelFor(static_cast<u32>(jobs.size()), [&](u32 i) {
                results[i] = compiler.Compile(jobs[i]);
            }, 1u);
        } else {
            for (size_t i = 0u; i < jobs.size(); ++i) {
                results[i] = compiler.Compile(jobs[i]);
            }
        }

        for (size_t i = 0u; i < 3u; ++i) {
            if (!results[i].Success || !results[i].Bytecode.IsValid()) {
                m_DeferredBinningDiagnostic = "VIS_DEFERRED_CLASSIFY_SHADER(" + std::string(entries[i]) + "): " + results[i].ErrorMessage;
                return false;
            }
        }
        m_DefBinClearCS = std::move(results[0].Bytecode);
        m_DefBinClassifyCS = std::move(results[1].Bytecode);
        m_DefBinFinalizeCS = std::move(results[2].Bytecode);

        auto makePSO = [&](const RHI::RHIShaderBytecode& cs) -> nri::Pipeline* {
            RHI::RHIComputePipelineDesc cp{};
            cp.Layout = &m_DeferredTileClassifyLayout;
            cp.ComputeShader = cs;
            return RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        };
        m_DefBinClearPSO = makePSO(m_DefBinClearCS);
        m_DefBinClassifyPSO = makePSO(m_DefBinClassifyCS);
        m_DefBinFinalizePSO = makePSO(m_DefBinFinalizeCS);
        if (!m_DefBinClearPSO || !m_DefBinClassifyPSO || !m_DefBinFinalizePSO) {
            m_DeferredBinningDiagnostic = "VIS_DEFERRED_CLASSIFY_PSO: failed creating deferred tile classify compute pipelines.";
            return false;
        }

        m_DeferredBinningAvailable = true;
        m_DeferredBinningDiagnostic.clear();
        return true;
    }

    bool VisibilityBufferPass::BeginFrame() {
        if (!IsValid()) return false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources() || device.GetEpoch() != m_DeviceEpoch) {
            m_Diagnostic = "VIS_BUFFER_BEGIN_FRAME: device unavailable or epoch changed.";
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(true)) {
            m_Diagnostic = "VIS_BUFFER_BEGIN_FRAME: descriptor ring EnsureIdleSlot failed.";
            return false;
        }
        m_ActiveSlot = m_DescriptorRing.GetActiveSlotIndex();
        if (m_ActiveSlot < m_Slots.size()) {
            auto& activeSlot = m_Slots[m_ActiveSlot];
            activeSlot.CutoutRasterSpace9Populated = false;
            activeSlot.CutoutMeshRasterSpace9Populated = false;
            if (activeSlot.HasPendingDeferredTelemetryCopy && activeSlot.DeferredBinTelemetryReadback.IsValid()) {
                if (const void* mapped = activeSlot.DeferredBinTelemetryReadback.Map()) {
                    std::memcpy(&m_LastResolvedDeferredTileTelemetry, mapped, sizeof(VisDeferredTileTelemetry));
                    activeSlot.DeferredBinTelemetryReadback.Unmap();
                    m_HasResolvedDeferredTileTelemetry = true;
                }
                activeSlot.HasPendingDeferredTelemetryCopy = false;
            }
        }
        m_PreparedFrame = true;
        m_PreparedBinning = false;
        m_PreparedDeferredBinning = false;
        m_ActiveTimeParams = glm::vec4(0.0f);
        return m_ActiveSlot < m_Slots.size();
    }

    bool VisibilityBufferPass::SetWindEnvironment(const RenderWindEnvironment& wind) {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.WindCB.IsValid()) {
            return false;
        }
        std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
        std::memcpy(paddedWind.data(), &wind, sizeof(RenderWindEnvironment));
        return slot.WindCB.UpdateData(paddedWind.data(), paddedWind.size());
    }

    bool VisibilityBufferPass::PrepareDrawData(const glm::mat4& viewProjection,
                                               const glm::vec3& cameraPos,
                                               std::span<const VisDrawRecord> records,
                                               const RHI::RHIBuffer* instancesBuffer) {
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (records.size() > m_Desc.MaxDrawRecords || !instancesBuffer || !instancesBuffer->IsValid()) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: invalid instances buffer or draw record count overflow.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        VisRasterCameraCB camCB{};
        camCB.ViewProjection = viewProjection;
        camCB.CameraPos = glm::vec4(cameraPos, 1.0f);
        camCB.TimeParams = m_ActiveTimeParams;
        if (!slot.RasterCameraCB.UpdateData(&camCB, sizeof(camCB))) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating RasterCameraCB.";
            return false;
        }
        if (!records.empty()) {
            if (!slot.DrawRecordsBuffer.UpdateData(records.data(), records.size() * sizeof(VisDrawRecord))) {
                m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating DrawRecordsBuffer.";
                return false;
            }
        }
        const std::array<nri::Descriptor*, 2> space8SRVs = {
            instancesBuffer->GetSRV(),
            slot.DrawRecordsBuffer.GetSRV()
        };
        if (!pool->UpdateBufferRange(slot.RasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating RasterSpace8Set.";
            return false;
        }
        if (slot.CutoutRasterSpace8Set &&
            !pool->UpdateBufferRange(slot.CutoutRasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating CutoutRasterSpace8Set.";
            return false;
        }
        m_PreparedRecordCount = static_cast<uint32_t>(records.size());
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveDrawRecordsLease = slot.DrawRecordsBuffer.AcquireLease();
        m_ActiveInstancesSRV = instancesBuffer->GetSRV();
        return true;
    }

    bool VisibilityBufferPass::PrepareIndirectDrawData(const glm::mat4& viewProjection,
                                                       const glm::vec3& cameraPos,
                                                       const RHI::RHIBuffer* instancesBuffer,
                                                       const RHI::RHIBuffer* gpuDrawRecordsBuffer,
                                                       const glm::vec4& timeParams) {
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (!instancesBuffer || !instancesBuffer->IsValid() ||
            !gpuDrawRecordsBuffer || !gpuDrawRecordsBuffer->IsValid()) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: invalid instances or GPU draw records buffer.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        m_ActiveTimeParams = timeParams;
        VisRasterCameraCB camCB{};
        camCB.ViewProjection = viewProjection;
        camCB.CameraPos = glm::vec4(cameraPos, 1.0f);
        camCB.TimeParams = timeParams;
        if (!slot.RasterCameraCB.UpdateData(&camCB, sizeof(camCB))) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: failed updating RasterCameraCB.";
            return false;
        }
        const std::array<nri::Descriptor*, 2> space8SRVs = {
            instancesBuffer->GetSRV(),
            gpuDrawRecordsBuffer->GetSRV()
        };
        if (!pool->UpdateBufferRange(slot.RasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: failed updating RasterSpace8Set.";
            return false;
        }
        if (slot.CutoutRasterSpace8Set &&
            !pool->UpdateBufferRange(slot.CutoutRasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: failed updating CutoutRasterSpace8Set.";
            return false;
        }
        m_PreparedRecordCount = m_Desc.MaxDrawRecords;
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveDrawRecordsLease = gpuDrawRecordsBuffer->AcquireLease();
        m_ActiveInstancesSRV = instancesBuffer->GetSRV();
        return true;
    }

} // namespace Kite
