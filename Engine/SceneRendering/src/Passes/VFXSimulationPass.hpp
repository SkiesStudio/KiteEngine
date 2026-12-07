#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Kite {
    class RenderWorld;
    struct VFXReadyGeneration;
}

namespace Kite::Passes {

    struct VFXDepthCollisionViewContext {
        const RHI::RHITexture* PrevDepthTexture = nullptr;
        glm::mat4 PrevViewProj{1.0f};
        glm::mat4 PrevInvViewProj{1.0f};
        glm::mat4 PrevProj{1.0f};
        glm::vec3 PrevCamPosLocal{0.0f};
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        bool Valid = false;
    };

    struct VFXSkinnedSurfaceBindingContext {
        const RenderWorld* World = nullptr;
        const RHI::RHISkinPaletteAllocation* SkinAllocations = nullptr;
        size_t SkinAllocationCount = 0u;
        const RHI::RHIBuffer* PaletteBuffer = nullptr;
        nri::Descriptor* PaletteSRV = nullptr;
        const RHI::RHIBuffer* MorphDeltaBuffer = nullptr;
        nri::Descriptor* MorphDeltaSRV = nullptr;
        const RHI::RHIBuffer* MorphWeightsBuffer = nullptr;
        nri::Descriptor* MorphWeightsSRV = nullptr;
    };

    struct VFXGpuPoolRenderView {
        const RHI::RHIBuffer* RenderParticlesBuffer = nullptr;
        const RHI::RHIBuffer* AliveIndicesBuffer = nullptr;
        const RHI::RHIBuffer* IndirectArgsBuffer = nullptr;
        const RHI::RHIBuffer* CountersBuffer = nullptr;
        const RHI::RHIBuffer* RibbonNodesBuffer = nullptr;
        const RHI::RHIBuffer* RibbonIndicesBuffer = nullptr;
        uint32_t PoolCapacity = 0u;
        uint64_t LastSimulatedLogicalTickID = 0ull;
        bool IsRibbon = false;
    };

    class VFXSimulationPass final : public IRenderPass {
    public:
        struct FrameInputs {
            bool Enabled = false;
            uint32_t* DispatchCount = nullptr;
        };

        class DepthHistoryCopyStage final : public IRenderPass {
        public:
            struct FrameInputs {
                bool Enabled = false;
                RenderGraph::Resource SceneDepthRes = UINT32_MAX;
                nri::Texture* SceneDepthNative = nullptr;
                RHI::RHITexture* DestHistoryTex = nullptr;
                bool* OutCopiedFlag = nullptr;
            };

            DepthHistoryCopyStage() = default;
            void SetFrameInputs(const FrameInputs& inputs) { m_Inputs = inputs; }

            const char* GetName() const override { return "VFXDepthHistoryCopy"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            FrameInputs m_Inputs{};
            PassRecorder m_Recorder;
        };

        VFXSimulationPass() = default;
        ~VFXSimulationPass() override { Shutdown(); }

