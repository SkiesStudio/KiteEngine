#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {
    class MaterialTextureCache;
    class ViewContext;
    struct CustomReadyGeneration;
    enum class ShaderSamplerPolicy : uint8_t;
}

namespace Kite::Passes {
    struct SceneFrameState;

    struct VFXShaderReflectionAudit {
        bool Valid = false;
        uint32_t RootConstantCount = 0;
        uint32_t RootDescriptorCount = 0;
        uint32_t DescriptorSetCount = 0;
        uint32_t TotalRootSignatureDwords = 0;
        bool HasSpace7Particles = false;
        bool HasSpace7DrawIndices = false;
        bool HasSpace7RibbonNodes = false;
        bool HasSpace7EmitterHeaders = false;
        std::string Error;
    };

    struct VFXPreparedDrawItem {
        uint32_t BatchIndex = 0;
        uint32_t ParticleCount = 0;
        uint32_t RibbonIndexCount = 0;
        uint32_t RibbonIndexOffset = 0;
        uint32_t DrawCBOffsetBytes = 0;
        uint32_t VelocityMatSliceOffset = 0;
        VFXGeometryMode GeometryMode = VFXGeometryMode::Billboard;
        VFXBlendMode BlendMode = VFXBlendMode::AlphaBlend;
        CullMode Cull = CullMode::None;
        int32_t SortLayer = 0;
        bool PreTransparent = false;
        bool IsOpaqueOrCutoutMesh = false;
        bool CastShadows = false;
        std::shared_ptr<const RHI::RHIMeshView> MeshView;
        nri::DescriptorSet* MaterialSet = nullptr;
        nri::Descriptor* TextureSRV = nullptr;
        nri::Descriptor* NormalSRV = nullptr;
        nri::Descriptor* FlowMapSRV = nullptr;
        bool UseMaterialGraph = false;
        uint32_t GraphDrawIndex = UINT32_MAX;
        bool IsGpuIndirect = false;
        VFXRenderResolution RenderResolution = VFXRenderResolution::Full;
        uint64_t GpuPoolKey = 0ull;
        const RHI::RHIBuffer* GpuParticlesBuffer = nullptr;
        const RHI::RHIBuffer* GpuAliveIndicesBuffer = nullptr;
        const RHI::RHIBuffer* GpuRibbonNodesBuffer = nullptr;
        const RHI::RHIBuffer* GpuRibbonIndicesBuffer = nullptr;
        const RHI::RHIBuffer* GpuIndirectArgsBuffer = nullptr;
        nri::DescriptorSet* GpuSpace7Set = nullptr;
    };

    struct VFXStageBinding {
        bool Enabled = false;
        bool PreTransparent = false;
        bool CopyDepth = false;
        bool UseSoftDepth = false;
        bool UseFog = false;
        bool HasHalfRes = false;
        bool HasQuarterRes = false;
        uint8_t SampleCount = 1;
        uint32_t Width = 0;
        uint32_t Height = 0;
        ViewPixelRect ViewportPixelRect{};
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        RenderGraph::Resource SceneColor{};
        RenderGraph::Resource SceneDepth{};
        RenderGraph::Resource SoftDepth{};
        RenderGraph::Resource FogIntegrated{};
        RenderGraph::Resource FogResolved{};
        RenderGraph::Resource DDGIOutput{};
        RenderGraph::Resource DDGIDistanceOutput{};
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        nri::Texture* SceneDepthTexture = nullptr;
        RHI::RHITexture* SoftDepthTexture = nullptr;
        SceneFrameState* FrameState = nullptr;
        uint32_t* DrawCallCount = nullptr;
    };

    class VFXTranslucentPass {
    public:
        class StagePass final : public IRenderPass {
        public:
            StagePass(VFXTranslucentPass& owner, bool preTransparent)
                : m_Owner(&owner), m_PreTransparent(preTransparent) {}

            const char* GetName() const override {
                return m_PreTransparent ? "VFXTranslucentPre" : "VFXTranslucent";
            }
            void SetFrameInputs(const VFXStageBinding& binding) { m_Binding = binding; }
            void ClearFrameInputs() { m_Binding.reset(); }

            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            VFXTranslucentPass* m_Owner = nullptr;
            bool m_PreTransparent = false;
            bool m_ActiveHalfRes = false;
            bool m_ActiveQuarterRes = false;
            std::optional<VFXStageBinding> m_Binding;
            PassRecorder m_Recorder;
        };

        VFXTranslucentPass() = default;
        ~VFXTranslucentPass() { Shutdown(); }

