#include "RayTracedShadowPass.hpp"
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace Kite::Passes {
    using namespace RHI;

    namespace {
        const RTSVGFPassNames kShadowSVGFNames{
            "RTShadowTemporal",
            "RTShadowAtrous0",
            "RTShadowAtrous1",
            "RTShadowAtrous2"
        };

        float SafeSolarTanRadius(const RenderDirectionalLight& sun) {
            const float rad = std::clamp(sun.SolarAngularRadius, 0.0f, glm::radians(8.0f));
            return std::tan(rad);
        }

        uint32_t CountPipelineDwords(const nri::PipelineLayoutDesc& desc) {
            uint32_t dwords = desc.rootDescriptorNum * 2u;
            for (uint32_t i = 0u; i < desc.rootConstantNum; ++i) {
                dwords += (desc.rootConstants[i].size + 3u) / 4u;
            }
            dwords += desc.descriptorSetNum;
            return dwords;
        }
    } // namespace

    bool RayTracedShadowPass::Init(const RHIDevice& device) {
        Shutdown();
        const auto& caps = device.GetCapabilities();
        if (!caps.IsRayTracingSupported || !caps.SupportsRayQuery || !caps.SupportsShaderModel66 ||
            !device.HasRayTracingInterface()) {
            return false;
        }

        if (!m_Denoiser.Init(device, "RTShadowSVGF")) {
            return false;
        }

        auto& bindless = RHIBindlessRegistry::Get();
        m_Space9Budget = bindless.IsInitialized()
            ? bindless.GetTierBudget()
            : RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
        if (!m_Space9Budget.Supported) {
            m_Space9Budget.MaxTextures2D = 256u;
            m_Space9Budget.MaxTexturesCube = 8u;
            m_Space9Budget.MaxTextures2DArray = 16u;
            m_Space9Budget.MaxSamplers = kBindlessMaxSamplers;
            m_Space9Budget.MaxMaterials = 64u;
        }
        const std::vector<RHIShaderMacro> csMacros = {
            { "KITE_BINDLESS_CUBE_CAPACITY", std::to_string((std::max)(4u, m_Space9Budget.MaxTexturesCube)) }
        };

        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("RayTracedShadows.hlsl", shaderPath, shaderSource, "RayTracedShadowPass")) {
            Shutdown();
            return false;
        }
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSMain", RHIShaderStage::Compute,
                                     m_TraceShader, "RayTracedShadowPass CS", csMacros, nullptr, "6_6")) {
            Shutdown();
            return false;
        }

        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };
        std::array<nri::DescriptorRangeDesc, 3> s1Ranges{};
        s1Ranges[0] = { 0u, 2u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
        s1Ranges[1] = { 2u, 1u, nri::DescriptorType::ACCELERATION_STRUCTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[2] = { 3u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };

        nri::DescriptorRangeDesc s2Range{
            0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE
        };

        std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
        RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, s9Ranges, nri::StageBits::COMPUTE_SHADER);

        std::array<nri::DescriptorSetDesc, 3> sets{};
        sets[0] = { 1u, s1Ranges.data(), static_cast<uint32_t>(s1Ranges.size()), nri::DescriptorSetBits::NONE };
        sets[1] = { 2u, &s2Range, 1u, nri::DescriptorSetBits::NONE };
        sets[2] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()), nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0u;
        layoutDesc.rootDescriptors = &rootCB;
        layoutDesc.rootDescriptorNum = 1u;
        layoutDesc.descriptorSets = sets.data();
        layoutDesc.descriptorSetNum = static_cast<uint32_t>(sets.size());
        layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        m_RootSignatureDwords = CountPipelineDwords(layoutDesc);
        if (m_RootSignatureDwords > 64u || !m_PipelineLayout.Init(layoutDesc)) {
            Shutdown();
            return false;
        }

        RHIComputePipelineDesc psoDesc{ &m_PipelineLayout, m_TraceShader };
        m_TracePipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(psoDesc);
        if (!m_TracePipeline) {
            Shutdown();
            return false;
        }

        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(
            ComputeSpace9TextureDescriptorCount(m_Space9Budget) + 64u, 8u);
        ringDesc.PoolDesc.MaxSamplers = std::max(64u, m_Space9Budget.MaxSamplers + 16u);
        ringDesc.PoolDesc.MaxStructuredBuffers = 16u;
        ringDesc.PoolDesc.MaxStorageTextures = 8u;
        ringDesc.PoolDesc.MaxAccelerationStructures = 4u;
        ringDesc.MinSlots = 3u;
        ringDesc.MaxSlots = 8u;
        ringDesc.DebugName = "RTShadowPass_DescRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                outSets.resize(3u, nullptr);
                outSets[0] = pool.AllocateDescriptorSet(m_PipelineLayout, 0u);
                outSets[1] = pool.AllocateDescriptorSet(m_PipelineLayout, 1u);
                outSets[2] = pool.AllocateDescriptorSet(m_PipelineLayout, 2u);
                return outSets[0] != nullptr && outSets[1] != nullptr && outSets[2] != nullptr;
            })) {
            Shutdown();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    void RayTracedShadowPass::Shutdown() {
        m_Frame.reset();
        m_ActiveViewState = nullptr;
        m_DenoisedResources = {};
        m_Plan = {};
        m_Recorder.Reset();
        m_DescriptorRing.Shutdown();
        m_TracePipeline = nullptr;
        m_PipelineLayout.Shutdown();
        m_TraceShader = {};
        m_Denoiser.Shutdown();
        m_RootSignatureDwords = 0u;
        m_Initialized = false;
    }

    void RayTracedShadowPass::BuildActiveLightPlan() {
        m_Plan = {};
        m_PlannedLocalCount = 0u;
        if (!m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->World || !m_Frame->Camera || !m_Frame->Settings) {
            return;
        }
        const auto& world = *m_Frame->World;
        const auto& settings = *m_Frame->Settings;
        if (!settings.EnableShadows || !settings.EnableRayTracing || !settings.EnableRTShadows) {
            return;
        }
        if (!m_Frame->ASManager || !m_Frame->ASManager->GetTLAS().IsValid() ||
            m_Frame->ASManager->GetTelemetry().TLASInstanceCount == 0u) {
            return;
        }

        const glm::vec3 tlOffset = world.HasViewOrigin ? glm::vec3(0.0f) : glm::vec3(world.ViewOriginD);
        const glm::vec3 camTLAS = (world.HasViewOrigin
            ? m_Frame->Camera->MakeRelativeToOrigin(world.ViewOriginD).GetPosition()
            : m_Frame->Camera->GetPosition()) - tlOffset;

        m_Plan.MaxRayDistance = std::max(1.0f, settings.RayTracingMaxDistance);
        if (world.DirectionalLight && world.DirectionalLight->CastsShadows) {
            m_Plan.MaskFlags |= 1u;
        }

        struct LocalCandidate {
            float DistSq = 0.0f;
            uint32_t Key = 0xFFFFFFFFu;
            RTLocalShadowLightGPU GPU{};
        };
        std::vector<LocalCandidate> candidates;
        const float maxLocalRange = std::max(5.0f, settings.RTShadowMaxLocalDistance);

        uint32_t pointSlot = 0u;
        for (const auto& pt : world.PointLights) {
            const uint32_t slot = pointSlot++;
            if (slot >= 16u || !pt.Shadows.CastShadows || pt.Radius <= 0.0f) continue;
            const glm::vec3 relPos = pt.Position - tlOffset;
            const float dSq = glm::dot(relPos - camTLAS, relPos - camTLAS);
            if (dSq > (maxLocalRange + pt.Radius) * (maxLocalRange + pt.Radius)) continue;
            LocalCandidate c{};
            c.DistSq = dSq;
            c.Key = (1u << 8u) | (slot & 0xFFu);
            c.GPU.PositionAndRange = glm::vec4(relPos, pt.Radius);
            c.GPU.DirAndSourceRadius = glm::vec4(0.0f, -1.0f, 0.0f, std::clamp(pt.Shadows.FilterRadius * 0.05f, 0.02f, 0.5f));
            c.GPU.ConeAndType = glm::vec4(-1.0f, 1.0f, 0.0f, 0.0f);
            candidates.push_back(c);
        }

        uint32_t spotSlot = 0u;
        for (const auto& sp : world.SpotLights) {
            const uint32_t slot = spotSlot++;
            if (slot >= 16u || !sp.Shadows.CastShadows || sp.Range <= 0.0f) continue;
            const glm::vec3 relPos = sp.Position - tlOffset;
            const float dSq = glm::dot(relPos - camTLAS, relPos - camTLAS);
            if (dSq > (maxLocalRange + sp.Range) * (maxLocalRange + sp.Range)) continue;
            LocalCandidate c{};
            c.DistSq = dSq;
            c.Key = (2u << 8u) | (slot & 0xFFu);
            c.GPU.PositionAndRange = glm::vec4(relPos, sp.Range);
            const glm::vec3 dir = glm::dot(sp.Direction, sp.Direction) > 1e-12f
                ? glm::normalize(sp.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
            c.GPU.DirAndSourceRadius = glm::vec4(dir, std::clamp(sp.Shadows.FilterRadius * 0.05f, 0.02f, 0.5f));
            c.GPU.ConeAndType = glm::vec4(std::cos(glm::radians(std::clamp(sp.OuterAngle, 1.0f, 89.0f))), 2.0f, 0.0f, 0.0f);
            candidates.push_back(c);
        }

        uint32_t rectSlot = 0u;
        for (const auto& rc : world.RectLights) {
            const uint32_t slot = rectSlot++;
            if (slot >= 16u || !rc.Shadows.CastShadows || rc.Range <= 0.0f) continue;
            const glm::vec3 relPos = rc.Position - tlOffset;
            const float dSq = glm::dot(relPos - camTLAS, relPos - camTLAS);
            if (dSq > (maxLocalRange + rc.Range) * (maxLocalRange + rc.Range)) continue;
            LocalCandidate c{};
            c.DistSq = dSq;
            c.Key = (3u << 8u) | (slot & 0xFFu);
            c.GPU.PositionAndRange = glm::vec4(relPos, rc.Range);
            const glm::vec3 dir = glm::dot(rc.Direction, rc.Direction) > 1e-12f
                ? glm::normalize(rc.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
            const float radius = std::clamp(0.25f * (rc.Width + rc.Height), 0.04f, 1.5f);
            c.GPU.DirAndSourceRadius = glm::vec4(dir, radius);
            c.GPU.ConeAndType = glm::vec4(-1.0f, 3.0f, rc.Width, rc.Height);
            candidates.push_back(c);
        }

        std::sort(candidates.begin(), candidates.end(), [](const LocalCandidate& a, const LocalCandidate& b) {
            return a.DistSq < b.DistSq;
        });

        for (size_t i = 0u; i < candidates.size() && i < 2u; ++i) {
            m_PlannedLocalLights[i] = candidates[i].GPU;
            if (i == 0u) {
                m_Plan.LocalSlotKey0 = candidates[i].Key;
                m_Plan.MaskFlags |= 2u;
            } else {
                m_Plan.LocalSlotKey1 = candidates[i].Key;
                m_Plan.MaskFlags |= 4u;
            }
            ++m_PlannedLocalCount;
        }

        m_Plan.Enabled = (m_Plan.MaskFlags != 0u);
    }

    void RayTracedShadowPass::SetFrameInputs(RayTracedShadowBinding binding) {
        m_Frame = std::move(binding);
        m_ActiveViewState = nullptr;
        m_DenoisedResources = {};
        BuildActiveLightPlan();
        if (m_Plan.Enabled && IsInitialized()) {
            m_ActiveViewState = m_Denoiser.EnsureViewState(
                m_Frame->ViewKey, m_Frame->Width, m_Frame->Height, m_Frame->FrameIndex);
            if (!m_ActiveViewState) {
                m_Plan.Enabled = false;
            }
        }
    }

    RenderPassResult RayTracedShadowPass::Configure(const RenderPassContext& context) {
        if (!IsInitialized()) {
            if (m_Frame.has_value() && m_Frame->OutResolvedMaskRes) *m_Frame->OutResolvedMaskRes = UINT32_MAX;
            return { RenderPassStatus::Disabled, "RayTracedShadows: uninitialized or RayQuery unavailable" };
        }
        if (!m_Frame.has_value() || !m_Plan.Enabled) {
            if (m_Frame.has_value() && m_Frame->OutResolvedMaskRes) *m_Frame->OutResolvedMaskRes = UINT32_MAX;
            return { RenderPassStatus::Disabled, "RayTracedShadows: disabled or no shadow-casting lights / empty TLAS" };
        }
        if (!context.Capabilities.Compute || !context.Capabilities.StorageTextures || !m_Frame->SceneDepthTex ||
            !m_Frame->SceneDepthTex->IsValid()) {
            return RenderPassResult::Failed("RayTracedShadows: missing scene depth or compute capabilities");
        }
        m_ActiveViewState = m_Denoiser.EnsureViewState(
            m_Frame->ViewKey, m_Frame->Width, m_Frame->Height, m_Frame->FrameIndex);
        if (!m_ActiveViewState) {
            return RenderPassResult::Failed("RayTracedShadows: failed allocating SVGF view state");
        }
        return {};
    }

    void RayTracedShadowPass::Declare(RenderGraph& graph) {
        if (!m_Plan.Enabled || !m_ActiveViewState || !m_Frame.has_value() || !m_Frame->ASManager) return;
        const auto& tlas = m_Frame->ASManager->GetTLAS();
        if (!tlas.IsValid()) return;

        RTSVGFDeclareInputs svgfIn{};
        svgfIn.Passes = kShadowSVGFNames;
        svgfIn.SceneDepth = m_Frame->SceneDepth;
        svgfIn.SceneNormal = m_Frame->SceneNormal;
        svgfIn.HasVelocity = false;
        svgfIn.UseExternalRawSignal = false;
        const std::string rawSignalName = "RTShadowSVGF_Raw";
        auto rawSigRes = graph.Import(rawSignalName.c_str(), m_ActiveViewState->RawSignal.GetNative(), false);
        svgfIn.UseExternalRawSignal = true;
        svgfIn.ExternalRawSignal = rawSigRes;

        std::vector<RenderGraph::Use> traceUses{
            { m_Frame->SceneDepth, RHIResourceLayout::ShaderResource },
            { rawSigRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write }
        };
        if (m_Frame->SceneNormal != UINT32_MAX) {
            traceUses.push_back({ m_Frame->SceneNormal, RHIResourceLayout::ShaderResource });
        }
        std::vector<std::string> deps = m_Frame->AfterPasses;
        deps.emplace_back(m_Frame->ASManager->StagePass().GetName());
        graph.AddPass(GetName(), std::move(traceUses), std::move(deps));

        graph.DeclareAccelerationStructure(GetName(), tlas.AcquireLease(),
                                           RHIAccess::AccelerationStructureRead,
                                           RenderGraph::Access::Read, false, "RayTracingTLAS");
        const auto& meta = m_Frame->ASManager->GetInstanceMetaBuffer();
        const auto& geoV = m_Frame->ASManager->GetGeoVertexBuffer();
        const auto& geoI = m_Frame->ASManager->GetGeoIndexBuffer();
        if (meta.IsValid()) {
            graph.DeclareBuffer(GetName(), meta.AcquireLease(), RHIAccess::ShaderResourceRead,
                                RenderGraph::Access::Read, true, "RTInstanceMeta");
        }
        if (geoV.IsValid()) {
            graph.DeclareBuffer(GetName(), geoV.AcquireLease(), RHIAccess::ShaderResourceRead,
                                RenderGraph::Access::Read, true, "RTGeoVertices");
        }
        if (geoI.IsValid()) {
            graph.DeclareBuffer(GetName(), geoI.AcquireLease(), RHIAccess::ShaderResourceRead,
                                RenderGraph::Access::Read, true, "RTGeoIndices");
        }

        m_DenoisedResources = m_Denoiser.Declare(graph, *m_ActiveViewState, svgfIn);
        if (m_Frame->OutResolvedMaskRes) {
            *m_Frame->OutResolvedMaskRes = m_DenoisedResources.ResolvedSignal;
        }
    }

    RenderPassResult RayTracedShadowPass::Prepare(const RenderPassContext& context) {
        if (!m_Plan.Enabled || !m_ActiveViewState || !m_Frame.has_value() || !context.Graph) {
            return RenderPassResult::Failed("RayTracedShadows: invalid frame state in Prepare");
        }
        m_Recorder.Reset(&context);
        if (!m_Recorder.PrepareUniform(GetName(), sizeof(RTShadowConstants)) ||
            !m_Denoiser.Prepare(m_Recorder, kShadowSVGFNames)) {
            return RenderPassResult::Failed("RayTracedShadows: uniform preparation failed");
        }
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto* prefilterFallback = RHIMaterial::GetDefaultPrefilterCubemap().get();
        if (blackTex && blackTex->IsValid() && blackTex->GetSRV() &&
            !context.Graph->DeclareRead(GetName(), blackTex->GetSRV())) {
            return RenderPassResult::Failed("RayTracedShadows: black fallback declare failed: " + context.Graph->GetError());
        }
        if (prefilterFallback && prefilterFallback->IsValid() && prefilterFallback->GetSRV() &&
            !context.Graph->DeclareRead(GetName(), prefilterFallback->GetSRV())) {
            return RenderPassResult::Failed("RayTracedShadows: cube fallback declare failed: " + context.Graph->GetError());
        }
        auto& bindless = RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            if (bindless.GetMaterialHeapBuffer().IsValid() &&
                !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialHeapBuffer().AcquireLease(),
                                              RHIAccess::ShaderResourceRead)) {
                return RenderPassResult::Failed("RayTracedShadows: space9 material heap declare failed");
            }
            if (bindless.GetMaterialGraphParamHeapBuffer().IsValid() &&
                !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(),
                                              RHIAccess::ShaderResourceRead)) {
                return RenderPassResult::Failed("RayTracedShadows: space9 graph heap declare failed");
            }
            if (bindless.GetMaterialReliefHeapBuffer().IsValid() &&
                !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialReliefHeapBuffer().AcquireLease(),
                                              RHIAccess::ShaderResourceRead)) {
                return RenderPassResult::Failed("RayTracedShadows: space9 relief heap declare failed");
            }
            for (nri::Descriptor* srv : bindless.CollectActiveTextureSRVs()) {
                if (srv && !context.Graph->DeclareRead(GetName(), srv)) {
                    return RenderPassResult::Failed("RayTracedShadows: space9 texture declare failed");
                }
            }
        }
        return {};
    }

    RenderPassResult RayTracedShadowPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_ActiveViewState || !m_Frame->ASManager) {
            return RenderPassResult::Failed("RayTracedShadows: missing command buffer or AS manager");
        }
        if (!m_DescriptorRing.EnsureIdleSlot(false)) {
            return RenderPassResult::Failed("RayTracedShadows: descriptor ring busy");
        }
        m_Recorder.SetContext(&context);

        auto* pool = m_DescriptorRing.GetActivePool();
        auto* srvSet = m_DescriptorRing.GetActiveSet(0u);
        auto* uavSet = m_DescriptorRing.GetActiveSet(1u);
        auto* s9Set = m_DescriptorRing.GetActiveSet(2u);
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        if (!pool || !srvSet || !uavSet || !s9Set || !blackTex) {
            return RenderPassResult::Failed("RayTracedShadows: missing descriptor sets");
        }

        const auto& asMgr = *m_Frame->ASManager;
        const auto& tlas = asMgr.GetTLAS();
        const auto& metaBuf = asMgr.GetInstanceMetaBuffer();
        const auto& geoVBuf = asMgr.GetGeoVertexBuffer();
        const auto& geoIBuf = asMgr.GetGeoIndexBuffer();
        if (!tlas.IsValid() || !tlas.GetSRV() || !metaBuf.IsValid() || !geoVBuf.IsValid() || !geoIBuf.IsValid()) {
            return RenderPassResult::Failed("RayTracedShadows: scene AS or attribute buffers unavailable");
        }

        const auto& world = *m_Frame->World;
        const glm::vec3 tlOffset = world.HasViewOrigin ? glm::vec3(0.0f) : glm::vec3(world.ViewOriginD);
        const glm::vec3 camPosTLAS = (world.HasViewOrigin
            ? m_Frame->Camera->MakeRelativeToOrigin(world.ViewOriginD).GetPosition()
            : m_Frame->Camera->GetPosition()) - tlOffset;

        RTShadowConstants consts{};
        consts.InvViewProj = m_Frame->InvViewProj;
        consts.ScreenSize = glm::vec4(
            static_cast<float>(m_Frame->Width), static_cast<float>(m_Frame->Height),
            1.0f / static_cast<float>(m_Frame->Width), 1.0f / static_cast<float>(m_Frame->Height));
        if (world.DirectionalLight && (m_Plan.MaskFlags & 1u) != 0u) {
            const glm::vec3 sd = glm::dot(world.DirectionalLight->Direction, world.DirectionalLight->Direction) > 1e-12f
                ? glm::normalize(world.DirectionalLight->Direction) : glm::vec3(0.0f, 1.0f, 0.0f);
            consts.SunDirAndTanRadius = glm::vec4(sd, SafeSolarTanRadius(*world.DirectionalLight));
        }
        consts.TLASOriginOffsetAndMax = glm::vec4(tlOffset, m_Plan.MaxRayDistance);
        consts.CamPosAndNormalBias = glm::vec4(camPosTLAS, 0.02f);
        const uint32_t spp = std::clamp(m_Frame->Settings->RTShadowSamplesPerPixel, 1u, 4u);
        consts.Params = glm::uvec4(
            spp,
            static_cast<uint32_t>(m_Frame->FrameIndex & 0xFFFFFFFFull),
            (m_Plan.MaskFlags & 1u) ? 1u : 0u,
            m_PlannedLocalCount);
        consts.LocalLights[0] = m_PlannedLocalLights[0];
        consts.LocalLights[1] = m_PlannedLocalLights[1];

        nri::Descriptor* normalSRV = (m_Frame->SceneNormalTex && m_Frame->SceneNormalTex->IsValid())
            ? m_Frame->SceneNormalTex->GetSRV() : blackTex->GetSRV();
        const std::array<nri::Descriptor*, 2> texSRVs{ m_Frame->SceneDepthTex->GetSRV(), normalSRV };
        const std::array<nri::Descriptor*, 3> bufSRVs{ metaBuf.GetSRV(), geoVBuf.GetSRV(), geoIBuf.GetSRV() };
        if (!pool->UpdateTextureRange(srvSet, 0u, 0u, texSRVs) ||
            !pool->UpdateAccelerationStructure(srvSet, 1u, 0u, tlas.GetSRV()) ||
            !pool->UpdateBufferRange(srvSet, 2u, 0u, bufSRVs) ||
            !pool->UpdateStorageTexture(uavSet, 0u, 0u, m_ActiveViewState->RawSignal.GetUAV()) ||
            !RHIBindlessRegistry::Get().PopulateSpace9DescriptorSet(*pool, s9Set)) {
            return RenderPassResult::Failed("RayTracedShadows: descriptor update failed");
        }

        if (!m_Recorder.BeginPass(GetName()) ||
            !m_Recorder.Uniform().UpdateData(&consts, sizeof(consts))) {
            return RenderPassResult::Failed("RayTracedShadows: BeginPass/Uniform update failed");
        }
        auto& cmd = m_Recorder.Commands();
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
        cmd.SetPipeline(m_TracePipeline);
        cmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
        pool->Bind(cmd.GetNative());
        if (!m_Recorder.BindDescriptor(0u, srvSet, nri::BindPoint::COMPUTE) ||
            !m_Recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE) ||
            !m_Recorder.BindDescriptor(2u, s9Set, nri::BindPoint::COMPUTE)) {
            return RenderPassResult::Failed("RayTracedShadows: descriptor binding failed: " + context.Graph->GetError());
        }
        cmd.Dispatch((m_Frame->Width + 7u) / 8u, (m_Frame->Height + 7u) / 8u, 1u);
        if (m_Frame->DispatchCount) ++(*m_Frame->DispatchCount);

        RTSVGFRecordInputs denoiseIn{};
        denoiseIn.ViewKey = m_Frame->ViewKey;
        denoiseIn.Mode = RTSVGFMode::ShadowMask;
        denoiseIn.Passes = kShadowSVGFNames;
        denoiseIn.Width = m_Frame->Width;
        denoiseIn.Height = m_Frame->Height;
        denoiseIn.FrameIndex = m_Frame->FrameIndex;
        denoiseIn.InvViewProj = m_Frame->InvViewProj;
        denoiseIn.ProjectionZO = m_Frame->ProjectionZO;
        denoiseIn.CurrentUnjitteredViewProj = m_Frame->CurrentUnjitteredViewProj;
        denoiseIn.ResetHistory = m_Frame->ResetHistory;
        denoiseIn.MaxHistoryFrames = 16.0f;
        denoiseIn.TemporalAlphaMin = 0.08f;
        denoiseIn.DepthSigma = 0.025f;
        denoiseIn.NormalPower = 32.0f;
        denoiseIn.PhiLuminance = 4.0f;
        denoiseIn.ClampSigma = 1.25f;
        denoiseIn.SceneDepth = m_Frame->SceneDepthTex;
        denoiseIn.SceneNormal = m_Frame->SceneNormalTex;
        denoiseIn.DispatchCount = m_Frame->DispatchCount;
        if (!m_Denoiser.Record(denoiseIn, *m_ActiveViewState, m_Recorder)) {
            return RenderPassResult::Failed("RayTracedShadows: SVGF denoise record failed: " + context.Graph->GetError());
        }
        return {};
    }

    void RayTracedShadowPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Frame.reset();
    }

    void RayTracedShadowPass::StampCompletion(RHICompletionToken token) {
        m_DescriptorRing.StampAllActiveInUse(token);
        m_Denoiser.StampCompletion(token);
    }

} // namespace Kite::Passes
