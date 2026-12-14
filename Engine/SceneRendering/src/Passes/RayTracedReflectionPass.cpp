#include "RayTracedReflectionPass.hpp"
#include "EnvironmentCoordinator.hpp"
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace Kite::Passes {
    using namespace RHI;

    namespace {
        const RTSVGFPassNames kReflSVGFNames{
            "RTReflTemporal",
            "RTReflAtrous0",
            "RTReflAtrous1",
            "RTReflAtrous2"
        };

        uint32_t CountReflDwords(const nri::PipelineLayoutDesc& desc) {
            uint32_t dwords = desc.rootDescriptorNum * 2u + desc.descriptorSetNum;
            for (uint32_t i = 0u; i < desc.rootConstantNum; ++i) {
                dwords += (desc.rootConstants[i].size + 3u) / 4u;
            }
            return dwords;
        }
    } // namespace

    bool RayTracedReflectionPass::Init(const RHIDevice& device) {
        Shutdown();
        const auto& caps = device.GetCapabilities();
        if (!caps.IsRayTracingSupported || !caps.SupportsRayQuery || !caps.SupportsShaderModel66 ||
            !device.HasRayTracingInterface()) {
            return false;
        }
        if (!m_Denoiser.Init(device, "RTReflSVGF")) {
            return false;
        }

        auto& bindless = RHIBindlessRegistry::Get();
        m_Space9Budget = bindless.IsInitialized()
            ? bindless.GetTierBudget()
            : RHIBindlessRegistry::EvaluateTierBudget(caps);
        if (!m_Space9Budget.Supported) {
            m_Space9Budget.MaxTextures2D = 256u;
            m_Space9Budget.MaxTexturesCube = 8u;
            m_Space9Budget.MaxTextures2DArray = 16u;
            m_Space9Budget.MaxSamplers = kBindlessMaxSamplers;
            m_Space9Budget.MaxMaterials = 64u;
        }
        const std::vector<RHIShaderMacro> traceMacros = {
            { "KITE_RT_REFLECTION_TRACE", "1" },
            { "KITE_BINDLESS_CUBE_CAPACITY", std::to_string((std::max)(4u, m_Space9Budget.MaxTexturesCube)) }
        };

        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("RayTracedReflections.hlsl", shaderPath, shaderSource, "RayTracedReflectionPass")) {
            Shutdown();
            return false;
        }
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSTrace", RHIShaderStage::Compute,
                                     m_TraceShader, "RayTracedReflectionPass CSTrace", traceMacros, nullptr, "6_6") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSApply", RHIShaderStage::Vertex,
                                     m_ApplyVertexShader, "RayTracedReflectionPass VSApply") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSApply", RHIShaderStage::Fragment,
                                     m_ApplyPixelShader, "RayTracedReflectionPass PSApply")) {
            Shutdown();
            return false;
        }

        if (!m_LinearSampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge))) {
            Shutdown();
            return false;
        }

        // Trace compute layout: b0 + s1 (textures, AS, buffers, sampler) + s2 (u0) + s9 (bindless)
        nri::RootDescriptorDesc traceCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };
        std::array<nri::DescriptorRangeDesc, 5> s1TraceRanges{};
        s1TraceRanges[0] = { 0u, 6u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
        s1TraceRanges[1] = { 6u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        s1TraceRanges[2] = { 7u, 1u, nri::DescriptorType::ACCELERATION_STRUCTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        s1TraceRanges[3] = { 8u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
        s1TraceRanges[4] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };

        nri::DescriptorRangeDesc s2TraceRange{
            0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE
        };
        std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
        RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, s9Ranges, nri::StageBits::COMPUTE_SHADER);

        std::array<nri::DescriptorSetDesc, 3> traceSets{};
        traceSets[0] = { 1u, s1TraceRanges.data(), static_cast<uint32_t>(s1TraceRanges.size()), nri::DescriptorSetBits::NONE };
        traceSets[1] = { 2u, &s2TraceRange, 1u, nri::DescriptorSetBits::NONE };
        traceSets[2] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()), nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc traceLayoutDesc{};
        traceLayoutDesc.rootRegisterSpace = 0u;
        traceLayoutDesc.rootDescriptors = &traceCB;
        traceLayoutDesc.rootDescriptorNum = 1u;
        traceLayoutDesc.descriptorSets = traceSets.data();
        traceLayoutDesc.descriptorSetNum = static_cast<uint32_t>(traceSets.size());
        traceLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        m_RootSignatureDwords = CountReflDwords(traceLayoutDesc);
        if (m_RootSignatureDwords > 64u || !m_TraceLayout.Init(traceLayoutDesc)) {
            Shutdown();
            return false;
        }

        // Apply graphics layout: b0 + s1 (7 textures + 1 sampler)
        nri::RootDescriptorDesc applyCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER };
        std::array<nri::DescriptorRangeDesc, 2> s1ApplyRanges{};
        s1ApplyRanges[0] = { 0u, 7u, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        s1ApplyRanges[1] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        nri::DescriptorSetDesc applySet{ 1u, s1ApplyRanges.data(), static_cast<uint32_t>(s1ApplyRanges.size()), nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc applyLayoutDesc{};
        applyLayoutDesc.rootRegisterSpace = 0u;
        applyLayoutDesc.rootDescriptors = &applyCB;
        applyLayoutDesc.rootDescriptorNum = 1u;
        applyLayoutDesc.descriptorSets = &applySet;
        applyLayoutDesc.descriptorSetNum = 1u;
        applyLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_ApplyLayout.Init(applyLayoutDesc)) {
            Shutdown();
            return false;
        }

        RHIComputePipelineDesc tracePsoDesc{ &m_TraceLayout, m_TraceShader };
        m_TracePipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(tracePsoDesc);
        if (!m_TracePipeline ||
            !GetOrCreateApplyPipeline(nri::Format::RGBA8_UNORM) ||
            !GetOrCreateApplyPipeline(nri::Format::RGBA16_SFLOAT)) {
            Shutdown();
            return false;
        }

        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(
            ComputeSpace9TextureDescriptorCount(m_Space9Budget) + 64u, 10u);
        ringDesc.PoolDesc.MaxSamplers = (std::max)(64u, m_Space9Budget.MaxSamplers + 16u);
        ringDesc.PoolDesc.MaxStructuredBuffers = 16u;
        ringDesc.PoolDesc.MaxStorageTextures = 8u;
        ringDesc.PoolDesc.MaxAccelerationStructures = 4u;
        ringDesc.MinSlots = 3u;
        ringDesc.MaxSlots = 8u;
        ringDesc.DebugName = "RTReflPass_DescRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                outSets.resize(4u, nullptr);
                outSets[0] = pool.AllocateDescriptorSet(m_TraceLayout, 0u);
                outSets[1] = pool.AllocateDescriptorSet(m_TraceLayout, 1u);
                outSets[2] = pool.AllocateDescriptorSet(m_TraceLayout, 2u);
                outSets[3] = pool.AllocateDescriptorSet(m_ApplyLayout, 0u);
                if (!outSets[0] || !outSets[1] || !outSets[2] || !outSets[3]) return false;
                return pool.UpdateSampler(outSets[0], 4u, 0u, m_LinearSampler.GetNative()) &&
                       pool.UpdateSampler(outSets[3], 1u, 0u, m_LinearSampler.GetNative());
            })) {
            Shutdown();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    void RayTracedReflectionPass::Shutdown() {
        m_Frame.reset();
        m_ActiveViewState = nullptr;
        m_DenoisedResources = {};
        m_ActiveUseTLAS = false;
        m_Recorder.Reset();
        m_DescriptorRing.Shutdown();
        m_LinearSampler.Shutdown();
        m_TracePipeline = nullptr;
        m_ApplyPipelineSDR = nullptr;
        m_ApplyPipelineHDR = nullptr;
        m_TraceLayout.Shutdown();
        m_ApplyLayout.Shutdown();
        m_TraceShader = {};
        m_ApplyVertexShader = {};
        m_ApplyPixelShader = {};
        m_Denoiser.Shutdown();
        m_RootSignatureDwords = 0u;
        m_Initialized = false;
    }

    nri::Pipeline* RayTracedReflectionPass::GetOrCreateApplyPipeline(nri::Format colorFormat) {
        if (!m_ApplyLayout.IsValid() || !m_ApplyVertexShader.IsValid() || !m_ApplyPixelShader.IsValid()) {
            return nullptr;
        }
        auto& slot = (colorFormat == nri::Format::RGBA16_SFLOAT) ? m_ApplyPipelineHDR : m_ApplyPipelineSDR;
        if (slot) return slot.Get();
        RHIGraphicsPipelineDesc desc = BuildFullscreenGraphicsPipelineDesc(
            &m_ApplyLayout, m_ApplyVertexShader, m_ApplyPixelShader, colorFormat, RHIBlendAttachmentDesc::Opaque());
        slot = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(desc);
        return slot.Get();
    }

    void RayTracedReflectionPass::SetFrameInputs(RayTracedReflectionBinding binding) {
        m_Frame = std::move(binding);
        m_ActiveViewState = nullptr;
        m_DenoisedResources = {};
        m_ActiveUseTLAS = false;
        if (m_Frame->Enabled && IsInitialized() && m_Frame->ASManager &&
            m_Frame->ASManager->GetTLAS().IsValid() &&
            m_Frame->ASManager->GetTelemetry().TLASInstanceCount > 0u) {
            m_ActiveUseTLAS = true;
            m_ActiveViewState = m_Denoiser.EnsureViewState(
                m_Frame->ViewKey, m_Frame->Width, m_Frame->Height, m_Frame->FrameIndex);
            if (!m_ActiveViewState) {
                m_ActiveUseTLAS = false;
            }
        }
    }

    RenderPassResult RayTracedReflectionPass::Configure(const RenderPassContext& context) {
        if (!IsInitialized()) {
            return { RenderPassStatus::Disabled, "RayTracedReflections: uninitialized or RayQuery unavailable" };
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return { RenderPassStatus::Disabled, "RayTracedReflections: disabled for this view" };
        }
        if (!context.Capabilities.Compute || !context.Capabilities.StorageTextures ||
            !m_Frame->InputColorTex || !m_Frame->TargetDepthTex || !m_Frame->TargetOutRTV ||
            !m_Frame->ReflectionEnvironmentTex || !m_Frame->ReflectionResponseTex) {
            return RenderPassResult::Failed("RayTracedReflections: missing targets or compute capabilities");
        }
        return {};
    }

    void RayTracedReflectionPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        const auto& f = *m_Frame;
        if (f.NeedsColorCopy || f.NeedsDepthCopy) {
            std::vector<RenderGraph::Use> copyUses;
            if (f.NeedsColorCopy) {
                copyUses.push_back({ f.TargetOut, Layout::CopySource });
                copyUses.push_back({ f.InputColor, Layout::CopyDest, Access::Write });
            }
            if (f.NeedsDepthCopy) {
                copyUses.push_back({ f.SceneDepth, Layout::CopySource });
                copyUses.push_back({ f.TargetDepth, Layout::CopyDest, Access::Write });
            }
            graph.AddPass("RTReflCopy", std::move(copyUses));
        }

        if (m_ActiveUseTLAS && m_ActiveViewState && f.ASManager && f.ASManager->GetTLAS().IsValid()) {
            const auto& tlas = f.ASManager->GetTLAS();
            auto rawSigRes = graph.Import("RTReflSVGF_Raw", m_ActiveViewState->RawSignal.GetNative(), false);
            std::vector<RenderGraph::Use> traceUses{
                { f.TargetDepth, Layout::ShaderResource },
                { f.ReflectionEnvironment, Layout::ShaderResource },
                { f.ReflectionResponse, Layout::ShaderResource },
                { rawSigRes, Layout::ShaderResourceStorage, Access::Write }
            };
            if (f.SceneNormal != UINT32_MAX) traceUses.push_back({ f.SceneNormal, Layout::ShaderResource });
            if (f.SkyViewLUT != UINT32_MAX) traceUses.push_back({ f.SkyViewLUT, Layout::ShaderResource });
            if (f.TransmittanceLUT != UINT32_MAX) traceUses.push_back({ f.TransmittanceLUT, Layout::ShaderResource });

            std::vector<std::string> deps{ f.ASManager->StagePass().GetName() };
            graph.AddPass(GetName(), std::move(traceUses), std::move(deps));

            graph.DeclareAccelerationStructure(GetName(), tlas.AcquireLease(),
                                               RHIAccess::AccelerationStructureRead, Access::Read, false, "RayTracingTLAS");
            const auto& meta = f.ASManager->GetInstanceMetaBuffer();
            const auto& geoV = f.ASManager->GetGeoVertexBuffer();
            const auto& geoI = f.ASManager->GetGeoIndexBuffer();
            if (meta.IsValid()) {
                graph.DeclareBuffer(GetName(), meta.AcquireLease(), RHIAccess::ShaderResourceRead, Access::Read, true, "RTInstanceMeta");
            }
            if (geoV.IsValid()) {
                graph.DeclareBuffer(GetName(), geoV.AcquireLease(), RHIAccess::ShaderResourceRead, Access::Read, true, "RTGeoVertices");
            }
            if (geoI.IsValid()) {
                graph.DeclareBuffer(GetName(), geoI.AcquireLease(), RHIAccess::ShaderResourceRead, Access::Read, true, "RTGeoIndices");
            }

            RTSVGFDeclareInputs svgfIn{};
            svgfIn.Passes = kReflSVGFNames;
            svgfIn.SceneDepth = f.TargetDepth;
            svgfIn.SceneNormal = f.SceneNormal;
            svgfIn.Velocity = f.Velocity;
            svgfIn.HasVelocity = f.HasVelocity;
            svgfIn.UseExternalRawSignal = true;
            svgfIn.ExternalRawSignal = rawSigRes;
            m_DenoisedResources = m_Denoiser.Declare(graph, *m_ActiveViewState, svgfIn);
        }

        std::vector<RenderGraph::Use> applyUses{
            { f.TargetDepth, Layout::ShaderResource },
            { f.InputColor, Layout::ShaderResource },
            { f.ReflectionEnvironment, Layout::ShaderResource },
            { f.ReflectionResponse, Layout::ShaderResource },
            { f.TargetOut, Layout::ColorAttachment, Access::Write, Load::Clear }
        };
        if (f.SceneNormal != UINT32_MAX) applyUses.push_back({ f.SceneNormal, Layout::ShaderResource });
        if (m_ActiveUseTLAS && m_DenoisedResources.ResolvedSignal != UINT32_MAX) {
            applyUses.push_back({ m_DenoisedResources.ResolvedSignal, Layout::ShaderResource });
            applyUses.push_back({ m_DenoisedResources.ResolvedMoments, Layout::ShaderResource });
        }
        graph.AddPass("RTReflApply", std::move(applyUses));
    }

    RenderPassResult RayTracedReflectionPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled || !context.Graph) {
            return RenderPassResult::Failed("RayTracedReflections: invalid frame state in Prepare");
        }
        m_Recorder.Reset(&context);
        if (!m_Recorder.PrepareUniform("RTReflApply", sizeof(RTReflApplyConstants))) {
            return RenderPassResult::Failed("RayTracedReflections: apply uniform prepare failed");
        }
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto* prefilterFallback = RHIMaterial::GetDefaultPrefilterCubemap().get();
        if (!blackTex || !prefilterFallback) {
            return RenderPassResult::Failed("RayTracedReflections: default fallback textures unavailable");
        }
        if ((blackTex->GetSRV() && !context.Graph->DeclareRead("RTReflApply", blackTex->GetSRV()))) {
            return RenderPassResult::Failed("RayTracedReflections: apply black fallback declare failed");
        }

        if (m_ActiveUseTLAS && m_ActiveViewState) {
            if (!m_Recorder.PrepareUniform(GetName(), sizeof(RTReflTraceConstants)) ||
                !m_Denoiser.Prepare(m_Recorder, kReflSVGFNames)) {
                return RenderPassResult::Failed("RayTracedReflections: trace/SVGF uniform prepare failed");
            }
            if ((blackTex->GetSRV() && !context.Graph->DeclareRead(GetName(), blackTex->GetSRV())) ||
                (prefilterFallback->GetSRV() && !context.Graph->DeclareRead(GetName(), prefilterFallback->GetSRV()))) {
                return RenderPassResult::Failed("RayTracedReflections: trace fallback declare failed");
            }
            if (m_Frame->EnvCoordinator && m_Frame->EnvCoordinator->ActivePrefilter() &&
                m_Frame->EnvCoordinator->ActivePrefilter()->GetSRV() &&
                !context.Graph->DeclareRead(GetName(), m_Frame->EnvCoordinator->ActivePrefilter()->GetSRV())) {
                return RenderPassResult::Failed("RayTracedReflections: active prefilter declare failed");
            }
            auto& bindless = RHIBindlessRegistry::Get();
            if (bindless.IsInitialized()) {
                if ((bindless.GetMaterialHeapBuffer().IsValid() &&
                     !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialHeapBuffer().AcquireLease(),
                                                   RHIAccess::ShaderResourceRead)) ||
                    (bindless.GetMaterialGraphParamHeapBuffer().IsValid() &&
                     !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(),
                                                   RHIAccess::ShaderResourceRead)) ||
                    (bindless.GetMaterialReliefHeapBuffer().IsValid() &&
                     !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialReliefHeapBuffer().AcquireLease(),
                                                   RHIAccess::ShaderResourceRead))) {
                    return RenderPassResult::Failed("RayTracedReflections: space9 buffer declare failed");
                }
                for (nri::Descriptor* srv : bindless.CollectActiveTextureSRVs()) {
                    if (srv && !context.Graph->DeclareRead(GetName(), srv)) {
                        return RenderPassResult::Failed("RayTracedReflections: space9 texture declare failed");
                    }
                }
            }
        }
        return {};
    }

    RenderPassResult RayTracedReflectionPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("RayTracedReflections: missing command buffer");
        }
        if (!m_DescriptorRing.EnsureIdleSlot(false)) {
            return RenderPassResult::Failed("RayTracedReflections: descriptor ring busy");
        }
        m_Recorder.SetContext(&context);
        const auto& f = *m_Frame;
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto* defaultPrefilter = RHIMaterial::GetDefaultPrefilterCubemap().get();
        auto* pool = m_DescriptorRing.GetActivePool();
        auto* applySet = m_DescriptorRing.GetActiveSet(3u);
        if (!blackTex || !defaultPrefilter || !pool || !applySet) {
            return RenderPassResult::Failed("RayTracedReflections: descriptor resources missing");
        }

        auto& cmd = *context.Commands;
        if (f.NeedsColorCopy || f.NeedsDepthCopy) {
            if (!m_Recorder.BeginPass("RTReflCopy")) {
                return RenderPassResult::Failed("RayTracedReflections: BeginPass(RTReflCopy) failed");
            }
            if (f.NeedsColorCopy && f.TargetOutNative && f.InputColorTex->GetNative()) {
                cmd.CopyTexture(*f.InputColorTex->GetNative(), nullptr, *f.TargetOutNative, nullptr);
            }
            if (f.NeedsDepthCopy && f.SceneDepthNative && f.TargetDepthTex->GetNative()) {
                cmd.CopyTexture(*f.TargetDepthTex->GetNative(), nullptr, *f.SceneDepthNative, nullptr);
            }
        }

        nri::Descriptor* normalSRV = (f.SceneNormalTex && f.SceneNormalTex->IsValid())
            ? f.SceneNormalTex->GetSRV() : blackTex->GetSRV();

        if (m_ActiveUseTLAS && m_ActiveViewState && f.ASManager) {
            auto* srvSet = m_DescriptorRing.GetActiveSet(0u);
            auto* uavSet = m_DescriptorRing.GetActiveSet(1u);
            auto* s9Set = m_DescriptorRing.GetActiveSet(2u);
            const auto& tlas = f.ASManager->GetTLAS();
            const auto& metaBuf = f.ASManager->GetInstanceMetaBuffer();
            const auto& geoVBuf = f.ASManager->GetGeoVertexBuffer();
            const auto& geoIBuf = f.ASManager->GetGeoIndexBuffer();
            if (!srvSet || !uavSet || !s9Set || !tlas.IsValid() || !tlas.GetSRV() ||
                !metaBuf.IsValid() || !geoVBuf.IsValid() || !geoIBuf.IsValid()) {
                return RenderPassResult::Failed("RayTracedReflections: missing AS or trace sets");
            }

            const auto& world = *f.World;
            const auto& settings = *f.Settings;
            const glm::vec3 tlOffset = world.HasViewOrigin ? glm::vec3(0.0f) : glm::vec3(world.ViewOriginD);
            const glm::vec3 camPosTLAS = (world.HasViewOrigin
                ? f.Camera->MakeRelativeToOrigin(world.ViewOriginD).GetPosition()
                : f.Camera->GetPosition()) - tlOffset;
            const auto& sky = world.Skybox;
            const glm::vec3 sunDir = (f.Lighting && f.Lighting->HasAtmosphereSkySun && sky.SyncWithSun)
                ? f.Lighting->AtmosphereSkySunDirection
                : ((world.DirectionalLight && glm::dot(world.DirectionalLight->Direction, world.DirectionalLight->Direction) > 1e-12f)
                       ? glm::normalize(world.DirectionalLight->Direction)
                       : glm::vec3(0.0f, 1.0f, 0.0f));
            const float rawSunInt = (f.Lighting && f.Lighting->HasAtmosphereSkySun)
                ? (std::max)(0.0f, f.Lighting->AtmosphereSkySunIntensity)
                : (world.DirectionalLight ? (std::max)(0.0f, world.DirectionalLight->Intensity) : 1.0f);
            const glm::vec3 sunCol = f.Lighting
                ? (f.Lighting->HasAtmosphereSkySun ? f.Lighting->AtmosphereSkySunColor : f.Lighting->SunColor)
                : glm::vec3(1.0f);
            const float skyIntensity = (std::isfinite(sky.Intensity) && sky.Intensity >= 0.0f ? sky.Intensity : 1.0f) *
                                       (std::isfinite(sky.Exposure) && sky.Exposure >= 0.0f ? sky.Exposure : 1.0f);
            const float camAltKm = std::clamp((std::max)(0.0f, f.Camera->GetPosition().y) * 0.001f + 0.05f,
                                              0.01f, (std::max)(1.0f, sky.AtmosphereHeightKm - 1.0f));
            const float groundR = (std::max)(sky.PlanetRadiusKm, 100.0f);
            const float topR = groundR + (std::max)(sky.AtmosphereHeightKm, 5.0f);
            const bool hasAtmoSky = f.Atmosphere && f.Atmosphere->UsePhysicalAtmosphere &&
                f.Atmosphere->SkyViewLUT && f.Atmosphere->SkyViewLUT->IsValid() &&
                f.Atmosphere->TransmittanceLUT && f.Atmosphere->TransmittanceLUT->IsValid();

            RTReflTraceConstants tc{};
            tc.InvViewProj = f.InvViewProj;
            tc.ScreenSize = glm::vec4(static_cast<float>(f.Width), static_cast<float>(f.Height),
                                      1.0f / static_cast<float>(f.Width), 1.0f / static_cast<float>(f.Height));
            tc.CamPosAndMaxRough = glm::vec4(camPosTLAS, std::clamp(settings.SSRMaxRoughness, 0.04f, 0.95f));
            tc.TLASOriginAndMaxDist = glm::vec4(tlOffset, (std::max)(5.0f, settings.RayTracingMaxDistance));
            tc.SunDirAndAngle = glm::vec4(sunDir, world.DirectionalLight ? world.DirectionalLight->SolarAngularRadius : 0.00462512f);
            tc.SunColorAndDayFactor = glm::vec4(sunCol * rawSunInt, std::clamp((sunDir.y + 0.12f) / 0.25f, 0.0f, 1.0f));
            tc.AtmoParams = glm::vec4(camAltKm, groundR, topR, skyIntensity);
            const float ambInt = f.Lighting ? f.Lighting->AmbientIntensity : 0.28f;
            tc.AmbientAndStrength = glm::vec4(glm::vec3(0.22f, 0.25f, 0.32f) * ambInt, std::clamp(settings.SSRStrength, 0.0f, 1.0f));
            tc.TraceParams = glm::uvec4(static_cast<uint32_t>(f.FrameIndex & 0xFFFFFFFFull), hasAtmoSky ? 1u : 0u, 1u, 0u);
            tc.FallbackEnvColor = glm::vec4(0.15f, 0.18f, 0.24f, 0.02f);

            nri::Descriptor* skyViewSRV = hasAtmoSky ? f.Atmosphere->SkyViewLUT->GetSRV() : blackTex->GetSRV();
            nri::Descriptor* transSRV = hasAtmoSky ? f.Atmosphere->TransmittanceLUT->GetSRV() : blackTex->GetSRV();
            nri::Descriptor* cubeSRV = (f.EnvCoordinator && f.EnvCoordinator->ActivePrefilter() &&
                                        f.EnvCoordinator->ActivePrefilter()->IsValid())
                ? f.EnvCoordinator->ActivePrefilter()->GetSRV() : defaultPrefilter->GetSRV();

            const std::array<nri::Descriptor*, 6> s1Texs{
                f.TargetDepthTex->GetSRV(), normalSRV,
                f.ReflectionEnvironmentTex->GetSRV(), f.ReflectionResponseTex->GetSRV(),
                skyViewSRV, transSRV
            };
            const std::array<nri::Descriptor*, 3> s1Bufs{ metaBuf.GetSRV(), geoVBuf.GetSRV(), geoIBuf.GetSRV() };
            if (!pool->UpdateTextureRange(srvSet, 0u, 0u, s1Texs) ||
                !pool->UpdateTexture(srvSet, 1u, 0u, cubeSRV) ||
                !pool->UpdateAccelerationStructure(srvSet, 2u, 0u, tlas.GetSRV()) ||
                !pool->UpdateBufferRange(srvSet, 3u, 0u, s1Bufs) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 0u, m_ActiveViewState->RawSignal.GetUAV()) ||
                !RHIBindlessRegistry::Get().PopulateSpace9DescriptorSet(*pool, s9Set)) {
                return RenderPassResult::Failed("RayTracedReflections: descriptor update failed");
            }
            if (!m_Recorder.BeginPass(GetName()) || !m_Recorder.Uniform().UpdateData(&tc, sizeof(tc))) {
                return RenderPassResult::Failed("RayTracedReflections: BeginPass/Uniform update failed");
            }
            auto& activeCmd = m_Recorder.Commands();
            activeCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_TraceLayout);
            activeCmd.SetPipeline(m_TracePipeline);
            activeCmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool->Bind(activeCmd.GetNative());
            if (!m_Recorder.BindDescriptor(0u, srvSet, nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(2u, s9Set, nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("RayTracedReflections: trace bind failed: " + context.Graph->GetError());
            }
            activeCmd.Dispatch((f.Width + 7u) / 8u, (f.Height + 7u) / 8u, 1u);
            if (f.DispatchCount) ++(*f.DispatchCount);

            RTSVGFRecordInputs denoiseIn{};
            denoiseIn.ViewKey = f.ViewKey;
            denoiseIn.Mode = RTSVGFMode::ReflectionRadiance;
            denoiseIn.Passes = kReflSVGFNames;
            denoiseIn.Width = f.Width;
            denoiseIn.Height = f.Height;
            denoiseIn.FrameIndex = f.FrameIndex;
            denoiseIn.InvViewProj = f.InvViewProj;
            denoiseIn.ProjectionZO = f.ProjectionZO;
            denoiseIn.CurrentUnjitteredViewProj = f.CurrentUnjitteredViewProj;
            denoiseIn.ResetHistory = f.ResetHistory;
            denoiseIn.MaxHistoryFrames = 14.0f;
            denoiseIn.TemporalAlphaMin = 0.08f;
            denoiseIn.DepthSigma = 0.025f;
            denoiseIn.NormalPower = 32.0f;
            denoiseIn.PhiLuminance = 3.0f;
            denoiseIn.ClampSigma = 1.5f;
            denoiseIn.SceneDepth = f.TargetDepthTex;
            denoiseIn.SceneNormal = f.SceneNormalTex;
            denoiseIn.Velocity = f.VelocityTex;
            denoiseIn.DispatchCount = f.DispatchCount;
            if (!m_Denoiser.Record(denoiseIn, *m_ActiveViewState, m_Recorder)) {
                return RenderPassResult::Failed("RayTracedReflections: SVGF denoise failed: " + context.Graph->GetError());
            }
        }

        nri::Pipeline* applyPSO = GetOrCreateApplyPipeline(f.TargetFormat);
        if (!applyPSO) {
            return RenderPassResult::Failed("RayTracedReflections: missing apply PSO");
        }
        RTReflApplyConstants ac{};
        ac.ApplyParams = glm::vec4(
            std::clamp(f.Settings->SSRMaxRoughness, 0.04f, 0.95f),
            std::clamp(f.Settings->SSRStrength, 0.0f, 1.0f),
            m_ActiveUseTLAS ? 1.0f : 0.0f,
            0.0f);

        nri::Descriptor* resolvedSRV = (m_ActiveUseTLAS && m_ActiveViewState && m_ActiveViewState->SignalPing.IsValid())
            ? m_ActiveViewState->SignalPing.GetSRV() : blackTex->GetSRV();
        nri::Descriptor* momentsSRV = (m_ActiveUseTLAS && m_ActiveViewState && m_ActiveViewState->MomentsPing.IsValid())
            ? m_ActiveViewState->MomentsPing.GetSRV() : blackTex->GetSRV();
        const std::array<nri::Descriptor*, 7> applySRVs{
            f.TargetDepthTex->GetSRV(),
            resolvedSRV,
            f.InputColorTex->GetSRV(),
            f.ReflectionEnvironmentTex->GetSRV(),
            f.ReflectionResponseTex->GetSRV(),
            momentsSRV,
            normalSRV
        };
        if (!pool->UpdateTextureRange(applySet, 0u, 0u, applySRVs) ||
            !m_Recorder.BeginPass("RTReflApply") ||
            !m_Recorder.Uniform().UpdateData(&ac, sizeof(ac))) {
            return RenderPassResult::Failed("RayTracedReflections: BeginPass(RTReflApply) failed");
        }

        nri::AttachmentDesc attachment{};
        attachment.descriptor = f.TargetOutRTV;
        attachment.loadOp = nri::LoadOp::CLEAR;
        attachment.storeOp = nri::StoreOp::STORE;
        attachment.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 1.0f };
        nri::RenderingDesc rendering{};
        rendering.colors = &attachment;
        rendering.colorNum = 1u;

        auto& gfxCmd = m_Recorder.Commands();
        m_Recorder.BeginRendering(rendering);
        gfxCmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(f.Width), static_cast<float>(f.Height), 0.0f, 1.0f });
        gfxCmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(f.Width), static_cast<nri::Dim_t>(f.Height) });
        gfxCmd.SetPipeline(applyPSO);
        gfxCmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_ApplyLayout);
        gfxCmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::GRAPHICS);
        pool->Bind(gfxCmd.GetNative());
        if (!m_Recorder.BindDescriptor(0u, applySet, nri::BindPoint::GRAPHICS)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("RayTracedReflections: apply descriptor bind failed: " + context.Graph->GetError());
        }
        gfxCmd.Draw(3u, 1u, 0u, 0u);
        m_Recorder.EndRendering();
        return {};
    }

    void RayTracedReflectionPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    void RayTracedReflectionPass::StampCompletion(RHICompletionToken token) {
        m_DescriptorRing.StampAllActiveInUse(token);
        m_Denoiser.StampCompletion(token);
    }

} // namespace Kite::Passes
