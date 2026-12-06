#pragma once

#include "HiZGenerationPass.hpp"
#include "PassShaderUtils.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <glm/mat4x4.hpp>
#include <array>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace Kite {
    class PerspectiveCamera;
    struct SceneRenderSettings;
}

namespace Kite::Passes {
    class EnvironmentCoordinator;
    struct ScreenSpaceReflectionResources {
        RenderGraph::Resource SceneColor, Input, SceneDepth, Depth, SceneNormal, Storage;
        std::vector<RenderGraph::Resource> HiZ;
        std::vector<RenderGraph::Resource> SSRColors;
        RenderGraph::Resource Environment, Response;
        bool NeedsColorCopy = true;
        bool NeedsDepthCopy = true;
        bool HiZNeedsDepthCopy = true;
        RenderGraph::Resource CurrRadianceHistory{}, CurrMomentsHistory{};
        RenderGraph::Resource PrevRadianceHistory{}, PrevMomentsHistory{};
        bool HasPrevHistory = false;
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
        uint64_t ViewKey = 0;
        bool CameraCut = false;
        glm::mat4 UnjitteredViewProjZO{ 1.0f };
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
        uint64_t ViewKey = 0;
        bool CameraCut = false;
        glm::mat4 UnjitteredViewProjZO{ 1.0f };
    };

    struct SSRViewHistory {
        RHI::RHITexture RadianceHistory[2];
        RHI::RHITexture MomentsHistory[2];
        glm::mat4 PrevViewProjection{ 1.0f };
        uint64_t DeviceEpoch = 0;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t ActiveSlot = 0;
        uint32_t FrameCounter = 0;
        bool Valid = false;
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
            return m_Initialized && m_ComputePipeline != nullptr && m_DownsamplePipeline != nullptr &&
                   m_DenoisePipeline != nullptr;
        }
        nri::Pipeline* GetOrCreateApplyPipeline(nri::Format colorFormat);

        static SSRBackendMode ResolveBackendMode(SSRBackendMode authored, bool rtAvailable) {
            return rtAvailable ? authored : SSRBackendMode::StochasticHiZ;
        }
        void ResetViewHistory(uint64_t viewKey);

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
        void EnsureViewHistory(uint64_t viewKey, uint32_t width, uint32_t height, bool cameraCut,
                               RHI::RHITexture*& outCurrRad, RHI::RHITexture*& outCurrMom,
                               RHI::RHITexture*& outPrevRad, RHI::RHITexture*& outPrevMom,
                               bool& outHasPrev);

        RHI::RHIPipelineLayout m_ComputePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ComputePipeline;
        RHI::RHIPipelineLayout m_DenoisePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_DenoisePipeline;
        RHI::RHIPipelineLayout m_DownsamplePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_DownsamplePipeline;
        RHI::RHIPipelineLayout m_ApplyPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ApplyPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_ApplyPipelineHDR;
        RHI::RHIShaderBytecode m_ComputeShader;
        RHI::RHIShaderBytecode m_DenoiseShader;
        RHI::RHIShaderBytecode m_DownsampleShader;
        RHI::RHIShaderBytecode m_ApplyVertexShader;
        RHI::RHIShaderBytecode m_ApplyPixelShader;
        RHI::RHISampler m_Sampler;
        RHI::RHIDescriptorRing m_DescriptorRing;
        bool m_Initialized = false;

        std::unordered_map<uint64_t, SSRViewHistory> m_ViewHistories;
        SSRViewHistory* m_ActiveHistory = nullptr;
        RHI::RHITexture* m_CurrRadianceTex = nullptr;
        RHI::RHITexture* m_CurrMomentsTex = nullptr;
        RHI::RHITexture* m_PrevRadianceTex = nullptr;
        RHI::RHITexture* m_PrevMomentsTex = nullptr;
        bool m_ActiveHasPrevHistory = false;

        std::optional<ScreenSpaceReflectionFrameBinding> m_Frame;
        PassRecorder m_Recorder;
    };
}
