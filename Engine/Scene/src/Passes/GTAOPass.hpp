#pragma once

#include "PassRecordOps.hpp"
#include "PassShaderUtils.hpp"
#include <Axle/RenderGraph.hpp>
#include <Axle/RenderPass.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHISampler.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHIViewTargets.hpp>
#include <glm/mat4x4.hpp>
#include <memory>
#include <optional>
#include <string_view>

namespace Axle {
    class RenderWorld;
    class PerspectiveCamera;
    struct SceneRenderSettings;
}

namespace Axle::Passes {
    struct GTAOResources {
        RenderGraph::Resource SceneColor, Input, SceneDepth, Depth, SceneNormal, Storage, ResolvedStorage;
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
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        void Declare(RenderGraph& graph, const GTAOResources& resources) const;
        bool Record(RHI::RHICommandBuffer& commands,
                    const GTAORecordInputs& inputs,
                    const PassRecordOps& ops);
        void DeclarePreLighting(RenderGraph& graph, const GTAOResources& resources) const;
        bool RecordPreLighting(RHI::RHICommandBuffer& commands,
                               const GTAORecordInputs& inputs,
                               const PassRecordOps& ops);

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
                           const PassRecordOps& ops);
        bool RecordUpsample(RHI::RHICommandBuffer& commands,
                            const GTAORecordInputs& inputs,
                            const PassRecordOps& ops);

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
        RHI::RHIDescriptorPool m_DescriptorPool;
        nri::DescriptorSet* m_ComputeTextureSet = nullptr;
        nri::DescriptorSet* m_ComputeStorageSet = nullptr;
        nri::DescriptorSet* m_UpsampleTextureSet = nullptr;
        nri::DescriptorSet* m_UpsampleStorageSet = nullptr;
        nri::DescriptorSet* m_ApplyDescriptorSet = nullptr;
        bool m_Initialized = false;

        std::optional<GTAOFrameBinding> m_Frame;
        StandalonePassOpState m_StandaloneOps;
    };
}
