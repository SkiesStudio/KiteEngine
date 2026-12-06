#pragma once

#include <Kite/Export.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Kite {

    class UnifiedGeometryArena;
    struct ComputeSkinningFrameSlice;
    struct DeformedSkinAllocation;

    /**
     * @brief M44-C2.1 GPU compute spline-deformed Nanite cluster refitter.
     *        Deforms static UnifiedGeometryArena meshes along spline frames into the
     *        shared TransientDeformedArena buffer and constructs a 4-way Cluster BVH
     *        consumed identically by VisBuffer and VSM cluster traversal.
     */
    class GPUSplineClusterDeformer {
    public:
        static constexpr size_t FrameSlotCount = 3u;
        static constexpr uint32_t kArenaAlignmentBytes = 64u;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();
        bool IsReady() const { return m_Initialized && m_ComputeReady; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        void ClearFrame();
        bool HasPendingDispatches() const { return m_Prepared && !m_Pending.empty(); }
        uint64_t EstimateRequiredArenaBytes(const RenderWorld& world) const;

        bool PrepareFrame(size_t slotIdx,
                          const RenderWorld& world,
                          UnifiedGeometryArena* geometryArena,
                          RHI::RHICommandBuffer* uploadCmd,
                          RHI::RHIBuffer& deformedArenaBuffer,
                          uint64_t& ioCursorBytes,
                          uint64_t maxSlotBytes,
                          ComputeSkinningFrameSlice& outSlice,
                          uint32_t& ioTotalVertices,
                          uint32_t& ioTotalClusters);

        bool DeclareReads(RenderGraph& graph,
                          std::string_view passName,
                          size_t slotIdx) const;

        bool RecordDispatches(RHI::RHICommandBuffer& commands,
                              size_t slotIdx,
                              RHI::RHIBuffer& deformedArenaBuffer,
                              uint32_t* outDispatchCount = nullptr);

    private:
        struct alignas(16) DispatchCBData {
            uint32_t VertexCount = 0u;
            uint32_t IndexCount = 0u;
            uint32_t ClusterCount = 0u;
            uint32_t SampleCount = 0u;

            uint32_t SrcBaseVertex = 0u;
            uint32_t SrcBaseIndex = 0u;
            uint32_t DstVertByteOffset = 0u;
            uint32_t DstPrevPosByteOffset = 0u;

            uint32_t DstCBVHByteOffset = 0u;
            uint32_t DAGNodesByteOffset = 0u;
            uint32_t BVHNodesByteOffset = 0u;
            uint32_t ClusterIndicesByteOffset = 0u;

            uint32_t IndicesByteOffset = 0u;
            uint32_t ParentErrorsByteOffset = 0u;
            uint32_t TotalCBVHBytes = 0u;
            uint32_t BVHNodeCount = 0u;

            uint32_t RootBVHNodeIndex = 0u;
            uint32_t MaxBVHDepth = 0u;
            uint32_t PassFlags = 0u;
            uint32_t SampleBaseOffset = 0u;

            uint32_t FwdComp = 2u;
            uint32_t LatComp = 0u;
            uint32_t FwdSignBits = 0x3F800000u; // +1.0f
            uint32_t LatSignBits = 0xBF800000u; // -1.0f

            glm::vec4 AxisAndRange{ 0.0f };
            glm::vec4 OffsetsAndSpan{ 0.0f };
        };
        static_assert(sizeof(DispatchCBData) == 128u, "Spline DispatchCBData must be 128 bytes");

        struct PendingDispatch {
            uint32_t VertexCount = 0u;
            uint32_t ClusterCount = 0u;
            uint32_t BVHNodeCount = 0u;
            uint32_t MaxBVHDepth = 0u;
            uint32_t PropagateCBSliceOffset = 0u;
            uint32_t FinalizeCBSliceOffset = 0u;
            nri::DescriptorSet* Space2Set = nullptr;
        };

        struct FrameSlot {
            RHI::RHIBuffer SamplesBuffer;
            RHI::RHIBuffer DispatchCBBuffer;
            RHI::RHIDescriptorPool Pool;
            uint32_t SampleCapacity = 0u;
            uint32_t CBCapacitySlices = 0u;
        };

        bool CreatePipelines(RHI::RHIDevice& device);
        bool EnsureSlotBuffers(FrameSlot& slot,
                               size_t slotIdx,
                               uint32_t requiredSamples,
                               uint32_t requiredCBSlices);

        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_ComputeReady = false;
        bool m_Prepared = false;
        std::string m_Diagnostic;

        RHI::RHIPipelineLayout m_Layout;
        RHI::RHIShaderBytecode m_DeformVerticesCS;
        RHI::RHIShaderBytecode m_RefitClustersCS;
        RHI::RHIShaderBytecode m_RefitBVHInitCS;
        RHI::RHIShaderBytecode m_RefitBVHInternalCS;
        nri::Pipeline* m_DeformVerticesPSO = nullptr;
        nri::Pipeline* m_RefitClustersPSO = nullptr;
        nri::Pipeline* m_RefitBVHInitPSO = nullptr;
        nri::Pipeline* m_RefitBVHInternalPSO = nullptr;

        std::array<FrameSlot, FrameSlotCount> m_Slots{};
        RHI::RHIBuffer* m_ActiveGeometryArenaBuf = nullptr;
        RHI::RHIResourceLease m_ActiveGeometryArenaLease;
        std::vector<PendingDispatch> m_Pending;
    };

} // namespace Kite
