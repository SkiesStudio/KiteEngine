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

    struct VFXGpuPoolRenderView {
        const RHI::RHIBuffer* RenderParticlesBuffer = nullptr;
        const RHI::RHIBuffer* AliveIndicesBuffer = nullptr;
        const RHI::RHIBuffer* IndirectArgsBuffer = nullptr;
        const RHI::RHIBuffer* CountersBuffer = nullptr;
        uint32_t PoolCapacity = 0u;
        uint64_t LastSimulatedLogicalTickID = 0ull;
    };

    class VFXSimulationPass final : public IRenderPass {
    public:
        struct FrameInputs {
            bool Enabled = false;
            uint32_t* DispatchCount = nullptr;
        };

        VFXSimulationPass() = default;
        ~VFXSimulationPass() override { Shutdown(); }

        VFXSimulationPass(const VFXSimulationPass&) = delete;
        VFXSimulationPass& operator=(const VFXSimulationPass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();
        bool IsInitialized() const { return m_Initialized; }

        bool PrepareFrame(const RenderWorld& world);
        void SetFrameInputs(const FrameInputs& inputs) { m_PendingInputs = inputs; }
        void StampCompletion(const RHI::RHICompletionToken& token);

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
            VFXGpuUberParams Params{};
        };

        struct FrameSlot {
            struct CachedUavKey {
                uint64_t PoolKey = 0ull;
                uint64_t BufferGeneration = 0ull;
                bool operator==(const CachedUavKey&) const = default;
            };

            RHI::RHIBuffer ParamsCBVBuffer;
            RHI::RHIBuffer WindCB;
            RHI::RHIBuffer BridgeSpawnBuffer;
            RHI::RHIBuffer ForceFieldsBuffer;
            RHI::RHIBuffer CurveLutStagingBuffer;
            RHI::RHITexture CurveLutTexture;
            RHI::RHIBuffer AsyncCountersReadbackBuffer;
            RHI::RHIDescriptorPool DescriptorPool;
            nri::DescriptorSet* WriteArgsBridgeSet = nullptr;
            nri::DescriptorSet* IndirectBridgeSet = nullptr;
            std::vector<nri::DescriptorSet*> WriteArgsUavSets;
            std::vector<nri::DescriptorSet*> IndirectUavSets;
            std::vector<CachedUavKey> CachedUavKeys;
            std::vector<uint64_t> AsyncReadbackPoolKeys;
            std::vector<uint32_t> AsyncReadbackCapacities;
            uint32_t ParamsCapacityCount = 0u;
            uint32_t BridgeCapacityCount = 0u;
            uint32_t ForceFieldsCapacityCount = 0u;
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
        GpuPool* AcquireOrResizePool(uint64_t poolKey, uint32_t capacity, bool forceReset);
        void DestroyPool(GpuPool& pool);
        uint64_t ComputePoolBytes(uint32_t capacity) const;
        void HarvestCompletedAsyncReadbacks();
        bool EnsureSlotDescriptorSets(FrameSlot& slot, uint32_t emitterCount);
        bool EnsureSlotParamsCapacity(FrameSlot& slot, uint32_t emitterCount);
        bool EnsureSlotBridgeCapacity(FrameSlot& slot, uint32_t spawnCount);
        bool EnsureSlotForceFieldsCapacity(FrameSlot& slot, uint32_t fieldCount);
        bool EnsureSlotCurveLut(FrameSlot& slot, const RenderVFXSnapshot& vfx);
        bool UpdateSlotSpace2Set(FrameSlot& slot);
        bool EnsureSlotAsyncReadbackCapacity(FrameSlot& slot, uint32_t poolCount);
        void DispatchGlobalComputeBarrier(RHI::RHICommandBuffer& commands) const;

        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        uint64_t m_FrameCounter = 0ull;
        uint32_t m_ActiveSlot = 0u;
        PassRecorder m_Recorder;

        RHI::RHIShaderBytecode m_InitPoolCS;
        RHI::RHIShaderBytecode m_PrepareTickCS;
        RHI::RHIShaderBytecode m_UpdateAndCompactCS;
        RHI::RHIShaderBytecode m_ReserveSpawnCS;
        RHI::RHIShaderBytecode m_SpawnCS;
        RHI::RHIShaderBytecode m_FinalizeIndirectCS;

        RHI::RHIPipelineLayout m_LayoutWriteArgs;
        RHI::RHIPipelineLayout m_LayoutIndirectDispatch;
        nri::Pipeline* m_InitPoolPipeline = nullptr;
        nri::Pipeline* m_PrepareTickPipeline = nullptr;
        nri::Pipeline* m_UpdateAndCompactPipeline = nullptr;
        nri::Pipeline* m_ReserveSpawnPipeline = nullptr;
        nri::Pipeline* m_SpawnPipeline = nullptr;
        nri::Pipeline* m_FinalizeIndirectPipeline = nullptr;

        RHI::RHIBuffer m_DummyBridgeBuffer;
        RHI::RHIBuffer m_DummyForceFieldBuffer;
        RHI::RHISampler m_LutSampler;
        std::vector<FrameSlot> m_Slots;
        std::unordered_map<uint64_t, GpuPool> m_Pools;
        uint64_t m_NextBufferGeneration = 1ull;
        uint32_t m_LastFrameBarrierCount = 0u;
        uint32_t m_LastFrameDispatchCount = 0u;
        std::vector<uint8_t> m_ScratchCBBytes;
        std::vector<PreparedStep> m_PreparedSteps;
        std::vector<VFXGpuAsyncPoolTelemetry> m_LatestAsyncTelemetry;
        std::unordered_map<uint64_t, std::shared_ptr<const VFXReadyGeneration>> m_CustomGenerations;
        FrameInputs m_PendingInputs{};
    };

} // namespace Kite::Passes
