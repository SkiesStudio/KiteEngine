#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/DDGIShaderConstants.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RayTracingASManager.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <cstdint>

namespace Kite::Passes {

    struct alignas(256) RTDebugViewConstants {
        glm::mat4 InvViewProj{ 1.0f };
        glm::vec4 ScreenSize{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec4 CamPosAndMode{ 0.0f };
        glm::vec4 TLASOriginAndMaxDist{ 0.0f, 0.0f, 0.0f, 250.0f };
        glm::uvec4 ActiveFlags{ 0u, 0u, 0u, 0u };
        glm::vec4 Reserved[8]{};
    };
    static_assert(sizeof(RTDebugViewConstants) == 256, "RTDebugViewConstants must be 256-byte aligned");

    struct RTDebugViewBinding {
        bool Enabled = false;
        RTDebugViewMode Mode = RTDebugViewMode::None;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        glm::mat4 ViewProjectionZO{ 1.0f };
        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        const RayTracingASManager* ASManager = nullptr;
        RHI::RHITexture* SceneDepthTex = nullptr;
        RHI::RHITexture* HDRSceneTex = nullptr;
        RHI::RHITexture* RTShadowMaskTex = nullptr;
        RHI::RHITexture* RTReflectionTex = nullptr;
        RHI::RHITexture* DDGIIrradianceTex = nullptr;
        RHI::RHITexture* DDGIDistanceTex = nullptr;
        bool DDGIValid = false;
        const DDGIContract::DDGIShaderConstants* DDGIConstants = nullptr;

        RenderGraph::Resource SceneDepthRes = UINT32_MAX;
        RenderGraph::Resource HDRSceneRes = UINT32_MAX;
        RenderGraph::Resource RTShadowMaskRes = UINT32_MAX;
        RenderGraph::Resource RTReflectionRes = UINT32_MAX;
        RenderGraph::Resource DDGIIrradianceRes = UINT32_MAX;
        RenderGraph::Resource DDGIDistanceRes = UINT32_MAX;
        RenderGraph::Resource DebugOutRes = UINT32_MAX;
        uint32_t* DispatchCount = nullptr;
    };

    class RTDebugViewPass final : public IRenderPass {
    public:
        RTDebugViewPass() = default;
        ~RTDebugViewPass() override { Shutdown(); }

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool IsInitialized() const { return m_Initialized; }

        void SetFrameInputs(const RTDebugViewBinding& binding);
        RHI::RHITexture* GetDebugTexture() const { return m_DebugOutTexture.IsValid() ? &m_DebugOutTexture : nullptr; }
        RHI::RHITexture* EnsureDebugTarget(uint32_t width, uint32_t height);

        const char* GetName() const override { return "RTDebugView"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        void StampCompletion(RHI::RHICompletionToken token);
        uint32_t GetRootSignatureDwords() const { return m_RootSignatureDwords; }

    private:
        bool m_Initialized = false;
        bool m_SupportsRayQuery = false;
        uint32_t m_RootSignatureDwords = 0u;
        RTDebugViewBinding m_Frame{};

        mutable RHI::RHITexture m_DebugOutTexture;
        RHI::RHISampler m_LinearSampler;
        RHI::RHIBuffer m_DDGIConstantBuffer;
        RHI::RHIShaderBytecode m_ScreenShader;
        RHI::RHIShaderBytecode m_RayQueryShader;
        RHI::RHIPipelineLayout m_ScreenLayout;
        RHI::RHIPipelineLayout m_RayQueryLayout;
        nri::Pipeline* m_ScreenPipeline = nullptr;
        nri::Pipeline* m_RayQueryPipeline = nullptr;
        RHI::RHIDescriptorRing m_ScreenDescriptorRing;
        RHI::RHIDescriptorRing m_RayQueryDescriptorRing;
        PassRecorder m_Recorder;
    };

} // namespace Kite::Passes
