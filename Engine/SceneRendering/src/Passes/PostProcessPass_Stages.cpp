#include "PostProcessPassInternal.hpp"
#include <Kite/ColorGradingLUT.hpp>
#include <array>

namespace Kite::Passes {
    using namespace RHI;


    RenderPassResult PostProcessPass::Configure(const RenderPassContext&) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("PostProcessPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value()) {
            return {RenderPassStatus::Disabled, "PostProcessPass: disabled"};
        }
        return {};
    }

    void PostProcessPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value()) return;
        Declare(graph, m_Frame->Resources);
    }

    RenderPassResult PostProcessPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value()) {
            return RenderPassResult::Failed("PostProcessPass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        const auto& f = *m_Frame;
        if (f.UseBloom) {
            if (!m_Recorder.PrepareUniform("BloomApply", sizeof(RHIBloomConstants))) {
                return RenderPassResult::Failed("PostProcessPass: failed to prepare BloomApply uniform");
            }
            for (uint32_t level = 0; level < f.Resources.Bloom.size(); ++level) {
                if (!m_Recorder.PrepareUniform("BloomDown" + std::to_string(level), sizeof(RHIBloomConstants))) {
                    return RenderPassResult::Failed("PostProcessPass: failed to prepare BloomDown uniform");
                }
            }
            for (int level = static_cast<int>(f.Resources.Bloom.size()) - 2; level >= 0; --level) {
                if (!m_Recorder.PrepareUniform("BloomUp" + std::to_string(level), sizeof(RHIBloomConstants))) {
                    return RenderPassResult::Failed("PostProcessPass: failed to prepare BloomUp uniform");
                }
            }
        }
        if (f.UseAutoExposure &&
            (!m_Recorder.PrepareUniform("AutoExposureHistogramClear", sizeof(RHIExposureConstants)) ||
             !m_Recorder.PrepareUniform("AutoExposureHistogram", sizeof(RHIExposureConstants)) ||
             !m_Recorder.PrepareUniform("AutoExposure", sizeof(RHIExposureConstants)))) {
            return RenderPassResult::Failed("PostProcessPass: failed to prepare AutoExposure uniforms");
        }
        if (f.UseTAA) {
            nri::Descriptor* taaVelSRV = (f.UseVelocity && f.VelocityTexture && f.VelocityTexture->IsValid())
                ? f.VelocityTexture->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
            nri::Descriptor* taaReactSRV = (f.UseReactive && f.ReactiveTexture && f.ReactiveTexture->IsValid())
                ? f.ReactiveTexture->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
            auto* currentTex = f.TAAInputTarget ? f.TAAInputTarget
                : ((f.UseToneMap && f.IntermediateHDRTarget) ? f.IntermediateHDRTarget : f.OpaqueColor);
            auto* taaDepthTex = f.TAADepthInputTarget ? f.TAADepthInputTarget : f.OpaqueDepth;
            nri::Descriptor* motionPrevSRV = (f.UseVelocity && f.MotionPreviousDepth)
                ? f.MotionPreviousDepth->GetSRV() : (taaDepthTex ? taaDepthTex->GetSRV() : nullptr);
            if (!currentTex || !taaDepthTex || !f.HistoryRead || !f.HistoryDepth || !taaVelSRV || !taaReactSRV ||
                (f.UseVelocity && !f.MotionPreviousDepth) ||
                !PrepareTAADescriptors(currentTex->GetSRV(), taaDepthTex->GetSRV(), f.HistoryRead->GetSRV(),
                                       taaVelSRV, taaReactSRV, f.HistoryDepth->GetSRV(), motionPrevSRV) ||
                !m_Recorder.PrepareUniform("TAAResolve", sizeof(RHITAAConstants))) {
                return RenderPassResult::Failed("PostProcessPass: failed to prepare TAA descriptor/uniform");
            }
            if (context.Graph) {
                auto* taaSet = GetTAADescriptorSet();
                if (!taaSet ||
                    !context.Graph->DeclareRead("TAAResolve", taaSet) ||
                    !context.Graph->DeclareRead("TAAResolve", currentTex->GetSRV()) ||
                    !context.Graph->DeclareRead("TAAResolve", taaDepthTex->GetSRV()) ||
                    !context.Graph->DeclareRead("TAAResolve", f.HistoryRead->GetSRV()) ||
                    !context.Graph->DeclareRead("TAAResolve", f.HistoryDepth->GetSRV()) ||
                    (f.UseVelocity && !context.Graph->DeclareRead("TAAResolve", f.MotionPreviousDepth->GetSRV())) ||
                    !context.Graph->DeclareRead("TAAResolve", taaVelSRV) ||
                    !context.Graph->DeclareRead("TAAResolve", taaReactSRV)) {
                    return RenderPassResult::Failed("PostProcessPass: failed to declare TAA reads");
                }
            }
        }
        if (f.UseToneMap) {
            if (f.Settings) {
                SyncColorGradingLUT(f.Settings->ColorLUTPath);
            }
            if (!m_Recorder.PrepareUniform("ToneMapping", sizeof(RHIToneMappingConstants))) {
                return RenderPassResult::Failed("PostProcessPass: failed to prepare ToneMapping uniform");
            }
            if (context.Graph) {
                nri::Descriptor* lutSRV = GetActiveColorLUTSRV();
                auto srvOrFallback = [](RHI::RHITexture* tex, const std::shared_ptr<RHI::RHITexture>& fb) -> nri::Descriptor* {
                    if (tex && tex->IsValid() && tex->GetSRV()) return tex->GetSRV();
                    return (fb && fb->IsValid()) ? fb->GetSRV() : nullptr;
                };
                nri::Descriptor* t3 = srvOrFallback(f.AtmoTransLUTTarget, m_AtmoFallback2D);
                nri::Descriptor* t4 = srvOrFallback(f.AtmoSkyViewLUTTarget, m_AtmoFallback2D);
                nri::Descriptor* t5 = srvOrFallback(f.AtmoAerialLUTTarget, m_AtmoFallback3D);
                nri::Descriptor* t6 = srvOrFallback(f.AtmoIBLCubeTarget, m_AtmoFallbackCube);
                if (!lutSRV || !context.Graph->DeclareRead("ToneMapping", lutSRV) ||
                    !t3 || !context.Graph->DeclareRead("ToneMapping", t3) ||
                    !t4 || !context.Graph->DeclareRead("ToneMapping", t4) ||
                    !t5 || !context.Graph->DeclareRead("ToneMapping", t5) ||
                    !t6 || !context.Graph->DeclareRead("ToneMapping", t6)) {
                    return RenderPassResult::Failed("PostProcessPass: failed to declare ToneMapping LUT reads");
                }
            }
        }
        if (f.UseDOF) {
            if (!f.DOFInputTarget || !f.DOFDepthTarget || !f.DOFOutputTarget ||
                !m_Recorder.PrepareUniform("DepthOfField", sizeof(RHIDOFConstants))) {
                return RenderPassResult::Failed("PostProcessPass: failed to prepare DepthOfField");
            }
            if (context.Graph &&
                (!context.Graph->DeclareRead("DepthOfField", f.DOFInputTarget->GetSRV()) ||
                 !context.Graph->DeclareRead("DepthOfField", f.DOFDepthTarget->GetSRV()))) {
                return RenderPassResult::Failed("PostProcessPass: failed to declare DepthOfField reads");
            }
        }
        if (f.UseMotionBlur) {
            if (!f.MotionBlurInputTarget || !f.MotionBlurDepthTarget || !f.MotionBlurOutputTarget ||
                !m_Recorder.PrepareUniform("MotionBlur", sizeof(RHIMotionBlurConstants))) {
                return RenderPassResult::Failed("PostProcessPass: failed to prepare MotionBlur");
            }
            nri::Descriptor* mbVelSRV = (f.UseVelocity && f.VelocityTexture && f.VelocityTexture->IsValid())
                ? f.VelocityTexture->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
            if (context.Graph &&
                (!context.Graph->DeclareRead("MotionBlur", f.MotionBlurInputTarget->GetSRV()) ||
                 !context.Graph->DeclareRead("MotionBlur", f.MotionBlurDepthTarget->GetSRV()) ||
                 !mbVelSRV || !context.Graph->DeclareRead("MotionBlur", mbVelSRV))) {
                return RenderPassResult::Failed("PostProcessPass: failed to declare MotionBlur reads");
            }
        }
        if (f.UseToneMap && f.UseAutoExposure && context.Graph && f.Targets && f.Targets->GetExposure() &&
            !context.Graph->DeclareRead("ToneMapping", f.Targets->GetExposure()->GetSRV())) {
            return RenderPassResult::Failed("PostProcessPass: failed to declare ToneMapping exposure read");
        }
        if (f.UseFXAA && !f.UseTAA) {
            if (!m_Recorder.PrepareUniform("FXAA", sizeof(RHIFXAAConstants)) ||
                (context.Graph && !context.Graph->DeclareRead("FXAA", RHIMaterial::GetDefaultWhiteTexture()->GetSRV()))) {
                return RenderPassResult::Failed("PostProcessPass: failed to prepare FXAA");
            }
        }
        return {};
    }

    RenderPassResult PostProcessPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Settings) {
            return RenderPassResult::Failed("PostProcessPass: missing frame inputs");
        }
        const auto& f = *m_Frame;
        if (f.FrameState) {
            f.FrameState->ObserveMaterialGenerationOnce();
        }
        m_Recorder.SetContext(&context);
        uint32_t localDispatch = 0;
        uint32_t localDraw = 0;
        uint32_t& dispatchRef = f.DispatchCount ? *f.DispatchCount : localDispatch;
        uint32_t& drawRef = f.DrawCallCount ? *f.DrawCallCount : localDraw;
        const TemporalHistorySelection& activeTemporal = (f.FrameState && f.FrameState->TemporalSelection)
            ? *f.FrameState->TemporalSelection
            : f.TemporalSelection;
        const glm::mat4 prevUnjitteredVP = (f.FrameState && context.View)
            ? context.View->Temporal().GetRebasedPreviousUnjitteredViewProjection(context.View->GetInput().ViewOriginD)
            : f.PreviousUnjitteredViewProjectionZO;
        const PostProcessRecordInputs inputs{
            *f.Settings, f.Targets, activeTemporal,
            f.ViewProjectionZO, f.UnjitteredViewProjectionZO, prevUnjitteredVP,
            f.SceneTarget, f.SceneTargetRTV, f.ColorTarget, f.ColorRTV,
            f.SceneTargetFormat, f.ColorOutputFormat, f.Width, f.Height, f.OutputWidth, f.OutputHeight,
            f.JitterX, f.JitterY, f.DeltaTime, f.ResetAutoExposure,
            f.UseBloom, f.UseAutoExposure, f.UseTAA, f.UseVelocity, f.UseReactive,
            f.UseToneMap, f.UseFXAA && !f.UseTAA,
            f.HistoryRead, f.HistoryWrite, f.VelocityTexture, f.ReactiveTexture,
            f.HistoryDepth, f.MotionPreviousDepth,
            f.OpaqueColor, f.OpaqueDepth,
            f.IntermediateHDRTarget, f.IntermediateFXAATarget, f.TAADepthTarget,
            dispatchRef, drawRef,
            f.ExplicitTargets, f.AutoExposureNeedsCopy, f.BloomNeedsCopy,
            f.TAANeedsSourceCopy, f.TAANeedsDepthCopy, f.TAACopyColorToScene,
            f.ExposureInputTarget, f.BloomInputTarget, f.BloomOutputTarget,
            f.TAAInputTarget, f.TAADepthInputTarget, f.ToneMapInputTarget, f.BloomTargets,
            f.UseDOF, f.UseMotionBlur, f.DOFNeedsDepthCopy, f.MotionBlurNeedsDepthCopy,
            f.ProjectionZO, f.FrameIndex,
            f.DOFInputTarget, f.DOFDepthTarget, f.DOFOutputTarget,
            f.MotionBlurInputTarget, f.MotionBlurDepthTarget, f.MotionBlurOutputTarget,
            f.AtmoTransLUTTarget, f.AtmoSkyViewLUTTarget, f.AtmoAerialLUTTarget, f.AtmoIBLCubeTarget};
        return Record(*context.Commands, inputs, m_Recorder)
            ? RenderPassResult{}
            : RenderPassResult::Failed("PostProcessPass: recording failed");
    }

    void PostProcessPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    void PostProcessPass::Declare(RenderGraph& graph, const PostProcessResources& r) {
        using Layout = RHI::RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;
        const bool aeNeedsCopy = r.ExplicitTargets ? r.AutoExposureNeedsCopy : !r.UseToneMap;
        const bool bloomNeedsCopy = r.ExplicitTargets ? r.BloomNeedsCopy : true;
        const bool taaSourceCopy = r.ExplicitTargets ? r.TAANeedsSourceCopy : !r.UseToneMap;
        const bool taaDepthCopy = r.ExplicitTargets ? r.TAANeedsDepthCopy : true;
        const bool taaCopyColor = r.ExplicitTargets ? r.TAACopyColorToScene : true;
        const auto bloomOutputRes = r.ExplicitTargets ? r.BloomOutput : r.SceneColor;
        const auto taaSourceRes = r.ExplicitTargets ? r.TAAInput : (r.UseToneMap ? r.HDR : r.TAAColor);
        const auto taaDepthRes = r.ExplicitTargets ? r.TAADepthInput : r.TAADepth;
        const auto toneMapSourceRes = r.ExplicitTargets ? r.ToneMapInput : r.HDR;

        if (r.UseAutoExposure) {
            if (aeNeedsCopy) graph.AddPass("AutoExposureCopy", {
                {r.SceneColor, Layout::CopySource}, {r.ExposureInput, Layout::CopyDest, Access::Write}});
            graph.AddPass("AutoExposureHistogramClear", {
                {r.ExposureInput, Layout::ShaderResource},
                {r.ExposureHistogram, Layout::ShaderResourceStorage, Access::Write}});
            graph.AddPass("AutoExposureHistogram", {
                {r.ExposureInput, Layout::ShaderResource},
                {r.ExposureHistogram, Layout::ShaderResourceStorage, Access::ReadWrite}});
            graph.AddPass("AutoExposure", {
                {r.ExposureHistogram, Layout::ShaderResource},
                {r.ExposureOutput, Layout::ShaderResourceStorage,
                 r.ResetExposure ? Access::Write : Access::ReadWrite}});
        }
        if (r.UseBloom) {
            if (bloomNeedsCopy) {
                graph.AddPass("BloomCopy", {{r.SceneColor, Layout::CopySource}, {r.BloomInput, Layout::CopyDest, Access::Write}});
            }
            for (uint32_t level = 0; level < r.Bloom.size(); ++level) {
                graph.AddPass("BloomDown" + std::to_string(level), {
                    {level == 0 ? r.BloomInput : r.Bloom[level - 1], Layout::ShaderResource},
                    {r.Bloom[level], Layout::ShaderResourceStorage, Access::Write}});
            }
            for (int level = static_cast<int>(r.Bloom.size()) - 2; level >= 0; --level) {
                graph.AddPass("BloomUp" + std::to_string(level), {
                    {r.Bloom[level + 1], Layout::ShaderResource},
                    {r.Bloom[level], Layout::ColorAttachment, Access::ReadWrite, Load::Load}});
            }
            graph.AddPass("BloomApply", {
                {r.Bloom[0], Layout::ShaderResource}, {r.BloomInput, Layout::ShaderResource},
                {bloomOutputRes, Layout::ColorAttachment, Access::Write, Load::Clear}});
        }
        if (r.UseTAA) {
            if (taaSourceCopy) {
                graph.AddPass("TAASourceCopy", {
                    {r.SceneColor, Layout::CopySource},
                    {r.TAAColor, Layout::CopyDest, Access::Write}});
            }
            if (taaDepthCopy) {
                graph.AddPass("TAADepthCopy", {
                    {r.SceneDepth, Layout::CopySource},
                    {taaDepthRes, Layout::CopyDest, Access::Write}});
            }
            std::vector<RenderGraph::Use> taaUses = {
                {taaSourceRes, Layout::ShaderResource}, {taaDepthRes, Layout::ShaderResource},
                {r.TAAHistoryRead, Layout::ShaderResource},
                {r.TAAHistoryDepth, Layout::ShaderResource},
                {r.TAAHistoryWrite, Layout::ColorAttachment, Access::Write, Load::Clear}
            };
            if (r.UseVelocity) {
                taaUses.push_back({r.TAAVelocity, Layout::ShaderResource});
                taaUses.push_back({r.TAAMotionPreviousDepth, Layout::ShaderResource});
            }
            if (r.UseReactive) {
                taaUses.push_back({r.TAAReactive, Layout::ShaderResource});
            }
            graph.AddPass("TAAResolve", std::move(taaUses));
            std::vector<RenderGraph::Use> taaCopyUses;
            if (taaCopyColor) {
                taaCopyUses.push_back({r.TAAHistoryWrite, Layout::CopySource});
                taaCopyUses.push_back({r.UseToneMap ? r.HDR : r.SceneColor, Layout::CopyDest, Access::Write});
            }
            taaCopyUses.push_back({taaDepthRes, Layout::CopySource});
            taaCopyUses.push_back({r.TAAHistoryDepth, Layout::CopyDest, Access::Write});
            graph.AddPass("TAACopy", std::move(taaCopyUses));
        }
        if (r.UseDOF) {
            if (r.DOFNeedsDepthCopy) {
                graph.AddPass("DOFDepthCopy", {
                    {r.SceneDepth, Layout::CopySource},
                    {r.DOFDepth, Layout::CopyDest, Access::Write}});
            }
            graph.AddPass("DepthOfField", {
                {r.DOFInput, Layout::ShaderResource},
                {r.DOFDepth, Layout::ShaderResource},
                {r.DOFOutput, Layout::ColorAttachment, Access::Write, Load::Clear}});
        }
        if (r.UseMotionBlur) {
            if (r.MotionBlurNeedsDepthCopy) {
                graph.AddPass("MotionBlurDepthCopy", {
                    {r.SceneDepth, Layout::CopySource},
                    {r.MotionBlurDepth, Layout::CopyDest, Access::Write}});
            }
            std::vector<RenderGraph::Use> mbUses = {
                {r.MotionBlurInput, Layout::ShaderResource},
                {r.MotionBlurDepth, Layout::ShaderResource},
                {r.MotionBlurOutput, Layout::ColorAttachment, Access::Write, Load::Clear}
            };
            if (r.UseVelocity) {
                mbUses.push_back({r.TAAVelocity, Layout::ShaderResource});
            }
            graph.AddPass("MotionBlur", std::move(mbUses));
        }
        if (r.UseToneMap) {
            std::vector<RenderGraph::Use> toneUses = {
                {toneMapSourceRes, Layout::ShaderResource},
            };
            if (r.UseAutoExposure) {
                toneUses.push_back({r.ExposureOutput, Layout::ShaderResource});
            }
            if (r.AtmoDebugView == AtmoDebugViewMode::TransmittanceLUT && r.AtmoTransLUT != UINT32_MAX) {
                toneUses.push_back({r.AtmoTransLUT, Layout::ShaderResource});
            } else if (r.AtmoDebugView == AtmoDebugViewMode::SkyViewLUT && r.AtmoSkyViewLUT != UINT32_MAX) {
                toneUses.push_back({r.AtmoSkyViewLUT, Layout::ShaderResource});
            } else if (r.AtmoDebugView == AtmoDebugViewMode::AerialPerspectiveSlice && r.AtmoAerialLUT != UINT32_MAX) {
                toneUses.push_back({r.AtmoAerialLUT, Layout::ShaderResource});
            } else if (r.AtmoDebugView == AtmoDebugViewMode::DynamicSkyIBL && r.AtmoIBLCube != UINT32_MAX) {
                toneUses.push_back({r.AtmoIBLCube, Layout::ShaderResource});
            }
            toneUses.push_back({r.UseFXAA ? r.FXAA : r.Output, Layout::ColorAttachment, Access::Write, Load::Clear});
            graph.AddPass("ToneMapping", std::move(toneUses));
        }
        if (r.UseFXAA && !r.UseTAA) graph.AddPass("FXAA", {
            {r.FXAA, Layout::ShaderResource}, {r.Output, Layout::ColorAttachment, Access::Write, Load::Clear}});
    }

    bool PostProcessPass::Record(RHICommandBuffer& commands,
                                 const PostProcessRecordInputs& i,
                                 PassRecorder& recorder) {
        if (!IsInitialized()) return false;
        const auto& settings = i.Settings;
        const auto& viewTargets = i.Targets;
        const auto& temporalSelection = i.TemporalSelection;
        auto* sceneTargetTexture = i.SceneTarget;
        auto* sceneTargetRTV = i.SceneTargetRTV;
        auto* colorTarget = i.ColorTarget;
        auto* colorRTV = i.ColorRTV;
        const auto sceneTargetFormat = i.SceneTargetFormat;
        const auto width = i.Width, height = i.Height;
        const uint32_t outW = i.OutputWidth ? i.OutputWidth : width;
        const uint32_t outH = i.OutputHeight ? i.OutputHeight : height;
        const auto jitterX = i.JitterX, jitterY = i.JitterY;
        const bool useBloom = i.UseBloom, useAutoExposure = i.UseAutoExposure;
        const bool useTAA = i.UseTAA, useVelocity = i.UseVelocity, useReactive = i.UseReactive, useToneMap = i.UseToneMap;
        const bool useFXAA = i.UseFXAA && !useTAA;
        auto* historyRead = i.HistoryRead;
        auto* historyWrite = i.HistoryWrite;
        auto& dispatchCount = i.DispatchCount;
        auto beginPass = [&](std::string_view name) { return recorder.BeginPass(name); };
        auto passUniform = [&]() -> RHI::RHIBuffer& { return recorder.Uniform(); };
        auto bindDescriptorSet = [&](uint32_t index, nri::DescriptorSet* set,
                                     nri::BindPoint point = nri::BindPoint::GRAPHICS) {
            return recorder.BindDescriptor(index, set, point);
        };
        auto beginRendering = [&](const nri::RenderingDesc& desc) { recorder.BeginRendering(desc); };
        auto endRendering = [&]() { recorder.EndRendering(); };

        // 7b. Histogram-based eye adaptation runs on clean linear HDR BEFORE Bloom/UI
        if (useAutoExposure) {
            if (!IsAutoExposureReady()) return false;
            if (!m_AutoExposureDescriptorRing.EnsureIdleSlot(false)) return false;
            auto* aePool = m_AutoExposureDescriptorRing.GetActivePool();
            auto* aeHistTexSet = m_AutoExposureDescriptorRing.GetActiveSet(0);
            auto* aeHistStorSet = m_AutoExposureDescriptorRing.GetActiveSet(1);
            auto* aeTexSet = m_AutoExposureDescriptorRing.GetActiveSet(2);
            auto* aeStorSet = m_AutoExposureDescriptorRing.GetActiveSet(3);
            if (!aePool || !aeHistTexSet || !aeHistStorSet || !aeTexSet || !aeStorSet) return false;
            const bool aeNeedsCopy = i.ExplicitTargets ? i.AutoExposureNeedsCopy : !useToneMap;
            if (aeNeedsCopy) {
                if (!i.OpaqueColor || !beginPass("AutoExposureCopy")) return false;
                commands.CopyTexture(*i.OpaqueColor->GetNative(), nullptr, *sceneTargetTexture, nullptr);
            }
            RHITexture* exposureSource = i.ExposureInputTarget ? i.ExposureInputTarget
                : (useToneMap && i.IntermediateHDRTarget ? i.IntermediateHDRTarget : i.OpaqueColor);
            auto* exposureHistogram = &m_AutoExposureHistogram;
            auto* exposureTarget = viewTargets ? viewTargets->GetExposure() : nullptr;
            if (!exposureSource || !exposureHistogram->IsValid() || !exposureTarget) return false;

            const uint32_t exposureWidth = useToneMap && exposureSource ? exposureSource->GetWidth() : width;
            const uint32_t exposureHeight = useToneMap && exposureSource ? exposureSource->GetHeight() : height;
            RHIExposureConstants exposureConstants{};
            exposureConstants.ScreenSize = glm::vec4(
                static_cast<float>(exposureWidth),
                static_cast<float>(exposureHeight),
                1.0f / static_cast<float>(std::max(exposureWidth, 1u)),
                1.0f / static_cast<float>(std::max(exposureHeight, 1u)));
            exposureConstants.ExposureParams = glm::vec4(
                AutoExposureContract::MinLogLuminance,
                AutoExposureContract::MaxLogLuminance,
                std::max(settings.AutoExposureSpeed, 0.0f),
                (std::isfinite(i.DeltaTime) && i.DeltaTime > 0.0f) ? i.DeltaTime : 0.0f);
            float minExp = settings.AutoExposureMin;
            float maxExp = settings.AutoExposureMax;
            float keyValue = settings.AutoExposureKeyValue;
            float fallbackExp = settings.Exposure;
            if (settings.UsePhysicalCameraExposure) {
                ComputeAutoExposureBoundsFromEV100(
                    settings.AutoExposureMinEV100,
                    settings.AutoExposureMaxEV100,
                    settings.ExposureCompensationEV,
                    minExp,
                    maxExp);
                const float ev100 = ComputePhysicalCameraEV100(
                    settings.CameraAperture,
                    settings.CameraShutterSpeed,
                    settings.CameraISO);
                fallbackExp = ComputePhysicalExposureMultiplier(ev100, settings.ExposureCompensationEV);
                keyValue *= std::exp2(std::clamp(
                    std::isfinite(settings.ExposureCompensationEV) ? settings.ExposureCompensationEV : 0.0f,
                    -8.0f, 8.0f));
            }
            exposureConstants.ExposureLimits = glm::vec4(
                minExp,
                maxExp,
                keyValue,
                i.ResetAutoExposure ? 1.0f : 0.0f);
            exposureConstants.ExposureFallback = glm::vec4(fallbackExp, 0.0f, 0.0f, 0.0f);

            if (!beginPass("AutoExposureHistogramClear")) return false;
            if (!passUniform().UpdateData(&exposureConstants, sizeof(RHIExposureConstants))) return false;
            if (!aePool->UpdateTexture(aeHistTexSet, 0, 0, exposureSource->GetSRV()) ||
                !aePool->UpdateSampler(aeHistTexSet, 1, 0, m_AutoExposureSampler.GetNative()) ||
                !aePool->UpdateStorageTexture(aeHistStorSet, 0, 0, exposureHistogram->GetUAV())) {
                return false;
            }
            commands.SetPipeline(m_AutoExposureClearPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_AutoExposureHistPipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            aePool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, aeHistTexSet, nri::BindPoint::COMPUTE) ||
                !bindDescriptorSet(1, aeHistStorSet, nri::BindPoint::COMPUTE)) return false;
            commands.Dispatch(1, 1, 1); ++dispatchCount;

            if (!beginPass("AutoExposureHistogram")) return false;
            if (!passUniform().UpdateData(&exposureConstants, sizeof(RHIExposureConstants))) return false;
            commands.SetPipeline(m_AutoExposureHistogramPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_AutoExposureHistPipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            aePool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, aeHistTexSet, nri::BindPoint::COMPUTE) ||
                !bindDescriptorSet(1, aeHistStorSet, nri::BindPoint::COMPUTE)) return false;
            commands.Dispatch((exposureWidth + 15u) / 16u, (exposureHeight + 15u) / 16u, 1u); ++dispatchCount;

            if (!beginPass("AutoExposure")) return false;
            if (!passUniform().UpdateData(&exposureConstants, sizeof(RHIExposureConstants))) return false;
            if (!aePool->UpdateTexture(aeTexSet, 0, 0, exposureHistogram->GetSRV()) ||
                !aePool->UpdateStorageTexture(aeStorSet, 0, 0, exposureTarget->GetUAV())) {
                return false;
            }
            commands.SetPipeline(m_AutoExposurePipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_AutoExposurePipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            aePool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, aeTexSet, nri::BindPoint::COMPUTE) ||
                !bindDescriptorSet(1, aeStorSet, nri::BindPoint::COMPUTE)) return false;
            commands.Dispatch(1, 1, 1); ++dispatchCount;
        }

        auto* bloomInputTex = i.BloomInputTarget ? i.BloomInputTarget : i.OpaqueColor;
        auto getBloomTarget = [&](uint32_t level) -> RHITexture* {
            return (level < 6u && i.BloomTargets[level]) ? i.BloomTargets[level]
                : (viewTargets ? viewTargets->GetBloom(level) : nullptr);
        };
        if (useBloom && bloomInputTex && bloomInputTex->IsValid()) {
            if (!IsBloomReady() || !m_BloomDescriptorRing.EnsureIdleSlot(false)) return false;
            auto* bloomPool = m_BloomDescriptorRing.GetActivePool();
            auto& bloomSets = m_BloomDescriptorRing.GetActiveSets();
            if (!bloomPool || bloomSets.size() < 28u) return false;
            auto* bloomApplySet = bloomSets[0];
            const bool bloomNeedsCopy = i.ExplicitTargets ? i.BloomNeedsCopy : true;
            if (bloomNeedsCopy) {
                if (!beginPass("BloomCopy")) return false;
                commands.CopyTexture(*bloomInputTex->GetNative(), nullptr, *sceneTargetTexture, nullptr);
            }
            uint32_t bloomPassIndex = 0;
            auto makeBloomConstants = [&](uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH, float mode) {
                RHIBloomConstants c{};
                const float safeDstW = static_cast<float>(std::max(dstW, 1u));
                const float safeDstH = static_cast<float>(std::max(dstH, 1u));
                const float safeSrcW = static_cast<float>(std::max(srcW, 1u));
                const float safeSrcH = static_cast<float>(std::max(srcH, 1u));
                c.ScreenSize = glm::vec4(safeDstW, safeDstH, 1.0f / safeDstW, 1.0f / safeDstH);
                c.BloomParams = glm::vec4(
                    std::max(settings.BloomThreshold, 0.0f),
                    std::max(settings.BloomIntensity, 0.0f),
                    std::max(settings.BloomKnee, 0.0f),
                    mode);
                c.BloomTint = glm::vec4(
                    glm::max(settings.BloomTint, glm::vec3(0.0f)),
                    std::max(settings.BloomRadius, 0.25f));
                c.SourceSize = glm::vec4(safeSrcW, safeSrcH, 1.0f / safeSrcW, 1.0f / safeSrcH);
                return c;
            };
            auto dispatchBloomDown = [&](std::string_view passName, RHITexture* source, RHITexture* destination, uint32_t level) -> bool {
                if (!source || !destination || !source->IsValid() || !destination->IsValid()) {
                    KITE_CORE_ERROR("Bloom pass {0}: invalid source/destination", passName);
                    return false;
                }
                if (!beginPass(passName)) return false;
                const RHIBloomConstants bloomConstants = makeBloomConstants(
                    source->GetWidth(), source->GetHeight(),
                    destination->GetWidth(), destination->GetHeight(),
                    level == 0u ? 0.0f : 1.0f);
                if (!passUniform().UpdateData(&bloomConstants, sizeof(RHIBloomConstants))) {
                    KITE_CORE_ERROR("Bloom pass {0}: constant update failed", passName);
                    return false;
                }
                if (bloomPassIndex >= 11u) return false;
                auto* textureSet = bloomSets[1u + bloomPassIndex];
                auto* storageSet = bloomSets[12u + bloomPassIndex++];
                if (!bloomPool->UpdateTexture(textureSet, 0, 0, source->GetSRV()) ||
                    !bloomPool->UpdateStorageTexture(storageSet, 0, 0, destination->GetUAV())) {
                    KITE_CORE_ERROR("Bloom pass {0}: descriptor update failed", passName);
                    return false;
                }
                commands.SetPipeline(m_BloomComputePipeline);
                commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_BloomComputePipelineLayout);
                commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
                bloomPool->Bind(commands.GetNative());
                if (!bindDescriptorSet(0, textureSet, nri::BindPoint::COMPUTE) ||
                    !bindDescriptorSet(1, storageSet, nri::BindPoint::COMPUTE)) {
                    return false;
                }
                commands.Dispatch((destination->GetWidth() + 7) / 8, (destination->GetHeight() + 7) / 8, 1); ++dispatchCount;
                return true;
            };
            static constexpr std::array<std::string_view, 6> kBloomDownNames{
                "BloomDown0", "BloomDown1", "BloomDown2", "BloomDown3", "BloomDown4", "BloomDown5"
            };
            static constexpr std::array<std::string_view, 5> kBloomUpNames{
                "BloomUp0", "BloomUp1", "BloomUp2", "BloomUp3", "BloomUp4"
            };
            for (uint32_t level = 0; level < BloomContract::PyramidLevels; ++level) {
                auto* source = level == 0 ? bloomInputTex : getBloomTarget(level - 1);
                if (!dispatchBloomDown(kBloomDownNames[level], source, getBloomTarget(level), level)) return false;
            }
            for (int level = static_cast<int>(BloomContract::PyramidLevels) - 2; level >= 0; --level) {
                const uint32_t lvl = static_cast<uint32_t>(level);
                RHITexture* source = getBloomTarget(lvl + 1u);
                RHITexture* destination = getBloomTarget(lvl);
                if (!source || !destination || !source->IsValid() || !destination->IsValid() || !destination->GetRTV()) return false;
                if (!beginPass(kBloomUpNames[lvl])) return false;
                const RHIBloomConstants upConstants = makeBloomConstants(
                    source->GetWidth(), source->GetHeight(),
                    destination->GetWidth(), destination->GetHeight(),
                    2.0f);
                if (!passUniform().UpdateData(&upConstants, sizeof(RHIBloomConstants))) return false;
                if (lvl >= 5u) return false;
                auto* upsampleSet = bloomSets[23u + lvl];
                if (!bloomPool->UpdateTexture(upsampleSet, 0, 0, source->GetSRV()) ||
                    !bloomPool->UpdateTexture(upsampleSet, 1, 0, source->GetSRV())) return false;
                nri::Pipeline* upsamplePipeline = m_BloomUpsamplePipelineHDR;
                if (!upsamplePipeline) return false;

                nri::AttachmentDesc upAttachment{};
                upAttachment.descriptor = destination->GetRTV();
                upAttachment.loadOp = nri::LoadOp::LOAD;
                upAttachment.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc upRenderingDesc{};
                upRenderingDesc.colors = &upAttachment;
                upRenderingDesc.colorNum = 1;

                beginRendering(upRenderingDesc);
                const uint32_t dstW = destination->GetWidth();
                const uint32_t dstH = destination->GetHeight();
                commands.SetViewport({0.0f, 0.0f, static_cast<float>(dstW), static_cast<float>(dstH), 0.0f, 1.0f});
                commands.SetScissor({0, 0, static_cast<nri::Dim_t>(dstW), static_cast<nri::Dim_t>(dstH)});
                commands.SetPipeline(upsamplePipeline);
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_BloomApplyPipelineLayout);
                commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
                bloomPool->Bind(commands.GetNative());
                if (!bindDescriptorSet(0, upsampleSet)) {
                    endRendering();
                    return false;
                }
                commands.Draw(3, 1, 0, 0);
                endRendering();
            }

            if (!beginPass("BloomApply")) return false;
            auto* bloom0 = getBloomTarget(0);
            if (!bloom0 || !bloom0->IsValid()) return false;
            const RHIBloomConstants applyConstants = makeBloomConstants(
                bloom0->GetWidth(), bloom0->GetHeight(), width, height, 3.0f);
            if (!passUniform().UpdateData(&applyConstants, sizeof(applyConstants))) return false;
            if (!bloomPool->UpdateTexture(bloomApplySet, 0, 0, bloom0->GetSRV())) return false;
            if (!bloomPool->UpdateTexture(bloomApplySet, 1, 0, bloomInputTex->GetSRV())) return false;

            nri::Pipeline* bloomPipeline = GetOrCreateBloomApplyPipeline(sceneTargetFormat);
            if (!bloomPipeline) return false;

            nri::AttachmentDesc bloomColorAttachment{};
            bloomColorAttachment.descriptor = i.BloomOutputTarget ? i.BloomOutputTarget->GetRTV() : sceneTargetRTV;
            if (!bloomColorAttachment.descriptor) return false;
            bloomColorAttachment.loadOp = nri::LoadOp::CLEAR;
            bloomColorAttachment.storeOp = nri::StoreOp::STORE;
            bloomColorAttachment.clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
            nri::RenderingDesc bloomRenderingDesc{};
            bloomRenderingDesc.colors = &bloomColorAttachment;
            bloomRenderingDesc.colorNum = 1;

            beginRendering(bloomRenderingDesc);
            commands.SetViewport({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
            commands.SetScissor({0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height)});
            commands.SetPipeline(bloomPipeline);
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_BloomApplyPipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
            bloomPool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, bloomApplySet)) {
                endRendering();
                return false;
            }
            commands.Draw(3, 1, 0, 0);
            endRendering();
        }

        // 7d. Temporal Anti-Aliasing (TAA) Pass
        if (useTAA && historyRead && historyWrite) {
            auto* taaDepthTex = i.TAADepthInputTarget ? i.TAADepthInputTarget : i.OpaqueDepth;
            auto* taaInputTex = i.TAAInputTarget ? i.TAAInputTarget
                : ((useToneMap && i.IntermediateHDRTarget) ? i.IntermediateHDRTarget : i.OpaqueColor);
            if (!IsTAAReady() || !taaInputTex || !taaDepthTex || !i.TAADepthTarget) return false;
            if (!PrepareTAADescriptorSet()) return false;
            auto* taaPool = m_TAADescriptorRing.GetActivePool();
            auto* taaSet = m_TAADescriptorRing.GetActiveSet(0);
            if (!taaPool || !taaSet) return false;
            const bool taaSourceCopy = i.ExplicitTargets ? i.TAANeedsSourceCopy : !useToneMap;
            const bool taaDepthCopy = i.ExplicitTargets ? i.TAANeedsDepthCopy : true;
            const bool taaCopyColor = i.ExplicitTargets ? i.TAACopyColorToScene : true;
            if (taaSourceCopy) {
                if (!i.OpaqueColor || !beginPass("TAASourceCopy")) return false;
                commands.CopyTexture(*i.OpaqueColor->GetNative(), nullptr, *sceneTargetTexture, nullptr);
            }
            if (taaDepthCopy) {
                if (!beginPass("TAADepthCopy")) return false;
                commands.CopyTexture(*taaDepthTex->GetNative(), nullptr, *i.TAADepthTarget, nullptr);
            }

            if (!beginPass("TAAResolve")) return false;
            const uint32_t taaOutW = std::max(1u, historyWrite->GetWidth());
            const uint32_t taaOutH = std::max(1u, historyWrite->GetHeight());
            RHITAAConstants taaConstants{};
            taaConstants.InvViewProj = glm::inverse(i.UnjitteredViewProjectionZO);
            taaConstants.PrevViewProj = temporalSelection.HistoryValid
                ? i.PreviousUnjitteredViewProjectionZO
                : i.UnjitteredViewProjectionZO;
            taaConstants.ScreenSize = glm::vec4(static_cast<float>(taaOutW), static_cast<float>(taaOutH),
                                                1.0f / static_cast<float>(taaOutW), 1.0f / static_cast<float>(taaOutH));
            taaConstants.TAAParams = glm::vec4(jitterX, jitterY, settings.TAAFeedbackMin, settings.TAAFeedbackMax);
            const bool hasVelocitySRV = useVelocity && i.VelocityTexture && i.VelocityTexture->IsValid() && i.VelocityTexture->GetSRV() != nullptr;
            const bool hasReactiveSRV = useReactive && i.ReactiveTexture && i.ReactiveTexture->IsValid() && i.ReactiveTexture->GetSRV() != nullptr;
            taaConstants.Reserved[0] = glm::vec4(
                temporalSelection.HistoryValid ? 1.0f : 0.0f,
                hasVelocitySRV ? 1.0f : 0.0f,
                hasReactiveSRV ? 1.0f : 0.0f,
                0.02f);
            taaConstants.Reserved[1] = glm::vec4(temporalSelection.PreviousJitter, 0.0f, 0.0f);
            taaConstants.Reserved[2] = glm::vec4(
                static_cast<float>(width), static_cast<float>(height),
                1.0f / static_cast<float>(std::max(width, 1u)),
                1.0f / static_cast<float>(std::max(height, 1u)));
            if (!passUniform().UpdateData(&taaConstants, sizeof(RHITAAConstants))) return false;

            nri::Descriptor* currentSRV = taaInputTex->GetSRV();
            nri::Descriptor* depthSRV = taaDepthTex->GetSRV();
            nri::Descriptor* velocitySRV = hasVelocitySRV
                ? i.VelocityTexture->GetSRV()
                : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
            nri::Descriptor* reactiveSRV = hasReactiveSRV
                ? i.ReactiveTexture->GetSRV()
                : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
            if (!taaPool->UpdateTexture(taaSet, 0, 0, currentSRV) ||
                !taaPool->UpdateTexture(taaSet, 1, 0, depthSRV) ||
                !taaPool->UpdateTexture(taaSet, 2, 0, historyRead->GetSRV()) ||
                !taaPool->UpdateTexture(taaSet, 3, 0, velocitySRV) ||
                !taaPool->UpdateTexture(taaSet, 4, 0, reactiveSRV) ||
                !taaPool->UpdateTexture(taaSet, 5, 0, i.HistoryDepth->GetSRV()) ||
                !taaPool->UpdateTexture(taaSet, 6, 0,
                    hasVelocitySRV ? i.MotionPreviousDepth->GetSRV() : depthSRV)) {
                return false;
            }
            if (!taaPool->UpdateSampler(taaSet, 7, 0, m_TAALinearSampler.GetNative()) ||
                !taaPool->UpdateSampler(taaSet, 8, 0, m_TAAPointSampler.GetNative())) {
                return false;
            }

            nri::Pipeline* taaPipeline = GetOrCreateTAAPipeline(ToNRIFormat(historyWrite->GetFormat()));
            if (!taaPipeline) return false;

            nri::AttachmentDesc taaColorAttachment{};
            taaColorAttachment.descriptor = historyWrite->GetRTV();
            taaColorAttachment.loadOp = nri::LoadOp::CLEAR;
            taaColorAttachment.storeOp = nri::StoreOp::STORE;
            taaColorAttachment.clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
            nri::RenderingDesc taaRenderingDesc{};
            taaRenderingDesc.colors = &taaColorAttachment;
            taaRenderingDesc.colorNum = 1;

            beginRendering(taaRenderingDesc);
            commands.SetViewport({0.0f, 0.0f, static_cast<float>(taaOutW), static_cast<float>(taaOutH), 0.0f, 1.0f});
            commands.SetScissor({0, 0, static_cast<nri::Dim_t>(taaOutW), static_cast<nri::Dim_t>(taaOutH)});
            commands.SetPipeline(taaPipeline);
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_TAAPipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
            taaPool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, taaSet)) {
                endRendering();
                return false;
            }
            commands.Draw(3, 1, 0, 0);
            endRendering();

            if (!beginPass("TAACopy")) return false;
            if (taaCopyColor) {
                commands.CopyTexture(*sceneTargetTexture, nullptr, *historyWrite->GetNative(), nullptr);
            }
            commands.CopyTexture(*i.HistoryDepth->GetNative(), nullptr, *taaDepthTex->GetNative(), nullptr);
        }

        // 7f. Bokeh Depth of Field (CoC + near/far golden-angle gather)
        if (i.UseDOF && i.DOFInputTarget && i.DOFInputTarget->IsValid() &&
            i.DOFDepthTarget && i.DOFDepthTarget->IsValid() &&
            i.DOFOutputTarget && i.DOFOutputTarget->IsValid()) {
            if (!IsDOFReady() || !m_DOFDescriptorRing.EnsureIdleSlot(false)) return false;
            if (i.DOFNeedsDepthCopy) {
                if (!i.TAADepthTarget || !beginPass("DOFDepthCopy")) return false;
                commands.CopyTexture(*i.DOFDepthTarget->GetNative(), nullptr, *i.TAADepthTarget, nullptr);
            }
            if (!beginPass("DepthOfField")) return false;
            const uint32_t dofW = (std::max)(1u, i.DOFOutputTarget->GetWidth());
            const uint32_t dofH = (std::max)(1u, i.DOFOutputTarget->GetHeight());
            RHIDOFConstants dofConstants{};
            dofConstants.Projection = i.ProjectionZO;
            dofConstants.ScreenSize = glm::vec4(
                static_cast<float>(dofW),
                static_cast<float>(dofH),
                1.0f / static_cast<float>(dofW),
                1.0f / static_cast<float>(dofH));
            dofConstants.DOFParams = glm::vec4(
                (std::max)(settings.DOFFocusDistance, 0.1f),
                glm::clamp(settings.DOFFocalLengthMm, 12.0f, 300.0f) * 0.001f,
                (std::max)(settings.DOFAperture, 0.7f),
                glm::clamp(settings.DOFSensorHeightMm, 4.0f, 70.0f) * 0.001f);
            dofConstants.BlurParams = glm::vec4(
                glm::clamp(settings.DOFMaxBlurRadiusPx, 0.0f, 32.0f),
                static_cast<float>((std::min)(settings.DOFSampleCount, 48u)),
                0.05f,
                10000.0f);
            if (!passUniform().UpdateData(&dofConstants, sizeof(RHIDOFConstants))) return false;

            auto* dofPool = m_DOFDescriptorRing.GetActivePool();
            auto* dofSet = m_DOFDescriptorRing.GetActiveSet(0);
            if (!dofPool || !dofPool->IsValid() || !dofSet ||
                !dofPool->UpdateTexture(dofSet, 0, 0, i.DOFInputTarget->GetSRV()) ||
                !dofPool->UpdateTexture(dofSet, 0, 1, i.DOFDepthTarget->GetSRV()) ||
                !dofPool->UpdateSampler(dofSet, 1, 0, m_DOFLinearSampler.GetNative()) ||
                !dofPool->UpdateSampler(dofSet, 2, 0, m_DOFPointSampler.GetNative())) {
                return false;
            }
            nri::Pipeline* dofPipeline = GetOrCreateDOFPipeline(ToNRIFormat(i.DOFOutputTarget->GetFormat()));
            if (!dofPipeline) return false;

            nri::AttachmentDesc dofAttach{};
            dofAttach.descriptor = i.DOFOutputTarget->GetRTV();
            dofAttach.loadOp = nri::LoadOp::CLEAR;
            dofAttach.storeOp = nri::StoreOp::STORE;
            nri::RenderingDesc dofRender{};
            dofRender.colors = &dofAttach;
            dofRender.colorNum = 1;
            beginRendering(dofRender);
            commands.SetViewport({0.0f, 0.0f, static_cast<float>(dofW), static_cast<float>(dofH), 0.0f, 1.0f});
            commands.SetScissor({0, 0, static_cast<nri::Dim_t>(dofW), static_cast<nri::Dim_t>(dofH)});
            commands.SetPipeline(dofPipeline);
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_DOFPipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
            dofPool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, dofSet)) {
                endRendering();
                return false;
            }
            commands.Draw(3, 1, 0, 0);
            endRendering();
            ++i.DrawCallCount;
        }

        // 7g. Per-Object & Camera Motion Blur (M26/M28 Velocity Buffer + Camera Fallback)
        if (i.UseMotionBlur && i.MotionBlurInputTarget && i.MotionBlurInputTarget->IsValid() &&
            i.MotionBlurDepthTarget && i.MotionBlurDepthTarget->IsValid() &&
            i.MotionBlurOutputTarget && i.MotionBlurOutputTarget->IsValid()) {
            if (!IsMotionBlurReady() || !m_MotionBlurDescriptorRing.EnsureIdleSlot(false)) return false;
            if (i.MotionBlurNeedsDepthCopy) {
                if (!i.TAADepthTarget || !beginPass("MotionBlurDepthCopy")) return false;
                commands.CopyTexture(*i.MotionBlurDepthTarget->GetNative(), nullptr, *i.TAADepthTarget, nullptr);
            }
            if (!beginPass("MotionBlur")) return false;
            const uint32_t mbW = (std::max)(1u, i.MotionBlurOutputTarget->GetWidth());
            const uint32_t mbH = (std::max)(1u, i.MotionBlurOutputTarget->GetHeight());
            const bool hasVelocitySRV = i.UseVelocity && i.VelocityTexture && i.VelocityTexture->IsValid();
            nri::Descriptor* velSRV = hasVelocitySRV
                ? i.VelocityTexture->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();

            RHIMotionBlurConstants mbConstants{};
            mbConstants.InvViewProj = glm::inverse(i.UnjitteredViewProjectionZO);
            mbConstants.PrevViewProj = i.TemporalSelection.HistoryValid
                ? i.PreviousUnjitteredViewProjectionZO : i.UnjitteredViewProjectionZO;
            mbConstants.ScreenSize = glm::vec4(
                static_cast<float>(mbW),
                static_cast<float>(mbH),
                1.0f / static_cast<float>(mbW),
                1.0f / static_cast<float>(mbH));
            mbConstants.BlurParams = glm::vec4(
                glm::clamp(settings.MotionBlurIntensity, 0.0f, 2.0f),
                glm::clamp(settings.MotionBlurMaxVelocityPx, 1.0f, 64.0f),
                static_cast<float>((std::min)(settings.MotionBlurSampleCount, 24u)),
                hasVelocitySRV ? 1.0f : 0.0f);
            mbConstants.DepthParams = glm::vec4(0.02f, jitterX, jitterY, static_cast<float>(i.FrameIndex & 255u));
            if (!passUniform().UpdateData(&mbConstants, sizeof(RHIMotionBlurConstants))) return false;

            auto* mbPool = m_MotionBlurDescriptorRing.GetActivePool();
            auto* mbSet = m_MotionBlurDescriptorRing.GetActiveSet(0);
            if (!mbPool || !mbPool->IsValid() || !mbSet ||
                !mbPool->UpdateTexture(mbSet, 0, 0, i.MotionBlurInputTarget->GetSRV()) ||
                !mbPool->UpdateTexture(mbSet, 0, 1, i.MotionBlurDepthTarget->GetSRV()) ||
                !mbPool->UpdateTexture(mbSet, 0, 2, velSRV) ||
                !mbPool->UpdateSampler(mbSet, 1, 0, m_MotionBlurLinearSampler.GetNative()) ||
                !mbPool->UpdateSampler(mbSet, 2, 0, m_MotionBlurPointSampler.GetNative())) {
                return false;
            }
            nri::Pipeline* mbPipeline = GetOrCreateMotionBlurPipeline(ToNRIFormat(i.MotionBlurOutputTarget->GetFormat()));
            if (!mbPipeline) return false;

            nri::AttachmentDesc mbAttach{};
            mbAttach.descriptor = i.MotionBlurOutputTarget->GetRTV();
            mbAttach.loadOp = nri::LoadOp::CLEAR;
            mbAttach.storeOp = nri::StoreOp::STORE;
            nri::RenderingDesc mbRender{};
            mbRender.colors = &mbAttach;
            mbRender.colorNum = 1;
            beginRendering(mbRender);
            commands.SetViewport({0.0f, 0.0f, static_cast<float>(mbW), static_cast<float>(mbH), 0.0f, 1.0f});
            commands.SetScissor({0, 0, static_cast<nri::Dim_t>(mbW), static_cast<nri::Dim_t>(mbH)});
            commands.SetPipeline(mbPipeline);
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_MotionBlurPipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
            mbPool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, mbSet)) {
                endRendering();
                return false;
            }
            commands.Draw(3, 1, 0, 0);
            endRendering();
            ++i.DrawCallCount;
        }

        // 8. Post-Processing Tone Mapping Pass
        auto* toneMapInputTex = i.ToneMapInputTarget ? i.ToneMapInputTarget : i.IntermediateHDRTarget;
        if (useToneMap && toneMapInputTex && toneMapInputTex->IsValid()) {
            if (!beginPass("ToneMapping")) return false;
            nri::Descriptor* activeLUTSRV = GetActiveColorLUTSRV();
            const RHIToneMappingConstants toneConstants =
                BuildToneMappingConstants(settings, useAutoExposure, activeLUTSRV != nullptr);

            nri::Texture* toneOutTexture = colorTarget;
            nri::Descriptor* toneOutRTV = colorRTV;
            if (useFXAA && i.IntermediateFXAATarget) {
                toneOutTexture = i.IntermediateFXAATarget->GetNative();
                toneOutRTV = i.IntermediateFXAATarget->GetRTV();
            }

            auto srvOrNull = [](RHI::RHITexture* tex) -> nri::Descriptor* {
                return (tex && tex->IsValid()) ? tex->GetSRV() : nullptr;
            };
            if (!RenderToneMapping(commands,
                                   toneMapInputTex->GetSRV(),
                                   toneOutTexture,
                                   toneOutRTV,
                                   outW, outH,
                                   i.ColorOutputFormat,
                                   toneConstants, &passUniform(),
                                   useAutoExposure && viewTargets ? viewTargets->GetExposure()->GetSRV() : nullptr,
                                   activeLUTSRV,
                                   srvOrNull(i.AtmoTransLUTTarget),
                                   srvOrNull(i.AtmoSkyViewLUTTarget),
                                   srvOrNull(i.AtmoAerialLUTTarget),
                                   srvOrNull(i.AtmoIBLCubeTarget))) {
                return false;
            }
            ++i.DrawCallCount;
        }

        // 9. Post-Processing FXAA Pass
        if (useFXAA && i.IntermediateFXAATarget && i.IntermediateFXAATarget->IsValid()) {
            if (!beginPass("FXAA")) return false;
            RHIFXAAConstants fxaaConstants{};
            fxaaConstants.ScreenSize = glm::vec4(
                static_cast<float>(outW),
                static_cast<float>(outH),
                1.0f / static_cast<float>(outW),
                1.0f / static_cast<float>(outH)
            );
            fxaaConstants.FXAAParams = glm::vec4(settings.FXAASubpixQuality, settings.FXAAEdgeThreshold, settings.FXAAEdgeThresholdMin, 0.0f);

            if (!RenderFXAA(commands,
                            i.IntermediateFXAATarget->GetSRV(),
                            colorTarget,
                            colorRTV,
                            outW, outH,
                            i.ColorOutputFormat,
                            fxaaConstants, nullptr, &passUniform())) {
                return false;
            }
            ++i.DrawCallCount;
        }

        return commands.IsRecording();
    }

} // namespace Kite::Passes
