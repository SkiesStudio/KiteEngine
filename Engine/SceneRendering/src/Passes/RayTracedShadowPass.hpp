#pragma once

#include "PassShaderUtils.hpp"
#include "RTSVGFDenoiser.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RayTracingASManager.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <optional>
#include <vector>

namespace Kite::Passes {

    struct RTLocalShadowLightGPU {
        glm::vec4 PositionAndRange{ 0.0f };
        glm::vec4 DirAndSourceRadius{ 0.0f, -1.0f, 0.0f, 0.05f };
        glm::vec4 ConeAndType{ 0.0f };
    };
    static_assert(sizeof(RTLocalShadowLightGPU) == 48, "RTLocalShadowLightGPU must be 48 bytes");

    struct alignas(256) RTShadowConstants {
        glm::mat4 InvViewProj{ 1.0f };
        glm::vec4 ScreenSize{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec4 SunDirAndTanRadius{ 0.0f, 1.0f, 0.0f, 0.00465f };
        glm::vec4 TLASOriginOffsetAndMax{ 0.0f, 0.0f, 0.0f, 250.0f };
        glm::vec4 CamPosAndNormalBias{ 0.0f, 0.0f, 0.0f, 0.02f };
        glm::uvec4 Params{ 1u, 0u, 0u, 0u }; // spp, frameIndex, sunEnabled, localCount
        RTLocalShadowLightGPU LocalLights[2]{};
        glm::vec4 Reserved[17]{};
    };
    static_assert(sizeof(RTShadowConstants) == 512, "RTShadowConstants must be 512 bytes aligned");

    struct RTShadowActivePlan {
        bool Enabled = false;
        uint32_t MaskFlags = 0u;   // bit0: sun, bit1: local0, bit2: local1
        uint32_t LocalSlotKey0 = 0xFFFFFFFFu; // (lightType << 8) | slotIndex
        uint32_t LocalSlotKey1 = 0xFFFFFFFFu;
        float MaxRayDistance = 250.0f;
    };

    struct RayTracedShadowBinding {
        bool Enabled = false;
        uint64_t ViewKey = 0ull;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint64_t FrameIndex = 0ull;
        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        RayTracingASManager* ASManager = nullptr;
        RenderGraph::Resource SceneDepth = UINT32_MAX;
        RenderGraph::Resource SceneNormal = UINT32_MAX;
        const RHI::RHITexture* SceneDepthTex = nullptr;
        const RHI::RHITexture* SceneNormalTex = nullptr;
        RenderGraph::Resource* OutResolvedMaskRes = nullptr;
        glm::mat4 InvViewProj{ 1.0f };
        glm::mat4 ProjectionZO{ 1.0f };
        glm::mat4 CurrentUnjitteredViewProj{ 1.0f };
        bool ResetHistory = false;
        std::vector<std::string> AfterPasses;
        uint32_t* DispatchCount = nullptr;
    };

    /**
     * @brief Wave 2 M47-C1.1 Inline RayQuery Shadow Pass + Shared SVGF Reconstruction.
     */
    class RayTracedShadowPass final : public IRenderPass {
    public:
        RayTracedShadowPass() = default;
        ~RayTracedShadowPass() override { Shutdown(); }

        RayTracedShadowPass(const RayTracedShadowPass&) = delete;
        RayTracedShadowPass& operator=(const RayTracedShadowPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool IsInitialized() const {
            return m_Initialized && m_TracePipeline != nullptr && m_Denoiser.IsInitialized();
        }
        uint32_t GetRootSignatureDwords() const { return m_RootSignatureDwords; }
        uint32_t GetDenoiserRootSignatureDwords() const { return m_Denoiser.GetRootSignatureDwords(); }

        void SetFrameInputs(RayTracedShadowBinding binding);
        const RTShadowActivePlan& GetActivePlan() const { return m_Plan; }
        RenderGraph::Resource GetResolvedMaskResource() const { return m_DenoisedResources.ResolvedSignal; }
        RHI::RHITexture* GetResolvedMaskTexture(uint64_t viewKey = 0ull) const {
            return m_Denoiser.GetResolvedSignalTexture(viewKey);
        }
        RHI::RHITexture* GetMomentsTexture(uint64_t viewKey = 0ull) const {
            return m_Denoiser.GetResolvedMomentsTexture(viewKey);
        }

        void StampCompletion(RHI::RHICompletionToken token);

        const char* GetName() const override { return "RayTracedShadows"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

    private:
        void BuildActiveLightPlan();

        RHI::RHIShaderBytecode m_TraceShader{};
        RHI::RHIPipelineLayout m_PipelineLayout;
        nri::Pipeline* m_TracePipeline = nullptr;
        RHI::RHIDescriptorRing m_DescriptorRing;
        RHI::BindlessTierBudget m_Space9Budget{};
        RTSVGFDenoiser m_Denoiser;
        PassRecorder m_Recorder;

        std::optional<RayTracedShadowBinding> m_Frame;
        RTSVGFDenoiser::ViewState* m_ActiveViewState = nullptr;
        RTSVGFDenoiser::FrameResources m_DenoisedResources{};
        RTShadowActivePlan m_Plan{};
        RTLocalShadowLightGPU m_PlannedLocalLights[2]{};
        uint32_t m_PlannedLocalCount = 0u;
        uint32_t m_RootSignatureDwords = 0u;
        bool m_Initialized = false;
    };

} // namespace Kite::Passes
