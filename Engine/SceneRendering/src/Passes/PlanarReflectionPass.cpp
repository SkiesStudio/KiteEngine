#include "PlanarReflectionPass.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <algorithm>
#include <cmath>

namespace Kite::Passes {
    using namespace RHI;

    bool PlanarReflectionPass::Init(RHIDevice& device) {
        Shutdown();
        if (!CompileShaders(device) || !CreatePipelineLayout() || !CreatePipelines()) {
            Shutdown();
            return false;
        }
        if (!m_Sampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("PlanarReflectionPass: Failed to initialize Clamp Sampler.");
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 4;
        ringDesc.PoolDesc.MaxTextures = 16;
        ringDesc.PoolDesc.MaxSamplers = 4;
        ringDesc.MinSlots = 3;
        ringDesc.MaxSlots = 8;
        ringDesc.DebugName = "PlanarDescriptorRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                auto* set = pool.AllocateDescriptorSet(m_PipelineLayout, 0);
                if (!set || !pool.UpdateSampler(set, 6, 0, m_Sampler.GetNative())) return false;
                sets.push_back(set);
                return true;
            })) {
            KITE_CORE_WARN("PlanarReflectionPass: Failed to initialize Descriptor Ring.");
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void PlanarReflectionPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_PipelineSDR = nullptr;
        m_PipelineHDR = nullptr;
        m_PipelineLayout.Shutdown();
        m_VertexShader = {};
        m_ApplyPixelShader = {};
        m_CopyPixelShader = {};
        m_DescriptorRing.Shutdown();
        m_Sampler.Shutdown();
        m_Initialized = false;
    }

    bool PlanarReflectionPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("PlanarReflection.hlsl", shaderPath, shaderSource, "PlanarReflectionPass")) return false;
        return CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                   m_VertexShader, "PlanarReflectionPass VS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                   m_ApplyPixelShader, "PlanarReflectionPass PS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSCopyMain", RHIShaderStage::Fragment,
                   m_CopyPixelShader, "PlanarReflectionPass Copy PS");
    }

    bool PlanarReflectionPass::CreatePipelineLayout() {
        nri::RootDescriptorDesc applyRootDesc{};
        applyRootDesc.registerIndex = 0;
        applyRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        applyRootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc applyRanges[7]{};
        for (uint32_t i = 0; i < 7; ++i) {
            applyRanges[i].baseRegisterIndex = i < 6 ? i : 0;
            applyRanges[i].descriptorNum = 1;
            applyRanges[i].descriptorType = i < 6 ? nri::DescriptorType::TEXTURE : nri::DescriptorType::SAMPLER;
            applyRanges[i].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        }

        nri::DescriptorSetDesc applyDescSet{};
        applyDescSet.registerSpace = 1;
        applyDescSet.ranges = applyRanges;
        applyDescSet.rangeNum = 7;

        nri::PipelineLayoutDesc applyLayoutDesc{};
        applyLayoutDesc.rootRegisterSpace = 0;
        applyLayoutDesc.rootDescriptors = &applyRootDesc;
        applyLayoutDesc.rootDescriptorNum = 1;
        applyLayoutDesc.descriptorSets = &applyDescSet;
        applyLayoutDesc.descriptorSetNum = 1;
        applyLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_PipelineLayout.Init(applyLayoutDesc);
    }

    nri::Pipeline* PlanarReflectionPass::GetOrCreatePlanarApplyPipeline(nri::Format colorFormat, bool copyOnly) {
        if (!copyOnly) {
            if (colorFormat == nri::Format::RGBA8_UNORM && m_PipelineSDR) return m_PipelineSDR;
            if (colorFormat == nri::Format::RGBA16_SFLOAT && m_PipelineHDR) return m_PipelineHDR;
        }
        const auto& pixelShader = copyOnly ? m_CopyPixelShader : m_ApplyPixelShader;
        if (!m_PipelineLayout.IsValid() || !m_VertexShader.IsValid() || !pixelShader.IsValid()) {
            return nullptr;
        }
        // Convex blend over current HDR scene (`baseLit + prevSpec`) ->
        // `baseLit + lerp(prevSpec, planarSpec, wPlanar)`.
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_PipelineLayout, m_VertexShader, pixelShader, colorFormat,
            copyOnly ? RHIBlendAttachmentDesc::Opaque() : RHIBlendAttachmentDesc::AlphaBlend());
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    bool PlanarReflectionPass::CreatePipelines() {
        m_PipelineSDR = GetOrCreatePlanarApplyPipeline(nri::Format::RGBA8_UNORM);
        m_PipelineHDR = GetOrCreatePlanarApplyPipeline(nri::Format::RGBA16_SFLOAT);
        return m_PipelineSDR != nullptr && m_PipelineHDR != nullptr;
    }

    RenderPassResult PlanarReflectionPass::Configure(const RenderPassContext&) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("PlanarReflectionPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return {RenderPassStatus::Disabled, "PlanarReflectionPass: disabled"};
        }
        return {};
    }

    void PlanarReflectionPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        Declare(graph, m_Frame->Resources);
    }

    RenderPassResult PlanarReflectionPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("PlanarReflectionPass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (!GetOrCreatePlanarApplyPipeline(m_Frame->SceneTargetFormat) ||
            !m_Recorder.PrepareUniform("PlanarResolve", sizeof(RHIPlanarReflectionConstants))) {
            return RenderPassResult::Failed("PlanarReflectionPass: failed to prepare uniform");
        }
        return {};
    }

    RenderPassResult PlanarReflectionPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Camera || !m_Frame->Settings) {
            return RenderPassResult::Failed("PlanarReflectionPass: missing frame inputs");
        }
        m_Recorder.SetContext(&context);
        uint32_t localDrawCalls = 0;
        uint32_t& drawCallRef = m_Frame->DrawCallCount ? *m_Frame->DrawCallCount : localDrawCalls;
        const PlanarReflectionRecordInputs inputs{
            *m_Frame->Camera, *m_Frame->Settings, m_Frame->Reflector, m_Frame->ReflectedViewProj,
            m_Frame->ProjectionZO, m_Frame->Targets, m_Frame->SceneTarget, m_Frame->SceneDepthTarget,
            m_Frame->SceneTargetRTV, m_Frame->SceneTargetFormat, m_Frame->Width, m_Frame->Height,
            m_Frame->NeedsColorCopy, m_Frame->NeedsDepthCopy,
            m_Frame->OpaqueColor, m_Frame->OpaqueDepth, m_Frame->OpaqueNormal, drawCallRef};
        return Record(*context.Commands, inputs, m_Recorder)
            ? RenderPassResult{}
            : RenderPassResult::Failed("PlanarReflectionPass: recording failed");
    }

    void PlanarReflectionPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    void PlanarReflectionPass::Declare(RenderGraph& graph, const PlanarReflectionResources& r) const {
        using Layout = RHI::RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        if (r.NeedsColorCopy || r.NeedsDepthCopy) {
            std::vector<RenderGraph::Use> copyUses;
            if (r.NeedsColorCopy) {
                copyUses.push_back({r.SceneColor, Layout::CopySource});
                copyUses.push_back({r.Input, Layout::CopyDest, Access::Write});
            }
            if (r.NeedsDepthCopy) {
                copyUses.push_back({r.SceneDepth, Layout::CopySource});
                copyUses.push_back({r.Depth, Layout::CopyDest, Access::Write});
            }
            graph.AddPass("PlanarCopy", std::move(copyUses));
        }

        graph.AddPass("PlanarResolve", {
            {r.Depth, Layout::ShaderResource},
            {r.SceneNormal, Layout::ShaderResource},
            {r.Input, Layout::ShaderResource},
            {r.Environment, Layout::ShaderResource},
            {r.Response, Layout::ShaderResource},
            {r.PlanarColor, Layout::ShaderResource},
            {r.SceneColor, Layout::ColorAttachment, Access::Write, Load::Load}});

        // Explicit release pass ordering read completion on the imported planar color texture.
        graph.AddPass("PlanarRelease", {
            {r.PlanarColor, Layout::ShaderResource}},
            {"PlanarResolve"});
    }

    bool PlanarReflectionPass::Record(RHICommandBuffer& commands,
                                      const PlanarReflectionRecordInputs& i,
                                      PassRecorder& recorder) {
        auto* color = i.OpaqueColor;
        auto* depth = i.OpaqueDepth;
        auto* normal = i.OpaqueNormal;
        auto* envSpec = i.Targets ? i.Targets->Get(RHI::RHIViewTarget::ReflectionEnvironment) : nullptr;
        auto* response = i.Targets ? i.Targets->Get(RHI::RHIViewTarget::ReflectionResponse) : nullptr;
        auto* planarColor = i.Targets ? i.Targets->GetPlanarColor() : nullptr;

        if (!IsInitialized() || !color || !color->IsValid() || !depth || !depth->IsValid() ||
            !normal || !normal->IsValid() || !envSpec || !envSpec->IsValid() ||
            !response || !response->IsValid() || !planarColor || !planarColor->IsValid() ||
            !i.SceneTarget || !i.SceneTargetRTV || !i.SceneDepthTarget ||
            i.Width == 0 || i.Height == 0) {
            return false;
        }

        if (i.NeedsColorCopy || i.NeedsDepthCopy) {
            if (!recorder.BeginPass("PlanarCopy")) {
                return false;
            }
            if (i.NeedsColorCopy) {
                commands.CopyTexture(*color->GetNative(), nullptr, *i.SceneTarget, nullptr);
            }
            if (i.NeedsDepthCopy) {
                commands.CopyTexture(*depth->GetNative(), nullptr, *i.SceneDepthTarget, nullptr);
            }
        }

        nri::Pipeline* applyPipeline = GetOrCreatePlanarApplyPipeline(i.SceneTargetFormat);
        if (!applyPipeline) {
            return false;
        }

        const PlanarReflectionContract::PlanarReflectionSurface surface =
            PlanarReflectionContract::BuildSurfaceFromReflector(i.Reflector);
        if (!surface.Valid) {
            return false;
        }

        const float maxRoughness = std::min(
            std::isfinite(i.Settings.PlanarReflectionMaxRoughness)
                ? std::clamp(i.Settings.PlanarReflectionMaxRoughness, 0.02f, 1.0f)
                : PlanarReflectionContract::DefaultMaxRoughness,
            std::isfinite(i.Reflector.MaxRoughness)
                ? std::clamp(i.Reflector.MaxRoughness, 0.02f, 1.0f)
                : PlanarReflectionContract::DefaultMaxRoughness);

        const float strength =
            std::clamp(std::isfinite(i.Settings.PlanarReflectionStrength) ? i.Settings.PlanarReflectionStrength : 1.0f, 0.0f, 2.0f) *
            std::clamp(std::isfinite(i.Reflector.Intensity) ? i.Reflector.Intensity : 1.0f, 0.0f, 2.0f);

        RHIPlanarReflectionConstants constants{};
        constants.View = i.Camera.GetViewMatrix();
        constants.InvView = glm::inverse(constants.View);
        constants.InvProjection = glm::inverse(i.ProjectionZO);
        constants.ReflectedViewProj = i.ReflectedViewProj;
        constants.PlaneWorld = glm::vec4(surface.Normal, -glm::dot(surface.Normal, surface.Position)); // Geometric receiver plane, without capture clipping bias.
        constants.PlaneOriginExtent = glm::vec4(surface.Position, surface.HalfExtents.x);
        constants.PlaneTangentExtent = glm::vec4(surface.Tangent, surface.HalfExtents.y);
        constants.PlaneBitangentFade = glm::vec4(surface.Bitangent, std::min(surface.EdgeFadeDistance, std::min(surface.HalfExtents.x, surface.HalfExtents.y)));
        constants.PlanarParams = glm::vec4(
            strength,
            maxRoughness,
            0.02f,
            i.Reflector.ClipToExtents ? 1.0f : 0.0f);
        constants.PlanarScreenSize = glm::vec4(
            static_cast<float>(i.Width),
            static_cast<float>(i.Height),
            static_cast<float>(planarColor->GetWidth()),
            static_cast<float>(planarColor->GetHeight()));

        if (!m_DescriptorRing.EnsureIdleSlot(false)) {
            return false;
        }
        auto* pool = m_DescriptorRing.GetActivePool();
        auto* applySet = m_DescriptorRing.GetActiveSet(0);
        if (!pool || !applySet) {
            return false;
        }

        if (!recorder.BeginPass("PlanarResolve")) {
            return false;
        }
        if (!recorder.Uniform().UpdateData(&constants, sizeof(constants))) {
            return false;
        }

        if (!pool->UpdateTexture(applySet, 0, 0, depth->GetSRV()) ||
            !pool->UpdateTexture(applySet, 1, 0, normal->GetSRV()) ||
            !pool->UpdateTexture(applySet, 2, 0, color->GetSRV()) ||
            !pool->UpdateTexture(applySet, 3, 0, envSpec->GetSRV()) ||
            !pool->UpdateTexture(applySet, 4, 0, response->GetSRV()) ||
            !pool->UpdateTexture(applySet, 5, 0, planarColor->GetSRV()) ||
            !pool->UpdateSampler(applySet, 6, 0, m_Sampler.GetNative())) {
            return false;
        }

        nri::AttachmentDesc applyColorAttachment{};
        applyColorAttachment.descriptor = i.SceneTargetRTV;
        applyColorAttachment.loadOp = nri::LoadOp::LOAD;
        applyColorAttachment.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc applyDesc{};
        applyDesc.colors = &applyColorAttachment;
        applyDesc.colorNum = 1;

        recorder.BeginRendering(applyDesc);
        commands.SetViewport({0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f});
        commands.SetScissor({0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height)});
        commands.SetPipeline(applyPipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
        pool->Bind(commands.GetNative());
        if (!recorder.BindDescriptor(0, applySet, nri::BindPoint::GRAPHICS)) {
            recorder.EndRendering();
            return false;
        }
        commands.Draw(3, 1, 0, 0);
        ++i.DrawCallCount;
        recorder.EndRendering();

        return recorder.BeginPass("PlanarRelease");
    }

    bool PlanarReflectionPass::RecordScratchResample(RHICommandBuffer& cmd,
                                                     RHITexture& srcColor,
                                                     RHITexture& dstCandidate,
                                                     RHIDescriptorPool& copyPool,
                                                     RHIBuffer& copyConstants,
                                                     std::string& outDiagnostic) {
        auto* pipeline = GetOrCreatePlanarApplyPipeline(ToNRIFormat(dstCandidate.GetFormat()), true);
        RHIDescriptorPoolDesc poolDesc;
        poolDesc.MaxDescriptorSets = 1;
        poolDesc.MaxTextures = 6;
        poolDesc.MaxSamplers = 1;
        if (!IsInitialized() || !pipeline || (!copyPool.IsValid() && !copyPool.Init(poolDesc)) ||
            (!copyConstants.IsValid() && !copyConstants.Init(RHIBufferDesc::Constant(sizeof(RHIPlanarReflectionConstants), RHIMemoryLocation::HostUpload)))) {
            outDiagnostic = "PLANAR_RESAMPLE_SETUP_FAILED";
            return false;
        }
        auto* set = copyPool.AllocateDescriptorSet(m_PipelineLayout, 0);
        if (!set) {
            outDiagnostic = "PLANAR_RESAMPLE_DESCRIPTOR_FAILED";
            return false;
        }
        for (uint32_t slot = 0; slot < 6; ++slot) {
            if (!copyPool.UpdateTexture(set, slot, 0, srcColor.GetSRV())) {
                outDiagnostic = "PLANAR_RESAMPLE_DESCRIPTOR_FAILED";
                return false;
            }
        }
        if (!copyPool.UpdateSampler(set, 6, 0, m_Sampler.GetNative())) {
            outDiagnostic = "PLANAR_RESAMPLE_SAMPLER_FAILED";
            return false;
        }
        cmd.TransitionTexture(srcColor.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
        cmd.TransitionTexture(dstCandidate.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
        nri::AttachmentDesc attachment{};
        attachment.descriptor = dstCandidate.GetRTV();
        attachment.loadOp = nri::LoadOp::CLEAR;
        attachment.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc rendering{};
        rendering.colors = &attachment;
        rendering.colorNum = 1;
        cmd.BeginRendering(rendering);
        cmd.SetViewport({0.0f, 0.0f, static_cast<float>(dstCandidate.GetWidth()), static_cast<float>(dstCandidate.GetHeight()), 0.0f, 1.0f});
        cmd.SetScissor({0, 0, static_cast<nri::Dim_t>(dstCandidate.GetWidth()), static_cast<nri::Dim_t>(dstCandidate.GetHeight())});
        cmd.SetPipeline(pipeline);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        cmd.SetRootDescriptor(0, copyConstants.GetCBV());
        copyPool.Bind(cmd.GetNative());
        cmd.SetDescriptorSet(nri::BindPoint::GRAPHICS, 0, set);
        cmd.Draw(3, 1, 0, 0);
        cmd.EndRendering();
        cmd.TransitionTexture(dstCandidate.GetNative(), RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
        return cmd.IsRecording();
    }
}
