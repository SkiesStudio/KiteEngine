#pragma once

#include <Kite/Export.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/LocalShadowMap.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIIndirectCommandBatch.hpp>
#include <Kite/RHI/RHIPipeline.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    inline constexpr uint32_t kGPUCullModeShadowView         = 1u << 0;
    inline constexpr uint32_t kGPUCullModeEnableFrustum      = 1u << 1;
    inline constexpr uint32_t kGPUCullModeEnableGPUDiscreteLOD = 1u << 2;
    inline constexpr uint32_t kGPUCullModeUseInstanceLOD     = 1u << 3;
    inline constexpr uint32_t kGPUCullModeZeroUnusedFixedCount = 1u << 4;
    inline constexpr uint32_t kGPUCullModeOrthoAllowBehindNear = 1u << 5;

    /// Byte-locked 256-byte per-view/bucket compute cull request matching GPUFrustumLODCull.hlsl.
    struct alignas(16) GPUCullViewDesc {
        glm::vec4 ViewProjCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 ViewProjCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 ViewProjCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 ViewProjCol3{ 0.0f, 0.0f, 0.0f, 1.0f };

        glm::vec4 ViewCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 ViewCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 ViewCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 ViewCol3{ 0.0f, 0.0f, 0.0f, 1.0f };

        glm::vec4 LODParams0{ 0.0f };
        glm::vec4 LODParams1{ 0.0f };
        glm::vec4 LODThresholds{ 1.0f, 0.35f, 0.16f, 0.06f };

        glm::uvec4 RangeParams{ 0u };  // CandidateBase, CandidateCount, ArgBase, ArgCapacity
        glm::uvec4 OutputParams{ 0u }; // LookupBase, CountSlotIndex, TotalVisibleSlotIndex, PipelineBucketFilter
        glm::uvec4 PolicyFlags{ 0u };  // RequiredInstanceFlags, ExcludedInstanceFlags, ModeFlags, DecisionBase
        glm::uvec4 Reserved0{ 0u };
        glm::vec4 CullPolicy{0.0f}; // Width, default pixels, distance scale, screen scale
    };
    static_assert(sizeof(GPUCullViewDesc) == 256, "GPUCullViewDesc must be exactly 256 bytes");

    struct GPUIndirectCullerDesc {
        uint32_t MaxDrawCount         = 4096u;
        uint32_t MaxViews             = 48u;
        uint32_t MaxCandidatesPerView = 4096u;
        RHI::RHIIndirectCountMode RequestedCountMode = RHI::RHIIndirectCountMode::Auto;
        uint32_t FrameSlotCount       = 3u;
        std::string DebugName         = "GPUIndirectCuller";
    };

    struct GPUCullReferenceViewOutput {
        uint32_t EmittedCount      = 0u;
        uint32_t TotalVisibleCount = 0u;
        bool     Overflowed        = false;
        std::vector<nri::DrawIndexedDesc> Commands;
        std::vector<uint32_t>             InstanceIndices;
        std::vector<uint32_t>             SelectedLODs;
    };

    /**
     * @brief Compute frustum + discrete-LOD indirect command compaction over `space8` (`M23-D2.1` & `M23-D2.2`).
     */
    class GPUIndirectCuller {
    public:
        static constexpr uint32_t kScratchBlocksPerView = 256u; // 256 * 256 = 65536 max candidates/view

        GPUIndirectCuller() = default;
        KITE_API ~GPUIndirectCuller();

        GPUIndirectCuller(const GPUIndirectCuller&) = delete;
        GPUIndirectCuller& operator=(const GPUIndirectCuller&) = delete;

        KITE_API bool Init(const GPUIndirectCullerDesc& desc = {});
        KITE_API void Shutdown();

        KITE_API bool IsValid() const;
        RHI::RHIIndirectCountMode GetResolvedCountMode() const { return m_Batch.GetResolvedMode(); }
        bool UsesHardwareCountBuffer() const { return m_Batch.UsesHardwareCountBuffer(); }
        uint32_t GetPreparedViewCount() const { return m_PreparedViewCount; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        KITE_API bool Prepare(const GPUInstanceStreamSlice& instanceSlice,
                              const UnifiedGeometryArena& arena,
                              std::span<const GPUCullViewDesc> views);

        KITE_API bool DeclareCullPass(RenderGraph& graph, std::string_view passName) const;
        KITE_API bool DeclareDrawPassReads(RenderGraph& graph, std::string_view passName) const;
        KITE_API bool RecordCull(RHI::RHICommandBuffer& commands);

        KITE_API bool BindInstanceLookupVertexStream(RHI::RHICommandBuffer& commands, uint32_t streamSlot = 1u) const;
        KITE_API bool RecordDrawIndexed(RHI::RHICommandBuffer& commands, uint32_t preparedViewIndex) const;
        KITE_API void StampCompletion(RHI::RHICompletionToken token);

        KITE_API const RHI::RHIBuffer* GetActiveArgumentBuffer() const;
        KITE_API const RHI::RHIBuffer* GetActiveCountBuffer() const;
        KITE_API const RHI::RHIBuffer* GetActiveInstanceLookupBuffer() const;

        KITE_API static GPUCullViewDesc BuildCameraCullView(const glm::mat4& viewMatrix,
                                                            const glm::mat4& projMatrixZO,
                                                            float nearClip,
                                                            uint32_t viewportWidth,
                                                            uint32_t viewportHeight,
                                                            const LODSelectionPolicy& lodPolicy,
                                                            uint32_t candidateBase,
                                                            uint32_t candidateCount,
                                                            uint32_t argBase,
                                                            uint32_t argCapacity,
                                                            uint32_t lookupBase,
                                                            uint32_t countSlot,
                                                            uint32_t totalVisibleSlot,
                                                            uint32_t decisionBase,
                                                            uint32_t bucketFilter = kGPUPipelineBucketWildcard,
                                                            uint32_t requiredFlags = kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident,
                                                            uint32_t excludedFlags = 0u,
                                                            uint32_t extraModeFlags = kGPUCullModeEnableFrustum | kGPUCullModeEnableGPUDiscreteLOD);

        KITE_API static GPUCullViewDesc BuildShadowCullView(const ShadowDepthView& shadowView,
                                                            const ShadowLODSelectionPolicy& shadowPolicy,
                                                            uint32_t candidateBase,
                                                            uint32_t candidateCount,
                                                            uint32_t argBase,
                                                            uint32_t argCapacity,
                                                            uint32_t lookupBase,
                                                            uint32_t countSlot,
                                                            uint32_t totalVisibleSlot,
                                                            uint32_t decisionBase,
                                                            uint32_t bucketFilter,
                                                            uint32_t requiredFlags = kGPUInstanceFlagVisible | kGPUInstanceFlagCastsShadows | kGPUInstanceFlagArenaResident,
                                                            uint32_t excludedFlags = kGPUInstanceFlagCutout | kGPUInstanceFlagIsSkinned,
                                                            uint32_t extraModeFlags = kGPUCullModeEnableFrustum | kGPUCullModeEnableGPUDiscreteLOD);

        KITE_API static std::vector<GPUCullReferenceViewOutput> EvaluateReferenceCPU(
            std::span<const GPUInstanceData> instances,
            std::span<const GPUGeometryLODRecord> lodRecordsByInstance,
            std::span<const GPUCullViewDesc> views,
            std::span<const GPUFoliageInstanceMeta> foliageMeta = {});

    private:
        struct SlotScratch {
            RHI::RHIBuffer ViewBuffer;
            RHI::RHIBuffer DecisionsBuffer;
            RHI::RHIBuffer BlockSumsBuffer;
            nri::DescriptorSet* Space2Set = nullptr;
            nri::DescriptorSet* Space8Set = nullptr;
            uint32_t ViewCapacity = 0u;
            uint32_t DecisionCapacity = 0u;
            uint32_t BlockSumCapacity = 0u;
        };

        bool EnsureSlotCapacity(size_t slotIdx, uint32_t viewCount, uint32_t totalDecisions, uint32_t totalBlockSums);

        GPUIndirectCullerDesc m_Desc{};
        RHI::RHIIndirectCommandBatch m_Batch;
        RHI::RHIDescriptorRing m_DescriptorRing;
        RHI::RHIPipelineLayout m_ComputeLayout;
        nri::Pipeline* m_EvalScanPSO = nullptr;
        nri::Pipeline* m_ScanBlocksPSO = nullptr;
        nri::Pipeline* m_EmitIndirectPSO = nullptr;
        std::vector<SlotScratch> m_SlotScratch;

        std::vector<GPUCullViewDesc> m_PreparedViews;
        RHI::RHIBuffer m_FallbackCullMetaBuffer;
        RHI::RHIResourceLease m_ActiveCullMetaLease;
        uint32_t m_MetaMask = 0u;
        RHI::RHIBuffer m_FallbackFoliageMetaBuffer;
        RHI::RHIResourceLease m_ActiveInstanceLease;
        nri::Descriptor* m_ActiveInstanceSRV = nullptr;
        RHI::RHIResourceLease m_ActiveArenaLease;
        nri::Descriptor* m_ActiveArenaSRV = nullptr;
        RHI::RHIResourceLease m_ActiveFoliageMetaLease;
        nri::Descriptor* m_ActiveFoliageMetaSRV = nullptr;
        uint32_t m_ActiveSlot = 0u;
        uint32_t m_PreparedViewCount = 0u;
        uint32_t m_MaxBlocksThisFrame = 0u;
        uint32_t m_MaxEmitBlocksThisFrame = 0u;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Prepared = false;
        std::string m_Diagnostic;
    };

} // namespace Kite
