#include "VisBufferSWRasterizerInternal.hpp"
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>

#include <bit>

namespace Kite {

    void VisBufferSWRasterizer::ShutdownTessellation() {
        m_TessPrepared = false;
        m_TessPreparedUseBuffer = false;
        m_TessPreparedUseIndirectQueue = false;
        m_TessPreparedClusterCount = 0u;
        m_TessPreparedQueueArgsOffset = 0ull;
        m_TessDiceQueueBytes = 0ull;
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::TessellationDiceQueue, 0ull);

        m_ActiveTessImageNative = nullptr;
        m_ActiveTessBufferNative = nullptr;
        m_ActiveTessInstancesNative = nullptr;
        m_ActiveTessSelectedClustersNative = nullptr;
        m_ActiveTessArenaNative = nullptr;
        m_ActiveTessDeformedArenaNative = nullptr;
        m_ActiveTessVGPagePoolNative = nullptr;
        m_ActiveTessQueueNative = nullptr;
        m_ActiveTessDispatchArgsNative = nullptr;

        m_ActiveTessTargetLease.Reset();
        m_ActiveTessInstancesLease.Reset();
        m_ActiveTessSelectedClustersLease.Reset();
        m_ActiveTessArenaLease.Reset();
        m_ActiveTessDeformedArenaLease.Reset();
        m_ActiveTessVGPagePoolLease.Reset();
        m_ActiveTessQueueLease.Reset();
        m_ActiveTessDispatchArgsLease.Reset();

