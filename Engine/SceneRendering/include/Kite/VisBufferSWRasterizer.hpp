#pragma once

#include <Kite/Export.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {

    enum class VisBuffer64StoragePath : uint8_t {
        Auto = 0u,
        R64Image,
        BufferFallback
    };

    struct VisBufferSWRasterizerDesc {
        uint32_t FrameSlotCount = 3u;
        VisBuffer64StoragePath PreferredPath = VisBuffer64StoragePath::Auto;
        bool EnableStats = true;
        std::string DebugName = "VisBufferSWRasterizer";
    };

    struct VisBufferSWTarget {
        const RHI::RHITexture* ImageTarget = nullptr;  // RHITextureFormat::R64_UINT (Storage | CopySource | CopyDest)
        const RHI::RHIBuffer*  BufferTarget = nullptr; // Structured 8x8 swizzled uint64_t
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        bool UseBufferFallback = false;
    };

    struct VisBufferSWDispatchInputs {
        VisBufferSWTarget Target{};
        glm::mat4 ViewProjection{ 1.0f };
        glm::vec3 CameraPosition{ 0.0f };
        float NearClip = 0.1f;

        const RHI::RHIBuffer* Instances = nullptr;
        const RHI::RHIBuffer* SelectedClusters = nullptr;
        const RHI::RHIBuffer* GeometryArena = nullptr;
        const RHI::RHIBuffer* DeformedArena = nullptr;
        const RHI::RHIBuffer* VGPagePool = nullptr;
        const RHI::RHIBuffer* SWClusterQueue = nullptr;     // Required when UseIndirectQueue == true
        const RHI::RHIBuffer* QueueDispatchArgs = nullptr;  // GPUBVHDispatchArg buffer (`u13` in GPUClusterDAGSelector)
        uint64_t QueueDispatchArgsOffsetBytes = 3ull * sizeof(GPUBVHDispatchArg);

        bool UseIndirectQueue = false;
        uint32_t ClusterBaseOffset = 0u;
        uint32_t ClusterCount = 0u;

        bool UseExplicitCullState = false;
        CullMode ExplicitCull = CullMode::Back;
        bool ExplicitReverseWinding = false;
        bool DisableEarlyZ = false;
    };

    struct VisBufferDepthExportInputs {
        VisBufferSWTarget Source64{};
        const RHI::RHITexture* VisBuffer = nullptr;          // R32_UINT ColorAttachment
        const RHI::RHITexture* SceneDepth = nullptr;         // DepthStencil texture (for DSV when override null)
        nri::Descriptor* SceneDepthDSVOverride = nullptr;    // Optional imported DSV descriptor
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
    };

    /// Byte-locked 16-byte GPU adaptive tessellation dicer telemetry counters (`u1, space2`).
    struct alignas(16) VisBufferTessStats {
        uint32_t ClustersDispatched = 0u;
        uint32_t MicroTrianglesGenerated = 0u;
        uint32_t MicroTrianglesRasterized = 0u;
        uint32_t PixelsWritten = 0u;

        bool operator==(const VisBufferTessStats&) const = default;
    };
    static_assert(sizeof(VisBufferTessStats) == 16, "VisBufferTessStats must be 16 bytes");

    struct VisBufferTessDispatchInputs {
        VisBufferSWDispatchInputs Base{};
        float DisplacementMagnitude = 0.25f;
        float DisplacementCenter = 0.5f;
        float TargetEdgePixels = 2.0f;
        uint32_t MaxSubdiv = 4u;
        float FadeStart = 12.0f;
        float FadeEnd = 24.0f;
    };

    /**
     * @brief M26-D1.1 / M26-D1.2 64-bit Standard-Z InterlockedMin Compute Software Micro-Polygon Rasterizer
     *        and Unified HW/SW `VisBufferDepthExport` merger.
     *        Clears `VisBuffer64` to `0xFFFFFFFF00000000ull` via `CSClearVisBuffer64`, rasterizes
     *        micro-triangles matching hardware top-left fill rules onto either native `R64_UINT`
     *        storage textures or 8x8 tile-swizzled `RWStructuredBuffer<uint64_t>`, and merges surviving
     *        pixels into hardware `VisBuffer` (`R32_UINT`) and `SceneDepth` (`D32_FLOAT` via `SV_Depth`).
     */
    class VisBufferSWRasterizer {
    public:
        VisBufferSWRasterizer() = default;
        KITE_API ~VisBufferSWRasterizer();

        VisBufferSWRasterizer(const VisBufferSWRasterizer&) = delete;
        VisBufferSWRasterizer& operator=(const VisBufferSWRasterizer&) = delete;

        KITE_API bool Init(const VisBufferSWRasterizerDesc& desc = {});
        KITE_API void Shutdown();
        KITE_API bool IsValid() const;

        bool SupportsImagePath() const { return m_ImageReady; }
        bool SupportsBufferFallbackPath() const { return m_BufferReady; }
        bool IsProgrammableReady() const {
            return m_Initialized && (m_ProgImageReady || m_ProgBufferReady);
        }
        bool IsProgrammablePrepared() const { return m_ProgPrepared; }
        bool IsTessellationReady() const {
            return m_Initialized && (m_TessImageReady || m_TessBufferReady);
        }
        bool IsTessellationPrepared() const { return m_TessPrepared; }
        uint64_t GetTessDiceQueueBytes() const { return m_TessDiceQueueBytes; }
        bool UsesBufferFallbackByDefault() const { return m_DefaultUseBufferFallback; }
        bool HasDepthExportPipelines() const { return m_DepthExportImageReady || m_DepthExportBufferReady; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }
        const RootSignatureValidationResult& GetLayoutValidation() const { return m_LayoutValidation; }
        const RootSignatureValidationResult& GetDepthExportLayoutValidation() const { return m_DepthExportLayoutValidation; }
        uint32_t GetActiveSlotIndex() const { return static_cast<uint32_t>(m_ActiveSlot); }

        KITE_API static RHI::RHITextureDesc MakeTransientImageDesc(
            uint32_t width, uint32_t height, const std::string& debugName = "VisBuffer64_Image");
        KITE_API static RHI::RHIBufferDesc MakeTransientBufferDesc(
            uint32_t width, uint32_t height, const std::string& debugName = "VisBuffer64_Buffer");

        KITE_API bool BeginFrame();
        KITE_API bool Prepare(const VisBufferSWDispatchInputs& inputs);

        KITE_API bool DeclareClearAndRasterPass(RenderGraph& graph,
                                                std::string_view passName,
                                                const VisBufferSWDispatchInputs& inputs,
                                                std::vector<std::string> dependencies = {}) const;

        KITE_API bool DeclareClearAndRasterReads(RenderGraph& graph,
                                                 std::string_view passName,
                                                 const VisBufferSWDispatchInputs& inputs) const;

        KITE_API bool RecordClear(RHI::RHICommandBuffer& commands);
        KITE_API bool RecordRaster(RHI::RHICommandBuffer& commands);
        KITE_API bool RecordClearAndRaster(RHI::RHICommandBuffer& commands);

        KITE_API bool PrepareProgrammable(const VisBufferSWDispatchInputs& inputs,
                                          float timeSec = 0.0f,
                                          float windStrength = 0.0f,
                                          float windFreq = 1.5f);

        KITE_API bool DeclareProgrammableRasterReads(RenderGraph& graph,
                                                     std::string_view passName,
                                                     const VisBufferSWDispatchInputs& inputs) const;

        KITE_API bool RecordProgrammableRaster(RHI::RHICommandBuffer& commands);

        KITE_API bool PrepareTessellation(const VisBufferTessDispatchInputs& inputs);

        KITE_API bool DeclareTessellationReads(RenderGraph& graph,
                                               std::string_view passName,
                                               const VisBufferTessDispatchInputs& inputs) const;

        KITE_API bool RecordTessellationDice(RHI::RHICommandBuffer& commands);

        KITE_API bool ReadbackTessStats(VisBufferTessStats& outStats) const;

        KITE_API bool PrepareDepthExport(const VisBufferDepthExportInputs& inputs,
                                         bool advanceFrameSlot = false);

        KITE_API bool DeclareDepthExportPass(RenderGraph& graph,
                                             std::string_view passName,
                                             RenderGraph::Resource visBufferRes,
                                             RenderGraph::Resource sceneDepthRes,
                                             RenderGraph::Resource swImageRes,
                                             const VisBufferDepthExportInputs& inputs,
                                             std::vector<std::string> dependencies = {}) const;

        KITE_API bool DeclareDepthExportReads(RenderGraph& graph,
                                              std::string_view passName,
                                              const VisBufferDepthExportInputs& inputs) const;

        KITE_API bool RecordDepthExport(RHI::RHICommandBuffer& commands,
                                        const VisBufferDepthExportInputs& inputs,
                                        bool manageRenderingPass = true);

        KITE_API void StampCompletion(RHI::RHICompletionToken token);

        /// Test/diagnostic helpers (NEVER called during normal frame submission).
        KITE_API bool ReadbackStats(VisBufferSWRasterStats& outStats) const;
        KITE_API bool ReadbackVisBuffer64(const VisBufferSWTarget& target,
                                          std::vector<uint64_t>& outLinearPixels) const;

    private:
        struct alignas(16) ClearConstants {
            uint32_t Width = 0u;
            uint32_t Height = 0u;
            uint32_t ClearLo = kVisBuffer64ClearLo;
            uint32_t ClearHi = kVisBuffer64ClearHi;
        };
        static_assert(sizeof(ClearConstants) == 16);

        struct SlotResources {
            RHI::RHIBuffer ClearConstantsBuffer;
            RHI::RHIBuffer RasterConstantsBuffer;
            RHI::RHIBuffer ProgRasterConstantsBuffer;
            RHI::RHIBuffer TessConstantsBuffer;
            RHI::RHIBuffer StatsBuffer;
            RHI::RHIBuffer TessStatsBuffer;
            RHI::RHIBuffer DepthExportConstantsBuffer;
            nri::DescriptorSet* ClearImageSpace2Set = nullptr;
            nri::DescriptorSet* ClearBufferSpace2Set = nullptr;
            nri::DescriptorSet* RasterImageSpace2Set = nullptr;
            nri::DescriptorSet* RasterBufferSpace2Set = nullptr;
            nri::DescriptorSet* RasterSpace8Set = nullptr;
            nri::DescriptorSet* ProgRasterImageSpace2Set = nullptr;
            nri::DescriptorSet* ProgRasterBufferSpace2Set = nullptr;
            nri::DescriptorSet* ProgRasterSpace8Set = nullptr;
            nri::DescriptorSet* ProgRasterSpace9Set = nullptr;
            nri::DescriptorSet* TessImageSpace2Set = nullptr;
            nri::DescriptorSet* TessBufferSpace2Set = nullptr;
            nri::DescriptorSet* TessSpace8Set = nullptr;
            nri::DescriptorSet* TessSpace9Set = nullptr;
            nri::DescriptorSet* DepthExportImageSpace8Set = nullptr;
            nri::DescriptorSet* DepthExportBufferSpace8Set = nullptr;
        };

        bool CreatePipelines();
        bool CreateProgrammablePipelines();
        void ShutdownProgrammable();
        bool CreateTessellationPipelines();
        void ShutdownTessellation();
        bool InitSlots();
        bool ResolveUseBufferFallback(const VisBufferSWTarget& target, bool& outUseBuffer) const;
        nri::Pipeline* GetOrCreateDepthExportPipeline(nri::Format depthFormat, bool useBufferFallback);

        VisBufferSWRasterizerDesc m_Desc{};
        std::string m_Diagnostic;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_Prepared = false;
        bool m_DepthExportPrepared = false;
        bool m_ImageReady = false;
        bool m_BufferReady = false;
        bool m_DepthExportImageReady = false;
        bool m_DepthExportBufferReady = false;
        bool m_DefaultUseBufferFallback = false;
        size_t m_ActiveSlot = 0u;

        RootSignatureValidationResult m_LayoutValidation{};
        RootSignatureValidationResult m_DepthExportLayoutValidation{};
        RHI::RHIPipelineLayout m_ClearImageLayout;
        RHI::RHIPipelineLayout m_ClearBufferLayout;
        RHI::RHIPipelineLayout m_RasterImageLayout;
        RHI::RHIPipelineLayout m_RasterBufferLayout;
        RHI::RHIPipelineLayout m_DepthExportImageLayout;
        RHI::RHIPipelineLayout m_DepthExportBufferLayout;

        nri::Pipeline* m_ClearImagePSO = nullptr;
        nri::Pipeline* m_ClearBufferPSO = nullptr;
        nri::Pipeline* m_ClearStatsImagePSO = nullptr;
        nri::Pipeline* m_ClearStatsBufferPSO = nullptr;
        nri::Pipeline* m_RasterImagePSO = nullptr;
        nri::Pipeline* m_RasterBufferPSO = nullptr;

        RHI::RHIShaderBytecode m_DepthExportImageVS;
        RHI::RHIShaderBytecode m_DepthExportImagePS;
        RHI::RHIShaderBytecode m_DepthExportBufferVS;
        RHI::RHIShaderBytecode m_DepthExportBufferPS;
        std::unordered_map<uint64_t, nri::Pipeline*> m_DepthExportPSOs;

        RHI::RHIDescriptorRing m_DescriptorRing;
        RHI::RHIBuffer m_FallbackQueueDummyBuffer;
        std::vector<SlotResources> m_Slots;

        bool m_PreparedUseBuffer = false;
        bool m_PreparedUseIndirectQueue = false;
        uint32_t m_PreparedWidth = 0u;
        uint32_t m_PreparedHeight = 0u;
        uint32_t m_PreparedClusterCount = 0u;
        uint64_t m_PreparedQueueArgsOffset = 0ull;

        bool m_DepthExportUseBuffer = false;
        nri::Texture* m_ActiveExportImageNative = nullptr;
        nri::Buffer* m_ActiveExportBufferNative = nullptr;
        RHI::RHIResourceLease m_ActiveExportSourceLease;

        nri::Texture* m_ActiveImageNative = nullptr;
        nri::Buffer* m_ActiveBufferNative = nullptr;
        nri::Buffer* m_ActiveInstancesNative = nullptr;
        nri::Buffer* m_ActiveSelectedClustersNative = nullptr;
        nri::Buffer* m_ActiveArenaNative = nullptr;
        nri::Buffer* m_ActiveDeformedArenaNative = nullptr;
        nri::Buffer* m_ActiveVGPagePoolNative = nullptr;
        nri::Buffer* m_ActiveSWQueueNative = nullptr;
        nri::Buffer* m_ActiveDispatchArgsNative = nullptr;

        RHI::RHIResourceLease m_ActiveTargetLease;
        RHI::RHIResourceLease m_ActiveInstancesLease;
        RHI::RHIResourceLease m_ActiveSelectedClustersLease;
        RHI::RHIResourceLease m_ActiveArenaLease;
        RHI::RHIResourceLease m_ActiveDeformedArenaLease;
        RHI::RHIResourceLease m_ActiveVGPagePoolLease;
        RHI::RHIResourceLease m_ActiveSWQueueLease;
        RHI::RHIResourceLease m_ActiveDispatchArgsLease;

        RHI::BindlessTierBudget m_Space9Budget{};
        bool m_ProgImageReady = false;
        bool m_ProgBufferReady = false;
        bool m_ProgPrepared = false;
        bool m_ProgPreparedUseBuffer = false;
        bool m_ProgPreparedUseIndirectQueue = false;
        uint32_t m_ProgPreparedClusterCount = 0u;
        uint64_t m_ProgPreparedQueueArgsOffset = 0ull;
        RHI::RHIPipelineLayout m_ProgRasterImageLayout;
        RHI::RHIPipelineLayout m_ProgRasterBufferLayout;
        nri::Pipeline* m_ProgRasterImagePSO = nullptr;
        nri::Pipeline* m_ProgRasterBufferPSO = nullptr;
        nri::Texture* m_ActiveProgImageNative = nullptr;
        nri::Buffer* m_ActiveProgBufferNative = nullptr;
        nri::Buffer* m_ActiveProgInstancesNative = nullptr;
        nri::Buffer* m_ActiveProgSelectedClustersNative = nullptr;
        nri::Buffer* m_ActiveProgArenaNative = nullptr;
        nri::Buffer* m_ActiveProgDeformedArenaNative = nullptr;
        nri::Buffer* m_ActiveProgVGPagePoolNative = nullptr;
        nri::Buffer* m_ActiveProgQueueNative = nullptr;
        nri::Buffer* m_ActiveProgDispatchArgsNative = nullptr;
        RHI::RHIResourceLease m_ActiveProgTargetLease;
        RHI::RHIResourceLease m_ActiveProgInstancesLease;
        RHI::RHIResourceLease m_ActiveProgSelectedClustersLease;
        RHI::RHIResourceLease m_ActiveProgArenaLease;
        RHI::RHIResourceLease m_ActiveProgDeformedArenaLease;
        RHI::RHIResourceLease m_ActiveProgVGPagePoolLease;
        RHI::RHIResourceLease m_ActiveProgQueueLease;
        RHI::RHIResourceLease m_ActiveProgDispatchArgsLease;

        bool m_TessImageReady = false;
        bool m_TessBufferReady = false;
        bool m_TessPrepared = false;
        bool m_TessPreparedUseBuffer = false;
        bool m_TessPreparedUseIndirectQueue = false;
        uint32_t m_TessPreparedClusterCount = 0u;
        uint64_t m_TessPreparedQueueArgsOffset = 0ull;
        uint64_t m_TessDiceQueueBytes = 0ull;
        nri::Pipeline* m_TessClearStatsImagePSO = nullptr;
        nri::Pipeline* m_TessClearStatsBufferPSO = nullptr;
        nri::Pipeline* m_TessDiceImagePSO = nullptr;
        nri::Pipeline* m_TessDiceBufferPSO = nullptr;
        nri::Texture* m_ActiveTessImageNative = nullptr;
        nri::Buffer* m_ActiveTessBufferNative = nullptr;
        nri::Buffer* m_ActiveTessInstancesNative = nullptr;
        nri::Buffer* m_ActiveTessSelectedClustersNative = nullptr;
        nri::Buffer* m_ActiveTessArenaNative = nullptr;
        nri::Buffer* m_ActiveTessDeformedArenaNative = nullptr;
        nri::Buffer* m_ActiveTessVGPagePoolNative = nullptr;
        nri::Buffer* m_ActiveTessQueueNative = nullptr;
        nri::Buffer* m_ActiveTessDispatchArgsNative = nullptr;
        RHI::RHIResourceLease m_ActiveTessTargetLease;
        RHI::RHIResourceLease m_ActiveTessInstancesLease;
        RHI::RHIResourceLease m_ActiveTessSelectedClustersLease;
        RHI::RHIResourceLease m_ActiveTessArenaLease;
        RHI::RHIResourceLease m_ActiveTessDeformedArenaLease;
        RHI::RHIResourceLease m_ActiveTessVGPagePoolLease;
        RHI::RHIResourceLease m_ActiveTessQueueLease;
        RHI::RHIResourceLease m_ActiveTessDispatchArgsLease;
    };

} // namespace Kite
