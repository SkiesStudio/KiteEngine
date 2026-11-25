#pragma once

#include "PassShaderUtils.hpp"
#include <Axle/Components.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/RenderGraph.hpp>
#include <Axle/RenderPass.hpp>
#include <Axle/SceneLighting.hpp>
#include <Axle/ScenePassConstants.hpp>
#include <Axle/SceneRenderSettings.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHIBufferRing.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <cstdint>
#include <optional>
#include <vector>

namespace Axle {
    class PhysicsScene;
    class RHIParticleRenderer;
    class RHIPhysicsDebugRenderer;
    struct RenderViewOverrides;
}

namespace Axle::Passes {
    struct SceneFrameState;
    class EnvironmentCoordinator;

    struct ParticlesAndResolveBinding {
        bool Enabled = false;
        bool AllowCaptureParticlesAndOverlays = true;
        bool UseMSAA = false;
        bool CopyParticleDepth = false;
        bool UseFog = false;
        bool UseReactive = false;
        bool UseToneMap = false;
        bool UseFXAA = false;
        bool DeferPhysicsDebugOverlay = false;
        bool HasPhysicsDebug = false;
        uint8_t SampleCount = 1;
        uint32_t Width = 0;
        uint32_t Height = 0;
        ViewPixelRect ViewportPixelRect{};
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        RenderGraph::Resource SceneColor{};
        RenderGraph::Resource SceneDepth{};
        RenderGraph::Resource ParticleDepth{};
        RenderGraph::Resource FogIntegrated{};
        RenderGraph::Resource FogResolved{};
        RenderGraph::Resource ResolveDest{};
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        nri::Texture* ColorTarget = nullptr;
        nri::Texture* SceneDepthTexture = nullptr;
        RHI::RHITexture* ParticleSceneDepth = nullptr;
        RHI::RHITexture* MSAAColorTarget = nullptr;
        RHI::RHITexture* IntermediateHDRTarget = nullptr;
        RHI::RHITexture* IntermediateFXAATarget = nullptr;
        PhysicsScene* Physics = nullptr;
        const RenderViewOverrides* ViewOverrides = nullptr;
        RHIParticleRenderer* ParticleRenderer = nullptr;
        RHIPhysicsDebugRenderer* PhysicsDebugRenderer = nullptr;
        SceneFrameState* FrameState = nullptr;
        uint32_t* DrawCallCount = nullptr;
    };

    struct PhysicsDebugOverlayBinding {
        bool Enabled = false;
        uint32_t Width = 0;
        uint32_t Height = 0;
        ViewPixelRect ViewportPixelRect{};
        nri::Format ColorFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        RenderGraph::Resource Output{};
        RenderGraph::Resource SceneDepth{};
        nri::Descriptor* ColorRTV = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        PhysicsScene* Physics = nullptr;
        const RenderViewOverrides* ViewOverrides = nullptr;
        RHIPhysicsDebugRenderer* PhysicsDebugRenderer = nullptr;
        SceneFrameState* FrameState = nullptr;
        uint32_t* DrawCallCount = nullptr;
    };

    struct ExportTimestampInputs {
        nri::QueryPool* Pool = nullptr;
        RHI::RHIBuffer* Readback = nullptr;
        const uint32_t* QueryCount = nullptr;
        RHI::RHIDevice* Device = nullptr;
    };

    struct ExportStageBinding {
        RenderGraph::Resource Output{};
        RenderGraph::Resource SceneDepth{};
        RenderGraph::Resource CaptureCubemap{};
        RenderGraph::Resource DDGIOutput{};
        RenderGraph::Resource DDGIDistanceOutput{};
        bool HasSceneDepth = false;
        bool CaptureActive = false;
        bool UseDDGI = false;
        ExportTimestampInputs Timestamps{};
    };

    class SkyboxAndResolvePass {
    public:
        class ParticlesAndResolveStagePass final : public IRenderPass {
        public:
            explicit ParticlesAndResolveStagePass(SkyboxAndResolvePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "ParticlesAndResolve"; }
            void SetFrameInputs(const ParticlesAndResolveBinding& binding) { m_Binding = binding; }
            void ClearFrameInputs() { m_Binding.reset(); }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            SkyboxAndResolvePass* m_Owner = nullptr;
            std::optional<ParticlesAndResolveBinding> m_Binding;
            PassRecorder m_Recorder;
        };

        class PhysicsDebugOverlayStagePass final : public IRenderPass {
        public:
            explicit PhysicsDebugOverlayStagePass(SkyboxAndResolvePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "PhysicsDebugOverlay"; }
            void SetFrameInputs(const PhysicsDebugOverlayBinding& binding) { m_Binding = binding; }
            void ClearFrameInputs() { m_Binding.reset(); }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            SkyboxAndResolvePass* m_Owner = nullptr;
            std::optional<PhysicsDebugOverlayBinding> m_Binding;
            PassRecorder m_Recorder;
        };

        class ExportStagePass final : public IRenderPass {
        public:
            explicit ExportStagePass(SkyboxAndResolvePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "Export"; }
            void SetFrameInputs(const ExportStageBinding& binding) { m_Binding = binding; }
            void ClearFrameInputs() { m_Binding.reset(); }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            SkyboxAndResolvePass* m_Owner = nullptr;
            std::optional<ExportStageBinding> m_Binding;
            PassRecorder m_Recorder;
        };

