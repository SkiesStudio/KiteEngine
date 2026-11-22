#include "HiZGenerationPass.hpp"
#include <Axle/RHI/RHITransform.hpp>

namespace Axle::Passes {
    using namespace RHI;

    bool HiZGenerationPass::Init(RHIDevice& device) {
        Shutdown();
        if (!CompileShaders(device) || !CreatePipelineLayouts() || !CreatePipelines()) {
            Shutdown();
            return false;
        }
        if (!m_Sampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            Shutdown();
            return false;
        }
        RHIDescriptorPoolDesc hizPoolDesc;
        hizPoolDesc.MaxDescriptorSets = 36;
        hizPoolDesc.MaxTextures = 36;
        hizPoolDesc.MaxSamplers = 36;
        hizPoolDesc.MaxStorageTextures = 36;
        hizPoolDesc.MaxConstantBuffers = 36;
        if (!m_DescriptorPool.Init(hizPoolDesc)) {
            Shutdown();
            return false;
        }
        for (size_t level = 0; level < m_TextureSets.size(); ++level) {
            m_TextureSets[level] = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0);
            m_StorageSets[level] = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1);
            if (!m_TextureSets[level] || !m_StorageSets[level] ||
                !m_DescriptorPool.UpdateSampler(m_TextureSets[level], 1, 0, m_Sampler.GetNative())) {
                Shutdown();
                return false;
            }
        }
        m_VisualizeTextureSet = m_DescriptorPool.AllocateDescriptorSet(m_VisualizePipelineLayout, 0);
        if (!m_VisualizeTextureSet) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void HiZGenerationPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_Pipeline = nullptr;
        m_VisualizePipelineSDR = nullptr;
        m_VisualizePipelineHDR = nullptr;
        m_PipelineLayout.Shutdown();
        m_VisualizePipelineLayout.Shutdown();
        m_TextureSets.fill(nullptr);
        m_StorageSets.fill(nullptr);
        m_VisualizeTextureSet = nullptr;
        m_DescriptorPool.Shutdown();
        m_Sampler.Shutdown();
        m_ComputeShader = {};
        m_VisualizeVertexShader = {};
        m_VisualizePixelShader = {};
        m_Initialized = false;
    }

    bool HiZGenerationPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string source;
        if (!LoadSceneShaderSource("HiZ.hlsl", shaderPath, source, "HiZGenerationPass")) return false;
        return CompileSceneShaderEntry(device, source, shaderPath, "CSMain", RHIShaderStage::Compute,
                   m_ComputeShader, "HiZGenerationPass CS") &&
               CompileSceneShaderEntry(device, source, shaderPath, "VisualizeVSMain", RHIShaderStage::Vertex,
                   m_VisualizeVertexShader, "HiZGenerationPass VisualizeVS") &&
               CompileSceneShaderEntry(device, source, shaderPath, "VisualizePSMain", RHIShaderStage::Fragment,
                   m_VisualizePixelShader, "HiZGenerationPass VisualizePS");
    }

    bool HiZGenerationPass::CreatePipelineLayouts() {
        nri::RootDescriptorDesc root{};
        root.registerIndex = 0;
        root.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        root.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc textureRanges[2]{};
        textureRanges[0].baseRegisterIndex = 0;
        textureRanges[0].descriptorNum = 1;
        textureRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        textureRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        textureRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        textureRanges[1].baseRegisterIndex = 0;
        textureRanges[1].descriptorNum = 1;
        textureRanges[1].descriptorType = nri::DescriptorType::SAMPLER;
        textureRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        textureRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc storageRange{};
        storageRange.baseRegisterIndex = 0;
        storageRange.descriptorNum = 1;
        storageRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        storageRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        storageRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc sets[2]{};
        sets[0].registerSpace = 1;
        sets[0].ranges = textureRanges;
        sets[0].rangeNum = 2;
        sets[1].registerSpace = 2;
        sets[1].ranges = &storageRange;
        sets[1].rangeNum = 1;

        nri::PipelineLayoutDesc layout{};
        layout.rootRegisterSpace = 0;
        layout.rootDescriptors = &root;
        layout.rootDescriptorNum = 1;
        layout.descriptorSets = sets;
        layout.descriptorSetNum = 2;
        layout.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_PipelineLayout.Init(layout)) return false;

        nri::RootDescriptorDesc visRoot{};
        visRoot.registerIndex = 0;
        visRoot.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        visRoot.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc visTexRange{};
        visTexRange.baseRegisterIndex = 0;
        visTexRange.descriptorNum = 1;
        visTexRange.descriptorType = nri::DescriptorType::TEXTURE;
        visTexRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        visTexRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc visSet{};
        visSet.registerSpace = 1;
        visSet.ranges = &visTexRange;
        visSet.rangeNum = 1;

        nri::PipelineLayoutDesc visLayout{};
        visLayout.rootRegisterSpace = 0;
        visLayout.rootDescriptors = &visRoot;
        visLayout.rootDescriptorNum = 1;
        visLayout.descriptorSets = &visSet;
        visLayout.descriptorSetNum = 1;
        visLayout.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_VisualizePipelineLayout.Init(visLayout);
    }

    nri::Pipeline* HiZGenerationPass::GetOrCreateVisualizePipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_VisualizePipelineSDR) return m_VisualizePipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_VisualizePipelineHDR) return m_VisualizePipelineHDR;
        if (!m_VisualizePipelineLayout.IsValid() || !m_VisualizeVertexShader.IsValid() || !m_VisualizePixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_VisualizePipelineLayout, m_VisualizeVertexShader, m_VisualizePixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    bool HiZGenerationPass::CreatePipelines() {
        RHIComputePipelineDesc desc;
        desc.Layout = &m_PipelineLayout;
        desc.ComputeShader = m_ComputeShader;
        m_Pipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        m_VisualizePipelineSDR = GetOrCreateVisualizePipeline(nri::Format::RGBA8_UNORM);
        m_VisualizePipelineHDR = GetOrCreateVisualizePipeline(nri::Format::RGBA16_SFLOAT);
        return m_Pipeline != nullptr && m_VisualizePipelineSDR != nullptr && m_VisualizePipelineHDR != nullptr;
    }

    bool HiZGenerationPass::IsVisualizeReady(nri::Format colorFormat) const {
        if (!m_Initialized) return false;
        if (colorFormat == nri::Format::RGBA16_SFLOAT) return m_VisualizePipelineHDR != nullptr;
        if (colorFormat == nri::Format::RGBA8_UNORM) return m_VisualizePipelineSDR != nullptr;
        return m_VisualizePipelineLayout.IsValid() && m_VisualizeVertexShader.IsValid() && m_VisualizePixelShader.IsValid();
    }

    RenderPassResult HiZGenerationPass::Configure(const RenderPassContext& context) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("HiZGenerationPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || (!m_Frame->EnableGeneration && !m_Frame->EnableVisualization)) {
            return {RenderPassStatus::Disabled, "HiZGenerationPass: disabled"};
        }
        if (context.Capabilities.Compute && context.Capabilities.StorageTextures) {
            if (m_Frame->EnableVisualization && !IsVisualizeReady(m_Frame->VisualizeInputs.SceneTargetFormat)) {
                return RenderPassResult::Failed("HiZGenerationPass: visualize pipeline unavailable");
            }
            return {};
        }
        return RenderPassResult::Failed("HiZGenerationPass: compute/storage capability unavailable");
    }

    void HiZGenerationPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value()) return;
        if (m_Frame->EnableGeneration) Declare(graph, m_Frame->Resources);
        if (m_Frame->EnableVisualization) DeclareVisualization(graph, m_Frame->VisualizeResources);
    }

    RenderPassResult HiZGenerationPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value()) return RenderPassResult::Failed("HiZGenerationPass: missing frame binding");
        m_Recorder.Reset(&context);
        if (m_Frame->EnableGeneration) {
            for (uint32_t level = 0; level < m_Frame->Resources.Levels.size(); ++level) {
                if (!m_Recorder.PrepareUniform("HiZ" + std::to_string(level), sizeof(RHIHiZConstants))) {
                    return RenderPassResult::Failed("HiZGenerationPass: failed to prepare uniform");
                }
            }
        }
        if (m_Frame->EnableVisualization) {
            if (!GetOrCreateVisualizePipeline(m_Frame->VisualizeInputs.SceneTargetFormat) ||
                !m_Recorder.PrepareUniform("HiZVisualize", sizeof(RHIHiZConstants))) {
                return RenderPassResult::Failed("HiZGenerationPass: failed to prepare visualize state");
            }
        }
        return {};
    }

    RenderPassResult HiZGenerationPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value()) {
            return RenderPassResult::Failed("HiZGenerationPass: missing command buffer or frame binding");
        }
        m_Recorder.SetContext(&context);
        if (m_Frame->EnableGeneration) {
            uint32_t localDispatch = 0;
            uint32_t& dispatchRef = m_Frame->DispatchCount ? *m_Frame->DispatchCount : localDispatch;
            if (!Record(*context.Commands, {m_Frame->DepthSource, m_Frame->Targets, dispatchRef}, m_Recorder)) {
                return RenderPassResult::Failed("HiZGenerationPass: compute recording failed");
            }
        }
        if (m_Frame->EnableVisualization) {
            if (!RecordVisualization(*context.Commands, m_Frame->VisualizeInputs, m_Recorder)) {
                return RenderPassResult::Failed("HiZGenerationPass: visualization recording failed");
            }
        }
        return {};
    }

    void HiZGenerationPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    void HiZGenerationPass::DeclareHierarchy(RenderGraph& graph, const HiZResources& r) {
        using Layout = RHI::RHIResourceLayout;
        using Access = RenderGraph::Access;
        for (uint32_t level = 0; level < r.Levels.size(); ++level) {
            graph.AddPass("HiZ" + std::to_string(level), {
                {level == 0 ? r.Depth : r.Levels[level - 1], Layout::ShaderResource},
                {r.Levels[level], Layout::ShaderResourceStorage, Access::Write}});
        }
    }

    void HiZGenerationPass::Declare(RenderGraph& graph, const HiZResources& r) const {
        DeclareHierarchy(graph, r);
    }

    bool HiZGenerationPass::Record(RHICommandBuffer& commands,
                                   const HiZRecordInputs& i,
                                   PassRecorder& recorder) {
        const uint32_t levelCount = i.Targets ? i.Targets->GetHiZLevelCount() : 0;
        if (!IsInitialized() || !i.DepthSource || !i.DepthSource->IsValid() ||
            levelCount == 0 || levelCount > m_TextureSets.size()) {
            return false;
        }
        for (uint32_t level = 0; level < levelCount; ++level) {
            if (!recorder.BeginPass("HiZ" + std::to_string(level))) return false;
            auto* source = level == 0 ? i.DepthSource : i.Targets->GetHiZ(level - 1);
            auto* destination = i.Targets->GetHiZ(level);
            if (!source || !destination || !source->IsValid() || !destination->IsValid()) return false;
            RHIHiZConstants constants{};
            constants.SourceSize = glm::vec4(static_cast<float>(source->GetWidth()),
                static_cast<float>(source->GetHeight()),
                1.0f / static_cast<float>(source->GetWidth()),
                1.0f / static_cast<float>(source->GetHeight()));
            constants.DestinationSize = glm::vec4(static_cast<float>(destination->GetWidth()),
                static_cast<float>(destination->GetHeight()),
                1.0f / static_cast<float>(destination->GetWidth()),
                1.0f / static_cast<float>(destination->GetHeight()));
            constants.Params.x = level == 0 ? 1.0f : 0.0f;
            constants.Params.y = static_cast<float>(level);
            if (!recorder.Uniform().UpdateData(&constants, sizeof(constants))) return false;
            auto* textureSet = m_TextureSets[level];
            auto* storageSet = m_StorageSets[level];
            if (!textureSet || !storageSet ||
                !m_DescriptorPool.UpdateTexture(textureSet, 0, 0, source->GetSRV()) ||
                !m_DescriptorPool.UpdateSampler(textureSet, 1, 0, m_Sampler.GetNative()) ||
                !m_DescriptorPool.UpdateStorageTexture(storageSet, 0, 0, destination->GetUAV())) {
                return false;
            }
            commands.SetPipeline(m_Pipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
            commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            m_DescriptorPool.Bind(commands.GetNative());
            if (!recorder.BindDescriptor(0, textureSet, nri::BindPoint::COMPUTE) ||
                !recorder.BindDescriptor(1, storageSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            commands.Dispatch((destination->GetWidth() + 7) / 8,
                (destination->GetHeight() + 7) / 8, 1);
            ++i.DispatchCount;
        }
        return commands.IsRecording();
    }

    void HiZGenerationPass::DeclareVisualization(RenderGraph& graph, const HiZVisualizationResources& r) const {
        graph.AddPass("HiZVisualize", {
            {r.LevelTexture, RHI::RHIResourceLayout::ShaderResource},
            {r.SceneColor, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear}});
    }

    bool HiZGenerationPass::RecordVisualization(RHICommandBuffer& commands,
                                                const HiZVisualizationInputs& i,
                                                PassRecorder& recorder) {
        auto* hiz = i.Targets ? i.Targets->GetHiZ(i.Level) : nullptr;
        if (!m_Initialized || !hiz || !hiz->IsValid() || !i.SceneTargetRTV ||
            i.Width == 0 || i.Height == 0 || !m_VisualizeTextureSet) {
            return false;
        }
        nri::Pipeline* pipeline = GetOrCreateVisualizePipeline(i.SceneTargetFormat);
        if (!pipeline) return false;
        if (!recorder.BeginPass("HiZVisualize")) return false;
        RHIHiZConstants constants{};
        constants.SourceSize = glm::vec4(static_cast<float>(hiz->GetWidth()), static_cast<float>(hiz->GetHeight()),
            1.0f / static_cast<float>(hiz->GetWidth()), 1.0f / static_cast<float>(hiz->GetHeight()));
        constants.DestinationSize = glm::vec4(static_cast<float>(i.Width), static_cast<float>(i.Height),
            1.0f / static_cast<float>(i.Width), 1.0f / static_cast<float>(i.Height));
        constants.Params = glm::vec4(0.0f, static_cast<float>(i.Level), 1.0f, 0.0f);
        if (!recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !m_DescriptorPool.UpdateTexture(m_VisualizeTextureSet, 0, 0, hiz->GetSRV())) {
            return false;
        }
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
        commands.SetPipeline(pipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VisualizePipelineLayout);
        commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
        m_DescriptorPool.Bind(commands.GetNative());
        if (!recorder.BindDescriptor(0, m_VisualizeTextureSet, nri::BindPoint::GRAPHICS)) {
            recorder.EndRendering();
            return false;
        }
        commands.Draw(3, 1, 0, 0);
        recorder.EndRendering();
        return commands.IsRecording();
    }
}
