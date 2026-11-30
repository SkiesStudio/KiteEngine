#pragma once

#include "PassShaderUtils.hpp"
#include "SceneDrawListBuilder.hpp"
#include "SceneFrameState.hpp"
#include <Axle/GeometryVisibilityPolicy.hpp>
#include <Axle/RenderGraph.hpp>
#include <Axle/RenderPass.hpp>
#include <Axle/VisibilityBufferData.hpp>
#include <Axle/VisibilityBufferPass.hpp>
#include <Axle/RHI/RHIBindless.hpp>
#include <Axle/RHI/RHIDescriptorRing.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHISampler.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHITexture.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Axle::Passes {

    struct ViewVisibilityResources {
        RHI::RHITexture VisBuffer;
        RHI::RHITexture ResolveColor;
        RHI::RHITexture ReceiverNormal;
        RHI::RHITexture ReceiverMaterial;
        RHI::RHITexture ReceiverMotionValidity;
        std::array<RHI::RHITexture, 2> Correspondence;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint64_t DeviceEpoch = 0ull;
        uint32_t CorrespondenceSlot = 0u;
        bool HasPrevCorrespondence = false;
        glm::mat4 PrevViewProj{ 1.0f };
        bool HasPrevViewProj = false;
        uint32_t ActiveRouteEpoch = 0u;

        bool IsValidFor(uint32_t width, uint32_t height, uint64_t epoch) const {
            return Width == width && Height == height && DeviceEpoch == epoch &&
                   VisBuffer.IsValid() && ResolveColor.IsValid() &&
                   ReceiverNormal.IsValid() && ReceiverMaterial.IsValid() &&
                   ReceiverMotionValidity.IsValid() &&
                   Correspondence[0].IsValid() && Correspondence[1].IsValid();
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
        RenderGraph::Resource ReceiverNormal{};
        RenderGraph::Resource ReceiverMaterial{};
        RenderGraph::Resource ReceiverMotionValidity{};
        RenderGraph::Resource CurrCorrespondence{};
        RenderGraph::Resource PrevCorrespondence{};
        RHI::RHITexture* DepthTextureWrapper = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        RHI::RHITexture* ForwardOutTextureWrapper = nullptr;
        nri::Texture* ForwardOutNative = nullptr;
        nri::Descriptor* ForwardOutRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        bool PreserveDepth = false;
        bool LinearHDROutput = false;
        bool ResolveInPlace = false;
        glm::mat4 ViewProjectionZO{ 1.0f };
    };

    /**
     * @brief Production scheduler wrapper integrating Visibility Buffer rasterization,
     *        depth-shared Forward / Skeletal space6 arbitration, Compute resolve (`space8`/`space9`/`space3`),
     *        receiver surface preparation (`depth/normal/material/motion/correspondence`), and optional scratch composite.
     */
    class VisibilityBufferScenePass {
    public:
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

        class ResolveStagePass final : public IRenderPass {
        public:
            explicit ResolveStagePass(VisibilityBufferScenePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VisBufferResolve"; }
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

        VisibilityBufferScenePass();
        ~VisibilityBufferScenePass();

        VisibilityBufferScenePass(const VisibilityBufferScenePass&) = delete;
        VisibilityBufferScenePass& operator=(const VisibilityBufferScenePass&) = delete;

        bool Init();
        void Shutdown();
        bool IsValid() const;

        ViewVisibilityResources* EnsureViewResources(uint64_t viewKey, uint32_t width, uint32_t height, uint64_t deviceEpoch);
        void ResetViewHistory(uint64_t viewKey);
        void RetireView(uint64_t viewKey);
        void SetFrameInputs(const VisibilityBufferSceneBinding& binding);
        void ClearFrameInputs();

        RasterStagePass& RasterStage() { return m_RasterStage; }
        ResolveStagePass& ResolveStage() { return m_ResolveStage; }
        CompositeStagePass& CompositeStage() { return m_CompositeStage; }

        void StampCompletion(RHI::RHICompletionToken token);

        const ReceiverSurfaceStats& GetLastStats() const { return m_LastStats; }
        void SetLastStats(const ReceiverSurfaceStats& stats) { m_LastStats = stats; }

        const RHI::RHITexture* GetLastVisBufferTexture() const { return m_LastVisBufferTex; }
        const RHI::RHITexture* GetLastReceiverNormalTexture() const { return m_LastRecNormalTex; }
        const RHI::RHITexture* GetLastReceiverMaterialTexture() const { return m_LastRecMatTex; }
        const RHI::RHITexture* GetLastReceiverMotionValidityTexture() const { return m_LastRecMotionTex; }
        const RHI::RHITexture* GetLastCorrespondenceTexture() const { return m_LastCorrTex; }

    private:
        bool InitCompositeResources();
        nri::Pipeline* GetOrCreateCompositePipeline(nri::Format colorFormat);

        VisibilityBufferPass m_Pass;
        std::unordered_map<uint64_t, ViewVisibilityResources> m_ViewResources;
        std::optional<VisibilityBufferSceneBinding> m_Binding;
        ViewVisibilityResources* m_ActiveViewRes = nullptr;
        std::vector<VisDrawRecord> m_PreparedRecords;
        std::vector<VisRasterDrawItem> m_PreparedRasterItems;
        std::vector<GPUSelectedCluster> m_PreparedSelectedClusters;
        std::vector<RHI::BindlessResourceHandle> m_FrameMaterialHandles;
        VisResolveDispatchInputs m_PreparedResolveInputs{};
        bool m_FramePrepared = false;
        bool m_UseMeshShaderForFrame = false;
        uint32_t m_FrameSeed = 1u;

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

        RasterStagePass m_RasterStage;
        ResolveStagePass m_ResolveStage;
        CompositeStagePass m_CompositeStage;
    };

} // namespace Axle::Passes
