#pragma once

#include "PassShaderUtils.hpp"
#include <Axle/RenderGraph.hpp>
#include <Axle/RenderPass.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDescriptorRing.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHITexture.hpp>
#include <Axle/RHI/RHIViewTargets.hpp>
#include <cstdint>
#include <memory>
#include <optional>

namespace Axle::Passes {

    struct ReflectionCaptureTargets {
        uint32_t Resolution = 0;
        std::shared_ptr<RHI::RHITexture> FaceColor;
        std::shared_ptr<RHI::RHITexture> OrientedColor;
        std::shared_ptr<RHI::RHITexture> FaceDepth;
        std::shared_ptr<RHI::RHIViewTargets> ViewTargets;

        bool IsValid() const;
        bool Configure(uint32_t resolution);
        void Reset();
    };

    struct ReflectionCaptureResources {
        RenderGraph::Resource SceneColor;
        RenderGraph::Resource OrientedColor;
        RenderGraph::Resource Cubemap;
        bool FlipHorizontal = true;
    };

    struct ReflectionCaptureInputs {
        RHI::RHITexture* SourceFace = nullptr;
        RHI::RHITexture* OrientedFace = nullptr;
        RHI::RHITexture* Cubemap = nullptr;
        uint32_t FaceIndex = 0;
        uint32_t Resolution = 0;
        bool FlipHorizontal = true;
        uint32_t& DispatchCount;
    };

    struct ReflectionCaptureFrameBinding {
        bool Enabled = false;
        ReflectionCaptureResources Resources;
        RHI::RHITexture* SourceFace = nullptr;
        RHI::RHITexture* OrientedFace = nullptr;
        RHI::RHITexture* Cubemap = nullptr;
        uint32_t FaceIndex = 0;
        uint32_t Resolution = 0;
        bool FlipHorizontal = true;
        uint32_t* DispatchCount = nullptr;
    };

    class ReflectionCapturePass final : public IRenderPass {
    public:
        ReflectionCapturePass() = default;
        ~ReflectionCapturePass() override { Shutdown(); }

        ReflectionCapturePass(const ReflectionCapturePass&) = delete;
        ReflectionCapturePass& operator=(const ReflectionCapturePass&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const {
            return m_Initialized && m_OrientationPipeline != nullptr &&
                   m_OrientationDescriptorRing.IsValid() &&
                   m_OrientationDescriptorRing.GetActiveSet(0) != nullptr &&
                   m_OrientationDescriptorRing.GetActiveSet(1) != nullptr;
        }
        void StampCompletion(RHI::RHICompletionToken token) { m_OrientationDescriptorRing.StampAllActiveInUse(token); }

        const char* GetName() const override { return "ReflectionCapturePass"; }
        void SetFrameInputs(ReflectionCaptureFrameBinding binding) { m_Frame = std::move(binding); }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        void DeclareOrientAndCopy(RenderGraph& graph, const ReflectionCaptureResources& resources) const;
        bool RecordOrientAndCopy(RHI::RHICommandBuffer& commands,
                                 const ReflectionCaptureInputs& inputs,
                                 PassRecorder& recorder);

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayout();
        bool CreatePipeline();

        RHI::RHIPipelineLayout m_OrientationPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_OrientationPipeline;
        RHI::RHIShaderBytecode m_OrientationComputeShader;
        RHI::RHIDescriptorRing m_OrientationDescriptorRing;
        bool m_Initialized = false;

        std::optional<ReflectionCaptureFrameBinding> m_Frame;
        PassRecorder m_Recorder;
    };

} // namespace Axle::Passes
