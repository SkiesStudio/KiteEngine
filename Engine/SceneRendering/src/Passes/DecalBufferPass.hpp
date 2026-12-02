#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/DecalData.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite::Passes {

    struct DecalBufferFrameBinding {
        bool Enabled = false;
        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        MaterialTextureCache* MaterialTextures = nullptr;
        std::vector<uint32_t> ActiveDecalIndices;
        uint32_t OmittedViewDecalCount = 0u;
        glm::mat4 ViewProjectionZO{ 1.0f };
        glm::mat4 InvViewProjectionZO{ 1.0f };
        glm::vec2 Jitter{ 0.0f, 0.0f };
        uint32_t Width = 1u;
        uint32_t Height = 1u;
        RHI::RHITexture* SceneDepthTex = nullptr;
        RHI::RHITexture* Stage1GeomNormalTex = nullptr;
        RHI::RHITexture* Stage1LayerMaskTex = nullptr;
        RHI::RHITexture* DBufferBaseColorTex = nullptr;
        RHI::RHITexture* DBufferNormalTex = nullptr;
        RHI::RHITexture* DBufferRoughMetalTex = nullptr;
        RHI::RHITexture* CorrespondenceHashTex = nullptr;
        RenderGraph::Resource SceneDepthRes = UINT32_MAX;
        RenderGraph::Resource Stage1GeomNormalRes = UINT32_MAX;
        RenderGraph::Resource Stage1LayerMaskRes = UINT32_MAX;
        RenderGraph::Resource DBufferBaseColorRes = UINT32_MAX;
        RenderGraph::Resource DBufferNormalRes = UINT32_MAX;
        RenderGraph::Resource DBufferRoughMetalRes = UINT32_MAX;
        RenderGraph::Resource CorrespondenceHashRes = UINT32_MAX;
        uint32_t* DispatchCount = nullptr;
        RenderDiagnostics* Diagnostics = nullptr;
    };

    /**
     * @brief Stage 2 clustered projected decal pipeline (`DecalTileCull` + `DecalProject`).
     *
     * Culls OBB decals into 16x16 depth-bounded screen tiles, retains deterministic
     * highest-priority layers up to `kMaxDecalsPerTile`, evaluates space9 bindless decal
     * materials with analytic depth-ray gradients & Gram-Schmidt TBN, and composites into
     * view-local DBuffer targets plus correspondence hashes.
     */
    class DecalBufferPass {
    public:
        DecalBufferPass();
        ~DecalBufferPass();

        DecalBufferPass(const DecalBufferPass&) = delete;
        DecalBufferPass& operator=(const DecalBufferPass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const { return m_Initialized; }
        bool SupportsComputeDecals() const { return m_ComputeReady; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        void SetFrameInputs(DecalBufferFrameBinding binding);
        void ClearFrameInputs();
        void StampCompletion(RHI::RHICompletionToken token);
        void NotifyBindlessReset() {
            RetireMaterialCache(m_LastSubmittedToken);
            m_CachedBindlessGen = 0ull;
        }

        void SetClearCorrespondenceTarget(RHI::RHITexture* tex,
                                          RenderGraph::Resource res,
                                          uint32_t width,
                                          uint32_t height,
                                          uint32_t* dispatchCount = nullptr);
        void ClearClearCorrespondenceTarget();

        uint32_t GetCachedMaterialGeneration(const std::string& materialPath) const;
        size_t GetCachedMaterialCount() const { return m_MaterialCache.size(); }
        size_t GetPendingRetiredLeaseCount() const;

        DecalOverflowTelemetry GetLatestTelemetry() const;
        bool ReadbackLastDispatchForTest(uint32_t width,
                                         uint32_t height,
                                         std::vector<uint32_t>& outTileCounts,
                                         std::vector<uint32_t>& outTileIndices,
                                         DecalOverflowTelemetry& outTelemetry) const;

        IRenderPass& TileCullStage() { return m_TileCullStage; }
        IRenderPass& ProjectStage() { return m_ProjectStage; }
        IRenderPass& ClearCorrespondenceStage() { return m_ClearCorrStage; }

    private:
        friend class TileCullStagePass;
        friend class ProjectStagePass;
        friend class ClearCorrespondenceStagePass;

        class TileCullStagePass final : public IRenderPass {
        public:
            explicit TileCullStagePass(DecalBufferPass& owner) : m_Owner(owner) {}
            const char* GetName() const override { return "DecalTileCull"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            DecalBufferPass& m_Owner;
            PassRecorder m_Recorder;
        };

        class ProjectStagePass final : public IRenderPass {
        public:
            explicit ProjectStagePass(DecalBufferPass& owner) : m_Owner(owner) {}
            const char* GetName() const override { return "DecalProject"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            DecalBufferPass& m_Owner;
            PassRecorder m_Recorder;
        };

        class ClearCorrespondenceStagePass final : public IRenderPass {
        public:
            explicit ClearCorrespondenceStagePass(DecalBufferPass& owner) : m_Owner(owner) {}
            const char* GetName() const override { return "DecalCorrClear"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
        private:
            DecalBufferPass& m_Owner;
            PassRecorder m_Recorder;
        };

        struct SlotResources {
            RHI::RHIDescriptorPool Pool;
            nri::DescriptorSet* CullSpace2Set = nullptr;
            nri::DescriptorSet* CullSpace8Set = nullptr;
            nri::DescriptorSet* ProjectSpace2Set = nullptr;
            nri::DescriptorSet* ProjectSpace8Set = nullptr;
            nri::DescriptorSet* ProjectSpace9Set = nullptr;
            nri::DescriptorSet* ClearCorrSpace2Set = nullptr;

            RHI::RHIBuffer PassConstantsCB;
            RHI::RHIBuffer DecalVolumesBuf;
            RHI::RHIBuffer DecalFadeParamsBuf;
            RHI::RHIBuffer TileDecalCountsBuf;
            RHI::RHIBuffer TileDecalIndicesBuf;
            RHI::RHIBuffer OverflowTelemetryBuf;
            RHI::RHIBuffer OverflowTelemetryReadbackBuf;

            uint32_t TileCapacity = 0u;
            bool InFlight = false;
            bool HasSubmittedReadback = false;
            RHI::RHICompletionToken Completion;
        };

        struct CachedDecalMaterial {
            bool Eligible = false;
            std::string Diagnostic;
            RHI::BindlessResourceHandle MaterialHandle{};
            std::vector<RHI::BindlessResourceHandle> TextureHandles;
            std::vector<std::shared_ptr<RHI::RHITexture>> TextureLeases;
            glm::vec2 MaterialUVScale{ 1.0f, 1.0f };
            glm::vec2 MaterialUVOffset{ 0.0f, 0.0f };
            std::filesystem::path ResolvedPath;
            FileSystem::FileStatResult LastStat{};
            uint64_t ResolvedSourceGen = UINT64_MAX;
            uint32_t MaterialGeneration = 1u;
        };

        struct RetiredMaterialLease {
            RHI::RHICompletionToken Token{};
            std::vector<std::shared_ptr<RHI::RHITexture>> TextureLeases;
        };

        bool CreatePipelines(RHI::RHIDevice& device);
        bool CreateClearCorrespondencePipeline(RHI::RHIDevice& device);
        bool CreateFallbackResources();
        bool EnsureSlotInitialized(SlotResources& slot, uint32_t tileCount);
        bool EnsureSlotTileCapacity(SlotResources& slot, uint32_t tileCount);
        bool AcquireActiveSlot(uint32_t tileCount);
        uint32_t ResolveDecalMaterialIndex(const RenderDecalVolume& decal,
                                           glm::vec2& outMatUVScale,
                                           glm::vec2& outMatUVOffset,
                                           uint32_t& outMatGeneration,
                                           std::string& outDiagnostic);
        void RetireMaterialEntry(CachedDecalMaterial& entry, RHI::RHICompletionToken token);
        void RetireMaterialCache(RHI::RHICompletionToken token);
        void HarvestCompletedTelemetry() const;

        bool m_Initialized = false;
        bool m_ComputeReady = false;
        bool m_ClearCorrReady = false;
        uint64_t m_DeviceEpoch = 0ull;
        uint64_t m_CachedSourceGen = UINT64_MAX;
        uint64_t m_CachedBindlessGen = 0ull;
        std::string m_Diagnostic;

        RHI::BindlessTierBudget m_Space9Budget{};
        RHI::RHIShaderBytecode m_ClearTelemetryCS;
        RHI::RHIShaderBytecode m_TileCullCS;
        RHI::RHIShaderBytecode m_ProjectCS;
        RHI::RHIShaderBytecode m_ClearCorrCS;
        RHI::RHIPipelineLayout m_TileCullLayout;
        RHI::RHIPipelineLayout m_ProjectLayout;
        RHI::RHIPipelineLayout m_ClearCorrLayout;
        nri::Pipeline* m_ClearTelemetryPSO = nullptr;
        nri::Pipeline* m_TileCullPSO = nullptr;
        nri::Pipeline* m_ProjectPSO = nullptr;
        nri::Pipeline* m_ClearCorrPSO = nullptr;

        RHI::RHITexture m_FallbackFloatTex;
        RHI::RHITexture m_FallbackUIntTex;
        RHI::RHITexture m_FallbackDepthTex;

        mutable std::vector<SlotResources> m_Slots;
        size_t m_ActiveSlot = 0u;
        size_t m_LastRecordedSlot = static_cast<size_t>(-1);
        std::vector<size_t> m_PendingSlotIndices;
        RHI::RHICompletionToken m_LastSubmittedToken;

        std::unordered_map<std::string, CachedDecalMaterial> m_MaterialCache;
        mutable std::vector<RetiredMaterialLease> m_RetiredLeases;
        std::unordered_set<std::string> m_ReportedDiagnostics;

        std::optional<DecalBufferFrameBinding> m_Frame;
        struct ClearCorrespondenceBinding {
            RHI::RHITexture* Tex = nullptr;
            RenderGraph::Resource Res = UINT32_MAX;
            uint32_t Width = 0u;
            uint32_t Height = 0u;
            uint32_t* DispatchCount = nullptr;
        };
        std::optional<ClearCorrespondenceBinding> m_ClearCorrFrame;
        bool m_ActivePrepared = false;
        uint32_t m_TileCountX = 1u;
        uint32_t m_TileCountY = 1u;
        uint32_t m_ActiveDecalCount = 0u;
        DecalPassConstants m_PreparedConstants{};
        std::vector<GPUDecalVolume> m_PreparedVolumes;
        std::vector<glm::vec4> m_PreparedFadeParams;
        mutable DecalOverflowTelemetry m_LatestTelemetry{};

        TileCullStagePass m_TileCullStage;
        ProjectStagePass m_ProjectStage;
        ClearCorrespondenceStagePass m_ClearCorrStage;
    };

} // namespace Kite::Passes
