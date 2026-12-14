#pragma once

#include "DDGIPass.hpp"
#include <Kite/MeshCulling.hpp>
#include "PassShaderUtils.hpp"
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/DDGIShaderConstants.hpp>
#include <Kite/FroxelShaderConstants.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/ReflectionService.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/ShaderPropertyReflection.hpp>
#include <Kite/ViewContext.hpp>
#include <entt/entity/entity.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {
    class UnifiedGeometryArena;
}

namespace Kite::Passes {
    struct CaptureFeedbackFilter {
        const nri::Texture* PlanarTargetColor = nullptr;
        const nri::Texture* CaptureCandidateCubemap = nullptr;
        std::span<const RHI::RHIResourceHandle> DynamicCaptureTextures{};

        bool IsFeedbackTexture(const RHI::RHITexture& texture) const {
            if (PlanarTargetColor && PlanarTargetColor == texture.GetNative()) return true;
            if (CaptureCandidateCubemap && CaptureCandidateCubemap == texture.GetNative()) return true;
            const auto handle = texture.GetHandle();
            for (const auto& candidate : DynamicCaptureTextures) {
                if (handle == candidate) return true;
            }
            return false;
        }
    };

    struct ResolvedSkinMotionHistory {
        glm::mat4 PrevWorldTransform{ 0.0f };
        bool Valid = false;
    };

    struct SkinningFrameData {
        const RHI::RHIBuffer* PaletteBuffer = nullptr;
        nri::Descriptor* PaletteSRV = nullptr;
        nri::Descriptor* MorphDeltaArenaSRV = nullptr;
        nri::Descriptor* MorphActiveWeightsSRV = nullptr;
        const RHI::RHIBuffer* DrawConstantsBuffer = nullptr;
        nri::Descriptor* DrawConstantsCBV = nullptr;
        nri::DescriptorSet* ForwardSkinningSet = nullptr;
        uint64_t PoolSlotGeneration = 0;
        std::vector<RHI::RHISkinPaletteAllocation> SkinAllocations;
        std::vector<ResolvedSkinMotionHistory> MotionHistory;
        std::vector<LODSelectionResult> LODSelections;
        bool HasActiveSkins = false;
    };

    struct DrawItem {
        std::shared_ptr<const RHI::RHIMeshView> Mesh;
        std::shared_ptr<const RHI::RHISkinnedMeshView> SkinnedMesh;
        uint32_t LODIndex = 0;
        uint32_t SubmeshIndex = 0;
        uint32_t SkinIndex = 0;
        uint32_t SkinDrawCBOffset = 0;
        uint32_t SkinCurrPaletteOffset = 0;
        uint32_t SkinPrevPaletteOffset = 0;
        uint32_t SkinJointCount = 0;
        uint32_t SkinFlags = 0;
        uint32_t WorldMeshIndex = UINT32_MAX;
        UUID StableUUID = 0;
        RHI::RHIObjectPushConstants PushConsts;
        glm::vec4 LODDitherParams{ 0.0f };
        glm::mat4 PrevWorldTransform{ 1.0f };
        uint64_t ContinuityEpoch = 0;
        bool HasSkinMotionHistory = false;
        bool ResetStaticMotion = false;
        bool IsSkinned = false;
        Kite::SurfaceType SurfaceType = Kite::SurfaceType::Opaque;
        Kite::CullMode CullMode = Kite::CullMode::None;
        bool DepthWrite = true;
        float DistanceSq = 0.0f;
        int RenderQueue = 2000;
        uint64_t BaseSurfaceGeneration = 0;
        float SubsurfaceObjectKey = 0.0f;
        ResolvedSurface Surface;
        uint32_t DrawResourceIndex = 0;
        nri::Pipeline* PreparedPipeline = nullptr;
        RHI::RHIResourceLease PipelineLease;
        uint32_t DecalReceiverMask = 0xFFFFFFFFu;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        uint32_t Stage1FallbackBuiltinResourceIndex = UINT32_MAX;
        nri::Pipeline* Stage1PreparedPipeline = nullptr;
        RHI::RHIResourceLease Stage1PipelineLease;
        bool UseCustomShader = false;
        bool UseBindlessMaterialGraph = false;
        uint32_t BindlessParamByteOffset = 0u;
        uint32_t BindlessInstanceRecordByteOffset = 0u;
        bool HandledByVisibilityBuffer = false;
        bool HandledByGPUIndirect = false;
        bool SkipStage1OrDepthPrepass = false;
        std::shared_ptr<const CustomReadyGeneration> CustomGeneration;
        uint64_t TextureOverrideKey = 0ull;
        PackedMaterialResultData PackedConstants;
        std::vector<TextureRequest> TextureRequests;
        entt::entity DiagnosticEntity = entt::null;
    };

