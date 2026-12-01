#include "ReflectionCapturePass.hpp"
#include <Kite/RHI/RHITransform.hpp>
#include <algorithm>

namespace Kite::Passes {
    using namespace RHI;

    bool ReflectionCaptureTargets::IsValid() const {
        return Resolution > 0 &&
               FaceColor && FaceColor->IsValid() &&
               OrientedColor && OrientedColor->IsValid() &&
               FaceDepth && FaceDepth->IsValid() &&
               ViewTargets && ViewTargets->IsValid();
    }

    bool ReflectionCaptureTargets::Configure(uint32_t resolution) {
        if (resolution == 0) {
            return false;
        }
        if (IsValid() && Resolution == resolution) {
            return true;
        }

        auto faceColor = std::make_shared<RHI::RHITexture>();
        auto orientedColor = std::make_shared<RHI::RHITexture>();
        auto faceDepth = std::make_shared<RHI::RHITexture>();
        auto viewTargets = std::make_shared<RHI::RHIViewTargets>();

        if (!faceColor->Init(RHI::RHITextureDesc::RenderTarget2D(
                resolution, resolution, RHI::RHITextureFormat::RGBA16_FLOAT, "ReflectionCaptureFaceColor"))) {
            return false;
        }
        if (!orientedColor->Init(RHI::RHITextureDesc::StorageTexture2D(
                resolution, resolution, RHI::RHITextureFormat::RGBA16_FLOAT, "ReflectionCaptureOrientedColor"))) {
            return false;
        }
        if (!faceDepth->Init(RHI::RHITextureDesc::DepthStencil2D(
                resolution, resolution, RHI::RHITextureFormat::D32_FLOAT, "ReflectionCaptureFaceDepth"))) {
            return false;
        }

        RHI::RHIViewTargetDesc targetDesc{};
        targetDesc.Width = resolution;
        targetDesc.Height = resolution;
        targetDesc.ColorFormat = RHI::RHITextureFormat::RGBA16_FLOAT;
        targetDesc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        targetDesc.EnableDepth = true;
        targetDesc.Samples = 1;
        targetDesc.OwnPrimary = false;
        if (!viewTargets->Configure(targetDesc, faceColor.get(), faceDepth.get())) {
            return false;
        }

        Resolution = resolution;
        FaceColor = std::move(faceColor);
        OrientedColor = std::move(orientedColor);
        FaceDepth = std::move(faceDepth);
        ViewTargets = std::move(viewTargets);
        return true;
    }

    void ReflectionCaptureTargets::Reset() {
        ViewTargets.reset();
        FaceDepth.reset();
        OrientedColor.reset();
        FaceColor.reset();
        Resolution = 0;
    }

