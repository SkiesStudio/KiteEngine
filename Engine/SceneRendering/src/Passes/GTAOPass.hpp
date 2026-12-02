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
#include <string_view>

namespace Kite {
    class RenderWorld;
    class PerspectiveCamera;
    struct SceneRenderSettings;
}

namespace Kite::Passes {
    struct GTAOResources {
        RenderGraph::Resource SceneColor, Input, SceneDepth, Depth, SceneNormal, Storage, ResolvedStorage;
        bool NeedsDepthCopy = false;
    };

    struct GTAORecordInputs {
        const RenderWorld& World;
        const PerspectiveCamera& Camera;
        const SceneRenderSettings& Settings;
        const std::shared_ptr<RHI::RHIViewTargets>& Targets;
        const glm::mat4& ProjectionZO;
        nri::Texture* SceneTarget = nullptr;
        nri::Texture* SceneDepthTarget = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t& DispatchCount;
        RHI::RHITexture* OpaqueColor = nullptr;
        RHI::RHITexture* OpaqueDepth = nullptr;
        RHI::RHITexture* OpaqueNormal = nullptr;
        bool NeedsDepthCopy = false;
    };

    struct GTAOFrameBinding {
        bool Enabled = false;
        bool PreLightingOnly = true;
        GTAOResources Resources;
        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        std::shared_ptr<RHI::RHIViewTargets> Targets;
        glm::mat4 ProjectionZO{1.0f};
        nri::Texture* SceneTarget = nullptr;
        nri::Texture* SceneDepthTarget = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t* DispatchCount = nullptr;
        RHI::RHITexture* OpaqueColor = nullptr;
        RHI::RHITexture* OpaqueDepth = nullptr;
        RHI::RHITexture* OpaqueNormal = nullptr;
        bool NeedsDepthCopy = false;
    };

    class GTAOPass final : public IRenderPass {
    public:
        GTAOPass() = default;
        ~GTAOPass() override { Shutdown(); }

        GTAOPass(const GTAOPass&) = delete;
        GTAOPass& operator=(const GTAOPass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const {
            return m_Initialized && m_ComputePipeline != nullptr && m_UpsamplePipeline != nullptr;
        }
        nri::Pipeline* GetOrCreateApplyPipeline(nri::Format colorFormat);

        const char* GetName() const override { return "GTAOPass"; }
        void SetFrameInputs(GTAOFrameBinding binding) { m_Frame = std::move(binding); }
        void StampCompletion(RHI::RHICompletionToken token) { m_DescriptorRing.StampAllActiveInUse(token); }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        void Declare(RenderGraph& graph, const GTAOResources& resources) const;
        bool Record(RHI::RHICommandBuffer& commands,
                    const GTAORecordInputs& inputs,
                    PassRecorder& recorder);
        void DeclarePreLighting(RenderGraph& graph, const GTAOResources& resources) const;
        bool RecordPreLighting(RHI::RHICommandBuffer& commands,
                               const GTAORecordInputs& inputs,
                               PassRecorder& recorder);

        // M15-U4 pre-lighting dataflow and indirect target query contracts
        static bool IsPreLightingDataflowSupported();
        static bool IsSeparateIndirectTargetRequired();
        static std::string_view GetIndirectTargetDecisionRationale();

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayouts();
        bool CreatePipelines();

        bool RecordCompute(RHI::RHICommandBuffer& commands,
                           const GTAORecordInputs& inputs,
                           PassRecorder& recorder);
        bool RecordUpsample(RHI::RHICommandBuffer& commands,
                            const GTAORecordInputs& inputs,
                            PassRecorder& recorder);

        RHI::RHIPipelineLayout m_ComputePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ComputePipeline;
        RHI::RHIPipelineLayout m_UpsamplePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_UpsamplePipeline;
        RHI::RHIPipelineLayout m_ApplyPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ApplyPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_ApplyPipelineHDR;
        RHI::RHIShaderBytecode m_ComputeShader;
        RHI::RHIShaderBytecode m_UpsampleShader;
        RHI::RHIShaderBytecode m_ApplyVertexShader;
        RHI::RHIShaderBytecode m_ApplyPixelShader;
        RHI::RHISampler m_Sampler;
        RHI::RHIDescriptorRing m_DescriptorRing;
        bool m_Initialized = false;

        std::optional<GTAOFrameBinding> m_Frame;
        PassRecorder m_Recorder;
    };
}