        SkyboxAndResolvePass() = default;
        ~SkyboxAndResolvePass() { Shutdown(); }

        SkyboxAndResolvePass(const SkyboxAndResolvePass&) = delete;
        SkyboxAndResolvePass& operator=(const SkyboxAndResolvePass&) = delete;

        bool Init(RHI::RHIDevice& device, RHI::RHIDescriptorPool& sharedDescriptorPool);
        void Shutdown();
        bool BeginFrame();
        void StampCompletion(RHI::RHICompletionToken token) { m_SkyboxConstantRing.StampAllActiveInUse(token); }
        bool IsInitialized() const {
            return m_Initialized && m_SkyboxPipeline != nullptr && m_SkyboxConstantRing.IsValid();
        }

        void SetSkyboxParameters(const SkyboxComponent& skybox) { m_SkyboxParams = skybox; }
        const SkyboxComponent& GetSkyboxParameters() const { return m_SkyboxParams; }
        SkyboxComponent& GetSkyboxParameters() { return m_SkyboxParams; }

        nri::Pipeline* GetSkyboxPipeline() const { return m_SkyboxPipeline; }
        nri::Pipeline* GetHDRSkyboxPipeline() const { return m_SkyboxPipelineHDR; }
        RHI::RHIPipelineLayout& GetSkyboxPipelineLayout() { return m_SkyboxPipelineLayout; }
        RHI::RHIBuffer& GetSkyboxConstantBuffer() { return m_SkyboxConstantRing.GetActiveRef(); }
        nri::DescriptorSet* GetSkyboxDescriptorSet() const { return m_SkyboxDescriptorSet; }

        nri::Pipeline* GetOrCreateSkyboxPipeline(nri::Format colorFormat,
                                                 nri::Format depthFormat = nri::Format::D32_SFLOAT,
                                                 uint8_t sampleCount = 1,
                                                 bool reflectionTerms = false,
                                                 bool sssTerms = false);

        bool UpdateEnvironmentTexture(RHI::RHIDescriptorPool& pool, nri::Descriptor* srv);

        bool ComputeSkyboxState(const RenderWorld& world,
                                const SceneRenderSettings& settings,
                                const SceneLighting& lighting,
                                const EnvironmentCoordinator& env,
                                const PerspectiveCamera& skyCam,
                                bool applyJitter,
                                float jitterX,
                                float jitterY,
                                bool linearHdrOutput,
                                bool reflectionMRT,
                                bool sssMRT,
                                nri::Format targetColorFormat,
                                nri::Format targetDepthFormat,
                                uint8_t targetSamples,
                                RHISkyboxConstants& outConstants,
                                nri::Pipeline*& outPipeline) const;

        bool RecordSkybox(RHI::RHICommandBuffer& commands,
                          RHI::RHIDescriptorPool& descriptorPool,
                          PassRecorder& recorder,
                          const RenderWorld& world,
                          const PerspectiveCamera& camera,
                          const SceneRenderSettings& settings,
                          const SceneLighting& lighting,
                          const EnvironmentCoordinator& env,
                          const glm::vec4& cameraPosition,
                          float jitterX,
                          float jitterY,
                          bool linearHdrOutput,
                          bool reflectionMRT,
                          bool sssMRT,
                          nri::Format targetColorFormat,
                          nri::Format targetDepthFormat,
                          uint8_t targetSamples,
                          uint32_t& ioDrawCallCount);

        ParticlesAndResolveStagePass& ParticlesAndResolveStage() { return m_ParticlesAndResolveStage; }
        PhysicsDebugOverlayStagePass& PhysicsDebugOverlayStage() { return m_PhysicsDebugOverlayStage; }
        ExportStagePass& ExportStage() { return m_ExportStage; }

    private:
        struct SkyboxPoolEntry {
            RHI::RHIResourceHandle PoolHandle{};
            nri::DescriptorSet* Set = nullptr;
            RHI::RHIResourceHandle BoundEnvironmentSRV{};
        };

        nri::DescriptorSet* ResolveSkyboxSet(RHI::RHIDescriptorPool& pool);
        bool CompileSkyboxShaders(RHI::RHIDevice& device);
        bool CreateSkyboxPipelineLayout();
        bool CreateSkyboxPipeline();

        RHI::RHIPipelineLayout m_SkyboxPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_SkyboxPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_SkyboxPipelineHDR;
        RHI::RHIBufferRing m_SkyboxConstantRing;
        nri::DescriptorSet* m_SkyboxDescriptorSet = nullptr;
        std::vector<SkyboxPoolEntry> m_SkyboxPoolSets;
        RHI::RHIShaderBytecode m_SkyboxVertexShader;
        RHI::RHIShaderBytecode m_SkyboxPixelShader;
        SkyboxComponent m_SkyboxParams;
        bool m_Initialized = false;

        ParticlesAndResolveStagePass m_ParticlesAndResolveStage{*this};
        PhysicsDebugOverlayStagePass m_PhysicsDebugOverlayStage{*this};
        ExportStagePass m_ExportStage{*this};
    };
}
