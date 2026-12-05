#include <Kite/GPUClusterCuller.hpp>
#include "Passes/HiZGenerationPass.hpp"
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace Kite {
    namespace {
        struct alignas(16) ClusterPushConstants {
            uint32_t Phase = 0u;
            uint32_t MaxBlocks = 1u;
            uint32_t MaxEmitBlocks = 1u;
            uint32_t ModeFlags = 0u;
            uint32_t Pad[4]{};
        };
        static_assert(sizeof(ClusterPushConstants) == 32);

        uint32_t FloatAsBits(float v) {
            uint32_t b = 0u;
            std::memcpy(&b, &v, sizeof(b));
            return b;
        }

        uint32_t ExtractMeshletFlags(const GPUMeshletDescriptor& ml) {
            return FloatAsBits(ml.ConeAxisAndFlags.w);
        }

        bool UploadSingleFloatTex1x1(RHI::RHITexture& tex, float value) {
            auto& device = RHI::RHIDevice::Get();
            if (!device.IsNativeReady() || !tex.IsValid()) return false;
            const uint32_t rowAlign = std::max<uint32_t>(
                1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
            const uint32_t rowPitch = (4u + rowAlign - 1u) & ~(rowAlign - 1u);

            RHI::RHIBuffer uploadBuf;
            RHI::RHIBufferDesc bufDesc{};
            bufDesc.Size = rowPitch;
            bufDesc.MemoryLocation = RHI::RHIMemoryLocation::HostUpload;
            bufDesc.Usage = RHI::RHIBufferUsage::ShaderResource;
            bufDesc.DebugName = "FailOpenHiZUpload";
            std::vector<uint8_t> bytes(rowPitch, 0u);
            std::memcpy(bytes.data(), &value, sizeof(value));
            if (!uploadBuf.Init(bufDesc, bytes.data())) return false;

            RHI::RHICommandBuffer cmd;
            if (!cmd.Init() || !cmd.Begin()) return false;
            nri::TextureRegionDesc region{};
            region.width = 1;
            region.height = 1;
            region.depth = 1;
            nri::TextureDataLayoutDesc layout{};
            layout.rowPitch = rowPitch;
            layout.slicePitch = rowPitch;
            cmd.UploadBufferToTexture(*tex.GetNative(), region, *uploadBuf.GetNative(), layout);
            cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopyDest, RHI::RHIResourceLayout::ShaderResource);
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
            return true;
        }

        bool CPUFrustumTestAABB(const glm::mat4& viewProj, const glm::mat4& model, const glm::vec3& bMin, const glm::vec3& bMax) {
            if (bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) return true;
            const glm::mat4 clipM = viewProj * model;
            std::array<glm::vec4, 8> clips{};
            for (uint32_t i = 0u; i < 8u; ++i) {
                clips[i] = clipM * glm::vec4((i & 1u) ? bMax.x : bMin.x,
                                             (i & 2u) ? bMax.y : bMin.y,
                                             (i & 4u) ? bMax.z : bMin.z,
                                             1.0f);
                for (int c = 0; c < 4; ++c) {
                    if (!std::isfinite(clips[i][c])) return true;
                }
            }
            for (int plane = 0; plane < 6; ++plane) {
                bool outside = true;
                for (const auto& p : clips) {
                    const float v = (plane == 0) ? (p.x + p.w) :
                                    (plane == 1) ? (p.w - p.x) :
                                    (plane == 2) ? (p.y + p.w) :
                                    (plane == 3) ? (p.w - p.y) :
                                    (plane == 4) ? p.z : (p.w - p.z);
                    if (v >= 0.0f) {
                        outside = false;
                        break;
                    }
                }
                if (outside) return false;
            }
            return true;
        }

        glm::mat4 ReconstructMat4(const glm::vec4& c0, const glm::vec4& c1, const glm::vec4& c2, const glm::vec4& c3) {
            glm::mat4 m(1.0f);
            m[0] = c0; m[1] = c1; m[2] = c2; m[3] = c3;
            return m;
        }
    } // namespace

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
            if (!m_FailOpenOneTex.Init(failDesc) || !UploadSingleFloatTex1x1(m_FailOpenOneTex, 1.0f)) {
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
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources() || desc.MaxCandidates == 0u || desc.MaxDrawCount == 0u) {
            m_Diagnostic = "CLUSTER_CULLER_INIT: invalid device or capacity.";
            return false;
        }

        m_Desc = desc;
        m_Desc.MaxCandidates = std::min<uint32_t>(desc.MaxCandidates, 65536u);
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

        m_HiZPass = std::make_unique<Passes::HiZGenerationPass>();
        if (!m_HiZPass->Init(device)) {
            Shutdown();
            m_Diagnostic = "CLUSTER_CULLER_INIT: HiZGenerationPass init failed.";
            return false;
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
                !sc.BlockSumsBuffer.Init(RHI::RHIBufferDesc::Structured(512u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "ClusterBlockSums")) ||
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
            if (!mi.NativeView || !mi.NativeView->IsValid()) continue;
            const ArenaGeometryHandle h = const_cast<UnifiedGeometryArena&>(arena).AdmitMeshView(mi.NativeView);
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

        std::vector<nri::Descriptor*> histSRVs(16u, failTex->GetSRV());
        std::vector<nri::Descriptor*> curSRVs(16u, failTex->GetSRV());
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
        const std::vector<nri::Descriptor*> dagSRVs = {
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

    bool GPUClusterCuller::DeclarePhase1CullReads(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        return
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                m_ActiveInstanceLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                m_ActiveArenaLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, sc.Phase1ViewBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            graph.DeclareBuffer(passName, sc.CandidatesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            graph.DeclareBuffer(passName, sc.DummyCountsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                m_Phase1Batch.AcquireArgumentLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                m_Phase1Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, m_Phase1Batch.AcquireInstanceLookupLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.DeferredBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.VisDecisionsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.DefDecisionsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.BlockSumsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.Phase1MeshTaskArgBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, m_ActiveDAGSelectedLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, m_ActiveDAGMeshArgLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            (!m_ActiveDeformedArenaLease.IsLive() ||
             graph.DeclareBuffer(passName, m_ActiveDeformedArenaLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true));
    }

    bool GPUClusterCuller::DeclarePhase1CullPass(RenderGraph& graph,
                                                 std::string_view passName,
                                                 std::span<const RenderGraph::Resource> historyHiZResources,
                                                 RenderGraph::Resource failOpenHiZResource) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        return DeclarePhase1CullTextures(graph, passName, historyHiZResources, failOpenHiZResource, m_HistoryValidThisFrame) &&
               DeclarePhase1CullReads(graph, passName);
    }

    bool GPUClusterCuller::DeclarePhase1DrawReads(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        bool ok = M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                      m_Phase1Batch.AcquireArgumentLease(m_ActiveSlot), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);
        if (m_Phase1Batch.UsesHardwareCountBuffer()) {
            ok = ok && M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                           m_Phase1Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);
        }
        return ok &&
               graph.DeclareBuffer(passName, sc.Phase1MeshTaskArgBuffer.AcquireLease(),
                                   RHI::RHIAccess::ArgumentBuffer | RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, m_Phase1Batch.AcquireInstanceLookupLease(m_ActiveSlot),
                                   RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::ShaderResourceRead) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                   m_ActiveInstanceLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                   m_ActiveArenaLease,
                                                   RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer,
                                                   RenderGraph::Access::Read, true);
    }

    bool GPUClusterCuller::DeclareCurrentMaxHiZPasses(RenderGraph& graph,
                                                      RenderGraph::Resource phase1DepthRes,
                                                      std::span<const RenderGraph::Resource> currentHiZResources,
                                                      std::string_view passPrefix) {
        if (currentHiZResources.empty()) return false;
        return DeclareHiZPyramidPasses(graph, phase1DepthRes, currentHiZResources, passPrefix);
    }

    bool GPUClusterCuller::DeclareHiZPyramidPasses(RenderGraph& graph,
                                                   RenderGraph::Resource depthRes,
                                                   std::span<const RenderGraph::Resource> hiZResources,
                                                   std::string_view passPrefix) {
        if (!m_HiZPass || !m_HiZPass->IsInitialized() || hiZResources.empty()) return false;
        return m_HiZPass->DeclarePyramid(graph, depthRes, hiZResources, passPrefix);
    }

    bool GPUClusterCuller::DeclarePhase2RetestTextures(RenderGraph& graph,
                                                      std::string_view passName,
                                                      std::span<const RenderGraph::Resource> currentHiZResources,
                                                      RenderGraph::Resource failOpenHiZResource) const {
        std::vector<RenderGraph::Use> texUses;
        texUses.push_back({ failOpenHiZResource, RHI::RHIResourceLayout::ShaderResource });
        for (const auto& res : currentHiZResources) {
            texUses.push_back({ res, RHI::RHIResourceLayout::ShaderResource });
        }
        graph.AddPass(std::string(passName), std::move(texUses));
        return true;
    }

    bool GPUClusterCuller::DeclarePhase2RetestReads(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        return
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                m_ActiveInstanceLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                m_ActiveArenaLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, sc.Phase2ViewBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            graph.DeclareBuffer(passName, sc.DeferredBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                m_Phase1Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                m_Phase2Batch.AcquireArgumentLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                m_Phase2Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, m_Phase2Batch.AcquireInstanceLookupLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.DummyDeferredBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.VisDecisionsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.DefDecisionsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.BlockSumsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.Phase2MeshTaskArgBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, m_ActiveDAGSelectedLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, m_ActiveDAGMeshArgLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            (!m_ActiveDeformedArenaLease.IsLive() ||
             graph.DeclareBuffer(passName, m_ActiveDeformedArenaLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true));
    }

    bool GPUClusterCuller::DeclarePhase2RetestPass(RenderGraph& graph,
                                                   std::string_view passName,
                                                   std::span<const RenderGraph::Resource> currentHiZResources,
                                                   RenderGraph::Resource failOpenHiZResource) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        return DeclarePhase2RetestTextures(graph, passName, currentHiZResources, failOpenHiZResource) &&
               DeclarePhase2RetestReads(graph, passName);
    }

    bool GPUClusterCuller::DeclarePhase2DrawReads(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        bool ok = M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                      m_Phase2Batch.AcquireArgumentLease(m_ActiveSlot), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);
        if (m_Phase2Batch.UsesHardwareCountBuffer()) {
            ok = ok && M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                           m_Phase2Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);
        }
        return ok &&
               graph.DeclareBuffer(passName, sc.Phase2MeshTaskArgBuffer.AcquireLease(),
                                   RHI::RHIAccess::ArgumentBuffer | RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, m_Phase2Batch.AcquireInstanceLookupLease(m_ActiveSlot),
                                   RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::ShaderResourceRead) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                   m_ActiveInstanceLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                   m_ActiveArenaLease,
                                                   RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer,
                                                   RenderGraph::Access::Read, true);
    }

    bool GPUClusterCuller::RecordPhase1Cull(RHI::RHICommandBuffer& commands) {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        auto* pool = m_DescriptorRing.GetActivePool();
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        if (!pool || !sc.Phase1Space2Set || !sc.Phase1Space8Set) return false;

        for (const auto& lease : m_ActiveHistoryHiZLeases) commands.KeepAlive(lease);
        commands.KeepAlive(sc.Phase1MeshTaskArgBuffer.AcquireLease());
        commands.KeepAlive(m_ActiveDAGSelectedLease);
        commands.KeepAlive(m_ActiveDAGMeshArgLease);
        if (m_ActiveDeformedArenaLease.IsLive()) {
            commands.KeepAlive(m_ActiveDeformedArenaLease);
        }

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ComputeLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, sc.Phase1Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, sc.Phase1Space8Set, nri::BindPoint::COMPUTE);

        ClusterPushConstants push{};
        push.Phase = 0u;
        push.MaxBlocks = m_Phase1MaxBlocks;
        push.MaxEmitBlocks = m_Phase1MaxEmitBlocks;
        push.ModeFlags = m_ActiveModeFlags;
        commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);

        RHI::RHIBarrierGroup uavBarrier;
        uavBarrier.AddGlobal({ RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                               RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader });

        commands.SetPipeline(m_EvalScanPSO);
        commands.Dispatch(m_Phase1MaxBlocks, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_ScanBlocksPSO);
        commands.Dispatch(1u, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_EmitPSO);
        commands.Dispatch(m_Phase1MaxEmitBlocks, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_FinalizeMeshArgPSO);
        commands.Dispatch(1u, 1u, 1u);
        return commands.IsRecording();
    }

    bool GPUClusterCuller::RecordPhase2Retest(RHI::RHICommandBuffer& commands) {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        auto* pool = m_DescriptorRing.GetActivePool();
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        if (!pool || !sc.Phase2Space2Set || !sc.Phase2Space8Set) return false;

        for (const auto& lease : m_ActiveCurrentHiZLeases) commands.KeepAlive(lease);
        commands.KeepAlive(sc.Phase2MeshTaskArgBuffer.AcquireLease());
        commands.KeepAlive(m_ActiveDAGSelectedLease);
        commands.KeepAlive(m_ActiveDAGMeshArgLease);
        if (m_ActiveDeformedArenaLease.IsLive()) {
            commands.KeepAlive(m_ActiveDeformedArenaLease);
        }

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ComputeLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, sc.Phase2Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, sc.Phase2Space8Set, nri::BindPoint::COMPUTE);

        ClusterPushConstants push{};
        push.Phase = 1u;
        push.MaxBlocks = m_Phase2MaxBlocks;
        push.MaxEmitBlocks = m_Phase2MaxEmitBlocks;
        push.ModeFlags = m_ActiveModeFlags;
        commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);

        RHI::RHIBarrierGroup uavBarrier;
        uavBarrier.AddGlobal({ RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                               RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader });

        commands.SetPipeline(m_EvalScanPSO);
        commands.Dispatch(m_Phase2MaxBlocks, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_ScanBlocksPSO);
        commands.Dispatch(1u, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_EmitPSO);
        commands.Dispatch(m_Phase2MaxEmitBlocks, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_FinalizeMeshArgPSO);
        commands.Dispatch(1u, 1u, 1u);
        return commands.IsRecording();
    }

    bool GPUClusterCuller::BindPhase1LookupStream(RHI::RHICommandBuffer& commands, uint32_t streamSlot) const {
        if (!m_Prepared) return false;
        const auto* lkp = m_Phase1Batch.GetInstanceLookupBuffer(m_ActiveSlot);
        if (!lkp || !lkp->IsValid() || !commands.KeepAlive(lkp->AcquireLease())) return false;
        commands.SetVertexBuffer(static_cast<uint16_t>(streamSlot), lkp->GetNative(), 0ull, sizeof(uint32_t));
        return true;
    }

    bool GPUClusterCuller::RecordPhase1DrawIndexed(RHI::RHICommandBuffer& commands) const {
        if (!m_Prepared) return false;
        return m_Phase1Batch.RecordDrawIndexed(commands, m_ActiveSlot, m_Desc.MaxDrawCount, 0ull, 0ull);
    }

    bool GPUClusterCuller::RecordCurrentMaxHiZ(RHI::RHICommandBuffer& commands,
                                               RenderGraph& graph,
                                               RHI::RHITexture* phase1Depth,
                                               ConservativeHiZPyramid& pyramid,
                                               uint32_t& dispatchCount,
                                               std::string_view passPrefix,
                                               Passes::PassRecorder* recorder) {
        if (!m_HiZPass || !m_HiZPass->IsInitialized() || !phase1Depth || !pyramid.IsValid()) return false;
        const auto ptrs = pyramid.GetCurrentLevelPtrs();
        return m_HiZPass->RecordPyramid(commands, graph, phase1Depth, ptrs,
                                        Passes::HiZReductionMode::MaxFarthest, passPrefix, dispatchCount, recorder);
    }

    bool GPUClusterCuller::RecordMinHiZ(RHI::RHICommandBuffer& commands,
                                        RenderGraph& graph,
                                        RHI::RHITexture* depthSource,
                                        std::span<RHI::RHITexture* const> levels,
                                        uint32_t& dispatchCount,
                                        std::string_view passPrefix,
                                        Passes::PassRecorder* recorder) {
        if (!m_HiZPass || !m_HiZPass->IsInitialized() || !depthSource || levels.empty()) return false;
        return m_HiZPass->RecordPyramid(commands, graph, depthSource, levels,
                                        Passes::HiZReductionMode::MinNearest, passPrefix, dispatchCount, recorder);
    }

    bool GPUClusterCuller::BindPhase2LookupStream(RHI::RHICommandBuffer& commands, uint32_t streamSlot) const {
        if (!m_Prepared) return false;
        const auto* lkp = m_Phase2Batch.GetInstanceLookupBuffer(m_ActiveSlot);
        if (!lkp || !lkp->IsValid() || !commands.KeepAlive(lkp->AcquireLease())) return false;
        commands.SetVertexBuffer(static_cast<uint16_t>(streamSlot), lkp->GetNative(), 0ull, sizeof(uint32_t));
        return true;
    }

    bool GPUClusterCuller::RecordPhase2DrawIndexed(RHI::RHICommandBuffer& commands) const {
        if (!m_Prepared) return false;
        return m_Phase2Batch.RecordDrawIndexed(commands, m_ActiveSlot, m_Desc.MaxDrawCount, 0ull, 0ull);
    }

    void GPUClusterCuller::StampCompletion(RHI::RHICompletionToken token) {
        m_DescriptorRing.StampActiveCompletion(token);
        if (m_HiZPass) m_HiZPass->StampCompletion(token);
        m_Prepared = false;
    }

    const RHI::RHIBuffer* GPUClusterCuller::GetActivePhase1MeshTaskArgBuffer() const {
        return m_ActiveSlot < m_SlotScratch.size() ? &m_SlotScratch[m_ActiveSlot].Phase1MeshTaskArgBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterCuller::GetActivePhase2MeshTaskArgBuffer() const {
        return m_ActiveSlot < m_SlotScratch.size() ? &m_SlotScratch[m_ActiveSlot].Phase2MeshTaskArgBuffer : nullptr;
    }

    GPUClusterConeCPUStats GPUClusterCuller::EvaluateConeReferenceCPU(
        std::span<const GPUInstanceData> instances,
        std::span<const GPUMeshletDescriptor* const> meshletTablesByInstance,
        std::span<const GPUClusterCandidate> candidates,
        const GPUClusterCullPrepParams& params) {
        GPUClusterConeCPUStats stats{};
        const glm::mat4 curVP = params.ProjMatrixZO * params.ViewMatrix;
        const bool isPersp = std::abs(params.ProjMatrixZO[2][3]) > 0.5f;

        for (const auto& cand : candidates) {
            if (cand.InstanceIndex >= instances.size()) continue;
            const auto& inst = instances[cand.InstanceIndex];
            const uint32_t flags = inst.MaterialAndFlags.z;
            const uint32_t bucket = inst.MaterialAndFlags.w;
            if ((flags & params.RequiredFlags) != params.RequiredFlags) continue;
            if ((flags & params.ExcludedFlags) != 0u) continue;
            if (params.BucketFilter != kGPUPipelineBucketWildcard && bucket != params.BucketFilter) continue;

            const bool candHasMeshlet = (cand.MeshletIndex != 0xFFFFFFFFu) &&
                                        ((flags & kGPUInstanceFlagHasMeshlets) != 0u) &&
                                        (cand.MeshletIndex < inst.ClusterAndReserved.x) &&
                                        (cand.InstanceIndex < meshletTablesByInstance.size()) &&
                                        (meshletTablesByInstance[cand.InstanceIndex] != nullptr);
            if (cand.MeshletIndex != 0xFFFFFFFFu && !candHasMeshlet) continue;

            ++stats.TotalEvaluated;
            glm::vec3 bMin(inst.LocalBoundsMinAndScale);
            glm::vec3 bMax(inst.LocalBoundsMaxAndPad);
            const GPUMeshletDescriptor* ml = nullptr;
            if (candHasMeshlet) {
                ml = &meshletTablesByInstance[cand.InstanceIndex][cand.MeshletIndex];
                const glm::vec3 c(ml->BoundingSphere);
                const float r = ml->BoundingSphere.w;
                bMin = c - glm::vec3(r);
                bMax = c + glm::vec3(r);
            }
            const float minAxisScale = std::max(1e-4f, std::min({
                glm::length(glm::vec3(inst.WorldCol0)),
                glm::length(glm::vec3(inst.WorldCol1)),
                glm::length(glm::vec3(inst.WorldCol2))
            }));
            const float localWpoMargin = std::max(0.0f, inst.LocalBoundsMaxAndPad.w) / minAxisScale;
            if (localWpoMargin > 0.0f) {
                bMin -= glm::vec3(localWpoMargin);
                bMax += glm::vec3(localWpoMargin);
            }

            const glm::mat4 model = ReconstructMat4(inst.WorldCol0, inst.WorldCol1, inst.WorldCol2, inst.WorldCol3);
            if ((params.ModeFlags & kGPUClusterCullEnableFrustum) != 0u && !CPUFrustumTestAABB(curVP, model, bMin, bMax)) {
                ++stats.FrustumRejected;
                continue;
            }

            bool coneCulled = false;
            const bool hasWPO = ((flags & kGPUInstanceFlagHasWPO) != 0u) || (inst.LocalBoundsMaxAndPad.w > 0.0f);
            if (!hasWPO && ml && (params.ModeFlags & kGPUClusterCullEnableNormalCone) != 0u) {
                const uint32_t cullMode = (inst.MaterialAndFlags.y >> 24u) & 0xFFu;
                const uint32_t mFlags = ExtractMeshletFlags(*ml);
                const float cutoff = ml->ConeApexAndCutoff.w;
                const glm::vec3 localAxis(ml->ConeAxisAndFlags);
                if ((flags & kGPUInstanceFlagTwoSided) == 0u && cullMode == 0u &&
                    (mFlags & kGPUMeshletFlagConeCullable) != 0u &&
                    cutoff < 0.999f && glm::length(localAxis) >= 0.5f) {
                    const glm::vec3 c0(inst.WorldCol0);
                    const glm::vec3 c1(inst.WorldCol1);
                    const glm::vec3 c2(inst.WorldCol2);
                    const float s0 = glm::length(c0);
                    const float s1 = glm::length(c1);
                    const float s2 = glm::length(c2);
                    const float sMin = std::min(s0, std::min(s1, s2));
                    const float sMax = std::max(s0, std::max(s1, s2));
                    const float det = glm::dot(c0, glm::cross(c1, c2));
                    const bool transformSafe = (sMin > 1e-6f) && (det > 1e-12f) && (sMax <= sMin * 1.001f) &&
                                               (std::abs(glm::dot(c0, c1)) <= 1e-3f * s0 * s1) &&
                                               (std::abs(glm::dot(c1, c2)) <= 1e-3f * s1 * s2) &&
                                               (std::abs(glm::dot(c2, c0)) <= 1e-3f * s2 * s0);
                    if (transformSafe) {
                        const glm::vec3 worldCenter = glm::vec3(model * glm::vec4(glm::vec3(ml->BoundingSphere), 1.0f));
                        const float worldRadius = std::max(ml->BoundingSphere.w * s0, 0.0f);
                        const glm::vec3 viewPos = glm::vec3(params.ViewMatrix * glm::vec4(worldCenter, 1.0f));
                        const float depth = -viewPos.z;
                        const float safeNear = std::max(params.NearClip, 0.001f);
                        if ((depth - worldRadius) > safeNear * 1.05f &&
                            glm::length(worldCenter - params.CameraPosition) > worldRadius * 1.05f) {
                            const glm::vec3 worldAxis = glm::normalize(c0 * localAxis.x + c1 * localAxis.y + c2 * localAxis.z);
                            if (isPersp) {
                                const glm::vec3 worldApex = glm::vec3(model * glm::vec4(glm::vec3(ml->ConeApexAndCutoff), 1.0f));
                                const glm::vec3 viewVec = worldApex - params.CameraPosition;
                                const float dist = glm::length(viewVec);
                                if (dist > 1e-4f) {
                                    coneCulled = glm::dot(viewVec, worldAxis) >= (cutoff + params.ConeEps) * dist;
                                }
                            } else {
                                const glm::vec3 worldFwd = glm::normalize(-glm::vec3(params.ViewMatrix[0][2], params.ViewMatrix[1][2], params.ViewMatrix[2][2]));
                                coneCulled = glm::dot(worldFwd, worldAxis) >= (cutoff + params.ConeEps);
                            }
                        }
                    }
                }
            }

            if (coneCulled) {
                ++stats.ConeRejected;
                continue;
            }

            ++stats.VisibleCount;
            stats.EmittedInstanceIndices.push_back(cand.InstanceIndex);
            stats.EmittedMeshletIndices.push_back(cand.MeshletIndex);
        }
        return stats;
    }

} // namespace Kite
