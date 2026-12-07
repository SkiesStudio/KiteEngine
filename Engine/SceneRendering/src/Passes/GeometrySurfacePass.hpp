#pragma once

#include "PassShaderUtils.hpp"
#include "SceneDrawListBuilder.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/TemporalService.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/mat4x4.hpp>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Kite::Passes {
    struct SceneFrameState;
    class VFXTranslucentPass;
    enum class GeometrySurfaceMode : uint8_t {
        SurfaceNormals = 0,
        MotionVectors,
        MotionVectorsVisComposite,
        ReactiveMask
    };

    struct SurfaceNormalRecordInputs {
        const SceneDrawList* DrawList = nullptr;
        const SceneDrawListBuilder* Builder = nullptr;
        const RHI::RHITexture* OpaqueSceneNormal = nullptr;
        const RHI::RHITexture* OpaqueSceneDepth = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint8_t SampleCount = 1;
        uint32_t Width = 0;
        uint32_t Height = 0;
        bool UseGTAO = false;
        bool ReverseWinding = false;
        const char* PassName = "SurfaceNormal";
        bool RenderParticles = false;
        VFXTranslucentPass* VFXPass = nullptr;
        SceneFrameState* FrameState = nullptr;
        RHI::RHIDescriptorPool* ForwardDescriptorPool = nullptr;
        nri::DescriptorSet* DefaultDescriptorSet = nullptr;
        nri::Descriptor* SceneConstantCBV = nullptr;
        nri::Descriptor* DefaultInstanceCBV = nullptr;
        nri::DescriptorSet* SkinningPaletteSet = nullptr;
        nri::Descriptor* SkinDrawConstantsCBV = nullptr;
        uint32_t& DrawCallCount;
        bool SkipVisibilityBufferItems = false;
        bool PreserveExistingNormal = false;
        nri::DescriptorSet* ForwardOcclusionSet = nullptr;
    };

    struct MotionVectorsRecordInputs {
        const SceneDrawList* DrawList = nullptr;
        const SceneDrawListBuilder* Builder = nullptr;
        const RHI::RHITexture* VelocityTexture = nullptr;
        const RHI::RHITexture* MotionPreviousDepth = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint32_t Width = 0;
        uint32_t Height = 0;
        bool ReverseWinding = false;
        bool RenderParticles = false;
        VFXTranslucentPass* VFXPass = nullptr;
        SceneFrameState* FrameState = nullptr;
        const glm::mat4& ViewProjectionZO;
        const glm::mat4& UnjitteredViewProjectionZO;
        const TemporalHistorySelection& TemporalSelection;
        RHI::RHIDescriptorPool* ForwardDescriptorPool = nullptr;
        nri::DescriptorSet* DefaultDescriptorSet = nullptr;
        nri::DescriptorSet* SkinningPaletteSet = nullptr;
        nri::Descriptor* SkinDrawConstantsCBV = nullptr;
        uint32_t& DrawCallCount;
        nri::DescriptorSet* PreparedVelocitySpace2Set = nullptr;
        bool EnableDecalCorrespondenceCheck = false;
        bool SkipVisibilityBufferItems = false;
    };

    struct ReactiveMaskRecordInputs {
        const SceneDrawList* DrawList = nullptr;
        const SceneDrawListBuilder* Builder = nullptr;
        const RHI::RHITexture* ReactiveTexture = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint8_t SampleCount = 1;
        uint32_t Width = 0;
        uint32_t Height = 0;
        bool ReverseWinding = false;
        bool RenderParticles = false;
        VFXTranslucentPass* VFXPass = nullptr;
        SceneFrameState* FrameState = nullptr;
        const glm::mat4& ViewProjectionZO;
        const glm::mat4& UnjitteredViewProjectionZO;
        RHI::RHIDescriptorPool* ForwardDescriptorPool = nullptr;
        nri::DescriptorSet* DefaultDescriptorSet = nullptr;
        nri::DescriptorSet* SkinningPaletteSet = nullptr;
        nri::Descriptor* SkinDrawConstantsCBV = nullptr;
        uint32_t& DrawCallCount;
        nri::DescriptorSet* PreparedVelocitySpace2Set = nullptr;
        bool EnableDecalCorrespondenceCheck = false;
        bool SkipVisibilityBufferItems = false;
    };

    struct GeometrySurfaceFrameBinding {
        GeometrySurfaceMode Mode = GeometrySurfaceMode::SurfaceNormals;
        bool Enabled = false;
        const char* SurfaceNormalPassName = "SurfaceNormal";
        RenderGraph::Resource SceneDepth{};
        RenderGraph::Resource TargetDepth{};
        RenderGraph::Resource SurfaceNormal{};
        RenderGraph::Resource Velocity{};
        RenderGraph::Resource MotionPreviousDepth{};
        RenderGraph::Resource Reactive{};
        bool ClearDepth = false;
        const SceneDrawList* DrawList = nullptr;
        const SceneDrawListBuilder* Builder = nullptr;
        const RHI::RHITexture* OpaqueSceneNormal = nullptr;
        const RHI::RHITexture* OpaqueSceneDepth = nullptr;
        const RHI::RHITexture* VelocityTexture = nullptr;
        const RHI::RHITexture* MotionPreviousDepthTexture = nullptr;
        const RHI::RHITexture* ReactiveTexture = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint8_t SampleCount = 1;
        uint32_t Width = 0;
        uint32_t Height = 0;
        bool UseGTAO = false;
        bool ReverseWinding = false;
        bool RenderParticles = false;
        VFXTranslucentPass* VFXPass = nullptr;
        glm::mat4 ViewProjectionZO{ 1.0f };
        glm::mat4 UnjitteredViewProjectionZO{ 1.0f };
        TemporalHistorySelection TemporalSelection{};
        RHI::RHIDescriptorPool* ForwardDescriptorPool = nullptr;
        nri::DescriptorSet* DefaultDescriptorSet = nullptr;
        nri::Descriptor* SceneConstantCBV = nullptr;
        nri::Descriptor* DefaultInstanceCBV = nullptr;
        uint32_t* DrawCallCount = nullptr;
        SceneFrameState* FrameState = nullptr;
        nri::DescriptorSet* SkinningPaletteSet = nullptr;
        nri::Descriptor* SkinDrawConstantsCBV = nullptr;
        const RHI::RHITexture* CurrDecalCorrespondenceHash = nullptr;
        const RHI::RHITexture* PrevDecalCorrespondenceHash = nullptr;
        nri::DescriptorSet* PreparedVelocitySpace2Set = nullptr;
        bool SkipVisibilityBufferItems = false;
        bool PreserveExistingNormal = false;
        bool CopyReceiverNormal = false;
        RenderGraph::Resource VisReceiverNormal = UINT32_MAX;
        const RHI::RHITexture* VisReceiverNormalTex = nullptr;
        RenderGraph::Resource VisReceiverMotionValidity = UINT32_MAX;
        const RHI::RHITexture* VisReceiverMotionValidityTex = nullptr;
        nri::DescriptorSet* PreparedVisMotionCompositeSet = nullptr;
        nri::DescriptorSet* ForwardOcclusionSet = nullptr;
        RenderGraph::Resource CurrDecalHashRes = UINT32_MAX;
        RenderGraph::Resource PrevDecalHashRes = UINT32_MAX;
        bool EnableDecalCorrespondenceCheck = false;
    };

    class GeometrySurfacePass final : public IRenderPass {
    public:
        class StagePass final : public IRenderPass {
        public:
            StagePass(GeometrySurfacePass& owner, GeometrySurfaceMode mode)
                : m_Owner(&owner), m_Mode(mode) {}
            const char* GetName() const override {
                switch (m_Mode) {
                    case GeometrySurfaceMode::SurfaceNormals: return "SurfaceNormals";
                    case GeometrySurfaceMode::MotionVectors: return "MotionVectors";
                    case GeometrySurfaceMode::MotionVectorsVisComposite: return "MotionVectorsVisComposite";
                    case GeometrySurfaceMode::ReactiveMask: return "ReactiveMask";
                }
                return "GeometrySurfaceStage";
            }
            void SetFrameInputs(const GeometrySurfaceFrameBinding& binding) { m_Binding = binding; }
            void ClearFrameInputs() { m_Binding.reset(); }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            GeometrySurfacePass* m_Owner = nullptr;
            GeometrySurfaceMode m_Mode = GeometrySurfaceMode::SurfaceNormals;
            std::optional<GeometrySurfaceFrameBinding> m_Binding;
            PassRecorder m_Recorder;
        };

        GeometrySurfacePass() = default;
        ~GeometrySurfacePass() override { Shutdown(); }

        GeometrySurfacePass(const GeometrySurfacePass&) = delete;
        GeometrySurfacePass& operator=(const GeometrySurfacePass&) = delete;

        StagePass& SurfaceNormalStage() { return m_SurfaceNormalStage; }
        StagePass& MotionVectorsStage() { return m_MotionVectorsStage; }
        StagePass& MotionVectorsVisCompositeStage() { return m_MotionVectorsVisCompositeStage; }
        StagePass& ReactiveMaskStage() { return m_ReactiveMaskStage; }

        bool Init(const RHI::RHIDevice& device,
                  const RHI::RHIPipelineLayout& forwardPipelineLayout,
                  const RHI::RHIShaderBytecode& forwardVertexShader,
                  const RHI::RHIShaderBytecode& forwardSkinnedVertexShader);
        void Shutdown();

        bool IsInitialized() const {
            return m_Initialized && m_SurfaceNormalPixelShader.IsValid() &&
                   m_VelocityBgPipeline != nullptr &&
                   m_VelocityBgPipelineLayout.IsValid() &&
                   m_VelocityMeshPipelineLayout.IsValid() &&
                   m_DefaultVelocityMaterialBuffer.IsValid() &&
                   m_DefaultReactiveMaterialBuffer.IsValid();
        }

        const char* GetName() const override { return "GeometrySurfacePass"; }
        void SetFrameInputs(const GeometrySurfaceFrameBinding& binding) { m_Frame = binding; }

        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        nri::Pipeline* GetOrCreateSurfaceNormalPipeline(nri::Format colorFormat, nri::Format depthFormat,
                                                        bool preLighting = false, CullMode cull = CullMode::None,
                                                        bool reverseWinding = false, bool skinned = false);
        nri::Pipeline* GetOrCreateVelocityMeshPipeline(nri::Format depthFormat, CullMode cull, bool reverseWinding, bool skinned = false);
        nri::Pipeline* GetOrCreateReactiveMeshPipeline(nri::Format depthFormat, CullMode cull, bool reverseWinding, bool skinned = false);

        static void DeclareSurfaceNormal(RenderGraph& graph,
                                         const char* passName,
                                         RenderGraph::Resource depthRes,
                                         RenderGraph::Resource normalRes,
                                         bool clearDepth,
                                         bool preserveNormal = false,
                                         RenderGraph::Resource decalDBufferBaseColor = UINT32_MAX,
                                         RenderGraph::Resource decalDBufferNormal = UINT32_MAX,
                                         RenderGraph::Resource decalDBufferRoughMetal = UINT32_MAX);
        bool PrepareSurfaceNormal(RenderGraph& graph,
                                  const RHI::RHIDevice& device,
                                  const char* passName,
                                  const SceneDrawList& drawList,
                                  const SceneDrawListBuilder& builder,
                                  nri::DescriptorSet* defaultDescriptorSet,
                                  nri::Descriptor* sceneConstantCBV,
                                  nri::Descriptor* defaultInstanceCBV,
                                  nri::DescriptorSet* skinningPaletteSet = nullptr,
                                  nri::Descriptor* skinDrawConstantsCBV = nullptr,
                                  bool skipVisibilityBufferItems = false,
                                  nri::DescriptorSet* forwardOcclusionSet = nullptr,
                                  bool preLighting = false) const;
        bool RecordSurfaceNormal(RHI::RHICommandBuffer& commands,
                                 ViewContext& viewCtx,
                                 const SurfaceNormalRecordInputs& inputs,
                                 PassRecorder& recorder);

        static void DeclareMotionVectors(RenderGraph& graph,
                                         RenderGraph::Resource sceneDepth,
                                         RenderGraph::Resource velocityTarget,
                                         RenderGraph::Resource motionPreviousDepth,
                                         RenderGraph::Resource currDecalHash = UINT32_MAX,
                                         RenderGraph::Resource prevDecalHash = UINT32_MAX);
        bool PrepareMotionVectors(RenderGraph& graph,
                                  const RHI::RHIDevice& device,
                                  ViewContext& viewCtx,
                                  const SceneDrawList& drawList,
                                  const SceneDrawListBuilder& builder,
                                  nri::DescriptorSet* defaultDescriptorSet,
                                  RHI::RHIBuffer*& outPassUniform,
                                  nri::DescriptorSet* skinningPaletteSet = nullptr,
                                  nri::Descriptor* skinDrawConstantsCBV = nullptr,
                                  bool skipVisibilityBufferItems = false) const;
        bool RecordMotionVectors(RHI::RHICommandBuffer& commands,
                                 const ViewContext& viewCtx,
                                 const MotionVectorsRecordInputs& inputs,
                                 PassRecorder& recorder);

        static void DeclareReactiveMask(RenderGraph& graph,
                                        RenderGraph::Resource sceneDepth,
                                        RenderGraph::Resource reactiveTarget);
        bool PrepareReactiveMask(RenderGraph& graph,
                                 const RHI::RHIDevice& device,
                                 ViewContext& viewCtx,
                                 const SceneDrawList& drawList,
                                 const SceneDrawListBuilder& builder,
                                 nri::DescriptorSet* defaultDescriptorSet,
                                 RHI::RHIBuffer*& outPassUniform,
                                 nri::DescriptorSet* skinningPaletteSet = nullptr,
                                 nri::Descriptor* skinDrawConstantsCBV = nullptr) const;
        bool RecordReactiveMask(RHI::RHICommandBuffer& commands,
                                const ReactiveMaskRecordInputs& inputs,
                                PassRecorder& recorder);

        RHI::RHIBuffer& GetDefaultVelocityMaterialBuffer() { return m_DefaultVelocityMaterialBuffer; }
        RHI::RHIBuffer& GetDefaultReactiveMaterialBuffer() { return m_DefaultReactiveMaterialBuffer; }

    private:
        RenderPassResult ConfigureBinding(const RenderPassContext& context,
                                          const std::optional<GeometrySurfaceFrameBinding>& binding) const;
        void DeclareBinding(RenderGraph& graph, const std::optional<GeometrySurfaceFrameBinding>& binding) const;
        RenderPassResult PrepareBinding(const RenderPassContext& context,
                                        std::optional<GeometrySurfaceFrameBinding>& binding,
                                        PassRecorder& recorder) const;
        RenderPassResult RecordBinding(const RenderPassContext& context,
                                       const std::optional<GeometrySurfaceFrameBinding>& binding,
                                       PassRecorder& recorder);

        /// Non-owning handle pair referencing a pool-owned descriptor set without retaining stale pools.
        struct CachedDescriptorSet {
            RHI::RHIResourceHandle PoolHandle{};
            RHI::RHIResourceHandle SetHandle{};
            nri::DescriptorSet* Set = nullptr;
        };
        /// Returns an idle descriptor set from `cache` for `pool`, or allocates and caches one.
        /// ForwardDescriptorPool is never reset across frames, and per-stage caches prevent sibling
        /// stages (MotionVectors/ReactiveMask/VisComposite) from aliasing sets during Prepare before Record pins them.
        nri::DescriptorSet* AcquireReusableDescriptorSet(
            std::vector<CachedDescriptorSet>& cache,
            RHI::RHIDescriptorPool& pool,
            const RHI::RHIPipelineLayout& layout,
            uint32_t setIndex) const;

        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreateVelocityPipelineLayout();
        bool CreateVelocityPipeline();

        const RHI::RHIPipelineLayout* m_ForwardPipelineLayout = nullptr;
        const RHI::RHIShaderBytecode* m_ForwardVertexShader = nullptr;
        const RHI::RHIShaderBytecode* m_ForwardSkinnedVertexShader = nullptr;

        RHI::RHIShaderBytecode m_SurfaceNormalPixelShader;
        RHI::RHIPipelineLayout m_VelocityBgPipelineLayout;
        RHI::RHIPipelineLayout m_VelocityMeshPipelineLayout;
        RHI::RHIPipelineLayout m_VelVisCompositeLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_VelocityBgPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_VelVisCompositePipeline;
        RHI::RHIShaderBytecode m_VelocityBgVertexShader;
        RHI::RHIShaderBytecode m_VelocityBgPixelShader;
        RHI::RHIShaderBytecode m_VelocityMeshVertexShader;
        RHI::RHIShaderBytecode m_VelocityMeshSkinnedVertexShader;
        RHI::RHIShaderBytecode m_VelocityMeshPixelShader;
        RHI::RHIShaderBytecode m_VelVisCompositeVertexShader;
        RHI::RHIShaderBytecode m_VelVisCompositePixelShader;
        RHI::RHIShaderBytecode m_ReactiveMeshPixelShader;
        RHI::RHIBuffer m_DefaultVelocityMaterialBuffer;
        RHI::RHIBuffer m_DefaultReactiveMaterialBuffer;
        RHI::RHITexture m_FallbackDecalHashTexture;
        RHI::RHIDescriptorPool m_FallbackVelocitySpace2Pool;
        nri::DescriptorSet* m_FallbackVelocitySpace2Set = nullptr;

        bool m_Initialized = false;
        mutable std::unordered_map<uint64_t, RHI::RHIResourceRef<nri::Pipeline>> m_LocalPipelineCache;
        mutable uint64_t m_LocalPipelineCacheEpoch = 0;
        mutable std::vector<CachedDescriptorSet> m_MotionVectorsSpace2Sets;
        mutable std::vector<CachedDescriptorSet> m_VisCompositeSets;
        mutable std::vector<CachedDescriptorSet> m_ReactiveMaskSpace2Sets;
        std::optional<GeometrySurfaceFrameBinding> m_Frame;
        PassRecorder m_Recorder;
        StagePass m_SurfaceNormalStage{*this, GeometrySurfaceMode::SurfaceNormals};
        StagePass m_MotionVectorsStage{*this, GeometrySurfaceMode::MotionVectors};
        StagePass m_MotionVectorsVisCompositeStage{*this, GeometrySurfaceMode::MotionVectorsVisComposite};
        StagePass m_ReactiveMaskStage{*this, GeometrySurfaceMode::ReactiveMask};
    };
}
