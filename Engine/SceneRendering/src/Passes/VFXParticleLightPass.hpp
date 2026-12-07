#pragma once

#include "PassShaderUtils.hpp"
#include "VFXSimulationPass.hpp"
#include <Kite/ClusterLightCuller.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <cstdint>
#include <vector>

namespace Kite {
    class RenderWorld;
}

namespace Kite::Passes {

    struct alignas(256) VFXParticleLightCB {
        glm::mat4 LocalToWorld{1.0f};
        glm::vec4 LightParams0{6.0f, 2.0f, 0.1f, 0.0f}; // x=Range, y=Intensity, z=Ratio
        glm::vec4 ColorTint{1.0f};
        glm::uvec4 ConfigU32{4u, 0u, kVFXMaxParticleLightsPerFrame, kClusterMaxLights};
        glm::uvec4 Padding[9]{};
    };
    static_assert(sizeof(VFXParticleLightCB) == 256, "VFXParticleLightCB must be 256 bytes");

    /**
     * @brief Extracts light-emitting GPU particles (from Phase 0 VFXSimulationPass) and
     *        appends them directly into ClusterLightCuller's device-local light buffers
     *        without any CPU readback before ClusterLightCullPass runs.
     */
    class VFXParticleLightPass final : public IRenderPass {
    public:
        struct FrameInputs {
            bool Enabled = false;
            uint32_t* DispatchCount = nullptr;
        };

        VFXParticleLightPass() = default;
        ~VFXParticleLightPass() override { Shutdown(); }

        VFXParticleLightPass(const VFXParticleLightPass&) = delete;
        VFXParticleLightPass& operator=(const VFXParticleLightPass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();
        bool IsInitialized() const { return m_Initialized; }

        bool PrepareFrame(const RenderWorld& world,
                          const VFXSimulationPass& simPass,
                          const ClusterLightCuller& clusterCuller);
        void ClearPendingWork();
        void SetFrameInputs(const FrameInputs& inputs) { m_PendingInputs = inputs; }
        void StampCompletion(const RHI::RHICompletionToken& token);
        bool HasPendingWork() const { return !m_Steps.empty(); }

        const char* GetName() const override { return "VFXParticleLight"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

    private:
        struct EmitterStep {
            uint32_t CBSlicesOffsetBytes = 0u;
            const RHI::RHIBuffer* RenderParticlesBuffer = nullptr;
            const RHI::RHIBuffer* AliveIndicesBuffer = nullptr;
            const RHI::RHIBuffer* CountersBuffer = nullptr;
        };

        struct FrameSlot {
            RHI::RHIBuffer ParamsCBVBuffer;
            RHI::RHIBuffer StagingLightsBuffer;
            RHI::RHIBuffer StagingCountBuffer;
            RHI::RHIDescriptorPool DescriptorPool;
            nri::DescriptorSet* UavSet = nullptr;
            nri::DescriptorSet* DummySrvSet = nullptr;
            std::vector<nri::DescriptorSet*> EmitterSrvSets;
            uint32_t ParamsSliceCapacity = 0u;
            uint32_t EmitterSetCapacity = 0u;
            RHI::RHICompletionToken LastUsedToken{};
        };

        bool CompileComputePipelines(RHI::RHIDevice& device);
        bool CreateSharedResources();
        bool EnsureSlotCapacity(FrameSlot& slot, uint32_t sliceCount, uint32_t emitterCount);

        RHI::RHIDevice* m_Device = nullptr;
        bool m_Initialized = false;
        uint32_t m_ActiveSlot = 0u;
        PassRecorder m_Recorder;

        RHI::RHIShaderBytecode m_ClearStagingCS;
        RHI::RHIShaderBytecode m_ExtractLightsCS;
        RHI::RHIShaderBytecode m_MergeLightsCS;

        RHI::RHIPipelineLayout m_ComputeLayout;
        nri::Pipeline* m_ClearStagingPipeline = nullptr;
        nri::Pipeline* m_ExtractLightsPipeline = nullptr;
        nri::Pipeline* m_MergeLightsPipeline = nullptr;

        RHI::RHIBuffer m_DummyParticlesBuffer;
        RHI::RHIBuffer m_DummyAliveIndicesBuffer;
        RHI::RHIBuffer m_DummyCountersBuffer;

        std::vector<FrameSlot> m_Slots;
        std::vector<EmitterStep> m_Steps;
        std::vector<VFXParticleLightCB> m_ScratchCBSlices;
        uint32_t m_MergeSliceOffsetBytes = 0u;

        const RHI::RHIBuffer* m_UploadHeaderBuffer = nullptr;
        const RHI::RHIBuffer* m_UploadLightsBuffer = nullptr;
        const RHI::RHIBuffer* m_MergedHeaderBuffer = nullptr;
        const RHI::RHIBuffer* m_MergedLightsBuffer = nullptr;
        uint32_t m_StaticLightCount = 0u;
        uint32_t m_MergedLightCapacity = 0u;

        FrameInputs m_PendingInputs{};
    };

} // namespace Kite::Passes
