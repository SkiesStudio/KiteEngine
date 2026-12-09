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
    struct SceneLighting;
}

namespace Kite::Passes {

    struct alignas(256) RHIWaterCausticsConstants {
        glm::mat4 InvViewProj{ 1.0f };
        glm::vec4 SunDirAndInt{ 0.45f, 1.0f, 0.65f, 1.0f };
        glm::vec4 SunColorAndTime{ 1.0f, 0.98f, 0.92f, 0.0f };
        glm::vec4 WaterBounds{ 0.0f, 1.0f, 0.18f, 0.45f };
        glm::vec4 AbsorptionAndFade{ 0.35f, 0.09f, 0.05f, 32.0f };
        glm::vec4 WavePhase0{ 0.0f };
        glm::vec4 WavePhase1{ 0.0f };
        glm::vec4 Padding[6]{};
    };
    static_assert(sizeof(RHIWaterCausticsConstants) == 256);

    struct WaterCausticsBinding {
        bool Enabled = false;
        bool NeedsDepthCopy = false;

        RenderGraph::Resource SceneColor = UINT32_MAX;
        RenderGraph::Resource SceneDepth = UINT32_MAX;
        RenderGraph::Resource OpaqueDepth = UINT32_MAX;

        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Texture* SceneDepthTexture = nullptr;
        RHI::RHITexture* OpaqueSceneDepth = nullptr;
        nri::Format ColorFormat = nri::Format::RGBA8_UNORM;
        uint32_t Width = 1u;
        uint32_t Height = 1u;
        ViewPixelRect ViewportPixelRect{};

        float PrimaryWaterSurfaceY = 0.0f;
        float CausticsIntensity = 1.0f;
        float Turbidity = 0.18f;
        float WaveAmp = 0.45f;
        glm::vec3 AbsorptionRGB{ 0.35f, 0.09f, 0.05f };

        glm::mat4 ViewProjZO{ 1.0f };
        const RenderWorld* World = nullptr;
        const SceneLighting* Lighting = nullptr;
        uint32_t* DrawCallCount = nullptr;
    };

    class WaterCausticsPass final : public IRenderPass {
    public:
        WaterCausticsPass() = default;
        ~WaterCausticsPass() override = default;

        const char* GetName() const override { return "WaterCaustics"; }

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(const RHI::RHIDevice& device);

        void SetFrameInputs(WaterCausticsBinding binding) { m_Frame = std::move(binding); }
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

        RHI::RHISampler m_PointClampSampler;
        RHI::RHIShaderBytecode m_VertexShader;
        RHI::RHIShaderBytecode m_PixelShader;
        RHI::RHIPipelineLayout m_PipelineLayout;
        std::unordered_map<uint32_t, RHI::RHIResourceRef<nri::Pipeline>> m_PipelineCache;
        RHI::RHIDescriptorRing m_DescriptorRing;

        std::optional<WaterCausticsBinding> m_Frame;
        PassRecorder m_Recorder;
    };

} // namespace Kite::Passes
