#include "SkyboxAndResolvePass.hpp"
#include "EnvironmentCoordinator.hpp"
#include "SceneFrameState.hpp"
#include "NativeSkySource.hpp"
#include <Axle/Log.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RHIParticleRenderer.hpp>
#include <Axle/RHIPhysicsDebugRenderer.hpp>
#include <Axle/SceneRenderer.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHISampler.hpp>
#include <Axle/RHI/RHIVertexLayout.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Axle::Passes {
    using namespace Axle::RHI;

    bool SkyboxAndResolvePass::Init(RHIDevice& device, RHIDescriptorPool& sharedDescriptorPool) {
        Shutdown();
        if (!CompileSkyboxShaders(device) || !CreateSkyboxPipelineLayout() || !CreateSkyboxPipeline()) {
            Shutdown();
            return false;
        }
        m_SkyboxDescriptorSet = ResolveSkyboxSet(sharedDescriptorPool);
        if (!m_SkyboxDescriptorSet ||
            !UpdateEnvironmentTexture(sharedDescriptorPool, RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV())) {
            Shutdown();
            return false;
        }
        RHIBufferRingDesc ringDesc{};
        ringDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(RHISkyboxConstants), RHIMemoryLocation::HostUpload, "SkyboxConstantsBuffer");
        ringDesc.MinSlots = 3;
        ringDesc.MaxSlots = 8;
        if (!m_SkyboxConstantRing.Init(ringDesc)) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    bool SkyboxAndResolvePass::BeginFrame() {
        return m_Initialized && m_SkyboxConstantRing.AcquireIdle() != nullptr;
    }

    void SkyboxAndResolvePass::Shutdown() {
        m_ParticlesAndResolveStage.ClearFrameInputs();
        m_PhysicsDebugOverlayStage.ClearFrameInputs();
        m_ExportStage.ClearFrameInputs();
        m_SkyboxPipeline = nullptr;
        m_SkyboxPipelineHDR = nullptr;
        m_SkyboxPipelineLayout.Shutdown();
        m_SkyboxConstantRing.Shutdown();
        m_SkyboxDescriptorSet = nullptr;
        m_SkyboxPoolSets.clear();
        m_SkyboxVertexShader = {};
        m_SkyboxPixelShader = {};
        m_Initialized = false;
    }

    bool SkyboxAndResolvePass::CompileSkyboxShaders(RHIDevice& device) {
        auto& compiler = RHIShaderCompiler::Get();
        if (!compiler.IsInitialized()) {
            compiler.Init();
        }

        std::string shaderSource;
        auto shaderPath = FindSceneShaderPath("AtmosphericSkybox.hlsl");
        if (!shaderPath.empty() && std::filesystem::exists(shaderPath)) {
            std::ifstream file(shaderPath);
            if (file.is_open()) {
                std::stringstream ss;
                ss << file.rdbuf();
                shaderSource = ss.str();
            }
        }
        if (shaderSource.empty() || shaderSource.find("u_EnvironmentCube") == std::string::npos) {
            shaderSource = kNativeSkySource;
            shaderPath.clear();
        }

        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                                     m_SkyboxVertexShader, "SkyboxAndResolvePass VS")) {
            return false;
        }
        return CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                                       m_SkyboxPixelShader, "SkyboxAndResolvePass PS");
    }

    bool SkyboxAndResolvePass::CreateSkyboxPipelineLayout() {
        nri::RootDescriptorDesc rootDesc{};
        rootDesc.registerIndex = 0;
        rootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc range{};
        range.baseRegisterIndex = 0;
        range.descriptorNum = 1;
        range.descriptorType = nri::DescriptorType::TEXTURE;
        range.shaderStages = nri::StageBits::FRAGMENT_SHADER;

        nri::DescriptorSetDesc set{};
        set.registerSpace = 1;
        set.ranges = &range;
        set.rangeNum = 1;

        nri::RootSamplerDesc sampler{};
        sampler.registerIndex = 0;
        sampler.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        sampler.desc = RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge).ToNRIDesc();

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootDesc;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &set;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.rootSamplers = &sampler;
        layoutDesc.rootSamplerNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_SkyboxPipelineLayout.Init(layoutDesc);
    }

    nri::Pipeline* SkyboxAndResolvePass::GetOrCreateSkyboxPipeline(
        nri::Format colorFormat,
        nri::Format depthFormat,
        uint8_t sampleCount,
        bool reflectionTerms,
        bool sssTerms) {
        if (!m_SkyboxPipelineLayout.IsValid() || !m_SkyboxVertexShader.IsValid() || !m_SkyboxPixelShader.IsValid()) {
            return nullptr;
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_SkyboxPipelineLayout;
        gfxDesc.Shaders = { m_SkyboxVertexShader, m_SkyboxPixelShader };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.Rasterizer.FrontCounterClockwise = false;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS_EQUAL;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { colorFormat };
        const int extraAttachments = (reflectionTerms ? 2 : 0) + (sssTerms ? 3 : 0);
        if (extraAttachments > 0) {
            auto ignored = RHIBlendAttachmentDesc::Opaque();
            ignored.ColorWriteMask = nri::ColorWriteBits::NONE;
            for (int i = 0; i < extraAttachments; ++i) {
                gfxDesc.ColorAttachments.push_back(ignored);
                gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
            }
        }
        gfxDesc.SampleCount = sampleCount;
        gfxDesc.VertexInput = RHIVertexInputDesc{};
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    bool SkyboxAndResolvePass::CreateSkyboxPipeline() {
        m_SkyboxPipeline = GetOrCreateSkyboxPipeline(nri::Format::RGBA8_UNORM, nri::Format::D32_SFLOAT);
        m_SkyboxPipelineHDR = GetOrCreateSkyboxPipeline(nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT);
        return m_SkyboxPipeline != nullptr && m_SkyboxPipelineHDR != nullptr;
    }

    nri::DescriptorSet* SkyboxAndResolvePass::ResolveSkyboxSet(RHIDescriptorPool& pool) {
        if (!pool.IsValid() || !m_SkyboxPipelineLayout.IsValid()) return nullptr;
        const RHIResourceHandle poolHandle = pool.AcquireLease().GetHandle();
        for (auto& entry : m_SkyboxPoolSets) {
            if (entry.PoolHandle == poolHandle && entry.Set != nullptr) {
                m_SkyboxDescriptorSet = entry.Set;
                return entry.Set;
            }
        }
        nri::DescriptorSet* allocated = pool.AllocateDescriptorSet(m_SkyboxPipelineLayout, 0);
        if (!allocated) return nullptr;
        if (!pool.UpdateTexture(allocated, 0, 0, RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV())) {
            return nullptr;
        }
        SkyboxPoolEntry entry{};
        entry.PoolHandle = poolHandle;
        entry.Set = allocated;
        entry.BoundEnvironmentSRV = RHIDevice::Get().GetResources().AcquireNative(
            RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV()).GetHandle();
        m_SkyboxPoolSets.push_back(entry);
        m_SkyboxDescriptorSet = allocated;
        return allocated;
    }

    bool SkyboxAndResolvePass::UpdateEnvironmentTexture(RHIDescriptorPool& pool, nri::Descriptor* srv) {
        if (!srv) return false;
        nri::DescriptorSet* targetSet = ResolveSkyboxSet(pool);
        if (!targetSet) return false;
        const RHIResourceHandle poolHandle = pool.AcquireLease().GetHandle();
        const RHIResourceHandle srvHandle = RHIDevice::Get().GetResources().AcquireNative(srv).GetHandle();
        for (auto& entry : m_SkyboxPoolSets) {
            if (entry.PoolHandle == poolHandle) {
                if (entry.BoundEnvironmentSRV == srvHandle) {
                    return true;
                }
                if (!pool.UpdateTexture(targetSet, 0, 0, srv)) {
                    return false;
                }
                entry.BoundEnvironmentSRV = srvHandle;
                return true;
            }
        }
        return pool.UpdateTexture(targetSet, 0, 0, srv);
    }

    bool SkyboxAndResolvePass::ComputeSkyboxState(
        const RenderWorld& world,
        const SceneRenderSettings& settings,
        const SceneLighting& lighting,
        const EnvironmentCoordinator& env,
        const PerspectiveCamera& skyCam,
        bool applyJitter,
        float jitterX,
        float jitterY,
        bool linearHdrOutput,
        bool reflectionMRT,
        bool sssMRT,
        nri::Format targetColorFormat,
        nri::Format targetDepthFormat,
        uint8_t targetSamples,
        RHISkyboxConstants& outConstants,
        nri::Pipeline*& outPipeline) const {
        outConstants = RHISkyboxConstants{};
        outPipeline = nullptr;
        if (!(settings.EnableSkybox && m_SkyboxPipeline && lighting.Environment)) {
            return false;
        }
        SkyboxComponent activeSkybox = m_SkyboxParams;
        if (world.Skybox.Authored) {
            activeSkybox.Enabled = world.Skybox.Enabled;
            activeSkybox.Type = static_cast<SkyboxType>(world.Skybox.Type);
            activeSkybox.Intensity = world.Skybox.Intensity;
            activeSkybox.Exposure = world.Skybox.Exposure;
            activeSkybox.ZenithColor = glm::vec3(world.Skybox.ZenithColor);
            activeSkybox.HorizonColor = glm::vec3(world.Skybox.HorizonColor);
            activeSkybox.GroundColor = glm::vec3(world.Skybox.GroundColor);
            activeSkybox.SunSize = world.Skybox.SunSize;
            activeSkybox.SunGlow = world.Skybox.SunGlow;
            activeSkybox.Turbidity = world.Skybox.Turbidity;
            activeSkybox.SyncWithSun = world.Skybox.SyncWithSun;
            activeSkybox.CustomAzimuth = world.Skybox.CustomAzimuth;
            activeSkybox.CustomElevation = world.Skybox.CustomElevation;
            activeSkybox.EnvironmentRotation = world.Skybox.EnvironmentRotation;
        }
        const bool hdrEnvironment = activeSkybox.Type == SkyboxType::HDRCubemap && bool(env.GetEnvironment().Ready());
        if (!(activeSkybox.Enabled && (activeSkybox.Type == SkyboxType::ProceduralAtmospheric || hdrEnvironment))) {
            return false;
        }
        glm::vec3 sunDir = world.DirectionalLight && activeSkybox.SyncWithSun
            ? lighting.SunDirection
            : glm::vec3(world.Skybox.SunDirection);
        if (glm::length(sunDir) > 1e-4f) sunDir = glm::normalize(sunDir);
        else sunDir = glm::vec3(0.0f, 1.0f, 0.0f);

        const float sunElev = sunDir.y;
        const float dayFactor = std::clamp(sunElev * 3.0f + 0.5f, 0.0f, 1.0f);
        const float sunsetFactor = std::clamp(1.0f - std::abs(sunElev) * 2.5f, 0.0f, 1.0f);

        glm::mat4 skyboxProjZO = skyCam.GetUnclippedProjectionMatrixZO();
        if (applyJitter && settings.EnableTAA) {
            skyboxProjZO = TAAContract::ApplyProjectionJitter(skyboxProjZO, {jitterX, jitterY});
        }
        outConstants.InvViewProjection = glm::inverse(skyboxProjZO * skyCam.GetViewMatrix());
        outConstants.CameraPosition = glm::vec4(skyCam.GetPosition(), 1.0f);
        outConstants.SunDirection = glm::vec4(sunDir, sunElev);
        const float sunIntensity = world.DirectionalLight.has_value()
            ? std::max(0.0f, world.DirectionalLight->Intensity) : 0.0f;
        outConstants.SunColor = glm::vec4(glm::vec3(lighting.SunColor) * sunIntensity * activeSkybox.Intensity, dayFactor);
        outConstants.ZenithColor = glm::vec4(activeSkybox.ZenithColor, sunsetFactor);
        outConstants.HorizonColor = glm::vec4(activeSkybox.HorizonColor, activeSkybox.Turbidity);
        outConstants.GroundColor = glm::vec4(activeSkybox.GroundColor, activeSkybox.Exposure);
        const float skyboxToneMode = linearHdrOutput ? -1.0f : static_cast<float>(settings.ToneMappingMode);
        outConstants.Params = glm::vec4(activeSkybox.SunSize, activeSkybox.SunGlow, skyboxToneMode, linearHdrOutput ? 1.0f : settings.Gamma);
        if (hdrEnvironment) {
            const double authoredScale = std::isfinite(activeSkybox.Intensity) && std::isfinite(activeSkybox.Exposure)
                ? std::clamp(double(activeSkybox.Intensity) * std::max(0.0, double(activeSkybox.Exposure)), 0.0, 1e12) : 0.0;
            const float rotation = std::isfinite(activeSkybox.EnvironmentRotation)
                ? glm::radians(activeSkybox.EnvironmentRotation) : 0.0f;
            outConstants.Reserved[0] = glm::vec4(1, static_cast<float>(authoredScale * env.GetEnvironment().SourceExposure()), rotation, 0);
            outConstants.Params.z = linearHdrOutput ? -1.f : 0.f;
            outConstants.Params.w = linearHdrOutput ? 1.f : 2.2f;
        }

        auto* self = const_cast<SkyboxAndResolvePass*>(this);
        outPipeline = (reflectionMRT || sssMRT)
            ? self->GetOrCreateSkyboxPipeline(targetColorFormat, targetDepthFormat, targetSamples, reflectionMRT, sssMRT)
            : (targetColorFormat == nri::Format::RGBA16_SFLOAT && targetDepthFormat == nri::Format::D32_SFLOAT && m_SkyboxPipelineHDR && targetSamples == 1)
                ? m_SkyboxPipelineHDR.Get()
                : (targetColorFormat == nri::Format::RGBA8_UNORM && targetDepthFormat == nri::Format::D32_SFLOAT && m_SkyboxPipeline && targetSamples == 1)
                    ? m_SkyboxPipeline.Get()
                    : self->GetOrCreateSkyboxPipeline(targetColorFormat, targetDepthFormat, targetSamples);
        return outPipeline != nullptr;
    }

    bool SkyboxAndResolvePass::RecordSkybox(
        RHICommandBuffer& commands,
        RHIDescriptorPool& descriptorPool,
        PassRecorder& recorder,
        const RenderWorld& world,
        const PerspectiveCamera& camera,
        const SceneRenderSettings& settings,
        const SceneLighting& lighting,
        const EnvironmentCoordinator& env,
        const glm::vec4& cameraPosition,
        float jitterX,
        float jitterY,
        bool linearHdrOutput,
        bool reflectionMRT,
        bool sssMRT,
        nri::Format targetColorFormat,
        nri::Format targetDepthFormat,
        uint8_t targetSamples,
        uint32_t& ioDrawCallCount) {
        if (!(settings.EnableSkybox && m_SkyboxPipeline && lighting.Environment)) {
            return true;
        }
        RHISkyboxConstants skyboxConstants{};
        nri::Pipeline* activeSkyboxPipeline = nullptr;
        if (!ComputeSkyboxState(world, settings, lighting, env, camera, true, jitterX, jitterY,
                                linearHdrOutput, reflectionMRT, sssMRT, targetColorFormat,
                                targetDepthFormat, targetSamples, skyboxConstants, activeSkyboxPipeline)) {
            return true;
        }
        skyboxConstants.CameraPosition = cameraPosition;
        auto* skyboxCB = m_SkyboxConstantRing.GetActiveBuffer();
        if (!skyboxCB || !skyboxCB->UpdateData(&skyboxConstants, sizeof(RHISkyboxConstants)) ||
            !activeSkyboxPipeline) {
            return false;
        }
        commands.SetPipeline(activeSkyboxPipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_SkyboxPipelineLayout);
        if (skyboxCB->IsValid() && skyboxCB->GetCBV()) {
            commands.SetRootDescriptor(0, skyboxCB->GetCBV());
        }
        nri::DescriptorSet* activeSet = ResolveSkyboxSet(descriptorPool);
        if (!activeSet) return false;
        descriptorPool.Bind(commands.GetNative());
        if (!recorder.BindDescriptor(0, activeSet)) return false;
        commands.Draw(3, 1, 0, 0);
        ++ioDrawCallCount;
        return commands.IsRecording();
    }

    RenderPassResult SkyboxAndResolvePass::ParticlesAndResolveStagePass::Configure(const RenderPassContext& context) {
        if (!m_Binding.has_value() || !m_Binding->Enabled) {
            return {RenderPassStatus::Disabled, "ParticlesAndResolve: disabled"};
        }
        if (!context.World || !context.Camera || !context.Settings || !context.Graph ||
            !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("ParticlesAndResolve: incomplete active frame context");
        }
        return {};
    }

    void SkyboxAndResolvePass::ParticlesAndResolveStagePass::Declare(RenderGraph& graph) {
        if (!m_Binding.has_value() || !m_Binding->Enabled) return;
        const auto& b = *m_Binding;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        if (b.CopyParticleDepth) {
            graph.AddPass("ParticleDepthCopy", {
                {b.SceneDepth, Layout::CopySource},
                {b.ParticleDepth, Layout::CopyDest, Access::Write}});
        }
        std::vector<RenderGraph::Use> overlayUses{{b.SceneColor, Layout::ColorAttachment, Access::Write, Load::Load}};
        if (b.SceneDepthDSV) {
            overlayUses.push_back({b.SceneDepth, Layout::DepthStencilWrite, Access::Write, Load::Load});
        }
        if (b.CopyParticleDepth) {
            overlayUses.push_back({b.ParticleDepth, Layout::ShaderResource});
        }
        if (b.UseFog && b.FrameState && b.FrameState->Settings && b.FrameState->World &&
            b.FrameState->Settings->EnableParticles && b.ParticleRenderer && !b.FrameState->World->Particles.empty()) {
            overlayUses.push_back({b.FogIntegrated, Layout::ShaderResource});
            overlayUses.push_back({b.FogResolved, Layout::ShaderResource});
        }
        graph.AddPass("ParticlesAndPhysics", std::move(overlayUses));
        if (b.UseMSAA) {
            graph.AddPass("Resolve", {
                {b.SceneColor, Layout::ResolveSource},
                {b.ResolveDest, Layout::ResolveDest, Access::Write}});
        }
    }

    RenderPassResult SkyboxAndResolvePass::ParticlesAndResolveStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Binding.has_value() || !m_Binding->Enabled || !m_Binding->FrameState) {
            return RenderPassResult::Failed("ParticlesAndResolve: missing frame state");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Binding;
        auto& fs = *b.FrameState;
        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "ParticlesAndResolve: queue preparation failed"
                : fs.QueuesPrepareError);
        }
        if (context.Settings->EnableParticles && b.ParticleRenderer) {
            b.ParticleRenderer->SetVolumetricFog(
                b.UseFog ? fs.TransparentFogCBV : nullptr,
                b.UseFog ? fs.FroxelIntegratedTex : nullptr,
                b.UseFog ? fs.ResolvedFogMediaTex : nullptr);
            b.ParticleRenderer->BeginPreparation();
            fs.PreparedParticles.clear();
            for (const auto& batch : context.World->Particles) {
                if (!batch) return RenderPassResult::Failed("null particle snapshot");
                auto effective = batch->MaterialResolved
                    ? batch->Material
                    : ParticleMaterialAdapter::Resolve(batch->Config, batch->Resources);
                auto texture = (effective.UseTexture && fs.MaterialTextures)
                    ? fs.MaterialTextures->Get(effective.TexturePath, true) : nullptr;
                auto normal = (effective.UseNormalMap && fs.MaterialTextures)
                    ? fs.MaterialTextures->Get(effective.NormalMapPath, false) : nullptr;
                bool allocationFailed = false;
                if (!b.ParticleRenderer->PrepareInputs(*context.Graph, "ParticlesAndPhysics", batch->Pool,
                        texture ? texture->GetSRV() : nullptr,
                        normal ? normal->GetSRV() : nullptr,
                        b.CopyParticleDepth && b.ParticleSceneDepth ? b.ParticleSceneDepth->GetSRV() : nullptr,
                        b.UseReactive ? std::string_view("ReactiveMask") : std::string_view{},
                        &allocationFailed)) {
                    if (allocationFailed) {
                        if (context.View) {
                            context.View->Diagnostics().AddFallback(
                                "particle_draw_skipped:vertex_or_descriptor_allocation_failed");
                        }
                        continue;
                    }
                    return RenderPassResult::Failed("ParticlesAndPhysics: particle PrepareInputs failed");
                }
                fs.PreparedParticles.push_back({batch, std::move(effective), std::move(texture), std::move(normal)});
            }
        }
        if (!b.DeferPhysicsDebugOverlay && b.HasPhysicsDebug && b.PhysicsDebugRenderer) {
            if (!b.PhysicsDebugRenderer->PrepareFrameSlot() ||
                !context.Graph->DeclareRead("ParticlesAndPhysics", b.PhysicsDebugRenderer->GetConstantBuffer().GetCBV()) ||
                !context.Graph->DeclareBuffer("ParticlesAndPhysics", b.PhysicsDebugRenderer->GetVertexBuffer().AcquireLease(), RHIAccess::VertexBuffer)) {
                return RenderPassResult::Failed("ParticlesAndPhysics: physics debug buffer declaration failed");
            }
        }
        return {};
    }

    RenderPassResult SkyboxAndResolvePass::ParticlesAndResolveStagePass::Record(const RenderPassContext& context) {
        if (!m_Binding.has_value() || !m_Binding->FrameState || !context.Commands) {
            return RenderPassResult::Failed("ParticlesAndResolve: missing inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& b = *m_Binding;
        auto& fs = *b.FrameState;
        auto& commands = *context.Commands;

        if (b.CopyParticleDepth) {
            if (!m_Recorder.BeginPass("ParticleDepthCopy") || !b.ParticleSceneDepth || !b.SceneDepthTexture) {
                return RenderPassResult::Failed("ParticleDepthCopy: recording failed");
            }
            commands.CopyTexture(*b.ParticleSceneDepth->GetNative(), nullptr, *b.SceneDepthTexture, nullptr);
        }

        if (!m_Recorder.BeginPass("ParticlesAndPhysics")) {
            return RenderPassResult::Failed("ParticlesAndPhysics: begin pass failed");
        }

        nri::AttachmentDesc colorAtt{};
        colorAtt.descriptor = b.SceneTargetRTV;
        colorAtt.loadOp = nri::LoadOp::LOAD;
        colorAtt.storeOp = nri::StoreOp::STORE;
        nri::AttachmentDesc depthAtt{};
        nri::RenderingDesc renderDesc{};
        renderDesc.colors = &colorAtt;
        renderDesc.colorNum = 1;
        if (b.SceneDepthDSV) {
            depthAtt.descriptor = b.SceneDepthDSV;
            depthAtt.loadOp = nri::LoadOp::LOAD;
            depthAtt.storeOp = nri::StoreOp::STORE;
            renderDesc.depth = depthAtt;
        }
        m_Recorder.BeginRendering(renderDesc);
        const ViewPixelRect vpRect = b.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{0u, 0u, b.Width, b.Height}
            : b.ViewportPixelRect;
        commands.SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f});
        commands.SetScissor({
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)});

        if (context.Settings->EnableParticles && b.ParticleRenderer && !context.World->Particles.empty()) {
            b.ParticleRenderer->ResetMetrics();
            RHITexture* particleDepth = b.CopyParticleDepth ? b.ParticleSceneDepth : nullptr;
            b.ParticleRenderer->SetVolumetricFog(
                b.UseFog ? fs.TransparentFogCBV : nullptr,
                b.UseFog ? fs.FroxelIntegratedTex : nullptr,
                b.UseFog ? fs.ResolvedFogMediaTex : nullptr);
            b.ParticleRenderer->Begin(commands, *context.Camera, b.SceneTargetFormat, b.DepthFormat, b.SampleCount);
            b.ParticleRenderer->SetSceneDepth(particleDepth, b.Width, b.Height);
            for (const auto& prepared : fs.PreparedParticles) {
                const auto& batch = prepared.Batch;
                const auto& effective = prepared.Material;
                auto config = batch->Config;
                config.BlendMode = effective.BlendMode;
                config.LightingEnabled = effective.LightingEnabled;
                config.WrapLighting = effective.WrapLighting;
                config.ScatteringFactor = effective.ScatteringFactor;
                config.NormalMapStrength = effective.NormalMapStrength;
                if (!b.ParticleRenderer->Render(commands, batch->Pool, config,
                        prepared.Texture.get(), prepared.Normal.get(), config.SoftnessDistance,
                        batch->Position, batch->Rotation, batch->Scale, &effective)) {
                    b.ParticleRenderer->End();
                    m_Recorder.EndRendering();
                    return RenderPassResult::Failed("particle upload or recording failed");
                }
            }
            b.ParticleRenderer->End();
            if (b.DrawCallCount) *b.DrawCallCount += b.ParticleRenderer->GetDrawCallCount();
        }

        if (!b.DeferPhysicsDebugOverlay && b.HasPhysicsDebug && b.PhysicsDebugRenderer) {
            const glm::mat4 unjitteredVP = context.Camera->GetProjectionMatrixZO() * context.Camera->GetViewMatrix();
            b.PhysicsDebugRenderer->Begin(
                context.Camera->GetPosition(),
                unjitteredVP,
                b.SceneTargetFormat,
                b.DepthFormat,
                b.SampleCount,
                true,
                context.Settings->PhysicsDepthBias,
                context.Settings->PhysicsAlphaMultiplier);
            if (context.Settings->ShowPhysicsDebug && b.Physics) {
                b.Physics->DrawDebug(*b.PhysicsDebugRenderer, context.Settings->PhysicsDrawSettings);
            }
            for (const auto& line : context.World->DebugLines) {
                b.PhysicsDebugRenderer->DrawLineSegment(line.From, line.To, line.Color);
            }
            if (b.ViewOverrides && b.ViewOverrides->ExtraDebugLines) {
                for (const auto& line : *b.ViewOverrides->ExtraDebugLines) {
                    b.PhysicsDebugRenderer->DrawLineSegment(line.From, line.To, line.Color);
                }
            }
            if (!b.PhysicsDebugRenderer->End(commands)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("physics debug upload or recording failed");
            }
            if (b.DrawCallCount) *b.DrawCallCount += b.PhysicsDebugRenderer->GetDrawCallCount();
        }

        m_Recorder.EndRendering();

        if (b.UseMSAA && b.MSAAColorTarget && b.MSAAColorTarget->IsValid()) {
            nri::Texture* resolveDstTexture = b.ColorTarget;
            if (b.UseToneMap && b.IntermediateHDRTarget) {
                resolveDstTexture = b.IntermediateHDRTarget->GetNative();
            } else if (b.UseFXAA && b.IntermediateFXAATarget) {
                resolveDstTexture = b.IntermediateFXAATarget->GetNative();
            }
            if (!m_Recorder.BeginPass("Resolve") || !resolveDstTexture) {
                return RenderPassResult::Failed("Resolve: failed to begin resolve pass");
            }
            commands.ResolveTexture(resolveDstTexture, b.MSAAColorTarget->GetNative(), nri::ResolveOp::AVERAGE);
        }

        return commands.IsRecording() ? RenderPassResult{} : RenderPassResult::Failed("ParticlesAndResolve: command recording error");
    }

    void SkyboxAndResolvePass::ParticlesAndResolveStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Binding.reset();
    }

    RenderPassResult SkyboxAndResolvePass::PhysicsDebugOverlayStagePass::Configure(const RenderPassContext& context) {
        if (!m_Binding.has_value() || !m_Binding->Enabled) {
            return {RenderPassStatus::Disabled, "PhysicsDebugOverlay: disabled"};
        }
        if (!context.World || !context.Camera || !context.Settings || !context.Graph ||
            !context.Commands || !context.Commands->IsRecording() || !m_Binding->PhysicsDebugRenderer) {
            return RenderPassResult::Failed("PhysicsDebugOverlay: incomplete active frame context");
        }
        return {};
    }

    void SkyboxAndResolvePass::PhysicsDebugOverlayStagePass::Declare(RenderGraph& graph) {
        if (!m_Binding.has_value() || !m_Binding->Enabled) return;
        const auto& b = *m_Binding;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;
        graph.AddPass("PhysicsDebugOverlay", {
            {b.Output, Layout::ColorAttachment, Access::ReadWrite, Load::Load},
            {b.SceneDepth, Layout::DepthStencilWrite, Access::Write, Load::Load}});
    }

    RenderPassResult SkyboxAndResolvePass::PhysicsDebugOverlayStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Binding.has_value() || !m_Binding->Enabled || !m_Binding->PhysicsDebugRenderer) {
            return RenderPassResult::Failed("PhysicsDebugOverlay: missing inputs");
        }
        m_Recorder.Reset(&context);
        if (!m_Binding->PhysicsDebugRenderer->PrepareFrameSlot() ||
            !context.Graph->DeclareRead("PhysicsDebugOverlay", m_Binding->PhysicsDebugRenderer->GetConstantBuffer().GetCBV()) ||
            !context.Graph->DeclareBuffer("PhysicsDebugOverlay",
                                          m_Binding->PhysicsDebugRenderer->GetVertexBuffer().AcquireLease(),
                                          RHIAccess::VertexBuffer)) {
            return RenderPassResult::Failed("PhysicsDebugOverlay: buffer declaration failed");
        }
        return {};
    }

    RenderPassResult SkyboxAndResolvePass::PhysicsDebugOverlayStagePass::Record(const RenderPassContext& context) {
        if (!m_Binding.has_value() || !context.Commands || !m_Binding->PhysicsDebugRenderer) {
            return RenderPassResult::Failed("PhysicsDebugOverlay: missing inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& b = *m_Binding;
        if (!m_Recorder.BeginPass("PhysicsDebugOverlay")) {
            return RenderPassResult::Failed("PhysicsDebugOverlay: begin pass failed");
        }

        nri::AttachmentDesc dbgColor{};
        dbgColor.descriptor = b.ColorRTV;
        dbgColor.loadOp = nri::LoadOp::LOAD;
        dbgColor.storeOp = nri::StoreOp::STORE;
        nri::AttachmentDesc dbgDepth{};
        dbgDepth.descriptor = b.SceneDepthDSV;
        dbgDepth.loadOp = nri::LoadOp::LOAD;
        dbgDepth.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc dbgRender{};
        dbgRender.colors = &dbgColor;
        dbgRender.colorNum = 1;
        dbgRender.depth = dbgDepth;
        m_Recorder.BeginRendering(dbgRender);
        const ViewPixelRect vpRect = b.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{0u, 0u, b.Width, b.Height}
            : b.ViewportPixelRect;
        context.Commands->SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f});
        context.Commands->SetScissor({
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)});

        const glm::mat4 unjitteredVP = context.Camera->GetProjectionMatrixZO() * context.Camera->GetViewMatrix();
        b.PhysicsDebugRenderer->Begin(
            context.Camera->GetPosition(),
            unjitteredVP,
            b.ColorFormat,
            b.DepthFormat,
            1,
            true,
            context.Settings->PhysicsDepthBias,
            context.Settings->PhysicsAlphaMultiplier);
        PhysicsScene* activePhysics = context.Settings->ShowPhysicsDebug ? b.Physics : nullptr;
        if (context.Settings->ShowPhysicsDebug && activePhysics) {
            activePhysics->DrawDebug(*b.PhysicsDebugRenderer, context.Settings->PhysicsDrawSettings);
        }
        for (const auto& line : context.World->DebugLines) {
            b.PhysicsDebugRenderer->DrawLineSegment(line.From, line.To, line.Color);
        }
        if (b.ViewOverrides && b.ViewOverrides->ExtraDebugLines) {
            for (const auto& line : *b.ViewOverrides->ExtraDebugLines) {
                b.PhysicsDebugRenderer->DrawLineSegment(line.From, line.To, line.Color);
            }
        }
        if (!b.PhysicsDebugRenderer->End(*context.Commands)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("PhysicsDebugOverlay: recording failed");
        }
        if (b.DrawCallCount) *b.DrawCallCount += b.PhysicsDebugRenderer->GetDrawCallCount();
        m_Recorder.EndRendering();
        return {};
    }

    void SkyboxAndResolvePass::PhysicsDebugOverlayStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Binding.reset();
    }

    RenderPassResult SkyboxAndResolvePass::ExportStagePass::Configure(const RenderPassContext& context) {
        if (!m_Binding.has_value() || !context.Graph || !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("Export: incomplete active frame context");
        }
        return {};
    }

    void SkyboxAndResolvePass::ExportStagePass::Declare(RenderGraph& graph) {
        if (!m_Binding.has_value()) return;
        const auto& b = *m_Binding;
        using Layout = RHIResourceLayout;
        std::vector<RenderGraph::Use> exports{{b.Output, Layout::ShaderResource}};
        if (b.HasSceneDepth) exports.push_back({b.SceneDepth, Layout::DepthStencilRead});
        if (b.CaptureActive) exports.push_back({b.CaptureCubemap, Layout::ShaderResource});
        if (b.UseDDGI) {
            exports.push_back({b.DDGIOutput, Layout::ShaderResource});
            exports.push_back({b.DDGIDistanceOutput, Layout::ShaderResource});
        }
        graph.AddPass("Export", std::move(exports));
    }

    RenderPassResult SkyboxAndResolvePass::ExportStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Binding.has_value()) {
            return RenderPassResult::Failed("Export: missing binding");
        }
        m_Recorder.Reset(&context);
        if (m_Binding->Timestamps.Pool && m_Binding->Timestamps.Readback &&
            !context.Graph->DeclareBuffer(
                "Export",
                m_Binding->Timestamps.Readback->AcquireLease(),
                RHIAccess::CopyDest,
                RenderGraph::Access::Write)) {
            return RenderPassResult::Failed("Export: failed to declare timestamp readback write");
        }
        return {};
    }

    RenderPassResult SkyboxAndResolvePass::ExportStagePass::Record(const RenderPassContext& context) {
        if (!m_Binding.has_value() || !context.Graph || !context.Commands) {
            return RenderPassResult::Failed("Export: missing inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass("Export")) {
            return RenderPassResult::Failed("Export: begin pass failed");
        }
        const auto& ts = m_Binding->Timestamps;
        if (ts.Pool && ts.Readback && ts.Device) {
            if (context.TimestampSink) context.TimestampSink->OnEndGraphPass();
            auto& core = ts.Device->GetNRICore();
            core.CmdEndQuery(*context.Commands->GetNative(), *ts.Pool, 1);
            context.Commands->TransitionBuffer(ts.Readback->GetNative(), RHIAccess::None, RHIAccess::CopyDest);
            if (!context.Commands->IsRecording()) {
                return RenderPassResult::Failed("Export: timestamp readback recording failed");
            }
            const uint32_t queryCount = ts.QueryCount ? *ts.QueryCount : 0u;
            core.CmdCopyQueries(*context.Commands->GetNative(), *ts.Pool, 0, queryCount,
                *ts.Readback->GetNative(), 0);
        }
        if (!context.Graph->IsComplete()) {
            return RenderPassResult::Failed("Export: graph incomplete");
        }
        if (context.View && context.View->Diagnostics().IsPassActive()) {
            context.View->Diagnostics().EndPass();
        }
        return {};
    }

    void SkyboxAndResolvePass::ExportStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Binding.reset();
    }
}
