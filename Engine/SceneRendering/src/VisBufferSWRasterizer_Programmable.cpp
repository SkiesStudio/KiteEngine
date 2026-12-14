#include "VisBufferSWRasterizerInternal.hpp"
#include <Kite/Log.hpp>

#include <bit>

namespace Kite {

    namespace {
        inline constexpr uint32_t kVisSWRasterProgFlagWindBend = 1u << 0;
    }

    void VisBufferSWRasterizer::ShutdownProgrammable() {
        m_ProgPrepared = false;
        m_ProgPreparedUseBuffer = false;
        m_ProgPreparedUseIndirectQueue = false;
        m_ProgPreparedClusterCount = 0u;
        m_ProgPreparedQueueArgsOffset = 0ull;

        m_ActiveProgImageNative = nullptr;
        m_ActiveProgBufferNative = nullptr;
        m_ActiveProgInstancesNative = nullptr;
        m_ActiveProgSelectedClustersNative = nullptr;
        m_ActiveProgArenaNative = nullptr;
        m_ActiveProgDeformedArenaNative = nullptr;
        m_ActiveProgVGPagePoolNative = nullptr;
        m_ActiveProgQueueNative = nullptr;
        m_ActiveProgDispatchArgsNative = nullptr;

        m_ActiveProgTargetLease.Reset();
        m_ActiveProgInstancesLease.Reset();
        m_ActiveProgSelectedClustersLease.Reset();
        m_ActiveProgArenaLease.Reset();
        m_ActiveProgDeformedArenaLease.Reset();
        m_ActiveProgVGPagePoolLease.Reset();
        m_ActiveProgQueueLease.Reset();
        m_ActiveProgDispatchArgsLease.Reset();

        m_ProgRasterImagePSO = nullptr;
        m_ProgRasterBufferPSO = nullptr;
        m_ProgRasterImageLayout.Shutdown();
        m_ProgRasterBufferLayout.Shutdown();
        m_ProgImageReady = false;
        m_ProgBufferReady = false;
    }

    bool VisBufferSWRasterizer::CreateProgrammablePipelines() {
        m_ProgImageReady = false;
        m_ProgBufferReady = false;

        auto& device = RHI::RHIDevice::Get();
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        m_Space9Budget = bindless.IsInitialized()
            ? bindless.GetTierBudget()
            : RHI::RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
        if (!m_Space9Budget.Supported) {
            m_Space9Budget.MaxTextures2D = 256u;
            m_Space9Budget.MaxTexturesCube = 8u;
            m_Space9Budget.MaxTextures2DArray = 16u;
            m_Space9Budget.MaxSamplers = RHI::kBindlessMaxSamplers;
            m_Space9Budget.MaxMaterials = 64u;
        }

        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };
        nri::DescriptorRangeDesc s8Range{ 0u, 6u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
        std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
        RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, s9Ranges, cs);

