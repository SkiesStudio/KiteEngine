#pragma once

#include "HiZGenerationPass.hpp"
#include "PassShaderUtils.hpp"
#include <Axle/RenderGraph.hpp>
#include <Axle/RenderPass.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDescriptorRing.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHISampler.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHIViewTargets.hpp>
#include <glm/mat4x4.hpp>
#include <array>
#include <memory>
#include <optional>
#include <vector>

namespace Axle {
    class PerspectiveCamera;
    struct SceneRenderSettings;
}

namespace Axle::Passes {
    class EnvironmentCoordinator;
    struct ScreenSpaceReflectionResources {
        RenderGraph::Resource SceneColor, Input, SceneDepth, Depth, SceneNormal, Storage;
        std::vector<RenderGraph::Resource> HiZ;
        std::vector<RenderGraph::Resource> SSRColors;
        RenderGraph::Resource Environment, Response;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        bool HiZNeedsDepthCopy = true;
    };

    struct ScreenSpaceReflectionRecordInputs {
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
        HiZGenerationPass* HiZPass = nullptr;
        RHI::RHITexture* OpaqueColor = nullptr;
        RHI::RHITexture* OpaqueDepth = nullptr;
        RHI::RHITexture* OpaqueNormal = nullptr;
        RHI::RHITexture* StorageTarget = nullptr;
        const RenderReflectionProbe* ActiveReflectionProbe = nullptr;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        std::array<RHI::RHITexture*, 4> SSRColorTargets{};
    };

    struct ScreenSpaceReflectionFrameBinding {
        bool Enabled = false;
        bool EnableHiZVisualization = false;
        uint32_t HiZVisualizeLevel = 0;
        ScreenSpaceReflectionResources Resources;
        HiZVisualizationResources HiZVisResources;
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
        HiZGenerationPass* HiZPass = nullptr;
        RHI::RHITexture* OpaqueColor = nullptr;
        RHI::RHITexture* OpaqueDepth = nullptr;
        RHI::RHITexture* OpaqueNormal = nullptr;
        RHI::RHITexture* StorageTarget = nullptr;
        const EnvironmentCoordinator* EnvCoordinator = nullptr;
        std::optional<RenderReflectionProbe> ActiveReflectionProbe;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        bool HiZNeedsDepthCopy = true;
        std::array<RHI::RHITexture*, 4> SSRColorTargets{};
    };

    class ScreenSpaceReflectionPass final : public IRenderPass {
    public:
        ScreenSpaceReflectionPass() = default;
        ~ScreenSpaceReflectionPass() override { Shutdown(); }

        ScreenSpaceReflectionPass(const ScreenSpaceReflectionPass&) = delete;
        ScreenSpaceReflectionPass& operator=(const ScreenSpaceReflectionPass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const {
            return m_Initialized && m_ComputePipeline != nullptr && m_DownsamplePipeline != nullptr;
        }
        nri::Pipeline* GetOrCreateApplyPipeline(nri::Format colorFormat);

        const char* GetName() const override { return "ScreenSpaceReflectionPass"; }
        void SetFrameInputs(ScreenSpaceReflectionFrameBinding binding) { m_Frame = std::move(binding); }
        void StampCompletion(RHI::RHICompletionToken token) { m_DescriptorRing.StampAllActiveInUse(token); }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        void Declare(RenderGraph& graph, const ScreenSpaceReflectionResources& resources) const;
        bool Record(RHI::RHICommandBuffer& commands,
                    const ScreenSpaceReflectionRecordInputs& inputs,
                    PassRecorder& recorder);

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayouts();
        bool CreatePipelines();

        RHI::RHIPipelineLayout m_ComputePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ComputePipeline;
        RHI::RHIPipelineLayout m_DownsamplePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_DownsamplePipeline;
        RHI::RHIPipelineLayout m_ApplyPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ApplyPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_ApplyPipelineHDR;
        RHI::RHIShaderBytecode m_ComputeShader;
        RHI::RHIShaderBytecode m_DownsampleShader;
        RHI::RHIShaderBytecode m_ApplyVertexShader;
        RHI::RHIShaderBytecode m_ApplyPixelShader;
        RHI::RHISampler m_Sampler;
        RHI::RHIDescriptorRing m_DescriptorRing;
        bool m_Initialized = false;

        std::optional<ScreenSpaceReflectionFrameBinding> m_Frame;
        PassRecorder m_Recorder;
    };
}
