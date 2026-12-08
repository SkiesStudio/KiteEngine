#pragma once

#include <Kite/Export.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/VisBufferBinningData.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/WindRenderTypes.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIIndirectCommandBatch.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct VisibilityBufferPassDesc {
        uint32_t FrameSlotCount = 3u;
        uint32_t MaxDrawRecords = 4096u;
        std::string DebugName   = "VisibilityBufferPass";
        bool     EnableMaterialBinning = false;
        uint32_t BinningTileCapacity = kVisBinDefaultTileCapacity;
    };

    struct VisRasterDrawItem {
        uint32_t IndexCount = 0u;
        uint32_t InstanceCount = 1u;
        uint32_t FirstIndex = 0u;
        int32_t  BaseVertex = 0;
        uint32_t DrawRecordIndex = 0u;
        CullMode Cull = CullMode::Back;
        bool     ReverseWinding = false;
    };

    struct VisResolveDispatchInputs {
        VisResolveConstants ResolveConstants{};

        const RHI::RHITexture* VisBuffer = nullptr;            // RG32_UINT SRV
        const RHI::RHITexture* SceneDepth = nullptr;           // D32_FLOAT / depth SRV
        const RHI::RHITexture* PrevCorrespondence = nullptr;   // R32_UINT SRV (optional)
        const RHI::RHITexture* DecalCorrespondenceHash = nullptr; // Optional R32_UINT SRV (t8, space8)
        const RHI::RHIBuffer*  GeometryArena = nullptr;        // ByteAddressBuffer SRV
        const RHI::RHIBuffer*  DeformedArena = nullptr;        // Optional ByteAddressBuffer SRV (t9, space8)
        const RHI::RHIBuffer*  VGPagePool = nullptr;           // Optional ByteAddressBuffer SRV (t10, space8)
        const RHI::RHIBuffer*  FoliageMeta = nullptr;          // Optional StructuredBuffer<GPUFoliageInstanceMeta> SRV (t11, space8)
        const RHI::RHIBuffer*  Instances = nullptr;            // StructuredBuffer<GPUInstanceData> SRV
        const RHI::RHIBuffer*  DrawRecords = nullptr;          // Optional override; uses Prepare() upload if null

        const RHI::RHITexture* OutHDRColor = nullptr;          // RGBA16_SFLOAT UAV (storage+color)
        std::array<const RHI::RHITexture*, 4> GBuffer{};       // Transient extended GBuffer0..3 UAVs/SRVs
        const RHI::RHITexture* OutReceiverNormal = nullptr;    // Optional RGBA16_SFLOAT UAV
        const RHI::RHITexture* OutReceiverMaterial = nullptr;  // Optional RGBA16_SFLOAT UAV
        const RHI::RHITexture* OutReceiverMotionValidity = nullptr; // Optional RGBA16_SFLOAT UAV
        const RHI::RHITexture* OutCorrespondenceID = nullptr;  // Optional R32_UINT UAV
        const RHI::RHITexture* OutReflectionEnvironment = nullptr; // Optional RGBA16_SFLOAT UAV (u11, space2)
        const RHI::RHITexture* OutReflectionResponse = nullptr;    // Optional RGBA16_SFLOAT UAV (u12, space2)

        // space0 shared CBVs (optional; internal fallbacks supplied when null)
        nri::Descriptor* SceneCBV = nullptr;
        nri::Descriptor* MultiLightCBV = nullptr;
        nri::Descriptor* CascadeReceiverCBV = nullptr;
        nri::Descriptor* LocalShadowCBV = nullptr;
        nri::Descriptor* ReflectionProbeCBV = nullptr;
        nri::Descriptor* FroxelFogCBV = nullptr;
        nri::Descriptor* DDGICBV = nullptr;
        nri::Descriptor* WindCBV = nullptr;
        nri::Descriptor* CloudShadowSRV = nullptr;

        // space2 shared environment/shadow SRVs (optional)
        nri::Descriptor* IrradianceSRV = nullptr;
        nri::Descriptor* PrefilterSRV = nullptr;
        nri::Descriptor* BRDFLUTSRV = nullptr;
        nri::Descriptor* CascadeDepthSRV = nullptr;
        nri::Descriptor* LocalShadowDepthSRV = nullptr;

        // space2 Virtual Shadow Map (M29-C1.1a, optional)
        const RHI::RHITexture* VSMPhysicalPages = nullptr;
        const RHI::RHIBuffer*  VSMPageTable = nullptr;
        const RHI::RHIBuffer*  VSMViewDescs = nullptr;
        nri::Descriptor*       VSMReceiverCBV = nullptr;
        bool                   UseVSM = false;

        // space3 clustered lighting SRVs (optional)
        nri::Descriptor* ClusterHeaderSRV = nullptr;
        nri::Descriptor* ClusterGridSRV = nullptr;
        nri::Descriptor* ClusterIndicesSRV = nullptr;
        nri::Descriptor* ClusteredLightsSRV = nullptr;

        // space4 shared GTAO, reflection probes, AreaLight LTC & DDGI SRVs (optional)
        nri::Descriptor* ForwardOcclusionSRV = nullptr;
        nri::Descriptor* ForwardOcclusionDepthSRV = nullptr;
        std::array<nri::Descriptor*, 4> ReflectionProbeCubeSRVs{};
        std::array<nri::Descriptor*, 4> ReflectionProbeOctSRVs{};
        nri::Descriptor* AreaLightLTCSRV = nullptr;
        nri::Descriptor* DDGIIrradianceSRV = nullptr;
        nri::Descriptor* DDGIDistanceSRV = nullptr;
        nri::Descriptor* DecalDBufferBaseColorSRV = nullptr;
        nri::Descriptor* DecalDBufferNormalSRV = nullptr;
        nri::Descriptor* DecalDBufferRoughMetalSRV = nullptr;
        nri::Descriptor* RTShadowMaskSRV = nullptr;

        // Optional M23-I1 wave/binning overrides
        uint32_t BinModeFlagsOverride = 0u;
        bool     HasBinModeFlagsOverride = false;

        struct VisMaterialGraphDispatchItem {
            uint32_t LayoutHash32 = 0u;
            nri::Pipeline* Pipeline = nullptr;
            RHI::RHIResourceLease PipelineLease;
        };
        std::vector<VisMaterialGraphDispatchItem> MaterialGraphDispatches;
    };

    struct VisStage1ExtractWPODispatchItem {
        uint32_t LayoutHash32 = 0u;
        nri::Pipeline* Pipeline = nullptr;
        RHI::RHIResourceLease PipelineLease;
    };

    struct VisStage1ExtractDispatchInputs {
        glm::mat4 ViewProjection{ 1.0f };
        uint32_t  Width = 0u;
        uint32_t  Height = 0u;
        uint32_t  DrawRecordCount = 0u;
        float     TimeSeconds = 0.0f;
        const RHI::RHITexture* VisBuffer = nullptr;
        const RHI::RHIBuffer*  GeometryArena = nullptr;
        const RHI::RHIBuffer*  DeformedArena = nullptr;
        const RHI::RHIBuffer*  VGPagePool = nullptr;
        const RHI::RHIBuffer*  Instances = nullptr;
        const RHI::RHIBuffer*  DrawRecords = nullptr;
        nri::Descriptor* WindCBV = nullptr;
        RHI::RHIBindlessRegistry* Bindless = nullptr;
        const RHI::RHITexture* OutReceiverGeometricNormal = nullptr; // RGBA16_FLOAT UAV
        const RHI::RHITexture* OutReceiverLayerMask = nullptr;       // R32_UINT UAV
        std::vector<VisStage1ExtractWPODispatchItem> WPOExtractDispatches;
    };

    /**
     * @brief Visibility Buffer raster + Compute shading resolve pass (`C23-08.1`, `C23-08.2`, `C23-09.1`).
     */
    class VisibilityBufferPass {
    public:
        KITE_API VisibilityBufferPass();
        KITE_API ~VisibilityBufferPass();

        VisibilityBufferPass(const VisibilityBufferPass&) = delete;
        VisibilityBufferPass& operator=(const VisibilityBufferPass&) = delete;

        KITE_API bool Init(const VisibilityBufferPassDesc& desc = {});
        KITE_API bool EnsureDrawRecordCapacity(uint32_t requiredDrawRecords);
        KITE_API void Shutdown();
        KITE_API bool IsValid() const;

        const std::string& GetDiagnostic() const { return m_Diagnostic; }
        const RootSignatureValidationResult& GetRasterLayoutValidation() const { return m_RasterValidation; }
        const RootSignatureValidationResult& GetMeshRasterLayoutValidation() const { return m_MeshRasterValidation; }
        const RootSignatureValidationResult& GetMatEvalLayoutValidation() const { return m_MatEvalValidation; }
        const RootSignatureValidationResult& GetDeferredLightLayoutValidation() const { return m_DeferredLightValidation; }
        const RootSignatureValidationResult& GetDeferredTileClassifyLayoutValidation() const { return m_DeferredTileClassifyValidation; }
        const RootSignatureValidationResult& GetBinningLayoutValidation() const { return m_BinningValidation; }
        bool HasMeshShaderPipeline() const { return m_MeshRasterAvailable; }
        const std::string& GetMeshShaderDiagnostic() const { return m_MeshRasterDiagnostic; }
        bool HasCutoutRasterPipelines() const { return m_CutoutRasterAvailable; }
        bool HasCutoutMeshRasterPipelines() const { return m_CutoutMeshRasterAvailable; }
        bool HasBinnedResolvePipelines() const { return m_BinningAvailable; }
        const std::string& GetBinnedDiagnostic() const { return m_BinningDiagnostic; }
        KITE_API bool IsTwoStageMaterialEvalAvailable() const;
        KITE_API bool IsTwoStageResolveAvailable() const;
        KITE_API nri::Pipeline* GetOrCreateMaterialGraphPipeline(uint64_t layoutHash,
                                                                const RHI::RHIShaderBytecode& csBytecode);
        KITE_API uint32_t GetSpecializedFamilyPipelineCount() const;
        KITE_API bool EnsureBinnedResolveInitialized();
        const RHI::RHITexture& GetFallbackFloatUAVTexture() const { return m_FallbackFloatUAV; }

        KITE_API bool BeginFrame();
        KITE_API bool SetWindEnvironment(const RenderWindEnvironment& wind);

        KITE_API bool PrepareDrawData(const glm::mat4& viewProjection,
                                      const glm::vec3& cameraPos,
                                      std::span<const VisDrawRecord> records,
                                      const RHI::RHIBuffer* instancesBuffer);

        /// Zero-readback indirect preparation binding GPU-selected `VisDrawRecord` buffer directly in `space8`.
        bool PrepareIndirectDrawData(const glm::mat4& viewProjection,
                                     const glm::vec3& cameraPos,
                                     const RHI::RHIBuffer* instancesBuffer,
                                     const RHI::RHIBuffer* gpuDrawRecordsBuffer,
                                     const glm::vec4& timeParams = glm::vec4(0.0f));

        /// Task/Mesh direct draw preparation (`M23-H2.2`). Uploads both `records` (for Compute Resolve)
        /// and `selectedClusters` (for Mesh Shader rasterization).
        bool PrepareMeshDrawData(const glm::mat4& viewProjection,
                                 const glm::vec3& cameraPos,
                                 const RHI::RHIBuffer* geometryArena,
                                 const RHI::RHIBuffer* instancesBuffer,
                                 std::span<const VisDrawRecord> records,
                                 std::span<const GPUSelectedCluster> selectedClusters,
                                 const RHI::RHIBuffer* deformedArena = nullptr,
                                 const RHI::RHIBuffer* vgPagePool = nullptr);

        /// Zero-readback Task/Mesh indirect preparation (`M23-H2.2`) consuming `GPUClusterDAGSelector` outputs.
        bool PrepareMeshIndirectDrawData(const glm::mat4& viewProjection,
                                         const glm::vec3& cameraPos,
                                         const RHI::RHIBuffer* geometryArena,
                                         const RHI::RHIBuffer* instancesBuffer,
                                         const RHI::RHIBuffer* selectedClustersBuffer,
                                         const RHI::RHIBuffer* meshTaskArgBuffer,
                                         const RHI::RHIBuffer* deformedArena = nullptr,
                                         const RHI::RHIBuffer* vgPagePool = nullptr);

        bool PrepareMeshIndirectSlot(uint32_t variantSlot,
                                     const glm::mat4& viewProjection,
                                     const glm::vec3& cameraPos,
                                     const RHI::RHIBuffer* geometryArena,
                                     const RHI::RHIBuffer* instancesBuffer,
                                     const RHI::RHIBuffer* selectedClustersBuffer,
                                     const RHI::RHIBuffer* meshTaskArgBuffer,
                                     const RHI::RHIBuffer* visibleClusterIndicesBuffer,
                                     const RHI::RHIBuffer* deformedArena = nullptr,
                                     const RHI::RHIBuffer* vgPagePool = nullptr);

        bool PrepareCutoutMeshIndirectSlot(uint32_t cutoutVariantSlot,
                                           const glm::mat4& viewProjection,
                                           const glm::vec3& cameraPos,
                                           const RHI::RHIBuffer* geometryArena,
                                           const RHI::RHIBuffer* instancesBuffer,
                                           const RHI::RHIBuffer* selectedClustersBuffer,
                                           const RHI::RHIBuffer* meshTaskArgBuffer,
                                           const RHI::RHIBuffer* visibleClusterIndicesBuffer,
                                           const glm::vec4& timeParams = glm::vec4(0.0f),
                                           const RHI::RHIBuffer* deformedArena = nullptr,
                                           const RHI::RHIBuffer* vgPagePool = nullptr);

        bool PrepareWPOMeshIndirectSlot(uint32_t wpoVariantSlot,
                                        const glm::mat4& viewProjection,
                                        const glm::vec3& cameraPos,
                                        const RHI::RHIBuffer* geometryArena,
                                        const RHI::RHIBuffer* instancesBuffer,
                                        const RHI::RHIBuffer* selectedClustersBuffer,
                                        const RHI::RHIBuffer* meshTaskArgBuffer,
                                        const RHI::RHIBuffer* visibleClusterIndicesBuffer,
                                        const glm::vec4& timeParams = glm::vec4(0.0f),
                                        const RHI::RHIBuffer* deformedArena = nullptr,
                                        const RHI::RHIBuffer* vgPagePool = nullptr);

        nri::Pipeline* GetOrCreateRasterPipeline(nri::Format depthFormat,
                                                 CullMode cullMode,
                                                 bool reverseWinding,
                                                 bool indirectLookupStream = false);

        nri::Pipeline* GetOrCreateCutoutRasterPipeline(nri::Format depthFormat,
                                                       CullMode cullMode,
                                                       bool reverseWinding,
                                                       bool indirectLookupStream = false);

        nri::Pipeline* GetOrCreateWPORasterPipeline(uint32_t layoutHash32,
                                                    const RHI::RHIShaderBytecode& wpoVS,
                                                    nri::Format depthFormat,
                                                    CullMode cullMode,
                                                    bool reverseWinding,
                                                    const RHI::RHIShaderBytecode& cutoutPS = {});

        KITE_API bool DeclareRasterPass(RenderGraph& graph,
                                        std::string_view passName,
                                        const RHI::RHITexture& visBuffer,
                                        const RHI::RHITexture& sceneDepth,
                                        const RHI::RHIBuffer& geometryArena,
                                        const RHI::RHIBuffer& instancesBuffer,
                                        bool clearTargets = true) const;

        KITE_API bool DeclareRasterReads(RenderGraph& graph,
                                         std::string_view passName,
                                         const RHI::RHIBuffer& geometryArena,
                                         const RHI::RHIBuffer& instancesBuffer) const;

        KITE_API bool RecordRasterDraws(RHI::RHICommandBuffer& commands,
                                        nri::Format depthFormat,
                                        std::span<const VisRasterDrawItem> draws,
                                        uint32_t viewportWidth,
                                        uint32_t viewportHeight);

        bool DeclareIndirectRasterPass(RenderGraph& graph,
                                       std::string_view passName,
                                       const RHI::RHITexture& visBuffer,
                                       const RHI::RHITexture& sceneDepth,
                                       const RHI::RHIBuffer& geometryArena,
                                       const RHI::RHIBuffer& instancesBuffer,
                                       const RHI::RHIBuffer& gpuDrawRecordsBuffer,
                                       const RHI::RHIIndirectCommandBatch& indirectBatch,
                                       uint32_t batchSlot,
                                       bool clearTargets = true) const;

        bool DeclareIndirectRasterReads(RenderGraph& graph,
                                        std::string_view passName,
                                        const RHI::RHIBuffer& geometryArena,
                                        const RHI::RHIBuffer& instancesBuffer,
                                        const RHI::RHIBuffer& gpuDrawRecordsBuffer,
                                        const RHI::RHIIndirectCommandBatch& indirectBatch,
                                        uint32_t batchSlot) const;

        bool RecordIndirectRaster(RHI::RHICommandBuffer& commands,
                                  nri::Format depthFormat,
                                  const RHI::RHIIndirectCommandBatch& indirectBatch,
                                  uint32_t batchSlot,
                                  uint32_t viewportWidth,
                                  uint32_t viewportHeight,
                                  CullMode cullMode = CullMode::Back,
                                  bool reverseWinding = false,
                                  uint32_t drawCapOverride = 0u);

        bool DeclareCutoutRasterBindlessReads(RenderGraph& graph, std::string_view passName) const;

        bool RecordCutoutIndirectRaster(RHI::RHICommandBuffer& commands,
                                        nri::Format depthFormat,
                                        const RHI::RHIIndirectCommandBatch& indirectBatch,
                                        uint32_t batchSlot,
                                        uint32_t viewportWidth,
                                        uint32_t viewportHeight,
                                        RHI::RHIBindlessRegistry& bindless,
                                        CullMode cullMode = CullMode::Back,
                                        bool reverseWinding = false,
                                        uint32_t drawCapOverride = 0u);

        bool RecordWPOIndirectRaster(uint32_t layoutHash32,
                                     const RHI::RHIShaderBytecode& wpoVS,
                                     RHI::RHICommandBuffer& commands,
                                     nri::Format depthFormat,
                                     const RHI::RHIIndirectCommandBatch& indirectBatch,
                                     uint32_t batchSlot,
                                     uint32_t viewportWidth,
                                     uint32_t viewportHeight,
                                     RHI::RHIBindlessRegistry& bindless,
                                     CullMode cullMode = CullMode::Back,
                                     bool reverseWinding = false,
                                     uint32_t drawCapOverride = 0u,
                                     const RHI::RHIShaderBytecode& cutoutPS = {});

        bool DeclareMeshRasterPass(RenderGraph& graph,
                                   std::string_view passName,
                                   const RHI::RHITexture& visBuffer,
                                   const RHI::RHITexture& sceneDepth,
                                   bool clearTargets,
                                   const RHI::RHIBuffer& geometryArena,
                                   const RHI::RHIBuffer& instancesBuffer,
                                   const RHI::RHIBuffer* selectedClustersBuffer = nullptr,
                                   const RHI::RHIBuffer* meshTaskArgBuffer = nullptr,
                                   const RHI::RHIBuffer* visibleClusterIndicesBuffer = nullptr,
                                   const RHI::RHIBuffer* deformedArena = nullptr,
                                   const RHI::RHIBuffer* vgPagePool = nullptr) const;

        bool DeclareMeshRasterReads(RenderGraph& graph,
                                    std::string_view passName,
                                    const RHI::RHIBuffer& geometryArena,
                                    const RHI::RHIBuffer& instancesBuffer,
                                    const RHI::RHIBuffer* selectedClustersBuffer = nullptr,
                                    const RHI::RHIBuffer* meshTaskArgBuffer = nullptr,
                                    const RHI::RHIBuffer* visibleClusterIndicesBuffer = nullptr,
                                    const RHI::RHIBuffer* deformedArena = nullptr,
                                    const RHI::RHIBuffer* vgPagePool = nullptr) const;

        bool RecordMeshShaderDraws(RHI::RHICommandBuffer& commands,
                                   nri::Format depthFormat,
                                   std::span<const VisRasterDrawItem> draws,
                                   uint32_t viewportWidth,
                                   uint32_t viewportHeight);

        bool RecordMeshShaderIndirect(RHI::RHICommandBuffer& commands,
                                      nri::Format depthFormat,
                                      const RHI::RHIBuffer& meshTaskArgBuffer,
                                      uint64_t argOffset,
                                      uint32_t viewportWidth,
                                      uint32_t viewportHeight,
                                      CullMode cullMode = CullMode::Back,
                                      bool reverseWinding = false,
                                      bool useIndirectList = false,
                                      uint32_t space8VariantSlot = 0u);

        bool RecordCutoutMeshShaderIndirect(RHI::RHICommandBuffer& commands,
                                            nri::Format depthFormat,
                                            const RHI::RHIBuffer& meshTaskArgBuffer,
                                            uint64_t argOffset,
                                            uint32_t viewportWidth,
                                            uint32_t viewportHeight,
                                            RHI::RHIBindlessRegistry& bindless,
                                            CullMode cullMode = CullMode::Back,
                                            bool reverseWinding = false,
                                            uint32_t cutoutSpace8VariantSlot = 0u);

        bool RecordWPOMeshShaderIndirect(uint32_t layoutHash32,
                                         const RHI::RHIShaderBytecode& wpoMS,
                                         RHI::RHICommandBuffer& commands,
                                         nri::Format depthFormat,
                                         const RHI::RHIBuffer& meshTaskArgBuffer,
                                         uint64_t argOffset,
                                         uint32_t viewportWidth,
                                         uint32_t viewportHeight,
                                         RHI::RHIBindlessRegistry& bindless,
                                         CullMode cullMode = CullMode::Back,
                                         bool reverseWinding = false,
                                         uint32_t wpoSpace8VariantSlot = 0u,
                                         const RHI::RHIShaderBytecode& cutoutMeshPS = {});

        bool HasWPORasterPipelines() const { return IsValid() && m_CutoutRasterLayout.IsValid() && m_RasterPS.IsValid(); }
        bool HasWPOMeshRasterPipelines() const { return IsValid() && m_MeshRasterAvailable && m_CutoutMeshRasterLayout.IsValid(); }
        bool HasCutoutGraphRasterPipelines() const { return IsValid() && m_CutoutRasterAvailable && m_CutoutRasterLayout.IsValid() && m_CutoutRasterVSIndirect.IsValid(); }
        bool HasCutoutGraphMeshPipelines() const { return IsValid() && m_CutoutMeshRasterAvailable && m_CutoutMeshRasterLayout.IsValid() && m_CutoutMeshRasterTS.IsValid() && m_CutoutMeshRasterMS.IsValid(); }

        bool DeclareMaterialEvaluateReads(RenderGraph& graph,
                                          std::string_view passName,
                                          const VisResolveDispatchInputs& inputs) const;

        KITE_API bool RecordMaterialEvaluate(RHI::RHICommandBuffer& commands,
                                             const VisResolveDispatchInputs& inputs,
                                             RHI::RHIBindlessRegistry& bindless);

        KITE_API bool RecordBinnedMaterialEvaluate(RHI::RHICommandBuffer& commands,
                                                   const VisResolveDispatchInputs& inputs,
                                                   RHI::RHIBindlessRegistry& bindless);

        bool DeclareDeferredLightingReads(RenderGraph& graph,
                                          std::string_view passName,
                                          const VisResolveDispatchInputs& inputs,
                                          const RHI::RHIBuffer* clusterHeaderBuf = nullptr,
                                          const RHI::RHIBuffer* clusterGridBuf = nullptr,
                                          const RHI::RHIBuffer* clusterIndicesBuf = nullptr,
                                          const RHI::RHIBuffer* clusterLightsBuf = nullptr) const;

        KITE_API bool RecordDeferredLighting(RHI::RHICommandBuffer& commands,
                                             const VisResolveDispatchInputs& inputs);

        KITE_API bool RecordBinnedDeferredLighting(RHI::RHICommandBuffer& commands,
                                                   const VisResolveDispatchInputs& inputs);

        bool DeclareBinClassifyReads(RenderGraph& graph,
                                     std::string_view classifyPassName,
                                     const VisResolveDispatchInputs& inputs) const;

        bool DeclareBinnedIndirectBufferReads(RenderGraph& graph,
                                              std::string_view passName) const;

        bool IsStage1ExtractAvailable() const { return m_Stage1ExtractPSO != nullptr && m_Stage1ExtractLayout.IsValid(); }
        bool IsStage1ExtractWPOAvailable() const { return IsStage1ExtractAvailable() && m_Stage1ExtractWPOLayout.IsValid(); }
        KITE_API nri::Pipeline* GetOrCreateStage1ExtractWPOPipeline(uint64_t layoutHash,
                                                                     const RHI::RHIShaderBytecode& csBytecode);
        KITE_API bool DeclareStage1ExtractReads(RenderGraph& graph,
                                                std::string_view passName,
                                                const VisStage1ExtractDispatchInputs& inputs) const;
        KITE_API bool RecordStage1Extract(RHI::RHICommandBuffer& commands,
                                          const VisStage1ExtractDispatchInputs& inputs);

        bool PrepareBinnedResolve(const VisResolveDispatchInputs& inputs,
                                  uint32_t specializedBinCap = kVisBinDefaultTileCapacity,
                                  uint32_t tileCapacityOverride = 0u,
                                  uint32_t resolveBinModeFlags = kVisResolveBinFlagEnableWave);

        bool EnsureBinnedResolveReady() { return EnsureBinnedResolveInitialized(); }
        bool HasPreparedBinning() const { return m_PreparedBinning; }
        uint32_t GetActiveSlotIndex() const { return static_cast<uint32_t>(m_ActiveSlot); }

        bool RecordBinClassify(RHI::RHICommandBuffer& commands,
                               const VisResolveDispatchInputs& inputs,
                               RHI::RHIBindlessRegistry& bindless);

        bool ReadbackBinnedTelemetry(VisBinTelemetry& outTelemetry) const;
        bool ReadbackWaveTelemetry(uint32_t& outFastExecutions, uint32_t& outSlowFallbacks) const;

        // M37B-A0.1: VisDeferredLighting 8x8 Shading-Tile Binning
        KITE_API bool EnsureDeferredTileBinningInitialized();
        bool IsDeferredTileBinningAvailable() const {
            return m_DeferredBinningAvailable &&
                   m_DeferredLightSimplePSO != nullptr &&
                   m_DeferredLightExtendedPSO != nullptr;
        }
        const std::string& GetDeferredBinningDiagnostic() const { return m_DeferredBinningDiagnostic; }
        bool HasPreparedDeferredTileBinning() const { return m_PreparedDeferredBinning; }
        uint32_t GetPreparedDeferredTileCapacity() const { return m_PreparedDeferredTileCapacity; }
        bool PrepareDeferredTileBinning(const VisResolveDispatchInputs& inputs,
                                        uint32_t classifyFeatureFlags = 0u,
                                        uint32_t tileCapacityOverride = 0u);
        bool DeclareDeferredTileClassifyReads(RenderGraph& graph,
                                              std::string_view classifyPassName,
                                              const VisResolveDispatchInputs& inputs) const;
        bool DeclareDeferredBinnedIndirectReads(RenderGraph& graph,
                                                std::string_view passName) const;
        KITE_API bool RecordDeferredTileClassify(RHI::RHICommandBuffer& commands,
                                                 const VisResolveDispatchInputs& inputs);
        KITE_API bool ReadbackDeferredTileTelemetry(VisDeferredTileTelemetry& outTelemetry) const;
        bool GetLastResolvedDeferredTileTelemetry(VisDeferredTileTelemetry& outTelemetry) const {
            if (!m_HasResolvedDeferredTileTelemetry) {
                return false;
            }
            outTelemetry = m_LastResolvedDeferredTileTelemetry;
            return true;
        }

        KITE_API void StampCompletion(RHI::RHICompletionToken token);

    private:
        struct alignas(16) VisRasterCameraCB {
            glm::mat4 ViewProjection{ 1.0f };
            glm::vec4 CameraPos{ 0.0f, 0.0f, 0.0f, 1.0f };
            glm::vec4 TimeParams{ 0.0f, 0.0f, 0.0f, 0.0f };
        };

        struct SlotResources {
            RHI::RHIBuffer DrawRecordsBuffer;
            RHI::RHIBuffer MeshClustersBuffer;
            RHI::RHIBuffer RasterCameraCB;
            RHI::RHIBuffer WindCB;
            RHI::RHIBuffer ResolveCB;
            RHI::RHIBuffer DeferredLightCB;
            RHI::RHIBuffer WaveTelemetryBuffer;
            RHI::RHIBuffer BinCB;
            RHI::RHIBuffer BinArgsBuffer;
            RHI::RHIBuffer BinTileListBuffer;
            RHI::RHIBuffer BinTelemetryBuffer;
            RHI::RHIBuffer DeferredBinCB;
            RHI::RHIBuffer DeferredBinArgsBuffer;
            RHI::RHIBuffer DeferredBinTileListBuffer;
            RHI::RHIBuffer DeferredBinTelemetryBuffer;
            RHI::RHIBuffer DeferredBinTelemetryReadback;
            RHI::RHIBuffer Stage1ExtractCB;
            uint32_t BinTileCapacity = 0u;
            uint32_t DeferredBinTileCapacity = 0u;
            bool HasPendingDeferredTelemetryCopy = false;
            nri::DescriptorSet* RasterSpace8Set = nullptr;
            nri::DescriptorSet* CutoutRasterSpace8Set = nullptr;
            nri::DescriptorSet* CutoutRasterSpace9Set = nullptr;
            nri::DescriptorSet* MeshRasterSpace8Set = nullptr;
            std::array<nri::DescriptorSet*, 12> MeshRasterIndirectSpace8Sets{};
            nri::DescriptorSet* CutoutMeshRasterSpace9Set = nullptr;
            std::array<nri::DescriptorSet*, 12> CutoutMeshRasterIndirectSpace8Sets{};
            std::array<nri::DescriptorSet*, kMaxActiveWPOPassSlots * 2u> WPOMeshRasterIndirectSpace8Sets{};
            bool CutoutRasterSpace9Populated = false;
            bool CutoutMeshRasterSpace9Populated = false;
            nri::DescriptorSet* MatEvalSpace2Set = nullptr;
            nri::DescriptorSet* MatEvalSpace4Set = nullptr;
            nri::DescriptorSet* MatEvalSpace8Set = nullptr;
            nri::DescriptorSet* MatEvalSpace9Set = nullptr;
            nri::DescriptorSet* DeferredLightSpace2Set = nullptr;
            nri::DescriptorSet* DeferredLightSpace3Set = nullptr;
            nri::DescriptorSet* DeferredLightSpace4Set = nullptr;
            nri::DescriptorSet* DeferredLightSpace5Set = nullptr;
            nri::DescriptorSet* DeferredLightSpace8Set = nullptr;
            nri::DescriptorSet* DeferredLightSpace9Set = nullptr;
            nri::DescriptorSet* WaveClearSpace2Set = nullptr;
            nri::DescriptorSet* BinningSpace2Set = nullptr;
            nri::DescriptorSet* BinningSpace8Set = nullptr;
            nri::DescriptorSet* BinningSpace9Set = nullptr;
            nri::DescriptorSet* DeferredClassifySpace2Set = nullptr;
            nri::DescriptorSet* DeferredClassifySpace8Set = nullptr;
            nri::DescriptorSet* Stage1ExtractSpace2Set = nullptr;
            nri::DescriptorSet* Stage1ExtractSpace8Set = nullptr;
            nri::DescriptorSet* Stage1ExtractWPOSpace2Set = nullptr;
            nri::DescriptorSet* Stage1ExtractWPOSpace8Set = nullptr;
            nri::DescriptorSet* Stage1ExtractWPOSpace9Set = nullptr;
        };

        bool CreateFallbackResources();
        bool CreatePipelineLayouts();
        bool CompileShaders();
        bool InitSlots();
        bool EnsureWaveClearInitialized();
        bool EnsureBinningSlotBuffers(SlotResources& slot, size_t slotIndex, uint32_t minTileCapacity);
        bool EnsureDeferredBinSlotBuffers(SlotResources& slot, size_t slotIndex, uint32_t minTileCapacity);
        bool BindAndUpdateDeferredLightingState(RHI::RHICommandBuffer& commands,
                                                SlotResources& slot,
                                                RHI::RHIDescriptorPool& pool,
                                                const VisResolveDispatchInputs& inputs,
                                                const RHI::RHIBuffer& tileListBuf,
                                                const RHI::RHIBuffer& tileTelemetryBuf);
        bool UpdateMatEvalBindings(SlotResources& slot,
                                   RHI::RHIDescriptorPool& pool,
                                   const VisResolveDispatchInputs& inputs,
                                   RHI::RHIBindlessRegistry& bindless,
                                   const RHI::RHIBuffer& tileListBuf,
                                   const RHI::RHIBuffer& binTelemetryBuf);
        void BindMatEvalState(RHI::RHICommandBuffer& commands,
                              const SlotResources& slot,
                              RHI::RHIDescriptorPool& pool,
                              const VisResolveDispatchInputs& inputs);
        nri::Pipeline* GetOrCreateMeshRasterPipeline(nri::Format depthFormat, CullMode cullMode, bool reverseWinding);
        nri::Pipeline* GetOrCreateCutoutMeshRasterPipeline(nri::Format depthFormat, CullMode cullMode, bool reverseWinding);
        nri::Pipeline* GetOrCreateWPOMeshRasterPipeline(uint32_t layoutHash32,
                                                        const RHI::RHIShaderBytecode& wpoMS,
                                                        nri::Format depthFormat,
                                                        CullMode cullMode,
                                                        bool reverseWinding,
                                                        const RHI::RHIShaderBytecode& cutoutMeshPS = {});

        VisibilityBufferPassDesc m_Desc{};
        std::string m_Diagnostic;
        std::string m_MeshRasterDiagnostic;
        std::string m_BinningDiagnostic;
        std::string m_DeferredBinningDiagnostic;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_PreparedFrame = false;
        bool m_MeshRasterAvailable = false;
        bool m_CutoutRasterAvailable = false;
        bool m_CutoutMeshRasterAvailable = false;
        bool m_WaveClearAvailable = false;
        bool m_BinningAvailable = false;
        bool m_PreparedBinning = false;
        bool m_DeferredBinningAvailable = false;
        bool m_PreparedDeferredBinning = false;
        bool m_HasResolvedDeferredTileTelemetry = false;
        size_t m_ActiveSlot = 0u;
        uint32_t m_PreparedRecordCount = 0u;
        uint32_t m_PreparedBinTileCapacity = 0u;
        uint32_t m_PreparedBinModeFlags = 0u;
        uint32_t m_PreparedDeferredTileCapacity = 0u;
        VisDeferredTileTelemetry m_LastResolvedDeferredTileTelemetry{};

        RootSignatureValidationResult m_RasterValidation{};
        RootSignatureValidationResult m_MeshRasterValidation{};
        RootSignatureValidationResult m_MatEvalValidation{};
        RootSignatureValidationResult m_DeferredLightValidation{};
        RootSignatureValidationResult m_DeferredTileClassifyValidation{};
        RootSignatureValidationResult m_BinningValidation{};

        RHI::RHIPipelineLayout m_RasterLayout;
        RHI::RHIPipelineLayout m_CutoutRasterLayout;
        RHI::RHIPipelineLayout m_MeshRasterLayout;
        RHI::RHIPipelineLayout m_CutoutMeshRasterLayout;
        RHI::RHIPipelineLayout m_MatEvalLayout;
        RHI::RHIPipelineLayout m_DeferredLightLayout;
        RHI::RHIPipelineLayout m_DeferredTileClassifyLayout;
        RHI::RHIPipelineLayout m_BinningLayout;
        RHI::RHIPipelineLayout m_WaveClearLayout;
        RHI::RHIPipelineLayout m_Stage1ExtractLayout;
        RHI::RHIPipelineLayout m_Stage1ExtractWPOLayout;
        RHI::RHIShaderBytecode m_RasterVSDirect;
        RHI::RHIShaderBytecode m_RasterVSIndirect;
        RHI::RHIShaderBytecode m_RasterPS;
        RHI::RHIShaderBytecode m_CutoutRasterVSDirect;
        RHI::RHIShaderBytecode m_CutoutRasterVSIndirect;
        RHI::RHIShaderBytecode m_CutoutRasterPS;
        RHI::RHIShaderBytecode m_MeshRasterTS;
        RHI::RHIShaderBytecode m_MeshRasterMS;
        RHI::RHIShaderBytecode m_MeshRasterPS;
        RHI::RHIShaderBytecode m_CutoutMeshRasterTS;
        RHI::RHIShaderBytecode m_CutoutMeshRasterMS;
        RHI::RHIShaderBytecode m_CutoutMeshRasterPS;
        RHI::RHIShaderBytecode m_MatEvalCS;
        RHI::RHIShaderBytecode m_DeferredLightCS;
        RHI::RHIShaderBytecode m_DeferredLightSimpleCS;
        RHI::RHIShaderBytecode m_DeferredLightExtendedCS;
        RHI::RHIShaderBytecode m_Stage1ExtractCS;
        RHI::RHIShaderBytecode m_WaveClearCS;
        RHI::RHIShaderBytecode m_BinClearCS;
        RHI::RHIShaderBytecode m_BinClassifyCS;
        RHI::RHIShaderBytecode m_BinFinalizeCS;
        RHI::RHIShaderBytecode m_DefBinClearCS;
        RHI::RHIShaderBytecode m_DefBinClassifyCS;
        RHI::RHIShaderBytecode m_DefBinFinalizeCS;
        std::array<RHI::RHIShaderBytecode, kVisBinFamilyCount> m_BinnedMatEvalCS{};
        nri::Pipeline* m_MatEvalPSO = nullptr;
        nri::Pipeline* m_DeferredLightPSO = nullptr;
        nri::Pipeline* m_DeferredLightSimplePSO = nullptr;
        nri::Pipeline* m_DeferredLightExtendedPSO = nullptr;
        nri::Pipeline* m_Stage1ExtractPSO = nullptr;
        nri::Pipeline* m_WaveClearPSO = nullptr;
        nri::Pipeline* m_BinClearPSO = nullptr;
        nri::Pipeline* m_BinClassifyPSO = nullptr;
        nri::Pipeline* m_BinFinalizePSO = nullptr;
        nri::Pipeline* m_DefBinClearPSO = nullptr;
        nri::Pipeline* m_DefBinClassifyPSO = nullptr;
        nri::Pipeline* m_DefBinFinalizePSO = nullptr;
        std::array<nri::Pipeline*, kVisBinFamilyCount> m_BinnedMatEvalPSOs{};
        std::unordered_map<uint64_t, nri::Pipeline*> m_RasterPSOs;
        std::unordered_map<uint64_t, nri::Pipeline*> m_CutoutRasterPSOs;
        std::unordered_map<uint64_t, nri::Pipeline*> m_MeshRasterPSOs;
        std::unordered_map<uint64_t, nri::Pipeline*> m_CutoutMeshRasterPSOs;
        std::unordered_map<uint64_t, nri::Pipeline*> m_WPORasterPSOs;
        std::unordered_map<uint64_t, nri::Pipeline*> m_WPOMeshRasterPSOs;
        std::unordered_map<uint64_t, nri::Pipeline*> m_MatGraphPSOs;
        std::unordered_map<uint64_t, nri::Pipeline*> m_Stage1ExtractWPOPSOs;

        RHI::RHIDescriptorRing m_DescriptorRing;
        std::vector<SlotResources> m_Slots;

        // Shared fallback buffers/textures so optional space0/2/3/4/5 inputs always bind cleanly
        RHI::RHIBuffer m_FallbackSceneCB;
        RHI::RHIBuffer m_FallbackLightCB;
        RHI::RHIBuffer m_FallbackCascadeCB;
        RHI::RHIBuffer m_FallbackLocalShadowCB;
        RHI::RHIBuffer m_FallbackProbeCB;
        RHI::RHIBuffer m_FallbackFroxelCB;
        RHI::RHIBuffer m_FallbackDDGICB;
        RHI::RHIBuffer m_FallbackVSMCB;
        RHI::RHIBuffer m_FallbackZeroUIntBuf;
        RHI::RHIBuffer m_FallbackFoliageMetaBuf;
        RHI::RHIBuffer m_FallbackMeshArgBuf;
        RHI::RHITexture m_FallbackFloatUAV;
        RHI::RHITexture m_FallbackUIntSRV;
        RHI::RHITexture m_FallbackUIntUAV;
        RHI::RHITexture m_FallbackDepthSRV;
        RHI::RHISampler m_FallbackLinearSampler;
        RHI::BindlessTierBudget m_Space9Budget{};
        // Cached instance/draw-record leases per raster prepare
        RHI::RHIResourceLease m_ActiveInstancesLease;
        RHI::RHIResourceLease m_ActiveDrawRecordsLease;
        RHI::RHIResourceLease m_ActiveMeshArenaLease;
        RHI::RHIResourceLease m_ActiveMeshDeformedArenaLease;
        RHI::RHIResourceLease m_ActiveMeshVGPagePoolLease;
        RHI::RHIResourceLease m_ActiveMeshClustersLease;
        RHI::RHIResourceLease m_ActiveMeshTaskArgLease;
        std::array<RHI::RHIResourceLease, 12> m_ActiveMeshVariantArgLeases;
        std::array<RHI::RHIResourceLease, 12> m_ActiveMeshVariantVisibleIndicesLeases;
        std::array<RHI::RHIResourceLease, 12> m_ActiveCutoutMeshVariantArgLeases;
        std::array<RHI::RHIResourceLease, 12> m_ActiveCutoutMeshVariantVisibleIndicesLeases;
        std::array<RHI::RHIResourceLease, kMaxActiveWPOPassSlots * 2u> m_ActiveWPOMeshVariantArgLeases;
        std::array<RHI::RHIResourceLease, kMaxActiveWPOPassSlots * 2u> m_ActiveWPOMeshVariantVisibleIndicesLeases;
        glm::vec4 m_ActiveTimeParams{ 0.0f };
        nri::Descriptor* m_ActiveInstancesSRV = nullptr;
    };

} // namespace Kite
