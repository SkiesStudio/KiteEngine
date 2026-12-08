#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/DDGIShaderConstants.hpp>
#include <Kite/RayTracingASManager.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace Kite {
    class PerspectiveCamera;
    class RenderWorld;
    class ViewContext;
    struct DDGIHistoryFrame;
    struct GIFrame;
    struct SceneLighting;
    struct SceneRenderSettings;
    namespace RHI {
        class RHIMeshView;
        class RHITexture;
        class RHIViewTargets;
    }
}

namespace Kite::Passes {
    class EnvironmentCoordinator;
    struct SceneFrameState;

    struct alignas(256) DDGIRTFrameConstants {
        glm::vec4 TLASOrigin{ 0.0f };
        glm::vec4 SunDirAndAngle{ 0.0f, 1.0f, 0.0f, 0.00462512f };
        glm::vec4 SunColorAndDayFactor{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec4 AtmoParams{ 0.05f, 6360.0f, 6460.0f, 1.0f };
        glm::vec4 AmbientAndControl{ 0.2f, 0.22f, 0.25f, 128.0f };
        glm::uvec4 TraceParams{ 0u, 0u, 0u, 0u };
        glm::vec4 Reserved[10]{};
    };
    static_assert(sizeof(DDGIRTFrameConstants) == 256, "DDGIRTFrameConstants must be 256 bytes aligned");

    struct DDGIRTInputs {
        RayTracingASManager* ASManager = nullptr;
        const EnvironmentCoordinator* EnvCoordinator = nullptr;
        const BlackboardAtmosphere* Atmosphere = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        const RenderWorld* World = nullptr;
        const SceneLighting* Lighting = nullptr;
        RenderGraph::Resource SkyViewLUT = UINT32_MAX;
        RenderGraph::Resource TransmittanceLUT = UINT32_MAX;
        uint64_t FrameIndex = 0ull;
    };
    struct DDGICaptureDraw {
        const RHI::RHIMeshView* Mesh = nullptr;
        const RHI::RHISkinnedMeshView* SkinnedMesh = nullptr;
        uint32_t LODIndex = 0;
        uint32_t SubmeshIndex = 0;
        uint32_t SkinDrawCBOffset = 0;
        bool IsSkinned = false;
        glm::vec3 WorldBoundsCenter{ 0.0f };
        float WorldBoundsRadius = 0.0f;
        nri::Descriptor* MaterialCBV = nullptr;
        nri::DescriptorSet* MaterialSet = nullptr;
        std::array<float, 32> PushConstants{};
    };

    struct DDGICaptureFaceTarget {
        uint32_t ProbeSlot = 0;
        uint32_t FaceIndex = 0;
        uint32_t TileX = 0;
        uint32_t TileY = 0;
        glm::vec3 ProbeWorldPos{ 0.0f };
        float CaptureMaxDist = 0.0f;
        RHI::RHIBuffer* SceneCB = nullptr;
        RHI::RHIBuffer* SkyCB = nullptr;
    };

    struct DDGIPlan {
        bool Active = false;
        bool ResetSeed = false;
        bool NeedsClearPass = false;
        bool HasHistory = false;
        bool HasSkyboxDraw = false;
        uint64_t StateHash = 0;
        uint32_t ProbeCount = 0;
        uint32_t ProbesPerCascade = 0;
        uint32_t CascadeCount = 1;
        uint32_t RaysPerProbe = 128;
        uint32_t StartProbeCursor = 0;
        uint32_t UpdateCount = 0;
        uint32_t NextProbeCursor = 0;
        uint32_t NextCascadeCursor = 0;
        uint32_t PendingDirtyCount = 0;
        uint32_t ActiveProbeCount = 0;
        uint32_t RelocatedProbeCount = 0;
        uint32_t InactiveProbeCount = 0;
        uint32_t ReadbackSlotIndex = UINT32_MAX;
        uint64_t AtlasBytes = 0;
        DDGIBackendMode RequestedBackend = DDGIBackendMode::RasterCapture;
        DDGIBackendMode EffectiveBackend = DDGIBackendMode::RasterCapture;
        uint32_t CaptureCols = 0;
        uint32_t CaptureRows = 0;
        uint32_t CaptureWidth = 0;
        uint32_t CaptureHeight = 0;
        float CaptureNear = 0.05f;
        float CaptureFar = 100.0f;
        float ProbeMaxDistance = 0.0f;
        RHI::RHIDDGIAtlasExtent AtlasExtent{};
        DDGIContract::DDGIScrollStep ScrollStep{};
        std::array<uint32_t, DDGIContract::MaxCascades> NextCascadeCursors{};
        DDGIContract::DDGIShaderConstants Constants{};
        RHI::RHIBuffer* CaptureConstantsCB = nullptr;
        std::vector<DDGICaptureDraw> Draws;
        std::vector<DDGICaptureFaceTarget> Faces;
    };

