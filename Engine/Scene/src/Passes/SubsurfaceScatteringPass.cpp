#include "SubsurfaceScatteringPass.hpp"
#include <Axle/RenderContracts.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/ScenePassConstants.hpp>
#include <Axle/SceneRenderSettings.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIMesh.hpp>
#include <algorithm>
#include <cmath>

namespace Axle::Passes {
    using namespace RHI;

    namespace {
        RHISSSConstants BuildSSSConstants(const SubsurfaceRecordInputs& i, float dirX, float dirY) {
            RHISSSConstants constants{};
            constants.InvProjection = glm::inverse(i.ProjectionZO);
            const uint32_t w = std::max(1u, i.Width);
            const uint32_t h = std::max(1u, i.Height);
            constants.ScreenSize = glm::vec4(static_cast<float>(w), static_cast<float>(h),
                                             1.0f / static_cast<float>(w), 1.0f / static_cast<float>(h));
            const float projScale = 0.5f * std::abs(dirX * i.ProjectionZO[0][0] + dirY * i.ProjectionZO[1][1]);
            constants.DirectionAndProj = glm::vec4(dirX, dirY, projScale, 0.035f);
            constants.Reserved[0].x = std::abs(i.ProjectionZO[2][3]) > 0.5f ? 1.0f : 0.0f;
            const bool linearHDR = i.Settings.EnableToneMapping;
            constants.SSSParams = glm::vec4(0.06f, 0.25f, 0.65f, linearHDR ? 1.0f : 0.0f);
            return constants;
        }
    }

