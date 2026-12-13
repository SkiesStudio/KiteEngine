#pragma once

#include "PassShaderUtils.hpp"
#include "SceneDrawListBuilder.hpp"
#include "SceneFrameState.hpp"
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GPUClusterCuller.hpp>
#include <Kite/GPUClusterDAGSelector.hpp>
#include <Kite/NaniteVisualizePass.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/VirtualGeometryStreamingData.hpp>
#include <Kite/VisBufferSWRasterizer.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/VisibilityBufferPass.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite::Detail { struct DAGAdmission; }
namespace Kite::Passes {

    struct ViewVisibilityResources {
        RHI::RHITexture VisBuffer;
        RHI::RHITexture ResolveColor;
        RHI::RHITexture ReceiverNormal;
        RHI::RHITexture ReceiverMaterial;
        RHI::RHITexture ReceiverMotionValidity;
        std::array<RHI::RHITexture, 2> Correspondence;
        std::array<RHI::RHITexture, 4> FallbackGBuffer;
        RHI::RHITexture FallbackVisBuffer64Image;
        RHI::RHIBuffer  FallbackVisBuffer64Buffer;
        uint32_t FallbackVis64Width = 0u;
        uint32_t FallbackVis64Height = 0u;
        uint64_t FallbackVis64Epoch = 0ull;
        bool     FallbackVis64UseBuffer = false;
        ConservativeHiZPyramid OcclusionHiZ;
        uint64_t HiZTargetGeneration = 1ull;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint64_t DeviceEpoch = 0ull;
        uint32_t CorrespondenceSlot = 0u;
        bool HasPrevCorrespondence = false;
        glm::mat4 PrevViewProj{ 1.0f };
        bool HasPrevViewProj = false;
        glm::mat4 PrevUnjitteredViewProj{ 1.0f };
        bool HasPrevUnjitteredViewProj = false;
        glm::dvec3 PrevViewOriginD{ 0.0 };
        bool HasPrevViewOrigin = false;
        bool HasFrozenLODCut = false;
        glm::dvec3 FrozenLODCamWorldPosD{ 0.0 };
        float FrozenLODProjScalePx = 0.0f;
        bool FrozenLODIsPerspective = true;
        uint32_t ActiveRouteEpoch = 0u;
        uint32_t PackedTessFade = 0u;
        std::unordered_set<uint64_t> ActiveTessInstances;

        bool IsValidFor(uint32_t width, uint32_t height, uint64_t epoch) const {
            return Width == width && Height == height && DeviceEpoch == epoch &&
                   VisBuffer.IsValid() && ResolveColor.IsValid() &&
                   ReceiverNormal.IsValid() && ReceiverMaterial.IsValid() &&
                   ReceiverMotionValidity.IsValid() &&
                   Correspondence[0].IsValid() && Correspondence[1].IsValid() &&
                   OcclusionHiZ.IsValid();
        }
    };

