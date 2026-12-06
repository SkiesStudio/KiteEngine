#include "RHISceneRendererPasses.hpp"
#include "RHISceneRendererFrameState.hpp"
#include "Passes/CaptureCoordinator.hpp"
#include "Passes/ClusterLightCullPass.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMShadowRaster.hpp"
#include "Passes/DDGIPass.hpp"
#include "Passes/EnvironmentCoordinator.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/GTAOPass.hpp"
#include "Passes/GeometrySurfacePass.hpp"
#include "Passes/HiZGenerationPass.hpp"
#include "Passes/PlanarReflectionPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/ReflectionCapturePass.hpp"
#include "Passes/SceneDrawListBuilder.hpp"
#include "Passes/SceneFrameState.hpp"
#include "Passes/ScreenSpaceReflectionPass.hpp"
#include "Passes/ShadowPass.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/SubsurfaceScatteringPass.hpp"
#include "Passes/TransparentAndRefractionPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include "Passes/VFXSimulationPass.hpp"
#include "Passes/VFXViewPreparePass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHIPhysicsDebugRenderer.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/SceneLighting.hpp>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>

namespace Kite {
    using namespace RHI;
    static_assert(MaxLightingPointLights == MAX_POINT_LIGHTS && MaxLightingSpotLights == MAX_SPOT_LIGHTS);
    static_assert(MaxLightingRectLights == sizeof(RHIMultiLightBufferData{}.RectLights) / sizeof(RHIGPURectLight));


    bool RHISceneRenderer::RecordFramePasses(const FramePassInputs& inputs) {
        RHIPipelineCache::Get().FlushCompletedAsyncPipelines();
        ViewContext& viewCtx = ActiveViewContext();
        const auto viewCpuStart = std::chrono::steady_clock::now();
        if (!viewCtx.IsFrameActive()) {
            KITE_CORE_ERROR("Cannot record view passes without an active ViewContext frame");
            return false;
        }
        const auto viewTargets = viewCtx.GetTargets();
        if (!viewTargets || !viewTargets->IsValid()) {
            KITE_CORE_ERROR("Cannot record view passes without valid ViewContext targets");
            return false;
        }

        RenderGraph graph;
        struct BlackboardArenaGuard {
            bool& Flag;
            TrackedTempArena& Arena;
            bool Active = false;
            BlackboardArenaGuard(bool& flag, TrackedTempArena& arena)
                : Flag(flag), Arena(arena), Active(!flag) {
                if (Active) {
                    Flag = true;
                    Arena.Reset();
                }
            }
            ~BlackboardArenaGuard() {
                if (Active) {
                    Arena.Reset();
                    Flag = false;
                }
            }
        } bbArenaGuard(m_BlackboardArenaInUse, m_FrameBlackboardArena);
        FrameRecordState state(
            inputs, viewCtx, viewTargets, graph, viewCpuStart,
            bbArenaGuard.Active ? &m_FrameBlackboardArena : nullptr);
        if (!PrepareFrameRouteAndPolicies(state)) {
            return false;
        }
        if (!PlanFrameTransientIntermediates(state)) {
            return false;
        }
        if (!PrepareFrameSlotsAndSkinning(state)) {
            return false;
        }
        if (!BindFramePasses(state)) {
            return false;
        }
        BindPostProcessAndFeatures(state);
        return ExecuteAndFinalizeFrame(state);
    }


