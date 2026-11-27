#pragma once

#include "PassShaderUtils.hpp"
#include "VFXSimulationPass.hpp"
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/RenderGraph.hpp>
#include <Axle/RenderPass.hpp>
#include <Axle/VFXRenderTypes.hpp>
#include <Axle/VFXScalability.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace Axle {
    class RenderWorld;
}

namespace Axle::Passes {

    class VFXViewPreparePass final : public IRenderPass {
    public:
        struct FrameInputs {
            bool Enabled = false;
            uint32_t* DispatchCount = nullptr;
        };

        VFXViewPreparePass() = default;
        ~VFXViewPreparePass() override { Shutdown(); }

        VFXViewPreparePass(const VFXViewPreparePass&) = delete;
        VFXViewPreparePass& operator=(const VFXViewPreparePass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();
        bool IsInitialized() const { return m_Initialized; }

        bool PrepareView(const RenderWorld& world,
                         const PerspectiveCamera& camera,
                         uint64_t viewKey,
                         const VFXSimulationPass& simPass);
        void SetFrameInputs(const FrameInputs& inputs) { m_PendingInputs = inputs; }
        void StampCompletion(const RHI::RHICompletionToken& token);

        const char* GetName() const override { return "VFXViewPrepare"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        VFXGpuPoolRenderView GetViewEmitterRenderView(uint64_t viewKey, uint64_t poolKey) const;
        bool HasPendingWork() const { return !m_PreparedSteps.empty(); }

        // Test-only post-frame sort diagnostics (WaitIdle + Copy; NEVER called inside RenderScene).
        bool ReadbackViewSortDiagnosticsForTest(uint64_t viewKey,
                                                uint64_t poolKey,
                                                VFXGpuViewSortReadback& out) const;

    private:
        struct ViewPoolKey {
            uint64_t ViewKey = 0ull;
            uint64_t PoolKey = 0ull;
            bool operator==(const ViewPoolKey&) const = default;
        };

        struct ViewPoolKeyHash {
            size_t operator()(const ViewPoolKey& k) const noexcept {
                const uint64_t h = k.ViewKey * 11400714819323198485ull ^ (k.PoolKey * 14029467366897019727ull);
                return std::hash<uint64_t>{}(h ^ (h >> 32u));
            }
        };

        struct ViewPoolResources {
            ViewPoolKey Key{};
            uint32_t SortCapacity = 0u;
            uint64_t LastTouchedFrame = 0ull;

            RHI::RHIBuffer SortBuffer;
            RHI::RHIBuffer ViewCountersBuffer;
            RHI::RHIBuffer SortedIndicesBuffer;
            RHI::RHIBuffer ViewIndirectArgsBuffer;

            const RHI::RHIBuffer* SimRenderParticlesBuffer = nullptr;
            const RHI::RHIBuffer* SimAliveIndicesBuffer = nullptr;
            const RHI::RHIBuffer* SimCountersBuffer = nullptr;
        };

        struct PreparedViewStep {
            ViewPoolKey Key{};
            uint32_t SortCapacity = 0u;
            uint32_t DrawIndexCount = 6u;
            uint32_t BaseCBSliceOffsetBytes = 0u;
            uint32_t TotalCBSlices = 0u;
            const RHI::RHIBuffer* SimRenderParticlesBuffer = nullptr;
            const RHI::RHIBuffer* SimAliveIndicesBuffer = nullptr;
            const RHI::RHIBuffer* SimCountersBuffer = nullptr;
        };

        struct FrameSlot {
            RHI::RHIBuffer ParamsCBVBuffer;
            RHI::RHIDescriptorPool DescriptorPool;
            std::vector<nri::DescriptorSet*> UavSets;
            std::vector<nri::DescriptorSet*> SrvSets;
            uint32_t ParamsSliceCapacity = 0u;
            uint32_t SetPairCapacity = 0u;
            RHI::RHICompletionToken LastUsedToken{};
        };

        bool CompileComputePipelines(RHI::RHIDevice& device);
        bool CreateFrameResources();
        ViewPoolResources* AcquireOrResizeViewPool(const ViewPoolKey& key, uint32_t sortCapacity);
        void DestroyViewPool(ViewPoolResources& vp);
        bool EnsureSlotParamsCapacity(FrameSlot& slot, uint32_t sliceCount);
        bool EnsureSlotDescriptorSets(FrameSlot& slot, uint32_t emitterCount);
        void DispatchGlobalComputeBarrier(RHI::RHICommandBuffer& commands) const;

        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        uint64_t m_FrameCounter = 0ull;
        uint32_t m_ActiveSlot = 0u;
        PassRecorder m_Recorder;

        RHI::RHIShaderBytecode m_ResetCountersCS;
        RHI::RHIShaderBytecode m_ViewCullAndKeyCS;
        RHI::RHIShaderBytecode m_BitonicLocalCS;
        RHI::RHIShaderBytecode m_BitonicGlobalStepCS;
        RHI::RHIShaderBytecode m_BitonicLocalMergeCS;
        RHI::RHIShaderBytecode m_EmitIndirectCS;

        RHI::RHIPipelineLayout m_PipelineLayout;
        nri::Pipeline* m_ResetCountersPipeline = nullptr;
        nri::Pipeline* m_ViewCullAndKeyPipeline = nullptr;
        nri::Pipeline* m_BitonicLocalPipeline = nullptr;
        nri::Pipeline* m_BitonicGlobalStepPipeline = nullptr;
        nri::Pipeline* m_BitonicLocalMergePipeline = nullptr;
        nri::Pipeline* m_EmitIndirectPipeline = nullptr;

        std::vector<FrameSlot> m_Slots;
        std::unordered_map<ViewPoolKey, ViewPoolResources, ViewPoolKeyHash> m_ViewPools;
        std::vector<PreparedViewStep> m_PreparedSteps;
        FrameInputs m_PendingInputs{};
    };

} // namespace Axle::Passes
