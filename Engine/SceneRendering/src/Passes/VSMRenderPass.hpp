#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Kite::Passes {

    struct VSMMarkPagesBinding {
        bool Enabled = false;
        bool ShadowRasterActive = false;
        VirtualShadowMapManager* Manager = nullptr;
        RHI::RHITexture* SceneDepthTex = nullptr;
        RenderGraph::Resource SceneDepthRes = UINT32_MAX;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint32_t* DispatchCount = nullptr;
        std::vector<std::string> AfterPasses;
    };

    class VSMRenderPass {
    public:
        class MarkPagesStagePass final : public IRenderPass {
        public:
            explicit MarkPagesStagePass(VSMRenderPass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VSMMarkPages"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            VSMRenderPass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class DirtyPyramidStagePass final : public IRenderPass {
        public:
            explicit DirtyPyramidStagePass(VSMRenderPass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VSMDirtyPyramid"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            VSMRenderPass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        VSMRenderPass();
        ~VSMRenderPass() { Shutdown(); }

        VSMRenderPass(const VSMRenderPass&) = delete;
        VSMRenderPass& operator=(const VSMRenderPass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(RHI::RHIDevice& device);

        bool IsInitialized() const { return m_Initialized; }
        bool SupportsVSM() const { return m_ComputeReady; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        void SetFrameInputs(const VSMMarkPagesBinding& binding) { m_Frame = binding; }
        void ClearFrameInputs() { m_Frame.reset(); }
        void MarkSubmitted(RHI::RHICompletionToken completion);

        MarkPagesStagePass& MarkPagesStage() { return m_MarkPagesStage; }
        DirtyPyramidStagePass& DirtyPyramidStage() { return m_DirtyPyramidStage; }

    private:
        struct PassSlot {
            RHI::RHIDescriptorPool Pool;
            nri::DescriptorSet* Space2Set = nullptr;
            nri::DescriptorSet* ClearTilesSpace2Set = nullptr;
            nri::DescriptorSet* DirtyPyramidSpace2Set = nullptr;
            nri::Descriptor* LastMarkDepthSRV = nullptr;
            nri::Descriptor* LastMarkViewsSRV = nullptr;
            std::array<nri::Descriptor*, 2> LastMarkUAVs{};
            nri::Descriptor* LastClearListSRV = nullptr;
            nri::Descriptor* LastClearPoolUAV = nullptr;
            std::array<nri::Descriptor*, 2> LastPyramidSRVs{};
            nri::Descriptor* LastPyramidUAV = nullptr;
            RHI::RHICompletionToken Completion{};
            bool InFlight = false;

            void ResetDescriptorCache() {
                LastMarkDepthSRV = nullptr;
                LastMarkViewsSRV = nullptr;
                LastMarkUAVs = {};
                LastClearListSRV = nullptr;
                LastClearPoolUAV = nullptr;
                LastPyramidSRVs = {};
                LastPyramidUAV = nullptr;
            }
        };

        bool CreateComputePipelines(RHI::RHIDevice& device);
        bool EnsureDescriptorSlots();
        bool AcquirePassSlot(size_t& outSlot);

        MarkPagesStagePass m_MarkPagesStage;
        DirtyPyramidStagePass m_DirtyPyramidStage;
        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_ComputeReady = false;
        std::string m_Diagnostic;

        RHI::RHIShaderBytecode m_ClearRequestsCS;
        RHI::RHIShaderBytecode m_MarkPagesCS;
        RHI::RHIShaderBytecode m_ClearDirtyTilesCS;
        RHI::RHIShaderBytecode m_DirtyPyramidMip0CS;
        RHI::RHIShaderBytecode m_DirtyPyramidReduceCS;
        RHI::RHIPipelineLayout m_MarkPagesLayout;
        RHI::RHIPipelineLayout m_ClearDirtyTilesLayout;
        RHI::RHIPipelineLayout m_DirtyPyramidLayout;
        nri::Pipeline* m_ClearRequestsPSO = nullptr;
        nri::Pipeline* m_MarkPagesPSO = nullptr;
        nri::Pipeline* m_ClearDirtyTilesPSO = nullptr;
        nri::Pipeline* m_DirtyPyramidMip0PSO = nullptr;
        nri::Pipeline* m_DirtyPyramidReducePSO = nullptr;

        std::array<PassSlot, VirtualShadowMapManager::FrameSlotCount> m_Slots{};
        size_t m_ActivePassSlot = 0u;
        bool m_LastRecorded = false;

        std::optional<VSMMarkPagesBinding> m_Frame;
    };

} // namespace Kite::Passes
