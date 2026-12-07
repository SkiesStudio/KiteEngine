#pragma once

#include <Kite/ClusteredLightData.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct ClusterLightCullerDesc {
        uint32_t TileSizePx = kClusterTileSizePx;
        uint32_t DepthSlices = kClusterDepthSlices;
        uint32_t MaxLights = kClusterMaxLights;
        uint32_t MaxLightsPerCluster = kClusterDefaultMaxLightsPerCluster;
        uint32_t MaxTotalIndices = kClusterDefaultMaxTotalIndices;
        uint32_t SlotCount = 3u;
        std::string DebugName = "ClusterLightCuller";
    };

    /**
     * @brief Builds the view-frustum 3D cluster grid and runs deterministic GPU light culling
     *        in space3 (C23-13.1, C23-14.1, C23-14.2) for both Forward+ and Visibility Resolve.
     */
    class ClusterLightCuller {
    public:
        ClusterLightCuller() = default;
        ~ClusterLightCuller() { Shutdown(); }

        ClusterLightCuller(const ClusterLightCuller&) = delete;
        ClusterLightCuller& operator=(const ClusterLightCuller&) = delete;

        bool Init(const ClusterLightCullerDesc& desc = {});
        void Shutdown();

        bool IsValid() const { return m_Initialized; }
        bool HasPreparedFrame() const { return m_Prepared; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        bool PrepareFromWorld(const RenderWorld& world,
                              const glm::mat4& viewMatrix,
                              const glm::mat4& projMatrixZO,
                              uint32_t width,
                              uint32_t height,
                              float nearClip,
                              float farClip,
                              bool enabled,
                              float viewportOriginX = 0.0f,
                              float viewportOriginY = 0.0f,
                              std::optional<uint32_t> overrideMaxPerCluster = std::nullopt,
                              std::optional<uint32_t> overrideMaxTotalIndices = std::nullopt,
                              const LightProfileResolver* profileResolver = nullptr,
                              bool reserveGpuParticleLights = false);

        bool PrepareFromLights(const ClusterLightHeader& header,
                               std::span<const ClusteredLightRecord> lights,
                               bool reserveGpuParticleLights = false);

        bool DeclareCullPass(RenderGraph& graph, std::string_view passName = "ClusterLightCull") const;
        bool DeclareConsumerReads(RenderGraph& graph, std::string_view passName, bool activeClustered = true) const;
        bool RecordCull(RHI::RHICommandBuffer& commands);

        void SetDepthTexture(const RHI::RHITexture* depthTex, RenderGraph::Resource depthGraphRes = UINT32_MAX) {
            m_DepthTexture = depthTex;
            m_DepthGraphResource = depthGraphRes;
        }
        void SetEnableTelemetry(bool enable) { m_EnableTelemetry = enable; }
        bool IsTelemetryEnabled() const { return m_EnableTelemetry; }
        bool UsesDepthActiveMask() const { return (m_ActiveHeader.LightAndMode.y & kClusterModeDepthActiveMask) != 0u; }
        const RHI::RHIBuffer* GetActiveClusterMaskBuffer() const;

        void StampCompletion(RHI::RHICompletionToken token);

        nri::Descriptor* GetActiveHeaderSRV() const;
        nri::Descriptor* GetActiveGridSRV() const;
        nri::Descriptor* GetActiveIndicesSRV() const;
        nri::Descriptor* GetActiveLightsSRV() const;

        nri::Descriptor* GetDisabledHeaderSRV() const { return m_DisabledHeaderBuffer.GetSRV(); }
        nri::Descriptor* GetDisabledGridSRV() const { return m_DisabledGridBuffer.GetSRV(); }
        nri::Descriptor* GetDisabledIndicesSRV() const { return m_DisabledIndicesBuffer.GetSRV(); }
        nri::Descriptor* GetDisabledLightsSRV() const { return m_DisabledLightsBuffer.GetSRV(); }

        const RHI::RHIBuffer* GetActiveGridBuffer() const;
        const RHI::RHIBuffer* GetActiveIndicesBuffer() const;
        const RHI::RHIBuffer* GetActiveTelemetryBuffer() const;
        bool UsesMergedBuffers() const { return m_UseMergedBuffers; }
        const RHI::RHIBuffer* GetActiveUploadHeaderBuffer() const;
        const RHI::RHIBuffer* GetActiveUploadLightsBuffer() const;
        const RHI::RHIBuffer* GetActiveMergedHeaderBuffer() const;
        const RHI::RHIBuffer* GetActiveMergedLightsBuffer() const;
        uint32_t GetActiveStaticLightCount() const { return m_ActiveStaticLightCount; }
        uint32_t GetActiveMergedLightCapacity() const { return m_ActiveMergedLightCapacity; }
        bool ReadbackActiveClusterLightCountForTest(uint32_t& outLightCount,
                                                   std::vector<ClusteredLightRecord>* outLights = nullptr) const;

        const ClusterLightHeader& GetLastHeader() const { return m_ActiveHeader; }
        const std::vector<ClusteredLightRecord>& GetLastLights() const { return m_LastLights; }

    private:
        struct SlotScratch {
            RHI::RHIBuffer HeaderBuffer;
            RHI::RHIBuffer LightsBuffer;
            RHI::RHIBuffer MergedHeaderBuffer;
            RHI::RHIBuffer MergedLightsBuffer;
            RHI::RHIBuffer GridBuffer;
            RHI::RHIBuffer IndicesBuffer;
            RHI::RHIBuffer ScratchCountsBuffer;
            RHI::RHIBuffer BlockSumsBuffer;
            RHI::RHIBuffer TelemetryBuffer;
            RHI::RHIBuffer ScratchIndicesBuffer;
            RHI::RHIBuffer ActiveClusterMaskBuffer;
            nri::DescriptorSet* Space2Set = nullptr;
            uint32_t ClusterCapacity = 0u;
            uint32_t IndexCapacity = 0u;
            uint32_t LightCapacity = 0u;
            uint32_t MergedLightCapacity = 0u;
            uint32_t ScratchIndexCapacity = 0u;
            uint32_t MaskWordCapacity = 0u;
        };

        struct PushConstants {
            uint32_t TotalClusters = 0u;
            uint32_t BlockCount = 0u;
            uint32_t ModeFlags = 0u;
            uint32_t Pad = 0u;
        };
        static_assert(sizeof(PushConstants) == 16, "ClusterLightCuller PushConstants must be 16 bytes");

        bool EnsureSlotCapacity(size_t slotIdx, uint32_t clusterCount, uint32_t indexCount,
                                uint32_t lightCount, uint32_t maxPerCluster,
                                bool reserveGpuParticleLights = false);

        ClusterLightCullerDesc m_Desc{};
        bool m_Initialized = false;
        bool m_Prepared = false;
        bool m_UseMergedBuffers = false;
        bool m_LastUseMergedBuffers = false;
        bool m_EnableTelemetry = true;
        size_t m_ActiveSlot = 0u;
        uint32_t m_ActiveStaticLightCount = 0u;
        uint32_t m_ActiveMergedLightCapacity = 0u;
        uint32_t m_LastMergedLightCapacity = 0u;
        uint32_t m_GridGeneration = 0u;
        uint32_t m_ActiveClusterCount = 0u;
        uint32_t m_ActiveBlockCount = 0u;
        const RHI::RHITexture* m_DepthTexture = nullptr;
        RenderGraph::Resource m_DepthGraphResource = UINT32_MAX;
        uint32_t m_DepthWidth = 0u;
        uint32_t m_DepthHeight = 0u;

        RHI::RHIPipelineLayout m_ComputeLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ClearMaskPSO;
        RHI::RHIResourceRef<nri::Pipeline> m_MarkMaskPSO;
        RHI::RHIResourceRef<nri::Pipeline> m_CountPSO;
        RHI::RHIResourceRef<nri::Pipeline> m_ScanPSO;
        RHI::RHIResourceRef<nri::Pipeline> m_WritePSO;
        RHI::RHIDescriptorRing m_DescriptorRing;
        std::vector<SlotScratch> m_SlotScratch;
        RHI::RHITexture m_FallbackDepthTex;

        // Permanent zero-mode fallback buffers bound when clustered lighting is disabled or bypassed (e.g. DDGI capture).
        RHI::RHIBuffer m_DisabledHeaderBuffer;
        RHI::RHIBuffer m_DisabledGridBuffer;
        RHI::RHIBuffer m_DisabledIndicesBuffer;
        RHI::RHIBuffer m_DisabledLightsBuffer;

        ClusterLightHeader m_ActiveHeader{};
        std::vector<ClusteredLightRecord> m_LastLights;
        std::string m_Diagnostic;
    };

} // namespace Kite