        VFXTranslucentPass(const VFXTranslucentPass&) = delete;
        VFXTranslucentPass& operator=(const VFXTranslucentPass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const { return m_Initialized; }

        bool BeginFrame();
        void ResetViewPreparation() {
            m_PreparedThisView = false;
            m_PreparedGeometryThisView = false;
            m_PreparedDraws.clear();
        }
        void StampCompletion(RHI::RHICompletionToken token);

        StagePass& PreTransparentStage() { return m_PreTransparentStage; }
        StagePass& PostTransparentStage() { return m_PostTransparentStage; }

        const VFXShaderReflectionAudit& GetReflectionAudit() const { return m_ReflectionAudit; }
        const RHI::RHIPipelineLayout& GetPipelineLayout() const { return m_PipelineLayout; }

        // Pack & upload shared space7 buffers, DrawCBVs, Ribbon buffers, and Graph draws once per view
        bool PrepareSharedGeometryAndDraws(SceneFrameState& fs,
                                           bool useSoftDepth,
                                           bool useFog,
                                           RHI::RHITexture* softDepthTex,
                                           uint32_t width,
                                           uint32_t height,
                                           ViewContext& viewCtx,
                                           std::string& outError);

        // Prepare shared space7 buffers, DrawCBVs, and descriptor sets once per view
        bool PrepareViewData(RenderGraph& graph,
                             SceneFrameState& fs,
                             const char* targetPassName,
                             bool preTransparentStage,
                             bool useSoftDepth,
                             bool useFog,
                             RHI::RHITexture* softDepthTex,
                             uint32_t width,
                             uint32_t height,
                             ViewContext& viewCtx,
                             std::string& outError,
                             bool hasHalfRes = false,
                             bool hasQuarterRes = false);

        bool HasOpaqueMeshDraws() const;

        bool DeclareOpaqueMeshReads(RenderGraph& graph,
                                    const char* passName,
                                    const SceneFrameState& fs,
                                    bool includeGraphDraws,
                                    bool forVelocity = false) const;

        bool RecordOpaqueMeshDraws(RHI::RHICommandBuffer& commands,
                                   PassRecorder& recorder,
                                   SceneFrameState& fs,
                                   nri::Format colorFormat,
                                   nri::Format depthFormat,
                                   uint8_t sampleCount,
                                   bool reflectionTerms,
                                   bool sssTerms,
                                   bool reverseWinding,
                                   uint32_t& drawCallCount,
                                   bool depthEqual = false);

        bool RecordOpaqueMeshReceiverPrepDraws(RHI::RHICommandBuffer& commands,
                                               PassRecorder& recorder,
                                               SceneFrameState& fs,
                                               nri::Format depthFormat,
                                               uint8_t sampleCount,
                                               bool reverseWinding,
                                               uint32_t& drawCallCount);

        bool RecordOpaqueMeshNormalDraws(RHI::RHICommandBuffer& commands,
                                         PassRecorder& recorder,
                                         SceneFrameState& fs,
                                         nri::Format normalFormat,
                                         nri::Format depthFormat,
                                         uint8_t sampleCount,
                                         bool useGTAO,
                                         bool reverseWinding,
                                         uint32_t& drawCallCount);

        bool RecordOpaqueMeshVelocityDraws(RHI::RHICommandBuffer& commands,
                                           PassRecorder& recorder,
                                           SceneFrameState& fs,
                                           nri::Descriptor* velocitySceneCBV,
                                           nri::Format depthFormat,
                                           bool reverseWinding,
                                           uint32_t& drawCallCount);

        bool DeclareReactiveReads(RenderGraph& graph,
                                  const char* passName,
                                  const SceneFrameState& fs) const;

        bool RecordReactiveDraws(RHI::RHICommandBuffer& commands,
                                 PassRecorder& recorder,
                                 SceneFrameState& fs,
                                 nri::Format depthFormat,
                                 uint8_t sampleCount,
                                 uint32_t& drawCallCount);

        nri::Pipeline* GetOrCreatePipeline(VFXBlendMode blendMode,
                                           nri::Format colorFormat,
                                           nri::Format depthFormat,
                                           uint8_t sampleCount,
                                           bool reactivePass = false,
                                           VFXGeometryMode geometryMode = VFXGeometryMode::Billboard,
                                           bool normalPass = false,
                                           CullMode cull = CullMode::None,
                                           bool depthWrite = false,
                                           bool reflectionTerms = false,
                                           bool sssTerms = false,
                                           bool reverseWinding = false,
                                           bool receiverPrepPass = false,
                                           bool depthEqual = false,
                                           bool offscreenAccum = false);

        nri::Pipeline* GetOrCreateVelocityMeshPipeline(nri::Format depthFormat,
                                                       CullMode cull = CullMode::None,
                                                       bool reverseWinding = false);

        uint32_t GetLastDrawCallCount() const { return m_LastDrawCallCount; }
        uint32_t GetLastRenderedParticleCount() const { return m_LastRenderedParticleCount; }
        uint32_t GetLastOffscreenDrawCount() const { return m_LastOffscreenDrawCount; }
        uint32_t GetLastFullResDrawCount() const { return m_LastFullResDrawCount; }

    private:
        struct alignas(256) VFXOffscreenCompositeConstants {
            glm::mat4 Projection{1.0f};
            glm::vec4 FullExtentAndInv{1.0f};
            glm::vec4 OffExtentAndInv{1.0f};
            glm::vec4 BilateralParams{2.0f, 1.0f, 0.0f, 0.0f};
            uint32_t  Padding[36]{};
        };
        static_assert(sizeof(VFXOffscreenCompositeConstants) == 256, "VFXOffscreenCompositeConstants must be 256 bytes");

        struct OffscreenTierTargets {
            RHI::RHITexture ColorTex;
            RHI::RHITexture LinearDepthTex;
            RHI::RHITexture DepthTex;
            uint32_t Width = 0u;
            uint32_t Height = 0u;
        };
        struct VFXGraphDrawResources {
            std::shared_ptr<const CustomReadyGeneration> Generation;
            nri::Pipeline* Pipeline = nullptr;
            RHI::RHIResourceLease PipelineLease;
            nri::Pipeline* ReactivePipeline = nullptr;
            RHI::RHIResourceLease ReactivePipelineLease;
            nri::Pipeline* NormalPipeline = nullptr;
            RHI::RHIResourceLease NormalPipelineLease;
            const RHI::RHIPipelineLayout* Layout = nullptr;
            std::vector<RHI::RHIBuffer> ConstantBuffers;
            std::vector<std::shared_ptr<const RHI::RHITexture>> Textures;
            std::vector<nri::DescriptorSet*> Sets;
        };

        struct FrameSlot {
            RHI::RHIBuffer ParticlesBuffer;
            RHI::RHIBuffer IndicesBuffer;
            RHI::RHIBuffer HeadersBuffer;
            RHI::RHIBuffer CustomDataBuffer;
            RHI::RHIBuffer DrawCBVBuffer;
            RHI::RHIBuffer RibbonNodesBuffer;
            RHI::RHIBuffer RibbonIndexBuffer;
            RHI::RHIBuffer VelocityMatBuffer;
            RHI::RHIBuffer OffscreenCBVBuffer;
            RHI::RHIDescriptorPool DescriptorPool;
            RHI::RHIDescriptorPool GraphDescriptorPool;
            RHI::RHIDescriptorPool OffscreenDescPool;
            nri::DescriptorSet* Space2Set = nullptr;
            nri::DescriptorSet* Space3Set = nullptr;
            nri::DescriptorSet* Space5Set = nullptr;
            nri::DescriptorSet* Space7Set = nullptr;
            nri::DescriptorSet* VelocitySpace2Set = nullptr;
            std::array<nri::DescriptorSet*, 4> OffscreenDSSets{};
            std::array<nri::DescriptorSet*, 4> OffscreenCompSets{};
            std::array<RHI::RHIResourceHandle, 4> BoundSpace3SRVs{};
            uint64_t TrackedGpuBytes = 0ull;
            std::vector<nri::DescriptorSet*> Space1Sets;
            std::vector<nri::DescriptorSet*> GpuSpace7Sets;
            std::vector<VFXGraphDrawResources> GraphDraws;
            std::vector<std::shared_ptr<const RHI::RHIMeshView>> RetainedMeshes;
            uint32_t ParticleCapacity = 0;
            uint32_t IndexCapacity = 0;
            uint32_t HeaderCapacity = 0;
            uint32_t CustomDataCapacity = 0;
            uint32_t DrawSliceCapacity = 0;
            uint32_t RibbonNodeCapacity = 0;
            uint32_t RibbonIndexCapacity = 0;
            uint32_t VelocityMatSliceCapacity = 0;
            RHI::RHICompletionToken LastUsedToken{};
            bool NeedsCompletionStamp = false;
        };

        bool CompileShaders(RHI::RHIDevice& device);
        bool CreatePipelineLayout();
        bool CreateSharedResources(RHI::RHIDevice& device);
        bool InitSlot(size_t idx);
        bool IsSlotBusy(RHI::RHIDevice& device, const FrameSlot& slot) const;
        bool EnsureSlotParticleCapacity(FrameSlot& slot, uint32_t requiredCount, bool& outAllocFailed);
        bool EnsureSlotIndexCapacity(FrameSlot& slot, uint32_t requiredCount);
        bool EnsureSlotHeaderCapacity(FrameSlot& slot, uint32_t requiredCount);
        bool EnsureSlotCustomDataCapacity(FrameSlot& slot, uint32_t requiredCount);
        bool EnsureSlotDrawCBCapacity(FrameSlot& slot, uint32_t requiredSlices);
        bool EnsureSlotRibbonNodeCapacity(FrameSlot& slot, uint32_t requiredNodes);
        bool EnsureSlotRibbonIndexCapacity(FrameSlot& slot, uint32_t requiredIndices);
        bool EnsureSlotVelocityMatCapacity(FrameSlot& slot, uint32_t requiredSlices);
        bool RefreshSpace7Set(FrameSlot& slot);
        bool UpdateSpace3Set(FrameSlot& slot, const SceneFrameState& fs);
        bool DeclareSpace3Reads(RenderGraph& graph,
                                const char* passName,
                                const SceneFrameState& fs,
                                const FrameSlot& activeSlot) const;
        bool EnsureOffscreenTierTargets(VFXRenderResolution res, uint32_t fullW, uint32_t fullH);
        nri::Pipeline* GetOrCreateOffscreenDepthDownsamplePipeline();
        nri::Pipeline* GetOrCreateOffscreenCompositePipeline(nri::Format colorFormat);
        void UpdateSlotTelemetry(FrameSlot& slot);

        RHI::RHIDevice* m_Device = nullptr;
        bool m_Initialized = false;

        RHI::RHIShaderBytecode m_VertexShader;
        RHI::RHIShaderBytecode m_RibbonVertexShader;
        RHI::RHIShaderBytecode m_MeshVertexShader;
        RHI::RHIShaderBytecode m_PixelShader;
        RHI::RHIShaderBytecode m_ReactivePixelShader;
        RHI::RHIShaderBytecode m_NormalPixelShader;
        RHI::RHIShaderBytecode m_ReceiverPrepPixelShader;
        RHI::RHIShaderBytecode m_VelocityMeshVertexShader;
        RHI::RHIShaderBytecode m_VelocityMeshPixelShader;
        RHI::RHIShaderBytecode m_OffscreenFullscreenVS;
        RHI::RHIShaderBytecode m_OffscreenDepthDownsamplePS;
        RHI::RHIShaderBytecode m_OffscreenBilateralCompositePS;
        VFXShaderReflectionAudit m_ReflectionAudit{};
        RHI::RHIPipelineLayout m_PipelineLayout;
        RHI::RHIPipelineLayout m_VelocityParticlePipelineLayout;
        RHI::RHIPipelineLayout m_OffscreenLayout;
        std::array<OffscreenTierTargets, 2> m_OffscreenTargets{};

        RHI::RHIBuffer m_QuadIndexBuffer;
        RHI::RHIBuffer m_DummyRibbonBuffer;
        RHI::RHIBuffer m_DummyCustomDataBuffer;
        RHI::RHIBuffer m_DummyClusterHeaderBuffer;
        RHI::RHIBuffer m_DummyClusterGridBuffer;
        RHI::RHIBuffer m_DummyClusterIndicesBuffer;
        RHI::RHIBuffer m_DummyClusterLightsBuffer;
        RHI::RHIBuffer m_DisabledFogCBV;
        RHI::RHIBuffer m_DisabledDDGICBV;
        RHI::RHIBuffer m_DisabledProbeCBV;
        RHI::RHITexture m_DummyDecalHashTexture;
        RHI::RHISampler m_GraphDefaultSampler;
        RHI::RHISampler m_GraphShadowSampler;
        std::unordered_map<ShaderSamplerPolicy, RHI::RHISampler> m_GraphPolicySamplers;

        std::vector<FrameSlot> m_Slots;
        size_t m_ActiveSlot = 0;
        bool m_PreparedThisView = false;
        bool m_PreparedGeometryThisView = false;

        std::vector<VFXRenderParticle> m_ScratchParticles;
        std::vector<VFXRibbonNode> m_ScratchRibbonNodes;
        std::vector<uint32_t> m_ScratchRibbonIndices;
        std::vector<uint32_t> m_ScratchSortedIndices;
        std::vector<uint32_t> m_ScratchBatchOrder;
        std::vector<Kite::VFXSortKey> m_ScratchSortKeys;
        std::vector<VFXEmitterHeader> m_ScratchHeaders;
        std::vector<glm::vec4> m_ScratchCustomData;
        std::vector<uint8_t> m_ScratchDrawCBBytes;
        std::vector<uint8_t> m_ScratchVelocityMatBytes;

        std::vector<VFXPreparedDrawItem> m_PreparedDraws;

        StagePass m_PreTransparentStage{*this, true};
        StagePass m_PostTransparentStage{*this, false};

        uint32_t m_LastDrawCallCount = 0;
        uint32_t m_LastRenderedParticleCount = 0;
        uint32_t m_LastOffscreenDrawCount = 0;
        uint32_t m_LastFullResDrawCount = 0;
    };

} // namespace Kite::Passes