    struct MaterialDrawResources {
        RHI::RHIBuffer Constants;
        nri::DescriptorSet* Set = nullptr;
        std::array<std::shared_ptr<const RHI::RHITexture>, static_cast<size_t>(RHI::RHITextureSlot::Count)> Textures;
        bool IsReactive = false;
    };

    struct CustomDrawResources {
        struct alignas(16) BindlessGraphPushConstants {
            glm::uvec4 DrawMeta{0u}; // x = InstanceRecordBaseByteOffset
        };
        static_assert(sizeof(BindlessGraphPushConstants) == 16u,
                      "BindlessGraphPushConstants must match HLSL 16-byte root constant block");

        struct alignas(16) BindlessDrawInstanceRecord {
            glm::mat4 Model{1.0f};
            glm::uvec4 DrawMeta{0u, 0u, 1u, 0u}; // x=ParamByteOffset, y=DecalReceiverMask, z=ReceiverClass, w=Reserved
        };
        static_assert(sizeof(BindlessDrawInstanceRecord) == 80u,
                      "BindlessDrawInstanceRecord must match HLSL 80-byte param heap record");

        std::vector<RHI::RHIBuffer> ConstantBuffers;
        RHI::RHIBuffer DecalReceiverCB;
        std::vector<nri::DescriptorSet*> Sets;
        std::vector<nri::DescriptorSet*> Stage1Sets;
        nri::Pipeline* Stage1Pipeline = nullptr;
        const RHI::RHIPipelineLayout* Stage1Layout = nullptr;
        RHI::RHIResourceLease Stage1PipelineLease;
        bool Stage1UsesFallback = false;
        bool Stage1UsesBindless = false;
        nri::Pipeline* BindlessIndirectPipeline = nullptr;
        nri::Pipeline* Stage1BindlessIndirectPipeline = nullptr;
        std::vector<std::shared_ptr<const RHI::RHITexture>> Textures;
        std::shared_ptr<const CustomReadyGeneration> Generation;
    };

    struct MaterialFeedbackRecord {
        std::vector<ShaderPropertyInstance> Properties;
        uint64_t Generation = 0;
    };

    struct CulledMaterialRecord {
        entt::entity DiagnosticEntity = entt::null;
        bool Transparent = false;
        bool UseCustomShader = false;
        ResolvedSurface Surface;
        std::vector<TextureRequest> TextureRequests;
    };

    enum class BindlessCustomBatchMode : uint8_t {
        None = 0,
        InstancedSameMesh = 1,
        IndirectArena = 2
    };

    struct OpaqueBatch {
        uint32_t StartIndex = 0;
        uint32_t Count = 0;
        RHI::RHIBuffer* InstanceCB = nullptr; // Non-null when Count > 1 (b9 hardware instancing)
        BindlessCustomBatchMode BindlessMode = BindlessCustomBatchMode::None;
        uint32_t BindlessInstanceTableByteOffset = 0u;
        RHI::RHIBuffer* IndirectArgBuffer = nullptr;
        RHI::RHIBuffer* InstanceSlotBuffer = nullptr;
        UnifiedGeometryArena* GeometryArena = nullptr;
        nri::Pipeline* IndirectPipeline = nullptr;
        nri::Pipeline* Stage1IndirectPipeline = nullptr;
    };

    struct DrawBatchTelemetry {
        uint32_t TotalOpaqueCandidates = 0;
        uint32_t CulledOpaqueCount = 0;
        uint32_t TotalTransparentCandidates = 0;
        uint32_t CulledTransparentCount = 0;
        uint32_t OpaqueBatchCount = 0;
        uint32_t OpaqueInstancedDrawsSaved = 0;
        uint32_t BindlessCustomSpace0Updates = 0;
        uint32_t BindlessCustomBatchedDrawCalls = 0;
        uint32_t BindlessCustomCollapsedDraws = 0;
        MeshCullStats MeshCulling;
    };