    void RHISceneRenderer::BindPostProcessAndFeatures(FrameRecordState& s) {
        const auto& [
            world, reflectionFrame, physicsScene,
            colorTarget, colorRTV, useMSAA, useToneMap, useFXAA,
            activeSampleCount, sceneTargetTexture, sceneTargetRTV, sceneDepthTexture,
            sceneDepthDSV, sceneTargetFormat, activePipeline,
            projZO, viewProjZO, unjitteredViewProjZO, giFrame, capabilities,
            clearMode, viewportPixelRect, requestRayTracing
        ] = s.inputs;
        ViewContext& viewCtx = s.viewCtx;
        const auto& viewTargets = s.viewTargets;
        RenderGraph& graph = s.graph;
        const auto& view = viewCtx.GetInput();
        const auto& camera = view.Camera;
        const auto& settings = view.Settings;
        const auto width = view.Width;
        const auto height = view.Height;
        const auto jitterX = view.Jitter.x;
        const auto jitterY = view.Jitter.y;
        const auto& capSession = m_CaptureCoordinator->GetCaptureSession();
        const auto& planarResolve = m_CaptureCoordinator->GetPlanarResolveState();
        const auto& backendPolicy = s.backendPolicy;
        const auto& captureActive = s.captureActive;
        const auto& reverseWinding = s.reverseWinding;
        const auto& allowCaptureTransparent = s.allowCaptureTransparent;
        const auto& allowCaptureParticlesAndOverlays = s.allowCaptureParticlesAndOverlays;
        const auto& useDecals = s.useDecals;
        const auto& useGTAO = s.useGTAO;
        const auto& useVisibilityBuffer = s.useVisibilityBuffer;
        const auto& useForwardDepthPrepass = s.useForwardDepthPrepass;
        const auto& needDecalZeroClear = s.needDecalZeroClear;
        const auto& useVSM = s.useVSM;
        const auto& useSurfaceNormalPrepass = s.useSurfaceNormalPrepass;
        const auto& useVelocity = s.useVelocity;
        const auto& visBinding = s.visBinding;
        const auto& useSSS = s.useSSS;
        const auto& useSSR = s.useSSR;
        const auto& useHiZVisual = s.useHiZVisual;
        const auto& visLevel = s.visLevel;
        const auto& usePlanarResolve = s.usePlanarResolve;
        const auto& useFog = s.useFog;
        const auto& useDDGI = s.useDDGI;
        const auto& useTAA = s.useTAA;
        const auto& useAutoExposure = s.useAutoExposure;
        const auto& useBloom = s.useBloom;
        const auto& resetAutoExposure = s.resetAutoExposure;
        const auto& copyVFXDepth = s.copyVFXDepth;
        const auto& sceneDepth = s.sceneDepth;
        const auto& output = s.output;
        const auto& hdr = s.hdr;
        const auto& fxaa = s.fxaa;
        const auto& baseSceneColorRes = s.baseSceneColorRes;
        const auto& baseSceneTargetTexture = s.baseSceneTargetTexture;
        const auto& baseSceneTargetRTV = s.baseSceneTargetRTV;
        const auto& sceneNormal = s.sceneNormal;
        const auto& opaqueColor = s.opaqueColor;
        const auto& opaqueDepth = s.opaqueDepth;
        const auto& sssInSlot = s.sssInSlot;
        const auto& sssOutSlot = s.sssOutSlot;
        const auto& sssDepthTex = s.sssDepthTex;
        const auto& sssDepthRes = s.sssDepthRes;
        const auto& sssDiffuseRes = s.sssDiffuseRes;
        const auto& sssControlRes = s.sssControlRes;
        const auto& sssCrispRes = s.sssCrispRes;
        const auto& sssTempRes = s.sssTempRes;
        const auto& sssNeedsColorCopy = s.sssNeedsColorCopy;
        const auto& sssNeedsDepthCopy = s.sssNeedsDepthCopy;
        const auto& ssrInSlot = s.ssrInSlot;
        const auto& ssrOutSlot = s.ssrOutSlot;
        const auto& ssrDepthTex = s.ssrDepthTex;
        const auto& ssrDepthRes = s.ssrDepthRes;
        const auto& ssrStorage = s.ssrStorage;
        const auto& hizResources = s.hizResources;
        const auto& ssrColorResources = s.ssrColorResources;
        const auto& reflectionEnvironment = s.reflectionEnvironment;
        const auto& reflectionResponse = s.reflectionResponse;
        const auto& ssrNeedsColorCopy = s.ssrNeedsColorCopy;
        const auto& ssrNeedsDepthCopy = s.ssrNeedsDepthCopy;
        const auto& ssrColorTargets = s.ssrColorTargets;
        const auto& planarInSlot = s.planarInSlot;
        const auto& planarOutSlot = s.planarOutSlot;
        const auto& planarDepthTex = s.planarDepthTex;
        const auto& planarDepthRes = s.planarDepthRes;
        const auto& planarColorResource = s.planarColorResource;
        const auto& planarNeedsColorCopy = s.planarNeedsColorCopy;
        const auto& planarNeedsDepthCopy = s.planarNeedsDepthCopy;
        const auto& fogInSlot = s.fogInSlot;
        const auto& fogOutSlot = s.fogOutSlot;
        const auto& fogDepthTex = s.fogDepthTex;
        const auto& fogDepthRes = s.fogDepthRes;
        const auto& fogScattering = s.fogScattering;
        const auto& fogIntegrated = s.fogIntegrated;
        const auto& fogHistoryInput = s.fogHistoryInput;
        const auto& fogHistoryOutput = s.fogHistoryOutput;
        const auto& fogHistoryRead = s.fogHistoryRead;
        const auto& fogHistoryWrite = s.fogHistoryWrite;
        const auto& fogNeedsColorCopy = s.fogNeedsColorCopy;
        const auto& fogNeedsDepthCopy = s.fogNeedsDepthCopy;
        const auto& activeFogConstants = s.activeFogConstants;
        const auto& fogResolved = s.fogResolved;
        const auto& ddgiOutput = s.ddgiOutput;
        const auto& ddgiDistanceOutput = s.ddgiDistanceOutput;
        const auto& refractionNeedsDepthCopy = s.refractionNeedsDepthCopy;
        const auto& hasVFXPre = s.hasVFXPre;
        const auto& hasVFXPost = s.hasVFXPost;
        const auto& vfxPreDepthTex = s.vfxPreDepthTex;
        const auto& vfxPreDepthRes = s.vfxPreDepthRes;
        const auto& vfxPreCopyDepth = s.vfxPreCopyDepth;
        const auto& vfxPostDepthTex = s.vfxPostDepthTex;
        const auto& vfxPostDepthRes = s.vfxPostDepthRes;
        const auto& vfxPostCopyDepth = s.vfxPostCopyDepth;
        const auto& reactiveTarget = s.reactiveTarget;
        const auto& reactiveTex = s.reactiveTex;
        const auto& useReactive = s.useReactive;
        const auto& temporalSelection = s.temporalSelection;
        const auto& bloomInputRes = s.bloomInputRes;
        const auto& bloomInputTex = s.bloomInputTex;
        const auto& bloomOutputRes = s.bloomOutputRes;
        const auto& bloomOutputTex = s.bloomOutputTex;
        const auto& bloomNeedsCopy = s.bloomNeedsCopy;
        const auto& bloomResources = s.bloomResources;
        const auto& bloomTargets = s.bloomTargets;
        const auto& aeInputRes = s.aeInputRes;
        const auto& aeInputTex = s.aeInputTex;
        const auto& aeNeedsCopy = s.aeNeedsCopy;
        const auto& taaInputRes = s.taaInputRes;
        const auto& taaInputTex = s.taaInputTex;
        const auto& taaDepthRes = s.taaDepthRes;
        const auto& taaDepthTex = s.taaDepthTex;
        const auto& taaNeedsSourceCopy = s.taaNeedsSourceCopy;
        const auto& taaNeedsDepthCopy = s.taaNeedsDepthCopy;
        const auto& taaCopyColorToScene = s.taaCopyColorToScene;
        const auto& taaHistoryRead = s.taaHistoryRead;
        const auto& taaHistoryWrite = s.taaHistoryWrite;
        const auto& taaHistoryDepth = s.taaHistoryDepth;
        const auto& historyRead = s.historyRead;
        const auto& historyWrite = s.historyWrite;
        const auto& historyDepth = s.historyDepth;
        const auto& velocityTarget = s.velocityTarget;
        const auto& velocityTex = s.velocityTex;
        const auto& motionDepth = s.motionDepth;
        const auto& motionPreviousDepth = s.motionPreviousDepth;
        const auto& toneMapInputRes = s.toneMapInputRes;
        const auto& toneMapInputTex = s.toneMapInputTex;
        const auto& captureOriented = s.captureOriented;
        const auto& captureCubemap = s.captureCubemap;
        auto& fs = s.fs;
        auto& blackboard = s.blackboard;
        auto& featureCtx = s.featureCtx;
        auto& passContext = s.passContext;

        m_SubsurfaceScatteringPass->SetFrameInputs({
            useSSS,
            {sssOutSlot.Res, sssInSlot.Res, sceneDepth, sssDepthRes, sceneNormal,
             sssDiffuseRes, sssControlRes, sssCrispRes, sssTempRes, sssNeedsColorCopy, sssNeedsDepthCopy},
            &settings, viewTargets, projZO, sssOutSlot.Native, sceneDepthTexture, sssOutSlot.RTV,
            sceneTargetFormat, width, height,
            sssInSlot.Tex, sssDepthTex, m_OpaqueSceneNormal,
            sssNeedsColorCopy, sssNeedsDepthCopy, m_SubsurfaceTempTarget
        });

        m_SSRPass->SetFrameInputs({
            useSSR, useHiZVisual, visLevel,
            {ssrOutSlot.Res, ssrInSlot.Res, sceneDepth, ssrDepthRes, sceneNormal, ssrStorage,
             hizResources, ssrColorResources, reflectionEnvironment, reflectionResponse,
             ssrNeedsColorCopy, ssrNeedsDepthCopy, !useSSR && ssrNeedsDepthCopy},
            {useHiZVisual && visLevel < hizResources.size() ? hizResources[visLevel] : output, ssrOutSlot.Res},
            &camera, &settings, viewTargets, projZO,
            ssrOutSlot.Native, sceneDepthTexture, ssrOutSlot.RTV, sceneTargetFormat,
            width, height, &fs.DispatchCount, m_HiZPass.get(),
            ssrInSlot.Tex, ssrDepthTex, m_OpaqueSceneNormal, m_ScreenStorageTarget,
            m_EnvironmentCoordinator.get(), std::nullopt,
            ssrNeedsColorCopy, ssrNeedsDepthCopy, !useSSR && ssrNeedsDepthCopy, ssrColorTargets
        });

        m_PlanarReflectionPass->SetFrameInputs({
            usePlanarResolve,
            {planarOutSlot.Res, planarInSlot.Res, sceneDepth, planarDepthRes, sceneNormal,
             reflectionEnvironment, reflectionResponse, planarColorResource, planarNeedsColorCopy, planarNeedsDepthCopy},
            &camera, &settings, planarResolve.Reflector, planarResolve.ReflectedViewProj, projZO, viewTargets,
            planarOutSlot.Native, sceneDepthTexture, planarOutSlot.RTV, sceneTargetFormat,
            width, height, planarNeedsColorCopy, planarNeedsDepthCopy,
            planarInSlot.Tex, planarDepthTex, m_OpaqueSceneNormal, &m_LastDrawCallCount
        });

        FroxelFogContract::FroxelShaderConstants fogRuntimeConstants = activeFogConstants;
        if (!(fogHistoryRead && viewCtx.GetFroxelHistory().Valid)) {
            fogRuntimeConstants.TemporalParams.x = 0.0f;
        }
        m_FroxelFogPass->SetFrameInputs({
            useFog,
            {fogOutSlot.Res, fogInSlot.Res, sceneDepth, fogDepthRes, fogScattering, fogIntegrated,
             output, output, false, false, fogHistoryInput, fogHistoryOutput,
             fogHistoryWrite != nullptr, fogHistoryRead != nullptr, fogNeedsColorCopy, fogNeedsDepthCopy},
            fogRuntimeConstants, viewTargets,
            (fogHistoryRead && viewCtx.GetFroxelHistory().Valid) ? fogHistoryRead : nullptr,
            fogHistoryWrite,
            fogOutSlot.Native, sceneDepthTexture, fogOutSlot.RTV, sceneTargetFormat,
            width, height, &fs.DispatchCount,
            fogInSlot.Tex, fogDepthTex,
            m_ForwardOpaquePass->GetLightBuffer().GetCBV(),
            m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
            m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
            nullptr, nullptr, &fs, fogNeedsColorCopy, fogNeedsDepthCopy
        });

        m_TransparentAndRefractionPass->SetFrameInputs({
            allowCaptureTransparent, &fs, m_ForwardOpaquePass.get(), m_DrawListBuilder.get(),
            baseSceneColorRes, sceneDepth, opaqueColor, opaqueDepth, fogIntegrated, fogResolved,
            ddgiOutput, ddgiDistanceOutput,
            baseSceneTargetTexture, baseSceneTargetRTV, sceneDepthTexture, sceneDepthDSV,
            m_OpaqueSceneColor, m_OpaqueSceneDepth, width, height, viewportPixelRect, refractionNeedsDepthCopy
        });

        const bool showPhysicsOverlay = settings.ShowPhysicsDebug ||
            (settings.DebugDraw.Enabled && settings.DebugDraw.ShowPhysicsDebug);
        const bool hasPhysicsDebug = m_PhysicsDebugRenderer && ((showPhysicsOverlay && physicsScene) || HasAnyDebugLines(world));
        const bool deferPhysicsDebugOverlay = hasPhysicsDebug && !view.IsDynamicResolutionScaled() && (useTAA || useAutoExposure || useBloom);

        if (m_VFXTranslucentPass) {
            m_VFXTranslucentPass->PreTransparentStage().SetFrameInputs({
                hasVFXPre, true, vfxPreCopyDepth, copyVFXDepth, useFog,
                activeSampleCount, width, height, viewportPixelRect, sceneTargetFormat, m_CurrentDepthFormat,
                baseSceneColorRes, sceneDepth, vfxPreDepthRes, fogIntegrated, fogResolved,
                ddgiOutput, ddgiDistanceOutput,
                baseSceneTargetRTV, sceneDepthDSV, sceneDepthTexture, vfxPreDepthTex,
                &fs, &m_LastDrawCallCount
            });
            m_VFXTranslucentPass->PostTransparentStage().SetFrameInputs({
                hasVFXPost, false, vfxPostCopyDepth, copyVFXDepth, useFog,
                activeSampleCount, width, height, viewportPixelRect, sceneTargetFormat, m_CurrentDepthFormat,
                baseSceneColorRes, sceneDepth, vfxPostDepthRes, fogIntegrated, fogResolved,
                ddgiOutput, ddgiDistanceOutput,
                baseSceneTargetRTV, sceneDepthDSV, sceneDepthTexture, vfxPostDepthTex,
                &fs, &m_LastDrawCallCount
            });
        }

        m_SkyboxAndResolvePass->ParticlesAndResolveStage().SetFrameInputs({
            allowCaptureParticlesAndOverlays || useMSAA,
            useMSAA, useToneMap, useFXAA,
            deferPhysicsDebugOverlay, hasPhysicsDebug,
            activeSampleCount, width, height, viewportPixelRect, sceneTargetFormat, m_CurrentDepthFormat,
            baseSceneColorRes, sceneDepth,
            useToneMap ? hdr : (useFXAA ? fxaa : output),
            baseSceneTargetRTV, sceneDepthDSV, colorTarget,
            m_MSAAColorTarget, m_IntermediateHDRTarget, m_IntermediateFXAATarget,
            physicsScene, m_ActiveViewOverrides, m_PhysicsDebugRenderer.get(),
            &fs, &m_LastDrawCallCount
        });

        m_GeometrySurfacePass->ReactiveMaskStage().SetFrameInputs({
            Passes::GeometrySurfaceMode::ReactiveMask, useReactive, "SurfaceNormal",
            sceneDepth, reactiveTarget, {}, {}, {}, reactiveTarget,
            false, &fs.DrawList, m_DrawListBuilder.get(),
            nullptr, nullptr, nullptr, nullptr, reactiveTex,
            sceneDepthDSV, m_CurrentDepthFormat, activeSampleCount, width, height,
            false, reverseWinding, settings.EnableParticles, m_VFXTranslucentPass.get(),
            viewProjZO, unjitteredViewProjZO, temporalSelection,
            &m_ForwardOpaquePass->GetDescriptorPool(), m_ForwardOpaquePass->GetDefaultDescriptorSet(),
            nullptr, nullptr, &m_LastDrawCallCount, &fs
        });

        const auto exposureHistogram = (useAutoExposure && m_PostProcessPass && m_PostProcessPass->GetAutoExposureHistogram().IsValid())
            ? graph.Import("ExposureHistogram", m_PostProcessPass->GetAutoExposureHistogram().GetNative()) : output;
        const auto exposureOutput = (useAutoExposure && viewTargets && viewTargets->GetExposure() && viewTargets->GetExposure()->IsValid())
            ? graph.Import("ExposureOutput", viewTargets->GetExposure()->GetNative(), !resetAutoExposure) : output;

        const auto outputExtent = view.OutputDisplayExtent();
        m_PostProcessPass->SetFrameInputs({
            {baseSceneColorRes, sceneDepth, output, hdr, fxaa,
             bloomInputRes, aeInputRes, exposureHistogram, exposureOutput,
             taaInputRes, taaDepthRes, velocityTarget, reactiveTarget, taaHistoryRead, taaHistoryWrite,
             taaHistoryDepth, motionDepth, bloomResources, useBloom, useAutoExposure, useTAA, useVelocity,
             useReactive, useToneMap, useFXAA && !useTAA, resetAutoExposure,
             true, aeNeedsCopy, bloomNeedsCopy, taaNeedsSourceCopy, taaNeedsDepthCopy, taaCopyColorToScene,
             bloomOutputRes, taaInputRes, taaDepthRes, toneMapInputRes},
            &settings, viewTargets, temporalSelection, viewProjZO, unjitteredViewProjZO,
            viewCtx.Temporal().GetPreviousUnjitteredViewProjection(),
            baseSceneTargetTexture, baseSceneTargetRTV, colorTarget, colorRTV,
            sceneTargetFormat, m_CurrentColorFormat, width, height, outputExtent.x, outputExtent.y,
            jitterX, jitterY, view.DeltaTime, resetAutoExposure,
            useBloom, useAutoExposure, useTAA, useVelocity, useReactive, useToneMap, useFXAA && !useTAA,
            historyRead, historyWrite, velocityTex, reactiveTex, historyDepth, motionPreviousDepth,
            m_OpaqueSceneColor, taaDepthTex, m_IntermediateHDRTarget, m_IntermediateFXAATarget,
            sceneDepthTexture, &fs.DispatchCount, &m_LastDrawCallCount, &fs,
            true, aeNeedsCopy, bloomNeedsCopy, taaNeedsSourceCopy, taaNeedsDepthCopy, taaCopyColorToScene,
            aeInputTex, bloomInputTex, bloomOutputTex, taaInputTex, taaDepthTex, toneMapInputTex, bloomTargets
        });

        m_SkyboxAndResolvePass->PhysicsDebugOverlayStage().SetFrameInputs({
            deferPhysicsDebugOverlay, width, height, viewportPixelRect, m_CurrentColorFormat, m_CurrentDepthFormat,
            output, sceneDepth, colorRTV, sceneDepthDSV,
            physicsScene, m_ActiveViewOverrides, m_PhysicsDebugRenderer.get(),
            &fs, &m_LastDrawCallCount
        });

        m_ReflectionCapturePass->SetFrameInputs({
            captureActive,
            {baseSceneColorRes, captureOriented, captureCubemap, capSession.FlipHorizontal},
            capSession.SourceFace, capSession.OrientedFace, capSession.CandidateCubemap.get(),
            capSession.FaceIndex, capSession.Resolution, capSession.FlipHorizontal,
            &fs.DispatchCount
        });

        Passes::ExportTimestampInputs exportTimestamps{};
        if (m_ActiveGPUTimestampSlot != static_cast<size_t>(-1)) {
            auto& tsSlot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
            exportTimestamps = { tsSlot.Pool, &tsSlot.Readback, &tsSlot.QueryCount, m_Device };
        }
        m_SkyboxAndResolvePass->ExportStage().SetFrameInputs({
            output, sceneDepth, captureCubemap, ddgiOutput, ddgiDistanceOutput,
            sceneDepthDSV != nullptr, captureActive, useDDGI, exportTimestamps
        });

        // Populate typed RenderFrameBlackboard domains and register IRenderPass objects via RenderFeatureRegistry.
        auto& bbVis = blackboard.Emplace<BlackboardVisibility>();
        bbVis.UseDecals = useDecals;
        bbVis.UseVisibilityBuffer = useVisibilityBuffer;
        bbVis.UseForwardDepthPrepass = useForwardDepthPrepass;
        bbVis.NeedDecalZeroClear = needDecalZeroClear;
        bbVis.UseSurfaceNormalPrepass = useSurfaceNormalPrepass;
        bbVis.EnableNaniteVisualize = (visBinding.VisualizeMode != NaniteVisualizeMode::None);

        auto& bbShadow = blackboard.Emplace<BlackboardShadow>();
        bbShadow.UseVSM = useVSM;

        auto& bbLighting = blackboard.Emplace<BlackboardLighting>();
        bbLighting.UseGTAO = useGTAO;

        auto& bbPost = blackboard.Emplace<BlackboardPostProcess>();
        bbPost.UseVelocity = useVelocity;

        auto& bbScene = blackboard.Emplace<BlackboardSceneBindings>();
        bbScene.VFXSimulationPass = m_VFXSimulationPass.get();
        bbScene.VFXViewPreparePass = m_VFXViewPreparePass.get();
        bbScene.VFXTranslucentPass = m_VFXTranslucentPass.get();
        bbScene.ForwardOpaquePass = m_ForwardOpaquePass.get();
        bbScene.ClusterLightCullPass = m_ClusterLightCullPass.get();
        bbScene.GeometrySurfacePass = m_GeometrySurfacePass.get();
        bbScene.GTAOPass = m_GTAOPass.get();
        bbScene.DDGIPass = m_DDGIPass.get();
        bbScene.ComputeSkinningArenaPtr = m_ComputeSkinningArena.get();
        bbScene.VisibilityBufferScenePass = m_VisibilityBufferScenePass.get();
        bbScene.DecalBufferPass = m_DecalBufferPass.get();
        bbScene.VSMRenderPass = m_VSMRenderPass.get();
        bbScene.VSMClusterCull = m_VSMClusterCull.get();
        bbScene.VSMShadowRaster = m_VSMShadowRaster.get();
        bbScene.SubsurfaceScatteringPass = m_SubsurfaceScatteringPass.get();
        bbScene.SSRPass = m_SSRPass.get();
        bbScene.PlanarReflectionPass = m_PlanarReflectionPass.get();
        bbScene.FroxelFogPass = m_FroxelFogPass.get();
        bbScene.TransparentAndRefractionPass = m_TransparentAndRefractionPass.get();
        bbScene.SkyboxAndResolvePass = m_SkyboxAndResolvePass.get();
        bbScene.PostProcessPass = m_PostProcessPass.get();
        bbScene.ReflectionCapturePass = m_ReflectionCapturePass.get();

        featureCtx = {};
        featureCtx.Renderer = this;
        featureCtx.View = &viewCtx;
        featureCtx.Graph = &graph;
        featureCtx.World = &world;
        featureCtx.Settings = &settings;
        featureCtx.Policy = &backendPolicy;
        featureCtx.Blackboard = &blackboard;

        m_FeatureRegistry.SetupAll(featureCtx);
        m_FeatureRegistry.RegisterAllPasses(featureCtx, m_PassScheduler);

        passContext = {};
        passContext.World = &world;
        passContext.Camera = &camera;
        passContext.Settings = &settings;
        passContext.View = &viewCtx;
        passContext.Graph = &graph;
        passContext.Commands = &Commands();
        passContext.Capabilities = capabilities;
        passContext.TimestampSink = nullptr;
        passContext.Blackboard = &blackboard;

    }

}