    struct DDGIGraphBindingInputs {
        RHI::RHITexture* IrradianceAtlas = nullptr;
        RHI::RHITexture* DistanceAtlas = nullptr;
        RHI::RHIDescriptorPool* ForwardDescriptorPool = nullptr;
        nri::DescriptorSet* ForwardOcclusionSet = nullptr;
        nri::DescriptorSet* CaptureOcclusionSet = nullptr;
        nri::DescriptorSet* ForwardFogFallbackSet = nullptr;
        nri::Descriptor* DisabledFogCBV = nullptr;
        nri::DescriptorSet* DefaultMaterialSet = nullptr;
        nri::Descriptor* LightCBV = nullptr;
        nri::Descriptor* CascadeShadowCBV = nullptr;
        nri::Descriptor* LocalShadowCBV = nullptr;
        nri::Descriptor* ReflectionProbeCBV = nullptr;
        std::span<nri::Descriptor* const> ActiveProbePrefilterSRVs{};
        bool HasSkybox = false;
        nri::DescriptorSet* SkyboxDescriptorSet = nullptr;
        nri::Descriptor* DefaultInstanceCBV = nullptr;
        nri::DescriptorSet* SkinningPaletteSet = nullptr;
        nri::Descriptor* SkinDrawConstantsCBV = nullptr;
        nri::DescriptorSet* ClusteredLightFallbackSet = nullptr;
        nri::DescriptorSet* VSMFallbackSet = nullptr;
        nri::DescriptorSet* BindlessSpace9Set = nullptr;
    };

    struct DDGICaptureRecordInputs {
        nri::Pipeline* CapturePipeline = nullptr;
        nri::Pipeline* SkinnedCapturePipeline = nullptr;
        nri::Pipeline* SkyboxPipeline = nullptr;
        const RHI::RHIPipelineLayout* ForwardPipelineLayout = nullptr;
        const RHI::RHIPipelineLayout* SkyboxPipelineLayout = nullptr;
        RHI::RHIDescriptorPool* ForwardDescriptorPool = nullptr;
        nri::Descriptor* LightCBV = nullptr;
        nri::Descriptor* CascadeShadowCBV = nullptr;
        nri::Descriptor* LocalShadowCBV = nullptr;
        nri::Descriptor* ReflectionProbeCBV = nullptr;
        nri::Descriptor* DisabledFogCBV = nullptr;
        nri::DescriptorSet* CaptureOcclusionSet = nullptr;
        nri::DescriptorSet* ForwardFogFallbackSet = nullptr;
        nri::DescriptorSet* SkyboxDescriptorSet = nullptr;
        nri::Descriptor* DefaultInstanceCBV = nullptr;
        nri::DescriptorSet* SkinningPaletteSet = nullptr;
        nri::Descriptor* SkinDrawConstantsCBV = nullptr;
        nri::DescriptorSet* ClusteredLightFallbackSet = nullptr;
        nri::DescriptorSet* VSMFallbackSet = nullptr;
        nri::DescriptorSet* BindlessSpace9Set = nullptr;
    };

    struct DDGIFrameBinding {
        bool Enabled = false;
        const DDGIPlan* Plan = nullptr;
        RenderGraph::Resource CaptureColor{};
        RenderGraph::Resource CaptureDepth{};
        RenderGraph::Resource IrradAtlas{};
        RenderGraph::Resource DistAtlas{};
        RenderGraph::Resource ShadowAtlas{};
        RenderGraph::Resource LocalShadowAtlas{};
        bool HasCascadeAtlas = false;
        bool HasLocalAtlas = false;
        DDGIGraphBindingInputs GraphBindings{};
        DDGICaptureRecordInputs CaptureInputs{};
        DDGIRTInputs RTInputs{};
        uint32_t* DrawCount = nullptr;
        uint32_t* DispatchCount = nullptr;
        SceneFrameState* FrameState = nullptr;
    };