    struct VisibilityBufferSceneBinding {
        bool Enabled = false;
        uint64_t ViewKey = 0ull;
        SceneFrameState* FrameState = nullptr;
        const EffectiveViewRouteDecision* EffectiveRoute = nullptr;
        RenderGraph::Resource VisBufferTarget{};
        RenderGraph::Resource SceneDepth{};
        RenderGraph::Resource ForwardOutColor{};
        RenderGraph::Resource ScratchResolveColor{};
        std::array<RenderGraph::Resource, 4> GBufferRes{ UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
        std::array<const RHI::RHITexture*, 4> GBuffer{};
        RenderGraph::Resource ReceiverNormal{};
        RenderGraph::Resource ReceiverMaterial{};
        RenderGraph::Resource ReceiverMotionValidity{};
        RenderGraph::Resource CurrCorrespondence{};
        RenderGraph::Resource PrevCorrespondence{};
        RenderGraph::Resource ReflectionEnvironment{};
        RenderGraph::Resource ReflectionResponse{};
        RenderGraph::Resource GTAOResolved{};
        RenderGraph::Resource OpaqueSceneDepth{};
        RenderGraph::Resource DDGIOutput{};
        RenderGraph::Resource DDGIDistanceOutput{};
        RHI::RHITexture* ReflectionEnvironmentTex = nullptr;
        RHI::RHITexture* ReflectionResponseTex = nullptr;
        std::vector<RenderGraph::Resource> HistoryHiZResources;
        std::vector<RenderGraph::Resource> CurrentHiZResources;
        RenderGraph::Resource FailOpenHiZResource = UINT32_MAX;
        uint64_t DepthTargetGeneration = 1ull;
        RHI::RHITexture* DepthTextureWrapper = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        RHI::RHITexture* ForwardOutTextureWrapper = nullptr;
        nri::Texture* ForwardOutNative = nullptr;
        nri::Descriptor* ForwardOutRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        glm::dvec3 ViewOriginD{ 0.0 };
        bool PreserveDepth = false;
        bool LinearHDROutput = false;
        bool ResolveInPlace = false;
        bool RunStage1Extract = false;
        RenderGraph::Resource Stage1GeomNormalRes = UINT32_MAX;
        RenderGraph::Resource Stage1LayerMaskRes = UINT32_MAX;
        const RHI::RHITexture* Stage1GeomNormalTex = nullptr;
        const RHI::RHITexture* Stage1LayerMaskTex = nullptr;
        RenderGraph::Resource DecalDBufferBaseColorRes = UINT32_MAX;
        RenderGraph::Resource DecalDBufferNormalRes = UINT32_MAX;
        RenderGraph::Resource DecalDBufferRoughMetalRes = UINT32_MAX;
        RenderGraph::Resource DecalCorrespondenceHashRes = UINT32_MAX;
        const RHI::RHITexture* DecalDBufferBaseColorTex = nullptr;
        const RHI::RHITexture* DecalDBufferNormalTex = nullptr;
        const RHI::RHITexture* DecalDBufferRoughMetalTex = nullptr;
        const RHI::RHITexture* DecalCorrespondenceHashTex = nullptr;
        glm::mat4 ViewProjectionZO{ 1.0f };
        glm::mat4 UnjitteredViewProjectionZO{ 1.0f };
        glm::vec4 TimeParams{ 0.0f, 0.0f, 0.0f, 0.0f };
        bool EnableSWRasterAndDepthExport = false;
        bool VisBuffer64UsesBufferFallback = false;
        RenderGraph::Resource VisBuffer64ImageRes = UINT32_MAX;
        const RHI::RHITexture* VisBuffer64ImageTex = nullptr;
        const RHI::RHIBuffer*  VisBuffer64Buffer = nullptr;
        NaniteVisualizeMode VisualizeMode = NaniteVisualizeMode::None;
        RenderGraph::Resource VisualizeTargetRes = UINT32_MAX;
        nri::Descriptor* VisualizeTargetRTV = nullptr;
        nri::Format VisualizeTargetFormat = nri::Format::RGBA8_UNORM;
        VirtualGeometrySceneBindings VGBindings{};
    };

    /**
     * @brief Production scheduler wrapper integrating Visibility Buffer rasterization,
     *        depth-shared Forward / Skeletal space6 arbitration, Compute resolve (`space8`/`space9`/`space3`),
     *        receiver surface preparation (`depth/normal/material/motion/correspondence`), and optional scratch composite.
     */
    class VisibilityBufferScenePass {
    public:
        class DAGSelectStagePass final : public IRenderPass {
        public:
            explicit DAGSelectStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferDAGSelect"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class Phase1CullStagePass final : public IRenderPass {
        public:
            explicit Phase1CullStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferPhase1Cull"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class RasterStagePass final : public IRenderPass {
        public:
            explicit RasterStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferRaster"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class HiZMaxStagePass final : public IRenderPass {
        public:
            explicit HiZMaxStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferHiZMax"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class Phase2RetestStagePass final : public IRenderPass {
        public:
            explicit Phase2RetestStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferPhase2Retest"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class Phase2RasterStagePass final : public IRenderPass {
        public:
            explicit Phase2RasterStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferPhase2Raster"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class SWRasterStagePass final : public IRenderPass {
        public:
            explicit SWRasterStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferSWRaster"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class DepthExportStagePass final : public IRenderPass {
        public:
            explicit DepthExportStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferDepthExport"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class Stage1ExtractStagePass final : public IRenderPass {
        public:
            explicit Stage1ExtractStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferStage1Extract"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class BinClassifyStagePass final : public IRenderPass {
        public:
            explicit BinClassifyStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBinClassify"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class MaterialEvaluateStagePass final : public IRenderPass {
        public:
            explicit MaterialEvaluateStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisMaterialEvaluate"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class DeferredTileClassifyStagePass final : public IRenderPass {
        public:
            explicit DeferredTileClassifyStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisDeferredTileClassify"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class DeferredLightingStagePass final : public IRenderPass {
        public:
            explicit DeferredLightingStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisDeferredLighting"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class CompositeStagePass final : public IRenderPass {
        public:
            explicit CompositeStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferComposite"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class NaniteVisualizeStagePass final : public IRenderPass {
        public:
            explicit NaniteVisualizeStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "NaniteVisualize"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            VisibilityBufferScenePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
            NaniteVisualizeDispatchInputs m_PreparedInputs{};
        };

