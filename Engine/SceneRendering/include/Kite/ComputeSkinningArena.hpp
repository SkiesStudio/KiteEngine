#pragma once

#include <Kite/Export.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    class GPUSplineClusterDeformer;
    class UnifiedGeometryArena;
    class VirtualShadowMapManager;

    struct DeformedSkinAllocation {
        uint32_t SkinIndex = UINT32_MAX;
        uint32_t VertexByteOffset = 0u;
        uint32_t PrevPosByteOffset = 0u;
        uint32_t CBVHByteOffset = 0u;
        uint32_t CBVHByteSize = 0u;
        uint32_t IndicesByteOffset = 0u; // Absolute byte offset inside DeformedArenaBuffer
        uint32_t TotalIndexCount = 0u;
        uint32_t VertexCount = 0u;
        uint32_t ClusterCount = 0u;
        glm::vec3 ConservativeLocalMin{ 0.0f };
        glm::vec3 ConservativeLocalMax{ 0.0f };
        glm::vec3 ConservativeWorldMin{ 0.0f };
        glm::vec3 ConservativeWorldMax{ 0.0f };
        glm::mat4 PrevWorldTransform{ 1.0f };
        bool HasMotionHistory = false;
        bool Valid = false;
    };

    struct ComputeSkinningFrameSlice {
        const RHI::RHIBuffer* DeformedArenaBuffer = nullptr;
        RHI::RHIResourceLease DeformedArenaLease;
        uint64_t UsedBytes = 0ull;
        uint64_t CapacityBytes = 0ull;
        uint32_t ActiveSkinCount = 0u;
        uint32_t ActiveSplineCount = 0u;
        uint32_t TotalDeformedVertices = 0u;
        uint32_t TotalDeformedClusters = 0u;
        std::vector<DeformedSkinAllocation> SkinAllocations;
        std::vector<DeformedSkinAllocation> SplineMeshAllocations;
    };

    struct ComputeSkinningTelemetry {
        uint32_t ActiveSkinCount = 0u;
        uint32_t DeformedVertexCount = 0u;
        uint32_t DeformedClusterCount = 0u;
        uint32_t FallbackToSpace6Count = 0u;
        uint64_t UsedBytes = 0ull;
        uint64_t CapacityBytes = 0ull;
        uint64_t BudgetBytes = 0ull;
    };

    /**
     * @brief M29 Wave 3 compute skeletal skinning & cluster-BVH refit arena (`C29-07`).
     *        Deforms opt-in (`EnableNaniteDeformation`) canonical skeletal meshes into a frame-ringed
     *        `TransientDeformedArena` (`RHICompletionToken`) completely isolated from static M26 `VPAG`,
     *        tracked under `MemoryDomain::TransientDeformedArena`.
     */
    class KITE_API ComputeSkinningArena {
    public:
        static constexpr size_t FrameSlotCount = 3u;
        static constexpr uint32_t kArenaAlignmentBytes = 64u;

        class SkinningStagePass final : public IRenderPass {
        public:
            explicit SkinningStagePass(ComputeSkinningArena& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "ComputeSkinningArena"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            ComputeSkinningArena* m_Owner = nullptr;
        };

        ComputeSkinningArena();
        ~ComputeSkinningArena();

        ComputeSkinningArena(const ComputeSkinningArena&) = delete;
        ComputeSkinningArena& operator=(const ComputeSkinningArena&) = delete;

        bool Init(RHI::RHIDevice& device, uint32_t budgetMB = 32u);
        void Shutdown();
        bool ReloadShaders(RHI::RHIDevice& device);

        bool IsInitialized() const { return m_Initialized && m_ComputeReady; }
        bool HasActiveDispatches() const;
        const std::string& GetDiagnostic() const { return m_Diagnostic; }
        const ComputeSkinningTelemetry& GetTelemetry() const { return m_Telemetry; }
        SkinningStagePass& StagePass() { return m_StagePass; }

        bool PrepareFrame(const RenderWorld& world,
                          std::span<const RHI::RHISkinPaletteAllocation> paletteAllocations,
                          nri::Descriptor* paletteSRV,
                          nri::Descriptor* skinDrawConstantsCBV,
                          uint32_t budgetMB,
                          ComputeSkinningFrameSlice& outSlice,
                          VirtualShadowMapManager* optionalVSM = nullptr,
                          std::span<const glm::mat4> prevWorldOverrides = {},
                          std::span<const uint8_t> hasMotionOverrides = {},
                          UnifiedGeometryArena* geometryArena = nullptr,
                          RHI::RHICommandBuffer* uploadCmd = nullptr,
                          nri::Descriptor* morphDeltaArenaSRV = nullptr,
                          nri::Descriptor* morphActiveWeightsSRV = nullptr);

        bool RecordComputeDispatches(RHI::RHICommandBuffer& commands, uint32_t* outDispatchCount = nullptr);
        void MarkSlotSubmitted(RHI::RHICompletionToken completion);
        void ClearPreparedFrame();

        /// Test/diagnostic helper: reads back bytes from the most recently prepared slot's deformed arena.
        bool ReadbackDeformedSliceForTest(uint64_t byteOffset, uint64_t byteSize, std::vector<uint8_t>& outBytes) const;

    private:
        struct alignas(16) DispatchCBData {
            uint32_t VertexCount = 0u;
            uint32_t ClusterCount = 0u;
            uint32_t BVHNodeCount = 0u;
            uint32_t BVHClusterIndexCount = 0u;

            uint32_t VertByteOffset = 0u;
            uint32_t PrevPosByteOffset = 0u;
            uint32_t CBVHByteOffset = 0u;
            uint32_t DAGNodesByteOffset = 0u;

            uint32_t BVHNodesByteOffset = 0u;
            uint32_t ClusterIndicesByteOffset = 0u;
            uint32_t IndicesByteOffset = 0u;
            uint32_t ParentErrorsByteOffset = 0u;

            uint32_t TotalCBVHBytes = 0u;
            uint32_t RootBVHNodeIndex = 0u;
            uint32_t MaxBVHDepth = 0u;
            uint32_t PassFlags = 0u;

            uint32_t SCLUDescriptorsOff = 0u;
            uint32_t SCLUVertIndicesOff = 0u;
            uint32_t SCLULocalTrisOff = 0u;
            uint32_t SCLUActiveBonesOff = 0u;

            uint32_t SCLUBVHNodesOff = 0u;
            uint32_t SCLUBVHClusterIndicesOff = 0u;
            uint32_t TotalExpandedIndices = 0u;
            uint32_t Reserved0 = 0u;

            uint32_t MorphTargetCount = 0u;
            uint32_t MorphDataFloat4Offset = 0u;
            uint32_t MorphFlags = 0u;
            uint32_t Reserved1 = 0u;
        };
        static_assert(sizeof(DispatchCBData) == 112u, "DispatchCBData must be 112 bytes");

        struct PendingSkinDispatch {
            std::shared_ptr<const RHI::RHISkinnedMeshView> SkinnedMesh;
            uint32_t VertexCount = 0u;
            uint32_t ClusterCount = 0u;
            uint32_t BVHNodeCount = 0u;
            uint32_t BVHClusterIndexCount = 0u;
            uint32_t MaxBVHDepth = 0u;
            uint32_t SkinDrawCBOffsetBytes = 0u;
            uint32_t PropagateCBSliceOffset = 0u;
            uint32_t FinalizeCBSliceOffset = 0u;
            nri::DescriptorSet* Space2Set = nullptr;
        };

        struct FrameSlot {
            RHI::RHIBuffer DeformedArenaBuffer;
            RHI::RHIBuffer DispatchCBBuffer;
            RHI::RHIBuffer MorphDataBuffer;
            RHI::RHIDescriptorPool Pool;
            nri::DescriptorSet* Space6Set = nullptr;
            uint64_t ArenaCapacityBytes = 0ull;
            uint32_t CBCapacitySlices = 0u;
            uint32_t MorphDataFloat4Capacity = 0u;
            RHI::RHICompletionToken Completion{};
            bool InFlight = false;
        };

        bool CreatePipelines(RHI::RHIDevice& device);
        bool EnsureSlotBuffers(FrameSlot& slot, size_t slotIdx, uint64_t requiredArenaBytes, uint32_t requiredCBSlices, uint32_t requiredMorphFloat4s = 0u);
        bool AcquireIdleSlot(size_t& outSlotIdx);
        void ReleaseTelemetryForSlot(FrameSlot& slot);

        SkinningStagePass m_StagePass;
        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_ComputeReady = false;
        bool m_Prepared = false;
        std::string m_Diagnostic;
        uint64_t m_RegisteredTotalBytes = 0ull;

        RHI::RHIPipelineLayout m_Layout;
        RHI::RHIShaderBytecode m_SkinVerticesCS;
        RHI::RHIShaderBytecode m_RefitClustersCS;
        RHI::RHIShaderBytecode m_RefitBVHInitCS;
        RHI::RHIShaderBytecode m_RefitBVHInternalCS;
        nri::Pipeline* m_SkinVerticesPSO = nullptr;
        nri::Pipeline* m_RefitClustersPSO = nullptr;
        nri::Pipeline* m_RefitBVHInitPSO = nullptr;
        nri::Pipeline* m_RefitBVHInternalPSO = nullptr;

        std::array<FrameSlot, FrameSlotCount> m_Slots{};
        size_t m_ActiveSlot = 0u;
        RHI::RHIBuffer m_DummyMorphBuffer;
        RHI::RHIBuffer m_DummyMorphDeltaBuffer;
        RHI::RHIBuffer m_DummyMorphWeightsBuffer;
        bool m_AnyMorphUsed = false;
        std::unique_ptr<GPUSplineClusterDeformer> m_SplineDeformer;
        nri::Descriptor* m_ActivePaletteSRV = nullptr;
        nri::Descriptor* m_ActiveMorphDeltaSRV = nullptr;
        nri::Descriptor* m_ActiveMorphWeightsSRV = nullptr;
        nri::Descriptor* m_ActiveSkinDrawConstantsCBV = nullptr;
        std::vector<PendingSkinDispatch> m_PendingDispatches;
        ComputeSkinningTelemetry m_Telemetry{};
    };

} // namespace Kite
