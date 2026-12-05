#pragma once

#include "PassShaderUtils.hpp"
#include "VFXSimulationPass.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/VFXScalability.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace Kite {
    class RenderWorld;
}

namespace Kite::Passes {

    struct alignas(16) VFXViewPrepareParamsCB {
        glm::mat4 LocalToWorld{1.0f};
        glm::vec4 CameraPosAndFlags{0.0f};
        glm::vec4 FrustumPlanes[6]{};
        glm::uvec4 SortParams{512u, 6u, 0u, 0u};
        glm::uvec4 Reserved[4]{};
    };
    static_assert(sizeof(VFXViewPrepareParamsCB) == 256, "VFXViewPrepareParamsCB must be 256 bytes");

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
            uint64_t TrackedTelemetryBytes = 0ull;

            RHI::RHIBuffer SortBufferA;
            RHI::RHIBuffer SortBufferB;
            RHI::RHIBuffer ViewCountersBuffer;
            RHI::RHIBuffer SortedIndicesBuffer;
            RHI::RHIBuffer ViewIndirectArgsBuffer;
            RHI::RHIBuffer BlockHistBuffer;
            RHI::RHIBuffer BucketTotalsBuffer;
            RHI::RHIBuffer RadixDispatchArgsBuffer;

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
            std::vector<nri::DescriptorSet*> WriteArgsUavSets;
            std::vector<nri::DescriptorSet*> WriteArgsSrvSets;
            std::vector<nri::DescriptorSet*> IndirectUavSets;
            std::vector<nri::DescriptorSet*> IndirectSrvSets;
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
        RHI::RHIShaderBytecode m_BuildRadixArgsCS;
        RHI::RHIShaderBytecode m_RadixHistogramCS;
        RHI::RHIShaderBytecode m_RadixPrefixScanCS;
        RHI::RHIShaderBytecode m_RadixScatterCS;
        RHI::RHIShaderBytecode m_EmitIndirectCS;

        RHI::RHIPipelineLayout m_LayoutWriteArgs;
        RHI::RHIPipelineLayout m_LayoutIndirectDispatch;
        nri::Pipeline* m_ResetCountersPipeline = nullptr;
        nri::Pipeline* m_ViewCullAndKeyPipeline = nullptr;
        nri::Pipeline* m_BuildRadixArgsPipeline = nullptr;
        nri::Pipeline* m_RadixHistogramPipeline = nullptr;
        nri::Pipeline* m_RadixPrefixScanPipeline = nullptr;
        nri::Pipeline* m_RadixScatterPipeline = nullptr;
        nri::Pipeline* m_EmitIndirectPipeline = nullptr;

        std::vector<FrameSlot> m_Slots;
        std::unordered_map<ViewPoolKey, ViewPoolResources, ViewPoolKeyHash> m_ViewPools;
        std::vector<PreparedViewStep> m_PreparedSteps;
        std::vector<VFXViewPrepareParamsCB> m_ScratchCBSlices;
        FrameInputs m_PendingInputs{};
    };

} // namespace Kite::Passes
