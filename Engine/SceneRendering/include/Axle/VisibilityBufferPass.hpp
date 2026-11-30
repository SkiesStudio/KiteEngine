#pragma once

#include <Axle/GeometryVisibilityPolicy.hpp>
#include <Axle/RenderGraph.hpp>
#include <Axle/VisibilityBufferData.hpp>
#include <Axle/RHI/RHIBindless.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorRing.hpp>
#include <Axle/RHI/RHIIndirectCommandBatch.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHISampler.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHITexture.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Axle {

    struct VisibilityBufferPassDesc {
        uint32_t FrameSlotCount = 3u;
        uint32_t MaxDrawRecords = 4096u;
        std::string DebugName   = "VisibilityBufferPass";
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
        const RHI::RHIBuffer*  GeometryArena = nullptr;        // ByteAddressBuffer SRV
        const RHI::RHIBuffer*  Instances = nullptr;            // StructuredBuffer<GPUInstanceData> SRV
        const RHI::RHIBuffer*  DrawRecords = nullptr;          // Optional override; uses Prepare() upload if null

        const RHI::RHITexture* OutHDRColor = nullptr;          // RGBA16_SFLOAT UAV (storage+color)
        const RHI::RHITexture* OutReceiverNormal = nullptr;    // Optional RGBA16_SFLOAT UAV
        const RHI::RHITexture* OutReceiverMaterial = nullptr;  // Optional RGBA16_SFLOAT UAV
        const RHI::RHITexture* OutReceiverMotionValidity = nullptr; // Optional RGBA16_SFLOAT UAV
        const RHI::RHITexture* OutCorrespondenceID = nullptr;  // Optional R32_UINT UAV

        // space0 shared CBVs (optional; internal fallbacks supplied when null)
        nri::Descriptor* SceneCBV = nullptr;
        nri::Descriptor* MultiLightCBV = nullptr;
        nri::Descriptor* CascadeReceiverCBV = nullptr;
        nri::Descriptor* LocalShadowCBV = nullptr;
        nri::Descriptor* ReflectionProbeCBV = nullptr;
        nri::Descriptor* FroxelFogCBV = nullptr;
        nri::Descriptor* DDGICBV = nullptr;

        // space2 shared environment/shadow SRVs (optional)
        nri::Descriptor* IrradianceSRV = nullptr;
        nri::Descriptor* PrefilterSRV = nullptr;
        nri::Descriptor* BRDFLUTSRV = nullptr;
        nri::Descriptor* CascadeDepthSRV = nullptr;
        nri::Descriptor* LocalShadowDepthSRV = nullptr;

        // space3 clustered lighting SRVs (optional)
        nri::Descriptor* ClusterHeaderSRV = nullptr;
        nri::Descriptor* ClusterGridSRV = nullptr;
        nri::Descriptor* ClusterIndicesSRV = nullptr;
        nri::Descriptor* ClusteredLightsSRV = nullptr;

        // space4 AreaLight LTC SRV (optional)
        nri::Descriptor* AreaLightLTCSRV = nullptr;
    };

    /**
     * @brief Visibility Buffer raster + Compute shading resolve pass (`C23-08.1`, `C23-08.2`, `C23-09.1`).
     */
    class VisibilityBufferPass {
    public:
        VisibilityBufferPass() = default;
        ~VisibilityBufferPass();

        VisibilityBufferPass(const VisibilityBufferPass&) = delete;
        VisibilityBufferPass& operator=(const VisibilityBufferPass&) = delete;

        bool Init(const VisibilityBufferPassDesc& desc = {});
        void Shutdown();
        bool IsValid() const;

        const std::string& GetDiagnostic() const { return m_Diagnostic; }
        const RootSignatureValidationResult& GetRasterLayoutValidation() const { return m_RasterValidation; }
        const RootSignatureValidationResult& GetResolveLayoutValidation() const { return m_ResolveValidation; }

        bool BeginFrame();

        bool PrepareDrawData(const glm::mat4& viewProjection,
                             const glm::vec3& cameraPos,
                             std::span<const VisDrawRecord> records,
                             const RHI::RHIBuffer* instancesBuffer);

        /// Zero-readback indirect preparation binding GPU-selected `VisDrawRecord` buffer directly in `space8`.
        bool PrepareIndirectDrawData(const glm::mat4& viewProjection,
                                     const glm::vec3& cameraPos,
                                     const RHI::RHIBuffer* instancesBuffer,
                                     const RHI::RHIBuffer* gpuDrawRecordsBuffer);

        nri::Pipeline* GetOrCreateRasterPipeline(nri::Format depthFormat,
                                                 CullMode cullMode,
                                                 bool reverseWinding,
                                                 bool indirectLookupStream = false);

        bool DeclareRasterPass(RenderGraph& graph,
                               std::string_view passName,
                               const RHI::RHITexture& visBuffer,
                               const RHI::RHITexture& sceneDepth,
                               const RHI::RHIBuffer& geometryArena,
                               const RHI::RHIBuffer& instancesBuffer,
                               bool clearTargets = true) const;

        bool DeclareRasterReads(RenderGraph& graph,
                                std::string_view passName,
                                const RHI::RHIBuffer& geometryArena,
                                const RHI::RHIBuffer& instancesBuffer) const;

        bool RecordRasterDraws(RHI::RHICommandBuffer& commands,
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

        bool DeclareResolvePass(RenderGraph& graph,
                                std::string_view passName,
                                const VisResolveDispatchInputs& inputs,
                                const RHI::RHIBuffer* clusterHeaderBuf = nullptr,
                                const RHI::RHIBuffer* clusterGridBuf = nullptr,
                                const RHI::RHIBuffer* clusterIndicesBuf = nullptr,
                                const RHI::RHIBuffer* clusterLightsBuf = nullptr) const;

        bool DeclareResolveReads(RenderGraph& graph,
                                 std::string_view passName,
                                 const VisResolveDispatchInputs& inputs,
                                 const RHI::RHIBuffer* clusterHeaderBuf = nullptr,
                                 const RHI::RHIBuffer* clusterGridBuf = nullptr,
                                 const RHI::RHIBuffer* clusterIndicesBuf = nullptr,
                                 const RHI::RHIBuffer* clusterLightsBuf = nullptr) const;

        bool RecordResolve(RHI::RHICommandBuffer& commands,
                           const VisResolveDispatchInputs& inputs,
                           RHI::RHIBindlessRegistry& bindless);

        void StampCompletion(RHI::RHICompletionToken token);

    private:
        struct alignas(16) VisRasterCameraCB {
            glm::mat4 ViewProjection{ 1.0f };
            glm::vec4 CameraPos{ 0.0f, 0.0f, 0.0f, 1.0f };
        };

        struct SlotResources {
            RHI::RHIBuffer DrawRecordsBuffer;
            RHI::RHIBuffer RasterCameraCB;
            RHI::RHIBuffer ResolveCB;
            nri::DescriptorSet* RasterSpace8Set = nullptr;
            nri::DescriptorSet* ResolveSpace2Set = nullptr;
            nri::DescriptorSet* ResolveSpace3Set = nullptr;
            nri::DescriptorSet* ResolveSpace4Set = nullptr;
            nri::DescriptorSet* ResolveSpace5Set = nullptr;
            nri::DescriptorSet* ResolveSpace8Set = nullptr;
            nri::DescriptorSet* ResolveSpace9Set = nullptr;
        };

        bool CreateFallbackResources();
        bool CreatePipelineLayouts();
        bool CompileShaders();
        bool InitSlots();

        VisibilityBufferPassDesc m_Desc{};
        std::string m_Diagnostic;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_PreparedFrame = false;
        size_t m_ActiveSlot = 0u;
        uint32_t m_PreparedRecordCount = 0u;

        RootSignatureValidationResult m_RasterValidation{};
        RootSignatureValidationResult m_ResolveValidation{};

        RHI::RHIPipelineLayout m_RasterLayout;
        RHI::RHIPipelineLayout m_ResolveLayout;
        RHI::RHIShaderBytecode m_RasterVSDirect;
        RHI::RHIShaderBytecode m_RasterVSIndirect;
        RHI::RHIShaderBytecode m_RasterPS;
        RHI::RHIShaderBytecode m_ResolveCS;
        nri::Pipeline* m_ResolvePSO = nullptr;
        std::unordered_map<uint64_t, nri::Pipeline*> m_RasterPSOs;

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
        RHI::RHIBuffer m_FallbackZeroUIntBuf;
        RHI::RHITexture m_FallbackFloatUAV;
        RHI::RHITexture m_FallbackUIntSRV;
        RHI::RHITexture m_FallbackUIntUAV;
        RHI::RHITexture m_FallbackDepthSRV;
        RHI::BindlessTierBudget m_Space9Budget{};
        // Cached instance/draw-record leases per raster prepare
        RHI::RHIResourceLease m_ActiveInstancesLease;
        RHI::RHIResourceLease m_ActiveDrawRecordsLease;
        nri::Descriptor* m_ActiveInstancesSRV = nullptr;
    };

} // namespace Axle
