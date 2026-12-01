#include "ScreenSpaceReflectionPass.hpp"
#include "EnvironmentCoordinator.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <algorithm>

namespace Kite::Passes {
    using namespace RHI;

    bool ScreenSpaceReflectionPass::Init(RHIDevice& device) {
        Shutdown();
        if (!CompileShaders(device) || !CreatePipelineLayouts() || !CreatePipelines()) {
            Shutdown();
            return false;
        }
        if (!m_Sampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("ScreenSpaceReflectionPass: Failed to initialize Trilinear Clamp Sampler.");
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 28;
        ringDesc.PoolDesc.MaxTextures = 80;
        ringDesc.PoolDesc.MaxSamplers = 24;
        ringDesc.PoolDesc.MaxStorageTextures = 24;
        ringDesc.PoolDesc.MaxConstantBuffers = 16;
        ringDesc.MinSlots = 3;
        ringDesc.MaxSlots = 8;
        ringDesc.DebugName = "SSRDescriptorRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.resize(11, nullptr);
                sets[0] = pool.AllocateDescriptorSet(m_ComputePipelineLayout, 0);
                sets[1] = pool.AllocateDescriptorSet(m_ComputePipelineLayout, 1);
                sets[2] = pool.AllocateDescriptorSet(m_ApplyPipelineLayout, 0);
                if (!sets[0] || !sets[1] || !sets[2]) return false;
                for (uint32_t level = 0; level < 4; ++level) {
                    sets[3 + level] = pool.AllocateDescriptorSet(m_DownsamplePipelineLayout, 0);
                    sets[7 + level] = pool.AllocateDescriptorSet(m_DownsamplePipelineLayout, 1);
                    if (!sets[3 + level] || !sets[7 + level] ||
                        !pool.UpdateSampler(sets[3 + level], 1, 0, m_Sampler.GetNative())) {
                        return false;
                    }
                }
                return pool.UpdateSampler(sets[0], 3, 0, m_Sampler.GetNative()) &&
                       pool.UpdateSampler(sets[2], 9, 0, m_Sampler.GetNative());
            })) {
            KITE_CORE_WARN("ScreenSpaceReflectionPass: Failed to initialize Descriptor Ring.");
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void ScreenSpaceReflectionPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_ComputePipeline = nullptr;
        m_DownsamplePipeline = nullptr;
        m_ApplyPipelineSDR = nullptr;
        m_ApplyPipelineHDR = nullptr;
        m_ComputePipelineLayout.Shutdown();
        m_DownsamplePipelineLayout.Shutdown();
        m_ApplyPipelineLayout.Shutdown();
        m_DescriptorRing.Shutdown();
        m_Sampler.Shutdown();
        m_ComputeShader = {};
        m_DownsampleShader = {};
        m_ApplyVertexShader = {};
        m_ApplyPixelShader = {};
        m_Initialized = false;
    }

    bool ScreenSpaceReflectionPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("SSR.hlsl", shaderPath, shaderSource, "ScreenSpaceReflectionPass")) return false;
        return CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSMain", RHIShaderStage::Compute,
                   m_ComputeShader, "SSRPass CS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "DownsampleColorCS", RHIShaderStage::Compute,
                   m_DownsampleShader, "SSRPass Downsample CS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                   m_ApplyVertexShader, "SSRPass VS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                   m_ApplyPixelShader, "SSRPass PS");
    }

    bool ScreenSpaceReflectionPass::CreatePipelineLayouts() {
        nri::RootDescriptorDesc compRootDesc{};
        compRootDesc.registerIndex = 0;
        compRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        compRootDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc compTexRanges[4]{};
        compTexRanges[0].baseRegisterIndex = 0;
        compTexRanges[0].descriptorNum = 8;
        compTexRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        compTexRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compTexRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        compTexRanges[1].baseRegisterIndex = 8;
        compTexRanges[1].descriptorNum = 1;
        compTexRanges[1].descriptorType = nri::DescriptorType::TEXTURE;
        compTexRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compTexRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        compTexRanges[2].baseRegisterIndex = 9;
        compTexRanges[2].descriptorNum = 1;
        compTexRanges[2].descriptorType = nri::DescriptorType::TEXTURE;
        compTexRanges[2].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compTexRanges[2].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        compTexRanges[3].baseRegisterIndex = 0;
        compTexRanges[3].descriptorNum = 1;
        compTexRanges[3].descriptorType = nri::DescriptorType::SAMPLER;
        compTexRanges[3].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compTexRanges[3].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc compStorageRanges[1]{};
        compStorageRanges[0].baseRegisterIndex = 0;
        compStorageRanges[0].descriptorNum = 1;
        compStorageRanges[0].descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        compStorageRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compStorageRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc compDescSets[2]{};
        compDescSets[0].registerSpace = 1;
        compDescSets[0].ranges = compTexRanges;
        compDescSets[0].rangeNum = 4;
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

        nri::DescriptorRangeDesc dsTexRanges[2]{};
        dsTexRanges[0].baseRegisterIndex = 0;
        dsTexRanges[0].descriptorNum = 1;
        dsTexRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        dsTexRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        dsTexRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        dsTexRanges[1].baseRegisterIndex = 0;
        dsTexRanges[1].descriptorNum = 1;
        dsTexRanges[1].descriptorType = nri::DescriptorType::SAMPLER;
        dsTexRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        dsTexRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc dsStorageRange{};
        dsStorageRange.baseRegisterIndex = 0;
        dsStorageRange.descriptorNum = 1;
        dsStorageRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        dsStorageRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        dsStorageRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc dsSets[2]{};
        dsSets[0].registerSpace = 1;
        dsSets[0].ranges = dsTexRanges;
        dsSets[0].rangeNum = 2;
        dsSets[1].registerSpace = 2;
        dsSets[1].ranges = &dsStorageRange;
        dsSets[1].rangeNum = 1;

        nri::PipelineLayoutDesc dsLayoutDesc{};
        dsLayoutDesc.rootRegisterSpace = 0;
        dsLayoutDesc.rootDescriptors = &compRootDesc;
        dsLayoutDesc.rootDescriptorNum = 1;
        dsLayoutDesc.descriptorSets = dsSets;
        dsLayoutDesc.descriptorSetNum = 2;
        dsLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_DownsamplePipelineLayout.Init(dsLayoutDesc)) return false;

        // Forward reflection resolve inputs: Depth, SSR hit, SceneColor, EnvSpec, Resp, SSRColor0..3, Sampler.
        nri::RootDescriptorDesc applyRootDesc{};
        applyRootDesc.registerIndex = 0;
        applyRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        applyRootDesc.shaderStages = nri::StageBits::ALL;
        nri::DescriptorRangeDesc applyRanges[10]{};
        for (uint32_t i = 0; i < 10; ++i) {
            applyRanges[i].baseRegisterIndex = i < 9 ? i : 0;
            applyRanges[i].descriptorNum = 1;
            applyRanges[i].descriptorType = i < 9 ? nri::DescriptorType::TEXTURE : nri::DescriptorType::SAMPLER;
            applyRanges[i].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        }

        nri::DescriptorSetDesc applyDescSet{};
        applyDescSet.registerSpace = 1;
        applyDescSet.ranges = applyRanges;
        applyDescSet.rangeNum = 10;

        nri::PipelineLayoutDesc applyLayoutDesc{};
        applyLayoutDesc.rootRegisterSpace = 0;
        applyLayoutDesc.rootDescriptors = &applyRootDesc;
        applyLayoutDesc.rootDescriptorNum = 1;
        applyLayoutDesc.descriptorSets = &applyDescSet;
        applyLayoutDesc.descriptorSetNum = 1;
        applyLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_ApplyPipelineLayout.Init(applyLayoutDesc);
    }

    nri::Pipeline* ScreenSpaceReflectionPass::GetOrCreateApplyPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_ApplyPipelineSDR) return m_ApplyPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_ApplyPipelineHDR) return m_ApplyPipelineHDR;
        if (!m_ApplyPipelineLayout.IsValid() || !m_ApplyVertexShader.IsValid() || !m_ApplyPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_ApplyPipelineLayout, m_ApplyVertexShader, m_ApplyPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    bool ScreenSpaceReflectionPass::CreatePipelines() {
        auto& cache = RHIPipelineCache::Get();
        RHIComputePipelineDesc compDesc;
        compDesc.Layout = &m_ComputePipelineLayout;
        compDesc.ComputeShader = m_ComputeShader;
        m_ComputePipeline = cache.GetOrCreateComputePipeline(compDesc);

        RHIComputePipelineDesc dsDesc;
        dsDesc.Layout = &m_DownsamplePipelineLayout;
        dsDesc.ComputeShader = m_DownsampleShader;
        m_DownsamplePipeline = cache.GetOrCreateComputePipeline(dsDesc);

        m_ApplyPipelineSDR = GetOrCreateApplyPipeline(nri::Format::RGBA8_UNORM);
        m_ApplyPipelineHDR = GetOrCreateApplyPipeline(nri::Format::RGBA16_SFLOAT);
        return m_ComputePipeline != nullptr && m_DownsamplePipeline != nullptr &&
               m_ApplyPipelineSDR != nullptr && m_ApplyPipelineHDR != nullptr;
    }

    RenderPassResult ScreenSpaceReflectionPass::Configure(const RenderPassContext& context) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("ScreenSpaceReflectionPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || (!m_Frame->Enabled && !m_Frame->EnableHiZVisualization)) {
            return {RenderPassStatus::Disabled, "ScreenSpaceReflectionPass: disabled"};
        }
        if (!m_Frame->HiZPass || !m_Frame->HiZPass->IsInitialized()) {
            return RenderPassResult::Failed("ScreenSpaceReflectionPass: HiZ dependency unavailable");
        }
        if (m_Frame->Enabled && (!context.Capabilities.Compute || !context.Capabilities.StorageTextures)) {
            return RenderPassResult::Failed("ScreenSpaceReflectionPass: compute/storage capability unavailable");
        }
        return {};
    }

    void ScreenSpaceReflectionPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || (!m_Frame->Enabled && !m_Frame->EnableHiZVisualization)) return;
        if (m_Frame->Enabled) {
            Declare(graph, m_Frame->Resources);
        } else if (m_Frame->EnableHiZVisualization) {
            if (m_Frame->Resources.HiZNeedsDepthCopy) {
                graph.AddPass("HiZCopy", {
                    {m_Frame->Resources.SceneDepth, RHI::RHIResourceLayout::CopySource},
                    {m_Frame->Resources.Depth, RHI::RHIResourceLayout::CopyDest, RenderGraph::Access::Write}});
            }
            m_Frame->HiZPass->Declare(graph, {m_Frame->Resources.Depth, m_Frame->Resources.HiZ});
        }
        if (m_Frame->EnableHiZVisualization) {
            m_Frame->HiZPass->DeclareVisualization(graph, m_Frame->HiZVisResources);
        }
    }

    RenderPassResult ScreenSpaceReflectionPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || (!m_Frame->Enabled && !m_Frame->EnableHiZVisualization)) {
            return RenderPassResult::Failed("ScreenSpaceReflectionPass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (m_Frame->Enabled) {
            if (!GetOrCreateApplyPipeline(m_Frame->SceneTargetFormat) ||
                !m_Recorder.PrepareUniform("SSRCompute", sizeof(RHISSRConstants)) ||
                !m_Recorder.PrepareUniform("SSRApply", sizeof(RHISSRConstants))) {
                return RenderPassResult::Failed("ScreenSpaceReflectionPass: failed to prepare core uniforms");
            }
            for (uint32_t i = 0; i < m_Frame->Resources.HiZ.size(); ++i) {
                if (!m_Recorder.PrepareUniform("HiZ" + std::to_string(i), sizeof(RHIHiZConstants))) {
                    return RenderPassResult::Failed("ScreenSpaceReflectionPass: failed to prepare HiZ uniform");
                }
            }
            for (uint32_t i = 0; i < m_Frame->Resources.SSRColors.size(); ++i) {
                if (!m_Recorder.PrepareUniform("SSRColor" + std::to_string(i), sizeof(RHIHiZConstants))) {
                    return RenderPassResult::Failed("ScreenSpaceReflectionPass: failed to prepare SSRColor uniform");
                }
            }
        } else if (m_Frame->EnableHiZVisualization) {
            for (uint32_t i = 0; i < m_Frame->Resources.HiZ.size(); ++i) {
                if (!m_Recorder.PrepareUniform("HiZ" + std::to_string(i), sizeof(RHIHiZConstants))) {
                    return RenderPassResult::Failed("ScreenSpaceReflectionPass: failed to prepare HiZ uniform");
                }
            }
        }
        if (m_Frame->EnableHiZVisualization) {
            if (!m_Frame->HiZPass->GetOrCreateVisualizePipeline(m_Frame->SceneTargetFormat) ||
                !m_Recorder.PrepareUniform("HiZVisualize", sizeof(RHIHiZConstants))) {
                return RenderPassResult::Failed("ScreenSpaceReflectionPass: failed to prepare HiZ visualize state");
            }
        }
        return {};
    }

    RenderPassResult ScreenSpaceReflectionPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() ||
            (m_Frame->Enabled && (!m_Frame->Camera || !m_Frame->Settings))) {
            return RenderPassResult::Failed("ScreenSpaceReflectionPass: missing frame inputs");
        }
        m_Recorder.SetContext(&context);
        uint32_t localDispatch = 0;
        uint32_t& dispatchRef = m_Frame->DispatchCount ? *m_Frame->DispatchCount : localDispatch;
        if (m_Frame->Enabled) {
            const RenderReflectionProbe* activeProbe =
                (m_Frame->EnvCoordinator && m_Frame->EnvCoordinator->HasActiveReflectionProbe())
                    ? &m_Frame->EnvCoordinator->GetActiveReflectionProbe()
                    : (m_Frame->ActiveReflectionProbe.has_value() ? &(*m_Frame->ActiveReflectionProbe) : nullptr);
            const ScreenSpaceReflectionRecordInputs inputs{
                *m_Frame->Camera, *m_Frame->Settings, m_Frame->Targets, m_Frame->ProjectionZO,
                m_Frame->SceneTarget, m_Frame->SceneDepthTarget, m_Frame->SceneTargetRTV,
                m_Frame->SceneTargetFormat, m_Frame->Width, m_Frame->Height, dispatchRef,
                m_Frame->HiZPass, m_Frame->OpaqueColor, m_Frame->OpaqueDepth, m_Frame->OpaqueNormal,
                m_Frame->StorageTarget,
                activeProbe, m_Frame->NeedsColorCopy, m_Frame->NeedsDepthCopy, m_Frame->SSRColorTargets};
            if (!Record(*context.Commands, inputs, m_Recorder)) {
                return RenderPassResult::Failed("ScreenSpaceReflectionPass: recording failed");
            }
        } else if (m_Frame->EnableHiZVisualization) {
            if (m_Frame->Resources.HiZNeedsDepthCopy) {
                if (!m_Frame->OpaqueDepth || !m_Frame->SceneDepthTarget || !m_Recorder.BeginPass("HiZCopy")) {
                    return RenderPassResult::Failed("ScreenSpaceReflectionPass: HiZCopy failed");
                }
                context.Commands->CopyTexture(*m_Frame->OpaqueDepth->GetNative(), nullptr, *m_Frame->SceneDepthTarget, nullptr);
            }
            if (!m_Frame->HiZPass->Record(*context.Commands, {m_Frame->OpaqueDepth, m_Frame->Targets, dispatchRef}, m_Recorder)) {
                return RenderPassResult::Failed("ScreenSpaceReflectionPass: HiZ generation failed");
            }
        }
        if (m_Frame->EnableHiZVisualization &&
            !m_Frame->HiZPass->RecordVisualization(
                *context.Commands,
                {m_Frame->Targets, m_Frame->SceneTargetRTV, m_Frame->SceneTargetFormat,
                 m_Frame->Width, m_Frame->Height, m_Frame->HiZVisualizeLevel},
                m_Recorder)) {
            return RenderPassResult::Failed("ScreenSpaceReflectionPass: HiZ visualization failed");
        }
        return {};
    }

    void ScreenSpaceReflectionPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    void ScreenSpaceReflectionPass::Declare(RenderGraph& graph, const ScreenSpaceReflectionResources& r) const {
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
            graph.AddPass("SSRCopy", std::move(copyUses));
        }
        HiZGenerationPass::DeclareHierarchy(graph, {r.Depth, r.HiZ});
        for (uint32_t level = 0; level < r.SSRColors.size(); ++level) {
            graph.AddPass("SSRColor" + std::to_string(level), {
                {level == 0 ? r.Input : r.SSRColors[level - 1], Layout::ShaderResource},
                {r.SSRColors[level], Layout::ShaderResourceStorage, Access::Write}});
        }
        std::vector<RenderGraph::Use> computeUses{
            {r.Depth, Layout::ShaderResource}, {r.SceneNormal, Layout::ShaderResource},
            {r.Input, Layout::ShaderResource}, {r.Storage, Layout::ShaderResourceStorage, Access::Write}};
        for (size_t level = 0; level < std::min<size_t>(r.HiZ.size(), RHI::RHIViewTargets::MinSSRHiZLevels); ++level) {
            computeUses.push_back({r.HiZ[level], Layout::ShaderResource});
        }
        graph.AddPass("SSRCompute", std::move(computeUses));
        std::vector<RenderGraph::Use> applyUses{
            {r.Environment, Layout::ShaderResource}, {r.Response, Layout::ShaderResource}, {r.Depth, Layout::ShaderResource},
            {r.Storage, Layout::ShaderResource}, {r.Input, Layout::ShaderResource},
            {r.SceneColor, Layout::ColorAttachment, Access::Write, Load::Clear}};
        for (const auto& colorLevel : r.SSRColors) {
            applyUses.push_back({colorLevel, Layout::ShaderResource});
        }
        graph.AddPass("SSRApply", std::move(applyUses));
    }

    bool ScreenSpaceReflectionPass::Record(RHICommandBuffer& commands,
                                           const ScreenSpaceReflectionRecordInputs& i,
                                           PassRecorder& recorder) {
        auto* color = i.OpaqueColor;
        auto* depth = i.OpaqueDepth;
        auto* storage = i.StorageTarget;
        if (!IsInitialized() || !i.HiZPass || !color || !depth || !storage ||
            !color->IsValid() || !depth->IsValid() || !storage->IsValid() ||
            !i.SceneTarget || !i.SceneDepthTarget || !i.SceneTargetRTV || !i.Targets) {
            return false;
        }
        auto getSSRColor = [&](uint32_t level) -> RHI::RHITexture* {
            return (level < 4u && i.SSRColorTargets[level]) ? i.SSRColorTargets[level] : i.Targets->GetSSRColor(level);
        };

        if (i.NeedsColorCopy || i.NeedsDepthCopy) {
            if (!recorder.BeginPass("SSRCopy")) return false;
            if (i.NeedsColorCopy) commands.CopyTexture(*color->GetNative(), nullptr, *i.SceneTarget, nullptr);
            if (i.NeedsDepthCopy) commands.CopyTexture(*depth->GetNative(), nullptr, *i.SceneDepthTarget, nullptr);
        }
        if (!i.HiZPass->Record(commands, {depth, i.Targets, i.DispatchCount}, recorder)) return false;

        if (!m_DescriptorRing.EnsureIdleSlot(false)) return false;
        auto* pool = m_DescriptorRing.GetActivePool();
        auto& sets = m_DescriptorRing.GetActiveSets();
        if (!pool || sets.size() < 11u) return false;
        auto* computeTextureSet = sets[0];
        auto* computeStorageSet = sets[1];
        auto* applyDescriptorSet = sets[2];

        for (uint32_t level = 0; level < 4u; ++level) {
            if (!recorder.BeginPass("SSRColor" + std::to_string(level))) return false;
            auto* source = level == 0 ? color : getSSRColor(level - 1);
            auto* destination = getSSRColor(level);
            if (!source || !destination || !source->IsValid() || !destination->IsValid()) return false;
            RHIHiZConstants dsConstants{};
            dsConstants.SourceSize = glm::vec4(static_cast<float>(source->GetWidth()),
                static_cast<float>(source->GetHeight()),
                1.0f / static_cast<float>(source->GetWidth()),
                1.0f / static_cast<float>(source->GetHeight()));
            dsConstants.DestinationSize = glm::vec4(static_cast<float>(destination->GetWidth()),
                static_cast<float>(destination->GetHeight()),
                1.0f / static_cast<float>(destination->GetWidth()),
                1.0f / static_cast<float>(destination->GetHeight()));
            dsConstants.Params = glm::vec4(static_cast<float>(level), 0.0f, 0.0f, 0.0f);
            if (!recorder.Uniform().UpdateData(&dsConstants, sizeof(dsConstants))) return false;
            auto* texSet = sets[3 + level];
            auto* stSet = sets[7 + level];
            if (!texSet || !stSet ||
                !pool->UpdateTexture(texSet, 0, 0, source->GetSRV()) ||
                !pool->UpdateSampler(texSet, 1, 0, m_Sampler.GetNative()) ||
                !pool->UpdateStorageTexture(stSet, 0, 0, destination->GetUAV())) {
                return false;
            }
            commands.SetPipeline(m_DownsamplePipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_DownsamplePipelineLayout);
            commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            pool->Bind(commands.GetNative());
            if (!recorder.BindDescriptor(0, texSet, nri::BindPoint::COMPUTE) ||
                !recorder.BindDescriptor(1, stSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            commands.Dispatch((destination->GetWidth() + 7) / 8, (destination->GetHeight() + 7) / 8, 1);
            ++i.DispatchCount;
        }

        if (!recorder.BeginPass("SSRCompute")) return false;
        RHISSRConstants constants{};
        constants.View = i.Camera.GetViewMatrix();
        constants.InvView = glm::inverse(constants.View);
        constants.Projection = i.ProjectionZO;
        constants.InvProjection = glm::inverse(i.ProjectionZO);
        constants.ScreenSize = glm::vec4(static_cast<float>(i.Width), static_cast<float>(i.Height),
            1.0f / static_cast<float>(i.Width), 1.0f / static_cast<float>(i.Height));
        constants.SSRParams = glm::vec4(
            i.Settings.SSRLengthPixels,
            static_cast<float>(std::clamp(i.Settings.SSRMaxSteps, 16u, 96u)),
            i.Settings.SSRStrength, 0.5f);
        const uint32_t maxUsefulHiZMip = std::max(1u, std::min(i.Targets->GetHiZUsefulLevelCount(), 8u)) - 1u;
        constants.SSRExtra = glm::vec4(static_cast<float>(maxUsefulHiZMip),
            SSRRaymarchContract::MaxConeRadiusPixels, 0.0f, 0.0f);
        if (i.ActiveReflectionProbe) {
            const auto& probe = *i.ActiveReflectionProbe;
            constants.ProbeBoxMin = glm::vec4(probe.Position - probe.BoxExtents * 0.5f,
                probe.ParallaxCorrected ? 1.0f : 0.0f);
            constants.ProbeBoxMax = glm::vec4(probe.Position + probe.BoxExtents * 0.5f, probe.Intensity);
            constants.ProbePosition = glm::vec4(probe.Position, 1.0f);
        } else {
            constants.ProbeBoxMin = glm::vec4(-10.0f, -10.0f, -10.0f, 1.0f);
            constants.ProbeBoxMax = glm::vec4(10.0f, 10.0f, 10.0f, 1.0f);
            constants.ProbePosition = glm::vec4(0.0f);
        }
        if (!recorder.Uniform().UpdateData(&constants, sizeof(constants))) return false;

        for (uint32_t level = 0; level < 8; ++level) {
            auto* hiz = i.Targets->GetHiZ(level);
            if (!hiz || !hiz->IsValid() ||
                !pool->UpdateTexture(computeTextureSet, 0, level, hiz->GetSRV())) {
                return false;
            }
        }
        nri::Descriptor* normalSRV = i.OpaqueNormal && i.OpaqueNormal->IsValid()
            ? i.OpaqueNormal->GetSRV() : RHI::RHIMaterial::GetDefaultBlackTexture()->GetSRV();
        if (!pool->UpdateTexture(computeTextureSet, 1, 0, normalSRV) ||
            !pool->UpdateTexture(computeTextureSet, 2, 0, color->GetSRV()) ||
            !pool->UpdateSampler(computeTextureSet, 3, 0, m_Sampler.GetNative()) ||
            !pool->UpdateStorageTexture(computeStorageSet, 0, 0, storage->GetUAV())) {
            return false;
        }
        commands.SetPipeline(m_ComputePipeline);
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ComputePipelineLayout);
        commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
        pool->Bind(commands.GetNative());
        if (!recorder.BindDescriptor(0, computeTextureSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(1, computeStorageSet, nri::BindPoint::COMPUTE)) {
            return false;
        }
        commands.Dispatch((i.Width + 7) / 8, (i.Height + 7) / 8, 1);
        ++i.DispatchCount;

        auto* environment = i.Targets->Get(RHI::RHIViewTarget::ReflectionEnvironment);
        auto* response = i.Targets->Get(RHI::RHIViewTarget::ReflectionResponse);
        if (!environment || !response) return false;
        if (!recorder.BeginPass("SSRApply") || !recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !pool->UpdateTexture(applyDescriptorSet, 0, 0, depth->GetSRV()) ||
            !pool->UpdateTexture(applyDescriptorSet, 1, 0, storage->GetSRV()) ||
            !pool->UpdateTexture(applyDescriptorSet, 2, 0, color->GetSRV()) ||
            !pool->UpdateTexture(applyDescriptorSet, 3, 0, environment->GetSRV()) ||
            !pool->UpdateTexture(applyDescriptorSet, 4, 0, response->GetSRV())) {
            return false;
        }
        for (uint32_t level = 0; level < SSRRaymarchContract::ColorPyramidLevels; ++level) {
            auto* ssrColor = getSSRColor(level);
            if (!ssrColor || !ssrColor->IsValid() ||
                !pool->UpdateTexture(applyDescriptorSet, 5 + level, 0, ssrColor->GetSRV())) {
                return false;
            }
        }
        if (!pool->UpdateSampler(applyDescriptorSet, 9, 0, m_Sampler.GetNative())) return false;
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
        commands.SetViewport({0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f});
        commands.SetScissor({0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height)});
        commands.SetPipeline(applyPipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_ApplyPipelineLayout);
        commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
        pool->Bind(commands.GetNative());
        if (!recorder.BindDescriptor(0, applyDescriptorSet, nri::BindPoint::GRAPHICS)) {
            recorder.EndRendering();
            return false;
        }
        commands.Draw(3, 1, 0, 0);
        recorder.EndRendering();
        return commands.IsRecording();
    }
}