    bool ReflectionCapturePass::Init(RHIDevice& device) {
        Shutdown();
        if (!CompileShaders(device) || !CreatePipelineLayout() || !CreatePipeline()) {
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 4;
        ringDesc.PoolDesc.MaxTextures = 4;
        ringDesc.PoolDesc.MaxStorageTextures = 4;
        ringDesc.PoolDesc.MaxConstantBuffers = 4;
        ringDesc.MinSlots = 3;
        ringDesc.MaxSlots = 8;
        ringDesc.DebugName = "ReflectionCaptureRing";
        if (!m_OrientationDescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.resize(2, nullptr);
                sets[0] = pool.AllocateDescriptorSet(m_OrientationPipelineLayout, 0);
                sets[1] = pool.AllocateDescriptorSet(m_OrientationPipelineLayout, 1);
                return sets[0] != nullptr && sets[1] != nullptr;
            })) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void ReflectionCapturePass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_OrientationPipeline = nullptr;
        m_OrientationPipelineLayout.Shutdown();
        m_OrientationDescriptorRing.Shutdown();
        m_OrientationComputeShader = {};
        m_Initialized = false;
    }

    bool ReflectionCapturePass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string source;
        if (!LoadSceneShaderSource("CubemapCapture.hlsl", shaderPath, source, "ReflectionCapturePass")) return false;
        return CompileSceneShaderEntry(device, source, shaderPath, "OrientFaceCS", RHIShaderStage::Compute,
            m_OrientationComputeShader, "ReflectionCapturePass CS");
    }

    bool ReflectionCapturePass::CreatePipelineLayout() {
        nri::RootDescriptorDesc root{};
        root.registerIndex = 0;
        root.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        root.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc textureRange{};
        textureRange.baseRegisterIndex = 0;
        textureRange.descriptorNum = 1;
        textureRange.descriptorType = nri::DescriptorType::TEXTURE;
        textureRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        textureRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc storageRange{};
        storageRange.baseRegisterIndex = 0;
        storageRange.descriptorNum = 1;
        storageRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        storageRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        storageRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc sets[2]{};
        sets[0].registerSpace = 1;
        sets[0].ranges = &textureRange;
        sets[0].rangeNum = 1;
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
        return m_OrientationPipelineLayout.Init(layout);
    }

    bool ReflectionCapturePass::CreatePipeline() {
        RHIComputePipelineDesc desc;
        desc.Layout = &m_OrientationPipelineLayout;
        desc.ComputeShader = m_OrientationComputeShader;
        m_OrientationPipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        return m_OrientationPipeline != nullptr;
    }

    RenderPassResult ReflectionCapturePass::Configure(const RenderPassContext& context) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("ReflectionCapturePass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return {RenderPassStatus::Disabled, "ReflectionCapturePass: disabled"};
        }
        if (m_Frame->FlipHorizontal && (!context.Capabilities.Compute || !context.Capabilities.StorageTextures)) {
            return RenderPassResult::Failed("ReflectionCapturePass: compute/storage capability unavailable");
        }
        return {};
    }

    void ReflectionCapturePass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        DeclareOrientAndCopy(graph, m_Frame->Resources);
    }

    RenderPassResult ReflectionCapturePass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("ReflectionCapturePass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (m_Frame->FlipHorizontal &&
            !m_Recorder.PrepareUniform("CaptureOrient", sizeof(RHICubemapCaptureConstants))) {
            return RenderPassResult::Failed("ReflectionCapturePass: failed to prepare uniform");
        }
        return {};
    }

    RenderPassResult ReflectionCapturePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value()) {
            return RenderPassResult::Failed("ReflectionCapturePass: missing frame inputs");
        }
        m_Recorder.SetContext(&context);
        uint32_t localDispatch = 0;
        uint32_t& dispatchRef = m_Frame->DispatchCount ? *m_Frame->DispatchCount : localDispatch;
        const ReflectionCaptureInputs inputs{
            m_Frame->SourceFace, m_Frame->OrientedFace, m_Frame->Cubemap,
            m_Frame->FaceIndex, m_Frame->Resolution, m_Frame->FlipHorizontal, dispatchRef};
        return RecordOrientAndCopy(*context.Commands, inputs, m_Recorder)
            ? RenderPassResult{}
            : RenderPassResult::Failed("ReflectionCapturePass: recording failed");
    }

    void ReflectionCapturePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Frame.reset();
    }

    void ReflectionCapturePass::DeclareOrientAndCopy(RenderGraph& graph, const ReflectionCaptureResources& r) const {
        using Layout = RHI::RHIResourceLayout;
        using Access = RenderGraph::Access;
        if (r.FlipHorizontal) {
            graph.AddPass("CaptureOrient", {
                {r.SceneColor, Layout::ShaderResource},
                {r.OrientedColor, Layout::ShaderResourceStorage, Access::Write}});
            graph.AddPass("CaptureCopy", {
                {r.OrientedColor, Layout::CopySource},
                {r.Cubemap, Layout::CopyDest, Access::Write}});
        } else {
            graph.AddPass("CaptureCopy", {
                {r.SceneColor, Layout::CopySource},
                {r.Cubemap, Layout::CopyDest, Access::Write}});
        }
    }

    bool ReflectionCapturePass::RecordOrientAndCopy(RHICommandBuffer& commands,
                                                    const ReflectionCaptureInputs& i,
                                                    PassRecorder& recorder) {
        if (!i.SourceFace || !i.SourceFace->IsValid() ||
            !i.Cubemap || !i.Cubemap->IsValid() ||
            i.Resolution == 0 || i.FaceIndex >= 6) {
            return false;
        }

        RHI::RHITexture* copySource = i.SourceFace;

        if (i.FlipHorizontal) {
            if (!IsInitialized() || !i.OrientedFace || !i.OrientedFace->IsValid()) {
                return false;
            }
            if (!recorder.BeginPass("CaptureOrient")) {
                return false;
            }

            RHICubemapCaptureConstants constants{};
            constants.Params = glm::uvec4(i.Resolution, 1u, i.FaceIndex, 0u);
            if (!recorder.Uniform().UpdateData(&constants, sizeof(constants))) {
                return false;
            }

            if (!m_OrientationDescriptorRing.EnsureIdleSlot(false)) {
                return false;
            }
            auto* pool = m_OrientationDescriptorRing.GetActivePool();
            auto* textureSet = m_OrientationDescriptorRing.GetActiveSet(0);
            auto* storageSet = m_OrientationDescriptorRing.GetActiveSet(1);
            if (!pool || !textureSet || !storageSet ||
                !pool->UpdateTexture(textureSet, 0, 0, i.SourceFace->GetSRV()) ||
                !pool->UpdateStorageTexture(storageSet, 0, 0, i.OrientedFace->GetUAV())) {
                return false;
            }

            commands.SetPipeline(m_OrientationPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_OrientationPipelineLayout);
            commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            pool->Bind(commands.GetNative());
            if (!recorder.BindDescriptor(0, textureSet, nri::BindPoint::COMPUTE) ||
                !recorder.BindDescriptor(1, storageSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            const uint32_t groups = (i.Resolution + 7u) / 8u;
            commands.Dispatch(groups, groups, 1u);
            ++i.DispatchCount;
            copySource = i.OrientedFace;
        }

        if (!recorder.BeginPass("CaptureCopy")) {
            return false;
        }

        const auto dim = static_cast<nri::Dim_t>(i.Resolution);
        nri::TextureRegionDesc srcRegion{};
        srcRegion.x = 0;
        srcRegion.y = 0;
        srcRegion.z = 0;
        srcRegion.width = dim;
        srcRegion.height = dim;
        srcRegion.depth = 1;
        srcRegion.mipOffset = 0;
        srcRegion.layerOffset = 0;
        srcRegion.planes = nri::PlaneBits::COLOR;

        nri::TextureRegionDesc dstRegion{};
        dstRegion.x = 0;
        dstRegion.y = 0;
        dstRegion.z = 0;
        dstRegion.width = dim;
        dstRegion.height = dim;
        dstRegion.depth = 1;
        dstRegion.mipOffset = 0;
        dstRegion.layerOffset = static_cast<nri::Dim_t>(i.FaceIndex);
        dstRegion.planes = nri::PlaneBits::COLOR;

        commands.CopyTexture(*i.Cubemap->GetNative(), &dstRegion, *copySource->GetNative(), &srcRegion);
        return commands.IsRecording();
    }

} // namespace Kite::Passes
