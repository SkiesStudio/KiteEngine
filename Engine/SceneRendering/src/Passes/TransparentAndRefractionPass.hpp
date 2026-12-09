#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <cstdint>
#include <optional>

namespace Kite::Passes {
    struct SceneFrameState;
    class ForwardOpaquePass;
    class SceneDrawListBuilder;

    struct TransparentAndRefractionBinding {
        bool Enabled = false;
        SceneFrameState* FrameState = nullptr;
        ForwardOpaquePass* ForwardPass = nullptr;
        SceneDrawListBuilder* DrawListBuilder = nullptr;
        RenderGraph::Resource SceneColor{};
        RenderGraph::Resource SceneDepth{};
        RenderGraph::Resource OpaqueColor{};
        RenderGraph::Resource OpaqueDepth{};
        RenderGraph::Resource FogIntegrated{};
        RenderGraph::Resource FogResolved{};
        RenderGraph::Resource DDGIOutput{};
        RenderGraph::Resource DDGIDistanceOutput{};
        nri::Texture* SceneTargetTexture = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Texture* SceneDepthTexture = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        RHI::RHITexture* OpaqueSceneColor = nullptr;
        RHI::RHITexture* OpaqueSceneDepth = nullptr;
        uint32_t Width = 0;
        uint32_t Height = 0;
        ViewPixelRect ViewportPixelRect{};
        bool NeedsDepthCopy = true;
        bool EnableRefractionCopy = true;
    };

    class TransparentAndRefractionPass final : public IRenderPass {
    public:
        TransparentAndRefractionPass() = default;
        ~TransparentAndRefractionPass() override = default;

        TransparentAndRefractionPass(const TransparentAndRefractionPass&) = delete;
        TransparentAndRefractionPass& operator=(const TransparentAndRefractionPass&) = delete;

        void SetFrameInputs(const TransparentAndRefractionBinding& binding) { m_Frame = binding; }
        void ClearFrameInputs() { m_Frame.reset(); }

        const char* GetName() const override { return "Transparent"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

    private:
        std::optional<TransparentAndRefractionBinding> m_Frame;
        PassRecorder m_Recorder;
    };
}