    struct SceneDrawList {
        std::vector<DrawItem> OpaqueQueue;
        std::vector<DrawItem> TransparentQueue;
        std::vector<DrawItem> DDGIOpaqueCulledQueue;
        std::vector<CulledMaterialRecord> CulledMaterialRecords;
        std::vector<OpaqueBatch> OpaqueBatches;
        DrawBatchTelemetry Stats{};
    };

    struct BuiltinMaterialBindContext {
        MaterialTextureCache* MaterialTextures = nullptr;
        CaptureFeedbackFilter FeedbackFilter{};
        RHI::RHIDescriptorPool* ForwardDescriptorPool = nullptr;
        nri::Descriptor* IrradianceSRV = nullptr;
        nri::Descriptor* PrefilterSRV = nullptr;
        nri::Descriptor* BrdfLUTSRV = nullptr;
        RHI::RHITexture* OpaqueSceneColor = nullptr;
        RHI::RHITexture* OpaqueSceneDepth = nullptr;
        nri::Descriptor* CascadeShadowSRV = nullptr;
        nri::Descriptor* LocalShadowSRV = nullptr;
        uint32_t Width = 0;
        uint32_t Height = 0;
    };

    struct SceneDrawPrepareContext {
        const RHI::RHIDevice* Device = nullptr;
        MaterialTextureCache* MaterialTextures = nullptr;
        CaptureFeedbackFilter FeedbackFilter{};
        const RHI::RHIPipelineLayout* ForwardPipelineLayout = nullptr;
        RHI::RHIDescriptorPool* ForwardDescriptorPool = nullptr;
        nri::Pipeline* DefaultPipelineSDR = nullptr;
        nri::Pipeline* DefaultPipelineHDR = nullptr;
        std::function<nri::Pipeline*(nri::Format, nri::Format, uint8_t, SurfaceType, CullMode, bool, bool, bool, bool, bool, bool, bool)> CreateBuiltinPipeline;
        std::function<nri::Pipeline*(nri::Format, uint8_t, CullMode, bool, bool)> Stage1CreateBuiltinPipeline;
        std::function<nri::Pipeline*(nri::Format, uint8_t, CullMode, bool, bool)> DepthOnlyCreateBuiltinPipeline;
        bool Stage1PreOpaqueActive = false;
        bool DepthPrepassActive = false;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint8_t SampleCount = 1;
        bool UseSSR = false;
        bool UsePlanarResolve = false;
        bool UseSSS = false;
        bool UseFog = false;
        bool UseGTAO = false;
        bool UseDDGI = false;
        bool UseRTShadows = false;
        bool ReverseWinding = false;
        RHI::RHITexture* OpaqueSceneColor = nullptr;
        RHI::RHITexture* OpaqueSceneDepth = nullptr;
        nri::Descriptor* LightCBV = nullptr;
        nri::Descriptor* CascadeShadowCBV = nullptr;
        nri::Descriptor* LocalShadowCBV = nullptr;
        nri::Descriptor* ReflectionProbeCBV = nullptr;
        nri::Descriptor* ActiveForwardDDGICBV = nullptr;
        nri::Descriptor* WindCBV = nullptr;
        nri::Descriptor* DisabledFogCBV = nullptr;
        nri::Descriptor* TransparentFogCBV = nullptr;
        nri::Descriptor* AdditiveFogCBV = nullptr;
        nri::Descriptor* FroxelIntegratedSRV = nullptr;
        nri::Descriptor* FroxelResolvedSRV = nullptr;
        nri::Descriptor* CloudShadowSRV = nullptr;
        nri::Descriptor* AerialPerspectiveSRV = nullptr;
        nri::Descriptor* AerialTransmittanceSRV = nullptr;
        nri::Descriptor* GTAOResolvedSRV = nullptr;
        nri::Descriptor* RTShadowMaskSRV = nullptr;
        RHI::RHITexture* AreaLightLTC = nullptr;
        nri::Descriptor* DDGIIrradianceSRV = nullptr;
        nri::Descriptor* DDGIDistanceSRV = nullptr;
        nri::Descriptor* DecalDBufferBaseColorSRV = nullptr;
        nri::Descriptor* DecalDBufferNormalSRV = nullptr;
        nri::Descriptor* DecalDBufferRoughMetalSRV = nullptr;
        std::span<const std::shared_ptr<RHI::RHITexture>> ActiveReflectionProbePrefilters{};
        std::span<const std::shared_ptr<RHI::RHITexture>> ActiveReflectionProbeOctahedrals{};
        nri::Descriptor* IrradianceSRV = nullptr;
        nri::Descriptor* PrefilterSRV = nullptr;
        nri::Descriptor* BrdfLUTSRV = nullptr;
        nri::Descriptor* CascadeShadowSRV = nullptr;
        nri::Descriptor* LocalShadowSRV = nullptr;
        nri::Descriptor* SkinningPaletteSRV = nullptr;
        nri::Descriptor* MorphDeltaArenaSRV = nullptr;
        nri::Descriptor* MorphActiveWeightsSRV = nullptr;
        nri::Descriptor* SkinDrawConstantsCBV = nullptr;
        nri::Descriptor* ClusterHeaderSRV = nullptr;
        nri::Descriptor* ClusterGridSRV = nullptr;
        nri::Descriptor* ClusterIndicesSRV = nullptr;
        nri::Descriptor* ClusterLightsSRV = nullptr;
        nri::Descriptor* VSMReceiverCBV = nullptr;
        nri::Descriptor* VSMPhysicalPagesSRV = nullptr;
        nri::Descriptor* VSMPageTableSRV = nullptr;
        nri::Descriptor* VSMViewsSRV = nullptr;
        nri::Descriptor* FallbackVSMCBV = nullptr;
        nri::Descriptor* FallbackVSMPhysicalPagesSRV = nullptr;
        nri::Descriptor* FallbackVSMBufferSRV = nullptr;
        bool EnableBindlessMaterials = false;
        bool* AnyBindlessGraphDraws = nullptr;
        uint32_t* BindlessGraphDrawCount = nullptr;
        uint32_t* BindlessGraphFallbackCount = nullptr;
        uint32_t Width = 0;
        uint32_t Height = 0;
    };

