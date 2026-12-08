#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/FroxelShaderConstants.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <memory>
#include <optional>

namespace Kite::FroxelFogContract { struct FroxelMediaState; }

namespace Kite::Passes {
    struct SceneFrameState;
    struct FroxelFogResources {
        RenderGraph::Resource SceneColor, Input, SceneDepth, Depth, FroxelScattering, FroxelIntegrated;
        RenderGraph::Resource CascadeAtlas, LocalShadowAtlas;
        bool UseCascadeAtlas = false;
        bool UseLocalShadowAtlas = false;
        RenderGraph::Resource HistoryRead{}, HistoryWrite{};
        bool Reproject = false;
        bool HasHistory = false;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        RenderGraph::Resource VSMPhysicalPages{};
        bool UseVSM = false;
        RenderGraph::Resource AerialPerspectiveLUT{};
        RenderGraph::Resource AerialTransmittanceLUT{};
        bool UseAerialPerspective = false;
        RenderGraph::Resource CloudShadowMap{};
        bool UseCloudShadow = false;
    };

    struct FroxelFogRecordInputs {
        const FroxelFogContract::FroxelShaderConstants& Constants;
        const std::shared_ptr<RHI::RHIViewTargets>& Targets;
        const RHI::RHITexture* HistoryRead = nullptr;
        const RHI::RHITexture* HistoryWrite = nullptr;
        nri::Texture* SceneTarget = nullptr;
        nri::Texture* SceneDepthTarget = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t& DispatchCount;
        RHI::RHITexture* OpaqueColor = nullptr;
        RHI::RHITexture* OpaqueDepth = nullptr;
        nri::Descriptor* LightCBV = nullptr;
        nri::Descriptor* CascadeCBV = nullptr;
        nri::Descriptor* LocalShadowCBV = nullptr;
        RHI::RHITexture* CascadeAtlas = nullptr;
        RHI::RHITexture* LocalShadowAtlas = nullptr;
        SceneFrameState* FrameState = nullptr;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        const RHI::RHITexture* AerialPerspectiveLUT = nullptr;
        const RHI::RHITexture* AerialTransmittanceLUT = nullptr;
        const RHI::RHITexture* CloudShadowMap = nullptr;
    };

    struct FroxelFogFrameBinding {
        bool Enabled = false;
        FroxelFogResources Resources;
        FroxelFogContract::FroxelShaderConstants Constants{};
        std::shared_ptr<RHI::RHIViewTargets> Targets;
        const RHI::RHITexture* HistoryRead = nullptr;
        const RHI::RHITexture* HistoryWrite = nullptr;
        nri::Texture* SceneTarget = nullptr;
        nri::Texture* SceneDepthTarget = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t* DispatchCount = nullptr;
        RHI::RHITexture* OpaqueColor = nullptr;
        RHI::RHITexture* OpaqueDepth = nullptr;
        nri::Descriptor* LightCBV = nullptr;
        nri::Descriptor* CascadeCBV = nullptr;
        nri::Descriptor* LocalShadowCBV = nullptr;
        RHI::RHITexture* CascadeAtlas = nullptr;
        RHI::RHITexture* LocalShadowAtlas = nullptr;
        SceneFrameState* FrameState = nullptr;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        const RHI::RHITexture* AerialPerspectiveLUT = nullptr;
        const RHI::RHITexture* AerialTransmittanceLUT = nullptr;
        const RHI::RHITexture* CloudShadowMap = nullptr;
    };

    class FroxelFogPass final : public IRenderPass {
    public:
        FroxelFogPass() = default;
        ~FroxelFogPass() override { Shutdown(); }

        FroxelFogPass(const FroxelFogPass&) = delete;
        FroxelFogPass& operator=(const FroxelFogPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const {
            return m_Initialized && m_InjectPipeline != nullptr && m_IntegratePipeline != nullptr &&
                   m_ApplyPipelineLayout.IsValid() && m_ApplyPipelineSDR != nullptr && m_ApplyPipelineHDR != nullptr &&
                   m_FogSampler.IsValid();
        }
        bool SupportsShadowInjection() const { return m_FogShadowSampler.IsValid(); }
        bool HasReprojectionSupport() const {
            return m_ReprojectPipeline != nullptr;
        }
        bool EnsureDescriptorSets();
        void StampCompletion(RHI::RHICompletionToken token) { m_FogDescriptorRing.StampAllActiveInUse(token); }
        nri::Pipeline* GetOrCreateApplyPipeline(nri::Format colorFormat);

        const char* GetName() const override { return "FroxelFogPass"; }
        void SetFrameInputs(const FroxelFogFrameBinding& binding) { m_Frame = binding; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        static FroxelFogContract::FroxelShaderConstants BuildConstants(
            const FroxelFogContract::FroxelMediaState& media,
            const PerspectiveCamera& camera,
            const glm::mat4& projectionZO,
            const RHI::RHIViewTargets* targets,
            const FroxelHistoryFrame& previous,
            bool hasHistoryRead,
            float historyWeight,
            uint32_t width,
            uint32_t height);
        static void Declare(RenderGraph& graph, const FroxelFogResources& resources);
        bool Record(RHI::RHICommandBuffer& commands,
                    const FroxelFogRecordInputs& inputs,
                    PassRecorder& recorder);

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayouts();
        bool CreatePipelines();

        RHI::RHIPipelineLayout m_InjectPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_InjectPipeline;
        RHI::RHIPipelineLayout m_ReprojectPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ReprojectPipeline;
        RHI::RHIPipelineLayout m_IntegratePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_IntegratePipeline;
        RHI::RHIPipelineLayout m_ApplyPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ApplyPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_ApplyPipelineHDR;
        RHI::RHIShaderBytecode m_InjectShader;
        RHI::RHIShaderBytecode m_ReprojectShader;
        RHI::RHIShaderBytecode m_IntegrateShader;
        RHI::RHIShaderBytecode m_ApplyVertexShader;
        RHI::RHIShaderBytecode m_ApplyPixelShader;
        RHI::RHISampler m_FogSampler;
        RHI::RHISampler m_FogShadowSampler;
        RHI::RHIDescriptorRing m_FogDescriptorRing;
        RHI::RHIBuffer m_FallbackVSMCB;
        RHI::RHITexture m_FallbackVSMTexture;
        RHI::RHIBuffer m_FallbackVSMBuffer;
        RHI::RHIBuffer m_FallbackClusterHeader;
        RHI::RHIBuffer m_FallbackClusterGrid;
        RHI::RHIBuffer m_FallbackClusterIndices;
        RHI::RHIBuffer m_FallbackClusterLights;
        RHI::RHITexture m_FallbackNeutralAerial3D;
        RHI::RHITexture m_FallbackWhite3D;
        bool m_Initialized = false;

        std::optional<FroxelFogFrameBinding> m_Frame;
        PassRecorder m_Recorder;
    };
}
