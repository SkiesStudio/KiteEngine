#pragma once

#include "PassShaderUtils.hpp"
#include "RTSVGFDenoiser.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RayTracingASManager.hpp>
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <glm/glm.hpp>
#include <optional>
#include <unordered_map>

namespace Kite::Passes {
    class EnvironmentCoordinator;
    class PhysicalAtmospherePass;

    struct alignas(256) RTReflTraceConstants {
        glm::mat4 InvViewProj{ 1.0f };
        glm::vec4 ScreenSize{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec4 CamPosAndMaxRough{ 0.0f, 0.0f, 0.0f, 0.45f };
        glm::vec4 TLASOriginAndMaxDist{ 0.0f, 0.0f, 0.0f, 250.0f };
        glm::vec4 SunDirAndAngle{ 0.0f, 1.0f, 0.0f, 0.004625f };
        glm::vec4 SunColorAndDayFactor{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec4 AtmoParams{ 0.05f, 6360.0f, 6460.0f, 1.0f };
        glm::vec4 AmbientAndStrength{ 0.2f, 0.22f, 0.25f, 1.0f };
        glm::uvec4 TraceParams{ 0u, 0u, 0u, 0u };
        glm::vec4 FallbackEnvColor{ 0.1f, 0.1f, 0.1f, 0.02f };
        glm::vec4 Reserved[16]{};
    };
    static_assert(sizeof(RTReflTraceConstants) == 512, "RTReflTraceConstants must be 512 bytes aligned");

    struct alignas(256) RTReflApplyConstants {
        glm::vec4 ApplyParams{ 0.45f, 1.0f, 1.0f, 0.0f };
        glm::vec4 Reserved[15]{};
    };
    static_assert(sizeof(RTReflApplyConstants) == 256, "RTReflApplyConstants must be 256 bytes aligned");

    struct RayTracedReflectionBinding {
        bool Enabled = false;
        uint64_t ViewKey = 0ull;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint64_t FrameIndex = 0ull;
        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        RayTracingASManager* ASManager = nullptr;
        const EnvironmentCoordinator* EnvCoordinator = nullptr;
        const BlackboardAtmosphere* Atmosphere = nullptr;
        const SceneLighting* Lighting = nullptr;

        RenderGraph::Resource TargetOut = UINT32_MAX;
        RenderGraph::Resource InputColor = UINT32_MAX;
        RenderGraph::Resource SceneColor = UINT32_MAX;
        RenderGraph::Resource TargetDepth = UINT32_MAX;
        RenderGraph::Resource SceneDepth = UINT32_MAX;
        RenderGraph::Resource SceneNormal = UINT32_MAX;
        RenderGraph::Resource Velocity = UINT32_MAX;
        RenderGraph::Resource ReflectionEnvironment = UINT32_MAX;
        RenderGraph::Resource ReflectionResponse = UINT32_MAX;
        RenderGraph::Resource SkyViewLUT = UINT32_MAX;
        RenderGraph::Resource TransmittanceLUT = UINT32_MAX;

        bool NeedsColorCopy = false;
        bool NeedsDepthCopy = false;
        bool HasVelocity = false;
        bool ResetHistory = false;

        nri::Texture* TargetOutNative = nullptr;
        nri::Descriptor* TargetOutRTV = nullptr;
        nri::Texture* InputColorNative = nullptr;
        nri::Texture* SceneDepthNative = nullptr;
        nri::Format TargetFormat = nri::Format::RGBA8_UNORM;

        RHI::RHITexture* InputColorTex = nullptr;
        RHI::RHITexture* TargetDepthTex = nullptr;
        RHI::RHITexture* SceneNormalTex = nullptr;
        RHI::RHITexture* VelocityTex = nullptr;
        RHI::RHITexture* ReflectionEnvironmentTex = nullptr;
        RHI::RHITexture* ReflectionResponseTex = nullptr;

        glm::mat4 InvViewProj{ 1.0f };
        glm::mat4 ProjectionZO{ 1.0f };
        glm::mat4 CurrentUnjitteredViewProj{ 1.0f };
        uint32_t* DispatchCount = nullptr;
    };

    /**
     * @brief Wave 2 M47-C1.2 Hardware Inline RayQuery Reflections + SVGF + Energy-Preserving Composite.
     */
    class RayTracedReflectionPass final : public IRenderPass {
    public:
        RayTracedReflectionPass() = default;
        ~RayTracedReflectionPass() override { Shutdown(); }

        RayTracedReflectionPass(const RayTracedReflectionPass&) = delete;
        RayTracedReflectionPass& operator=(const RayTracedReflectionPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool IsInitialized() const {
            return m_Initialized && m_TracePipeline != nullptr && m_ApplyVertexShader.IsValid() &&
                   m_ApplyPixelShader.IsValid() && m_Denoiser.IsInitialized();
        }
        nri::Pipeline* GetOrCreateApplyPipeline(nri::Format colorFormat);
        uint32_t GetRootSignatureDwords() const { return m_RootSignatureDwords; }
        uint32_t GetDenoiserRootSignatureDwords() const { return m_Denoiser.GetRootSignatureDwords(); }

        void SetFrameInputs(RayTracedReflectionBinding binding);
        void StampCompletion(RHI::RHICompletionToken token);

        RHI::RHITexture* GetRawReflectionTexture(uint64_t viewKey = 0ull) const {
            return m_Denoiser.GetRawSignalTexture(viewKey);
        }
        RHI::RHITexture* GetResolvedReflectionTexture(uint64_t viewKey = 0ull) const {
            return m_Denoiser.GetResolvedSignalTexture(viewKey);
        }

        const char* GetName() const override { return "RayTracedReflections"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

    private:
        RHI::RHIShaderBytecode m_TraceShader{};
        RHI::RHIShaderBytecode m_ApplyVertexShader{};
        RHI::RHIShaderBytecode m_ApplyPixelShader{};
        RHI::RHIPipelineLayout m_TraceLayout;
        RHI::RHIPipelineLayout m_ApplyLayout;
        nri::Pipeline* m_TracePipeline = nullptr;
        RHI::RHIResourceRef<nri::Pipeline> m_ApplyPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_ApplyPipelineHDR;
        RHI::RHISampler m_LinearSampler;
        RHI::RHIDescriptorRing m_DescriptorRing;
        RHI::BindlessTierBudget m_Space9Budget{};
        RTSVGFDenoiser m_Denoiser;
        PassRecorder m_Recorder;

        std::optional<RayTracedReflectionBinding> m_Frame;
        RTSVGFDenoiser::ViewState* m_ActiveViewState = nullptr;
        RTSVGFDenoiser::FrameResources m_DenoisedResources{};
        bool m_ActiveUseTLAS = false;
        uint32_t m_RootSignatureDwords = 0u;
        bool m_Initialized = false;
    };

} // namespace Kite::Passes