        VisibilityBufferScenePass();
        ~VisibilityBufferScenePass();

        VisibilityBufferScenePass(const VisibilityBufferScenePass&) = delete;
        VisibilityBufferScenePass& operator=(const VisibilityBufferScenePass&) = delete;

        bool Init();
        void Shutdown();
        bool IsValid() const;

        ViewVisibilityResources* EnsureViewResources(uint64_t viewKey, uint32_t width, uint32_t height, uint64_t deviceEpoch);
        bool EnsureFallbackGBuffer(ViewVisibilityResources& viewRes);
        bool EnsureFallbackVisBuffer64(ViewVisibilityResources& viewRes, bool forceBufferFallback = false);
        void ResetViewHistory(uint64_t viewKey);
        void RetireView(uint64_t viewKey);
        void SetFrameInputs(const VisibilityBufferSceneBinding& binding);
        void ClearFrameInputs();

        DAGSelectStagePass& DAGSelectStage() { return m_DAGSelectStage; }
        Phase1CullStagePass& Phase1CullStage() { return m_Phase1CullStage; }
        RasterStagePass& RasterStage() { return m_RasterStage; }
        HiZMaxStagePass& HiZMaxStage() { return m_HiZMaxStage; }
        Phase2RetestStagePass& Phase2RetestStage() { return m_Phase2RetestStage; }
        Phase2RasterStagePass& Phase2RasterStage() { return m_Phase2RasterStage; }
        SWRasterStagePass& SWRasterStage() { return m_SWRasterStage; }
        DepthExportStagePass& DepthExportStage() { return m_DepthExportStage; }
        Stage1ExtractStagePass& Stage1ExtractStage() { return m_Stage1ExtractStage; }
        BinClassifyStagePass& BinClassifyStage() { return m_BinClassifyStage; }
        MaterialEvaluateStagePass& MaterialEvaluateStage() { return m_MaterialEvaluateStage; }
        DeferredTileClassifyStagePass& DeferredTileClassifyStage() { return m_DeferredTileClassifyStage; }
        DeferredLightingStagePass& DeferredLightingStage() { return m_DeferredLightingStage; }
        CompositeStagePass& CompositeStage() { return m_CompositeStage; }
        NaniteVisualizeStagePass& NaniteVisualizeStage() { return m_NaniteVisualizeStage; }
        bool IsTwoStageResolveAvailable() const { return m_Pass.IsTwoStageResolveAvailable(); }
        bool IsSWRasterAvailable() const { return m_SWRasterAvailable && m_SWRasterizer.IsValid() && m_SWRasterizer.HasDepthExportPipelines(); }
        bool SupportsSWBufferFallback() const { return m_SWRasterizer.SupportsBufferFallbackPath(); }
        bool UsesSWBufferFallback() const { return m_SWRasterizer.UsesBufferFallbackByDefault(); }
        bool IsNaniteVisualizeAvailable() const { return m_NaniteVisualizeAvailable && m_NaniteVisualizePass.IsValid(); }

        void StampCompletion(RHI::RHICompletionToken token);

