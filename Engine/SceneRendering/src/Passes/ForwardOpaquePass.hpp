#pragma once

#include "EnvironmentCoordinator.hpp"
#include "PassShaderUtils.hpp"
#include <Kite/FoliageImpostorPass.hpp>
#include <Kite/GPUIndirectCuller.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHILight.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <cstdint>
#include <deque>
#include <optional>
#include <unordered_map>
#include <vector>

namespace Kite {
    class LightingService;
    class LightTextureCache;
    class ReflectionService;
    class MaterialTextureCache;
    class VirtualShadowMapManager;
    struct LightingFrame;
    struct ReflectionFrame;
    struct ReflectionPublication;
}

namespace Kite::Passes {
    struct SceneFrameState;
    class ShadowPass;
    class SceneDrawListBuilder;
    class SkyboxAndResolvePass;

    struct LightingAndShadowsBinding {
        SceneFrameState* FrameState = nullptr;
        MaterialTextureCache* MaterialTextures = nullptr;
        LightingService* LightingSvc = nullptr;
        ReflectionService* ReflectionSvc = nullptr;
        const ReflectionFrame* Reflection = nullptr;
        LightingFrame* OutLightingFrame = nullptr;
        ReflectionFrame* OutReflectionFrame = nullptr;
        std::optional<RenderWorld::SceneIdentity> CaptureSource{};
        LightTextureCache* LightTextures = nullptr;
    };

    struct ForwardOpaqueBinding {
        SceneFrameState* FrameState = nullptr;
        nri::Texture* SceneTargetTexture = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Texture* SceneDepthTexture = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        nri::Pipeline* ActivePipeline = nullptr;
        RenderGraph::Resource SceneColor{};
        RenderGraph::Resource SceneDepth{};
        RenderGraph::Resource ReflectionEnvironment{};
        RenderGraph::Resource ReflectionResponse{};
        RenderGraph::Resource SSSDiffuse{};
        RenderGraph::Resource SSSControl{};
        RenderGraph::Resource SSSCrisp{};
        RenderGraph::Resource DDGIOutput{};
        RenderGraph::Resource DDGIDistanceOutput{};
        RenderGraph::Resource Output{};
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint8_t SampleCount = 1;
        uint32_t Width = 0;
        uint32_t Height = 0;
        ViewPixelRect ViewportPixelRect{};
        bool PreserveColor = false;
        bool PreserveDepth = false;
        bool ClearDepthSubRect = false;
        bool UseSSR = false;
        bool UsePlanarResolve = false;
        bool UseSSS = false;
        bool UseDDGI = false;
        bool UseSurfaceNormal = false;
        bool OpaqueNormalValid = false;
        bool EnableCameraGPUIndirect = false;
        bool Stage1PreOpaqueRan = false;
        bool ForwardDepthPrepassRan = false;
        bool CameraIndirectFoliageOnly = false;
    };

