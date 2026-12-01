#pragma once

#include <Kite/ClusterDAGData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIIndirectCommandBatch.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct GPUClusterDAGSelectorDesc {
        uint32_t MaxInstances = 4096u;
        uint32_t MaxOutputClusters = 16384u;
        RHI::RHIIndirectCountMode RequestedCountMode = RHI::RHIIndirectCountMode::Auto;
        uint32_t FrameSlotCount = 3u;
        std::string DebugName = "GPUClusterDAGSelector";
    };

    /**
     * @brief Zero-readback GPU Compute Cluster DAG cut selector (`C23-07.2`).
     *        Traverses cooked `CDAG` hierarchies in `UnifiedGeometryArena` (`space8`) per view and
     *        publishes one complete cut to `RHIIndirectCommandBatch` + `VisDrawRecord` + `GPUSelectedCluster`.
     */
    class GPUClusterDAGSelector {
    public:
        GPUClusterDAGSelector() = default;
        ~GPUClusterDAGSelector();

        GPUClusterDAGSelector(const GPUClusterDAGSelector&) = delete;
        GPUClusterDAGSelector& operator=(const GPUClusterDAGSelector&) = delete;

        bool Init(const GPUClusterDAGSelectorDesc& desc = {});
        void Shutdown();
        bool IsValid() const;

        const std::string& GetDiagnostic() const { return m_Diagnostic; }
        const RootSignatureValidationResult& GetLayoutValidation() const { return m_LayoutValidation; }
        uint32_t GetMaxInstances() const { return m_Desc.MaxInstances; }
        uint32_t GetMaxOutputClusters() const { return m_Desc.MaxOutputClusters; }
        bool IsPrepared() const { return m_Prepared; }

        bool BeginFrame();

        bool Prepare(const DAGCutConstants& constants,
                     std::span<const DAGInstanceInput> inputs,
                     const RHI::RHIBuffer& geometryArena,
                     const RHI::RHIBuffer& instancesBuffer);

        bool DeclareSelectPass(RenderGraph& graph,
                               std::string_view passName,
                               const RHI::RHIBuffer& geometryArena,
                               const RHI::RHIBuffer& instancesBuffer) const;

        bool DeclareSelectReads(RenderGraph& graph,
                                std::string_view passName,
                                const RHI::RHIBuffer& geometryArena,
                                const RHI::RHIBuffer& instancesBuffer) const;

        bool RecordSelect(RHI::RHICommandBuffer& commands);

        void StampCompletion(RHI::RHICompletionToken token);

        const RHI::RHIIndirectCommandBatch& GetIndirectBatch() const { return m_IndirectBatch; }
        uint32_t GetActiveSlotIndex() const { return static_cast<uint32_t>(m_ActiveSlot); }
        const RHI::RHIBuffer* GetVisDrawRecordsBuffer() const;
        const RHI::RHIBuffer* GetSelectedClustersBuffer() const;
        const RHI::RHIBuffer* GetMeshTaskArgBuffer() const;

        /// Test/diagnostic helper (NEVER called during frame submission).
        bool ReadbackSelection(DAGCutTelemetry& outTelemetry,
                               std::vector<GPUSelectedCluster>& outClusters,
                               std::vector<VisDrawRecord>& outVisRecords,
                               std::vector<nri::DrawIndexedDesc>& outArgs) const;

    private:
        struct SlotResources {
            RHI::RHIBuffer CutConstantsCB;
            RHI::RHIBuffer InputsBuffer;
            RHI::RHIBuffer VisDrawRecordsBuffer;
            RHI::RHIBuffer SelectedClustersBuffer;
            RHI::RHIBuffer MeshTaskArgBuffer;
            nri::DescriptorSet* Space2Set = nullptr;
            nri::DescriptorSet* Space8Set = nullptr;
        };

        bool CreatePipeline();
        bool InitSlots();

        GPUClusterDAGSelectorDesc m_Desc{};
        std::string m_Diagnostic;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_Prepared = false;
        size_t m_ActiveSlot = 0u;
        uint32_t m_PreparedInstanceCount = 0u;

        RootSignatureValidationResult m_LayoutValidation{};
        RHI::RHIPipelineLayout m_Layout;
        RHI::RHIShaderBytecode m_ClearCS;
        RHI::RHIShaderBytecode m_SelectCS;
        RHI::RHIShaderBytecode m_FinalizeMeshTaskCS;
        nri::Pipeline* m_ClearPSO = nullptr;
        nri::Pipeline* m_SelectPSO = nullptr;
        nri::Pipeline* m_FinalizeMeshTaskPSO = nullptr;

        RHI::RHIIndirectCommandBatch m_IndirectBatch;
        RHI::RHIDescriptorRing m_DescriptorRing;
        std::vector<SlotResources> m_Slots;

        RHI::RHIResourceLease m_ActiveArenaLease;
        RHI::RHIResourceLease m_ActiveInstancesLease;
    };

} // namespace Kite