        const ReceiverSurfaceStats& GetLastStats() const { return m_LastStats; }
        void SetLastStats(const ReceiverSurfaceStats& stats) { m_LastStats = stats; }
        bool WasLastBinnedResolveUsed() const { return m_LastUsedBinnedResolve; }
        bool WasLastDeferredTileBinningUsed() const { return m_LastUsedDeferredTileBinning; }
        bool WasLastTwoPhaseHiZUsed() const { return m_LastUsedTwoPhaseHiZ; }
        bool WasLastSWRasterActive() const { return m_LastSWRasterActive; }
        bool WasLastMeshShaderUsed() const { return m_LastUsedMeshShader; }
        bool WasLastTessellationActive() const { return m_LastTessellationActive; }
        bool ReadbackTessellation(VisBufferTessStats& stats) const {
            return m_LastTessellationActive && m_SWRasterizer.ReadbackTessStats(stats);
        }
        uint32_t GetLastTessellatedInstanceCount() const { return m_LastTessellatedInstanceCount; }
        uint64_t GetTessDiceQueueBytes() const { return m_SWRasterizer.GetTessDiceQueueBytes(); }
        bool PollInstanceTelemetry(uint64_t view, GPUInstanceTelemetry& out) {
            return m_DAGSelector.PollInstanceTelemetry(view, out);
        }
        uint32_t GetLastDAGCandidateCount() const { return m_LastDAGInputCount; }
        uint32_t GetLastActiveCullMask() const { return m_LastActiveCullMask; }
        uint32_t GetLastActiveWPOCount() const { return m_LastActiveWPOCount; }
        size_t GetCachedMaterialCount() const { return m_ActiveCachedMaterials; }
        size_t GetCachedTextureCount() const { return m_TextureCache.size(); }
        const VisibilityBufferPass& GetPass() const { return m_Pass; }

        const RHI::RHITexture* GetLastVisBufferTexture() const { return m_LastVisBufferTex; }
        const RHI::RHITexture* GetLastReceiverNormalTexture() const { return m_LastRecNormalTex; }
        const RHI::RHITexture* GetLastReceiverMaterialTexture() const { return m_LastRecMatTex; }
        const RHI::RHITexture* GetLastReceiverMotionValidityTexture() const { return m_LastRecMotionTex; }
        const RHI::RHITexture* GetLastCorrespondenceTexture() const { return m_LastCorrTex; }

    private:
        struct CachedTextureEntry {
            RHI::BindlessResourceHandle Handle{};
            nri::Descriptor* SRV = nullptr;
            uint64_t SlotAndGen = 0ull;
            uint64_t LastUsedFrame = 0ull;
        };

        struct CachedMaterialEntry {
            RHI::GPUBindlessMaterialRecord Record{};
            RHI::GPUMaterialReliefRecord ReliefRecord{};
            RHI::BindlessResourceHandle Handle{};
            uint64_t LastUsedFrame = 0ull;
        };

        struct CachedGraphParamEntry {
            uint32_t LayoutHash32 = 0u;
            std::vector<uint8_t> ParamBytes;
            RHI::GPUBindlessMaterialRecord Record{};
            RHI::GPUMaterialReliefRecord ReliefRecord{};
            RHI::BindlessResourceHandle ParamHandle{};
            RHI::BindlessResourceHandle MatHandle{};
            uint64_t LastUsedFrame = 0ull;
        };

        struct ActiveGraphEvaluator {
            uint64_t LayoutHash = 0ull;
            uint32_t LayoutHash32 = 0u;
            RHI::RHIShaderBytecode ComputeBytecode;
            RHI::RHIShaderBytecode Stage1ExtractWPOBytecode;
        };

        struct ActiveWPOSlot {
            uint32_t LayoutHash32 = 0u;
            CullMode Cull = CullMode::None;
            RHI::RHIShaderBytecode WPOVS;
            RHI::RHIShaderBytecode WPOMS;
            RHI::RHIShaderBytecode CutoutPS;
            RHI::RHIShaderBytecode CutoutMeshPS;
        };

