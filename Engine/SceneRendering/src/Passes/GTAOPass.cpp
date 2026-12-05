#include "GTAOPass.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <algorithm>

namespace Kite::Passes {
    using namespace RHI;

    namespace {
        RHIGTAOConstants BuildConstants(const GTAORecordInputs& i) {
            RHIGTAOConstants constants{};
            constants.InvProjection = glm::inverse(i.ProjectionZO);
            constants.View = i.Camera.GetViewMatrix();
            constants.Projection = i.ProjectionZO;
            const uint32_t width = i.Targets->GetGTAO()->GetWidth();
            const uint32_t height = i.Targets->GetGTAO()->GetHeight();
            constants.ScreenSize = glm::vec4(float(width), float(height), 1.0f / width, 1.0f / height);
            const float maxRadiusPx = std::max(i.Settings.GTAORadiusPixels * 2.0f, 16.0f);
            const float projRadiusScale = 0.5f * static_cast<float>(height) * std::abs(i.ProjectionZO[1][1]);
            constants.GTAOParams = glm::vec4(i.Settings.GTAORadiusPixels * 0.5f,
                i.Settings.EnableGTAO ? i.Settings.GTAOStrength : 0.0f, 0.0025f, std::max(0.1f, i.Settings.GTAOPower));
            constants.Reserved[0] = glm::vec4(
                std::max(0.05f, i.Settings.GTAOWorldRadius),
                projRadiusScale,
                std::clamp(i.Settings.GTAOFalloffStart, 0.05f, 0.95f),
                maxRadiusPx);
            constants.Reserved[1] = glm::vec4(
                static_cast<float>(std::clamp(i.Settings.GTAOSliceCount, 2u, 8u)),
                static_cast<float>(std::clamp(i.Settings.GTAOStepCount, 2u, 8u)),
                0.0f, 0.0f);
            if (i.World.DirectionalLight && i.Settings.EnableContactShadows) {
                const auto direction = i.World.DirectionalLight->Direction;
                const glm::vec3 sunDir = glm::dot(direction, direction) > 1e-12f ? glm::normalize(direction) : glm::vec3(0, 1, 0);
                constants.SunDirView = glm::vec4(glm::mat3(i.Camera.GetViewMatrix()) * sunDir, 1.0f);
                constants.ContactParams = glm::vec4(
                    i.Settings.ContactShadowLengthPixels * 0.5f,
                    static_cast<float>(std::clamp(i.Settings.ContactShadowSteps, 8u, 32u)),
                    i.Settings.ContactShadowStrength, 0.05f);
            }
            return constants;
        }
    }

