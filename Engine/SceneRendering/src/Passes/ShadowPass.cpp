#include "ShadowPass.hpp"
#include "PassShaderUtils.hpp"

namespace Axle::Passes {
    using namespace RHI;

    bool ShadowPass::Init(const RHIDevice& device) {
        (void)device;
        Shutdown();
        if (!m_CascadedShadows.Init() || !m_LocalShadows.Init()) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void ShadowPass::Shutdown() {
        m_Frame.reset();
        m_FrameResources = {};
        m_CascadedShadows.Shutdown();
        m_LocalShadows.Shutdown();
        m_Initialized = false;
    }

    RenderPassResult ShadowPass::Configure(const RenderPassContext& context) {
        if (!m_Initialized) {
            return RenderPassResult::Failed("ShadowPass: GPU resources not initialized");
        }
        if (!context.World || !context.Camera || !context.Settings || !context.Graph || !context.Commands) {
            return RenderPassResult::Failed("ShadowPass: incomplete active frame context");
        }
        if (!context.Capabilities.NativeRHI) {
            return RenderPassResult::Failed("ShadowPass: native RHI unavailable");
        }
        return {};
    }

    ShadowResources ShadowPass::DeclareShadowAtlases(RenderGraph& graph) {
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        ShadowResources out{};
        out.SampledCascadeAtlas = m_CascadedShadows.GetSampledAtlas();
        out.SampledLocalAtlas = m_LocalShadows.GetSampledAtlas();
        out.CascadeAtlas = graph.Import(
            "CascadeAtlas",
            out.SampledCascadeAtlas ? out.SampledCascadeAtlas->GetNative() : nullptr,
            !m_CascadedShadows.IsActive());
        out.LocalShadowAtlas = graph.Import(
            "LocalShadowAtlas",
            out.SampledLocalAtlas ? out.SampledLocalAtlas->GetNative() : nullptr,
            !m_LocalShadows.NeedsRender());

        if (m_CascadedShadows.NeedsGPUCull()) {
            graph.AddPass("CascadedShadowsCull", {});
            m_CascadedShadows.DeclareCullPass(graph, "CascadedShadowsCull");
        }
        if (m_CascadedShadows.IsActive()) {
            graph.AddPass("CascadedShadows", { { out.CascadeAtlas, Layout::DepthStencilWrite, Access::Write, Load::Clear } });
            m_CascadedShadows.DeclareInputs(graph, "CascadedShadows");
        }
        if (m_LocalShadows.NeedsGPUCull()) {
            graph.AddPass("LocalShadowsCull", {});
            m_LocalShadows.DeclareCullPass(graph, "LocalShadowsCull");
        }
        if (m_LocalShadows.NeedsRender()) {
            graph.AddPass("LocalShadows", { { out.LocalShadowAtlas, Layout::DepthStencilWrite, Access::Write, Load::Clear } });
            m_LocalShadows.DeclareInputs(graph, "LocalShadows");
        }
        m_FrameResources = out;
        return out;
    }

    void ShadowPass::Declare(RenderGraph& graph) {
        DeclareShadowAtlases(graph);
    }

    bool ShadowPass::PrepareShadowMaps(const RenderWorld& world,
                                     const PerspectiveCamera& camera,
                                     const SceneRenderSettings& settings,
                                     MaterialTextureCache& textures,
                                     std::string* outDiagnostic,
                                     const ShadowSkinningInputs* skinning,
                                     const ShadowGPUIndirectInputs* gpuIndirect) {
        if (!m_CascadedShadows.Prepare(world, camera, settings, textures, skinning, gpuIndirect)) {
            if (outDiagnostic) *outDiagnostic = m_CascadedShadows.GetDiagnostic();
            return false;
        }
        if (!m_LocalShadows.Prepare(world, camera, settings, textures, skinning, gpuIndirect)) {
            if (outDiagnostic) *outDiagnostic = m_LocalShadows.GetDiagnostic();
            return false;
        }
        return true;
    }

    RenderPassResult ShadowPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Textures || !context.World || !context.Camera || !context.Settings) {
            return RenderPassResult::Failed("ShadowPass: missing frame inputs");
        }
        std::string diag;
        if (!PrepareShadowMaps(*context.World, *context.Camera, *context.Settings, *m_Frame->Textures, &diag)) {
            return RenderPassResult::Failed(diag);
        }
        return {};
    }

    bool ShadowPass::Record(RHICommandBuffer& commands,
                            PassRecorder& recorder,
                            uint32_t& ioDrawCallCount,
                            std::string* outDiagnostic) {
        if (m_CascadedShadows.NeedsGPUCull()) {
            if (!recorder.BeginPass("CascadedShadowsCull") || !m_CascadedShadows.RecordCull(commands)) {
                if (outDiagnostic) {
                    *outDiagnostic = "CascadedShadowsCull: compute culling failed" +
                        (m_CascadedShadows.GetDiagnostic().empty() ? std::string{} : " (" + m_CascadedShadows.GetDiagnostic() + ")");
                }
                return false;
            }
        }
        if (m_CascadedShadows.IsActive()) {
            if (!recorder.BeginPass("CascadedShadows") || !m_CascadedShadows.Record(commands)) {
                if (outDiagnostic) {
                    *outDiagnostic = "CascadedShadows: recording failed" +
                        (m_CascadedShadows.GetDiagnostic().empty() ? std::string{} : " (" + m_CascadedShadows.GetDiagnostic() + ")");
                }
                return false;
            }
        }
        ioDrawCallCount += m_CascadedShadows.GetDrawCount();

        if (m_LocalShadows.NeedsGPUCull()) {
            if (!recorder.BeginPass("LocalShadowsCull") || !m_LocalShadows.RecordCull(commands)) {
                if (outDiagnostic) {
                    *outDiagnostic = "LocalShadowsCull: compute culling failed" +
                        (m_LocalShadows.GetDiagnostic().empty() ? std::string{} : " (" + m_LocalShadows.GetDiagnostic() + ")");
                }
                return false;
            }
        }
        if (m_LocalShadows.NeedsRender()) {
            if (!recorder.BeginPass("LocalShadows") || !m_LocalShadows.Record(commands)) {
                if (outDiagnostic) {
                    *outDiagnostic = "LocalShadows: recording failed" +
                        (m_LocalShadows.GetDiagnostic().empty() ? std::string{} : " (" + m_LocalShadows.GetDiagnostic() + ")");
                }
                return false;
            }
        }
        ioDrawCallCount += m_LocalShadows.GetDrawCount();
        return true;
    }

    RenderPassResult ShadowPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value()) {
            return RenderPassResult::Failed("ShadowPass: missing active command buffer");
        }
        m_Recorder.Reset(&context);
        uint32_t localDraws = 0;
        uint32_t& drawRef = m_Frame->DrawCallCount ? *m_Frame->DrawCallCount : localDraws;
        std::string diag;
        return Record(*context.Commands, m_Recorder, drawRef, &diag)
            ? RenderPassResult{}
            : RenderPassResult::Failed(diag);
    }

    void ShadowPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Frame.reset();
        m_FrameResources = {};
    }

    void ShadowPass::OnSubmitted(RHI::RHICompletionToken token) {
        m_CascadedShadows.OnSubmitted(token);
        m_LocalShadows.OnSubmitted(token);
    }
}