    struct ForwardDrawBindState {
        const RHI::RHIPipelineLayout* ForwardPipelineLayout = nullptr;
        RHI::RHIDescriptorPool* ForwardDescriptorPool = nullptr;
        nri::Descriptor* SceneCBV = nullptr;
        nri::Descriptor* LightCBV = nullptr;
        nri::Descriptor* CascadeShadowCBV = nullptr;
        nri::Descriptor* LocalShadowCBV = nullptr;
        nri::Descriptor* ReflectionProbeCBV = nullptr;
        nri::Descriptor* ActiveForwardFogCBV = nullptr;
        nri::Descriptor* ActiveForwardDDGICBV = nullptr;
        nri::Descriptor* DefaultInstanceCBV = nullptr;
        nri::DescriptorSet* ForwardOcclusionSet = nullptr;
        nri::DescriptorSet* ActiveForwardFogSet = nullptr;
        nri::DescriptorSet* SkinningPaletteSet = nullptr;
        nri::Descriptor* SkinDrawConstantsCBV = nullptr;
        nri::DescriptorSet* ClusteredLightSet = nullptr;
        nri::DescriptorSet* VSMDescriptorSet = nullptr;
        nri::DescriptorSet* BindlessSpace9Set = nullptr;
    };

    class SceneDrawListBuilder {
    public:
        SceneDrawListBuilder();
        ~SceneDrawListBuilder();

