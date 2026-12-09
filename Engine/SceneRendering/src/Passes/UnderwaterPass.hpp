#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace Kite {
    class PerspectiveCamera;
    struct SceneLighting;
}

namespace Kite::Passes {

    struct alignas(256) RHIUnderwaterPostConstants {
        glm::mat4 InvViewProj{ 1.0f };
        glm::vec4 CameraPosAndWaterY{ 0.0f };
        glm::vec4 WaveParams0{ 0.45f, 32.0f, 0.55f, 0.65f };
        glm::vec4 WaveParams1{ 1.0f, 35.0f, 6.0f, 0.0f };
        glm::vec4 WindAndTiming{ 2.0f, 1.5f, 0.0f, 0.0f };
        glm::vec4 AbsorptionAndTurbidity{ 0.35f, 0.09f, 0.05f, 0.18f };
        glm::vec4 ScatterAndGodRay{ 0.02f, 0.14f, 0.18f, 1.0f };
        glm::vec4 SunDirAndIntensity{ 0.45f, 1.0f, 0.65f, 1.0f };
        glm::vec4 SunColorAndIOR{ 1.0f, 0.98f, 0.92f, 1.333f };
        glm::vec4 ScreenSize{ 1.0f };
        glm::vec4 WavePhase0{ 0.0f };
        glm::vec4 WavePhase1{ 0.0f };
        glm::vec4 Padding[1]{};
    };
    static_assert(sizeof(RHIUnderwaterPostConstants) == 256);

    struct UnderwaterBinding {
        bool Enabled = false;
        bool HasOpaqueDepth = false;
        bool HasFFT = false;
        bool HasSkyLUT = false;
        uint32_t DebugViewMode = 0u;

        RenderGraph::Resource SceneColor = UINT32_MAX;
        RenderGraph::Resource OpaqueColor = UINT32_MAX;
        RenderGraph::Resource OpaqueDepth = UINT32_MAX;
        RenderGraph::Resource FFTDisplacementRes = UINT32_MAX;
        RenderGraph::Resource SkyViewRes = UINT32_MAX;

        nri::Texture* SceneTargetTexture = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Format ColorFormat = nri::Format::RGBA8_UNORM;
        uint32_t Width = 1u;
        uint32_t Height = 1u;
        ViewPixelRect ViewportPixelRect{};

        RHI::RHITexture* OpaqueSceneColor = nullptr;
        RHI::RHITexture* OpaqueSceneDepth = nullptr;
        RHI::RHITexture* FFTDisplacementTex = nullptr;
        RHI::RHITexture* SkyViewLUT = nullptr;

        glm::mat4 ViewProjZO{ 1.0f };
        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneLighting* Lighting = nullptr;
        uint32_t* DrawCallCount = nullptr;
    };

    class UnderwaterPass final : public IRenderPass {
    public:
        UnderwaterPass() = default;
        ~UnderwaterPass() override = default;

        const char* GetName() const override { return "UnderwaterPost"; }

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(const RHI::RHIDevice& device);

        void SetFrameInputs(UnderwaterBinding binding) { m_Frame = std::move(binding); }
        void ClearFrameInputs() { m_Frame.reset(); }
        void StampCompletion(RHI::RHICompletionToken token);

        bool IsInitialized() const { return m_Initialized; }
        uint32_t GetRootSignatureDwords() const { return m_RootDwords; }

        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayout();
        nri::Pipeline* GetOrCreatePipeline(nri::Format colorFormat);

        bool m_Initialized = false;
        uint32_t m_RootDwords = 0u;
        uint64_t m_PipelineCacheEpoch = 0ull;

        RHI::RHISampler m_LinearClampSampler;
        RHI::RHISampler m_PointClampSampler;
        RHI::RHIShaderBytecode m_VertexShader;
        RHI::RHIShaderBytecode m_PixelShader;
        RHI::RHIPipelineLayout m_PipelineLayout;
        std::unordered_map<uint32_t, RHI::RHIResourceRef<nri::Pipeline>> m_PipelineCache;
        RHI::RHIDescriptorRing m_DescriptorRing;

        std::optional<UnderwaterBinding> m_Frame;
        PassRecorder m_Recorder;
    };

} // namespace Kite::Passes
