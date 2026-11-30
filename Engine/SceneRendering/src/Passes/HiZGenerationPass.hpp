#pragma once

#include "PassShaderUtils.hpp"
#include <Axle/RenderGraph.hpp>
#include <Axle/RenderPass.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDescriptorRing.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHISampler.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHIViewTargets.hpp>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Axle::Passes {
    enum class HiZReductionMode : uint8_t {
        MinNearest = 0, // Nearest-blocker min() reduction preserved for SSR
        MaxFarthest = 1 // Conservative farthest-depth max() reduction for Hi-Z occlusion culling
    };
    struct HiZResources {
        RenderGraph::Resource Depth;
        std::vector<RenderGraph::Resource> Levels;
    };

    struct HiZRecordInputs {
        RHI::RHITexture* DepthSource = nullptr;
        const std::shared_ptr<RHI::RHIViewTargets>& Targets;
        uint32_t& DispatchCount;
    };

    struct HiZVisualizationResources {
        RenderGraph::Resource LevelTexture;
        RenderGraph::Resource SceneColor;
    };

    struct HiZVisualizationInputs {
        std::shared_ptr<RHI::RHIViewTargets> Targets;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t Level = 0;
    };

    struct HiZFrameBinding {
        bool EnableGeneration = false;
        HiZResources Resources;
        RHI::RHITexture* DepthSource = nullptr;
        std::shared_ptr<RHI::RHIViewTargets> Targets;
        uint32_t* DispatchCount = nullptr;
        bool EnableVisualization = false;
        HiZVisualizationResources VisualizeResources;
        HiZVisualizationInputs VisualizeInputs;
    };

    class HiZGenerationPass final : public IRenderPass {
    public:
        HiZGenerationPass() = default;
        ~HiZGenerationPass() override { Shutdown(); }

        HiZGenerationPass(const HiZGenerationPass&) = delete;
        HiZGenerationPass& operator=(const HiZGenerationPass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const { return m_Initialized && m_Pipeline != nullptr; }
        bool IsVisualizeReady(nri::Format colorFormat) const;
        nri::Pipeline* GetPipeline() const { return m_Pipeline.Get(); }
        nri::Pipeline* GetOrCreateVisualizePipeline(nri::Format colorFormat);

        const char* GetName() const override { return "HiZGenerationPass"; }
        void SetFrameInputs(HiZFrameBinding binding) { m_Frame = std::move(binding); }
        void StampCompletion(RHI::RHICompletionToken token) { m_DescriptorRing.StampAllActiveInUse(token); }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        static void DeclareHierarchy(RenderGraph& graph, const HiZResources& resources);
        void Declare(RenderGraph& graph, const HiZResources& resources) const;
        bool Record(RHI::RHICommandBuffer& commands,
                    const HiZRecordInputs& inputs,
                    PassRecorder& recorder);

        bool DeclarePyramid(RenderGraph& graph,
                            RenderGraph::Resource depthRes,
                            std::span<const RenderGraph::Resource> levelResources,
                            std::string_view passPrefix = "HiZMax");
        bool RecordPyramid(RHI::RHICommandBuffer& commands,
                           RenderGraph& graph,
                           RHI::RHITexture* depthSource,
                           std::span<RHI::RHITexture* const> levels,
                           HiZReductionMode mode,
                           std::string_view passPrefix,
                           uint32_t& dispatchCount);
        void DeclareVisualization(RenderGraph& graph, const HiZVisualizationResources& resources) const;
        bool RecordVisualization(RHI::RHICommandBuffer& commands,
                                 const HiZVisualizationInputs& inputs,
                                 PassRecorder& recorder);

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayouts();
        bool CreatePipelines();

        RHI::RHIPipelineLayout m_PipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_Pipeline;
        RHI::RHIPipelineLayout m_VisualizePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_VisualizePipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_VisualizePipelineHDR;
        RHI::RHIShaderBytecode m_ComputeShader;
        RHI::RHIShaderBytecode m_VisualizeVertexShader;
        RHI::RHIShaderBytecode m_VisualizePixelShader;
        RHI::RHISampler m_Sampler;
        RHI::RHIDescriptorRing m_DescriptorRing;
        std::vector<std::array<RHI::RHIBuffer, RHI::RHIViewTargets::MaxHiZLevels>> m_StandaloneConstants;
        size_t m_StandaloneCBSlotCursor = 0;
        std::unordered_map<std::string, size_t> m_PendingPyramidCBSlots;
        bool m_Initialized = false;

        std::optional<HiZFrameBinding> m_Frame;
        PassRecorder m_Recorder;
    };
}
