#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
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
#include <string>

namespace Kite {
    class PerspectiveCamera;
    struct SceneRenderSettings;
}

namespace Kite::Passes {
    struct PlanarReflectionResources {
        RenderGraph::Resource SceneColor;
        RenderGraph::Resource Input;
        RenderGraph::Resource SceneDepth;
        RenderGraph::Resource Depth;
        RenderGraph::Resource SceneNormal;
        RenderGraph::Resource Environment;
        RenderGraph::Resource Response;
        RenderGraph::Resource PlanarColor;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
    };

    struct PlanarReflectionRecordInputs {
        const PerspectiveCamera& Camera;
        const SceneRenderSettings& Settings;
        const RenderPlanarReflector& Reflector;
        const glm::mat4& ReflectedViewProj;
        const glm::mat4& ProjectionZO;
        const std::shared_ptr<RHI::RHIViewTargets>& Targets;
        nri::Texture* SceneTarget = nullptr;
        nri::Texture* SceneDepthTarget = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA16_SFLOAT;
        uint32_t Width = 0;
        uint32_t Height = 0;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        RHI::RHITexture* OpaqueColor = nullptr;
        RHI::RHITexture* OpaqueDepth = nullptr;
        RHI::RHITexture* OpaqueNormal = nullptr;
        uint32_t& DrawCallCount;
    };

    struct PlanarReflectionFrameBinding {
        bool Enabled = false;
        PlanarReflectionResources Resources;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        RenderPlanarReflector Reflector{};
        glm::mat4 ReflectedViewProj{1.0f};
        glm::mat4 ProjectionZO{1.0f};
        std::shared_ptr<RHI::RHIViewTargets> Targets;
        nri::Texture* SceneTarget = nullptr;
        nri::Texture* SceneDepthTarget = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA16_SFLOAT;
        uint32_t Width = 0;
        uint32_t Height = 0;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        RHI::RHITexture* OpaqueColor = nullptr;
        RHI::RHITexture* OpaqueDepth = nullptr;
        RHI::RHITexture* OpaqueNormal = nullptr;
        uint32_t* DrawCallCount = nullptr;
    };

    class PlanarReflectionPass final : public IRenderPass {
    public:
        PlanarReflectionPass() = default;
        ~PlanarReflectionPass() override { Shutdown(); }

        PlanarReflectionPass(const PlanarReflectionPass&) = delete;
        PlanarReflectionPass& operator=(const PlanarReflectionPass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const {
            return m_Initialized && m_PipelineLayout.IsValid() &&
                   m_VertexShader.IsValid() && m_ApplyPixelShader.IsValid() &&
                   m_DescriptorRing.IsValid() && m_DescriptorRing.GetActiveSet(0) != nullptr &&
                   m_Sampler.IsValid();
        }
        void StampCompletion(RHI::RHICompletionToken token) { m_DescriptorRing.StampAllActiveInUse(token); }
        nri::Pipeline* GetOrCreatePlanarApplyPipeline(nri::Format colorFormat, bool copyOnly = false);

        const char* GetName() const override { return "PlanarReflectionPass"; }
        void SetFrameInputs(PlanarReflectionFrameBinding binding) { m_Frame = std::move(binding); }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        void Declare(RenderGraph& graph, const PlanarReflectionResources& resources) const;
        bool Record(RHI::RHICommandBuffer& commands,
                    const PlanarReflectionRecordInputs& inputs,
                    PassRecorder& recorder);
        bool RecordScratchResample(RHI::RHICommandBuffer& cmd,
                                   RHI::RHITexture& srcColor,
                                   RHI::RHITexture& dstCandidate,
                                   RHI::RHIDescriptorPool& copyPool,
                                   RHI::RHIBuffer& copyConstants,
                                   std::string& outDiagnostic);

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayout();
        bool CreatePipelines();

        RHI::RHIPipelineLayout m_PipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_PipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_PipelineHDR;
        RHI::RHIShaderBytecode m_VertexShader;
        RHI::RHIShaderBytecode m_ApplyPixelShader;
        RHI::RHIShaderBytecode m_CopyPixelShader;
        RHI::RHISampler m_Sampler;
        RHI::RHIDescriptorRing m_DescriptorRing;
        bool m_Initialized = false;

        std::optional<PlanarReflectionFrameBinding> m_Frame;
        PassRecorder m_Recorder;
    };
}
