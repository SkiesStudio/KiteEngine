#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace Kite {
    class PerspectiveCamera;
    struct SceneLighting;
    struct SceneRenderSettings;
}

namespace Kite::Passes {

    struct alignas(256) RHIWaterSurfaceConstants {
        glm::mat4 ViewProj{ 1.0f };
        glm::mat4 UnjitteredViewProj{ 1.0f };
        glm::mat4 PrevUnjitteredViewProj{ 1.0f };
        glm::mat4 Proj{ 1.0f };
        glm::mat4 InvViewProj{ 1.0f };
        glm::mat4 MeshWorldTransform{ 1.0f };
        glm::mat4 PrevMeshWorldTransform{ 1.0f };

        glm::vec4 CameraPosAndTime{ 0.0f };
        glm::vec4 BodyOriginRelAndDepth{ 0.0f, 0.0f, 0.0f, 12.0f };
        glm::vec4 WaveParams0{ 0.85f, 42.0f, 0.55f, 0.65f };
        glm::vec4 WaveParams1{ 1.0f, 35.0f, 6.0f, 0.0f };
        glm::vec4 WindAndTiming{ 2.0f, 1.5f, 0.0f, 1.5f };
        glm::vec4 AbsorptionAndTurbidity{ 0.35f, 0.09f, 0.05f, 0.18f };
        glm::vec4 ScatterAndSSS{ 0.02f, 0.14f, 0.18f, 0.65f };
        glm::vec4 Optics0{ 1.333f, 0.35f, 1.0f, 0.04f };
        glm::vec4 Optics1{ 1.2f, 0.55f, 1.0f, 0.45f };
        glm::vec4 SunDirAndIntensity{ 0.45f, 1.0f, 0.65f, 1.0f };
        glm::vec4 SunColorAndAmbient{ 1.0f, 0.98f, 0.92f, 0.28f };
        glm::vec4 ScreenSize{ 1.0f };
        glm::vec4 AtmoParams{ 0.05f, 6360.0f, 6460.0f, 1.0f };
        glm::uvec4 WaterFlags{ 0u };
        glm::vec4 WakeGridOriginAndInvSize{ 0.0f };
        glm::vec4 WavePhaseOffset0{ 0.0f };
        glm::vec4 WavePhaseOffset1{ 0.0f };
        glm::vec4 FFTParams{ 64.0f, 0.0f, 1.0f, 1.0f / 512.0f };
        glm::vec4 Padding[2]{};
    };
    static_assert(sizeof(RHIWaterSurfaceConstants) == 768, "RHIWaterSurfaceConstants must match HLSL CBV alignment");

    struct WaterRenderBinding {
        bool Enabled = false;
        bool HasBackdrop = false;
        bool HasReflection = false;
        bool HasAtmoLUT = false;
        bool HasWakeMap = false;
        bool HasFFT = false;
        bool HasCaustics = false;
        bool HasFroxelFog = false;
        uint32_t DebugViewMode = 0u;

        RenderGraph::Resource SceneColor = UINT32_MAX;
        RenderGraph::Resource SceneDepth = UINT32_MAX;
        RenderGraph::Resource OpaqueColor = UINT32_MAX;
        RenderGraph::Resource OpaqueDepth = UINT32_MAX;
        RenderGraph::Resource WaterReflectionRes = UINT32_MAX;
        RenderGraph::Resource WakeGridReadRes = UINT32_MAX;
        RenderGraph::Resource FFTDisplacementRes = UINT32_MAX;
        RenderGraph::Resource FFTNormalJacobianRes = UINT32_MAX;
        RenderGraph::Resource SkyViewRes = UINT32_MAX;
        RenderGraph::Resource TransmittanceRes = UINT32_MAX;
        RenderGraph::Resource FogIntegratedRes = UINT32_MAX;

        nri::Texture* SceneTargetTexture = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Texture* SceneDepthTexture = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        nri::Format ColorFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint8_t SampleCount = 1u;
        uint32_t Width = 1u;
        uint32_t Height = 1u;
        ViewPixelRect ViewportPixelRect{};

        RHI::RHITexture* OpaqueSceneColor = nullptr;
        RHI::RHITexture* OpaqueSceneDepth = nullptr;
        RHI::RHITexture* WaterReflectionTex = nullptr;
        RHI::RHITexture* WakeGridTex = nullptr;
        RHI::RHITexture* FFTDisplacementTex = nullptr;
        RHI::RHITexture* FFTNormalJacobianTex = nullptr;
        RHI::RHITexture* SkyViewLUT = nullptr;
        RHI::RHITexture* TransmittanceLUT = nullptr;
        RHI::RHITexture* FroxelIntegratedTex = nullptr;
        glm::vec2 WakeGridOriginRelXZ{ 0.0f, 0.0f };
        float WakeGridWorldSpan = 96.0f;