        bool EnsureCullerInitialized(uint32_t cullIdx);
        bool EnsureWPOCullerInitialized(uint32_t wpoIdx);
        bool EnsureDeformedCullerInitialized(uint32_t deformIdx);
        uint32_t ApplyTessellationFramePolicy(const RenderPassContext& context,
                                              bool enableSWExport,
                                              bool& ioSWActive,
                                              std::vector<DAGInstanceInput>& dagInputs,
                                              uint32_t& outFadePackedBits);
        RenderPassResult ConfigureDeformedAndSplineMeshes(const RenderPassContext& context);
        RenderPassResult ConfigureInstancedBatches(const RenderPassContext& context);
        RenderPassResult PrepareInstancedBatches(const RenderPassContext& context,
                                                 bool useMeshShaderForFrame,
                                                 bool cutoutRasterReady,
                                                 Kite::Detail::DAGAdmission& capacity,
                                                 std::vector<DAGInstanceInput>& dagInputs,
                                                 std::vector<GPUInstanceBucketPatch>& bucketPatches,
                                                 uint32_t& eligibleCount,
                                                 uint32_t& fallbackCount,
                                                 uint32_t& visBindlessGraphCount);
        bool EnsureSceneCapacities(uint32_t instanceEstimate, uint32_t clusterBudget);
        VisResolveDispatchInputs BuildResolveInputs(const PerspectiveCamera& camera);
        bool InitCompositeResources();
        nri::Pipeline* GetOrCreateCompositePipeline(nri::Format colorFormat);
        void ClearBindlessCaches(RHI::RHICompletionToken retirementToken, bool registryAlive);
        void PruneBindlessCaches(RHI::RHIBindlessRegistry& reg, uint32_t reserveSlots);
        uint32_t SyncGrassBendBindlessTexture(const RenderGrassBendMapState& bendMap);
        bool TryRegisterCachedBindlessTexture(RHI::RHIBindlessRegistry& reg, const RHI::RHITexture* tex, uint32_t& outIdx);
        uint32_t RegisterCachedBindlessTexture(RHI::RHIBindlessRegistry& reg, const RHI::RHITexture* tex);
        RHI::GPUMaterialReliefRecord BuildGraphReliefRecord(
            RHI::RHIBindlessRegistry& reg,
            const ResolvedSurface& surface,
            uint32_t candidateHeightTexIdx,
            const RenderMaterialRecord* srcMatRec,
            RHI::GPUBindlessMaterialRecord& outMatRec);
        RHI::BindlessResourceHandle RegisterCachedBindlessGraphMaterial(
            RHI::RHIBindlessRegistry& reg,
            uint32_t layoutHash32,
            float graphAlphaCutoff,
            uint32_t texFlags,
            std::vector<uint8_t> paramBlock,
            const RHI::GPUMaterialReliefRecord& reliefRec,
            RHI::GPUBindlessMaterialRecord& inOutMatRec);

