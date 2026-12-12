#pragma once

#include <Kite/Export.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIIndirectCommandBatch.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    namespace Passes {
        enum class HiZReductionMode : uint8_t;
        class HiZGenerationPass;
        class PassRecorder;
    }

    inline constexpr uint32_t kGPUClusterCullEnableFrustum     = 1u << 0;
    inline constexpr uint32_t kGPUClusterCullEnableNormalCone  = 1u << 1;
    inline constexpr uint32_t kGPUClusterCullEnableHiZ         = 1u << 2;
    inline constexpr uint32_t kGPUClusterCullZeroUnusedFixed   = 1u << 3;
    inline constexpr uint32_t kGPUClusterCullDAGSelectedMode   = 1u << 4;
    inline constexpr uint32_t kGPUClusterCullSkipSWRaster      = 1u << 5;

    struct GPUClusterCandidate {
        uint32_t InstanceIndex = 0u;
        uint32_t MeshletIndex  = 0xFFFFFFFFu; // 0xFFFFFFFFu = discrete fallback draw
    };
    static_assert(sizeof(GPUClusterCandidate) == 8, "GPUClusterCandidate must be 8 bytes");

    struct alignas(16) GPUClusterCullViewDesc {
        glm::vec4 ViewProjCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 ViewProjCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 ViewProjCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 ViewProjCol3{ 0.0f, 0.0f, 0.0f, 1.0f };

        glm::vec4 PrevViewProjCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 PrevViewProjCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 PrevViewProjCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 PrevViewProjCol3{ 0.0f, 0.0f, 0.0f, 1.0f };

        glm::vec4 ViewCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 ViewCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 ViewCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 ViewCol3{ 0.0f, 0.0f, 0.0f, 1.0f };

        glm::vec4 CameraPosAndNear{ 0.0f, 0.0f, 0.0f, 0.1f };
        glm::vec4 HiZParams{ 0.0f };  // w, h, levelCount, historyValid
        glm::vec4 ProjParams{ 1.0f, 1e-4f, 1e-4f, 0.0f }; // isPersp, hiZEps, coneEps, 0
        glm::uvec4 FilterParams{ 0u }; // reqFlags, exclFlags, bucketFilter, modeFlags
        glm::uvec4 RangeParams{ 0u };  // candidateCount, argCapacity, deferredCapacity, 0
    };
    static_assert(sizeof(GPUClusterCullViewDesc) == 272, "GPUClusterCullViewDesc must be 272 bytes");

    /**
     * @brief Owns ping-pong conservative `max()` depth pyramids across frames for two-phase Hi-Z culling
     *        while cleanly invalidating history on resize, view switches, target generation changes, or cuts.
     */
    class ConservativeHiZPyramid {
    public:
        ConservativeHiZPyramid() = default;
        KITE_API ~ConservativeHiZPyramid();

        ConservativeHiZPyramid(const ConservativeHiZPyramid&) = delete;
        ConservativeHiZPyramid& operator=(const ConservativeHiZPyramid&) = delete;

        KITE_API bool EnsureResolution(uint32_t width, uint32_t height, uint64_t viewID, uint64_t targetGeneration);
        KITE_API void Shutdown();

        KITE_API void InvalidateHistory();
        KITE_API void PromoteCurrentToHistory(const glm::mat4& currentViewProj, uint64_t viewID, uint64_t targetGeneration);

        bool IsValid() const { return m_Initialized && m_LevelCount > 0u; }
        KITE_API bool IsHistoryValid(uint32_t width, uint32_t height, uint64_t viewID, uint64_t targetGeneration) const;
        uint32_t GetWidth() const { return m_Width; }
        uint32_t GetHeight() const { return m_Height; }
        uint32_t GetLevelCount() const { return m_LevelCount; }
        const glm::mat4& GetHistoryViewProj() const { return m_HistoryViewProj; }

        KITE_API std::vector<RHI::RHITexture*> GetCurrentLevelPtrs();
        KITE_API std::vector<RHI::RHITexture*> GetHistoryLevelPtrs();
        RHI::RHITexture* GetFailOpenTexture() { return m_FailOpenOneTex.IsValid() ? &m_FailOpenOneTex : nullptr; }

    private:
        struct Bank {
            std::array<RHI::RHITexture, RHI::RHIViewTargets::MaxHiZLevels> Levels;
        };

        Bank m_Banks[2];
        RHI::RHITexture m_FailOpenOneTex;
        uint32_t m_HistoryBankIndex = 0u;
        uint32_t m_Width = 0u;
        uint32_t m_Height = 0u;
        uint32_t m_LevelCount = 0u;
        uint64_t m_ViewID = 0ull;
        uint64_t m_TargetGeneration = 0ull;
        uint64_t m_DeviceEpoch = 0ull;
        glm::mat4 m_HistoryViewProj{ 1.0f };
        bool m_HistoryValid = false;
        bool m_Initialized = false;
    };

    struct GPUClusterCullerDesc {
        uint32_t MaxCandidates = 16384u;
        uint32_t MaxDrawCount  = 16384u;
        RHI::RHIIndirectCountMode RequestedCountMode = RHI::RHIIndirectCountMode::Auto;
        uint32_t FrameSlotCount = 3u;
        std::string DebugName   = "GPUClusterCuller";
    };

    struct GPUClusterCullPrepParams {
        glm::mat4 ViewMatrix{ 1.0f };
        glm::mat4 ProjMatrixZO{ 1.0f };
        glm::vec3 CameraPosition{ 0.0f };
        float     NearClip       = 0.1f;
        uint64_t  ViewID         = 1ull;
        uint64_t  TargetGeneration = 1ull;
        uint32_t  ModeFlags      = kGPUClusterCullEnableFrustum | kGPUClusterCullEnableNormalCone | kGPUClusterCullEnableHiZ;
        uint32_t  BucketFilter   = kGPUPipelineBucketWildcard;
        uint32_t  RequiredFlags  = kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident;
        uint32_t  ExcludedFlags  = 0u;
        float     HiZDepthEps    = 1e-4f;
        float     ConeEps        = 1e-4f;
    };

    struct GPUClusterConeCPUStats {
        uint32_t TotalEvaluated   = 0u;
        uint32_t VisibleCount     = 0u;
        uint32_t FrustumRejected  = 0u;
        uint32_t ConeRejected     = 0u;
        std::vector<uint32_t> EmittedInstanceIndices;
        std::vector<uint32_t> EmittedMeshletIndices;
    };

    /**
     * @brief Two-phase cluster/meshlet GPU compute culler supporting conservative normal-cone rejection
     *        (`M23-E2`) and two-phase conservative `max()` Hi-Z occlusion culling (`M23-E3`).
     */
    class GPUClusterCuller {
    public:
        KITE_API GPUClusterCuller();
        KITE_API ~GPUClusterCuller();

        GPUClusterCuller(const GPUClusterCuller&) = delete;
        GPUClusterCuller& operator=(const GPUClusterCuller&) = delete;

        KITE_API bool Init(const GPUClusterCullerDesc& desc = {});
        KITE_API bool EnsureCapacity(uint32_t requiredCandidates, uint32_t requiredDrawCount);
        KITE_API void Shutdown();

        KITE_API bool IsValid() const;
        bool IsPrepared() const { return m_Prepared; }
        bool UsesHardwareCountBuffer() const { return m_Phase1Batch.UsesHardwareCountBuffer(); }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        static std::vector<GPUClusterCandidate> BuildCandidatesFromWorld(const RenderWorld& world,
                                                                         const UnifiedGeometryArena& arena);

        bool PrepareTwoPhase(const GPUInstanceStreamSlice& instanceSlice,
                             const UnifiedGeometryArena& arena,
                             std::span<const GPUClusterCandidate> candidates,
                             const GPUClusterCullPrepParams& params,
                             ConservativeHiZPyramid& pyramid);

        KITE_API bool PrepareTwoPhaseDAG(const GPUInstanceStreamSlice& instanceSlice,
                                const UnifiedGeometryArena& arena,
                                const RHI::RHIBuffer& dagSelectedClusters,
                                const RHI::RHIBuffer& dagMeshTaskArg,
                                uint32_t maxCandidateBudget,
                                const GPUClusterCullPrepParams& params,
                                ConservativeHiZPyramid& pyramid,
                                const RHI::RHIBuffer* deformedArena = nullptr);

        bool DeclarePhase1CullPass(RenderGraph& graph,
                                   std::string_view passName,
                                   std::span<const RenderGraph::Resource> historyHiZResources,
                                   RenderGraph::Resource failOpenHiZResource) const;
        bool DeclarePhase1CullTextures(RenderGraph& graph,
                                       std::string_view passName,
                                       std::span<const RenderGraph::Resource> historyHiZResources,
                                       RenderGraph::Resource failOpenHiZResource,
                                       bool historyValid) const;
        bool DeclarePhase1CullReads(RenderGraph& graph, std::string_view passName) const;
        bool DeclarePhase1DrawReads(RenderGraph& graph, std::string_view passName) const;

        KITE_API bool DeclareCurrentMaxHiZPasses(RenderGraph& graph,
                                                 RenderGraph::Resource phase1DepthRes,
                                                 std::span<const RenderGraph::Resource> currentHiZResources,
                                                 std::string_view passPrefix = "HiZMax");
        bool DeclareHiZPyramidPasses(RenderGraph& graph,
                                     RenderGraph::Resource depthRes,
                                     std::span<const RenderGraph::Resource> hiZResources,
                                     std::string_view passPrefix);

        bool DeclarePhase2RetestPass(RenderGraph& graph,
                                     std::string_view passName,
                                     std::span<const RenderGraph::Resource> currentHiZResources,
                                     RenderGraph::Resource failOpenHiZResource) const;
        bool DeclarePhase2RetestTextures(RenderGraph& graph,
                                        std::string_view passName,
                                        std::span<const RenderGraph::Resource> currentHiZResources,
                                        RenderGraph::Resource failOpenHiZResource) const;
        bool DeclarePhase2RetestReads(RenderGraph& graph, std::string_view passName) const;
        bool DeclarePhase2DrawReads(RenderGraph& graph, std::string_view passName) const;

        KITE_API bool RecordPhase1Cull(RHI::RHICommandBuffer& commands);
        bool BindPhase1LookupStream(RHI::RHICommandBuffer& commands, uint32_t streamSlot = 1u) const;
        bool RecordPhase1DrawIndexed(RHI::RHICommandBuffer& commands) const;

        KITE_API bool RecordCurrentMaxHiZ(RHI::RHICommandBuffer& commands,
                                          RenderGraph& graph,
                                          RHI::RHITexture* phase1Depth,
                                          ConservativeHiZPyramid& pyramid,
                                          uint32_t& dispatchCount,
                                          std::string_view passPrefix = "HiZMax",
                                          Passes::PassRecorder* recorder = nullptr);

        bool RecordMinHiZ(RHI::RHICommandBuffer& commands,
                          RenderGraph& graph,
                          RHI::RHITexture* depthSource,
                          std::span<RHI::RHITexture* const> levels,
                          uint32_t& dispatchCount,
                          std::string_view passPrefix = "HiZMin",
                          Passes::PassRecorder* recorder = nullptr);

        KITE_API bool RecordPhase2Retest(RHI::RHICommandBuffer& commands);
        bool BindPhase2LookupStream(RHI::RHICommandBuffer& commands, uint32_t streamSlot = 1u) const;
        bool RecordPhase2DrawIndexed(RHI::RHICommandBuffer& commands) const;

        KITE_API void StampCompletion(RHI::RHICompletionToken token);

        uint32_t GetActiveSlot() const { return m_ActiveSlot; }
        const RHI::RHIIndirectCommandBatch& GetPhase1Batch() const { return m_Phase1Batch; }
        const RHI::RHIIndirectCommandBatch& GetPhase2Batch() const { return m_Phase2Batch; }
        const RHI::RHIBuffer* GetActivePhase1ArgumentBuffer() const { return m_Phase1Batch.GetArgumentBuffer(m_ActiveSlot); }
        const RHI::RHIBuffer* GetActivePhase1CountBuffer() const { return m_Phase1Batch.GetCountBuffer(m_ActiveSlot); }
        const RHI::RHIBuffer* GetActivePhase1LookupBuffer() const { return m_Phase1Batch.GetInstanceLookupBuffer(m_ActiveSlot); }
        const RHI::RHIBuffer* GetActivePhase1MeshTaskArgBuffer() const;
        const RHI::RHIBuffer* GetActivePhase2ArgumentBuffer() const { return m_Phase2Batch.GetArgumentBuffer(m_ActiveSlot); }
        const RHI::RHIBuffer* GetActivePhase2CountBuffer() const { return m_Phase2Batch.GetCountBuffer(m_ActiveSlot); }
        const RHI::RHIBuffer* GetActivePhase2LookupBuffer() const { return m_Phase2Batch.GetInstanceLookupBuffer(m_ActiveSlot); }
        const RHI::RHIBuffer* GetActivePhase2MeshTaskArgBuffer() const;

        static GPUClusterConeCPUStats EvaluateConeReferenceCPU(std::span<const GPUInstanceData> instances,
                                                               std::span<const GPUMeshletDescriptor* const> meshletTablesByInstance,
                                                               std::span<const GPUClusterCandidate> candidates,
                                                               const GPUClusterCullPrepParams& params);

    private:
        struct SlotScratch {
            RHI::RHIBuffer Phase1ViewBuffer;
            RHI::RHIBuffer Phase2ViewBuffer;
            RHI::RHIBuffer CandidatesBuffer;
            RHI::RHIBuffer DeferredBuffer;
            RHI::RHIBuffer DummyDeferredBuffer;
            RHI::RHIBuffer DummyCountsBuffer;
            RHI::RHIBuffer VisDecisionsBuffer;
            RHI::RHIBuffer DefDecisionsBuffer;
            RHI::RHIBuffer BlockSumsBuffer;
            RHI::RHIBuffer Phase1MeshTaskArgBuffer;
            RHI::RHIBuffer Phase2MeshTaskArgBuffer;
            nri::DescriptorSet* Phase1Space2Set = nullptr;
            nri::DescriptorSet* Phase1Space8Set = nullptr;
            nri::DescriptorSet* Phase2Space2Set = nullptr;
            nri::DescriptorSet* Phase2Space8Set = nullptr;
            uint32_t CandidateCapacity = 0u;
        };

        bool PrepareTwoPhaseImpl(const GPUInstanceStreamSlice& instanceSlice,
                                 const UnifiedGeometryArena& arena,
                                 std::span<const GPUClusterCandidate> candidates,
                                 const RHI::RHIBuffer* dagSelectedClusters,
                                 const RHI::RHIBuffer* dagMeshTaskArg,
                                 uint32_t maxCandidateBudget,
                                 const GPUClusterCullPrepParams& params,
                                 ConservativeHiZPyramid& pyramid,
                                 const RHI::RHIBuffer* deformedArena = nullptr);

        bool EnsureSlotCapacity(size_t slotIdx, uint32_t candidateCap);

        GPUClusterCullerDesc m_Desc{};
        RHI::RHIIndirectCommandBatch m_Phase1Batch;
        RHI::RHIIndirectCommandBatch m_Phase2Batch;
        RHI::RHIDescriptorRing m_DescriptorRing;
        RHI::RHIPipelineLayout m_ComputeLayout;
        nri::Pipeline* m_EvalScanPSO = nullptr;
        nri::Pipeline* m_ScanBlocksPSO = nullptr;
        nri::Pipeline* m_EmitPSO = nullptr;
        nri::Pipeline* m_FinalizeMeshArgPSO = nullptr;
        RHI::RHIBuffer m_DAGDummySelectedBuf;
        RHI::RHIBuffer m_DAGDummyMeshArgBuf;
        RHI::RHIResourceLease m_ActiveDAGSelectedLease;
        RHI::RHIResourceLease m_ActiveDAGMeshArgLease;
        bool m_ActiveDAGMode = false;
        std::unique_ptr<Passes::HiZGenerationPass> m_HiZPass;
        std::vector<SlotScratch> m_SlotScratch;

        RHI::RHIResourceLease m_ActiveInstanceLease;
        RHI::RHIResourceLease m_ActiveArenaLease;
        RHI::RHIResourceLease m_ActiveDeformedArenaLease;
        std::vector<RHI::RHIResourceLease> m_ActiveHistoryHiZLeases;
        std::vector<RHI::RHIResourceLease> m_ActiveCurrentHiZLeases;
        uint32_t m_ActiveSlot = 0u;
        uint32_t m_CandidateCount = 0u;
        uint32_t m_Phase1MaxBlocks = 1u;
        uint32_t m_Phase1MaxEmitBlocks = 1u;
        uint32_t m_Phase2MaxBlocks = 1u;
        uint32_t m_Phase2MaxEmitBlocks = 1u;
        uint32_t m_ActiveModeFlags = 0u;
        bool     m_HistoryValidThisFrame = false;
        uint64_t m_DeviceEpoch = 0ull;
        bool     m_Prepared = false;
        std::string m_Diagnostic;
    };

} // namespace Kite
