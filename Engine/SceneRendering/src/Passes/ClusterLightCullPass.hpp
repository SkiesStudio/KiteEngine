#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/ClusterLightCuller.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <optional>

namespace Kite::Passes {

    struct ClusterLightCullFrameBinding {
        bool Enabled = false;
        ClusterLightCuller* Culler = nullptr;
        uint32_t* DispatchCount = nullptr;
    };

    /**
     * @brief Scheduler pass running the deterministic 3-pass compute cluster light culler
     *        into space3 buffers before DDGI / Forward / Transparent passes consume them.
     */
    class ClusterLightCullPass final : public IRenderPass {
    public:
        ClusterLightCullPass() = default;
        ~ClusterLightCullPass() override = default;

        ClusterLightCullPass(const ClusterLightCullPass&) = delete;
        ClusterLightCullPass& operator=(const ClusterLightCullPass&) = delete;

        const char* GetName() const override { return "ClusterLightCull"; }

        void SetFrameInputs(ClusterLightCullFrameBinding binding) {
            m_Frame = binding;
        }

        RenderPassResult Configure(const RenderPassContext& context) override {
            if (!m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->Culler || !m_Frame->Culler->HasPreparedFrame()) {
                return { RenderPassStatus::Disabled, "ClusterLightCull: disabled" };
            }
            if (!context.Capabilities.Compute) {
                return RenderPassResult::Failed("ClusterLightCull: compute shader capability unavailable");
            }
            return {};
        }

        void Declare(RenderGraph& graph) override {
            if (!m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->Culler) return;
            (void)m_Frame->Culler->DeclareCullPass(graph, GetName());
        }

        RenderPassResult Prepare(const RenderPassContext& context) override {
            m_Recorder.Reset(&context);
            return {};
        }

        RenderPassResult Record(const RenderPassContext& context) override {
            if (!context.Commands || !m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->Culler) {
                return RenderPassResult::Failed("ClusterLightCull: missing frame inputs");
            }
            m_Recorder.Reset(&context);
            if (!m_Recorder.BeginPass(GetName())) {
                return RenderPassResult::Failed("ClusterLightCull: render graph BeginPass failed");
            }
            if (!m_Frame->Culler->RecordCull(m_Recorder.Commands())) {
                return RenderPassResult::Failed("ClusterLightCull: GPU dispatch recording failed");
            }
            if (m_Frame->DispatchCount) {
                *m_Frame->DispatchCount += m_Frame->Culler->UsesDepthActiveMask() ? 5u : 3u;
            }
            return {};
        }

        void Finalize(const RenderPassContext&, const RenderPassResult&) override {
            m_Recorder.Reset();
            m_Frame.reset();
        }

    private:
        std::optional<ClusterLightCullFrameBinding> m_Frame;
        PassRecorder m_Recorder;
    };

} // namespace Kite::Passes