        VisibilityBufferPass m_Pass;
        VisBufferSWRasterizer m_SWRasterizer;
        NaniteVisualizePass m_NaniteVisualizePass;
        RHI::RHIBuffer m_SWRasterDummyBuffer;
        GPUClusterDAGSelector m_DAGSelector;
        std::array<GPUClusterCuller, 6> m_Cullers;
        std::array<GPUClusterCuller, kMaxActiveWPOPassSlots> m_WPOCullers;
        std::array<GPUClusterCuller, 6> m_DeformedCullers;
        std::array<ActiveWPOSlot, kMaxActiveWPOPassSlots> m_ActiveWPOSlots;
        std::unordered_map<uint64_t, ViewVisibilityResources> m_ViewResources;
        std::optional<VisibilityBufferSceneBinding> m_Binding;
        ViewVisibilityResources* m_ActiveViewRes = nullptr;
        std::unordered_map<const RHI::RHITexture*, CachedTextureEntry> m_TextureCache;
        std::unordered_map<uint64_t, std::vector<CachedMaterialEntry>> m_MaterialCache;
        std::unordered_map<uint64_t, std::vector<CachedGraphParamEntry>> m_GraphParamCache;
        std::vector<ActiveGraphEvaluator> m_ActiveGraphEvaluators;
        std::vector<RHI::BindlessResourceHandle> m_PendingMaterialRetirements;
        std::vector<RHI::BindlessResourceHandle> m_PendingParamRetirements;
        std::vector<RHI::BindlessResourceHandle> m_PendingTextureRetirements;
        size_t m_ActiveCachedMaterials = 0u;
        uint64_t m_BindlessInitGeneration = 0ull;
        uint64_t m_CacheFrameCounter = 0ull;
        VisResolveDispatchInputs m_PreparedResolveInputs{};
        bool m_FramePrepared = false;
        bool m_HasEligibleDraws = false;
        bool m_UseMeshShaderForFrame = false;
        bool m_SWRasterAvailable = false;
        bool m_SWRasterActiveForFrame = false;
        bool m_ProgSWRasterActiveForFrame = false;
        bool m_TessDiceActiveForFrame = false;
        bool m_NaniteVisualizeAvailable = false;
        bool m_BinnedResolveActive = false;
        bool m_LastUsedBinnedResolve = false;
        bool m_DeferredTileBinningActive = false;
        bool m_LastUsedDeferredTileBinning = false;
        bool m_LastUsedTwoPhaseHiZ = false;
        bool m_LastSWRasterActive = false;
        bool m_LastUsedMeshShader = false;
        bool m_LastTessellationActive = false;
        uint32_t m_LastTessellatedInstanceCount = 0u;
        float m_TessMaxDisplacementMagnitude = 0.25f;
        float m_TessDisplacementCenter = 0.5f;
        uint32_t m_LastDAGInputCount = 0u;
        uint32_t m_LastActiveCullMask = 0u;
        uint32_t m_LastActiveWPOCount = 0u;
        uint32_t m_DeclaredCullMask = 0u;
        uint32_t m_ActiveCullMask = 0u;
        uint32_t m_DeclaredWPOMask = 0u;
        uint32_t m_ActiveWPOMask = 0u;
        uint32_t m_DeclaredDeformedCullMask = 0u;
        uint32_t m_ActiveDeformedCullMask = 0u;
        uint32_t m_HiZBuilderIdx = 1u;
        uint32_t m_PreparedEligibleCount = 0u;
        uint32_t m_FrameSeed = 1u;
        RHI::BindlessResourceHandle m_GrassBendBindlessHandle{};
        const RHI::RHITexture* m_GrassBendBoundTexPtr = nullptr;
        nri::Descriptor* m_GrassBendBoundSRV = nullptr;
        uint32_t m_GrassBendSpace9TexIndex = UINT32_MAX;
        uint64_t m_GrassBendBindlessEpoch = 0ull;

        // Scratch composite PSO (when SceneTarget cannot bind as RGBA16F UAV directly)
        RHI::RHIShaderBytecode m_CompositeVS;
        RHI::RHIShaderBytecode m_CompositePS;
        RHI::RHIPipelineLayout m_CompositeLayout;
        RHI::RHISampler m_CompositeSampler;
        RHI::RHIDescriptorRing m_CompositeRing;
        std::vector<nri::DescriptorSet*> m_CompositeSets;
        std::unordered_map<uint32_t, nri::Pipeline*> m_CompositePSOs;
        size_t m_CompositeSlot = 0u;
        bool m_CompositeReady = false;

        ReceiverSurfaceStats m_LastStats{};
        const RHI::RHITexture* m_LastVisBufferTex = nullptr;
        const RHI::RHITexture* m_LastRecNormalTex = nullptr;
        const RHI::RHITexture* m_LastRecMatTex = nullptr;
        const RHI::RHITexture* m_LastRecMotionTex = nullptr;
        const RHI::RHITexture* m_LastCorrTex = nullptr;
        uint64_t m_DeviceEpoch = 0ull;

        DAGSelectStagePass m_DAGSelectStage;
        Phase1CullStagePass m_Phase1CullStage;
        RasterStagePass m_RasterStage;
        HiZMaxStagePass m_HiZMaxStage;
        Phase2RetestStagePass m_Phase2RetestStage;
        Phase2RasterStagePass m_Phase2RasterStage;
        SWRasterStagePass m_SWRasterStage;
        DepthExportStagePass m_DepthExportStage;
        Stage1ExtractStagePass m_Stage1ExtractStage;
        BinClassifyStagePass m_BinClassifyStage;
        MaterialEvaluateStagePass m_MaterialEvaluateStage;
        DeferredTileClassifyStagePass m_DeferredTileClassifyStage;
        DeferredLightingStagePass m_DeferredLightingStage;
        CompositeStagePass m_CompositeStage;
        NaniteVisualizeStagePass m_NaniteVisualizeStage;
    };

} // namespace Kite::Passes