    class DDGIPass final : public IRenderPass {
    public:
        DDGIPass() = default;
        ~DDGIPass() override { Shutdown(); }

        DDGIPass(const DDGIPass&) = delete;
        DDGIPass& operator=(const DDGIPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool BeginFrame();

        bool IsInitialized() const {
            return m_Initialized && m_PipelineLayout.IsValid() &&
                   m_SeedPipeline != nullptr && m_IrradiancePipeline != nullptr &&
                   m_DistancePipeline != nullptr && m_RelocatePipeline != nullptr &&
                   m_ConstantRing.IsValid() && m_DisabledConstantBuffer.IsValid();
        }
        bool SupportsRayTracing() const;
        uint32_t GetRTRootSignatureDwords() const { return m_RTRootSignatureDwords; }
        bool EnsureScratchTargets();
        void ResetMemoryTelemetry();

        const RHI::RHITexture& GetCaptureColor() const { return m_CaptureColor; }
        const RHI::RHITexture& GetCaptureDepth() const { return m_CaptureDepth; }
        RHI::RHIBuffer& GetConstantBuffer() { return m_ConstantRing.GetActiveRef(); }
        const RHI::RHIBuffer& GetConstantBuffer() const { return m_ConstantRing.GetActiveRef(); }
        const RHI::RHIBuffer& GetDisabledConstantBuffer() const { return m_DisabledConstantBuffer; }

        const char* GetName() const override { return "DDGIPass"; }
        void SetFrameInputs(const DDGIFrameBinding& binding) { m_Frame = binding; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        bool BuildPlan(
            ViewContext& viewCtx,
            const RenderWorld& world,
            const DDGIHistoryFrame& previous,
            uint64_t stateHash,
            const GIFrame& giFrame,
            const RHI::RHISceneConstants& mainSceneConstants,
            const RHISkyboxConstants* skyboxBaseConstants,
            bool hasSkyboxDraw,
            RHI::RHIViewTargets* viewTargets,
            std::vector<DDGICaptureDraw>&& draws,
            DDGIPlan& outPlan);

        static void Declare(
            RenderGraph& graph,
            const DDGIPlan& plan,
            RenderGraph::Resource captureColor,
            RenderGraph::Resource captureDepth,
            RenderGraph::Resource irradAtlas,
            RenderGraph::Resource distAtlas,
            RenderGraph::Resource shadowAtlas,
            RenderGraph::Resource localShadowAtlas,
            bool hasCascadeAtlas,
            bool hasLocalAtlas);

        bool PrepareGraphBindings(
            RenderGraph& graph,
            const DDGIPlan& plan,
            const DDGIGraphBindingInputs& inputs);

        bool RecordSeedIfNeeded(
            RHI::RHICommandBuffer& commands,
            const DDGIPlan& plan,
            PassRecorder& recorder,
            uint32_t& outDispatchCount);

        bool RecordCapture(
            RHI::RHICommandBuffer& commands,
            const DDGIPlan& plan,
            const DDGICaptureRecordInputs& inputs,
            PassRecorder& recorder,
            uint32_t& outDrawCount);

        bool RecordUpdate(
            RHI::RHICommandBuffer& commands,
            const DDGIPlan& plan,
            PassRecorder& recorder,
            uint32_t& outDispatchCount);
        bool DispatchRTDDGIUpdate(const DDGIPlan& plan, std::string* outFallbackReason = nullptr) const;
        void StampCompletion(RHI::RHICompletionToken token);

    private:
        struct ViewDirtyState {
            uint64_t ViewTargetsKey = 0;
            uint64_t StateHash = 0;
            uint32_t ProbeCount = 0;
            std::vector<uint32_t> DirtyQueue;
            size_t DirtyHead = 0;
            std::vector<uint8_t> DirtyFlags;
            std::vector<glm::vec4> ProbeRelocationCache;
            uint32_t ActiveProbeCount = 0;
            uint32_t RelocatedProbeCount = 0;
            uint32_t InactiveProbeCount = 0;
        };

        struct RelocationReadbackSlot {
            RHI::RHIBuffer Buffer;
            RHI::RHICompletionToken Token{};
            uint64_t ViewTargetsKey = 0;
            uint64_t StateHash = 0;
            uint32_t ProbeCount = 0;
            uint32_t Count = 0;
            std::array<uint32_t, DDGIContract::HardMaxProbesPerFrame> ProbeIndices{};
            std::array<uint8_t, DDGIContract::HardMaxProbesPerFrame> CascadeIndices{};
            bool Pending = false;
        };

        ViewDirtyState& AcquireViewDirtyState(uint64_t viewTargetsKey, uint64_t stateHash, uint32_t totalProbes, bool resetSeed);
        void EnqueuePerimeterDirtyProbes(
            ViewDirtyState& state,
            const glm::ivec3& dims,
            uint32_t probesPerCascade,
            uint32_t cascadeCount,
            const DDGIContract::DDGIScrollStep& scrollStep);
        void PollCompletedRelocationReadbacks();
        static void RecomputeProbeStateCounts(ViewDirtyState& state);
        void UpdateMemoryTelemetry(uint64_t bytes);
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayout();
        bool CreatePipelines();
        bool EnsureDescriptorSets(nri::Descriptor* irradUAV, nri::Descriptor* distUAV, nri::Descriptor* neutralSRV);
        bool InitRTResources(const RHI::RHIDevice& device);
        bool EnsureRTRayPayloadBuffer();
        void ShutdownRTResources();
        bool BeginRTFrame();
        void StampRTCompletion(RHI::RHICompletionToken token);
        void DeclareRT(RenderGraph& graph, const DDGIPlan& plan, RenderGraph::Resource irradAtlas, RenderGraph::Resource distAtlas);
        bool PrepareRTBindings(RenderGraph& graph, const DDGIPlan& plan, const DDGIGraphBindingInputs& graphInputs, const DDGIRTInputs& rtInputs);
        bool RecordRTTrace(const DDGIPlan& plan, PassRecorder& recorder, uint32_t& outDispatchCount);
        bool RecordRTUpdate(const DDGIPlan& plan, PassRecorder& recorder, uint32_t& outDispatchCount);

        RHI::RHIPipelineLayout m_PipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_SeedPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_IrradiancePipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_DistancePipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_RelocatePipeline;
        RHI::RHITexture m_CaptureColor;
        RHI::RHITexture m_CaptureDepth;
        RHI::RHIBuffer m_RelocationFeedbackGPU;
        std::array<RelocationReadbackSlot, 3> m_RelocationReadbackRing;
        uint32_t m_LastRecordedReadbackSlot = UINT32_MAX;
        uint32_t m_MemoryTelemetryDomainId = UINT32_MAX;
        RHI::RHIBufferRing m_ConstantRing;
        RHI::RHIBuffer m_DisabledConstantBuffer;
        RHI::RHIShaderBytecode m_SeedShader;
        RHI::RHIShaderBytecode m_UpdateIrradianceShader;
        RHI::RHIShaderBytecode m_UpdateDistanceShader;
        RHI::RHIShaderBytecode m_RelocateShader;
        RHI::RHISampler m_Sampler;
        RHI::RHIDescriptorRing m_DescriptorRing;
        bool m_Initialized = false;

        std::array<std::string, DDGIContract::HardMaxProbesPerFrame * DDGIContract::FacesPerProbe> m_CaptureSceneNames;
        std::array<std::string, DDGIContract::HardMaxProbesPerFrame * DDGIContract::FacesPerProbe> m_CaptureSkyNames;
        std::array<ViewDirtyState, 4> m_ViewDirtyStates;
        std::optional<DDGIFrameBinding> m_Frame;
        PassRecorder m_Recorder;

        bool m_RTSupported = false;
        uint32_t m_RTRootSignatureDwords = 0u;
        RHI::BindlessTierBudget m_RTSpace9Budget{};
        RHI::RHIShaderBytecode m_RTTraceShader;
        RHI::RHIShaderBytecode m_RTIrradianceShader;
        RHI::RHIShaderBytecode m_RTDistanceShader;
        RHI::RHIShaderBytecode m_RTRelocateShader;
        RHI::RHIPipelineLayout m_RTTraceLayout;
        RHI::RHIPipelineLayout m_RTUpdateLayout;
        nri::Pipeline* m_RTTracePipeline = nullptr;
        nri::Pipeline* m_RTIrradiancePipeline = nullptr;
        nri::Pipeline* m_RTDistancePipeline = nullptr;
        nri::Pipeline* m_RTRelocatePipeline = nullptr;
        RHI::RHIBuffer m_RTRayPayloadBuffer;
        RHI::RHIBufferRing m_RTTraceConstRing;
        RHI::RHIDescriptorRing m_RTDescriptorRing;
    };
}