        SceneDrawListBuilder(const SceneDrawListBuilder&) = delete;
        SceneDrawListBuilder& operator=(const SceneDrawListBuilder&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool IsInitialized() const { return m_Initialized; }

        void BeginView(bool clearDiagnosticsAndFeedback = true);
        void SelectForwardSlot(size_t slotIndex, size_t minSlotCount);
        bool ResetCustomDescriptorPool();
        void StampCompletion(RHI::RHICompletionToken token);

        static bool DeclareMesh(RenderGraph& graph, const RHI::RHIDevice& device, std::string_view pass, const RHI::RHIMeshView& mesh);
        static bool DeclareSkinnedMesh(RenderGraph& graph, const RHI::RHIDevice& device, std::string_view pass, const RHI::RHISkinnedMeshView& mesh);

        void FilterCustomCapabilities(const RenderWorld& world,
                                      CustomProgramCache& cache,
                                      const RHI::RHIDevice& device,
                                      bool& ioUseSSR,
                                      bool& ioUsePlanarResolve,
                                      bool& ioUseSSS,
                                      bool& ioUseSurfaceNormal,
                                      bool hasValidNormalTarget,
                                      ViewContext& viewCtx,
                                      const RenderViewOverrides* overrides = nullptr) const;

        bool BuildQueues(const RenderWorld& world,
                         const PerspectiveCamera& camera,
                         const RHI::RHISceneConstants& sceneConstants,
                         bool useSSS,
                         bool retainCulledForDDGI,
                         CustomProgramCache& cache,
                         const RHI::RHIDevice& device,
                         ViewContext& viewCtx,
                         SceneDrawList& outList,
                         std::string* outFailureDiagnostic,
                         const RenderViewOverrides* overrides = nullptr,
                         const SkinningFrameData* skinning = nullptr,
                         bool captureActive = false);

        static void SortOpaqueQueue(SceneDrawList& list);
        static void SortTransparentQueue(SceneDrawList& list);
        bool PrepareOpaqueBatches(ViewContext& viewCtx, SceneDrawList& list);
        static bool DeclareOpaqueBatches(RenderGraph& graph, std::string_view passName, const SceneDrawList& list);
        static bool DeclarePreOpaqueBatches(RenderGraph& graph, std::string_view passName, const SceneDrawList& list);

        bool PopulateBuiltinMaterialResource(ResolvedSurface& surface,
                                             MaterialDrawResources& resource,
                                             bool refractionReady,
                                             const BuiltinMaterialBindContext& ctx,
                                             const RHI::RHIObjectPushConstants* cutoutParams = nullptr,
                                             float subsurfaceObjectKey = 0.0f,
                                             const glm::vec4& lodDitherParams = glm::vec4(0.0f),
                                             uint32_t decalReceiverMask = 0xFFFFFFFFu,
                                             bool isSkinned = false,
                                             uint32_t lightChannelMask = 0xFFFFFFFFu) const;

        bool PrepareQueueResources(RenderGraph& graph,
                                   std::string_view passName,
                                   std::vector<DrawItem>& queue,
                                   bool refractionReady,
                                   const SceneDrawPrepareContext& ctx,
                                   ViewContext& viewCtx,
                                   std::string* outError);

        bool PrepareExternalBuiltinMaterial(RenderGraph& graph,
                                            const RenderMaterialData& matData,
                                            const SceneDrawPrepareContext& ctx,
                                            uint32_t& outDrawResourceIndex,
                                            ResolvedSurface& outSurface,
                                            RHI::RHIObjectPushConstants& outPushConsts,
                                            std::string* outError);

        bool FinalizeCulledMaterialRecords(SceneDrawList& list,
                                           bool includeTransparent,
                                           const SceneDrawPrepareContext& ctx,
                                           ViewContext& viewCtx) const;

        bool BuildDDGICaptureDraws(std::span<DrawItem> opaqueQueue,
                                   std::span<DrawItem> culledOpaqueQueue,
                                   const BuiltinMaterialBindContext& ctx,
                                   const RHI::RHIPipelineLayout& forwardLayout,
                                   RHI::RHIDescriptorPool& forwardPool,
                                   std::vector<DDGICaptureDraw>& outDraws,
                                   std::string* outError,
                                   bool useCoarseLOD = true);

        bool RenderDrawItem(RHI::RHICommandBuffer& commands,
                            const DrawItem& item,
                            const ForwardDrawBindState& state,
                            PassRecorder& recorder,
                            uint32_t& ioDrawCallCount,
                            uint32_t& ioRenderedEntityCount,
                            uint64_t& ioStreamedTransformBytes) const;

        bool RenderOpaqueBatches(RHI::RHICommandBuffer& commands,
                                 const SceneDrawList& list,
                                 const ForwardDrawBindState& state,
                                 PassRecorder& recorder,
                                 uint32_t& ioDrawCallCount,
                                 uint32_t& ioRenderedEntityCount,
                                 uint64_t& ioStreamedTransformBytes) const;

        bool RenderPreOpaqueBatches(RHI::RHICommandBuffer& commands,
                                    const SceneDrawList& list,
                                    const ForwardDrawBindState& state,
                                    PassRecorder& recorder,
                                    uint32_t& ioDrawCallCount,
                                    uint32_t& ioRenderedEntityCount,
                                    uint64_t& ioStreamedTransformBytes) const;

        bool RenderDepthPrepassBatches(RHI::RHICommandBuffer& commands,
                                       const SceneDrawList& list,
                                       const ForwardDrawBindState& state,
                                       PassRecorder& recorder,
                                       uint32_t& ioDrawCallCount,
                                       uint32_t& ioRenderedEntityCount,
                                       uint64_t& ioStreamedTransformBytes) const;

        bool RenderTransparentQueue(RHI::RHICommandBuffer& commands,
                                    const SceneDrawList& list,
                                    const ForwardDrawBindState& state,
                                    PassRecorder& recorder,
                                    uint32_t& ioDrawCallCount,
                                    uint32_t& ioRenderedEntityCount,
                                    uint64_t& ioStreamedTransformBytes) const;

        bool UpdateAllMaterialTextures(RHI::RHIDescriptorPool& forwardPool,
                                       nri::DescriptorSet* defaultSet,
                                       uint32_t rangeIndex,
                                       uint32_t baseSlot,
                                       std::span<nri::Descriptor* const> descriptors) const;

        bool UpdateAllMaterialTexture(RHI::RHIDescriptorPool& forwardPool,
                                      nri::DescriptorSet* defaultSet,
                                      uint32_t rangeIndex,
                                      uint32_t slot,
                                      nri::Descriptor* srv) const;

        void ObserveMaterialGeneration(const SceneDrawList& list,
                                       bool includeTransparent,
                                       ViewContext& viewCtx,
                                       bool useTAA,
                                       float jitterX,
                                       float jitterY,
                                       TemporalHistorySelection& ioTemporalSelection);

        void PublishMaterialFeedback(Scene& scene, const RenderWorld& world) const;

        nri::DescriptorSet* GetMaterialSet(const DrawItem& item) const;
        const MaterialDrawResources* GetMaterialDraw(size_t index) const {
            const auto& draws = ActiveMaterialDraws();
            return index < draws.size() ? draws[index].get() : nullptr;
        }
        const CustomDrawResources* GetCustomDraw(size_t index) const {
            const auto& customDraws = ActiveCustomDraws();
            return index < customDraws.size() ? customDraws[index].get() : nullptr;
        }
        size_t GetMaterialDrawCount() const { return ActiveMaterialDraws().size(); }
        size_t GetCustomDrawCount() const { return ActiveCustomDraws().size(); }
        void SetGeometryArena(UnifiedGeometryArena* geometryArena) { m_GeometryArena = geometryArena; }
        UnifiedGeometryArena* GetGeometryArena() const { return m_GeometryArena; }
        uint32_t GetLastBindlessCustomSpace0Updates() const { return m_LastBindlessCustomSpace0Updates; }
        RHI::RHIDescriptorPool& GetCustomDescriptorPool() { return *m_CustomDescriptorRing.GetActivePool(); }

        std::unordered_map<uint32_t, std::string>& MaterialDiagnostics() { return m_MaterialDiagnostics; }
        const std::unordered_map<uint32_t, std::string>& GetMaterialDiagnostics() const { return m_MaterialDiagnostics; }
        std::unordered_map<uint32_t, MaterialFeedbackRecord>& MaterialFeedback() { return m_MaterialFeedback; }
        const std::unordered_map<uint32_t, MaterialFeedbackRecord>& GetMaterialFeedback() const { return m_MaterialFeedback; }

    private:
        struct FrameScratch;
        FrameScratch& GetFrameScratch();
        struct ForwardMaterialArena {
            std::vector<std::unique_ptr<MaterialDrawResources>> MaterialDraws;
            std::vector<std::unique_ptr<MaterialDrawResources>> DDGICaptureDraws;
        };

        std::vector<std::unique_ptr<MaterialDrawResources>>& ActiveMaterialDraws();
        const std::vector<std::unique_ptr<MaterialDrawResources>>& ActiveMaterialDraws() const;
        std::vector<std::unique_ptr<MaterialDrawResources>>& ActiveDDGICaptureDraws();
        const std::vector<std::unique_ptr<MaterialDrawResources>>& ActiveDDGICaptureDraws() const;
        std::vector<std::unique_ptr<CustomDrawResources>>& ActiveCustomDraws();
        const std::vector<std::unique_ptr<CustomDrawResources>>& ActiveCustomDraws() const;
        bool RenderOpaqueBatchesInternal(RHI::RHICommandBuffer& commands,
                                         const SceneDrawList& list,
                                         const ForwardDrawBindState& state,
                                         PassRecorder& recorder,
                                         bool stage1PreOpaque,
                                         uint32_t& ioDrawCallCount,
                                         uint32_t& ioRenderedEntityCount,
                                         uint64_t& ioStreamedTransformBytes) const;

        bool PrepareBindlessCustomParamBlock(const CustomReadyGeneration& generation,
                                             const uint32_t* texIndices8,
                                             const uint32_t* smpIndices8,
                                             const PackedMaterialResultData& packedConstants,
                                             bool hasTextureRequests,
                                             entt::entity entity,
                                             uint32_t submeshIndex,
                                             UUID stableUUID,
                                             uint32_t& outParamByteOffset,
                                             bool& outNeedsHeapFlush);
        bool PrepareBindlessCustomInstanceRecord(const CustomDrawResources::BindlessDrawInstanceRecord& record,
                                                 uint64_t generationID,
                                                 entt::entity entity,
                                                 uint32_t submeshIndex,
                                                 UUID stableUUID,
                                                 uint32_t drawFallbackIndex,
                                                 uint32_t& outRecordByteOffset,
                                                 bool& outNeedsHeapFlush);
        bool PrepareBindlessCustomInstanceTable(const CustomDrawResources::BindlessDrawInstanceRecord* records,
                                                uint32_t count,
                                                uint64_t generationID,
                                                entt::entity firstEntity,
                                                uint64_t batchSalt,
                                                uint32_t& outTableByteOffset,
                                                bool& outNeedsHeapFlush);
        bool EnsureBindlessInstanceSlotBuffer(uint32_t minInstances);
        RHI::RHIBuffer* PrepareBindlessIndirectArgBuffer(const nri::DrawIndexedDesc* args, uint32_t count);
        bool TryBuildBindlessCustomBatch(size_t startIndex,
                                         SceneDrawList& list,
                                         size_t& outEndIndex,
                                         OpaqueBatch& outBatch);
        void CleanupBindlessCustomParamCache(bool releaseFromRegistry);

        struct BindlessParamHeapEntry {
            RHI::BindlessResourceHandle ParamHandle{};
            uint32_t PayloadBytes = 0u;
            uint64_t PayloadHash = 0ull;
            uint64_t LastUsedFrame = 0ull;
        };

        struct IndirectArgBufferSlot {
            std::unique_ptr<RHI::RHIBuffer> Buffer;
            uint64_t DescHash = 0ull;
            uint32_t CapacityDraws = 0u;
        };

        std::vector<ForwardMaterialArena> m_ForwardArenas;
        size_t m_ActiveForwardArena = 0;
        struct CustomSetSlotKey {
            const RHI::RHIPipelineLayout* Layout = nullptr;
            uint64_t GenerationID = 0ull;
            uint32_t SetIndex = 0u;
            bool operator==(const CustomSetSlotKey&) const = default;
        };
        struct CustomSetSlotKeyHash {
            size_t operator()(const CustomSetSlotKey& k) const noexcept {
                size_t h = std::hash<const void*>{}(k.Layout);
                h ^= std::hash<uint64_t>{}(k.GenerationID) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<uint32_t>{}(k.SetIndex) + 0x9e3779b9 + (h << 6) + (h >> 2);
                return h;
            }
        };
        struct ReusableCustomSetBucket {
            std::vector<nri::DescriptorSet*> Sets;
            size_t Cursor = 0u;
        };
        struct CachedSpace9Set {
            nri::DescriptorSet* Set = nullptr;
            uint64_t ResourceGeneration = 0ull;
            RHI::RHIResourceHandle ParamHeapHandle{};
            uint64_t BindlessInitGeneration = 0ull;
        };
        std::unordered_map<uint64_t, BindlessParamHeapEntry> m_BindlessParamBlockCache;
        std::unordered_map<uint64_t, BindlessParamHeapEntry> m_BindlessInstanceRecordCache;
        std::unordered_map<uint64_t, BindlessParamHeapEntry> m_BindlessInstanceTableCache;
        UnifiedGeometryArena* m_GeometryArena = nullptr;
        RHI::RHIBuffer m_BindlessInstanceSlotBuffer;
        uint32_t m_BindlessInstanceSlotCapacity = 0u;
        std::vector<std::vector<IndirectArgBufferSlot>> m_BindlessIndirectArgSlots;
        uint32_t m_BindlessIndirectArgCursor = 0u;
        uint64_t m_BindlessParamCacheEpoch = 0ull;
        uint64_t m_BindlessParamCacheInitGen = 0ull;
        uint64_t m_BindlessParamFrameSeq = 0ull;
        struct CachedSpace1SetKey {
            uint64_t GenerationID = 0ull;
            uint64_t TextureOverrideKey = 0ull;
            const RHI::RHIPipelineLayout* Layout = nullptr;
            uint32_t SetIndex = 0u;
            bool operator==(const CachedSpace1SetKey&) const = default;
        };
        struct CachedSpace1SetKeyHash {
            size_t operator()(const CachedSpace1SetKey& k) const noexcept {
                size_t h = std::hash<uint64_t>{}(k.GenerationID);
                h ^= std::hash<uint64_t>{}(k.TextureOverrideKey) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<const void*>{}(k.Layout) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<uint32_t>{}(k.SetIndex) + 0x9e3779b9 + (h << 6) + (h >> 2);
                return h;
            }
        };
        std::vector<std::vector<std::unique_ptr<CustomDrawResources>>> m_CustomDrawSlots;
        std::vector<std::unordered_map<CustomSetSlotKey, CachedSpace9Set, CustomSetSlotKeyHash>> m_CustomSpace9Sets;
        std::vector<std::unordered_map<CustomSetSlotKey, ReusableCustomSetBucket, CustomSetSlotKeyHash>> m_CustomReusableSets;
        std::vector<std::unordered_map<CachedSpace1SetKey, nri::DescriptorSet*, CachedSpace1SetKeyHash>> m_CustomSpace1Sets;
        uint64_t m_CustomPoolDeviceEpoch = 0ull;
        RHI::RHIDescriptorRing m_CustomDescriptorRing;
        RHI::RHISampler m_CustomSampler;
        RHI::RHISampler m_CustomShadowSampler;
        std::map<ShaderSamplerPolicy, RHI::RHISampler> m_CustomPolicySamplers;

        std::unordered_map<uint32_t, std::string> m_MaterialDiagnostics;
        std::unordered_map<uint32_t, MaterialFeedbackRecord> m_MaterialFeedback;

        struct CustomCapabilityCacheEntry {
            bool Valid = false;
            uint64_t DeviceEpoch = 0ull;
            uint64_t SceneInstanceID = 0ull;
            uint64_t SceneLifetimeEpoch = 0ull;
            uint64_t SceneRevision = 0ull;
            uint64_t ViewSceneRevision = 0ull;
            uint64_t SourceGeneration = 0ull;
            uint64_t ContentRevision = 0ull;
            size_t MaterialCount = 0u;
            size_t SkinCount = 0u;
            uintptr_t OverridePtr = 0u;
            bool HasCustomMaterials = false;
            bool HasCustomDisablingReflection = false;
            bool HasCustomDisablingSSS = false;
        };
        mutable CustomCapabilityCacheEntry m_CustomCapabilityCache{};
        std::unique_ptr<FrameScratch> m_FrameScratch;

        size_t m_MaterialDrawCursor = 0;
        size_t m_CustomDrawCursor = 0;
        mutable uint32_t m_LastBindlessCustomSpace0Updates = 0u;
        bool m_Initialized = false;
    };
}
