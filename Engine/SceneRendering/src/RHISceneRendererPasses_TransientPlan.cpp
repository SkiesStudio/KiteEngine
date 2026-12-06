#include "RHISceneRendererPasses.hpp"
#include <Kite/Log.hpp>

namespace Kite {
    using namespace RHI;

    bool RHISceneRenderer::PlanFrameTransientIntermediates(FrameRecordState& s) {
        const auto& view = s.viewCtx.GetInput();

        s.featureCtx = {};
        s.featureCtx.Renderer = this;
        s.featureCtx.View = &s.viewCtx;
        s.featureCtx.Graph = &s.graph;
        s.featureCtx.World = &s.inputs.world;
        s.featureCtx.Settings = &view.Settings;
        s.featureCtx.Policy = &s.backendPolicy;
        s.featureCtx.Blackboard = &s.blackboard;

        if (s.base.UseTransientIntermediates) {
            using TGraph = RenderTransientGraph;
            TGraph tgraph;
            const auto outputExtent = view.OutputDisplayExtent();

            s.transient = {};
            s.transient.Graph = &tgraph;
            s.transient.Scope = &m_TransientScope;
            s.transient.Width = view.Width;
            s.transient.Height = view.Height;
            s.transient.OutputWidth = outputExtent.x;
            s.transient.OutputHeight = outputExtent.y;
            s.transient.SceneColorFormat = FromNRIFormat(s.inputs.sceneTargetFormat);
            s.transient.DisplayColorFormat = FromNRIFormat(m_CurrentColorFormat);
            s.transient.DepthFormat = FromNRIFormat(m_CurrentDepthFormat);
            s.transient.UseHDRScreenStorage = s.viewTargets->GetDesc().HDR;

            m_FeatureRegistry.DeclareAllTransients(s.featureCtx);

            if (!ScheduleTransientLifetimes(s, tgraph)) {
                return false;
            }
        }

        if (s.vis.UseDecals && !s.base.UseTransientIntermediates) {
            const uint64_t curEpoch = m_Device->GetEpoch();
            auto ensureFallbackTex = [&](RHITexture& tex, RHITextureFormat fmt, const char* name) -> bool {
                if (tex.IsValid() && tex.GetWidth() == view.Width && tex.GetHeight() == view.Height &&
                    tex.GetFormat() == fmt && tex.GetHandle().Epoch == curEpoch) {
                    return true;
                }
                tex.Shutdown();
                auto desc = RHITextureDesc::RenderTarget2D(view.Width, view.Height, fmt, name);
                desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                             RHITextureUsage::Storage | RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                return tex.Init(desc);
            };
            if (!ensureFallbackTex(m_Stage1ReceiverNormalFallback, RHITextureFormat::RGBA16_FLOAT, "Stage1ReceiverGeomNormalFallback") ||
                !ensureFallbackTex(m_Stage1ReceiverMaskFallback, RHITextureFormat::R32_UINT, "Stage1ReceiverLayerMaskFallback") ||
                !ensureFallbackTex(m_DecalDBufferBaseColorFallback, kDBufferBaseColorFormat, "DecalDBufferBaseColorFallback") ||
                !ensureFallbackTex(m_DecalDBufferNormalFallback, kDBufferNormalFormat, "DecalDBufferNormalFallback") ||
                !ensureFallbackTex(m_DecalDBufferRoughMetalFallback, kDBufferRoughMetalWeightFormat, "DecalDBufferRoughMetalFallback")) {
                return false;
            }
            s.vis.Stage1GeomNormalTex = &m_Stage1ReceiverNormalFallback;
            s.vis.Stage1LayerMaskTex = &m_Stage1ReceiverMaskFallback;
            s.vis.DecalDBufferBaseColorTex = &m_DecalDBufferBaseColorFallback;
            s.vis.DecalDBufferNormalTex = &m_DecalDBufferNormalFallback;
            s.vis.DecalDBufferRoughMetalTex = &m_DecalDBufferRoughMetalFallback;
        }
        if (s.vis.UseDecals &&
            (!s.vis.Stage1GeomNormalTex || !s.vis.Stage1GeomNormalTex->IsValid() ||
             !s.vis.Stage1LayerMaskTex || !s.vis.Stage1LayerMaskTex->IsValid() ||
             !s.vis.DecalDBufferBaseColorTex || !s.vis.DecalDBufferBaseColorTex->IsValid() ||
             !s.vis.DecalDBufferNormalTex || !s.vis.DecalDBufferNormalTex->IsValid() ||
             !s.vis.DecalDBufferRoughMetalTex || !s.vis.DecalDBufferRoughMetalTex->IsValid())) {
            return false;
        }
        if (s.vis.DecalHashActiveThisFrame && (!s.vis.DecalCorrespondenceTex || !s.vis.DecalCorrespondenceTex->IsValid())) {
            return false;
        }

        return true;
    }

}