    class ForwardOpaquePass final : public IRenderPass {
    public:
        class PreOpaqueStagePass final : public IRenderPass {
        public:
            explicit PreOpaqueStagePass(ForwardOpaquePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "PreOpaqueReceiverPrep"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            ForwardOpaquePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class ForwardDepthPrepassStagePass final : public IRenderPass {
        public:
            explicit ForwardDepthPrepassStagePass(ForwardOpaquePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "ForwardDepthPrepass"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            ForwardOpaquePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class CameraIndirectCullStagePass final : public IRenderPass {
        public:
            explicit CameraIndirectCullStagePass(ForwardOpaquePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "CameraIndirectCull"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            ForwardOpaquePass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class LightingAndShadowsStagePass final : public IRenderPass {
        public:
            explicit LightingAndShadowsStagePass(ForwardOpaquePass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "LightingAndShadows"; }
            void SetFrameInputs(const LightingAndShadowsBinding& binding) { m_Binding = binding; }
            void ClearFrameInputs() { m_Binding.reset(); }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            ForwardOpaquePass* m_Owner = nullptr;
            std::optional<LightingAndShadowsBinding> m_Binding;
            PassRecorder m_Recorder;
        };

        ForwardOpaquePass() = default;
        ~ForwardOpaquePass() override { Shutdown(); }

        ForwardOpaquePass(const ForwardOpaquePass&) = delete;
        ForwardOpaquePass& operator=(const ForwardOpaquePass&) = delete;

        bool Init(RHI::RHIDevice& device,
                  ShadowPass& shadowPass,
                  EnvironmentCoordinator& envCoordinator);
        void Shutdown();

        bool IsInitialized() const {
            return m_Initialized && m_Pipeline != nullptr && m_PipelineHDR != nullptr &&
                   m_PipelineLayout.IsValid() && m_ActiveSlot < m_Slots.size() &&
                   m_Slots[m_ActiveSlot].DescriptorPool.IsValid() &&
                   m_Slots[m_ActiveSlot].SceneConstantBuffer.IsValid() &&
                   m_Slots[m_ActiveSlot].LightBuffer.IsValid();
        }
        bool BeginFrame();
        void MarkFrameSubmitted(RHI::RHICompletionToken token);
        bool EnsureActiveSlotReady(bool advanceEvenIfCurrentIdle = false);
        void InvalidateBoundIBL();

        LightingAndShadowsStagePass& LightingAndShadowsStage() { return m_LightingStage; }
        PreOpaqueStagePass& PreOpaqueStage() { return m_PreOpaqueStage; }
        ForwardDepthPrepassStagePass& ForwardDepthPrepassStage() { return m_ForwardDepthPrepassStage; }
        CameraIndirectCullStagePass& CameraIndirectCullStage() { return m_CameraIndirectStage; }
        uint32_t GetCameraIndirectBatchCount() const { return m_CameraIndirectActive ? static_cast<uint32_t>(m_IndirectBuckets.size()) : 0u; }
        uint32_t GetCameraIndirectCandidateCount() const { return m_CameraIndirectCandidateCount; }
        uint32_t GetTotalAllocatedDescriptorSetsForTest() const {
            uint32_t total = 0u;
            for (const auto& slot : m_Slots) {
                total += slot.DescriptorPool.GetAllocatedSetCount();
            }
            return total;
        }

        void SetDependencies(ShadowPass* shadowPass,
                             SceneDrawListBuilder* drawListBuilder,
                             SkyboxAndResolvePass* skyboxPass,
                             EnvironmentCoordinator* envCoordinator) {
            m_ShadowPass = shadowPass;
            m_DrawListBuilder = drawListBuilder;
            m_SkyboxPass = skyboxPass;
            m_Environment = envCoordinator;
        }

        void SetFrameInputs(const ForwardOpaqueBinding& binding) { m_Frame = binding; }
        const char* GetName() const override { return "OpaqueAndSky"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        nri::Pipeline* GetOrCreatePipeline(nri::Format colorFormat,
                                           nri::Format depthFormat = nri::Format::D32_SFLOAT,
                                           uint8_t sampleCount = 1,
                                           Kite::SurfaceType surfaceType = Kite::SurfaceType::Opaque,
                                           Kite::CullMode cullMode = Kite::CullMode::None,
                                           bool depthWrite = true,
                                           bool reflectionTerms = false,
                                           bool reverseWinding = false,
                                           bool sssTerms = false,
                                           bool skinned = false,
                                           bool depthEqual = false,
                                           bool enablePDO = false);
        nri::Pipeline* GetOrCreateStage1Pipeline(nri::Format depthFormat = nri::Format::D32_SFLOAT,
                                                 uint8_t sampleCount = 1,
                                                 Kite::CullMode cullMode = Kite::CullMode::None,
                                                 bool reverseWinding = false,
                                                 bool skinned = false,
                                                 bool indirectArena = false);
        nri::Pipeline* GetOrCreateDepthOnlyPipeline(nri::Format depthFormat = nri::Format::D32_SFLOAT,
                                                    uint8_t sampleCount = 1,
                                                    Kite::CullMode cullMode = Kite::CullMode::None,
                                                    bool reverseWinding = false,
                                                    bool skinned = false,
                                                    bool indirectArena = false);
        nri::Pipeline* GetOrCreateDDGICapturePipeline(bool skinned = false);

        RHI::RHIPipelineLayout& GetPipelineLayout() { return m_PipelineLayout; }
        const RHI::RHIPipelineLayout& GetPipelineLayout() const { return m_PipelineLayout; }
        nri::Pipeline* GetPipeline() const { return m_Pipeline; }
        nri::Pipeline* GetHDRPipeline() const { return m_PipelineHDR; }
        const RHI::RHIShaderBytecode& GetVertexShader() const { return m_VertexShader; }
        const RHI::RHIShaderBytecode& GetSkinnedVertexShader() const { return m_VertexShaderSkinned; }
        bool HasValidSSSPixelShaders() const {
            return m_SSSPixelShader.IsValid() && m_ReflectionSSSPixelShader.IsValid();
        }
        RHI::RHISampler& GetSampler() { return m_AnisoSampler; }
        RHI::RHIDescriptorPool& GetDescriptorPool() { return m_Slots[m_ActiveSlot].DescriptorPool; }
        nri::DescriptorSet* GetDefaultDescriptorSet() const { return m_Slots[m_ActiveSlot].DefaultDescriptorSet; }
        nri::DescriptorSet* GetForwardOcclusionDescriptorSet() const { return m_Slots[m_ActiveSlot].ForwardOcclusionDescriptorSet; }
        nri::DescriptorSet* GetDDGICaptureOcclusionSet() const { return m_Slots[m_ActiveSlot].DDGICaptureOcclusionSet; }
        nri::DescriptorSet* GetForwardFogFallbackDescriptorSet() const { return m_Slots[m_ActiveSlot].ForwardFogFallbackDescriptorSet; }
        nri::DescriptorSet* GetSkinningPaletteDescriptorSet() const { return m_Slots[m_ActiveSlot].SkinningPaletteDescriptorSet; }
        nri::DescriptorSet* GetClusteredLightDescriptorSet() const { return m_Slots[m_ActiveSlot].ClusteredLightDescriptorSet; }
        nri::DescriptorSet* GetClusteredLightFallbackDescriptorSet() const { return m_Slots[m_ActiveSlot].ClusteredLightFallbackDescriptorSet; }
        nri::DescriptorSet* GetVSMDescriptorSet() const { return m_Slots[m_ActiveSlot].VSMDescriptorSet; }
        nri::DescriptorSet* GetVSMFallbackDescriptorSet() const { return m_Slots[m_ActiveSlot].VSMFallbackDescriptorSet; }
        nri::DescriptorSet* GetBindlessSpace9DescriptorSet() const { return m_Slots[m_ActiveSlot].BindlessSpace9Set; }
        nri::Descriptor* GetFallbackVSMCBV() const { return m_FallbackVSMCB.GetCBV(); }
        nri::Descriptor* GetFallbackVSMTextureSRV() const { return m_FallbackVSMTexture.GetSRV(); }
        nri::Descriptor* GetFallbackVSMBufferSRV() const { return m_FallbackVSMBuffer.GetSRV(); }
        bool UpdateActiveVSMDescriptors(const VirtualShadowMapManager* vsm);
        bool UpdateActiveBindlessDescriptors();
        bool UpdateActiveSkinningPalette(nri::Descriptor* paletteSRV,
                                         nri::Descriptor* morphDeltaSRV = nullptr,
                                         nri::Descriptor* morphWeightsSRV = nullptr);
        bool SetClusteredLightFallbackSRVs(nri::Descriptor* hdr, nri::Descriptor* grid, nri::Descriptor* indices, nri::Descriptor* lights);
        bool UpdateActiveClusteredLights(nri::Descriptor* hdr, nri::Descriptor* grid, nri::Descriptor* indices, nri::Descriptor* lights);
        std::vector<nri::DescriptorSet*>& GetForwardFogSets() { return m_Slots[m_ActiveSlot].ForwardFogSets; }
        const RHI::RHIBuffer& GetDisabledFogConstantBuffer() const { return m_DisabledFogConstantBuffer; }
        RHI::RHIBuffer& GetDisabledFogConstantBuffer() { return m_DisabledFogConstantBuffer; }
        const RHI::RHIBuffer& GetOpaqueFogConstantBuffer() const { return m_Slots[m_ActiveSlot].OpaqueFogConstantBuffer; }
        RHI::RHIBuffer& GetOpaqueFogConstantBuffer() { return m_Slots[m_ActiveSlot].OpaqueFogConstantBuffer; }
        const RHI::RHIBuffer& GetDefaultInstanceBuffer() const { return m_DefaultInstanceBuffer; }
        RHI::RHIBuffer& GetDefaultInstanceBuffer() { return m_DefaultInstanceBuffer; }
        RHI::RHIBuffer& GetSceneConstantBuffer() { return m_Slots[m_ActiveSlot].SceneConstantBuffer; }
        const RHI::RHIBuffer& GetSceneConstantBuffer() const { return m_Slots[m_ActiveSlot].SceneConstantBuffer; }
        RHI::RHIMultiLightBuffer& GetLightBuffer() { return m_Slots[m_ActiveSlot].LightBuffer; }
        const RHI::RHIMultiLightBuffer& GetLightBuffer() const { return m_Slots[m_ActiveSlot].LightBuffer; }
        RHI::RHIBuffer& GetWindConstantBuffer() { return m_Slots[m_ActiveSlot].WindConstantBuffer; }
        const RHI::RHIBuffer& GetWindConstantBuffer() const { return m_Slots[m_ActiveSlot].WindConstantBuffer; }
        RHI::RHITexture& GetAreaLightLTC() { return m_AreaLightLTC; }
        const RHI::RHITexture& GetAreaLightLTC() const { return m_AreaLightLTC; }

        void InvalidateBoundAtlases() {
            for (auto& slot : m_Slots) {
                slot.BoundLocalAtlas = {};
                slot.BoundCascadeAtlas = {};
            }
        }

    private:
        struct ForwardFrameSlot {
            RHI::RHIDescriptorPool DescriptorPool;
            RHI::RHIBuffer SceneConstantBuffer;
            RHI::RHIMultiLightBuffer LightBuffer;
            RHI::RHIBuffer WindConstantBuffer;
            RHI::RHIBuffer OpaqueFogConstantBuffer;
            RHI::RHIBuffer IndirectMaterialBuffer;
            uint32_t IndirectMaterialCapacity = 0u;
            nri::DescriptorSet* DefaultDescriptorSet = nullptr;
            nri::DescriptorSet* ForwardOcclusionDescriptorSet = nullptr;
            nri::DescriptorSet* DDGICaptureOcclusionSet = nullptr;
            nri::DescriptorSet* ForwardFogFallbackDescriptorSet = nullptr;
            nri::DescriptorSet* SkinningPaletteDescriptorSet = nullptr;
            nri::DescriptorSet* ClusteredLightDescriptorSet = nullptr;
            nri::DescriptorSet* ClusteredLightFallbackDescriptorSet = nullptr;
            nri::DescriptorSet* VSMDescriptorSet = nullptr;
            nri::DescriptorSet* VSMFallbackDescriptorSet = nullptr;
            nri::DescriptorSet* BindlessSpace9Set = nullptr;
            nri::DescriptorSet* IndirectSpace8Set = nullptr;
            std::vector<nri::DescriptorSet*> ForwardFogSets;
            RHI::RHIResourceHandle BoundLocalAtlas{};
            RHI::RHIResourceHandle BoundCascadeAtlas{};
            std::array<RHI::RHIResourceHandle, 3> BoundSkinningSRVs{};
            RHI::RHIResourceHandle BoundIndirectInstanceSRV{};
            RHI::RHIResourceHandle BoundIndirectMaterialSRV{};
            RHI::RHIResourceHandle BoundIndirectFoliageMetaSRV{};
            std::array<RHI::RHIResourceHandle, 3> BoundIBL{};
            std::array<RHI::RHIResourceHandle, 4> BoundClusterLightSRVs{};
            RHI::RHICompletionToken LastUsedToken{};
        };

        struct IndirectDrawBucket {
            uint32_t CullViewSlot = 0u;
            uint32_t CandidateCount = 0u;
            nri::Pipeline* Pipeline = nullptr;
            nri::Pipeline* Stage1Pipeline = nullptr;
            nri::Pipeline* DepthOnlyPipeline = nullptr;
            bool DepthWrite = true;
            nri::Descriptor* MaterialCBV = nullptr;
            nri::DescriptorSet* MaterialSet = nullptr;
            RHI::RHIObjectPushConstants PushConsts{};
        };

        std::array<nri::Descriptor*, 4> m_ClusterFallbackSRVs{};

        bool InitFrameSlot(ForwardFrameSlot& slot, size_t slotIndex);
        static bool IsSlotBusy(RHI::RHIDevice& device, const ForwardFrameSlot& slot);
        bool IsCameraIndirectAvailable() const {
            return m_CameraIndirectCuller.IsValid() &&
                   m_IndirectPipelineLayout.IsValid() &&
                   m_VertexShaderIndirect.IsValid() &&
                   m_PixelShaderIndirect.IsValid() &&
                   m_ReceiverPrepPixelShaderIndirect.IsValid();
        }
        bool CompileShaders(RHI::RHIDevice& device);
        bool CreatePipelineLayout();
        bool CreatePipelineLayoutVariant(RHI::RHIPipelineLayout& outLayout, bool includeIndirectSpace8);
        bool CreateGraphicsPipeline();
        nri::Pipeline* CreateGraphicsPipelineInternal(nri::Format colorFormat,
                                                      nri::Format depthFormat,
                                                      uint8_t sampleCount,
                                                      Kite::SurfaceType surfaceType,
                                                      Kite::CullMode cullMode,
                                                      bool depthWrite,
                                                      bool reflectionTerms,
                                                      bool reverseWinding,
                                                      bool sssTerms,
                                                      bool skinned,
                                                      bool indirectArena,
                                                      bool depthEqual = false,
                                                      bool enablePDO = false);
        bool DeclareForwardSceneReads(RenderGraph& graph, const char* passName, const SceneFrameState& fs);
        uint32_t SyncGrassBendBindlessTexture(const RenderGrassBendMapState& bendMap);
        bool BindCameraIndirectAndDraw(RHI::RHICommandBuffer& commands,
                                       PassRecorder& recorder,
                                       const SceneFrameState& fs,
                                       bool stage1PreOpaque,
                                       bool depthOnlyPrepass,
                                       uint32_t& drawRef,
                                       uint32_t& entityRef,
                                       uint64_t& byteRef,
                                       std::string& outError);

        RHI::RHIDevice* m_Device = nullptr;
        ShadowPass* m_ShadowPass = nullptr;
        SceneDrawListBuilder* m_DrawListBuilder = nullptr;
        SkyboxAndResolvePass* m_SkyboxPass = nullptr;
        EnvironmentCoordinator* m_Environment = nullptr;

        RHI::RHIPipelineLayout m_PipelineLayout;
        RHI::RHIPipelineLayout m_IndirectPipelineLayout;
        RHI::BindlessTierBudget m_Space9Budget{};
        RHI::RHIResourceRef<nri::Pipeline> m_Pipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_PipelineHDR;
        RHI::RHIResourceRef<nri::Pipeline> m_DDGICapturePipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_DDGICapturePipelineSkinned;
        std::unordered_map<uint64_t, RHI::RHIResourceRef<nri::Pipeline>> m_LocalPipelineCache;
        uint64_t m_LocalPipelineCacheEpoch = 0;
        RHI::RHISampler m_AnisoSampler;
        static constexpr size_t kMinForwardSlots = 3;
        static constexpr size_t kMaxForwardSlots = 8;
        std::deque<ForwardFrameSlot> m_Slots;
        size_t m_ActiveSlot = 0;
        bool m_InFrame = false;
        RHI::RHIBuffer m_DisabledFogConstantBuffer;
        RHI::RHIBuffer m_FallbackInstanceDataBuffer;
        RHI::RHIBuffer m_FallbackIndirectMaterialBuffer;
        RHI::RHIBuffer m_FallbackFoliageMetaBuffer;
        RHI::RHIBuffer m_FallbackVSMCB;
        RHI::RHITexture m_FallbackVSMTexture;
        RHI::RHIBuffer m_FallbackVSMBuffer;
        RHI::RHIBuffer m_FallbackMorphDeltaBuffer;
        RHI::RHIBuffer m_FallbackMorphWeightsBuffer;
        RHI::RHITexture m_AreaLightLTC;
        RHI::RHIShaderBytecode m_VertexShader;
        RHI::RHIShaderBytecode m_VertexShaderSkinned;
        RHI::RHIShaderBytecode m_VertexShaderIndirect;
        RHI::RHIShaderBytecode m_PixelShader;
        RHI::RHIShaderBytecode m_ReflectionPixelShader;
        RHI::RHIShaderBytecode m_SSSPixelShader;
        RHI::RHIShaderBytecode m_ReflectionSSSPixelShader;
        RHI::RHIShaderBytecode m_PixelShaderPDO;
        RHI::RHIShaderBytecode m_ReflectionPixelShaderPDO;
        RHI::RHIShaderBytecode m_SSSPixelShaderPDO;
        RHI::RHIShaderBytecode m_ReflectionSSSPixelShaderPDO;
        RHI::RHIShaderBytecode m_PixelShaderIndirect;
        RHI::RHIShaderBytecode m_ReflectionPixelShaderIndirect;
        RHI::RHIShaderBytecode m_SSSPixelShaderIndirect;
        RHI::RHIShaderBytecode m_ReflectionSSSPixelShaderIndirect;
        RHI::RHIShaderBytecode m_ReceiverPrepPixelShader;
        RHI::RHIShaderBytecode m_ReceiverPrepPixelShaderIndirect;
        RHI::RHIShaderBytecode m_DepthOnlyPixelShader;
        RHI::RHIShaderBytecode m_DepthOnlyPixelShaderIndirect;
        RHI::RHIShaderBytecode m_DDGICapturePixelShader;
        RHI::RHIBuffer m_DefaultInstanceBuffer;
        GPUIndirectCuller m_CameraIndirectCuller;
        std::unique_ptr<FoliageImpostorPass> m_FoliageImpostorPass;
        std::vector<IndirectDrawBucket> m_IndirectBuckets;
        uint32_t m_CameraIndirectCandidateCount = 0u;
        bool m_CameraIndirectActive = false;
        bool m_CameraIndirectPreparedThisFrame = false;
        RHI::BindlessResourceHandle m_GrassBendBindlessHandle{};
        const RHI::RHITexture* m_GrassBendBoundTexPtr = nullptr;
        nri::Descriptor* m_GrassBendBoundSRV = nullptr;
        uint32_t m_GrassBendSpace9TexIndex = UINT32_MAX;
        uint64_t m_GrassBendBindlessEpoch = 0ull;

        bool m_Initialized = false;
        std::optional<ForwardOpaqueBinding> m_Frame;
        PassRecorder m_Recorder;
        LightingAndShadowsStagePass m_LightingStage{*this};
        PreOpaqueStagePass m_PreOpaqueStage{*this};
        ForwardDepthPrepassStagePass m_ForwardDepthPrepassStage{*this};
        CameraIndirectCullStagePass m_CameraIndirectStage{*this};
    };
}
