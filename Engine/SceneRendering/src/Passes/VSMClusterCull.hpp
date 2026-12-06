#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/VirtualGeometryStreamingData.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace Kite {
    class VirtualGeometryStreamer;
}

namespace Kite::Passes {

    struct VSMClusterCullBinding {
        bool Enabled = false;
        VirtualShadowMapManager* Manager = nullptr;
        const RHI::RHIBuffer* GeometryArenaBuffer = nullptr;
        const RHI::RHIBuffer* DeformedArenaBuffer = nullptr;
        const RHI::RHIBuffer* InstancesBuffer = nullptr;
        const RHI::RHIBuffer* FoliageMetaBuffer = nullptr;
        uint32_t InstanceCount = 0u;
        float SWThresholdPx = 8.0f;
        uint32_t MaxActiveBVHDepth = kVSMMaxBVHDepth;
        RHI::RHIBuffer* VPAGPageRequestBuffer = nullptr;
        const VirtualGeometrySceneBindings* VGBindings = nullptr;
        uint32_t* DispatchCount = nullptr;
    };

    class VSMClusterCull {
    public:
        class ClusterCullStagePass final : public IRenderPass {
        public:
            explicit ClusterCullStagePass(VSMClusterCull& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VSMClusterCull"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            VSMClusterCull* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        VSMClusterCull();
        ~VSMClusterCull() { Shutdown(); }

        VSMClusterCull(const VSMClusterCull&) = delete;
        VSMClusterCull& operator=(const VSMClusterCull&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(RHI::RHIDevice& device);

        bool IsInitialized() const { return m_Initialized; }
        bool IsComputeReady() const { return m_ComputeReady; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        void SetFrameInputs(const VSMClusterCullBinding& binding) { m_Frame = binding; }
        void ClearFrameInputs() { m_Frame.reset(); }
        void MarkSubmitted(RHI::RHICompletionToken completion);
        void PollCompletedTelemetry();

        ClusterCullStagePass& StagePass() { return m_StagePass; }

        const RHI::RHIBuffer& GetSelectedClustersBuffer() const { return m_SelectedClustersBuffer; }
        RHI::RHIBuffer& GetSelectedClustersBuffer() { return m_SelectedClustersBuffer; }
        const RHI::RHIBuffer& GetSWQueueBuffer() const { return m_SWQueueBuffer; }
        RHI::RHIBuffer& GetSWQueueBuffer() { return m_SWQueueBuffer; }
        const RHI::RHIBuffer& GetHWQueueBuffer() const { return m_HWQueueBuffer; }
        RHI::RHIBuffer& GetHWQueueBuffer() { return m_HWQueueBuffer; }
        const RHI::RHIBuffer& GetIndirectArgsBuffer() const { return m_IndirectArgsBuffer; }
        RHI::RHIBuffer& GetIndirectArgsBuffer() { return m_IndirectArgsBuffer; }
        const VSMCullTelemetry& GetLastTelemetry() const { return m_LastTelemetry; }
        bool ReadbackLastTelemetryNowForTest(VSMCullTelemetry& outTelemetry);

    private:
        struct CullSlot {
            RHI::RHIDescriptorPool Pool;
            nri::DescriptorSet* CullSpace2Set = nullptr;
            nri::DescriptorSet* CullSpace8Set = nullptr;
            nri::DescriptorSet* TraverseSpace2Set = nullptr;
            nri::DescriptorSet* TraverseSpace8Set = nullptr;
            std::array<nri::Descriptor*, 3> LastS2SRVs{};
            std::array<nri::Descriptor*, 9> LastS2CullUAVs{};
            std::array<nri::Descriptor*, 9> LastS8SRVs{};
            RHI::RHIBuffer CountersReadbackBuffer;
            RHI::RHICompletionToken Completion{};
            bool InFlight = false;
            bool HasReadback = false;

            void ResetDescriptorCache() {
                LastS2SRVs = {};
                LastS2CullUAVs = {};
                LastS8SRVs = {};
            }
        };

        bool CreatePipelines(RHI::RHIDevice& device);
        bool CreateBuffers();
        bool InitSlots();
        bool AcquireSlot(size_t& outSlot);

        ClusterCullStagePass m_StagePass;
        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_ComputeReady = false;
        std::string m_Diagnostic;

        RHI::RHIShaderBytecode m_ClearCS;
        RHI::RHIShaderBytecode m_SeedRootsCS;
        RHI::RHIShaderBytecode m_PrepArgsCS;
        RHI::RHIShaderBytecode m_FinalizeArgsCS;
        RHI::RHIShaderBytecode m_TraverseCS;
        RHI::RHIPipelineLayout m_CullLayout;
        RHI::RHIPipelineLayout m_TraverseLayout;
        nri::Pipeline* m_ClearPSO = nullptr;
        nri::Pipeline* m_SeedRootsPSO = nullptr;
        nri::Pipeline* m_PrepArgsPSO = nullptr;
        nri::Pipeline* m_FinalizeArgsPSO = nullptr;
        nri::Pipeline* m_TraversePSO = nullptr;

        RHI::RHIBuffer m_NodeQueueA;
        RHI::RHIBuffer m_NodeQueueB;
        RHI::RHIBuffer m_SelectedClustersBuffer;
        RHI::RHIBuffer m_SWQueueBuffer;
        RHI::RHIBuffer m_HWQueueBuffer;
        RHI::RHIBuffer m_CullCountersBuffer;
        RHI::RHIBuffer m_DummyVPAGRequestBuffer;
        RHI::RHIBuffer m_DummyVGPageTableBuffer;
        RHI::RHIBuffer m_DummyVGUintBuffer;
        RHI::RHIBuffer m_DummyVGInstDescBuffer;
        RHI::RHIBuffer m_DummyFoliageMetaBuffer;
        RHI::RHIBuffer m_FallbackSpace8Buffer;
        RHI::RHIBuffer m_IndirectArgsBuffer;

        std::array<CullSlot, VirtualShadowMapManager::FrameSlotCount> m_Slots{};
        size_t m_ActiveSlot = 0u;
        bool m_RecordedThisFrame = false;
        bool m_BypassedLastFrame = false;
        VSMCullTelemetry m_LastTelemetry{};
        std::optional<VSMClusterCullBinding> m_Frame;
    };

} // namespace Kite::Passes
