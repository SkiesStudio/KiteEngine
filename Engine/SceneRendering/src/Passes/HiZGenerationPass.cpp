#include "HiZGenerationPass.hpp"
#include <Kite/RHI/RHITransform.hpp>

namespace Kite::Passes {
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
        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 36;
        ringDesc.PoolDesc.MaxTextures = 36;
        ringDesc.PoolDesc.MaxSamplers = 36;
        ringDesc.PoolDesc.MaxStorageTextures = 36;
        ringDesc.PoolDesc.MaxConstantBuffers = 36;
        ringDesc.MinSlots = 3;
        ringDesc.MaxSlots = 16;
        ringDesc.DebugName = "HiZDescriptorRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                const size_t levelCount = RHIViewTargets::MaxHiZLevels;
                sets.assign(levelCount * 2u + 1u, nullptr);
                for (size_t level = 0; level < levelCount; ++level) {
                    sets[level] = pool.AllocateDescriptorSet(m_PipelineLayout, 0);
                    sets[levelCount + level] = pool.AllocateDescriptorSet(m_PipelineLayout, 1);
                    if (!sets[level] || !sets[levelCount + level] ||
                        !pool.UpdateSampler(sets[level], 1, 0, m_Sampler.GetNative())) {
                        return false;
                    }
                }
                sets[levelCount * 2u] = pool.AllocateDescriptorSet(m_VisualizePipelineLayout, 0);
                return sets[levelCount * 2u] != nullptr;
            })) {
            Shutdown();
            return false;
        }
        m_StandaloneConstants.resize(ringDesc.MaxSlots);
        for (size_t slot = 0; slot < m_StandaloneConstants.size(); ++slot) {
            for (size_t level = 0; level < RHIViewTargets::MaxHiZLevels; ++level) {
                if (!m_StandaloneConstants[slot][level].Init(
                        RHIBufferDesc::Constant(sizeof(RHIHiZConstants), RHIMemoryLocation::HostUpload,
                                                "HiZStandaloneCB_" + std::to_string(slot) + "_" + std::to_string(level)))) {
                    Shutdown();
                    return false;
                }
            }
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
        m_DescriptorRing.Shutdown();
        m_StandaloneConstants.clear();
        m_StandaloneCBSlotCursor = 0;
        m_PendingPyramidCBSlots.clear();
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

    bool HiZGenerationPass::DeclarePyramid(RenderGraph& graph,
                                           RenderGraph::Resource depthRes,
                                           std::span<const RenderGraph::Resource> levelResources,
                                           std::string_view passPrefix) {
        using Layout = RHI::RHIResourceLayout;
        using Access = RenderGraph::Access;
        if (!IsInitialized() || levelResources.empty() ||
            levelResources.size() > RHIViewTargets::MaxHiZLevels || m_StandaloneConstants.empty()) {
            return false;
        }
        const size_t cbSlot = m_StandaloneCBSlotCursor;
        m_StandaloneCBSlotCursor = (m_StandaloneCBSlotCursor + 1u) % m_StandaloneConstants.size();
        m_PendingPyramidCBSlots[std::string(passPrefix)] = cbSlot;
        for (size_t level = 0; level < levelResources.size(); ++level) {
            const std::string passName = std::string(passPrefix) + std::to_string(level);
            graph.AddPass(passName, {
                {level == 0 ? depthRes : levelResources[level - 1], Layout::ShaderResource},
                {levelResources[level], Layout::ShaderResourceStorage, Access::Write}});
            if (!graph.DeclareRead(passName, m_StandaloneConstants[cbSlot][level].GetCBV())) {
                return false;
            }
        }
        return true;
    }

    void HiZGenerationPass::Declare(RenderGraph& graph, const HiZResources& r) const {
        DeclareHierarchy(graph, r);
    }

    bool HiZGenerationPass::Record(RHICommandBuffer& commands,
                                   const HiZRecordInputs& i,
                                   PassRecorder& recorder) {
        const uint32_t levelCount = i.Targets ? i.Targets->GetHiZLevelCount() : 0;
        if (!IsInitialized() || !i.DepthSource || !i.DepthSource->IsValid() ||
            levelCount == 0 || levelCount > RHIViewTargets::MaxHiZLevels) {
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(false)) return false;
        auto* pool = m_DescriptorRing.GetActivePool();
        auto& sets = m_DescriptorRing.GetActiveSets();
        constexpr size_t nLevels = RHIViewTargets::MaxHiZLevels;
        if (!pool || sets.size() < nLevels * 2u + 1u) return false;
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
            auto* textureSet = sets[level];
            auto* storageSet = sets[nLevels + level];
            if (!textureSet || !storageSet ||
                !pool->UpdateTexture(textureSet, 0, 0, source->GetSRV()) ||
                !pool->UpdateSampler(textureSet, 1, 0, m_Sampler.GetNative()) ||
                !pool->UpdateStorageTexture(storageSet, 0, 0, destination->GetUAV())) {
                return false;
            }
            commands.SetPipeline(m_Pipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
            commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            pool->Bind(commands.GetNative());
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

    bool HiZGenerationPass::RecordPyramid(RHICommandBuffer& commands,
                                          RenderGraph& graph,
                                          RHITexture* depthSource,
                                          std::span<RHITexture* const> levels,
                                          HiZReductionMode mode,
                                          std::string_view passPrefix,
                                          uint32_t& dispatchCount,
                                          PassRecorder* recorder) {
        const uint32_t levelCount = static_cast<uint32_t>(levels.size());
        if (!IsInitialized() || !depthSource || !depthSource->IsValid() ||
            levelCount == 0 || levelCount > RHIViewTargets::MaxHiZLevels) {
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(true)) return false;
        const size_t slotIdx = m_DescriptorRing.GetActiveSlotIndex();
        size_t cbSlot = slotIdx;
        if (auto it = m_PendingPyramidCBSlots.find(std::string(passPrefix)); it != m_PendingPyramidCBSlots.end()) {
            cbSlot = it->second;
            m_PendingPyramidCBSlots.erase(it);
        }
        auto* pool = m_DescriptorRing.GetActivePool();
        auto& sets = m_DescriptorRing.GetActiveSets();
        constexpr size_t nLevels = RHIViewTargets::MaxHiZLevels;
        if (!pool || sets.size() < nLevels * 2u + 1u || cbSlot >= m_StandaloneConstants.size()) {
            return false;
        }

        for (uint32_t level = 0; level < levelCount; ++level) {
            char nameBuf[64];
            const size_t prefixLen = std::min(passPrefix.size(), sizeof(nameBuf) - 4u);
            for (size_t i = 0; i < prefixLen; ++i) {
                nameBuf[i] = passPrefix[i];
            }
            size_t nameLen = prefixLen;
            if (level >= 10u) {
                nameBuf[nameLen++] = static_cast<char>('0' + (level / 10u));
            }
            nameBuf[nameLen++] = static_cast<char>('0' + (level % 10u));
            const std::string_view levelPassName(nameBuf, nameLen);
            const bool begun = recorder
                ? recorder->BeginPass(levelPassName)
                : graph.BeginPass(levelPassName, commands);
            if (!begun) return false;
            RHITexture* source = (level == 0u) ? depthSource : levels[level - 1u];
            RHITexture* destination = levels[level];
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
            constants.Params.x = (level == 0u) ? 1.0f : 0.0f;
            constants.Params.y = static_cast<float>(level);
            constants.Params.z = (mode == HiZReductionMode::MaxFarthest) ? 1.0f : 0.0f;

            RHIBuffer& cb = m_StandaloneConstants[cbSlot][level];
            if (!cb.UpdateData(&constants, sizeof(constants)) || !commands.KeepAlive(cb.AcquireLease())) {
                return false;
            }
            if (!commands.KeepAlive(source->AcquireLease()) || !commands.KeepAlive(destination->AcquireLease())) {
                return false;
            }

            nri::DescriptorSet* textureSet = sets[level];
            nri::DescriptorSet* storageSet = sets[nLevels + level];
            if (!textureSet || !storageSet ||
                !pool->UpdateTexture(textureSet, 0, 0, source->GetSRV()) ||
                !pool->UpdateStorageTexture(storageSet, 0, 0, destination->GetUAV())) {
                return false;
            }

            commands.SetPipeline(m_Pipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
            commands.SetRootDescriptor(0, cb.GetCBV(), 0, nri::BindPoint::COMPUTE);
            pool->Bind(commands.GetNative());
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, textureSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1, storageSet, nri::BindPoint::COMPUTE);
            commands.Dispatch((destination->GetWidth() + 7u) / 8u, (destination->GetHeight() + 7u) / 8u, 1u);
            ++dispatchCount;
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
        if (!m_DescriptorRing.EnsureIdleSlot(false)) return false;
        auto* pool = m_DescriptorRing.GetActivePool();
        auto* visualizeTextureSet = m_DescriptorRing.GetActiveSet(RHIViewTargets::MaxHiZLevels * 2u);
        if (!m_Initialized || !hiz || !hiz->IsValid() || !i.SceneTargetRTV ||
            i.Width == 0 || i.Height == 0 || !pool || !visualizeTextureSet) {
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
            !pool->UpdateTexture(visualizeTextureSet, 0, 0, hiz->GetSRV())) {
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
        pool->Bind(commands.GetNative());
        if (!recorder.BindDescriptor(0, visualizeTextureSet, nri::BindPoint::GRAPHICS)) {
            recorder.EndRendering();
            return false;
        }
        commands.Draw(3, 1, 0, 0);
        recorder.EndRendering();
        return commands.IsRecording();
    }
}
