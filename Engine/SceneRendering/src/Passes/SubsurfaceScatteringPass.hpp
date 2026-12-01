#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <glm/mat4x4.hpp>
#include <memory>
#include <optional>

namespace Kite {
    class RenderWorld;
    struct SceneRenderSettings;
}

namespace Kite::Passes {
    struct SubsurfaceResources {
        RenderGraph::Resource SceneColor, Input, SceneDepth, Depth, SceneNormal, Diffuse, Control, Crisp, Temp;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
    };

    struct SubsurfaceRecordInputs {
        const SceneRenderSettings& Settings;
        const std::shared_ptr<RHI::RHIViewTargets>& Targets;
        const glm::mat4& ProjectionZO;
        nri::Texture* SceneTarget = nullptr;
        nri::Texture* SceneDepthTarget = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Pipeline* CompositePipeline = nullptr;
        uint32_t Width = 0;
        uint32_t Height = 0;
        RHI::RHITexture* OpaqueColor = nullptr;
        RHI::RHITexture* OpaqueDepth = nullptr;
        RHI::RHITexture* OpaqueNormal = nullptr;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        RHI::RHITexture* TempTarget = nullptr;
    };

    struct SubsurfaceFrameBinding {
        bool Enabled = false;
        SubsurfaceResources Resources;
        const SceneRenderSettings* Settings = nullptr;
        std::shared_ptr<RHI::RHIViewTargets> Targets;
        glm::mat4 ProjectionZO{1.0f};
        nri::Texture* SceneTarget = nullptr;
        nri::Texture* SceneDepthTarget = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        uint32_t Width = 0;
        uint32_t Height = 0;
        RHI::RHITexture* OpaqueColor = nullptr;
        RHI::RHITexture* OpaqueDepth = nullptr;
        RHI::RHITexture* OpaqueNormal = nullptr;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        RHI::RHITexture* TempTarget = nullptr;
    };

    class SubsurfaceScatteringPass final : public IRenderPass {
    public:
        SubsurfaceScatteringPass() = default;
        ~SubsurfaceScatteringPass() override { Shutdown(); }

        SubsurfaceScatteringPass(const SubsurfaceScatteringPass&) = delete;
        SubsurfaceScatteringPass& operator=(const SubsurfaceScatteringPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const {
            return m_Initialized && m_PipelineLayout.IsValid() && m_BlurHPipeline != nullptr &&
                   m_VertexShader.IsValid() && m_BlurHPixelShader.IsValid() && m_BlurVPixelShader.IsValid() &&
                   m_DescriptorRing.IsValid() &&
                   m_DescriptorRing.GetActiveSet(0) != nullptr &&
                   m_DescriptorRing.GetActiveSet(1) != nullptr;
        }
        void StampCompletion(RHI::RHICompletionToken token) { m_DescriptorRing.StampAllActiveInUse(token); }
        nri::Pipeline* GetOrCreateCompositePipeline(nri::Format colorFormat);

        const char* GetName() const override { return "SubsurfaceScatteringPass"; }
        void SetFrameInputs(const SubsurfaceFrameBinding& binding) { m_Frame = binding; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        static bool SceneRequiresSubsurfacePass(const RenderWorld& world,
                                                const SceneRenderSettings& settings,
                                                uint8_t sampleCount);
        static void Declare(RenderGraph& graph, const SubsurfaceResources& resources);
        bool Record(RHI::RHICommandBuffer& commands,
                    const SubsurfaceRecordInputs& inputs,
                    PassRecorder& recorder);

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayout();
        bool CreatePipelines();
        nri::Pipeline* CreatePipelineForShader(const RHI::RHIShaderBytecode& pixelShader, nri::Format colorFormat);

        RHI::RHIPipelineLayout m_PipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_BlurHPipeline;
        RHI::RHIShaderBytecode m_VertexShader;
        RHI::RHIShaderBytecode m_BlurHPixelShader;
        RHI::RHIShaderBytecode m_BlurVPixelShader;
        RHI::RHISampler m_LinearSampler;
        RHI::RHISampler m_PointSampler;
        RHI::RHIDescriptorRing m_DescriptorRing;
        bool m_Initialized = false;

        std::optional<SubsurfaceFrameBinding> m_Frame;
        PassRecorder m_Recorder;
    };
}
