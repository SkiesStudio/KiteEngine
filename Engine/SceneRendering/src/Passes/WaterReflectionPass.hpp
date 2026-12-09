#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>

namespace Kite {
    class RayTracingASManager;
    class PerspectiveCamera;
    struct SceneLighting;
    struct SceneRenderSettings;
    namespace Passes {
        class EnvironmentCoordinator;
    }
}

namespace Kite::Passes {

    struct alignas(256) RHIWaterReflectionConstants {
        glm::mat4 ViewProj{ 1.0f };
        glm::mat4 InvViewProj{ 1.0f };
        glm::mat4 PlanarViewProj{ 1.0f };
        glm::mat4 Proj{ 1.0f };
        glm::vec4 CameraPosAndWaterY{ 0.0f };
        glm::vec4 OutputSizeAndScale{ 0.0f };
        glm::vec4 SunDirAndIntensity{ 0.0f, 1.0f, 0.0f, 1.0f };
        glm::vec4 SunColorAndDistort{ 1.0f, 1.0f, 1.0f, 0.35f };
        glm::vec4 AtmoParams{ 0.05f, 6360.0f, 6460.0f, 1.0f };
        glm::uvec4 ReflFlags{ 0u };
        glm::vec4 Padding[10]{};
    };
    static_assert(sizeof(RHIWaterReflectionConstants) == 512, "RHIWaterReflectionConstants must match HLSL CBV alignment");

    struct alignas(256) RHIWaterRayQueryConstants {
        glm::mat4 ViewProj{ 1.0f };
        glm::mat4 InvViewProj{ 1.0f };
        glm::vec4 CameraPosAndWaterY{ 0.0f };
        glm::vec4 TLASOriginAndMaxDist{ 0.0f, 0.0f, 0.0f, 250.0f };
        glm::vec4 OutputSizeAndInv{ 0.0f };
        glm::vec4 SunDirAndRadius{ 0.0f, 1.0f, 0.0f, 0.00462512f };
        glm::vec4 SunColorAndDayFactor{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec4 AtmoParams{ 0.05f, 6360.0f, 6460.0f, 1.0f };
        glm::uvec4 TraceFlags{ 0u };
        glm::vec4 Padding[1]{};
    };
    static_assert(sizeof(RHIWaterRayQueryConstants) == 256, "RHIWaterRayQueryConstants must match HLSL CBV alignment");

    struct WaterReflectionBinding {
        bool Enabled = false;
        bool NeedsBackdropCopy = false;
        bool NeedsDepthCopy = false;
        bool UsePlanar = false;
        bool UseRayQuery = false;
        bool HasAtmoLUT = false;
        uint64_t ViewKey = 0ull;
        uint64_t FrameIndex = 0ull;
        uint32_t FullWidth = 1u;
        uint32_t FullHeight = 1u;
        float PrimaryWaterSurfaceY = 0.0f;

        RenderGraph::Resource SceneColor = UINT32_MAX;
        RenderGraph::Resource SceneDepth = UINT32_MAX;
        RenderGraph::Resource OpaqueColor = UINT32_MAX;
        RenderGraph::Resource OpaqueDepth = UINT32_MAX;
        RenderGraph::Resource PlanarColorRes = UINT32_MAX;
        RenderGraph::Resource SkyViewRes = UINT32_MAX;
        RenderGraph::Resource TransmittanceRes = UINT32_MAX;
        RenderGraph::Resource WaterReflectionRes = UINT32_MAX;
        std::string TLASPassName;

        nri::Texture* SceneTargetTexture = nullptr;
        nri::Texture* SceneDepthTexture = nullptr;
        RHI::RHITexture* OpaqueSceneColor = nullptr;
        RHI::RHITexture* OpaqueSceneDepth = nullptr;
        RHI::RHITexture* PlanarColorTex = nullptr;
        RHI::RHITexture* SkyViewLUT = nullptr;
        RHI::RHITexture* TransmittanceLUT = nullptr;
        RHI::RHITexture* WaterReflectionOutTex = nullptr;

        glm::mat4 ViewProjZO{ 1.0f };
        glm::mat4 ProjZO{ 1.0f };
        glm::mat4 PlanarReflectedViewProj{ 1.0f };
        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        const SceneLighting* Lighting = nullptr;
        RayTracingASManager* ASManager = nullptr;
        EnvironmentCoordinator* EnvCoordinator = nullptr;
        uint32_t* DispatchCount = nullptr;
    };

    class WaterReflectionPass final : public IRenderPass {
    public:
        WaterReflectionPass() = default;
        ~WaterReflectionPass() override { Shutdown(); }

        WaterReflectionPass(const WaterReflectionPass&) = delete;
        WaterReflectionPass& operator=(const WaterReflectionPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(const RHI::RHIDevice& device);

        bool IsInitialized() const noexcept { return m_Initialized; }
        bool SupportsRayQuery() const noexcept { return m_SupportsRayQuery; }
        uint32_t GetComputeRootDwords() const noexcept { return m_ComputeRootDwords; }
        uint32_t GetRayQueryRootDwords() const noexcept { return m_RayQueryRootDwords; }

        RHI::RHITexture* EnsureViewReflectionTarget(uint64_t viewKey, uint32_t fullWidth, uint32_t fullHeight);
        RHI::RHITexture* GetViewReflectionTarget(uint64_t viewKey) const noexcept;
        void RetireView(uint64_t viewKey);

        void SetFrameInputs(WaterReflectionBinding binding) { m_Frame = std::move(binding); }
        void ClearFrameInputs() { m_Frame.reset(); }
        void StampCompletion(RHI::RHICompletionToken token);

        const char* GetName() const override { return "WaterReflection"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

    private:
        struct ViewTarget {
            RHI::RHITexture ReflectionTex;
            uint32_t Width = 0u;
            uint32_t Height = 0u;
            uint64_t DeviceEpoch = 0ull;
        };

        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreateComputeResources();
        bool CreateRayQueryResources(const RHI::RHIDevice& device);

        bool m_Initialized = false;
        bool m_SupportsRayQuery = false;
        uint32_t m_ComputeRootDwords = 0u;
        uint32_t m_RayQueryRootDwords = 0u;
        RHI::BindlessTierBudget m_Space9Budget{};

        RHI::RHIShaderBytecode m_ComputeShader;
        RHI::RHIShaderBytecode m_RayQueryShader;
        RHI::RHIPipelineLayout m_ComputeLayout;
        RHI::RHIPipelineLayout m_RayQueryLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ComputePipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_RayQueryPipeline;
        RHI::RHISampler m_LinearSampler;
        RHI::RHIDescriptorRing m_ComputeRing;
        RHI::RHIDescriptorRing m_RayQueryRing;

        std::unordered_map<uint64_t, ViewTarget> m_ViewTargets;
        std::optional<WaterReflectionBinding> m_Frame;
        PassRecorder m_Recorder;
    };

} // namespace Kite::Passes
