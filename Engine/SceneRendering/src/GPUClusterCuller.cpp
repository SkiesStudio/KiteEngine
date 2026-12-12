#include "GPUClusterCullerInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;


    ConservativeHiZPyramid::~ConservativeHiZPyramid() {
        Shutdown();
    }

    void ConservativeHiZPyramid::Shutdown() {
        for (auto& bank : m_Banks) {
            for (auto& lvl : bank.Levels) lvl.Shutdown();
        }
        m_FailOpenOneTex.Shutdown();
        m_Width = 0u;
        m_Height = 0u;
        m_LevelCount = 0u;
        m_ViewID = 0ull;
        m_TargetGeneration = 0ull;
        m_DeviceEpoch = 0ull;
        m_HistoryValid = false;
        m_Initialized = false;
    }

    void ConservativeHiZPyramid::InvalidateHistory() {
        m_HistoryValid = false;
    }

    bool ConservativeHiZPyramid::EnsureResolution(uint32_t width, uint32_t height, uint64_t viewID, uint64_t targetGeneration) {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources() || width == 0u || height == 0u) return false;
        const uint64_t epoch = device.GetEpoch();

        const bool sameSize = m_Initialized && m_Width == width && m_Height == height && m_DeviceEpoch == epoch;
        if (!sameSize) {
            Shutdown();
            const uint32_t levels = std::clamp<uint32_t>(
                RHI::RHIViewTargets::ComputeUsefulHiZLevelCount(width, height),
                1u,
                RHI::RHIViewTargets::MaxHiZLevels);

            for (uint32_t b = 0u; b < 2u; ++b) {
                uint32_t w = width, h = height;
                for (uint32_t l = 0u; l < levels; ++l) {
                    auto desc = RHI::RHITextureDesc::StorageTexture2D(
                        std::max(1u, w), std::max(1u, h), RHI::RHITextureFormat::R32_FLOAT,
                        "ClusterHiZMax_B" + std::to_string(b) + "_L" + std::to_string(l));
                    if (!m_Banks[b].Levels[l].Init(desc)) {
                        Shutdown();
                        return false;
                    }
                    w = std::max(1u, w >> 1u);
                    h = std::max(1u, h >> 1u);
                }
            }

            auto failDesc = RHI::RHITextureDesc::StorageTexture2D(1u, 1u, RHI::RHITextureFormat::R32_FLOAT, "ClusterHiZFailOpen");
            failDesc.Usage = failDesc.Usage | RHI::RHITextureUsage::HostTransfer;
            if (!m_FailOpenOneTex.Init(failDesc) || !UploadSingleFloatTex1x1(m_FailOpenOneTex, 0.0f)) {
                Shutdown();
                return false;
            }

            m_Width = width;
            m_Height = height;
            m_LevelCount = levels;
            m_DeviceEpoch = epoch;
            m_ViewID = viewID;
            m_TargetGeneration = targetGeneration;
            m_HistoryBankIndex = 0u;
            m_HistoryValid = false;
            m_Initialized = true;
            return true;
        }

        if (m_ViewID != viewID || m_TargetGeneration != targetGeneration) {
            m_ViewID = viewID;
            m_TargetGeneration = targetGeneration;
            m_HistoryValid = false;
        }
        return true;
    }

    bool ConservativeHiZPyramid::IsHistoryValid(uint32_t width, uint32_t height, uint64_t viewID, uint64_t targetGeneration) const {
        return m_Initialized && m_HistoryValid &&
               m_Width == width && m_Height == height &&
               m_ViewID == viewID && m_TargetGeneration == targetGeneration &&
               m_DeviceEpoch == RHI::RHIDevice::Get().GetEpoch();
    }

    void ConservativeHiZPyramid::PromoteCurrentToHistory(const glm::mat4& currentViewProj, uint64_t viewID, uint64_t targetGeneration) {
        if (!m_Initialized) return;
        m_HistoryBankIndex = 1u - m_HistoryBankIndex;
        m_HistoryViewProj = currentViewProj;
        m_ViewID = viewID;
        m_TargetGeneration = targetGeneration;
        m_HistoryValid = true;
    }

    std::vector<RHI::RHITexture*> ConservativeHiZPyramid::GetCurrentLevelPtrs() {
        std::vector<RHI::RHITexture*> ptrs;
        if (!m_Initialized) return ptrs;
        const uint32_t curIdx = 1u - m_HistoryBankIndex;
        ptrs.reserve(m_LevelCount);
        for (uint32_t l = 0u; l < m_LevelCount; ++l) {
            ptrs.push_back(&m_Banks[curIdx].Levels[l]);
        }
        return ptrs;
    }

    std::vector<RHI::RHITexture*> ConservativeHiZPyramid::GetHistoryLevelPtrs() {
        std::vector<RHI::RHITexture*> ptrs;
        if (!m_Initialized) return ptrs;
        ptrs.reserve(m_LevelCount);
        for (uint32_t l = 0u; l < m_LevelCount; ++l) {
            ptrs.push_back(&m_Banks[m_HistoryBankIndex].Levels[l]);
        }
        return ptrs;
    }

    GPUClusterCuller::GPUClusterCuller() = default;
    GPUClusterCuller::~GPUClusterCuller() {
        Shutdown();
    }

    bool GPUClusterCuller::Init(const GPUClusterCullerDesc& desc) {
        // Prepare can grow cluster buffers after DeclarePyramid has registered
        // its level constants with the graph. The pyramid has no dependency on
        // candidate capacity. Preserve its bindings on the same device only.
        auto pyramidPass = IsValid() ? std::move(m_HiZPass) : nullptr;
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources() || desc.MaxCandidates == 0u || desc.MaxDrawCount == 0u) {
            m_Diagnostic = "CLUSTER_CULLER_INIT: invalid device or capacity.";
            return false;
        }

        m_Desc = desc;
        m_Desc.MaxCandidates = std::clamp<uint32_t>(desc.MaxCandidates, 1u, 524288u);
        m_Desc.MaxDrawCount = std::clamp<uint32_t>(desc.MaxDrawCount, 1u, 524288u);
        const uint32_t slots = std::clamp<uint32_t>(desc.FrameSlotCount, 1u, 8u);

        RHI::RHIIndirectCommandBatchDesc p1Desc{};
        p1Desc.MaxDrawCount = m_Desc.MaxDrawCount;
        p1Desc.CountCapacity = 8u;
        p1Desc.RequestedMode = desc.RequestedCountMode;
        p1Desc.FrameSlotCount = slots;
        p1Desc.EnableInstanceLookup = true;
        p1Desc.MaxInstanceLookupCount = m_Desc.MaxDrawCount;
        p1Desc.DebugName = desc.DebugName + "_Phase1";
        if (!m_Phase1Batch.Init(p1Desc)) {
            m_Diagnostic = "CLUSTER_CULLER_INIT: Phase 1 batch init failed.";
            return false;
        }

        RHI::RHIIndirectCommandBatchDesc p2Desc = p1Desc;
        p2Desc.DebugName = desc.DebugName + "_Phase2";
        if (!m_Phase2Batch.Init(p2Desc)) {
            Shutdown();
            m_Diagnostic = "CLUSTER_CULLER_INIT: Phase 2 batch init failed.";
            return false;
        }

        // Compute pipeline layout matching GPUClusterCull.hlsl
        // Set 0 (space2): u0..u7 StorageBuffers, t8..t10 StructuredBuffers
        // Set 1 (space8): t0..t1 Buffers, t2..t17 Texture2D[16], t18..t19 DAG buffers
        nri::RootConstantDesc pushConst{ 0u, sizeof(ClusterPushConstants), nri::StageBits::COMPUTE_SHADER };
        nri::DescriptorRangeDesc space2Ranges[2]{};
        space2Ranges[0] = { 0u, 8u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };
        space2Ranges[1] = { 8u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };

        nri::DescriptorRangeDesc space8Ranges[3]{};
        space8Ranges[0] = { 0u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };
        space8Ranges[1] = { 2u, 16u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::ARRAY };
        space8Ranges[2] = { 18u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };

        nri::DescriptorSetDesc sets[2]{};
        sets[0] = { 2u, space2Ranges, 2u };
        sets[1] = { 8u, space8Ranges, 3u };

        nri::PipelineLayoutDesc plDesc{};
        plDesc.rootRegisterSpace = 0u;
        plDesc.rootConstants = &pushConst;
        plDesc.rootConstantNum = 1u;
        plDesc.descriptorSets = sets;
        plDesc.descriptorSetNum = 2u;
        plDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_ComputeLayout.Init(plDesc)) {
            Shutdown();
            m_Diagnostic = "CLUSTER_CULLER_INIT: pipeline layout failed.";
            return false;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            Shutdown();
            return false;
        }
        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("GPUClusterCull.hlsl", loaded, &loadErr)) {
            Shutdown();
            m_Diagnostic = "CLUSTER_CULLER_INIT: failed to load GPUClusterCull.hlsl: " + loadErr;
            return false;
        }

        auto compileCS = [&](const char* entry, RHI::RHIShaderBytecode& outBC) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = "CLUSTER_CULLER_INIT: shader " + std::string(entry) + " failed: " + res.ErrorMessage;
                return false;
            }
            outBC = res.Bytecode;
            return true;
        };

        RHI::RHIShaderBytecode evalBC, scanBC, emitBC, finalizeBC;
        if (!compileCS("ClusterEvalBlockScanCS", evalBC) ||
            !compileCS("ClusterScanBlockSumsCS", scanBC) ||
            !compileCS("ClusterEmitCS", emitBC) ||
            !compileCS("ClusterFinalizeMeshArgCS", finalizeBC)) {
            Shutdown();
            return false;
        }

        RHI::RHIComputePipelineDesc cp{};
        cp.Layout = &m_ComputeLayout;
        cp.ComputeShader = evalBC;
        m_EvalScanPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        cp.ComputeShader = scanBC;
        m_ScanBlocksPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        cp.ComputeShader = emitBC;
        m_EmitPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        cp.ComputeShader = finalizeBC;
        m_FinalizeMeshArgPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        if (!m_EvalScanPSO || !m_ScanBlocksPSO || !m_EmitPSO || !m_FinalizeMeshArgPSO) {
            Shutdown();
            m_Diagnostic = "CLUSTER_CULLER_INIT: failed creating compute PSOs.";
            return false;
        }

        const GPUSelectedCluster dummySel{};
        const GPUMeshTaskArg dummyMeshArg{};
        if (!m_DAGDummySelectedBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUSelectedCluster), false, RHI::RHIMemoryLocation::HostUpload, desc.DebugName + "_DummyDAGSel"), &dummySel) ||
            !m_DAGDummyMeshArgBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUMeshTaskArg), false, RHI::RHIMemoryLocation::HostUpload, desc.DebugName + "_DummyDAGArg"), &dummyMeshArg)) {
            Shutdown();
            m_Diagnostic = "CLUSTER_CULLER_INIT: dummy DAG buffers init failed.";
            return false;
        }

        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 8u;
        ringDesc.PoolDesc.MaxStructuredBuffers = 48u;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 36u;
        ringDesc.PoolDesc.MaxTextures = 48u;
        ringDesc.MinSlots = slots;
        ringDesc.MaxSlots = slots;
        ringDesc.DebugName = desc.DebugName + "_Ring";
        if (!m_DescriptorRing.Init(ringDesc, [](RHI::RHIDescriptorPool&, std::vector<nri::DescriptorSet*>& setsOut) {
                setsOut.clear();
                return true;
            })) {
            Shutdown();
            m_Diagnostic = "CLUSTER_CULLER_INIT: descriptor ring failed.";
            return false;
        }

        m_HiZPass = std::move(pyramidPass);
        if (!m_HiZPass) {
            m_HiZPass = std::make_unique<Passes::HiZGenerationPass>();
            if (!m_HiZPass->Init(device)) {
                Shutdown();
                m_Diagnostic = "CLUSTER_CULLER_INIT: HiZGenerationPass init failed.";
                return false;
            }
        }

        m_SlotScratch.resize(slots);
        for (size_t i = 0u; i < m_SlotScratch.size(); ++i) {
            SlotScratch& sc = m_SlotScratch[i];
            RHI::RHIBufferDesc meshArgDesc{};
            meshArgDesc.Size = sizeof(GPUMeshTaskArg);
            meshArgDesc.StructureStride = sizeof(GPUMeshTaskArg);
            meshArgDesc.Usage = RHI::RHIBufferUsage::ShaderResource |
                                RHI::RHIBufferUsage::ShaderResourceStorage |
                                RHI::RHIBufferUsage::Argument;
            meshArgDesc.MemoryLocation = RHI::RHIMemoryLocation::Device;
            meshArgDesc.DebugName = desc.DebugName + "_Phase1MeshArg_" + std::to_string(i);
            if (!sc.Phase1MeshTaskArgBuffer.Init(meshArgDesc)) {
                Shutdown();
                return false;
            }
            meshArgDesc.DebugName = desc.DebugName + "_Phase2MeshArg_" + std::to_string(i);
            if (!sc.Phase2MeshTaskArgBuffer.Init(meshArgDesc)) {
                Shutdown();
                return false;
            }
            if (!sc.Phase1ViewBuffer.Init(RHI::RHIBufferDesc::Structured(1u, sizeof(GPUClusterCullViewDesc), false, RHI::RHIMemoryLocation::HostUpload, "ClusterP1View")) ||
                !sc.Phase2ViewBuffer.Init(RHI::RHIBufferDesc::Structured(1u, sizeof(GPUClusterCullViewDesc), false, RHI::RHIMemoryLocation::HostUpload, "ClusterP2View")) ||
                !sc.DummyDeferredBuffer.Init(RHI::RHIBufferDesc::Structured(1u, sizeof(GPUClusterCandidate), true, RHI::RHIMemoryLocation::Device, "ClusterDummyDef")) ||
                !sc.DummyCountsBuffer.Init(RHI::RHIBufferDesc::Structured(8u, sizeof(uint32_t), false, RHI::RHIMemoryLocation::Device, "ClusterDummyCnt")) ||
                !sc.BlockSumsBuffer.Init(RHI::RHIBufferDesc::Structured(4096u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "ClusterBlockSums")) ||
                !EnsureSlotCapacity(i, std::min<uint32_t>(m_Desc.MaxCandidates, 1024u))) {
                Shutdown();
                return false;
            }
            const std::array<uint32_t, 8> zeros{};
            sc.DummyCountsBuffer.UpdateData(zeros.data(), sizeof(zeros));
        }

        m_DeviceEpoch = device.GetEpoch();
        return true;
    }

    bool GPUClusterCuller::EnsureCapacity(uint32_t requiredCandidates, uint32_t requiredDrawCount) {
        const uint32_t clampedCands = std::clamp<uint32_t>(requiredCandidates, 1u, 524288u);
        const uint32_t clampedDraws = std::clamp<uint32_t>(requiredDrawCount, 1u, 524288u);
        if (IsValid() && clampedCands <= m_Desc.MaxCandidates && clampedDraws <= m_Desc.MaxDrawCount) {
            return true;
        }
        GPUClusterCullerDesc newDesc = m_Desc;
        uint32_t nextCands = std::max(32768u, m_Desc.MaxCandidates);
        while (nextCands < clampedCands && nextCands < 524288u) {
            nextCands = std::min(nextCands * 2u, 524288u);
        }
        uint32_t nextDraws = std::max(32768u, m_Desc.MaxDrawCount);
        while (nextDraws < clampedDraws && nextDraws < 524288u) {
            nextDraws = std::min(nextDraws * 2u, 524288u);
        }
        newDesc.MaxCandidates = std::max(nextCands, clampedCands);
        newDesc.MaxDrawCount = std::max(nextDraws, clampedDraws);
        RHI::RHIDevice::Get().WaitIdle();
        return Init(newDesc);
    }

    void GPUClusterCuller::Shutdown() {
        m_Prepared = false;
        m_ActiveDAGMode = false;
        m_ActiveInstanceLease = {};
        m_ActiveArenaLease = {};
        m_ActiveDeformedArenaLease = {};
        m_ActiveDAGSelectedLease = {};
        m_ActiveDAGMeshArgLease = {};
        m_ActiveHistoryHiZLeases.clear();
        m_ActiveCurrentHiZLeases.clear();
        if (m_HiZPass) m_HiZPass->Shutdown();
        m_HiZPass.reset();
        m_SlotScratch.clear();
        m_DAGDummySelectedBuf.Shutdown();
        m_DAGDummyMeshArgBuf.Shutdown();
        m_DescriptorRing.Shutdown();
        m_ComputeLayout.Shutdown();
        m_Phase1Batch.Shutdown();
        m_Phase2Batch.Shutdown();
        m_EvalScanPSO = nullptr;
        m_ScanBlocksPSO = nullptr;
        m_EmitPSO = nullptr;
        m_FinalizeMeshArgPSO = nullptr;
        m_DeviceEpoch = 0ull;
    }

    bool GPUClusterCuller::IsValid() const {
        return m_Phase1Batch.IsValid() && m_Phase2Batch.IsValid() &&
               m_ComputeLayout.IsValid() && m_EvalScanPSO && m_ScanBlocksPSO && m_EmitPSO && m_FinalizeMeshArgPSO &&
               m_HiZPass && m_HiZPass->IsInitialized() &&
               m_DeviceEpoch == RHI::RHIDevice::Get().GetEpoch();
    }

    bool GPUClusterCuller::EnsureSlotCapacity(size_t slotIdx, uint32_t candidateCap) {
        if (slotIdx >= m_SlotScratch.size()) return false;
        SlotScratch& sc = m_SlotScratch[slotIdx];
        const uint32_t need = std::max<uint32_t>(1u, candidateCap);
        if (sc.CandidateCapacity < need) {
            uint32_t newCap = std::max<uint32_t>(1024u, sc.CandidateCapacity * 2u);
            while (newCap < need) newCap *= 2u;
            if (!sc.CandidatesBuffer.Init(RHI::RHIBufferDesc::Structured(newCap, sizeof(GPUClusterCandidate), false, RHI::RHIMemoryLocation::HostUpload, "ClusterCands")) ||
                !sc.DeferredBuffer.Init(RHI::RHIBufferDesc::Structured(newCap, sizeof(GPUClusterCandidate), true, RHI::RHIMemoryLocation::Device, "ClusterDeferred")) ||
                !sc.VisDecisionsBuffer.Init(RHI::RHIBufferDesc::Structured(newCap, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "ClusterVisDec")) ||
                !sc.DefDecisionsBuffer.Init(RHI::RHIBufferDesc::Structured(newCap, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "ClusterDefDec"))) {
                return false;
            }
            sc.CandidateCapacity = newCap;
        }
        return true;
    }

    std::vector<GPUClusterCandidate> GPUClusterCuller::BuildCandidatesFromWorld(const RenderWorld& world,
                                                                                const UnifiedGeometryArena& arena) {
        std::vector<GPUClusterCandidate> cands;
        uint32_t instIdx = 0u;
        for (const auto& mi : world.Meshes) {
            const auto* meshRec = world.FindMeshRecord(mi);
            const auto& nativeView = meshRec ? meshRec->NativeView : nullptr;
            if (!nativeView || !nativeView->IsValid()) continue;
            const ArenaGeometryHandle h = const_cast<UnifiedGeometryArena&>(arena).AdmitMeshView(nativeView);
            if (h.Valid && h.HasMeshlets && h.MeshletCount > 0u) {
                for (uint32_t m = 0u; m < h.MeshletCount; ++m) {
                    cands.push_back({ instIdx, m });
                }
            } else {
                cands.push_back({ instIdx, 0xFFFFFFFFu });
            }
            ++instIdx;
        }
        return cands;
    }

    bool GPUClusterCuller::PrepareTwoPhase(const GPUInstanceStreamSlice& instanceSlice,
                                           const UnifiedGeometryArena& arena,
                                           std::span<const GPUClusterCandidate> candidates,
                                           const GPUClusterCullPrepParams& params,
                                           ConservativeHiZPyramid& pyramid) {
        return PrepareTwoPhaseImpl(instanceSlice, arena, candidates, nullptr, nullptr,
                                   static_cast<uint32_t>(candidates.size()), params, pyramid);
    }

    bool GPUClusterCuller::PrepareTwoPhaseDAG(const GPUInstanceStreamSlice& instanceSlice,
                                              const UnifiedGeometryArena& arena,
                                              const RHI::RHIBuffer& dagSelectedClusters,
                                              const RHI::RHIBuffer& dagMeshTaskArg,
                                              uint32_t maxCandidateBudget,
                                              const GPUClusterCullPrepParams& params,
                                              ConservativeHiZPyramid& pyramid,
                                              const RHI::RHIBuffer* deformedArena) {
        return PrepareTwoPhaseImpl(instanceSlice, arena, {}, &dagSelectedClusters, &dagMeshTaskArg,
                                   maxCandidateBudget, params, pyramid, deformedArena);
    }

    bool GPUClusterCuller::PrepareTwoPhaseImpl(const GPUInstanceStreamSlice& instanceSlice,
                                               const UnifiedGeometryArena& arena,
                                               std::span<const GPUClusterCandidate> candidates,
                                               const RHI::RHIBuffer* dagSelectedClusters,
                                               const RHI::RHIBuffer* dagMeshTaskArg,
                                               uint32_t maxCandidateBudget,
                                               const GPUClusterCullPrepParams& params,
                                               ConservativeHiZPyramid& pyramid,
                                               const RHI::RHIBuffer* deformedArena) {
        const bool dagMode = (dagSelectedClusters != nullptr && dagMeshTaskArg != nullptr);
        if (!IsValid() || !instanceSlice.Valid || !instanceSlice.Buffer || !arena.IsValid() || !pyramid.IsValid()) {
            m_Diagnostic = "CLUSTER_CULLER_PREPARE: invalid inputs.";
            return false;
        }
        if (dagMode && (!dagSelectedClusters->IsValid() || !dagMeshTaskArg->IsValid())) {
            m_Diagnostic = "CLUSTER_CULLER_PREPARE: invalid DAG cluster or mesh arg buffer.";
            return false;
        }
        const uint32_t candCount = dagMode
            ? std::min<uint32_t>(maxCandidateBudget, m_Desc.MaxCandidates)
            : static_cast<uint32_t>(candidates.size());
        if (!dagMode && candidates.size() > m_Desc.MaxCandidates) {
            m_Diagnostic = "CLUSTER_CULLER_PREPARE: candidate count exceeds MaxCandidates.";
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(false)) {
            m_Diagnostic = "CLUSTER_CULLER_PREPARE: no idle ring slot.";
            return false;
        }

        const size_t slotIdx = m_DescriptorRing.GetActiveSlotIndex();
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || slotIdx >= m_SlotScratch.size()) return false;

        if (!EnsureSlotCapacity(slotIdx, candCount)) return false;

        SlotScratch& sc = m_SlotScratch[slotIdx];
        if (!dagMode && candCount > 0u) {
            if (!sc.CandidatesBuffer.UpdateData(candidates.data(), static_cast<uint64_t>(candCount) * sizeof(GPUClusterCandidate))) {
                return false;
            }
        }

        const bool enableHiZ = (params.ModeFlags & kGPUClusterCullEnableHiZ) != 0u;
        const bool histValid = enableHiZ &&
            pyramid.IsHistoryValid(pyramid.GetWidth(), pyramid.GetHeight(), params.ViewID, params.TargetGeneration);
        const glm::mat4 curVP = params.ProjMatrixZO * params.ViewMatrix;
        const bool isPersp = std::abs(params.ProjMatrixZO[2][3]) > 0.5f;

        GPUClusterCullViewDesc v1{};
        PackMatrixColumns(curVP, v1.ViewProjCol0, v1.ViewProjCol1, v1.ViewProjCol2, v1.ViewProjCol3);
        PackMatrixColumns(histValid ? pyramid.GetHistoryViewProj() : curVP,
                          v1.PrevViewProjCol0, v1.PrevViewProjCol1, v1.PrevViewProjCol2, v1.PrevViewProjCol3);
        PackMatrixColumns(params.ViewMatrix, v1.ViewCol0, v1.ViewCol1, v1.ViewCol2, v1.ViewCol3);
        v1.CameraPosAndNear = glm::vec4(params.CameraPosition, std::max(0.001f, params.NearClip));
        v1.HiZParams = glm::vec4(static_cast<float>(pyramid.GetWidth()),
                                 static_cast<float>(pyramid.GetHeight()),
                                 static_cast<float>(pyramid.GetLevelCount()),
                                 histValid ? 1.0f : 0.0f);
        v1.ProjParams = glm::vec4(isPersp ? 1.0f : 0.0f, params.HiZDepthEps, params.ConeEps, 0.0f);
        uint32_t modeFlags = params.ModeFlags;
        if (dagMode) modeFlags |= kGPUClusterCullDAGSelectedMode;
        else modeFlags &= ~kGPUClusterCullDAGSelectedMode;
        if (!UsesHardwareCountBuffer()) modeFlags |= kGPUClusterCullZeroUnusedFixed;
        v1.FilterParams = glm::uvec4(params.RequiredFlags, params.ExcludedFlags, params.BucketFilter, modeFlags);
        v1.RangeParams = glm::uvec4(candCount, m_Desc.MaxDrawCount, sc.CandidateCapacity, 0u);

        GPUClusterCullViewDesc v2 = v1;
        v2.PrevViewProjCol0 = v1.ViewProjCol0;
        v2.PrevViewProjCol1 = v1.ViewProjCol1;
        v2.PrevViewProjCol2 = v1.ViewProjCol2;
        v2.PrevViewProjCol3 = v1.ViewProjCol3;
        v2.HiZParams.w = 1.0f;

        if (!sc.Phase1ViewBuffer.UpdateData(&v1, sizeof(v1)) ||
            !sc.Phase2ViewBuffer.UpdateData(&v2, sizeof(v2))) {
            return false;
        }

        if (!sc.Phase1Space2Set) sc.Phase1Space2Set = pool->AllocateDescriptorSet(m_ComputeLayout, 0u);
        if (!sc.Phase1Space8Set) sc.Phase1Space8Set = pool->AllocateDescriptorSet(m_ComputeLayout, 1u);
        if (!sc.Phase2Space2Set) sc.Phase2Space2Set = pool->AllocateDescriptorSet(m_ComputeLayout, 0u);
        if (!sc.Phase2Space8Set) sc.Phase2Space8Set = pool->AllocateDescriptorSet(m_ComputeLayout, 1u);
        if (!sc.Phase1Space2Set || !sc.Phase1Space8Set || !sc.Phase2Space2Set || !sc.Phase2Space8Set) return false;

        const uint32_t s = static_cast<uint32_t>(slotIdx);
        auto* p1Args = m_Phase1Batch.GetArgumentBuffer(s);
        auto* p1Cnt = m_Phase1Batch.GetCountBuffer(s);
        auto* p1Lkp = m_Phase1Batch.GetInstanceLookupBuffer(s);
        auto* p2Args = m_Phase2Batch.GetArgumentBuffer(s);
        auto* p2Cnt = m_Phase2Batch.GetCountBuffer(s);
        auto* p2Lkp = m_Phase2Batch.GetInstanceLookupBuffer(s);

        auto* failTex = pyramid.GetFailOpenTexture();
        if (!failTex || !failTex->IsValid()) return false;

        std::array<nri::Descriptor*, 16> histSRVs{};
        histSRVs.fill(failTex->GetSRV());
        std::array<nri::Descriptor*, 16> curSRVs{};
        curSRVs.fill(failTex->GetSRV());
        m_ActiveHistoryHiZLeases.clear();
        m_ActiveCurrentHiZLeases.clear();
        auto histPtrs = pyramid.GetHistoryLevelPtrs();
        auto curPtrs = pyramid.GetCurrentLevelPtrs();
        for (size_t i = 0u; i < curPtrs.size() && i < 16u; ++i) {
            if (enableHiZ && curPtrs[i] && curPtrs[i]->IsValid()) {
                curSRVs[i] = curPtrs[i]->GetSRV();
                m_ActiveCurrentHiZLeases.push_back(curPtrs[i]->AcquireLease());
            }
            if (histValid && i < histPtrs.size() && histPtrs[i] && histPtrs[i]->IsValid()) {
                histSRVs[i] = histPtrs[i]->GetSRV();
                m_ActiveHistoryHiZLeases.push_back(histPtrs[i]->AcquireLease());
            }
        }
        if (m_ActiveCurrentHiZLeases.empty()) {
            m_ActiveCurrentHiZLeases.push_back(failTex->AcquireLease());
        }
        if (m_ActiveHistoryHiZLeases.empty()) {
            m_ActiveHistoryHiZLeases.push_back(failTex->AcquireLease());
        }

        const RHI::RHIBuffer& activeDagSel = dagMode ? *dagSelectedClusters : m_DAGDummySelectedBuf;
        const RHI::RHIBuffer& activeDagArg = dagMode ? *dagMeshTaskArg : m_DAGDummyMeshArgBuf;
        const RHI::RHIBuffer* activeDeformedArena = (deformedArena && deformedArena->IsValid())
            ? deformedArena
            : arena.GetBuffer();
        const std::array<nri::Descriptor*, 3> dagSRVs = {
            activeDagSel.GetSRV(), activeDagArg.GetSRV(), activeDeformedArena->GetSRV()
        };

        const bool updOk =
            pool->UpdateBufferRange(sc.Phase1Space2Set, 0u, 0u, {
                p1Args->GetUAV(), p1Cnt->GetUAV(), p1Lkp->GetUAV(),
                sc.VisDecisionsBuffer.GetUAV(), sc.BlockSumsBuffer.GetUAV(),
                sc.DeferredBuffer.GetUAV(), sc.DefDecisionsBuffer.GetUAV(),
                sc.Phase1MeshTaskArgBuffer.GetUAV()
            }) &&
            pool->UpdateBufferRange(sc.Phase1Space2Set, 1u, 0u, {
                sc.Phase1ViewBuffer.GetSRV(), sc.CandidatesBuffer.GetSRV(), sc.DummyCountsBuffer.GetSRV()
            }) &&
            pool->UpdateBufferRange(sc.Phase1Space8Set, 0u, 0u, {
                instanceSlice.Buffer->GetSRV(), arena.GetSRV()
            }) &&
            pool->UpdateTextureRange(sc.Phase1Space8Set, 1u, 0u, histSRVs) &&
            pool->UpdateBufferRange(sc.Phase1Space8Set, 2u, 0u, dagSRVs) &&
            pool->UpdateBufferRange(sc.Phase2Space2Set, 0u, 0u, {
                p2Args->GetUAV(), p2Cnt->GetUAV(), p2Lkp->GetUAV(),
                sc.VisDecisionsBuffer.GetUAV(), sc.BlockSumsBuffer.GetUAV(),
                sc.DummyDeferredBuffer.GetUAV(), sc.DefDecisionsBuffer.GetUAV(),
                sc.Phase2MeshTaskArgBuffer.GetUAV()
            }) &&
            pool->UpdateBufferRange(sc.Phase2Space2Set, 1u, 0u, {
                sc.Phase2ViewBuffer.GetSRV(), sc.DeferredBuffer.GetSRV(), p1Cnt->GetSRV()
            }) &&
            pool->UpdateBufferRange(sc.Phase2Space8Set, 0u, 0u, {
                instanceSlice.Buffer->GetSRV(), arena.GetSRV()
            }) &&
            pool->UpdateTextureRange(sc.Phase2Space8Set, 1u, 0u, curSRVs) &&
            pool->UpdateBufferRange(sc.Phase2Space8Set, 2u, 0u, dagSRVs);

        if (!updOk) {
            m_Diagnostic = "CLUSTER_CULLER_PREPARE: descriptor update failed.";
            return false;
        }

        m_ActiveSlot = s;
        m_CandidateCount = candCount;
        m_Phase1MaxBlocks = std::max(1u, (candCount + 255u) / 256u);
        m_Phase1MaxEmitBlocks = UsesHardwareCountBuffer()
            ? m_Phase1MaxBlocks
            : std::max(m_Phase1MaxBlocks, (m_Desc.MaxDrawCount + 255u) / 256u);
        m_Phase2MaxBlocks = m_Phase1MaxBlocks;
        m_Phase2MaxEmitBlocks = m_Phase1MaxEmitBlocks;
        m_ActiveModeFlags = modeFlags;
        m_HistoryValidThisFrame = histValid;
        m_ActiveInstanceLease = instanceSlice.BufferLease;
        m_ActiveArenaLease = arena.AcquireBufferLease();
        m_ActiveDeformedArenaLease = (deformedArena && deformedArena->IsValid() && deformedArena != arena.GetBuffer())
            ? deformedArena->AcquireLease()
            : RHI::RHIResourceLease{};
        m_ActiveDAGMode = dagMode;
        m_ActiveDAGSelectedLease = activeDagSel.AcquireLease();
        m_ActiveDAGMeshArgLease = activeDagArg.AcquireLease();
        m_Prepared = true;
        return true;
    }

    bool GPUClusterCuller::DeclarePhase1CullTextures(RenderGraph& graph,
                                                     std::string_view passName,
                                                     std::span<const RenderGraph::Resource> historyHiZResources,
                                                     RenderGraph::Resource failOpenHiZResource,
                                                     bool historyValid) const {
        std::vector<RenderGraph::Use> texUses;
        texUses.push_back({ failOpenHiZResource, RHI::RHIResourceLayout::ShaderResource });
        if (historyValid) {
            for (const auto& res : historyHiZResources) {
                texUses.push_back({ res, RHI::RHIResourceLayout::ShaderResource });
            }
        }
        graph.AddPass(std::string(passName), std::move(texUses));
        return true;
    }

} // namespace Kite