        m_TessClearStatsImagePSO = nullptr;
        m_TessClearStatsBufferPSO = nullptr;
        m_TessDiceImagePSO = nullptr;
        m_TessDiceBufferPSO = nullptr;
        m_TessImageReady = false;
        m_TessBufferReady = false;
    }

    bool VisBufferSWRasterizer::CreateTessellationPipelines() {
        m_TessImageReady = false;
        m_TessBufferReady = false;

        if (!m_ProgImageReady && !m_ProgBufferReady) {
            return false;
        }

        RHI::LoadedShaderSource tessSrc;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisBufferTessellateDice.hlsl", tessSrc, &loadErr)) {
            KITE_CORE_WARN("VisBufferSWRasterizer: failed loading VisBufferTessellateDice.hlsl ({0})", loadErr);
            return false;
        }

        auto& device = RHI::RHIDevice::Get();
        auto& compiler = RHI::RHIShaderCompiler::Get();
        const auto fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        const std::string cubeCapStr = std::to_string(std::max(4u, m_Space9Budget.MaxTexturesCube));

        auto compileTess = [&](const char* entry, bool useBufferFallback, RHI::RHIShaderBytecode& outBC) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = tessSrc.Source;
            cd.SourcePath = "VisBufferTessellateDice.hlsl";
            cd.IncludeDirs = tessSrc.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_6";
            cd.HLSLVersion = "2021";
            cd.Optimization = true;
            cd.EnableVulkanDXLayout = true;
            cd.VulkanTargetEnv = "vulkan1.3";
            cd.Macros.push_back({ "KITE_BINDLESS_CUBE_CAPACITY", cubeCapStr });
            if (useBufferFallback) {
                cd.Macros.push_back({ "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" });
            }
            const auto res = compiler.Compile(cd);
            if (!res.Success || !res.Bytecode.IsValid()) {
                KITE_CORE_WARN("VisBufferSWRasterizer: VisBufferTessellateDice({0}) compile failed ({1})",
                               entry, res.ErrorMessage);
                return false;
            }
            outBC = res.Bytecode;
            return true;
        };

        auto createPSO = [&](RHI::RHIPipelineLayout& layout, const RHI::RHIShaderBytecode& bc) -> nri::Pipeline* {
            RHI::RHIComputePipelineDesc cpDesc{};
            cpDesc.Layout = &layout;
            cpDesc.ComputeShader = bc;
            return RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cpDesc);
        };

        if (m_ProgImageReady) {
            RHI::RHIShaderBytecode clearBC, diceBC;
            if (compileTess("CSClearTessStats", false, clearBC) &&
                compileTess("CSVisBufferTessellateDice", false, diceBC)) {
                m_TessClearStatsImagePSO = createPSO(m_ProgRasterImageLayout, clearBC);
                m_TessDiceImagePSO = createPSO(m_ProgRasterImageLayout, diceBC);
                m_TessImageReady = (m_TessClearStatsImagePSO != nullptr && m_TessDiceImagePSO != nullptr);
            }
        }
        if (m_ProgBufferReady) {
            RHI::RHIShaderBytecode clearBC, diceBC;
            if (compileTess("CSClearTessStats", true, clearBC) &&
                compileTess("CSVisBufferTessellateDice", true, diceBC)) {
                m_TessClearStatsBufferPSO = createPSO(m_ProgRasterBufferLayout, clearBC);
                m_TessDiceBufferPSO = createPSO(m_ProgRasterBufferLayout, diceBC);
                m_TessBufferReady = (m_TessClearStatsBufferPSO != nullptr && m_TessDiceBufferPSO != nullptr);
            }
        }

        return m_TessImageReady || m_TessBufferReady;
    }

    bool VisBufferSWRasterizer::PrepareTessellation(const VisBufferTessDispatchInputs& inputs) {
        m_TessPrepared = false;
        if (!IsTessellationReady() || m_ActiveSlot >= m_Slots.size()) {
            m_Diagnostic = "VISBUFFER_TESS_PREPARE: tessellation dicer unavailable.";
            return false;
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized()) {
            m_Diagnostic = "VISBUFFER_TESS_PREPARE: bindless space9 registry uninitialized.";
            return false;
        }

        const auto& base = inputs.Base;
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(base.Target, useBuffer)) {
            m_Diagnostic = "VISBUFFER_TESS_PREPARE: invalid target.";
            return false;
        }
        if ((useBuffer && !m_TessBufferReady) || (!useBuffer && !m_TessImageReady)) {
            m_Diagnostic = "VISBUFFER_TESS_PREPARE: tessellation PSO unavailable for active storage path.";
            return false;
        }
        if (!base.Instances || !base.Instances->IsValid() || !base.Instances->GetSRV() ||
            !base.SelectedClusters || !base.SelectedClusters->IsValid() || !base.SelectedClusters->GetSRV() ||
            !base.GeometryArena || !base.GeometryArena->IsValid() || !base.GeometryArena->GetSRV()) {
            m_Diagnostic = "VISBUFFER_TESS_PREPARE: missing Instances/SelectedClusters/GeometryArena SRV.";
            return false;
        }
        if (base.UseIndirectQueue &&
            (!base.SWClusterQueue || !base.SWClusterQueue->IsValid() || !base.SWClusterQueue->GetSRV())) {
            m_Diagnostic = "VISBUFFER_TESS_PREPARE: UseIndirectQueue requires valid Queue buffer.";
            return false;
        }

        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.TessSpace8Set || !slot.TessSpace9Set) {
            return false;
        }

        const float clampedDispMag = std::max(0.0f, inputs.DisplacementMagnitude);
        const float clampedEdgePx = std::max(0.5f, inputs.TargetEdgePixels);
        const uint32_t clampedSubdiv = std::clamp(inputs.MaxSubdiv, 1u, 8u);
        uint32_t packedFade = 0u;
        if (inputs.FadeEnd <= 0.0f) {
            packedFade = 0xFFFF0000u; // Explicitly disabled distance fade
        } else {
            const float fsClamped = std::clamp(inputs.FadeStart, 0.0f, 4095.0f);
            const float feClamped = std::clamp(std::max(fsClamped, inputs.FadeEnd), 0.0f, 4095.0f);
            const uint32_t lo = std::min<uint32_t>(0xFFFEu, static_cast<uint32_t>(std::lround(fsClamped * 16.0f)));
            const uint32_t hi = std::min<uint32_t>(0xFFFEu, static_cast<uint32_t>(std::lround(feClamped * 16.0f)));
            packedFade = lo | (hi << 16u);
        }

        VisBufferSWRasterConstants tessC{};
        tessC.ViewProjection = base.ViewProjection;
        tessC.ViewportWidth = base.Target.Width;
        tessC.ViewportHeight = base.Target.Height;
        tessC.ClusterBaseOffset = base.ClusterBaseOffset;
        tessC.ClusterCount = Detail::RasterGroupLimit(base);
        tessC.ModeFlags =
            (base.UseIndirectQueue ? kVisSWRasterModeIndirectQueue : 0u) |
            (base.UseExplicitCullState ? kVisSWRasterModeExplicitCullState : 0u) |
            (m_Desc.EnableStats ? kVisSWRasterModeEnableStats : 0u) |
            (base.DisableEarlyZ ? kVisSWRasterModeDisableEarlyZ : 0u);
        tessC.ExplicitCullState =
            (static_cast<uint32_t>(base.ExplicitCull) & 3u) |
            (base.ExplicitReverseWinding ? 4u : 0u);
        tessC.TilesX = ComputeVisBuffer64TileCountX(base.Target.Width);
        tessC.Reserved0 = packedFade;
        tessC.CameraPosAndNear = glm::vec4(base.CameraPosition, base.NearClip);
        tessC.Reserved1 = glm::uvec4(
            std::bit_cast<uint32_t>(clampedDispMag),
            std::bit_cast<uint32_t>(inputs.DisplacementCenter),
            std::bit_cast<uint32_t>(clampedEdgePx),
            clampedSubdiv);
        if (!slot.TessConstantsBuffer.UpdateData(&tessC, sizeof(tessC))) {
            m_Diagnostic = "VISBUFFER_TESS_PREPARE: failed updating TessConstantsBuffer.";
            return false;
        }

        bool bindOk = true;
        if (useBuffer) {
            bindOk &= (slot.TessBufferSpace2Set != nullptr) &&
                      pool->UpdateBufferRange(slot.TessBufferSpace2Set, 0u, 0u, { base.Target.BufferTarget->GetUAV() }) &&
                      pool->UpdateBufferRange(slot.TessBufferSpace2Set, 1u, 0u, { slot.TessStatsBuffer.GetUAV() });
        } else {
            bindOk &= (slot.TessImageSpace2Set != nullptr) &&
                      pool->UpdateStorageTexture(slot.TessImageSpace2Set, 0u, 0u, base.Target.ImageTarget->GetUAV()) &&
                      pool->UpdateBufferRange(slot.TessImageSpace2Set, 1u, 0u, { slot.TessStatsBuffer.GetUAV() });
        }

        const RHI::RHIBuffer& queueBuf = base.SWClusterQueue ? *base.SWClusterQueue : m_FallbackQueueDummyBuffer;
        const RHI::RHIBuffer& defArenaBuf = (base.DeformedArena && base.DeformedArena->IsValid())
            ? *base.DeformedArena
            : *base.GeometryArena;
        const RHI::RHIBuffer& vgPagePoolBuf = (base.VGPagePool && base.VGPagePool->IsValid())
            ? *base.VGPagePool
            : *base.GeometryArena;
        const std::array<nri::Descriptor*, 6> s8SRVs = {
            base.Instances->GetSRV(),
            base.SelectedClusters->GetSRV(),
            base.GeometryArena->GetSRV(),
            queueBuf.GetSRV(),
            defArenaBuf.GetSRV(),
            vgPagePoolBuf.GetSRV()
        };
        bindOk &= pool->UpdateBufferRange(slot.TessSpace8Set, 0u, 0u, s8SRVs);
        bindOk &= bindless.PopulateSpace9DescriptorSet(*pool, slot.TessSpace9Set);
        if (!bindOk) {
            m_Diagnostic = "VISBUFFER_TESS_PREPARE: descriptor updates failed.";
            return false;
        }

        m_TessPreparedUseBuffer = useBuffer;
        m_TessPreparedUseIndirectQueue = base.UseIndirectQueue;
        m_TessPreparedClusterCount = base.ClusterCount;
        m_TessPreparedQueueArgsOffset = base.QueueDispatchArgsOffsetBytes;

        m_ActiveTessImageNative = useBuffer ? nullptr : base.Target.ImageTarget->GetNative();
        m_ActiveTessBufferNative = useBuffer ? base.Target.BufferTarget->GetNative() : nullptr;
        m_ActiveTessTargetLease = useBuffer ? base.Target.BufferTarget->AcquireLease() : base.Target.ImageTarget->AcquireLease();
        m_ActiveTessInstancesNative = base.Instances->GetNative();
        m_ActiveTessInstancesLease = base.Instances->AcquireLease();
        m_ActiveTessSelectedClustersNative = base.SelectedClusters->GetNative();
        m_ActiveTessSelectedClustersLease = base.SelectedClusters->AcquireLease();
        m_ActiveTessArenaNative = base.GeometryArena->GetNative();
        m_ActiveTessArenaLease = base.GeometryArena->AcquireLease();

        const bool hasDistinctDef = base.DeformedArena && base.DeformedArena->IsValid() &&
                                    base.DeformedArena != base.GeometryArena;
        m_ActiveTessDeformedArenaNative = hasDistinctDef ? base.DeformedArena->GetNative() : nullptr;
        m_ActiveTessDeformedArenaLease = hasDistinctDef ? base.DeformedArena->AcquireLease() : RHI::RHIResourceLease{};

        const bool hasDistinctVG = base.VGPagePool && base.VGPagePool->IsValid() &&
                                   base.VGPagePool != base.GeometryArena;
        m_ActiveTessVGPagePoolNative = hasDistinctVG ? base.VGPagePool->GetNative() : nullptr;
        m_ActiveTessVGPagePoolLease = hasDistinctVG ? base.VGPagePool->AcquireLease() : RHI::RHIResourceLease{};

        m_ActiveTessQueueNative = queueBuf.GetNative();
        m_ActiveTessQueueLease = queueBuf.AcquireLease();
        if (base.QueueDispatchArgs) {
            m_ActiveTessDispatchArgsNative = base.QueueDispatchArgs->GetNative();
            m_ActiveTessDispatchArgsLease = base.QueueDispatchArgs->AcquireLease();
        } else {
            m_ActiveTessDispatchArgsNative = nullptr;
            m_ActiveTessDispatchArgsLease.Reset();
        }

        const uint32_t queuedEstimate = std::min<uint32_t>(std::max(1u, base.ClusterCount), 16384u);
        m_TessDiceQueueBytes = sizeof(VisBufferSWRasterConstants) +
                               sizeof(VisBufferTessStats) +
                               static_cast<uint64_t>(queuedEstimate) * sizeof(uint32_t);
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::TessellationDiceQueue, m_TessDiceQueueBytes);

        m_TessPrepared = true;
        return true;
    }

    bool VisBufferSWRasterizer::DeclareTessellationReads(RenderGraph& graph,
                                                         std::string_view passName,
                                                         const VisBufferTessDispatchInputs& inputs) const {
        if (!IsTessellationReady() || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& base = inputs.Base;
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!graph.DeclareBuffer(passName, slot.TessConstantsBuffer.AcquireLease(),
                                 RHI::RHIAccess::ConstantBuffer, RenderGraph::Access::Read, true) ||
            !graph.DeclareBuffer(passName, slot.TessStatsBuffer.AcquireLease(),
                                 RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false)) {
            return false;
        }
        const RHI::RHIBuffer& queueBuf = base.SWClusterQueue ? *base.SWClusterQueue : m_FallbackQueueDummyBuffer;
        if (!graph.DeclareBuffer(passName, queueBuf.AcquireLease(),
                                 RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true)) {
            return false;
        }
        if (base.QueueDispatchArgs && base.QueueDispatchArgs->IsValid()) {
            if (!graph.DeclareBuffer(passName, base.QueueDispatchArgs->AcquireLease(),
                                     RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true)) {
                return false;
            }
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            (void)graph.DeclareBuffer(passName, bindless.GetMaterialHeapBuffer().AcquireLease(),
                                      RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
            if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                (void)graph.DeclareBuffer(passName, bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(),
                                          RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
            }
            if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
                (void)graph.DeclareBuffer(passName, bindless.GetMaterialReliefHeapBuffer().AcquireLease(),
                                          RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
            }
            for (nri::Descriptor* texSRV : bindless.CollectActiveTextureSRVs()) {
                if (texSRV) {
                    (void)graph.DeclareRead(passName, texSRV);
                }
            }
        }
        return true;
    }

    bool VisBufferSWRasterizer::RecordTessellationDice(RHI::RHICommandBuffer& commands) {
        if (!m_TessPrepared || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        if (!m_TessPreparedUseIndirectQueue && m_TessPreparedClusterCount == 0u) {
            return true;
        }

        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (!pool || !bindless.IsInitialized()) return false;

        commands.KeepAlive(m_ActiveTessTargetLease);
        commands.KeepAlive(slot.TessConstantsBuffer.AcquireLease());
        commands.KeepAlive(slot.TessStatsBuffer.AcquireLease());
        commands.KeepAlive(m_ActiveTessInstancesLease);
        commands.KeepAlive(m_ActiveTessSelectedClustersLease);
        commands.KeepAlive(m_ActiveTessArenaLease);
        if (m_ActiveTessDeformedArenaLease.IsLive()) commands.KeepAlive(m_ActiveTessDeformedArenaLease);
        if (m_ActiveTessVGPagePoolLease.IsLive()) commands.KeepAlive(m_ActiveTessVGPagePoolLease);
        commands.KeepAlive(m_ActiveTessQueueLease);
        if (m_ActiveTessDispatchArgsNative) commands.KeepAlive(m_ActiveTessDispatchArgsLease);
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
        }
        if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialReliefHeapBuffer().AcquireLease());
        }

        if (m_TessPreparedUseBuffer && m_ActiveTessBufferNative) {
            commands.TransitionBuffer(m_ActiveTessBufferNative,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        } else if (!m_TessPreparedUseBuffer && m_ActiveTessImageNative) {
            commands.TransitionTexture(m_ActiveTessImageNative,
                                       RHI::RHIResourceLayout::ShaderResourceStorage,
                                       RHI::RHIResourceLayout::ShaderResourceStorage);
        }

        const bool insideValidatedGraph = RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative());
        if (!insideValidatedGraph) {
            commands.TransitionBuffer(slot.TessStatsBuffer.GetNative(),
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
            commands.TransitionBuffer(m_ActiveTessInstancesNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
            commands.TransitionBuffer(m_ActiveTessSelectedClustersNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
            commands.TransitionBuffer(m_ActiveTessArenaNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
            if (m_ActiveTessDeformedArenaNative) {
                commands.TransitionBuffer(m_ActiveTessDeformedArenaNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
            }
            if (m_ActiveTessVGPagePoolNative) {
                commands.TransitionBuffer(m_ActiveTessVGPagePoolNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
            }
            commands.TransitionBuffer(m_ActiveTessQueueNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
            if (m_ActiveTessDispatchArgsNative) {
                commands.TransitionBuffer(m_ActiveTessDispatchArgsNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ArgumentBuffer,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::Indirect);
            }
        } else {
            commands.TransitionBuffer(slot.TessStatsBuffer.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        }

        RHI::RHIPipelineLayout& layout = m_TessPreparedUseBuffer ? m_ProgRasterBufferLayout : m_ProgRasterImageLayout;
        nri::Pipeline* clearStatsPSO = m_TessPreparedUseBuffer ? m_TessClearStatsBufferPSO : m_TessClearStatsImagePSO;
        nri::Pipeline* dicePSO = m_TessPreparedUseBuffer ? m_TessDiceBufferPSO : m_TessDiceImagePSO;
        nri::DescriptorSet* s2Set = m_TessPreparedUseBuffer ? slot.TessBufferSpace2Set : slot.TessImageSpace2Set;
        if (!clearStatsPSO || !dicePSO || !s2Set || !slot.TessSpace8Set || !slot.TessSpace9Set) {
            return false;
        }

        pool->Bind(commands.GetNative());
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, layout);
        commands.SetRootDescriptor(0u, slot.TessConstantsBuffer.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, s2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.TessSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.TessSpace9Set, nri::BindPoint::COMPUTE);

        if (m_Desc.EnableStats) {
            commands.SetPipeline(clearStatsPSO);
            commands.Dispatch(1u, 1u, 1u);
            commands.TransitionBuffer(slot.TessStatsBuffer.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        }

        commands.SetPipeline(dicePSO);
        if (m_ActiveTessDispatchArgsNative) {
            commands.DispatchIndirect(*m_ActiveTessDispatchArgsNative, m_TessPreparedQueueArgsOffset);
        } else if (m_TessPreparedClusterCount > 0u) {
            Detail::DispatchRasterGroups(commands, m_TessPreparedClusterCount);
        }
        return true;
    }

    bool VisBufferSWRasterizer::ReadbackTessStats(VisBufferTessStats& outStats) const {
        outStats = {};
        if (!IsTessellationReady() || m_ActiveSlot >= m_Slots.size()) return false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.WaitIdle()) return false;

        const auto& statsBuf = m_Slots[m_ActiveSlot].TessStatsBuffer;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = sizeof(VisBufferTessStats);
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "TessStatsReadback";
        RHI::RHIBuffer rb;
        RHI::RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.KeepAlive(statsBuf.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionBuffer(statsBuf.GetNative(),
                             RHI::RHIAccess::ShaderResourceStorage,
                             RHI::RHIAccess::CopySource,
                             RHI::RHIPipelineStage::ComputeShader,
                             RHI::RHIPipelineStage::Copy);
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *statsBuf.GetNative(), 0ull, sizeof(VisBufferTessStats));
        cmd.TransitionBuffer(statsBuf.GetNative(),
                             RHI::RHIAccess::CopySource,
                             RHI::RHIAccess::ShaderResourceStorage,
                             RHI::RHIPipelineStage::Copy,
                             RHI::RHIPipelineStage::ComputeShader);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
        const void* ptr = rb.Map(0ull, sizeof(VisBufferTessStats));
        if (!ptr) return false;
        std::memcpy(&outStats, ptr, sizeof(VisBufferTessStats));
        rb.Unmap();
        return true;
    }

} // namespace Kite