        VFXSimulationPass(const VFXSimulationPass&) = delete;
        VFXSimulationPass& operator=(const VFXSimulationPass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();
        bool IsInitialized() const { return m_Initialized; }

        bool PrepareFrame(const RenderWorld& world, const VFXDepthCollisionViewContext* depthCtx = nullptr);
        bool BindSkinnedSurfaceContext(const VFXSkinnedSurfaceBindingContext& skinCtx);
        void SetFrameInputs(const FrameInputs& inputs) { m_PendingInputs = inputs; }
        void StampCompletion(const RHI::RHICompletionToken& token);
        DepthHistoryCopyStage& DepthCopyStage() { return m_DepthCopyStage; }

        bool HasAnyDepthCollisionEmitter() const;
        bool HasAnyEventRingEmitter() const;
        const RHI::RHITexture* FindFallbackDepthHistory(uint64_t viewKey,
                                                        uint32_t width,
                                                        uint32_t height,
                                                        RHI::RHITextureFormat format) const;
        RHI::RHITexture* EnsureFallbackDepthHistory(uint64_t viewKey,
                                                    uint32_t width,
                                                    uint32_t height,
                                                    RHI::RHITextureFormat format);

        const char* GetName() const override { return "VFXSimulation"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        VFXGpuPoolRenderView GetEmitterRenderView(uint64_t poolKey) const;
        bool HasPendingOrActiveGpuWork() const { return !m_PreparedSteps.empty(); }
        const std::vector<VFXGpuAsyncPoolTelemetry>& GetLatestAsyncTelemetry() const {
            return m_LatestAsyncTelemetry;
        }

        // Test-only post-frame counter inspection (WaitIdle + Copy; NEVER called inside RenderScene).
        bool ReadbackPoolDiagnosticsForTest(uint64_t poolKey, VFXGpuPoolCountersReadback& out) const;
        bool ReadbackRenderParticlesForTest(uint64_t poolKey, std::vector<VFXRenderParticle>& outParticles) const;
        bool ReadbackRibbonDiagnosticsForTest(uint64_t poolKey, VFXGpuRibbonDiagnosticsReadback& out) const;

        uint32_t GetLastFrameBarrierCount() const { return m_LastFrameBarrierCount; }
        uint32_t GetLastFrameDispatchCount() const { return m_LastFrameDispatchCount; }

        const RHI::RHIPipelineLayout& GetPipelineLayout() const { return m_LayoutIndirectDispatch; }
        void RegisterCustomGeneration(uint64_t customKey, std::shared_ptr<const VFXReadyGeneration> generation);
        void UnregisterCustomGeneration(uint64_t customKey);
        void ClearCustomGenerations();

    private:
        struct GpuPool {
            uint64_t PoolKey = 0ull;
            uint32_t Capacity = 0u;
            uint64_t BufferGeneration = 0ull;
            uint64_t TrackedTelemetryBytes = 0ull;
            uint64_t LastSimulatedLogicalTickID = 0ull;
            uint64_t LastTouchedFrame = 0ull;
            bool Initialized = false;
            bool IsRibbon = false;
            uint32_t RibbonMaxNodesPerTrail = 0u;
            bool RibbonInitialized = false;
            glm::dvec3 LastViewOriginD{0.0};
            bool HasLastViewOriginD = false;

            RHI::RHIBuffer StateBuffer;
            RHI::RHIBuffer FreeStackBuffer;
            RHI::RHIBuffer FreeCountBuffer;
            RHI::RHIBuffer AliveABuffer;
            RHI::RHIBuffer AliveBBuffer;
            RHI::RHIBuffer CountersBuffer;
            RHI::RHIBuffer RenderParticlesBuffer;
            RHI::RHIBuffer IndirectArgsBuffer;
            RHI::RHIBuffer SimDispatchArgsBuffer;
            RHI::RHIBuffer RibbonTrailHeadersBuffer;
            RHI::RHIBuffer RibbonSamplesBuffer;
            RHI::RHIBuffer RibbonNodesBuffer;
            RHI::RHIBuffer RibbonIndicesBuffer;
            RHI::RHIBuffer RibbonCountersBuffer;
        };

        struct CachedGpuVectorField {
            uint64_t ContentHash = 0ull;
            uint64_t TrackedBytes = 0ull;
            uint64_t LastTouchedFrame = 0ull;
            RHI::RHITexture Texture;
        };

        struct CachedGpuMeshSurface {
            uint64_t ContentHash = 0ull;
            uint64_t TrackedBytes = 0ull;
            uint64_t LastTouchedFrame = 0ull;
            RHI::RHIBuffer AliasBuffer;
            RHI::RHIBuffer VertexBuffer;
        };

        struct FrameBridgeBinding {
            const RHI::RHITexture* VectorFieldTexture = nullptr;
            const RHI::RHIBuffer* MeshAliasBuffer = nullptr;
            const RHI::RHIBuffer* MeshVertexBuffer = nullptr;
            nri::Descriptor* SkeletalVertexSRV = nullptr;
            RHI::RHIResourceLease SkeletalVertexLease;
        };

        struct PreparedStep {
            uint64_t PoolKey = 0ull;
            uint64_t LogicalTickID = 0ull;
            uint64_t CustomShaderKey = 0ull;
            uint32_t PoolCapacity = 0u;
            uint32_t ParamsCBOffsetBytes = 0u;
            uint32_t PendingRateSpawns = 0u;
            uint32_t BridgeSpawnOffset = 0u;
            uint32_t BridgeSpawnCount = 0u;
            uint32_t PrewarmTickCount = 0u;
            float PrewarmStepDt = 1.0f / 60.0f;
            uint32_t PrewarmCBBaseOffsetBytes = 0u;
            std::vector<uint32_t> PrewarmTickSpawns;
            bool NeedsInit = false;
            bool NeedsSimulate = false;
            bool UsesDepthCollision = false;
            bool UsesEventRing = false;
            bool ListensToEventRing = false;
            bool IsRibbon = false;
            uint32_t RibbonMaxNodesPerTrail = 32u;
            uint32_t RibbonParamsCBOffsetBytes = 0u;
            uint32_t BridgeSlotIndex = 0u;
            int32_t SkinnedWorldSkinIndex = -1;
            bool UseSkinnedSurface = false;
            VFXGpuUberParams Params{};
            VFXGpuRibbonParams RibbonParams{};
        };

        struct FrameSlot {
            struct CachedUavKey {
                uint64_t PoolKey = 0ull;
                uint64_t BufferGeneration = 0ull;
                bool operator==(const CachedUavKey&) const = default;
            };

            RHI::RHIBuffer ParamsCBVBuffer;
            RHI::RHIBuffer RibbonParamsCBVBuffer;
            RHI::RHIBuffer WindCB;
            RHI::RHIBuffer FrameSimCB;
            RHI::RHIBuffer BridgeSpawnBuffer;
            RHI::RHIBuffer ForceFieldsBuffer;
            RHI::RHIBuffer CollidersBuffer;
            RHI::RHIBuffer CurveLutStagingBuffer;
            RHI::RHITexture CurveLutTexture;
            const RHI::RHITexture* BoundPrevDepthTexture = nullptr;
            RHI::RHIBuffer AsyncCountersReadbackBuffer;
            RHI::RHIDescriptorPool DescriptorPool;
            nri::DescriptorSet* WriteArgsBridgeSet = nullptr;
            nri::DescriptorSet* IndirectBridgeSet = nullptr;
            nri::DescriptorSet* SkinningSet = nullptr;
            std::vector<nri::DescriptorSet*> IndirectBridgeSets;
            std::vector<nri::DescriptorSet*> WriteArgsUavSets;
            std::vector<nri::DescriptorSet*> IndirectUavSets;
            std::vector<nri::DescriptorSet*> RibbonUavSets;
            std::vector<CachedUavKey> CachedUavKeys;
            std::vector<CachedUavKey> CachedRibbonUavKeys;
            std::vector<uint64_t> AsyncReadbackPoolKeys;
            std::vector<uint32_t> AsyncReadbackCapacities;
            uint32_t ParamsCapacityCount = 0u;
            uint32_t RibbonParamsCapacityCount = 0u;
            uint32_t BridgeCapacityCount = 0u;
            uint32_t ForceFieldsCapacityCount = 0u;
            uint32_t CollidersCapacityCount = 0u;
            uint32_t CurveLutWidth = 128u;
            uint32_t CurveLutAllocRows = 0u;
            uint32_t CurveLutUsedRows = 0u;
            uint64_t UploadedCurveLutHash = 0ull;
            uint64_t TrackedCurveLutBytes = 0ull;
            bool CurveLutNeedsUpload = false;
            uint32_t AsyncReadbackCapacityCount = 0u;
            bool AsyncReadbackPending = false;
            RHI::RHICompletionToken LastUsedToken{};
        };

        bool CompileComputePipelines(RHI::RHIDevice& device);
        bool CreateFrameResources(RHI::RHIDevice& device);
        GpuPool* AcquireOrResizePool(uint64_t poolKey,
                                     uint32_t capacity,
                                     bool forceReset,
                                     bool isRibbon,
                                     uint32_t ribbonMaxNodesPerTrail);
        void DestroyPool(GpuPool& pool);
        uint64_t ComputePoolBytes(uint32_t capacity, bool isRibbon, uint32_t ribbonMaxNodesPerTrail) const;
        void HarvestCompletedAsyncReadbacks();
        bool EnsureSlotDescriptorSets(FrameSlot& slot, uint32_t emitterCount, uint32_t bridgeSetCount = 1u);
        const RHI::RHITexture* AcquireOrUploadVectorFieldTexture(const RenderVFXGpuEmitterStep& step);
        const CachedGpuMeshSurface* AcquireOrUploadMeshSurface(const RenderVFXGpuEmitterStep& step);
        bool EnsureSlotParamsCapacity(FrameSlot& slot, uint32_t emitterCount);
        bool EnsureSlotRibbonParamsCapacity(FrameSlot& slot, uint32_t ribbonEmitterCount);
        bool EnsureSlotBridgeCapacity(FrameSlot& slot, uint32_t spawnCount);
        bool EnsureSlotForceFieldsCapacity(FrameSlot& slot, uint32_t fieldCount);
        bool EnsureSlotCollidersCapacity(FrameSlot& slot, uint32_t colliderCount);
        bool EnsureSlotCurveLut(FrameSlot& slot, const RenderVFXSnapshot& vfx);
        bool UpdateSlotSpace2Set(FrameSlot& slot);
        bool UpdateSlotSkinningSet(FrameSlot& slot, const VFXSkinnedSurfaceBindingContext& skinCtx);
        bool EnsureSlotAsyncReadbackCapacity(FrameSlot& slot, uint32_t poolCount);
        void DispatchGlobalComputeBarrier(RHI::RHICommandBuffer& commands) const;

        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        uint64_t m_FrameCounter = 0ull;
        uint32_t m_ActiveSlot = 0u;
        PassRecorder m_Recorder;

        RHI::RHIShaderBytecode m_PrepareEventRingCS;
        RHI::RHIShaderBytecode m_InitPoolCS;
        RHI::RHIShaderBytecode m_PrepareTickCS;
        RHI::RHIShaderBytecode m_UpdateAndCompactCS;
        RHI::RHIShaderBytecode m_ReserveSpawnCS;
        RHI::RHIShaderBytecode m_SpawnCS;
        RHI::RHIShaderBytecode m_FinalizeIndirectCS;
        RHI::RHIShaderBytecode m_InitRibbonTrailsCS;
        RHI::RHIShaderBytecode m_PrepareRibbonTickCS;
        RHI::RHIShaderBytecode m_UpdateRibbonTrailsAndBuildCS;
        RHI::RHIShaderBytecode m_FinalizeRibbonIndirectCS;

        RHI::RHIPipelineLayout m_LayoutWriteArgs;
        RHI::RHIPipelineLayout m_LayoutIndirectDispatch;
        RHI::RHIPipelineLayout m_LayoutRibbonBuild;
        nri::Pipeline* m_PrepareEventRingPipeline = nullptr;
        nri::Pipeline* m_InitPoolPipeline = nullptr;
        nri::Pipeline* m_PrepareTickPipeline = nullptr;
        nri::Pipeline* m_UpdateAndCompactPipeline = nullptr;
        nri::Pipeline* m_ReserveSpawnPipeline = nullptr;
        nri::Pipeline* m_SpawnPipeline = nullptr;
        nri::Pipeline* m_FinalizeIndirectPipeline = nullptr;
        nri::Pipeline* m_InitRibbonTrailsPipeline = nullptr;
        nri::Pipeline* m_PrepareRibbonTickPipeline = nullptr;
        nri::Pipeline* m_UpdateRibbonTrailsAndBuildPipeline = nullptr;
        nri::Pipeline* m_FinalizeRibbonIndirectPipeline = nullptr;

        RHI::RHIBuffer m_DummyBridgeBuffer;
        RHI::RHIBuffer m_DummyForceFieldBuffer;
        RHI::RHIBuffer m_DummyColliderBuffer;
        RHI::RHIBuffer m_DummyEventRingBuffer;
        RHI::RHIBuffer m_DummyMeshAliasBuffer;
        RHI::RHIBuffer m_DummyMeshVertexBuffer;
        RHI::RHIBuffer m_DummySkeletalVertexBuffer;
        RHI::RHIBuffer m_DummySkinPaletteBuffer;
        RHI::RHIBuffer m_DummyMorphDeltaBuffer;
        RHI::RHIBuffer m_DummyMorphWeightBuffer;
        RHI::RHIBuffer m_EventRingA;
        RHI::RHIBuffer m_EventRingB;
        RHI::RHIBuffer m_CurrEventRing;
        RHI::RHIBuffer m_EventCounters;
        RHI::RHIBuffer m_DummyDepthStaging;
        RHI::RHITexture m_DummyDepthTexture;
        bool m_DummyDepthUploaded = false;
        RHI::RHITexture m_DummyVectorField3D;
        RHI::RHISampler m_LutSampler;
        RHI::RHISampler m_DepthPointSampler;
        RHI::RHISampler m_WrapSampler;
        uint32_t m_EventRingParity = 0u;
        bool m_EventRingInitialized = false;
        std::unordered_map<uint64_t, RHI::RHITexture> m_FallbackDepthHistory;
        std::unordered_map<uint64_t, CachedGpuVectorField> m_VectorFieldCache;
        std::unordered_map<uint64_t, CachedGpuMeshSurface> m_MeshSurfaceCache;
        std::vector<FrameBridgeBinding> m_FrameBridgeBindings;
        std::vector<RHI::RHIResourceLease> m_BoundSkinningLeases;
        DepthHistoryCopyStage m_DepthCopyStage;
        std::vector<FrameSlot> m_Slots;
        std::unordered_map<uint64_t, GpuPool> m_Pools;
        uint64_t m_NextBufferGeneration = 1ull;
        uint32_t m_LastFrameBarrierCount = 0u;
        uint32_t m_LastFrameDispatchCount = 0u;
        std::vector<uint8_t> m_ScratchCBBytes;
        std::vector<uint8_t> m_ScratchRibbonCBBytes;
        std::vector<PreparedStep> m_PreparedSteps;
        std::vector<VFXGpuAsyncPoolTelemetry> m_LatestAsyncTelemetry;
        std::unordered_map<uint64_t, std::shared_ptr<const VFXReadyGeneration>> m_CustomGenerations;
        FrameInputs m_PendingInputs{};
    };

} // namespace Kite::Passes
