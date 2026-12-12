#pragma once
#include <Kite/GPUInstanceTelemetry.hpp>

#include <Kite/Export.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/VirtualGeometryStreamingData.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIIndirectCommandBatch.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    class ConservativeHiZPyramid;

    enum class DAGSeedStrategy : uint32_t { Fused, Compact };

    struct DAGInstanceCullOptions {
        const RHI::RHIBuffer* Metadata = nullptr;
        DAGSeedStrategy Strategy = DAGSeedStrategy::Fused;
        float DefaultMinScreenSizePx = 0.0f;
        float DistanceScale = 1.0f;
        float ScreenSizeScale = 1.0f;
        bool RetestInstances = false;
        uint32_t RetestCapacity = UINT32_MAX;
        GPUInstanceTelemetry Identity{};
    };

    struct GPUClusterDAGSelectorDesc {
        uint32_t MaxInstances = 4096u;
        uint32_t MaxOutputClusters = 16384u;
        uint32_t MaxQueueNodes = 0u; // 0 = auto >= max(MaxOutputClusters * 2, 65536)
        RHI::RHIIndirectCountMode RequestedCountMode = RHI::RHIIndirectCountMode::Auto;
        uint32_t FrameSlotCount = 3u;
        std::string DebugName = "GPUClusterDAGSelector";
    };

    /**
     * @brief Zero-readback GPU Compute multi-pass DispatchIndirect N-ary Cluster BVH selector (`M26-C2.1`).
     *        Traverses cooked `CBVH` / `CDAG` hierarchies in `UnifiedGeometryArena` (`space8`) via
     *        ping-pong device queues without cross-workgroup spinlocks and publishes to
     *        `RHIIndirectCommandBatch` + `VisDrawRecord` + `GPUSelectedCluster`.
     */
    class GPUClusterDAGSelector {
    public:
        GPUClusterDAGSelector() = default;
        KITE_API ~GPUClusterDAGSelector();

        GPUClusterDAGSelector(const GPUClusterDAGSelector&) = delete;
        GPUClusterDAGSelector& operator=(const GPUClusterDAGSelector&) = delete;

        KITE_API bool Init(const GPUClusterDAGSelectorDesc& desc = {});
        KITE_API bool EnsureCapacity(uint32_t requiredInstances, uint32_t requiredOutputClusters);
        KITE_API void Shutdown();
        KITE_API bool IsValid() const;

        const std::string& GetDiagnostic() const { return m_Diagnostic; }
        const RootSignatureValidationResult& GetLayoutValidation() const { return m_LayoutValidation; }
        uint32_t GetMaxInstances() const { return m_Desc.MaxInstances; }
        uint32_t GetMaxOutputClusters() const { return m_Desc.MaxOutputClusters; }
        uint32_t GetMaxQueueNodes() const { return m_EffectiveMaxQueueNodes; }
        bool IsPrepared() const { return m_Prepared; }
        bool UsesInstanceRetest() const { return m_Prepared && m_InstanceRetest; }

        KITE_API bool BeginFrame();
        KITE_API bool PollInstanceTelemetry(uint64_t view, GPUInstanceTelemetry& out);

        KITE_API bool Prepare(const DAGCutConstants& constants,
                              std::span<const DAGInstanceInput> inputs,
                              const RHI::RHIBuffer& geometryArena,
                              const RHI::RHIBuffer& instancesBuffer,
                              const ConservativeHiZPyramid* hiZPyramid = nullptr,
                              const RHI::RHIBuffer* deformedArena = nullptr,
                              const VirtualGeometrySceneBindings* vgBindings = nullptr,
                              uint32_t maxActiveBVHDepth = kClusterDAGBVHMaxDepth,
                              const RHI::RHIBuffer* foliageMeta = nullptr,
                              const DAGInstanceCullOptions& cull = {});

        KITE_API bool DeclareSelectTextures(RenderGraph& graph,
                                            std::string_view passName,
                                            std::span<const RenderGraph::Resource> hiZResources,
                                            RenderGraph::Resource failOpenHiZResource,
                                            bool usePyramidLevels) const;

        KITE_API bool DeclareSelectPass(RenderGraph& graph,
                                        std::string_view passName,
                                        const RHI::RHIBuffer& geometryArena,
                                        const RHI::RHIBuffer& instancesBuffer,
                                        const RHI::RHIBuffer* deformedArena = nullptr,
                                        const VirtualGeometrySceneBindings* vgBindings = nullptr,
                                        const RHI::RHIBuffer* foliageMeta = nullptr) const;

        KITE_API bool DeclareSelectReads(RenderGraph& graph,
                                         std::string_view passName,
                                         const RHI::RHIBuffer& geometryArena,
                                         const RHI::RHIBuffer& instancesBuffer,
                                         const RHI::RHIBuffer* deformedArena = nullptr,
                                         const VirtualGeometrySceneBindings* vgBindings = nullptr,
                                         const RHI::RHIBuffer* foliageMeta = nullptr) const;

        KITE_API bool DeclarePhase2SelectPass(RenderGraph& graph,
                                              std::string_view passName,
                                              const RHI::RHIBuffer& geometryArena,
                                              const RHI::RHIBuffer& instancesBuffer,
                                              std::span<const RenderGraph::Resource> currentHiZResources,
                                              RenderGraph::Resource failOpenHiZResource,
                                              bool useCurrentPyramidLevels = true,
                                              const RHI::RHIBuffer* deformedArena = nullptr,
                                              const VirtualGeometrySceneBindings* vgBindings = nullptr,
                                              const RHI::RHIBuffer* foliageMeta = nullptr) const;

        KITE_API bool DeclarePhase2SelectReads(RenderGraph& graph,
                                               std::string_view passName,
                                               const RHI::RHIBuffer& geometryArena,
                                               const RHI::RHIBuffer& instancesBuffer,
                                               const RHI::RHIBuffer* deformedArena = nullptr,
                                               const VirtualGeometrySceneBindings* vgBindings = nullptr,
                                               const RHI::RHIBuffer* foliageMeta = nullptr) const;

        KITE_API bool RecordSelect(RHI::RHICommandBuffer& commands);
        KITE_API bool RecordSelectPhase2(RHI::RHICommandBuffer& commands);

        KITE_API void StampCompletion(RHI::RHICompletionToken token);

        const RHI::RHIIndirectCommandBatch& GetIndirectBatch() const { return m_IndirectBatch; }
        uint32_t GetActiveSlotIndex() const { return static_cast<uint32_t>(m_ActiveSlot); }
        KITE_API const RHI::RHIBuffer* GetVisDrawRecordsBuffer() const;
        KITE_API const RHI::RHIBuffer* GetSelectedClustersBuffer() const;
        KITE_API const RHI::RHIBuffer* GetMeshTaskArgBuffer() const;
        KITE_API const RHI::RHIBuffer* GetSWClusterQueueBuffer() const;
        KITE_API const RHI::RHIBuffer* GetHWClusterQueueBuffer() const;
        KITE_API const RHI::RHIBuffer* GetProgrammableQueueBuffer() const;
        KITE_API const RHI::RHIBuffer* GetQueueDispatchArgsBuffer() const;
        KITE_API const RHI::RHIBuffer* GetQueueCountsBuffer() const;
        KITE_API const RHI::RHIBuffer* GetDeferredNodeQueueBuffer() const;

        /// Test/diagnostic helpers (NEVER called during frame submission).
        KITE_API bool ReadbackSelection(DAGCutTelemetry& outTelemetry,
                                        std::vector<GPUSelectedCluster>& outClusters,
                                        std::vector<VisDrawRecord>& outVisRecords,
                                        std::vector<nri::DrawIndexedDesc>& outArgs) const;

        KITE_API bool ReadbackQueueRouting(DAGQueueRoutingTelemetry& outQueueStats,
                                           std::vector<uint32_t>& outSWQueue,
                                           std::vector<uint32_t>& outHWQueue,
                                           std::vector<uint32_t>& outProgQueue,
                                           std::vector<GPUBVHDispatchArg>* outDispatchArgs = nullptr) const;

    private:
        struct SlotResources {
            RHI::RHIBuffer CutConstantsBuffer;
            RHI::RHIBuffer InputsBuffer;
            RHI::RHIBuffer VisDrawRecordsBuffer;
            RHI::RHIBuffer SelectedClustersBuffer;
            RHI::RHIBuffer MeshTaskArgBuffer;
            RHI::RHIBuffer NodeQueueABuffer;
            RHI::RHIBuffer NodeQueueBBuffer;
            RHI::RHIBuffer QueueCountsBuffer;
            RHI::RHIBuffer CounterReadback;
            RHI::RHICompletionToken CounterToken{};
            GPUInstanceTelemetry Sample{};
            bool Copied = false;
            RHI::RHIBuffer DeferredNodeQueueBuffer;
            RHI::RHIBuffer SWClusterQueueBuffer;
            RHI::RHIBuffer HWClusterQueueBuffer;
            RHI::RHIBuffer ProgrammableQueueBuffer;
            RHI::RHIBuffer BVHDispatchArgsBuffer;
            nri::DescriptorSet* Space2Set = nullptr;
            nri::DescriptorSet* Space2TraverseSet = nullptr;
            nri::DescriptorSet* Space8Set = nullptr;
            nri::DescriptorSet* Space8TraverseSet = nullptr;
            nri::DescriptorSet* Space8Phase2Set = nullptr;
            nri::DescriptorSet* Space8Phase2TraverseSet = nullptr;
        };

        bool CopyInstanceCounters(RHI::RHICommandBuffer& commands);
        bool CreatePipeline();
        bool InitSlots();
        bool RecordBVHTraversalPasses(RHI::RHICommandBuffer& commands, uint32_t phase);

        GPUClusterDAGSelectorDesc m_Desc{};
        uint32_t m_EffectiveMaxQueueNodes = 65536u;
        std::string m_Diagnostic;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_Prepared = false;
        size_t m_ActiveSlot = 0u;
        uint32_t m_PreparedInstanceCount = 0u;
        uint32_t m_ActiveBVHDepth = kClusterDAGBVHMaxDepth;
        bool m_InstanceRetest = false;
        bool m_HasHistoryHiZ = false;
        bool m_HasCurrentHiZ = false;

        RootSignatureValidationResult m_LayoutValidation{};
        RHI::RHIPipelineLayout m_Layout;
        RHI::RHIPipelineLayout m_TraverseLayout;
        RHI::RHIShaderBytecode m_ClearCS;
        RHI::RHIShaderBytecode m_SeedRootsCS;
        RHI::RHIShaderBytecode m_PreCullCS, m_PrefixCS, m_ScatterCS;
        nri::Pipeline* m_PreCullPSO = nullptr;
        nri::Pipeline* m_PrefixPSO = nullptr;
        nri::Pipeline* m_ScatterPSO = nullptr;
        GPUBVHTraversePushConstants m_SeedPush{};
        RHI::RHIBuffer m_NeutralCullMeta;
        RHI::RHIResourceLease m_ActiveCullMetaLease;
        nri::Buffer* m_ActiveCullMetaNative = nullptr;
        RHI::RHIShaderBytecode m_PreparePhase2CS;
        RHI::RHIShaderBytecode m_SeedPhase2CS;
        RHI::RHIShaderBytecode m_PrepArgsCS;
        RHI::RHIShaderBytecode m_TraverseLevelCS;
        RHI::RHIShaderBytecode m_FinalizeMeshTaskCS;
        nri::Pipeline* m_ClearPSO = nullptr;
        nri::Pipeline* m_SeedRootsPSO = nullptr;
        nri::Pipeline* m_PreparePhase2PSO = nullptr;
        nri::Pipeline* m_SeedPhase2PSO = nullptr;
        nri::Pipeline* m_PrepArgsPSO = nullptr;
        nri::Pipeline* m_TraverseLevelPSO = nullptr;
        nri::Pipeline* m_FinalizeMeshTaskPSO = nullptr;

        RHI::RHIIndirectCommandBatch m_IndirectBatch;
        RHI::RHIDescriptorRing m_DescriptorRing;
        std::vector<SlotResources> m_Slots;
        RHI::RHITexture m_FailOpenHiZTex;
        RHI::RHIBuffer m_DummyVGPageTableBuf;
        RHI::RHIBuffer m_DummyVGUintBuf;
        RHI::RHIBuffer m_DummyVGInstDescBuf;
        RHI::RHIBuffer m_DummyVGUAVBuf;
        RHI::RHIBuffer m_DummyFoliageMetaBuf;

        RHI::RHIResourceLease m_ActiveArenaLease;
        RHI::RHIResourceLease m_ActiveDeformedArenaLease;
        RHI::RHIResourceLease m_ActiveInstancesLease;
        RHI::RHIResourceLease m_ActiveFoliageMetaLease;
        std::vector<RHI::RHIResourceLease> m_ActiveVGLeases;
        std::vector<nri::Buffer*> m_ActiveVGReadNatives;
        nri::Buffer* m_ActiveVGKeysNative = nullptr;
        nri::Buffer* m_ActiveVGPrioNative = nullptr;
        std::vector<RHI::RHIResourceLease> m_ActiveHistoryHiZLeases;
        std::vector<RHI::RHIResourceLease> m_ActiveCurrentHiZLeases;
        std::vector<nri::Texture*> m_ActiveHistoryHiZNatives;
        std::vector<nri::Texture*> m_ActiveCurrentHiZNatives;
        nri::Buffer* m_ActiveArenaNative = nullptr;
        nri::Buffer* m_ActiveDeformedArenaNative = nullptr;
        nri::Buffer* m_ActiveInstancesNative = nullptr;
        nri::Buffer* m_ActiveFoliageMetaNative = nullptr;
    };

} // namespace Kite