    bool GTAOPass::Init(RHIDevice& device) {
        Shutdown();
        if (!CompileShaders(device) || !CreatePipelineLayouts() || !CreatePipelines()) {
            Shutdown();
            return false;
        }
        if (!m_Sampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("GTAOPass: Failed to initialize Linear Clamp Sampler.");
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 16;
        ringDesc.PoolDesc.MaxTextures = 64;
        ringDesc.PoolDesc.MaxSamplers = 16;
        ringDesc.PoolDesc.MaxStorageTextures = 16;
        ringDesc.PoolDesc.MaxConstantBuffers = 16;
        ringDesc.MinSlots = 3;
        ringDesc.MaxSlots = 8;
        ringDesc.DebugName = "GTAODescriptorRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.resize(5, nullptr);
                sets[0] = pool.AllocateDescriptorSet(m_ComputePipelineLayout, 0);
                sets[1] = pool.AllocateDescriptorSet(m_ComputePipelineLayout, 1);
                sets[2] = pool.AllocateDescriptorSet(m_UpsamplePipelineLayout, 0);
                sets[3] = pool.AllocateDescriptorSet(m_UpsamplePipelineLayout, 1);
                sets[4] = pool.AllocateDescriptorSet(m_ApplyPipelineLayout, 0);
                if (!sets[0] || !sets[1] || !sets[2] || !sets[3] || !sets[4]) return false;
                return pool.UpdateSampler(sets[0], 2, 0, m_Sampler.GetNative()) &&
                       pool.UpdateSampler(sets[2], 3, 0, m_Sampler.GetNative()) &&
                       pool.UpdateSampler(sets[4], 3, 0, m_Sampler.GetNative());
            })) {
            KITE_CORE_WARN("GTAOPass: Failed to initialize Descriptor Ring.");
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void GTAOPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_ComputePipeline = nullptr;
        m_UpsamplePipeline = nullptr;
        m_ApplyPipelineSDR = nullptr;
        m_ApplyPipelineHDR = nullptr;
        m_ComputePipelineLayout.Shutdown();
        m_UpsamplePipelineLayout.Shutdown();
        m_ApplyPipelineLayout.Shutdown();
        m_DescriptorRing.Shutdown();
        m_Sampler.Shutdown();
        m_ComputeShader = {};
        m_UpsampleShader = {};
        m_ApplyVertexShader = {};
        m_ApplyPixelShader = {};
        m_Initialized = false;
    }

    bool GTAOPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("GTAO.hlsl", shaderPath, shaderSource, "GTAOPass")) return false;
        return CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSMain", RHIShaderStage::Compute,
                   m_ComputeShader, "GTAOPass CS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSUpsample", RHIShaderStage::Compute,
                   m_UpsampleShader, "GTAOPass Upsample CS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                   m_ApplyVertexShader, "GTAOPass VS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                   m_ApplyPixelShader, "GTAOPass PS");
    }

    bool GTAOPass::CreatePipelineLayouts() {
        nri::RootDescriptorDesc compRootDesc{};
        compRootDesc.registerIndex = 0;
        compRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        compRootDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc compTexRanges[3]{};
        compTexRanges[0].baseRegisterIndex = 0;
        compTexRanges[0].descriptorNum = 1;
        compTexRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        compTexRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compTexRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        compTexRanges[1].baseRegisterIndex = 1;
        compTexRanges[1].descriptorNum = 1;
        compTexRanges[1].descriptorType = nri::DescriptorType::TEXTURE;
        compTexRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compTexRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        compTexRanges[2].baseRegisterIndex = 0;
        compTexRanges[2].descriptorNum = 1;
        compTexRanges[2].descriptorType = nri::DescriptorType::SAMPLER;
        compTexRanges[2].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compTexRanges[2].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc compStorageRanges[1]{};
        compStorageRanges[0].baseRegisterIndex = 0;
        compStorageRanges[0].descriptorNum = 1;
        compStorageRanges[0].descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        compStorageRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compStorageRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc compDescSets[2]{};
        compDescSets[0].registerSpace = 1;
        compDescSets[0].ranges = compTexRanges;
        compDescSets[0].rangeNum = 3;
        compDescSets[1].registerSpace = 2;
        compDescSets[1].ranges = compStorageRanges;
        compDescSets[1].rangeNum = 1;

        nri::PipelineLayoutDesc compLayoutDesc{};
        compLayoutDesc.rootRegisterSpace = 0;
        compLayoutDesc.rootDescriptors = &compRootDesc;
        compLayoutDesc.rootDescriptorNum = 1;
        compLayoutDesc.descriptorSets = compDescSets;
        compLayoutDesc.descriptorSetNum = 2;
        compLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_ComputePipelineLayout.Init(compLayoutDesc)) return false;

        nri::DescriptorRangeDesc upsampleTexRanges[4]{};
        for (uint32_t idx = 0; idx < 4; ++idx) {
            upsampleTexRanges[idx].baseRegisterIndex = idx < 3 ? idx : 0;
            upsampleTexRanges[idx].descriptorNum = 1;
            upsampleTexRanges[idx].descriptorType = idx < 3 ? nri::DescriptorType::TEXTURE : nri::DescriptorType::SAMPLER;
            upsampleTexRanges[idx].shaderStages = nri::StageBits::COMPUTE_SHADER;
            upsampleTexRanges[idx].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        }
        nri::DescriptorSetDesc upsampleDescSets[2]{};
        upsampleDescSets[0].registerSpace = 1;
        upsampleDescSets[0].ranges = upsampleTexRanges;
        upsampleDescSets[0].rangeNum = 4;
        upsampleDescSets[1].registerSpace = 2;
        upsampleDescSets[1].ranges = compStorageRanges;
        upsampleDescSets[1].rangeNum = 1;

        nri::PipelineLayoutDesc upsampleLayoutDesc{};
        upsampleLayoutDesc.rootRegisterSpace = 0;
        upsampleLayoutDesc.rootDescriptors = &compRootDesc;
        upsampleLayoutDesc.rootDescriptorNum = 1;
        upsampleLayoutDesc.descriptorSets = upsampleDescSets;
        upsampleLayoutDesc.descriptorSetNum = 2;
        upsampleLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_UpsamplePipelineLayout.Init(upsampleLayoutDesc)) return false;

        nri::RootDescriptorDesc applyRootDesc{};
        applyRootDesc.registerIndex = 0;
        applyRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        applyRootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc applyRanges[4]{};
        for (uint32_t idx = 0; idx < 4; ++idx) {
            applyRanges[idx].baseRegisterIndex = idx < 3 ? idx : 0;
            applyRanges[idx].descriptorNum = 1;
            applyRanges[idx].descriptorType = idx < 3 ? nri::DescriptorType::TEXTURE : nri::DescriptorType::SAMPLER;
            applyRanges[idx].shaderStages = nri::StageBits::FRAGMENT_SHADER;
            applyRanges[idx].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        }

        nri::DescriptorSetDesc applyDescSet{};
        applyDescSet.registerSpace = 1;
        applyDescSet.ranges = applyRanges;
        applyDescSet.rangeNum = 4;

        nri::PipelineLayoutDesc applyLayoutDesc{};
        applyLayoutDesc.rootRegisterSpace = 0;
        applyLayoutDesc.rootDescriptors = &applyRootDesc;
        applyLayoutDesc.rootDescriptorNum = 1;
        applyLayoutDesc.descriptorSets = &applyDescSet;
        applyLayoutDesc.descriptorSetNum = 1;
        applyLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_ApplyPipelineLayout.Init(applyLayoutDesc);
    }

    nri::Pipeline* GTAOPass::GetOrCreateApplyPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_ApplyPipelineSDR) return m_ApplyPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_ApplyPipelineHDR) return m_ApplyPipelineHDR;
        if (!m_ApplyPipelineLayout.IsValid() || !m_ApplyVertexShader.IsValid() || !m_ApplyPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_ApplyPipelineLayout, m_ApplyVertexShader, m_ApplyPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    bool GTAOPass::CreatePipelines() {
        auto& cache = RHIPipelineCache::Get();
        RHIComputePipelineDesc compDesc;
        compDesc.Layout = &m_ComputePipelineLayout;
        compDesc.ComputeShader = m_ComputeShader;
        m_ComputePipeline = cache.GetOrCreateComputePipeline(compDesc);

        RHIComputePipelineDesc upsampleDesc;
        upsampleDesc.Layout = &m_UpsamplePipelineLayout;
        upsampleDesc.ComputeShader = m_UpsampleShader;
        m_UpsamplePipeline = cache.GetOrCreateComputePipeline(upsampleDesc);

        m_ApplyPipelineSDR = GetOrCreateApplyPipeline(nri::Format::RGBA8_UNORM);
        m_ApplyPipelineHDR = GetOrCreateApplyPipeline(nri::Format::RGBA16_SFLOAT);
        return m_ComputePipeline != nullptr && m_UpsamplePipeline != nullptr &&
               m_ApplyPipelineSDR != nullptr && m_ApplyPipelineHDR != nullptr;
    }

    RenderPassResult GTAOPass::Configure(const RenderPassContext& context) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("GTAOPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return {RenderPassStatus::Disabled, "GTAOPass: disabled"};
        }
        if (!context.Capabilities.Compute || !context.Capabilities.StorageTextures) {
            return RenderPassResult::Failed("GTAOPass: compute/storage capability unavailable");
        }
        return {};
    }

    void GTAOPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        if (m_Frame->PreLightingOnly) DeclarePreLighting(graph, m_Frame->Resources);
        else Declare(graph, m_Frame->Resources);
    }

    RenderPassResult GTAOPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("GTAOPass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (!m_Recorder.PrepareUniform("GTAOCompute", sizeof(RHIGTAOConstants))) {
            return RenderPassResult::Failed("GTAOPass: failed to prepare compute uniform");
        }
        if (m_Frame->PreLightingOnly) {
            if (!m_Recorder.PrepareUniform("GTAOUpsample", sizeof(RHIGTAOConstants))) {
                return RenderPassResult::Failed("GTAOPass: failed to prepare upsample uniform");
            }
        } else {
            if (!GetOrCreateApplyPipeline(m_Frame->SceneTargetFormat) ||
                !m_Recorder.PrepareUniform("GTAOApply", sizeof(RHIGTAOConstants))) {
                return RenderPassResult::Failed("GTAOPass: failed to prepare apply uniform");
            }
        }
        return {};
    }

    RenderPassResult GTAOPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->World ||
            !m_Frame->Camera || !m_Frame->Settings) {
            return RenderPassResult::Failed("GTAOPass: missing frame inputs");
        }
        m_Recorder.SetContext(&context);
        uint32_t localDispatch = 0;
        uint32_t& dispatchRef = m_Frame->DispatchCount ? *m_Frame->DispatchCount : localDispatch;
        const GTAORecordInputs inputs{
            *m_Frame->World, *m_Frame->Camera, *m_Frame->Settings, m_Frame->Targets,
            m_Frame->ProjectionZO, m_Frame->SceneTarget, m_Frame->SceneDepthTarget,
            m_Frame->SceneTargetRTV, m_Frame->SceneTargetFormat,
            m_Frame->Width, m_Frame->Height, dispatchRef,
            m_Frame->OpaqueColor, m_Frame->OpaqueDepth, m_Frame->OpaqueNormal,
            m_Frame->NeedsDepthCopy};
        const bool ok = m_Frame->PreLightingOnly
            ? RecordPreLighting(*context.Commands, inputs, m_Recorder)
            : Record(*context.Commands, inputs, m_Recorder);
        return ok ? RenderPassResult{} : RenderPassResult::Failed("GTAOPass: recording failed");
    }

    void GTAOPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    void GTAOPass::DeclarePreLighting(RenderGraph& graph, const GTAOResources& r) const {
        if (r.NeedsDepthCopy) {
            graph.AddPass("GTAODepthCopy", {
                {r.SceneDepth, RHI::RHIResourceLayout::CopySource},
                {r.Depth, RHI::RHIResourceLayout::CopyDest, RenderGraph::Access::Write}});
        }
        graph.AddPass("GTAOCompute", RenderGraph::PassQueue::AsyncCompute, {
            {r.Depth, RHI::RHIResourceLayout::ShaderResource}, {r.SceneNormal, RHI::RHIResourceLayout::ShaderResource},
            {r.Storage, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write}});
        graph.AddPass("GTAOUpsample", RenderGraph::PassQueue::AsyncCompute, {
            {r.Depth, RHI::RHIResourceLayout::ShaderResource}, {r.SceneNormal, RHI::RHIResourceLayout::ShaderResource},
            {r.Storage, RHI::RHIResourceLayout::ShaderResource},
            {r.ResolvedStorage, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write}});
    }

    bool GTAOPass::RecordPreLighting(RHICommandBuffer& commands,
                                     const GTAORecordInputs& i,
                                     PassRecorder& recorder) {
        if (!IsInitialized() || !m_DescriptorRing.EnsureIdleSlot(false)) return false;
        if (i.NeedsDepthCopy) {
            if (!i.OpaqueDepth || !i.OpaqueDepth->IsValid() || !i.SceneDepthTarget) return false;
            if (!recorder.BeginPass("GTAODepthCopy")) return false;
            recorder.Commands().CopyTexture(*i.OpaqueDepth->GetNative(), nullptr, *i.SceneDepthTarget, nullptr);
        }
        return RecordCompute(commands, i, recorder) && RecordUpsample(commands, i, recorder);
    }

    void GTAOPass::Declare(RenderGraph& graph, const GTAOResources& r) const {
        using Layout = RHI::RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;
        graph.AddPass("GTAOCopy", {{r.SceneColor, Layout::CopySource}, {r.Input, Layout::CopyDest, Access::Write},
            {r.SceneDepth, Layout::CopySource}, {r.Depth, Layout::CopyDest, Access::Write}});
        graph.AddPass("GTAOCompute", RenderGraph::PassQueue::AsyncCompute, {
            {r.Depth, Layout::ShaderResource}, {r.SceneNormal, Layout::ShaderResource},
            {r.Storage, Layout::ShaderResourceStorage, Access::Write}});
        graph.AddPass("GTAOApply", {
            {r.Depth, Layout::ShaderResource}, {r.Storage, Layout::ShaderResource},
            {r.Input, Layout::ShaderResource},
            {r.SceneColor, Layout::ColorAttachment, Access::Write, Load::Clear}});
    }

    bool GTAOPass::Record(RHICommandBuffer& commands,
                          const GTAORecordInputs& i,
                          PassRecorder& recorder) {
        auto* color = i.OpaqueColor;
        auto* depth = i.OpaqueDepth;
        auto* target = i.Targets ? i.Targets->GetGTAO() : nullptr;
        if (!IsInitialized() || !color || !depth || !target || !color->IsValid() || !depth->IsValid() ||
            !target->IsValid() || !i.SceneTarget || !i.SceneDepthTarget || !i.SceneTargetRTV ||
            i.Width == 0 || i.Height == 0) {
            return false;
        }

        if (!m_DescriptorRing.EnsureIdleSlot(false)) return false;

        if (!recorder.BeginPass("GTAOCopy")) return false;
        recorder.Commands().CopyTexture(*color->GetNative(), nullptr, *i.SceneTarget, nullptr);
        recorder.Commands().CopyTexture(*depth->GetNative(), nullptr, *i.SceneDepthTarget, nullptr);

        if (!RecordCompute(commands, i, recorder)) return false;
        auto constants = BuildConstants(i);

        // Reconstruction uses full-resolution scene texels and queries AO
        // dimensions separately. This bounded post-composite remains available
        // as a legacy fallback; the native forward path consumes visibility.
        const uint32_t fullWidth = std::max(1u, i.Width);
        const uint32_t fullHeight = std::max(1u, i.Height);
        constants.ScreenSize = glm::vec4(static_cast<float>(fullWidth), static_cast<float>(fullHeight),
            1.0f / static_cast<float>(fullWidth), 1.0f / static_cast<float>(fullHeight));

        auto* pool = m_DescriptorRing.GetActivePool();
        auto* applySet = m_DescriptorRing.GetActiveSet(4);
        if (!pool || !applySet) return false;

        if (!recorder.BeginPass("GTAOApply") || !recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !pool->UpdateTexture(applySet, 0, 0, depth->GetSRV()) ||
            !pool->UpdateTexture(applySet, 1, 0, target->GetSRV()) ||
            !pool->UpdateTexture(applySet, 2, 0, color->GetSRV()) ||
            !pool->UpdateSampler(applySet, 3, 0, m_Sampler.GetNative())) {
            return false;
        }
        auto& applyCmd = recorder.Commands();
        nri::Pipeline* applyPipeline = GetOrCreateApplyPipeline(i.SceneTargetFormat);
        if (!applyPipeline) return false;
        nri::AttachmentDesc attachment{};
        attachment.descriptor = i.SceneTargetRTV;
        attachment.loadOp = nri::LoadOp::CLEAR;
        attachment.storeOp = nri::StoreOp::STORE;
        attachment.clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
        nri::RenderingDesc rendering{};
        rendering.colors = &attachment;
        rendering.colorNum = 1;
        recorder.BeginRendering(rendering);
        applyCmd.SetViewport({0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f});
        applyCmd.SetScissor({0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height)});
        applyCmd.SetPipeline(applyPipeline);
        applyCmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_ApplyPipelineLayout);
        applyCmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
        pool->Bind(applyCmd.GetNative());
        if (!recorder.BindDescriptor(0, applySet, nri::BindPoint::GRAPHICS)) {
            recorder.EndRendering();
            return false;
        }
        applyCmd.Draw(3, 1, 0, 0);
        recorder.EndRendering();
        return applyCmd.IsRecording();
    }

    bool GTAOPass::RecordCompute(RHICommandBuffer& commands,
                                 const GTAORecordInputs& i,
                                 PassRecorder& recorder) {
        auto* depth = i.OpaqueDepth;
        auto* target = i.Targets ? i.Targets->GetGTAO() : nullptr;
        if (!IsInitialized() || !depth || !target || !depth->IsValid() || !target->IsValid()) return false;
        auto* pool = m_DescriptorRing.GetActivePool();
        auto* computeTextureSet = m_DescriptorRing.GetActiveSet(0);
        auto* computeStorageSet = m_DescriptorRing.GetActiveSet(1);
        if (!pool || !computeTextureSet || !computeStorageSet) return false;
        if (!recorder.BeginPass("GTAOCompute")) return false;
        auto& computeCmd = recorder.Commands();
        auto constants = BuildConstants(i);
        const uint32_t gtaoWidth = target->GetWidth();
        const uint32_t gtaoHeight = target->GetHeight();
        if (!recorder.Uniform().UpdateData(&constants, sizeof(constants))) return false;

        if (!pool->UpdateTexture(computeTextureSet, 0, 0, depth->GetSRV())) return false;
        nri::Descriptor* normalSRV = i.OpaqueNormal && i.OpaqueNormal->IsValid()
            ? i.OpaqueNormal->GetSRV() : RHI::RHIMaterial::GetDefaultBlackTexture()->GetSRV();
        if (!pool->UpdateTexture(computeTextureSet, 1, 0, normalSRV) ||
            !pool->UpdateSampler(computeTextureSet, 2, 0, m_Sampler.GetNative()) ||
            !pool->UpdateStorageTexture(computeStorageSet, 0, 0, target->GetUAV())) {
            return false;
        }
        computeCmd.SetPipeline(m_ComputePipeline);
        computeCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ComputePipelineLayout);
        computeCmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
        pool->Bind(computeCmd.GetNative());
        if (!recorder.BindDescriptor(0, computeTextureSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(1, computeStorageSet, nri::BindPoint::COMPUTE)) {
            return false;
        }
        computeCmd.Dispatch((gtaoWidth + 7) / 8, (gtaoHeight + 7) / 8, 1);
        ++i.DispatchCount;

        return computeCmd.IsRecording();
    }

    bool GTAOPass::RecordUpsample(RHICommandBuffer& commands,
                                  const GTAORecordInputs& i,
                                  PassRecorder& recorder) {
        auto* depth = i.OpaqueDepth;
        auto* halfTarget = i.Targets ? i.Targets->GetGTAO() : nullptr;
        auto* resolvedTarget = i.Targets ? i.Targets->GetGTAOResolved() : nullptr;
        if (!IsInitialized() || !depth || !halfTarget || !resolvedTarget ||
            !depth->IsValid() || !halfTarget->IsValid() || !resolvedTarget->IsValid() ||
            !m_UpsamplePipeline) {
            return false;
        }
        auto* pool = m_DescriptorRing.GetActivePool();
        auto* upsampleTextureSet = m_DescriptorRing.GetActiveSet(2);
        auto* upsampleStorageSet = m_DescriptorRing.GetActiveSet(3);
        if (!pool || !upsampleTextureSet || !upsampleStorageSet) return false;
        if (!recorder.BeginPass("GTAOUpsample")) return false;
        auto& upsampleCmd = recorder.Commands();
        auto constants = BuildConstants(i);
        const uint32_t fullWidth = resolvedTarget->GetWidth();
        const uint32_t fullHeight = resolvedTarget->GetHeight();
        constants.ScreenSize = glm::vec4(static_cast<float>(fullWidth), static_cast<float>(fullHeight),
            1.0f / static_cast<float>(fullWidth), 1.0f / static_cast<float>(fullHeight));
        if (!recorder.Uniform().UpdateData(&constants, sizeof(constants))) return false;

        if (!pool->UpdateTexture(upsampleTextureSet, 0, 0, depth->GetSRV())) return false;
        nri::Descriptor* normalSRV = i.OpaqueNormal && i.OpaqueNormal->IsValid()
            ? i.OpaqueNormal->GetSRV() : RHI::RHIMaterial::GetDefaultBlackTexture()->GetSRV();
        if (!pool->UpdateTexture(upsampleTextureSet, 1, 0, normalSRV) ||
            !pool->UpdateTexture(upsampleTextureSet, 2, 0, halfTarget->GetSRV()) ||
            !pool->UpdateSampler(upsampleTextureSet, 3, 0, m_Sampler.GetNative()) ||
            !pool->UpdateStorageTexture(upsampleStorageSet, 0, 0, resolvedTarget->GetUAV())) {
            return false;
        }
        upsampleCmd.SetPipeline(m_UpsamplePipeline);
        upsampleCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_UpsamplePipelineLayout);
        upsampleCmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
        pool->Bind(upsampleCmd.GetNative());
        if (!recorder.BindDescriptor(0, upsampleTextureSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(1, upsampleStorageSet, nri::BindPoint::COMPUTE)) {
            return false;
        }
        upsampleCmd.Dispatch((fullWidth + 7) / 8, (fullHeight + 7) / 8, 1);
        ++i.DispatchCount;

        return upsampleCmd.IsRecording();
    }

    bool GTAOPass::IsPreLightingDataflowSupported() {
        return true;
    }

    bool GTAOPass::IsSeparateIndirectTargetRequired() {
        return OcclusionContract::IsSeparateIndirectTargetRequired(OcclusionContract::DataflowMode::PreLightingSeparated);
    }

    std::string_view GTAOPass::GetIndirectTargetDecisionRationale() {
        return OcclusionContract::GetIndirectTargetDecisionRationale();
    }
}