        glm::mat4 ViewProjZO{ 1.0f };
        glm::mat4 UnjitteredViewProjZO{ 1.0f };
        glm::mat4 PrevUnjitteredViewProjZO{ 1.0f };
        glm::mat4 ProjZO{ 1.0f };
        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneLighting* Lighting = nullptr;
        uint32_t* DrawCallCount = nullptr;
    };

    struct WaterVelocityReactiveBinding {
        bool Enabled = false;
        RenderGraph::Resource SceneDepth = UINT32_MAX;
        RenderGraph::Resource VelocityTarget = UINT32_MAX;
        RenderGraph::Resource ReactiveTarget = UINT32_MAX;
        RHI::RHITexture* VelocityTex = nullptr;
        RHI::RHITexture* ReactiveTex = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint8_t SampleCount = 1u;
        uint32_t Width = 1u;
        uint32_t Height = 1u;
        ViewPixelRect ViewportPixelRect{};
        uint32_t* DrawCallCount = nullptr;
    };

    class WaterRenderPass final : public IRenderPass {
    public:
        class VelocityReactiveStagePass final : public IRenderPass {
        public:
            explicit VelocityReactiveStagePass(WaterRenderPass* owner) : m_Owner(owner) {}
            void SetFrameInputs(WaterVelocityReactiveBinding binding) { m_Binding = std::move(binding); }
            void ClearFrameInputs() { m_Binding.reset(); }
            const char* GetName() const override { return "WaterVelocityReactive"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            WaterRenderPass* m_Owner = nullptr;
            std::optional<WaterVelocityReactiveBinding> m_Binding;
            PassRecorder m_Recorder;
        };

        WaterRenderPass() : m_VelocityReactiveStage(this) {}
        ~WaterRenderPass() override { Shutdown(); }

        WaterRenderPass(const WaterRenderPass&) = delete;
        WaterRenderPass& operator=(const WaterRenderPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(const RHI::RHIDevice& device);

        bool IsInitialized() const noexcept { return m_Initialized; }
        uint32_t GetSurfaceRootDwords() const noexcept { return m_RootSignatureDwords; }

        void SetFrameInputs(WaterRenderBinding binding) { m_Frame = std::move(binding); }
        void ClearFrameInputs() { m_Frame.reset(); }
        VelocityReactiveStagePass& VelocityReactiveStage() noexcept { return m_VelocityReactiveStage; }
        void StampCompletion(RHI::RHICompletionToken token);

        const char* GetName() const override { return "WaterRender"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

    private:
        struct PreparedBodyDraw {
            const RHI::RHIMeshView* MeshView = nullptr;
            uint32_t ConstantByteOffset = 0u;
        };

        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayout();
        bool EnsureFallbackGridMesh();
        nri::Pipeline* GetOrCreateSurfacePipeline(nri::Format colorFormat, nri::Format depthFormat, uint8_t sampleCount);
        nri::Pipeline* GetOrCreateMotionReactivePipeline(nri::Format depthFormat, uint8_t sampleCount, bool writeReactive);
        bool PrepareBodyDraws(const WaterRenderBinding& f, RHI::RHIBuffer*& outCBuf);

        bool m_Initialized = false;
        uint32_t m_RootSignatureDwords = 0u;
        uint64_t m_PipelineCacheEpoch = 0ull;

        RHI::RHIShaderBytecode m_VertexShader;
        RHI::RHIShaderBytecode m_SurfacePixelShader;
        RHI::RHIShaderBytecode m_VelocityReactivePixelShader;
        RHI::RHIPipelineLayout m_PipelineLayout;
        std::unordered_map<uint64_t, RHI::RHIResourceRef<nri::Pipeline>> m_PipelineCache;
        RHI::RHISampler m_LinearClampSampler;
        RHI::RHISampler m_PointClampSampler;
        RHI::RHISampler m_LinearWrapSampler;
        RHI::RHIDescriptorRing m_DescriptorRing;
        RHI::RHIBufferRing m_SurfaceConstantRing;
        std::shared_ptr<RHI::RHIMesh> m_FallbackGridMesh;
        std::shared_ptr<const RHI::RHIMeshView> m_FallbackGridView;

        std::vector<PreparedBodyDraw> m_PreparedDraws;
        std::vector<PreparedBodyDraw> m_VelocityDraws;
        RHI::RHIBuffer* m_PreparedConstantBuffer = nullptr;
        double m_FallbackPrevSceneTime = -1.0;

        std::optional<WaterRenderBinding> m_Frame;
        PassRecorder m_Recorder;
        VelocityReactiveStagePass m_VelocityReactiveStage;
    };

} // namespace Kite::Passes
