#pragma once

#include "PassShaderUtils.hpp"
#include "VSMClusterCull.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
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

namespace Kite::Passes {

    struct VSMShadowRasterBinding {
        bool Enabled = false;
        VirtualShadowMapManager* Manager = nullptr;
        VSMClusterCull* ClusterCull = nullptr;
        const RHI::RHIBuffer* GeometryArenaBuffer = nullptr;
        const RHI::RHIBuffer* InstancesBuffer = nullptr;
        uint32_t InstanceCount = 0u;
        uint32_t* DispatchCount = nullptr;
    };

    class VSMShadowRaster {
    public:
        class ShadowRasterStagePass final : public IRenderPass {
        public:
            explicit ShadowRasterStagePass(VSMShadowRaster& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VSMShadowRaster"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            VSMShadowRaster* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        VSMShadowRaster();
        ~VSMShadowRaster() { Shutdown(); }

        VSMShadowRaster(const VSMShadowRaster&) = delete;
        VSMShadowRaster& operator=(const VSMShadowRaster&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(RHI::RHIDevice& device);

        bool IsInitialized() const { return m_Initialized; }
        bool IsRasterReady() const { return m_RasterReady; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        void SetFrameInputs(const VSMShadowRasterBinding& binding) { m_Frame = binding; }
        void ClearFrameInputs() { m_Frame.reset(); }
        void MarkSubmitted(RHI::RHICompletionToken completion);

        ShadowRasterStagePass& StagePass() { return m_StagePass; }

    private:
        struct RasterSlot {
            RHI::RHIDescriptorPool Pool;
            nri::DescriptorSet* SWSpace2Set = nullptr;
            nri::DescriptorSet* SWSpace8Set = nullptr;
            RHI::RHICompletionToken Completion{};
            bool InFlight = false;
        };

        bool CreateSWPipeline(RHI::RHIDevice& device);
        bool InitSlots();
        bool AcquireSlot(size_t& outSlot);

        ShadowRasterStagePass m_StagePass;
        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_RasterReady = false;
        std::string m_Diagnostic;

        RHI::RHIShaderBytecode m_RasterSWCS;
        RHI::RHIPipelineLayout m_SWLayout;
        nri::Pipeline* m_RasterSWPSO = nullptr;

        RHI::RHIBuffer m_FallbackSpace8Buffer;
        std::array<RasterSlot, VirtualShadowMapManager::FrameSlotCount> m_Slots{};
        size_t m_ActiveSlot = 0u;
        bool m_RecordedThisFrame = false;
        std::optional<VSMShadowRasterBinding> m_Frame;
    };

} // namespace Kite::Passes
