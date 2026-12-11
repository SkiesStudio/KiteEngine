#pragma once

#include <Kite/Export.hpp>
#include <Kite/RayTracingData.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIAccelerationStructure.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    class MaterialTextureCache;
    class PerspectiveCamera;

    struct RayTracingResolvedMaterial {
        uint32_t BindlessMaterialIndex = 0u;
        bool IsCutout = false;
        bool IsTwoSided = false;
        float AlphaCutoff = 0.5f;
    };

    /**
     * @brief Persistent Bottom-Level & per-frame Top-Level Acceleration Structure manager (M47 Wave 1).
     *
     * Caches static BLAS instances keyed by geometry identity (preferring M44 'RTPR' coarse proxies
     * for opaque meshes while preserving exact geometry for cutout alpha-tested geometry), runs
     * async QueryPool size compaction + RHIAccelerationStructureRetireQueue retirement, builds/refits
     * M38 ComputeSkinningArena skeletal BLASes, resolves space9 bindless material indices + triangle
     * attribute buffers, and constructs an LWC ViewOriginD-relative scene TLAS via RenderGraph.
     */
    class KITE_API RayTracingASManager {
    public:
        static constexpr size_t FrameSlotCount = 3u;
        static constexpr uint32_t kASBuildPassSlot = 0u;

        struct CachedStaticBLAS {
            uint64_t Key = 0ull;
            uint64_t LastUsedFrame = 0ull;
            bool UsedRTPRProxy = false;
            bool IsCutout = false;
            bool BuildRecorded = false;
            bool CompactionRequested = false;
            bool Compacted = false;
            uint32_t QuerySlot = UINT32_MAX;
            uint32_t VertexCount = 0u;
            uint32_t IndexCount = 0u;
            uint32_t VertexStride = sizeof(RHI::RHIVertex3D);
            uint32_t TriVertexOffset = 0u;
            uint32_t TriIndexOffset = 0u;

            RHI::RHIAccelerationStructure BLAS;
            RHI::RHIBottomLevelGeometryDesc GeomDesc{};
            RHI::RHIBuffer OwnedProxyVB;
            RHI::RHIBuffer OwnedProxyIB;
            std::shared_ptr<const RHI::RHIMeshView> RetainedMeshView;

            std::vector<GPURayTracingVertexAttr> AttrVertices;
            std::vector<uint32_t> AttrIndices;
        };

        struct DynamicSkinBLAS {
            uint64_t SkinKey = 0ull;
            uint64_t LastUsedFrame = 0ull;
            uint32_t VertexCount = 0u;
            uint32_t IndexCount = 0u;
            uint32_t TriVertexOffset = 0u;
            uint32_t TriIndexOffset = 0u;
            bool Built = false;
            bool UpdateOnly = false;
            RHI::RHIAccelerationStructure BLAS;
            RHI::RHIBottomLevelGeometryDesc GeomDesc{};
            std::shared_ptr<const RHI::RHISkinnedMeshView> RetainedSkinnedView;
            RHI::RHIResourceLease RetainedDeformedArena;
        };

        class KITE_API ASBuildStagePass final : public IRenderPass {
        public:
            explicit ASBuildStagePass(RayTracingASManager& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "RayTracingASBuild"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            RayTracingASManager* m_Owner = nullptr;
        };

        RayTracingASManager();
        ~RayTracingASManager();

        RayTracingASManager(const RayTracingASManager&) = delete;
        RayTracingASManager& operator=(const RayTracingASManager&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();
        bool IsInitialized() const { return m_Initialized && m_Device != nullptr; }

        bool PrepareFrame(const RenderWorld& world,
                          const PerspectiveCamera& camera,
                          const ComputeSkinningFrameSlice& skinSlice,
                          MaterialTextureCache* materialTextures,
                          const RayTracingBuildConfig& config,
                          const RHI::RHICompletionToken& previousFrameToken,
                          bool deformedWrittenInGraph = false);

        bool DeclareASPass(RenderGraph& graph);
        bool RecordASPass(RHI::RHICommandBuffer& cmd);
        void StampCompletion(const RHI::RHICompletionToken& token);
        ASBuildStagePass& StagePass() { return m_StagePass; }
        bool HasActiveWork() const { return m_Initialized && m_FrameActive && !m_PlannedInstances.empty(); }

        RayTracingResolvedMaterial ResolveMaterial(const RenderMaterialData& mat, MaterialTextureCache* materialTextures);
        CachedStaticBLAS* AcquireOrCreateStaticBLAS(const RenderMeshRecord& rec,
                                                    bool isCutout,
                                                    const RayTracingBuildConfig& config,
                                                    bool& outBuiltNew);
        bool RecordStaticBLASBuildAndCompaction(RHI::RHICommandBuffer& cmd, const RayTracingBuildConfig& config);
        void RetireStaleAndFlush(const RHI::RHICompletionToken& token);
        bool EnsureGeometryAttributeBuffers();

        const RHI::RHIAccelerationStructure& GetTLAS() const { return m_Slots[m_CurrSlotIndex].TLAS; }
        nri::Descriptor* GetTLASSRV() const {
            const auto& tlas = m_Slots[m_CurrSlotIndex].TLAS;
            return (tlas.IsValid() && tlas.IsBuilt()) ? tlas.GetSRV() : nullptr;
        }
        const RHI::RHIBuffer& GetInstanceMetaBuffer() const { return m_Slots[m_CurrSlotIndex].MetaBuffer; }
        const RHI::RHIBuffer* GetInstanceMetaBufferPtr() const {
            const auto& buf = m_Slots[m_CurrSlotIndex].MetaBuffer;
            return buf.IsValid() ? &buf : nullptr;
        }
        const RHI::RHIBuffer& GetGeoVertexBuffer() const { return m_GeoAttrVertexBuffer; }
        const RHI::RHIBuffer& GetGeoIndexBuffer() const { return m_GeoAttrIndexBuffer; }
        uint32_t GetTLASInstanceCount() const { return m_Telemetry.TLASInstanceCount; }
        bool HasValidTLAS() const {
            const auto& tlas = m_Slots[m_CurrSlotIndex].TLAS;
            return m_FrameActive && tlas.IsValid() && tlas.IsBuilt() && m_Telemetry.TLASInstanceCount > 0u;
        }
        const RayTracingASTelemetry& GetTelemetry() const { return m_Telemetry; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        struct ExternalTerrainProxyDesc {
            bool Valid = false;
            const RHI::RHIBuffer* VertexBuffer = nullptr;
            const RHI::RHIBuffer* IndexBuffer = nullptr;
            uint32_t VertexCount = 0u;
            uint32_t IndexCount = 0u;
            bool BuildInputWrittenInGraph = true;
        };

        void SetExternalTerrainProxy(const ExternalTerrainProxyDesc* proxy) noexcept {
            m_ExternalTerrainProxy = proxy ? *proxy : ExternalTerrainProxyDesc{};
        }

        static uint64_t ComputeStaticBLASKey(const RenderMeshRecord& rec, bool isCutout, bool preferRTPR);
        static glm::mat4 ComputeLWCRelativeTransform(const glm::mat4& worldTransform, const glm::dvec3& viewOriginD);

    private:
        struct CachedMaterialEntry {
            RHI::GPUBindlessMaterialRecord Record{};
            RHI::GPUMaterialReliefRecord ReliefRecord{};
            RHI::BindlessResourceHandle Handle{};
            uint64_t LastUsedFrame = 0ull;
            bool IsCutout = false;
            bool IsTwoSided = false;
            float AlphaCutoff = 0.5f;
        };

        struct PendingCompaction {
            uint64_t StaticBLASKey = 0ull;
            uint32_t QuerySlot = UINT32_MAX;
            RHI::RHICompletionToken BuildToken{};
            RHI::RHIAccelerationStructure CompactedCandidate;
            bool CopyPending = false;
        };

        struct FrameSlot {
            RHI::RHIAccelerationStructure TLAS;
            RHI::RHIBuffer InstanceBuffer;
            RHI::RHIBuffer MetaBuffer;
            RHI::RHIBuffer ScratchBuffer;
            uint32_t TLASCapacity = 0u;
            uint64_t ScratchCapacityBytes = 0ull;
            uint32_t MetaCapacity = 0u;
            RHI::RHICompletionToken CompletionToken{};
        };

        struct PlannedInstance {
            RHI::RHITopLevelInstanceDesc TLASDesc{};
            GPURayTracingInstanceMeta Meta{};
        };

        void PrepareCompactions(const RayTracingBuildConfig& config);
        void ProcessPendingCompactions(RHI::RHICommandBuffer& cmd, const RayTracingBuildConfig& config);
        uint64_t GetEffectiveStaticBLASAddress(uint64_t staticKey, const CachedStaticBLAS& entry) const;
        void FlushRetiredResources();
        bool EnsureSharedBuildScratch(uint64_t requiredBytes);
        bool EnsureSlotBuffers(uint32_t requiredInstanceCount, uint64_t requiredTLASScratch);

        ASBuildStagePass m_StagePass{ *this };
        ComputeSkinningFrameSlice m_CurrSkinSlice{};
        bool m_DeformedWrittenInGraph = false;
        bool m_NeedCompactionReadbackInPass = false;
        std::vector<PendingCompaction> m_CompactionsToCopyThisFrame;

        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_FrameActive = false;
        bool m_GeoAttrDirty = false;
        uint64_t m_FrameCounter = 0ull;
        size_t m_CurrSlotIndex = 0u;
        RayTracingBuildConfig m_ActiveConfig{};

        std::array<FrameSlot, FrameSlotCount> m_Slots{};
        std::unordered_map<uint64_t, CachedStaticBLAS> m_StaticBLASCache;
        std::unordered_map<uint64_t, DynamicSkinBLAS> m_DynamicSkinBLASCache;
        std::unordered_map<uint64_t, std::vector<CachedMaterialEntry>> m_MaterialCache;
        std::vector<RHI::RHIAccelerationStructure> m_PendingRetireOnStamp;
        RHI::RHIAccelerationStructureRetireQueue m_ASRetireQueue;

        nri::QueryPool* m_CompactionQueryPool = nullptr;
        RHI::RHIBuffer m_CompactionReadbackBuffer;
        uint32_t m_CompactionQueryCapacity = 64u;
        uint32_t m_NextCompactionQuerySlot = 0u;
        std::deque<PendingCompaction> m_PendingCompactions;

        std::vector<GPURayTracingVertexAttr> m_HostAttrVertices;
        std::vector<uint32_t> m_HostAttrIndices;
        RHI::RHIBuffer m_GeoAttrVertexBuffer;
        RHI::RHIBuffer m_GeoAttrIndexBuffer;

        std::vector<uint64_t> m_StaticBLASBuildsThisFrame;
        std::vector<uint64_t> m_DynamicSkinBuildsThisFrame;
        ExternalTerrainProxyDesc m_ExternalTerrainProxy{};
        RHI::RHIAccelerationStructure m_TerrainProxyBLAS;
        RHI::RHIBottomLevelGeometryDesc m_TerrainProxyGeomDesc{};
        bool m_TerrainProxyBLASBuilt = false;
        bool m_TerrainProxyBLASUpdateOnly = false;
        bool m_TerrainProxyActiveThisFrame = false;
        std::vector<PlannedInstance> m_PlannedInstances;
        RHI::RHIBuffer m_SharedBuildScratch;
        uint64_t m_SharedBuildScratchBytes = 0ull;

        RayTracingASTelemetry m_Telemetry{};
        std::string m_Diagnostic;
    };

} // namespace Kite