        auto buildProgLayout = [&](nri::DescriptorType u0Type, RHI::RHIPipelineLayout& outLayout) -> bool {
            std::array<nri::DescriptorRangeDesc, 2> s2Ranges{};
            s2Ranges[0] = { 0u, 1u, u0Type, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[1] = { 1u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

            std::array<nri::DescriptorSetDesc, 3> sets{};
            sets[0] = { 2u, s2Ranges.data(), static_cast<uint32_t>(s2Ranges.size()) };
            sets[1] = { 8u, &s8Range, 1u };
            sets[2] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()) };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootDescriptors = &rootCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = sets.data();
            pl.descriptorSetNum = static_cast<uint32_t>(sets.size());
            pl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = cs;
            autoCheck.RootDescriptors.push_back(rootCB);
            autoCheck.DescriptorSets.push_back({ 2u, { s2Ranges[0], s2Ranges[1] } });
            autoCheck.DescriptorSets.push_back({ 8u, { s8Range } });
            autoCheck.DescriptorSets.push_back({ 9u, { s9Ranges.begin(), s9Ranges.end() } });
            const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VisibilityResolveCompute);
            if (!val.Valid) {
                return false;
            }
            return outLayout.Init(pl);
        };

        RHI::LoadedShaderSource progSrc;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisBufferSWRasterProgrammable.hlsl", progSrc, &loadErr)) {
            KITE_CORE_WARN("VisBufferSWRasterizer: failed loading VisBufferSWRasterProgrammable.hlsl ({0})", loadErr);
            return false;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        const auto fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        const std::string cubeCapStr = std::to_string(std::max(4u, m_Space9Budget.MaxTexturesCube));

        auto compileProg = [&](bool useBufferFallback, RHI::RHIShaderBytecode& outBytecode) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = progSrc.Source;
            cd.SourcePath = "VisBufferSWRasterProgrammable.hlsl";
            cd.IncludeDirs = progSrc.IncludeDirs;
            cd.EntryPoint = "CSVisBufferSWRasterProgrammable";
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
                KITE_CORE_WARN("VisBufferSWRasterizer: VisBufferSWRasterProgrammable compile failed ({0})", res.ErrorMessage);
                return false;
            }
            outBytecode = res.Bytecode;
            return true;
        };

        auto createPSO = [&](RHI::RHIPipelineLayout& layout, const RHI::RHIShaderBytecode& csBC) -> nri::Pipeline* {
            RHI::RHIComputePipelineDesc cpDesc{};
            cpDesc.Layout = &layout;
            cpDesc.ComputeShader = csBC;
            return RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cpDesc);
        };

        if (m_ImageReady && buildProgLayout(nri::DescriptorType::STORAGE_TEXTURE, m_ProgRasterImageLayout)) {
            RHI::RHIShaderBytecode csBC;
            if (compileProg(false, csBC)) {
                m_ProgRasterImagePSO = createPSO(m_ProgRasterImageLayout, csBC);
                m_ProgImageReady = (m_ProgRasterImagePSO != nullptr);
            }
        }
        if (m_BufferReady && buildProgLayout(nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, m_ProgRasterBufferLayout)) {
            RHI::RHIShaderBytecode csBC;
            if (compileProg(true, csBC)) {
                m_ProgRasterBufferPSO = createPSO(m_ProgRasterBufferLayout, csBC);
                m_ProgBufferReady = (m_ProgRasterBufferPSO != nullptr);
            }
        }

        return m_ProgImageReady || m_ProgBufferReady;
    }

    bool VisBufferSWRasterizer::PrepareProgrammable(const VisBufferSWDispatchInputs& inputs,
                                                    float timeSec,
                                                    float windStrength,
                                                    float windFreq) {
        m_ProgPrepared = false;
        if (!IsProgrammableReady() || m_ActiveSlot >= m_Slots.size()) {
            m_Diagnostic = "VISBUFFER_PROG_SWRASTER_PREPARE: programmable SW rasterizer unavailable.";
            return false;
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized()) {
            m_Diagnostic = "VISBUFFER_PROG_SWRASTER_PREPARE: bindless space9 registry uninitialized.";
            return false;
        }

        bool useBuffer = false;
        if (!ResolveUseBufferFallback(inputs.Target, useBuffer)) {
            m_Diagnostic = "VISBUFFER_PROG_SWRASTER_PREPARE: invalid target.";
            return false;
        }
        if ((useBuffer && !m_ProgBufferReady) || (!useBuffer && !m_ProgImageReady)) {
            m_Diagnostic = "VISBUFFER_PROG_SWRASTER_PREPARE: programmable PSO unavailable for active storage path.";
            return false;
        }
        if (!inputs.Instances || !inputs.Instances->IsValid() || !inputs.Instances->GetSRV() ||
            !inputs.SelectedClusters || !inputs.SelectedClusters->IsValid() || !inputs.SelectedClusters->GetSRV() ||
            !inputs.GeometryArena || !inputs.GeometryArena->IsValid() || !inputs.GeometryArena->GetSRV()) {
            m_Diagnostic = "VISBUFFER_PROG_SWRASTER_PREPARE: missing Instances/SelectedClusters/GeometryArena SRV.";
            return false;
        }
        if (inputs.UseIndirectQueue &&
            (!inputs.SWClusterQueue || !inputs.SWClusterQueue->IsValid() || !inputs.SWClusterQueue->GetSRV())) {
            m_Diagnostic = "VISBUFFER_PROG_SWRASTER_PREPARE: UseIndirectQueue requires valid Queue buffer.";
            return false;
        }

        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.ProgRasterSpace8Set || !slot.ProgRasterSpace9Set) {
            return false;
        }

        VisBufferSWRasterConstants rasterC{};
        rasterC.ViewProjection = inputs.ViewProjection;
        rasterC.ViewportWidth = inputs.Target.Width;
        rasterC.ViewportHeight = inputs.Target.Height;
        rasterC.ClusterBaseOffset = inputs.ClusterBaseOffset;
        rasterC.ClusterCount = Detail::RasterGroupLimit(inputs);
        rasterC.ModeFlags =
            (inputs.UseIndirectQueue ? kVisSWRasterModeIndirectQueue : 0u) |
            (inputs.UseExplicitCullState ? kVisSWRasterModeExplicitCullState : 0u) |
            (m_Desc.EnableStats ? kVisSWRasterModeEnableStats : 0u) |
            (inputs.DisableEarlyZ ? kVisSWRasterModeDisableEarlyZ : 0u);
        rasterC.ExplicitCullState =
            (static_cast<uint32_t>(inputs.ExplicitCull) & 3u) |
            (inputs.ExplicitReverseWinding ? 4u : 0u);
        rasterC.TilesX = ComputeVisBuffer64TileCountX(inputs.Target.Width);
        rasterC.CameraPosAndNear = glm::vec4(inputs.CameraPosition, inputs.NearClip);
        rasterC.Reserved1 = glm::uvec4(
            std::bit_cast<uint32_t>(timeSec),
            std::bit_cast<uint32_t>(std::max(0.0f, windStrength)),
            std::bit_cast<uint32_t>(std::max(0.1f, windFreq)),
            (windStrength > 1e-4f) ? kVisSWRasterProgFlagWindBend : 0u);
        if (!slot.ProgRasterConstantsBuffer.UpdateData(&rasterC, sizeof(rasterC))) {
            m_Diagnostic = "VISBUFFER_PROG_SWRASTER_PREPARE: failed updating ProgRasterConstantsBuffer.";
            return false;
        }

        bool bindOk = true;
        if (useBuffer) {
            bindOk &= (slot.ProgRasterBufferSpace2Set != nullptr) &&
                      pool->UpdateBufferRange(slot.ProgRasterBufferSpace2Set, 0u, 0u, { inputs.Target.BufferTarget->GetUAV() }) &&
                      pool->UpdateBufferRange(slot.ProgRasterBufferSpace2Set, 1u, 0u, { slot.StatsBuffer.GetUAV() });
        } else {
            bindOk &= (slot.ProgRasterImageSpace2Set != nullptr) &&
                      pool->UpdateStorageTexture(slot.ProgRasterImageSpace2Set, 0u, 0u, inputs.Target.ImageTarget->GetUAV()) &&
                      pool->UpdateBufferRange(slot.ProgRasterImageSpace2Set, 1u, 0u, { slot.StatsBuffer.GetUAV() });
        }

        const RHI::RHIBuffer& queueBuf = inputs.SWClusterQueue ? *inputs.SWClusterQueue : m_FallbackQueueDummyBuffer;
        const RHI::RHIBuffer& defArenaBuf = (inputs.DeformedArena && inputs.DeformedArena->IsValid())
            ? *inputs.DeformedArena
            : *inputs.GeometryArena;
        const RHI::RHIBuffer& vgPagePoolBuf = (inputs.VGPagePool && inputs.VGPagePool->IsValid())
            ? *inputs.VGPagePool
            : *inputs.GeometryArena;
        const std::array<nri::Descriptor*, 6> s8SRVs = {
            inputs.Instances->GetSRV(),
            inputs.SelectedClusters->GetSRV(),
            inputs.GeometryArena->GetSRV(),
            queueBuf.GetSRV(),
            defArenaBuf.GetSRV(),
            vgPagePoolBuf.GetSRV()
        };
        bindOk &= pool->UpdateBufferRange(slot.ProgRasterSpace8Set, 0u, 0u, s8SRVs);
        bindOk &= bindless.PopulateSpace9DescriptorSet(*pool, slot.ProgRasterSpace9Set);
        if (!bindOk) {
            m_Diagnostic = "VISBUFFER_PROG_SWRASTER_PREPARE: descriptor updates failed.";
            return false;
        }

        m_ProgPreparedUseBuffer = useBuffer;
        m_ProgPreparedUseIndirectQueue = inputs.UseIndirectQueue;
        m_ProgPreparedClusterCount = inputs.ClusterCount;
        m_ProgPreparedQueueArgsOffset = inputs.QueueDispatchArgsOffsetBytes;

        m_ActiveProgImageNative = useBuffer ? nullptr : inputs.Target.ImageTarget->GetNative();
        m_ActiveProgBufferNative = useBuffer ? inputs.Target.BufferTarget->GetNative() : nullptr;
        m_ActiveProgTargetLease = useBuffer ? inputs.Target.BufferTarget->AcquireLease() : inputs.Target.ImageTarget->AcquireLease();
        m_ActiveProgInstancesNative = inputs.Instances->GetNative();
        m_ActiveProgInstancesLease = inputs.Instances->AcquireLease();
        m_ActiveProgSelectedClustersNative = inputs.SelectedClusters->GetNative();
        m_ActiveProgSelectedClustersLease = inputs.SelectedClusters->AcquireLease();
        m_ActiveProgArenaNative = inputs.GeometryArena->GetNative();
        m_ActiveProgArenaLease = inputs.GeometryArena->AcquireLease();
        const bool hasDistinctDef = inputs.DeformedArena && inputs.DeformedArena->IsValid() &&
                                    inputs.DeformedArena != inputs.GeometryArena;
        m_ActiveProgDeformedArenaNative = hasDistinctDef ? inputs.DeformedArena->GetNative() : nullptr;
        m_ActiveProgDeformedArenaLease = hasDistinctDef ? inputs.DeformedArena->AcquireLease() : RHI::RHIResourceLease{};
        const bool hasDistinctVG = inputs.VGPagePool && inputs.VGPagePool->IsValid() &&
                                   inputs.VGPagePool != inputs.GeometryArena;
        m_ActiveProgVGPagePoolNative = hasDistinctVG ? inputs.VGPagePool->GetNative() : nullptr;
        m_ActiveProgVGPagePoolLease = hasDistinctVG ? inputs.VGPagePool->AcquireLease() : RHI::RHIResourceLease{};
        m_ActiveProgQueueNative = queueBuf.GetNative();
        m_ActiveProgQueueLease = queueBuf.AcquireLease();
        if (inputs.QueueDispatchArgs) {
            m_ActiveProgDispatchArgsNative = inputs.QueueDispatchArgs->GetNative();
            m_ActiveProgDispatchArgsLease = inputs.QueueDispatchArgs->AcquireLease();
        } else {
            m_ActiveProgDispatchArgsNative = nullptr;
            m_ActiveProgDispatchArgsLease.Reset();
        }

        m_ProgPrepared = true;
        return true;
    }

    bool VisBufferSWRasterizer::DeclareProgrammableRasterReads(RenderGraph& graph,
                                                               std::string_view passName,
                                                               const VisBufferSWDispatchInputs& inputs) const {
        if (!IsProgrammableReady() || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!graph.DeclareBuffer(passName, slot.ProgRasterConstantsBuffer.AcquireLease(),
                                 RHI::RHIAccess::ConstantBuffer, RenderGraph::Access::Read, true)) {
            return false;
        }
        const RHI::RHIBuffer& queueBuf = inputs.SWClusterQueue ? *inputs.SWClusterQueue : m_FallbackQueueDummyBuffer;
        if (!graph.DeclareBuffer(passName, queueBuf.AcquireLease(),
                                 RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true)) {
            return false;
        }
        if (inputs.QueueDispatchArgs && inputs.QueueDispatchArgs->IsValid()) {
            if (!graph.DeclareBuffer(passName, inputs.QueueDispatchArgs->AcquireLease(),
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

    bool VisBufferSWRasterizer::RecordProgrammableRaster(RHI::RHICommandBuffer& commands) {
        if (!m_ProgPrepared || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        if (!m_ProgPreparedUseIndirectQueue && m_ProgPreparedClusterCount == 0u) {
            return true;
        }

        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (!pool || !bindless.IsInitialized()) return false;

        commands.KeepAlive(m_ActiveProgTargetLease);
        commands.KeepAlive(slot.ProgRasterConstantsBuffer.AcquireLease());
        commands.KeepAlive(slot.StatsBuffer.AcquireLease());
        commands.KeepAlive(m_ActiveProgInstancesLease);
        commands.KeepAlive(m_ActiveProgSelectedClustersLease);
        commands.KeepAlive(m_ActiveProgArenaLease);
        if (m_ActiveProgDeformedArenaLease.IsLive()) commands.KeepAlive(m_ActiveProgDeformedArenaLease);
        if (m_ActiveProgVGPagePoolLease.IsLive()) commands.KeepAlive(m_ActiveProgVGPagePoolLease);
        commands.KeepAlive(m_ActiveProgQueueLease);
        if (m_ActiveProgDispatchArgsNative) commands.KeepAlive(m_ActiveProgDispatchArgsLease);
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
        }
        if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialReliefHeapBuffer().AcquireLease());
        }

        if (m_ProgPreparedUseBuffer && m_ActiveProgBufferNative) {
            commands.TransitionBuffer(m_ActiveProgBufferNative,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        } else if (!m_ProgPreparedUseBuffer && m_ActiveProgImageNative) {
            commands.TransitionTexture(m_ActiveProgImageNative,
                                       RHI::RHIResourceLayout::ShaderResourceStorage,
                                       RHI::RHIResourceLayout::ShaderResourceStorage);
        }
        commands.TransitionBuffer(slot.StatsBuffer.GetNative(),
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader,
                                  RHI::RHIPipelineStage::ComputeShader);

        RHI::RHIPipelineLayout& layout = m_ProgPreparedUseBuffer ? m_ProgRasterBufferLayout : m_ProgRasterImageLayout;
        nri::Pipeline* pso = m_ProgPreparedUseBuffer ? m_ProgRasterBufferPSO : m_ProgRasterImagePSO;
        nri::DescriptorSet* s2Set = m_ProgPreparedUseBuffer ? slot.ProgRasterBufferSpace2Set : slot.ProgRasterImageSpace2Set;
        if (!pso || !s2Set || !slot.ProgRasterSpace8Set || !slot.ProgRasterSpace9Set) {
            return false;
        }

        pool->Bind(commands.GetNative());
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, layout);
        commands.SetPipeline(pso);
        commands.SetRootDescriptor(0u, slot.ProgRasterConstantsBuffer.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, s2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.ProgRasterSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.ProgRasterSpace9Set, nri::BindPoint::COMPUTE);

        if (m_ActiveProgDispatchArgsNative) {
            commands.DispatchIndirect(*m_ActiveProgDispatchArgsNative, m_ProgPreparedQueueArgsOffset);
        } else if (m_ProgPreparedClusterCount > 0u) {
            Detail::DispatchRasterGroups(commands, m_ProgPreparedClusterCount);
        }

        return true;
    }

} // namespace Kite