    bool SubsurfaceScatteringPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!CompileShaders(device) || !CreatePipelineLayout() || !CreatePipelines()) {
            Shutdown();
            return false;
        }
        if (!m_LinearSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge)) ||
            !m_PointSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            AXLE_CORE_WARN("SubsurfaceScatteringPass: Failed to initialize SSS samplers.");
            Shutdown();
            return false;
        }
        RHIDescriptorPoolDesc sssPoolDesc;
        sssPoolDesc.DebugName = "SSSDescriptors";
        sssPoolDesc.MaxDescriptorSets = 8;
        sssPoolDesc.MaxTextures = 32;
        sssPoolDesc.MaxSamplers = 16;
        sssPoolDesc.MaxStorageTextures = 8;
        sssPoolDesc.MaxConstantBuffers = 8;
        if (!m_DescriptorPool.Init(sssPoolDesc)) {
            AXLE_CORE_WARN("SubsurfaceScatteringPass: Failed to initialize Descriptor Pool.");
            Shutdown();
            return false;
        }
        m_BlurHDescriptorSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0);
        m_BlurVDescriptorSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0);
        if (!m_BlurHDescriptorSet || !m_BlurVDescriptorSet) {
            Shutdown();
            return false;
        }
        if (!m_DescriptorPool.UpdateSampler(m_BlurHDescriptorSet, 6, 0, m_LinearSampler.GetNative()) ||
            !m_DescriptorPool.UpdateSampler(m_BlurHDescriptorSet, 7, 0, m_PointSampler.GetNative()) ||
            !m_DescriptorPool.UpdateSampler(m_BlurVDescriptorSet, 6, 0, m_LinearSampler.GetNative()) ||
            !m_DescriptorPool.UpdateSampler(m_BlurVDescriptorSet, 7, 0, m_PointSampler.GetNative())) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void SubsurfaceScatteringPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_BlurHPipeline = nullptr;
        m_PipelineLayout.Shutdown();
        m_BlurHDescriptorSet = nullptr;
        m_BlurVDescriptorSet = nullptr;
        m_DescriptorPool.Shutdown();
        m_LinearSampler.Shutdown();
        m_PointSampler.Shutdown();
        m_VertexShader = {};
        m_BlurHPixelShader = {};
        m_BlurVPixelShader = {};
        m_Initialized = false;
    }

    bool SubsurfaceScatteringPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("SSS.hlsl", shaderPath, shaderSource, "SubsurfaceScatteringPass")) return false;
        return CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                   m_VertexShader, "SubsurfaceScatteringPass VS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSBlurH", RHIShaderStage::Fragment,
                   m_BlurHPixelShader, "SubsurfaceScatteringPass BlurH PS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSBlurVComposite", RHIShaderStage::Fragment,
                   m_BlurVPixelShader, "SubsurfaceScatteringPass BlurV PS");
    }

    bool SubsurfaceScatteringPass::CreatePipelineLayout() {
        nri::RootDescriptorDesc rootDesc{};
        rootDesc.registerIndex = 0;
        rootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc ranges[8]{};
        for (uint32_t t = 0; t < 6; ++t) {
            ranges[t].baseRegisterIndex = t;
            ranges[t].descriptorNum = 1;
            ranges[t].descriptorType = nri::DescriptorType::TEXTURE;
            ranges[t].shaderStages = nri::StageBits::FRAGMENT_SHADER;
            ranges[t].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        }
        ranges[6].baseRegisterIndex = 0;
        ranges[6].descriptorNum = 1;
        ranges[6].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[6].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[6].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        ranges[7].baseRegisterIndex = 1;
        ranges[7].descriptorNum = 1;
        ranges[7].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[7].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[7].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc descSet{};
        descSet.registerSpace = 1;
        descSet.ranges = ranges;
        descSet.rangeNum = 8;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootDesc;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &descSet;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_PipelineLayout.Init(layoutDesc);
    }

    nri::Pipeline* SubsurfaceScatteringPass::CreatePipelineForShader(
        const RHIShaderBytecode& pixelShader, nri::Format colorFormat) {
        if (!m_PipelineLayout.IsValid() || !m_VertexShader.IsValid() || !pixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_PipelineLayout, m_VertexShader, pixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    bool SubsurfaceScatteringPass::CreatePipelines() {
        m_BlurHPipeline = CreatePipelineForShader(m_BlurHPixelShader, nri::Format::RGBA16_SFLOAT);
        return m_BlurHPipeline != nullptr;
    }

    nri::Pipeline* SubsurfaceScatteringPass::GetOrCreateCompositePipeline(nri::Format colorFormat) {
        return CreatePipelineForShader(m_BlurVPixelShader, colorFormat);
    }

    RenderPassResult SubsurfaceScatteringPass::Configure(const RenderPassContext&) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("SubsurfaceScatteringPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return {RenderPassStatus::Disabled, "SubsurfaceScatteringPass: disabled"};
        }
        return {};
    }

    void SubsurfaceScatteringPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        Declare(graph, m_Frame->Resources);
    }

    RenderPassResult SubsurfaceScatteringPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("SubsurfaceScatteringPass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (!GetOrCreateCompositePipeline(m_Frame->SceneTargetFormat) ||
            !m_Recorder.PrepareUniform("SSSBlurH", sizeof(RHISSSConstants)) ||
            !m_Recorder.PrepareUniform("SSSBlurV", sizeof(RHISSSConstants))) {
            return RenderPassResult::Failed("SubsurfaceScatteringPass: failed to prepare uniforms or composite pipeline");
        }
        return {};
    }

    RenderPassResult SubsurfaceScatteringPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Settings) {
            return RenderPassResult::Failed("SubsurfaceScatteringPass: missing frame inputs");
        }
        m_Recorder.SetContext(&context);
        auto* compositePipeline = GetOrCreateCompositePipeline(m_Frame->SceneTargetFormat);
        const SubsurfaceRecordInputs inputs{
            *m_Frame->Settings, m_Frame->Targets, m_Frame->ProjectionZO,
            m_Frame->SceneTarget, m_Frame->SceneDepthTarget, m_Frame->SceneTargetRTV,
            compositePipeline, m_Frame->Width, m_Frame->Height,
            m_Frame->OpaqueColor, m_Frame->OpaqueDepth, m_Frame->OpaqueNormal};
        return Record(*context.Commands, inputs, m_Recorder)
            ? RenderPassResult{}
            : RenderPassResult::Failed("SubsurfaceScatteringPass: recording failed");
    }

    void SubsurfaceScatteringPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    bool SubsurfaceScatteringPass::SceneRequiresSubsurfacePass(const RenderWorld& world,
                                                               const SceneRenderSettings& settings,
                                                               uint8_t sampleCount) {
        if (!settings.EnableSubsurfaceScattering || sampleCount != 1u) {
            return false;
        }
        return std::any_of(world.Meshes.begin(), world.Meshes.end(), [](const auto& mesh) {
            if (!mesh.NativeView || !mesh.NativeView->IsValid()) return false;
            const auto& material = mesh.Material;
            if (material.RHIMaterialAsset) {
                const auto& desc = material.RHIMaterialAsset->GetDesc();
                return desc.SurfaceType < SurfaceType::Transparent &&
                       (material.UseCustomShader || (desc.SubsurfaceEnabled && desc.SubsurfaceRadius > 0.0f));
            }
            return material.SubsurfaceEnabled && material.SubsurfaceRadius > 0.0f;
        });
    }

    void SubsurfaceScatteringPass::Declare(RenderGraph& graph, const SubsurfaceResources& r) {
        using Layout = RHI::RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        graph.AddPass("SSSCopy", {
            {r.SceneColor, Layout::CopySource}, {r.Input, Layout::CopyDest, Access::Write},
            {r.SceneDepth, Layout::CopySource}, {r.Depth, Layout::CopyDest, Access::Write}});
        graph.AddPass("SSSBlurH", {
            {r.Diffuse, Layout::ShaderResource}, {r.Depth, Layout::ShaderResource},
            {r.SceneNormal, Layout::ShaderResource}, {r.Control, Layout::ShaderResource},
            {r.Input, Layout::ShaderResource}, {r.Crisp, Layout::ShaderResource},
            {r.Temp, Layout::ColorAttachment, Access::Write, Load::Clear}});
        graph.AddPass("SSSBlurV", {
            {r.Temp, Layout::ShaderResource}, {r.Depth, Layout::ShaderResource},
            {r.SceneNormal, Layout::ShaderResource}, {r.Control, Layout::ShaderResource},
            {r.Input, Layout::ShaderResource}, {r.Crisp, Layout::ShaderResource},
            {r.SceneColor, Layout::ColorAttachment, Access::Write, Load::Clear}});
    }

    bool SubsurfaceScatteringPass::Record(RHICommandBuffer& commands,
                                          const SubsurfaceRecordInputs& i,
                                          PassRecorder& recorder) {
        auto* sceneColorCopy = i.OpaqueColor;
        auto* depthCopy = i.OpaqueDepth;
        auto* normalTex = i.OpaqueNormal;
        auto* sssDiffuse = i.Targets ? i.Targets->GetSubsurfaceDiffuse() : nullptr;
        auto* sssControl = i.Targets ? i.Targets->GetSubsurfaceControl() : nullptr;
        auto* sssTemp = i.Targets ? i.Targets->GetSubsurfaceTemp() : nullptr;
        auto* sssCrisp = i.Targets ? i.Targets->GetSubsurfaceCrisp() : nullptr;
        if (!IsInitialized() ||
            !sceneColorCopy || !depthCopy || !normalTex || !sssDiffuse || !sssControl || !sssTemp || !sssCrisp || !sssCrisp->GetSRV() ||
            !sceneColorCopy->IsValid() || !depthCopy->IsValid() || !normalTex->IsValid() ||
            !sssDiffuse->IsValid() || !sssControl->IsValid() || !sssTemp->IsValid() ||
            !i.SceneTarget || !i.SceneDepthTarget || !i.SceneTargetRTV ||
            !i.CompositePipeline) {
            return false;
        }

        if (!recorder.BeginPass("SSSCopy")) return false;
        commands.CopyTexture(*sceneColorCopy->GetNative(), nullptr, *i.SceneTarget, nullptr);
        commands.CopyTexture(*depthCopy->GetNative(), nullptr, *i.SceneDepthTarget, nullptr);

        auto& pool = m_DescriptorPool;
        const nri::Viewport vp{0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f};
        const nri::Rect scissor{0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height)};

        // Horizontal Separable SSS Pass
        {
            if (!recorder.BeginPass("SSSBlurH")) return false;
            const auto hConstants = BuildSSSConstants(i, 1.0f, 0.0f);
            if (!recorder.Uniform().UpdateData(&hConstants, sizeof(hConstants)) ||
                !pool.UpdateTexture(m_BlurHDescriptorSet, 0, 0, sssDiffuse->GetSRV()) ||
                !pool.UpdateTexture(m_BlurHDescriptorSet, 1, 0, depthCopy->GetSRV()) ||
                !pool.UpdateTexture(m_BlurHDescriptorSet, 2, 0, normalTex->GetSRV()) ||
                !pool.UpdateTexture(m_BlurHDescriptorSet, 3, 0, sssControl->GetSRV()) ||
                !pool.UpdateTexture(m_BlurHDescriptorSet, 4, 0, sceneColorCopy->GetSRV()) ||
                !pool.UpdateTexture(m_BlurHDescriptorSet, 5, 0, sssCrisp->GetSRV()) ||
                !pool.UpdateSampler(m_BlurHDescriptorSet, 6, 0, m_LinearSampler.GetNative()) ||
                !pool.UpdateSampler(m_BlurHDescriptorSet, 7, 0, m_PointSampler.GetNative())) {
                return false;
            }
            nri::AttachmentDesc att{};
            att.descriptor = sssTemp->GetRTV();
            att.loadOp = nri::LoadOp::CLEAR;
            att.storeOp = nri::StoreOp::STORE;
            att.clearValue.color.f = {0.0f, 0.0f, 0.0f, 0.0f};
            nri::RenderingDesc renderDesc{};
            renderDesc.colors = &att;
            renderDesc.colorNum = 1;
            recorder.BeginRendering(renderDesc);
            commands.SetViewport(vp);
            commands.SetScissor(scissor);
            commands.SetPipeline(m_BlurHPipeline);
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
            commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
            pool.Bind(commands.GetNative());
            if (!recorder.BindDescriptor(0, m_BlurHDescriptorSet, nri::BindPoint::GRAPHICS)) {
                recorder.EndRendering();
                return false;
            }
            commands.Draw(3, 1, 0, 0);
            recorder.EndRendering();
        }

        // Vertical Separable SSS Pass + Recombine with crisp specular & untouched non-SSS scene
        {
            if (!recorder.BeginPass("SSSBlurV")) return false;
            const auto vConstants = BuildSSSConstants(i, 0.0f, 1.0f);
            if (!recorder.Uniform().UpdateData(&vConstants, sizeof(vConstants)) ||
                !pool.UpdateTexture(m_BlurVDescriptorSet, 0, 0, sssTemp->GetSRV()) ||
                !pool.UpdateTexture(m_BlurVDescriptorSet, 1, 0, depthCopy->GetSRV()) ||
                !pool.UpdateTexture(m_BlurVDescriptorSet, 2, 0, normalTex->GetSRV()) ||
                !pool.UpdateTexture(m_BlurVDescriptorSet, 3, 0, sssControl->GetSRV()) ||
                !pool.UpdateTexture(m_BlurVDescriptorSet, 4, 0, sceneColorCopy->GetSRV()) ||
                !pool.UpdateTexture(m_BlurVDescriptorSet, 5, 0, sssCrisp->GetSRV()) ||
                !pool.UpdateSampler(m_BlurVDescriptorSet, 6, 0, m_LinearSampler.GetNative()) ||
                !pool.UpdateSampler(m_BlurVDescriptorSet, 7, 0, m_PointSampler.GetNative())) {
                return false;
            }
            nri::AttachmentDesc att{};
            att.descriptor = i.SceneTargetRTV;
            att.loadOp = nri::LoadOp::CLEAR;
            att.storeOp = nri::StoreOp::STORE;
            att.clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
            nri::RenderingDesc renderDesc{};
            renderDesc.colors = &att;
            renderDesc.colorNum = 1;
            recorder.BeginRendering(renderDesc);
            commands.SetViewport(vp);
            commands.SetScissor(scissor);
            commands.SetPipeline(i.CompositePipeline);
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
            commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
            pool.Bind(commands.GetNative());
            if (!recorder.BindDescriptor(0, m_BlurVDescriptorSet, nri::BindPoint::GRAPHICS)) {
                recorder.EndRendering();
                return false;
            }
            commands.Draw(3, 1, 0, 0);
            recorder.EndRendering();
        }
        return commands.IsRecording();
    }
}
