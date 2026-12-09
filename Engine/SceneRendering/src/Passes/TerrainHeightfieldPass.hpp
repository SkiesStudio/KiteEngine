#pragma once

#include "ClipmapRingMesh.hpp"
#include "PassShaderUtils.hpp"
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite::Passes {

    struct alignas(256) RHITerrainClipmapConstants {
        glm::mat4 ViewProj{ 1.0f };
        glm::mat4 PrevViewProj{ 1.0f };
        glm::mat4 UnjitteredViewProj{ 1.0f };
        glm::mat4 PrevUnjitteredViewProj{ 1.0f };
        glm::mat4 InvViewProj{ 1.0f };

        glm::vec4 AtlasOriginAndInvSpanXZ{ 0.0f };
        glm::vec4 AtlasSpanAndTexelXZ{ 1.0f };
        glm::vec4 HeightAndSpacing{ 0.0f };
        glm::vec4 DeformOriginAndInvSpan{ 0.0f };
        glm::vec4 CameraPosAndBaseCell{ 0.0f };
        glm::vec4 SunDirAndIntensity{ 0.45f, 1.0f, 0.65f, 1.0f };
        glm::vec4 SunColorAndAmbient{ 1.0f, 0.98f, 0.92f, 0.25f };
        glm::vec4 GeomorphAndScreen{ 0.68f, 0.96f, 4.0f, 1280.0f };
        glm::uvec4 FlagsAndCounts{ 0u };
        glm::vec4 ViewportSize{ 1280.0f, 720.0f, 1.0f / 1280.0f, 1.0f / 720.0f };
        glm::vec4 PrevOriginShiftAndWaterY{ 0.0f };
        glm::vec4 WetnessAndMeta{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 LayerTiling0{ 0.25f, 0.25f, 0.25f, 0.25f };
        glm::vec4 LayerTiling1{ 0.25f, 0.25f, 0.25f, 0.25f };
        glm::vec4 MaterialParams{ 0.05f, 80.0f, 240.0f, 0.0f };
        glm::vec4 LWCOriginWrap{ 0.0f };
    };
    static_assert(sizeof(RHITerrainClipmapConstants) == 768, "RHITerrainClipmapConstants must match HLSL CBV alignment");

    struct alignas(16) TerrainRingPushData {
        glm::vec2 RingOriginRelXZ{ 0.0f };
        float RingCellMeters = 1.0f;
        float RingExtentMeters = 64.0f;
        float InnerHoleExtentMeters = 0.0f;
        uint32_t RingIndex = 0u;
        float GeomorphStartMeters = 44.0f;
        float GeomorphEndMeters = 62.0f;
    };
    static_assert(sizeof(TerrainRingPushData) == 32, "TerrainRingPushData must match 32-byte push constants");

    struct TerrainHeightfieldBinding {
        bool Enabled = false;
        bool UseVisibilityBuffer = false;
        bool WriteReceiverOutputs = false;
        bool HasPrevCorrespondence = false;
        bool HasDeformGrid = false;
        bool ReverseWinding = false;
        const RenderWorld* World = nullptr;
        uint32_t DebugViewMode = 0u;
        float StagingRingUtilization = 0.0f;
        uint32_t Width = 1u;
        uint32_t Height = 1u;
        ViewPixelRect ViewportPixelRect{};
        nri::Format ColorFormat = nri::Format::RGBA8_UNORM;
        nri::Format VisFormat = nri::Format::R32_UINT;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint8_t SampleCount = 1u;

        RenderGraph::Resource VisBufferTarget = UINT32_MAX;
        RenderGraph::Resource SceneDepth = UINT32_MAX;
        RenderGraph::Resource SceneColor = UINT32_MAX;
        RenderGraph::Resource GBufferRes[4]{ UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
        RenderGraph::Resource ReceiverNormal = UINT32_MAX;
        RenderGraph::Resource ReceiverMaterial = UINT32_MAX;
        RenderGraph::Resource ReceiverMotionValidity = UINT32_MAX;
        RenderGraph::Resource CurrCorrespondence = UINT32_MAX;
        RenderGraph::Resource PrevCorrespondence = UINT32_MAX;
        RenderGraph::Resource DeformGridRes = UINT32_MAX;

        nri::Texture* VisTargetTexture = nullptr;
        nri::Descriptor* VisTargetRTV = nullptr;
        nri::Texture* SceneTargetTexture = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Texture* SceneDepthTexture = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        RHI::RHITexture* SceneDepthWrapper = nullptr;
        RHI::RHITexture* VisBufferWrapper = nullptr;
        RHI::RHITexture* GBufferTex[4]{};
        RHI::RHITexture* ReceiverNormalTex = nullptr;
        RHI::RHITexture* ReceiverMaterialTex = nullptr;
        RHI::RHITexture* ReceiverMotionTex = nullptr;
        RHI::RHITexture* CurrCorrTex = nullptr;
        RHI::RHITexture* PrevCorrTex = nullptr;
        RHI::RHITexture* DeformGridTex = nullptr;

        glm::mat4 ViewProjZO{ 1.0f };
        glm::mat4 UnjitteredViewProjZO{ 1.0f };
        glm::mat4 PrevUnjitteredViewProjZO{ 1.0f };
        bool HasWaterWetness = false;
        glm::vec2 DeformOriginRelXZ{ 0.0f };
        float DeformSpanMeters = 256.0f;
        float WetnessWaterY = -1000.0f;
        float WetnessBandHeight = 0.0f;
        float SceneTimeSeconds = 0.0f;
        std::vector<std::string> VisAfterPasses;
        std::vector<std::string> ForwardAfterPasses;
        uint32_t* DispatchCount = nullptr;
        uint32_t* DrawCallCount = nullptr;
    };

    class TerrainHeightfieldPass {
    public:
        class VisRasterStagePass final : public IRenderPass {
        public:
            explicit VisRasterStagePass(TerrainHeightfieldPass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "TerrainHeightfieldVis"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
            void ResetRecorder() noexcept { m_Recorder.Reset(); }
        private:
            TerrainHeightfieldPass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class MatEvalStagePass final : public IRenderPass {
        public:
            explicit MatEvalStagePass(TerrainHeightfieldPass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "TerrainMaterialEvaluate"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
            void ResetRecorder() noexcept { m_Recorder.Reset(); }
        private:
            TerrainHeightfieldPass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class ForwardStagePass final : public IRenderPass {
        public:
            explicit ForwardStagePass(TerrainHeightfieldPass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "TerrainForwardOpaque"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
            void ResetRecorder() noexcept { m_Recorder.Reset(); }
        private:
            TerrainHeightfieldPass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        TerrainHeightfieldPass();
        ~TerrainHeightfieldPass() { Shutdown(); }

        TerrainHeightfieldPass(const TerrainHeightfieldPass&) = delete;
        TerrainHeightfieldPass& operator=(const TerrainHeightfieldPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(const RHI::RHIDevice& device);
        bool IsInitialized() const noexcept { return m_Initialized; }

        void SetFrameInputs(TerrainHeightfieldBinding binding);
        void ClearFrameInputs() noexcept;
        void StampCompletion(RHI::RHICompletionToken completion);

        VisRasterStagePass& VisRasterStage() noexcept { return m_VisRasterStage; }
        MatEvalStagePass& MatEvalStage() noexcept { return m_MatEvalStage; }
        ForwardStagePass& ForwardStage() noexcept { return m_ForwardStage; }

        const ClipmapRingMesh& GetRingMesh() const noexcept { return m_RingMesh; }
        uint32_t GetGfxRootDwords() const noexcept { return m_GfxRootDwords; }
        uint32_t GetComputeRootDwords() const noexcept { return m_ComputeRootDwords; }

    private:
        struct PreparedClipmapDraw {
            const RenderTerrainClipmap* SourceClipmap = nullptr;
            std::vector<ClipmapRingInstance> Rings;
            uint32_t ConstantByteOffset = 0u;
            uint32_t SlotIndex = 0u;
        };

        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreateLayoutsAndFallbacks();
        bool PrepareDraws(const RenderPassContext& context);
        nri::Pipeline* GetOrCreateGraphicsPipeline(bool visMode, nri::Format colorFmt, nri::Format depthFmt,
                                                   uint8_t samples, bool reverseWinding);
        bool BindSpace1Textures(RHI::RHIDescriptorPool& pool, nri::DescriptorSet* set, const RenderTerrainClipmap& tc);
        bool DeclareSpace1Reads(RenderGraph& graph, const char* passName, const RenderTerrainClipmap& tc);
        bool RecordGraphicsDraws(RHI::RHICommandBuffer& cmd, nri::Pipeline* pso, PassRecorder& recorder, const RenderPassContext& context);

        VisRasterStagePass m_VisRasterStage;
        MatEvalStagePass m_MatEvalStage;
        ForwardStagePass m_ForwardStage;

        bool m_Initialized = false;
        uint64_t m_DeviceEpoch = 0ull;
        uint64_t m_PipelineCacheEpoch = 0ull;
        uint32_t m_GfxRootDwords = 0u;
        uint32_t m_ComputeRootDwords = 0u;

        ClipmapRingMesh m_RingMesh;
        RHI::RHIShaderBytecode m_VS;
        RHI::RHIShaderBytecode m_PSVis;
        RHI::RHIShaderBytecode m_PSForward;
        RHI::RHIShaderBytecode m_CSMatEval;

        RHI::RHIPipelineLayout m_GfxLayout;
        RHI::RHIPipelineLayout m_ComputeLayout;
        nri::Pipeline* m_MatEvalPSO = nullptr;
        std::unordered_map<uint64_t, nri::Pipeline*> m_GfxPipelines;

        RHI::RHISampler m_LinearClampSampler;
        RHI::RHISampler m_PointClampSampler;
        RHI::RHISampler m_AnisoWrapSampler;
        RHI::RHITexture m_FallbackFloatArrayTex;
        RHI::RHITexture m_FallbackRG16FTex;
        RHI::RHITexture m_FallbackRecvF16Tex;
        RHI::RHITexture m_FallbackUIntSRVTex;
        RHI::RHITexture m_FallbackUIntTex;

        RHI::RHIDescriptorRing m_GfxDescRing;
        RHI::RHIDescriptorRing m_ComputeDescRing;
        RHI::RHIBufferRing m_ConstantRing;
        RHI::RHIBuffer* m_PreparedCB = nullptr;

        std::optional<TerrainHeightfieldBinding> m_Frame;
        bool m_HasActiveVisibleClipmap = false;
        std::vector<PreparedClipmapDraw> m_PreparedDraws;
        std::vector<RHITerrainClipmapConstants> m_ConstantScratch;
    };

} // namespace Kite::Passes
