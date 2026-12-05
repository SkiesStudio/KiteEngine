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

    namespace {
        uint64_t HashFroxelMedium(const FroxelFogContract::FroxelMediaState& media,
                                  const glm::mat4& projection) {
            uint64_t key = 1469598103934665603ull;
            const auto mix = [&](float value) {
                key = (key ^ std::bit_cast<uint32_t>(value)) * 1099511628211ull;
            };
            mix(media.FromWorldComponent ? 1.0f : 0.0f);
            mix(media.Density);
            mix(media.Intensity);
            mix(media.HeightFalloff);
            mix(media.ScatteringAsymmetry);
            mix(media.Albedo.x);
            mix(media.Albedo.y);
            mix(media.Albedo.z);
            mix(media.NearDistance);
            mix(media.MaxDistance);
            for (int column = 0; column < 4; ++column)
                for (int row = 0; row < 4; ++row)
                    mix(projection[column][row]);
            return key;
        }

    }

    bool RHISceneRenderer::PrepareFrameSlotsAndSkinning(FrameRecordState& s) {
        using Graph = RenderGraph;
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
        const auto& sceneColor = s.sceneColor;
        const auto& sceneDepth = s.sceneDepth;
        const auto& output = s.output;
        const auto& captureOriented = s.captureOriented;
        const auto& captureCubemap = s.captureCubemap;
        const auto& sceneNormal = s.sceneNormal;
        const auto& hdr = s.hdr;
        const auto& captureActive = s.captureActive;
        const auto& planarActive = s.planarActive;
        const auto& reverseWinding = s.reverseWinding;
        const auto& captureLinearHdr = s.captureLinearHdr;
        const auto& allowCaptureTransparent = s.allowCaptureTransparent;
        const auto& allowCaptureParticlesAndOverlays = s.allowCaptureParticlesAndOverlays;
        const auto& sceneDepthWrapper = s.sceneDepthWrapper;
        const auto& sceneDepthHasSRV = s.sceneDepthHasSRV;
        const auto& copyRefraction = s.copyRefraction;
        const auto& copyVFXDepth = s.copyVFXDepth;
        const auto& useDecals = s.useDecals;
        const auto& useGTAO = s.useGTAO;
        const auto& hiZLevelCount = s.hiZLevelCount;
        const auto& useSSR = s.useSSR;
        const auto& useHiZVisual = s.useHiZVisual;
        const auto& needHiZ = s.needHiZ;
        const auto& planarColorTex = s.planarColorTex;
        const auto& usePlanarResolve = s.usePlanarResolve;
        const auto& useSSS = s.useSSS;
        const auto& geometrySurfaceReady = s.geometrySurfaceReady;
        const auto& useReflectionMRTAtSetup = s.useReflectionMRTAtSetup;
        const auto& useBloom = s.useBloom;
        const auto& useAutoExposure = s.useAutoExposure;
        const auto& resetAutoExposure = s.resetAutoExposure;
        const auto& lightingFrame = s.lightingFrame;
        const auto& froxelMedia = s.froxelMedia;
        const auto& froxelScatteringTex = s.froxelScatteringTex;
        const auto& explicitVisRequested = s.explicitVisRequested;
        const auto& froxelIntegratedTex = s.froxelIntegratedTex;
        const auto& injectFogShadows = s.injectFogShadows;
        const auto& useFog = s.useFog;
        const auto& history0 = s.history0;
        const auto& history1 = s.history1;
        const auto& historyDepth = s.historyDepth;
        const auto& useTAA = s.useTAA;
        const auto& postOpaqueNeedsOwnDepth = s.postOpaqueNeedsOwnDepth;
        const auto& preTransparentSwaps = s.preTransparentSwaps;
        const auto& ssrColorTargets = s.ssrColorTargets;
        const auto& bloomTargets = s.bloomTargets;
        const auto& decalHashActiveThisFrame = s.decalHashActiveThisFrame;
        const auto& stage1GeomNormalTex = s.stage1GeomNormalTex;
        const auto& stage1LayerMaskTex = s.stage1LayerMaskTex;
        const auto& decalDBufferBaseColorTex = s.decalDBufferBaseColorTex;
        const auto& decalDBufferNormalTex = s.decalDBufferNormalTex;
        const auto& decalDBufferRoughMetalTex = s.decalDBufferRoughMetalTex;
        const auto& prevDecalCorrespondenceTex = s.prevDecalCorrespondenceTex;
        const auto& decalCorrespondenceTex = s.decalCorrespondenceTex;
        const auto& activeDecalIndices = s.activeDecalIndices;

        // Now resolve live RenderGraph imports and ping-pong routing against the bound targets
        const auto stage1GeomNormalRes = useDecals
            ? graph.Import("Stage1ReceiverGeomNormal", stage1GeomNormalTex->GetNative()) : output;
        const auto stage1LayerMaskRes = useDecals
            ? graph.Import("Stage1ReceiverLayerMask", stage1LayerMaskTex->GetNative()) : output;
        const auto decalDBufferBaseColorRes = useDecals
            ? graph.Import("DecalDBufferBaseColor", decalDBufferBaseColorTex->GetNative()) : output;
        const auto decalDBufferNormalRes = useDecals
            ? graph.Import("DecalDBufferNormal", decalDBufferNormalTex->GetNative()) : output;
        const auto decalDBufferRoughMetalRes = useDecals
            ? graph.Import("DecalDBufferRoughMetal", decalDBufferRoughMetalTex->GetNative()) : output;
        const auto decalCorrespondenceRes = decalHashActiveThisFrame
            ? graph.Import("DecalCorrespondenceHash", decalCorrespondenceTex->GetNative()) : output;
        const auto prevDecalCorrespondenceRes = (decalHashActiveThisFrame && prevDecalCorrespondenceTex)
            ? graph.Import("PrevDecalCorrespondenceHash", prevDecalCorrespondenceTex->GetNative(), true) : output;
        const auto fxaa = useFXAA && m_IntermediateFXAATarget ? graph.Import("FXAA", m_IntermediateFXAATarget->GetNative()) : output;
        const bool fxaaIsPrimary = !useMSAA && !useToneMap && useFXAA && m_IntermediateFXAATarget;
        const auto baseSceneColorRes = fxaaIsPrimary ? fxaa : (useMSAA || !useToneMap ? sceneColor : hdr);
        nri::Texture* baseSceneTargetTexture = fxaaIsPrimary ? m_IntermediateFXAATarget->GetNative() : sceneTargetTexture;
        nri::Descriptor* baseSceneTargetRTV = fxaaIsPrimary ? m_IntermediateFXAATarget->GetRTV() : sceneTargetRTV;

        const auto opaqueColor = (m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid())
            ? graph.Import("OpaqueColor", m_OpaqueSceneColor->GetNative()) : output;
        const auto opaqueDepth = (m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid())
            ? graph.Import("OpaqueDepth", m_OpaqueSceneDepth->GetNative()) : sceneDepth;
        const auto gtaoDepth = useGTAO ? opaqueDepth : sceneDepth;
        const auto gtaoStorage = useGTAO ? graph.Import("GTAOStorage", viewTargets->GetGTAO()->GetNative()) : output;
        const auto gtaoResolvedStorage = useGTAO ? graph.Import("GTAOResolvedStorage", viewTargets->GetGTAOResolved()->GetNative()) : output;
        const auto ssrStorage = useSSR ? graph.Import("SSRStorage", m_ScreenStorageTarget->GetNative()) : output;
        const auto reflectionEnvironment = useReflectionMRTAtSetup
            ? graph.Import("ReflectionEnvironment", viewTargets->Get(RHIViewTarget::ReflectionEnvironment)->GetNative()) : output;
        const auto reflectionResponse = useReflectionMRTAtSetup
            ? graph.Import("ReflectionResponse", viewTargets->Get(RHIViewTarget::ReflectionResponse)->GetNative()) : output;
        const auto sssDiffuseRes = useSSS ? graph.Import("SSSDiffuse", viewTargets->GetSubsurfaceDiffuse()->GetNative()) : output;
        const auto sssControlRes = useSSS ? graph.Import("SSSControl", viewTargets->GetSubsurfaceControl()->GetNative()) : output;
        const auto sssCrispRes = useSSS ? graph.Import("SSSCrisp", viewTargets->GetSubsurfaceCrisp()->GetNative()) : output;
        const auto sssTempRes = useSSS && m_SubsurfaceTempTarget ? graph.Import("SSSTemp", m_SubsurfaceTempTarget->GetNative()) : output;
        const auto planarColorResource = usePlanarResolve ? graph.Import("PlanarColor", planarColorTex->GetNative(), true) : output;

        std::vector<Graph::Resource> ssrColorResources;
        if (useSSR) {
            ssrColorResources.reserve(SSRRaymarchContract::ColorPyramidLevels);
            for (uint32_t level = 0; level < SSRRaymarchContract::ColorPyramidLevels; ++level) {
                auto* ssrColor = ssrColorTargets[level];
                if (!ssrColor || !ssrColor->IsValid()) return false;
                ssrColorResources.push_back(graph.Import("SSRColor" + std::to_string(level), ssrColor->GetNative()));
            }
        }
        std::vector<Graph::Resource> hizResources;
        if (needHiZ) {
            hizResources.reserve(hiZLevelCount);
            for (uint32_t level = 0; level < hiZLevelCount; ++level) {
                auto* hiz = viewTargets->GetHiZ(level);
                if (!hiz || !hiz->IsValid()) return false;
                hizResources.push_back(graph.Import("HiZ" + std::to_string(level), hiz->GetNative()));
            }
        }

        std::array<Graph::Resource, 6> bloomResources{};
        if (useBloom) {
            for (uint32_t level = 0; level < bloomResources.size(); ++level) {
                auto* bloom = bloomTargets[level];
                if (!bloom || !bloom->IsValid() || !bloom->GetSRV() || !bloom->GetUAV() || !bloom->GetRTV()) return false;
                bloomResources[level] = graph.Import("Bloom" + std::to_string(level), bloom->GetNative());
            }
        }

        auto* ddgiIrradTex = viewTargets ? viewTargets->GetDDGI() : nullptr;
        auto* ddgiDistTex = viewTargets ? viewTargets->GetDDGIDistance() : nullptr;
        nri::Pipeline* ddgiCapturePipeline = giFrame.UpdateScheduled ? GetOrCreateDDGICapturePipeline() : nullptr;
        const bool useDDGI = giFrame.UpdateScheduled && activeSampleCount == 1 && !captureActive && !planarActive &&
            m_DDGIPass && m_DDGIPass->IsInitialized() && ddgiCapturePipeline &&
            sceneDepthTexture && sceneDepthDSV && world.DDGIProbeGrid &&
            ddgiIrradTex && ddgiIrradTex->IsValid() && ddgiIrradTex->GetUAV() && ddgiIrradTex->GetSRV() &&
            ddgiDistTex && ddgiDistTex->IsValid() && ddgiDistTex->GetUAV() && ddgiDistTex->GetSRV() &&
            m_DDGIPass->EnsureScratchTargets();
        if (giFrame.UpdateScheduled && !useDDGI) {
            m_LastGIFrame.UpdateScheduled = false;
            m_LastGIFrame.IrradianceAvailable = false;
            m_LastGIFrame.VisibilityAvailable = false;
            m_LastGIFrame.SamplingEnabled = false;
            m_LastGIFrame.Status = GIFrameStatus::Fallback;
            m_LastGIFrame.Diagnostic = "ddgi_native_update_unavailable: IBL diffuse fallback";
            viewCtx.Diagnostics().AddFallback(m_LastGIFrame.Diagnostic);
        }
        const uint64_t ddgiStartMatGen = view.MaterialGeneration;
        uint64_t ddgiHash = 0;
        DDGIHistoryFrame prevDDGI{};
        if (useDDGI) {
            ddgiHash = DDGIContract::ComputeStateHash(world, settings);
            prevDDGI = viewCtx.GetDDGIHistory();
            if (prevDDGI.StateHash != ddgiHash || prevDDGI.ProbeCount != giFrame.ProbeCount) {
                prevDDGI = {};
            }
        }
        const bool ddgiResetSeed = useDDGI && !prevDDGI.Valid;
        const auto ddgiCaptureColorRes = useDDGI ? graph.Import("DDGICaptureColor", m_DDGIPass->GetCaptureColor().GetNative()) : output;
        const auto ddgiCaptureDepthRes = useDDGI ? graph.Import("DDGICaptureDepth", m_DDGIPass->GetCaptureDepth().GetNative()) : sceneDepth;
        const auto ddgiOutput = useDDGI ? graph.Import("DDGIOutput", ddgiIrradTex->GetNative(), !ddgiResetSeed) : output;
        const auto ddgiDistanceOutput = useDDGI ? graph.Import("DDGIDistanceOutput", ddgiDistTex->GetNative(), !ddgiResetSeed) : output;

        RHITexture* velocityTex = viewTargets ? viewTargets->GetVelocity() : nullptr;
        RHITexture* motionPreviousDepth = viewTargets ? viewTargets->Get(RHIViewTarget::MotionPreviousDepth) : nullptr;
        const bool useVelocity = (settings.EnableTAA || (viewTargets && viewTargets->GetDesc().EnableVelocity)) &&
            activeSampleCount == 1 && !captureActive && !planarActive && sceneDepthTexture && sceneDepthDSV &&
            geometrySurfaceReady &&
            velocityTex && velocityTex->IsValid() && velocityTex->GetRTV() && velocityTex->GetSRV() &&
            motionPreviousDepth && motionPreviousDepth->IsValid() &&
            motionPreviousDepth->GetRTV() && motionPreviousDepth->GetSRV();
        const auto velocityTarget = useVelocity ? graph.Import("Velocity", velocityTex->GetNative()) : output;
        const auto motionDepth = useVelocity ? graph.Import("MotionPreviousDepth", motionPreviousDepth->GetNative()) : output;

        RHITexture* reactiveTex = viewTargets ? viewTargets->GetReactive() : nullptr;
        const bool useReactive = (settings.EnableTAA || (viewTargets && viewTargets->GetDesc().EnableReactive)) &&
            activeSampleCount == 1 && !captureActive && !planarActive && sceneDepthTexture && sceneDepthDSV &&
            geometrySurfaceReady &&
            reactiveTex && reactiveTex->IsValid() && reactiveTex->GetRTV() && reactiveTex->GetSRV();
        const auto reactiveTarget = useReactive ? graph.Import("Reactive", reactiveTex->GetNative()) : output;

        if (settings.EnableTAA && !useTAA)
            viewCtx.Diagnostics().AddFallback("taa_disabled: single-sample depth and temporal targets required");
        s.temporalSelection = viewCtx.Temporal().Begin(useTAA ? 2 : 0, { jitterX, jitterY });
        auto& temporalSelection = s.temporalSelection;
        RHITexture* historyRead = (temporalSelection.ReadSlot == 0) ? history0 : history1;
        RHITexture* historyWrite = (temporalSelection.WriteSlot == 0) ? history0 : history1;
        const auto taaHistoryRead = useTAA ? graph.Import("TAAHistoryRead", historyRead->GetNative(), true) : output;
        const auto taaHistoryWrite = useTAA ? graph.Import("TAAHistoryWrite", historyWrite->GetNative()) : output;
        const auto taaHistoryDepth = useTAA ? graph.Import("TAAHistoryDepth", historyDepth->GetNative(), true) : output;

        if (settings.EnableVolumetricFog) {
            if (!froxelMedia.Valid && !froxelMedia.Diagnostic.empty()) {
                viewCtx.Diagnostics().AddFallback(froxelMedia.Diagnostic);
            } else if (!useFog && !captureActive && !planarActive) {
                viewCtx.Diagnostics().AddFallback("froxel_fog_unavailable:targets_or_gpu_resources");
            } else if (useFog && !froxelMedia.Diagnostic.empty()) {
                viewCtx.Diagnostics().AddFallback(froxelMedia.Diagnostic);
            }
            if (useFog && settings.EnableShadows && !injectFogShadows)
                viewCtx.Diagnostics().AddFallback("froxel_shadows_unavailable:unshadowed_lighting");
        }

        const auto previousFog = viewCtx.GetFroxelHistory();
        FroxelHistoryFrame nextFog;
        RHITexture* fogHistoryRead = nullptr;
        RHITexture* fogHistoryWrite = nullptr;
        const float historyWeight = std::isfinite(settings.FogTemporalWeight)
            ? std::clamp(settings.FogTemporalWeight, 0.0f, 0.9f) : 0.0f;
        if (useFog && historyWeight > 0.0f) {
            const auto ready = [froxelScatteringTex](const RHITexture* texture) {
                return texture && texture->IsValid() && texture->GetSRV() && texture->GetUAV() &&
                    texture->GetWidth() == froxelScatteringTex->GetWidth() &&
                    texture->GetHeight() == froxelScatteringTex->GetHeight() &&
                    texture->GetDepth() == froxelScatteringTex->GetDepth();
            };
            auto* fHist0 = viewTargets->GetFroxelHistory(0);
            auto* fHist1 = viewTargets->GetFroxelHistory(1);
            RHIBuffer* fogReprojectUniform = nullptr;
            if (m_FroxelFogPass && m_FroxelFogPass->HasReprojectionSupport() && ready(fHist0) && ready(fHist1)) {
                fogReprojectUniform = viewCtx.PreparePassUniform("FogReproject", sizeof(RHIVolumetricFogConstants));
            }
            if (fogReprojectUniform) {
                const auto mediumKey = HashFroxelMedium(froxelMedia, camera.GetProjectionMatrixZO());
                const bool reuse = previousFog.Valid && previousFog.MediumKey == mediumKey;
                const auto& viewMatrix = camera.GetViewMatrix();
                nextFog.ViewProjection = viewProjZO;
                nextFog.ViewDepthRow = -glm::vec4(viewMatrix[0][2], viewMatrix[1][2], viewMatrix[2][2], viewMatrix[3][2]);
                nextFog.MediumKey = mediumKey;
                nextFog.Slot = reuse ? (previousFog.Slot ^ 1u) : 0u;
                nextFog.Valid = true;
                if (reuse) fogHistoryRead = previousFog.Slot == 0 ? fHist0 : fHist1;
                fogHistoryWrite = nextFog.Slot == 0 ? fHist0 : fHist1;
            } else {
                viewCtx.Diagnostics().AddFallback("froxel_temporal_unavailable:history_or_gpu_resources");
            }
        }
        const auto fogHistoryInput = fogHistoryRead
            ? graph.Import("FogHistoryRead", fogHistoryRead->GetNative(), true) : output;
        const auto fogHistoryOutput = fogHistoryWrite
            ? graph.Import("FogHistoryWrite", fogHistoryWrite->GetNative()) : output;
        const auto fogScattering = useFog ? graph.Import("FogScattering", froxelScatteringTex->GetNative()) : output;
        const auto fogIntegrated = useFog ? graph.Import("FogIntegrated", froxelIntegratedTex->GetNative()) : output;
        RHITexture* resolvedFogMediaTex = useFog ? (fogHistoryWrite ? fogHistoryWrite : froxelScatteringTex) : nullptr;
        const auto fogResolved = useFog ? (fogHistoryWrite ? fogHistoryOutput : fogScattering) : output;
        const RHIVolumetricFogConstants activeFogConstants = useFog
            ? Passes::FroxelFogPass::BuildConstants(
                froxelMedia, camera, projZO, viewTargets.get(),
                previousFog, viewCtx.GetFroxelHistory().Valid && fogHistoryRead != nullptr,
                historyWeight, width, height)
            : RHIVolumetricFogConstants{};

        using ColorSlot = FrameRecordState::ColorSlot;
        RHITexture* slotATex = !useMSAA ? (useToneMap ? m_IntermediateHDRTarget : (fxaaIsPrimary ? m_IntermediateFXAATarget : nullptr)) : nullptr;
        const ColorSlot slotA{slotATex, baseSceneColorRes, baseSceneTargetTexture, baseSceneTargetRTV};
        const bool hasSlotB = m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid() && m_OpaqueSceneColor->GetRTV() && m_OpaqueSceneColor->GetSRV();
        const ColorSlot slotB{hasSlotB ? m_OpaqueSceneColor : nullptr,
                              hasSlotB ? opaqueColor : baseSceneColorRes,
                              hasSlotB ? m_OpaqueSceneColor->GetNative() : baseSceneTargetTexture,
                              hasSlotB ? m_OpaqueSceneColor->GetRTV() : baseSceneTargetRTV};
        const bool canPingPongPreTransp = !useMSAA && hasSlotB && slotA.Tex && slotA.Tex->IsValid() &&
            slotA.Tex->GetSRV() && slotA.Tex->GetRTV() &&
            slotA.Tex->GetFormat() == slotB.Tex->GetFormat() &&
            (useToneMap || (fxaaIsPrimary && !useBloom && !useTAA && !useAutoExposure));
        const bool forwardStartsInSlotB = !useMSAA && hasSlotB &&
            (canPingPongPreTransp ? (preTransparentSwaps % 2u == 1u) : (preTransparentSwaps >= 1u));

        ColorSlot curColor = forwardStartsInSlotB ? slotB : slotA;
        const ColorSlot forwardOutSlot = curColor;
        auto nextColorPass = [&](ColorSlot& outInput, ColorSlot& outDest, bool& outNeedsColorCopy) {
            if (curColor.Tex && curColor.Tex->IsValid() && curColor.Tex->GetSRV()) {
                outInput = curColor;
                outDest = (canPingPongPreTransp && curColor.Tex == slotA.Tex) ? slotB : slotA;
                outNeedsColorCopy = false;
                curColor = outDest;
            } else {
                outInput = slotB;
                outDest = slotA;
                outNeedsColorCopy = true;
                curColor = slotA;
            }
        };

        bool opaqueDepthCopied = false;
        auto nextDepthPass = [&](RHITexture*& outDepthTex, Graph::Resource& outDepthRes, bool& outNeedsDepthCopy) {
            if (!postOpaqueNeedsOwnDepth && sceneDepthHasSRV) {
                outDepthTex = sceneDepthWrapper;
                outDepthRes = sceneDepth;
                outNeedsDepthCopy = false;
            } else {
                outDepthTex = m_OpaqueSceneDepth;
                outDepthRes = opaqueDepth;
                outNeedsDepthCopy = !opaqueDepthCopied;
                opaqueDepthCopied = true;
            }
        };

        ColorSlot sssInSlot{}, sssOutSlot{};
        bool sssNeedsColorCopy = false, sssNeedsDepthCopy = false;
        RHITexture* sssDepthTex = m_OpaqueSceneDepth;
        Graph::Resource sssDepthRes = opaqueDepth;
        if (useSSS) {
            nextColorPass(sssInSlot, sssOutSlot, sssNeedsColorCopy);
            nextDepthPass(sssDepthTex, sssDepthRes, sssNeedsDepthCopy);
        }

        ColorSlot ssrInSlot{}, ssrOutSlot{};
        bool ssrNeedsColorCopy = false, ssrNeedsDepthCopy = false;
        RHITexture* ssrDepthTex = m_OpaqueSceneDepth;
        Graph::Resource ssrDepthRes = opaqueDepth;
        if (useSSR) {
            nextColorPass(ssrInSlot, ssrOutSlot, ssrNeedsColorCopy);
            nextDepthPass(ssrDepthTex, ssrDepthRes, ssrNeedsDepthCopy);
        } else if (useHiZVisual) {
            ssrOutSlot = curColor;
            nextDepthPass(ssrDepthTex, ssrDepthRes, ssrNeedsDepthCopy);
        }

        ColorSlot planarInSlot{}, planarOutSlot = curColor;
        bool planarNeedsColorCopy = false, planarNeedsDepthCopy = false;
        RHITexture* planarDepthTex = m_OpaqueSceneDepth;
        Graph::Resource planarDepthRes = opaqueDepth;
        if (usePlanarResolve) {
            planarOutSlot = curColor;
            if (useSSR) {
                planarInSlot = ssrInSlot;
                planarNeedsColorCopy = false;
            } else {
                planarInSlot = (curColor.Tex == slotA.Tex) ? slotB : slotA;
                planarNeedsColorCopy = true;
            }
            nextDepthPass(planarDepthTex, planarDepthRes, planarNeedsDepthCopy);
        }

        ColorSlot fogInSlot{}, fogOutSlot{};
        bool fogNeedsColorCopy = false, fogNeedsDepthCopy = false;
        RHITexture* fogDepthTex = m_OpaqueSceneDepth;
        Graph::Resource fogDepthRes = opaqueDepth;
        if (useFog) {
            nextColorPass(fogInSlot, fogOutSlot, fogNeedsColorCopy);
            nextDepthPass(fogDepthTex, fogDepthRes, fogNeedsDepthCopy);
        }

        bool refractionNeedsDepthCopy = false;
        if (copyRefraction) {
            refractionNeedsDepthCopy = !opaqueDepthCopied;
            opaqueDepthCopied = true;
        }

        const bool hasVFXPre = allowCaptureParticlesAndOverlays && settings.EnableParticles &&
            m_VFXTranslucentPass && world.VFX.HasPreTransparent();
        const bool hasVFXPost = allowCaptureParticlesAndOverlays && settings.EnableParticles &&
            m_VFXTranslucentPass && world.VFX.HasPostTransparent();
        RHITexture* vfxPreDepthTex = nullptr;
        Graph::Resource vfxPreDepthRes = sceneDepth;
        bool vfxPreCopyDepth = false;
        if (hasVFXPre && copyVFXDepth) {
            nextDepthPass(vfxPreDepthTex, vfxPreDepthRes, vfxPreCopyDepth);
        }
        RHITexture* vfxPostDepthTex = nullptr;
        Graph::Resource vfxPostDepthRes = sceneDepth;
        bool vfxPostCopyDepth = false;
        if (hasVFXPost && copyVFXDepth) {
            nextDepthPass(vfxPostDepthTex, vfxPostDepthRes, vfxPostCopyDepth);
        }

        // PostProcess passes start after Transparent/Particles (MSAA resolves into HDR/FXAA/Output)
        ColorSlot postCur = useMSAA
            ? (useToneMap
                   ? ColorSlot{m_IntermediateHDRTarget, hdr, m_IntermediateHDRTarget->GetNative(), m_IntermediateHDRTarget->GetRTV()}
                   : (useFXAA && m_IntermediateFXAATarget
                          ? ColorSlot{m_IntermediateFXAATarget, fxaa, m_IntermediateFXAATarget->GetNative(), m_IntermediateFXAATarget->GetRTV()}
                          : ColorSlot{nullptr, output, colorTarget, colorRTV}))
            : slotA;
        RHITexture* aeInputTex = useAutoExposure
            ? ((postCur.Tex && postCur.Tex->GetSRV()) ? postCur.Tex : m_OpaqueSceneColor) : nullptr;
        const Graph::Resource aeInputRes = useAutoExposure
            ? ((postCur.Tex && postCur.Tex->GetSRV()) ? postCur.Res : opaqueColor) : output;
        const bool aeNeedsCopy = useAutoExposure && !(postCur.Tex && postCur.Tex->GetSRV());

        const bool canBloomPingPong = useBloom && useToneMap && postCur.Tex && postCur.Tex->GetSRV() &&
            hasSlotB && slotB.Tex != postCur.Tex;
        RHITexture* bloomInputTex = useBloom ? (canBloomPingPong ? postCur.Tex : m_OpaqueSceneColor) : nullptr;
        const Graph::Resource bloomInputRes = useBloom ? (canBloomPingPong ? postCur.Res : opaqueColor) : output;
        RHITexture* bloomOutputTex = canBloomPingPong ? slotB.Tex : nullptr;
        const Graph::Resource bloomOutputRes = canBloomPingPong ? slotB.Res : baseSceneColorRes;
        const bool bloomNeedsCopy = useBloom && !canBloomPingPong;
        if (canBloomPingPong) postCur = slotB;

        const bool taaNeedsSourceCopy = useTAA && !(postCur.Tex && postCur.Tex->GetSRV());
        RHITexture* taaInputTex = useTAA ? (!taaNeedsSourceCopy ? postCur.Tex : m_OpaqueSceneColor) : nullptr;
        const Graph::Resource taaInputRes = useTAA ? (!taaNeedsSourceCopy ? postCur.Res : opaqueColor) : output;
        RHITexture* taaDepthTex = m_OpaqueSceneDepth;
        Graph::Resource taaDepthRes = opaqueDepth;
        bool taaNeedsDepthCopy = false;
        if (useTAA) nextDepthPass(taaDepthTex, taaDepthRes, taaNeedsDepthCopy);
        const bool taaCopyColorToScene = !useToneMap;
        if (useTAA && useToneMap) {
            postCur = { historyWrite, taaHistoryWrite, historyWrite->GetNative(), historyWrite->GetRTV() };
        }
        RHITexture* toneMapInputTex = useToneMap ? postCur.Tex : nullptr;
        const Graph::Resource toneMapInputRes = useToneMap ? postCur.Res : hdr;

        uint32_t fullResCopyCount = 0;
        if (useSSS) fullResCopyCount += (sssNeedsColorCopy ? 1u : 0u) + (sssNeedsDepthCopy ? 1u : 0u);
        if (useSSR) fullResCopyCount += (ssrNeedsColorCopy ? 1u : 0u) + (ssrNeedsDepthCopy ? 1u : 0u);
        else if (useHiZVisual) fullResCopyCount += (ssrNeedsDepthCopy ? 1u : 0u);
        if (usePlanarResolve) fullResCopyCount += (planarNeedsColorCopy ? 1u : 0u) + (planarNeedsDepthCopy ? 1u : 0u);
        if (useFog) fullResCopyCount += (fogNeedsColorCopy ? 1u : 0u) + (fogNeedsDepthCopy ? 1u : 0u);
        if (copyRefraction) fullResCopyCount += 1u + (refractionNeedsDepthCopy ? 1u : 0u);
        if (vfxPreCopyDepth || vfxPostCopyDepth) fullResCopyCount += 1u;
        if (useAutoExposure && aeNeedsCopy) fullResCopyCount += 1u;
        if (useBloom && bloomNeedsCopy) fullResCopyCount += 1u;
        if (useTAA) fullResCopyCount += (taaNeedsSourceCopy ? 1u : 0u) + (taaNeedsDepthCopy ? 1u : 0u) + (taaCopyColorToScene ? 1u : 0u) + 1u;
        if (!captureLinearHdr) m_LastFullResCopyCount = fullResCopyCount;

        Passes::SceneFrameState fs;
        fs.Lighting = lightingFrame;
        fs.SceneConstants.ViewProjection = viewProjZO;
        fs.SceneConstants.Projection = projZO;
        fs.World = &world;
        fs.Camera = &camera;
        fs.Settings = &settings;
        fs.Device = m_Device;
        fs.ViewCtx = &viewCtx;
        fs.ViewTargets = viewTargets;
        fs.MaterialTextures = &m_MaterialTextures;
        fs.ProgramCache = &m_CustomProgramCache;
        fs.DrawListBuilder = m_DrawListBuilder.get();
        fs.ForwardPass = m_ForwardOpaquePass.get();
        fs.SkyboxPass = m_SkyboxAndResolvePass.get();
        fs.ShadowsPass = m_ShadowPass.get();
        fs.EnvCoordinator = m_EnvironmentCoordinator.get();
        fs.VFXSimPass = m_VFXSimulationPass.get();
        fs.VFXViewPass = m_VFXViewPreparePass.get();
        fs.VFXPass = m_VFXTranslucentPass.get();
        fs.ActiveVFXViewKey = m_LastVFXViewKey;
        fs.LastGIFrame = &m_LastGIFrame;
        fs.TemporalSelection = &s.temporalSelection;
        fs.ViewOverrides = m_ActiveViewOverrides;
        fs.DDGIHash = ddgiHash;
        fs.DDGIStartMatGen = ddgiStartMatGen;
        fs.DDGIResetSeed = ddgiResetSeed;
        fs.CurrentGIFrame = giFrame;
        fs.DDGIPlanData.Active = useDDGI;
        fs.DDGIPlanData.ResetSeed = ddgiResetSeed;
        fs.OpaqueSceneColor = m_OpaqueSceneColor;
        fs.OpaqueSceneDepth = m_OpaqueSceneDepth;
        fs.FroxelIntegratedTex = froxelIntegratedTex;
        fs.ResolvedFogMediaTex = resolvedFogMediaTex;
        fs.DDGIIrradTex = ddgiIrradTex;
        fs.DDGIDistTex = ddgiDistTex;
        fs.ActiveForwardDDGICBV = useDDGI
            ? m_DDGIPass->GetConstantBuffer().GetCBV()
            : m_DDGIPass->GetDisabledConstantBuffer().GetCBV();
        fs.TransparentFogCBV = m_ForwardOpaquePass->GetDisabledFogConstantBuffer().GetCBV();
        fs.AdditiveFogCBV = m_ForwardOpaquePass->GetDisabledFogConstantBuffer().GetCBV();
        fs.TransparentFogSet = m_ForwardOpaquePass->GetForwardFogFallbackDescriptorSet();
        fs.ActiveFogConstants = activeFogConstants;
        m_CaptureCoordinator->FillCaptureFeedbackHandles(
            fs.FeedbackFilter.PlanarTargetColor,
            fs.FeedbackFilter.CaptureCandidateCubemap,
            fs.FeedbackFilter.DynamicCaptureTextures);
        fs.CaptureActive = captureActive;
        fs.PlanarActive = planarActive;
        fs.ReverseWinding = reverseWinding;
        fs.CaptureLinearHdr = captureLinearHdr;
        fs.AllowCaptureTransparent = allowCaptureTransparent;
        fs.CopyRefraction = copyRefraction;
        fs.UseSSR = useSSR;
        fs.UsePlanarResolve = usePlanarResolve;
        fs.UseSSS = useSSS;
        fs.UseFog = useFog;
        fs.UseGTAO = useGTAO;
        fs.UseDDGI = useDDGI;
        fs.UseTAA = useTAA;
        fs.UseDecals = useDecals;
        fs.ClearStage1Targets = false;
        fs.Stage1ReceiverGeomNormal = stage1GeomNormalTex;
        fs.Stage1ReceiverLayerMask = stage1LayerMaskTex;
        fs.Stage1ReceiverGeomNormalRes = stage1GeomNormalRes;
        fs.Stage1ReceiverLayerMaskRes = stage1LayerMaskRes;
        fs.DecalDBufferBaseColor = useDecals ? decalDBufferBaseColorTex : nullptr;
        fs.DecalDBufferNormal = useDecals ? decalDBufferNormalTex : nullptr;
        fs.DecalDBufferRoughMetal = useDecals ? decalDBufferRoughMetalTex : nullptr;
        fs.DecalDBufferBaseColorRes = useDecals ? decalDBufferBaseColorRes : UINT32_MAX;
        fs.DecalDBufferNormalRes = useDecals ? decalDBufferNormalRes : UINT32_MAX;
        fs.DecalDBufferRoughMetalRes = useDecals ? decalDBufferRoughMetalRes : UINT32_MAX;
        fs.SceneTargetFormat = sceneTargetFormat;
        fs.DepthFormat = m_CurrentDepthFormat;
        fs.SampleCount = activeSampleCount;
        fs.Width = width;
        fs.Height = height;
        fs.JitterX = jitterX;
        fs.JitterY = jitterY;
        fs.DrawCallCount = &m_LastDrawCallCount;
        fs.RenderedEntityCount = &m_LastRenderedEntityCount;
        fs.StreamedTransformBytes = &m_LastStreamedTransformBytes;
        fs.DispatchCount = 0;
        fs.Skinning.SkinAllocations.resize(world.Skins.size());
        fs.Skinning.MotionHistory.assign(world.Skins.size(), {});
        fs.Skinning.LODSelections.assign(world.Skins.size(), {});
        const LODSelectionPolicy frameLODPolicy = LODSelectionPolicy::FromSettings(settings);
        viewCtx.BeginLODSelectionFrame(frameLODPolicy, useTAA);
        for (size_t skinIdx = 0; skinIdx < world.Skins.size(); ++skinIdx) {
            const auto& skin = world.Skins[skinIdx];
            if (!skin.Visible || !skin.NativeView || !skin.NativeView->IsValid()) {
                continue;
            }
            if (skin.CurrPalette.empty()) {
                viewCtx.Diagnostics().AddFallback("SKIN_PALETTE_EMPTY: visible skinned mesh has empty bone palette");
                continue;
            }

            uint32_t requiredJointCount = static_cast<uint32_t>(skin.CurrPalette.size());
            if (!skin.LockSelectedLOD && skin.LODEntries.size() > 1u) {
                std::array<LODLevelMetrics, kMaxDiscreteLODLevels> skinMetrics{};
                const uint32_t levelCount = static_cast<uint32_t>(
                    std::min<size_t>(skin.LODEntries.size(), kMaxDiscreteLODLevels));
                uint64_t skinGeomGen = 0ull;
                for (uint32_t li = 0u; li < levelCount; ++li) {
                    const auto& e = skin.LODEntries[li];
                    skinMetrics[li] = {
                        (e.NativeView && e.NativeView->IsValid()) ? e.NativeView->GetIndexCount() : 0u,
                        e.RelativeError,
                        e.ObjectSpaceError
                    };
                    if (e.NativeView && e.NativeView->IsValid()) {
                        skinGeomGen ^= (static_cast<uint64_t>(e.NativeView->GetVertexHandle().Generation) << (li * 12u));
                    }
                }
                const glm::vec3 localMin = skin.NativeView->GetBoundingMin();
                const glm::vec3 localMax = skin.NativeView->GetBoundingMax();
                const glm::mat4 evalTransform = skin.HasValidBounds ? glm::mat4(1.0f) : skin.WorldTransform;
                const glm::vec3 evalMin = skin.HasValidBounds ? skin.WorldBoundsMin : localMin;
                const glm::vec3 evalMax = skin.HasValidBounds ? skin.WorldBoundsMax : localMax;
                const LODSelectionResult skinSel = viewCtx.EvaluateObjectLOD(
                    skin.EntityID, skin.StableUUID, evalMin, evalMax, evalTransform,
                    std::span<const LODLevelMetrics>(skinMetrics.data(), levelCount),
                    skinGeomGen, camera, projZO, width, height, view.DeltaTime);
                fs.Skinning.LODSelections[skinIdx] = skinSel;

                auto activeBonesFor = [&](uint32_t lod) -> uint32_t {
                    if (lod < skin.LODEntries.size() &&
                        skin.LODEntries[lod].CompactPrefixPalette &&
                        skin.LODEntries[lod].ActiveBoneCount > 0u) {
                        return std::min<uint32_t>(skin.LODEntries[lod].ActiveBoneCount,
                                                  static_cast<uint32_t>(skin.CurrPalette.size()));
                    }
                    return static_cast<uint32_t>(skin.CurrPalette.size());
                };
                requiredJointCount = activeBonesFor(skinSel.PrimaryLOD);
                if (skinSel.IsTransitioning && frameLODPolicy.EnableTemporalDither) {
                    requiredJointCount = std::max(requiredJointCount, activeBonesFor(skinSel.OutgoingLOD));
                }
                requiredJointCount = std::max(1u, std::min<uint32_t>(requiredJointCount, static_cast<uint32_t>(skin.CurrPalette.size())));
            } else {
                fs.Skinning.LODSelections[skinIdx].PrimaryLOD = skin.SelectedLOD;
                fs.Skinning.LODSelections[skinIdx].OutgoingLOD = skin.SelectedLOD;
                if (skin.CompactPrefixPalette && skin.ActiveBoneCount > 0u &&
                    skin.CurrPalette.size() < static_cast<size_t>(skin.ActiveBoneCount)) {
                    viewCtx.Diagnostics().AddFallback(
                        "SKIN_COMPACT_PALETTE_UNDERFLOW: compact prefix palette shorter than LOD ActiveBoneCount");
                    continue;
                }
            }
            static_assert(sizeof(RenderPackedBoneMatrix3x4) == sizeof(glm::vec4) * 3u);
            static_assert(std::is_standard_layout_v<RenderPackedBoneMatrix3x4>);
            const std::span<const glm::vec4> currRows(
                &skin.CurrPalette[0].Row0, static_cast<size_t>(requiredJointCount) * 3u);
            const TemporalSkinHistory* cachedPrev = (useTAA && temporalSelection.HistoryValid)
                ? viewCtx.FindPreviousSkinState(skin.EntityID, skin.StableUUID,
                                                skin.InstanceGeneration, skin.ContinuityEpoch,
                                                requiredJointCount, true)
                : nullptr;
            const bool useWorldPrevPalette = (!cachedPrev && skin.HasMotionHistory &&
                                              skin.PrevPalette.size() >= static_cast<size_t>(requiredJointCount));
            const std::span<const glm::vec4> prevRows = (cachedPrev && cachedPrev->Palette.size() >= requiredJointCount)
                ? std::span<const glm::vec4>(&cachedPrev->Palette[0].Row0, static_cast<size_t>(requiredJointCount) * 3u)
                : (useWorldPrevPalette
                    ? std::span<const glm::vec4>(&skin.PrevPalette[0].Row0, static_cast<size_t>(requiredJointCount) * 3u)
                    : std::span<const glm::vec4>{});
            const bool hasPrevHistory = !prevRows.empty();
            std::string skinDiag;
            const auto alloc = m_SkinningPalettePool.AppendActorPalette(
                currRows, prevRows,
                requiredJointCount,
                hasPrevHistory, &skinDiag);
            if (!alloc.Valid) {
                if (!skinDiag.empty()) {
                    viewCtx.Diagnostics().AddFallback(skinDiag);
                }
                continue;
            }
            fs.Skinning.SkinAllocations[skinIdx] = alloc;
            fs.Skinning.MotionHistory[skinIdx] = hasPrevHistory
                ? Passes::ResolvedSkinMotionHistory{
                    cachedPrev ? cachedPrev->WorldTransform : skin.PrevWorldTransform,
                    true }
                : Passes::ResolvedSkinMotionHistory{ glm::mat4(0.0f), false };
            fs.Skinning.HasActiveSkins = true;
        }
        if (fs.Skinning.HasActiveSkins) {
            const bool skinFlushOk = m_SkinningPalettePool.IsValid() && m_SkinningPalettePool.FlushToGPU();
            const bool skinBindOk = skinFlushOk && m_ForwardOpaquePass->UpdateActiveSkinningPalette(m_SkinningPalettePool.GetActivePaletteSRV());
            if (!skinBindOk) {
                viewCtx.Diagnostics().AddFallback("SKIN_PALETTE_UPLOAD_FAILED: skinning palette pool flush or descriptor update failed");
                fs.Skinning.SkinAllocations.clear();
                fs.Skinning.HasActiveSkins = false;
            } else {
                fs.Skinning.PaletteBuffer = m_SkinningPalettePool.GetActivePaletteBuffer();
                fs.Skinning.PaletteSRV = m_SkinningPalettePool.GetActivePaletteSRV();
                fs.Skinning.DrawConstantsBuffer = m_SkinningPalettePool.GetActiveDrawConstantsBuffer();
                fs.Skinning.DrawConstantsCBV = m_SkinningPalettePool.GetActiveDrawConstantsCBV();
                fs.Skinning.ForwardSkinningSet = m_ForwardOpaquePass->GetSkinningPaletteDescriptorSet();
                fs.Skinning.PoolSlotGeneration = m_SkinningPalettePool.GetActiveSlotGeneration();
            }
        } else if (m_SkinningPalettePool.IsValid()) {
            m_ForwardOpaquePass->UpdateActiveSkinningPalette(m_SkinningPalettePool.GetActivePaletteSRV());
        }

        s.computeSkinGuard.Arena = m_ComputeSkinningArena.get();
        s.computeSkinGuard.Submitted = false;

        if (fs.Skinning.HasActiveSkins && m_ComputeSkinningArena && m_ComputeSkinningArena->IsInitialized()) {
            std::vector<glm::mat4> prevWorlds(world.Skins.size(), glm::mat4(1.0f));
            std::vector<uint8_t> hasMotions(world.Skins.size(), 0u);
            for (size_t si = 0u; si < world.Skins.size() && si < fs.Skinning.MotionHistory.size(); ++si) {
                if (fs.Skinning.MotionHistory[si].Valid) {
                    prevWorlds[si] = fs.Skinning.MotionHistory[si].PrevWorldTransform;
                    hasMotions[si] = 1u;
                }
            }
            if (!m_ComputeSkinningArena->PrepareFrame(
                    world,
                    fs.Skinning.SkinAllocations,
                    fs.Skinning.PaletteSRV,
                    fs.Skinning.DrawConstantsCBV,
                    settings.SkeletalDeformedArenaBudgetMB,
                    fs.DeformedSkinSlice,
                    nullptr,
                    prevWorlds,
                    hasMotions)) {
                viewCtx.Diagnostics().AddFallback(
                    "COMPUTE_SKINNING_ARENA_PREP_FAILED: " + m_ComputeSkinningArena->GetDiagnostic());
                fs.DeformedSkinSlice = {};
            }
        }

        s.clusterCullGuard.Culler = m_ClusterLightCuller.get();
        s.clusterCullGuard.Prepared = false;
        s.clusterCullGuard.Stamped = false;
        auto& clusterCullGuard = s.clusterCullGuard;

        bool useClusteredLighting = settings.EnableClusteredLighting &&
                                    capabilities.Compute &&
                                    m_ClusterLightCuller &&
                                    m_ClusterLightCuller->IsValid() &&
                                    m_ClusterLightCullPass != nullptr;
        if (useClusteredLighting) {
            const uint32_t clusterW = viewportPixelRect.Width > 0u ? viewportPixelRect.Width : width;
            const uint32_t clusterH = viewportPixelRect.Height > 0u ? viewportPixelRect.Height : height;
            if (m_ClusterLightCuller->PrepareFromWorld(
                    world,
                    camera.GetViewMatrix(),
                    projZO,
                    clusterW,
                    clusterH,
                    camera.GetNearClip(),
                    camera.GetFarClip(),
                    true,
                    static_cast<float>(viewportPixelRect.X),
                    static_cast<float>(viewportPixelRect.Y),
                    m_TestClusterMaxPerClusterOverride,
                    m_TestClusterMaxTotalIndicesOverride)) {
                clusterCullGuard.Prepared = true;
            } else {
                useClusteredLighting = false;
                if (!m_ClusterLightCuller->GetDiagnostic().empty()) {
                    viewCtx.Diagnostics().AddFallback(m_ClusterLightCuller->GetDiagnostic());
                } else {
                    viewCtx.Diagnostics().AddFallback("CLUSTER_LIGHT_CULLER_PREPARE: falling back to disabled cluster buffers");
                }
            }
        }
        fs.ClusterCuller = (m_ClusterLightCuller && m_ClusterLightCuller->IsValid()) ? m_ClusterLightCuller.get() : nullptr;
        fs.UseClusteredLighting = useClusteredLighting;
        if (fs.ClusterCuller) {
            fs.ClusterHeaderSRV = useClusteredLighting ? fs.ClusterCuller->GetActiveHeaderSRV() : fs.ClusterCuller->GetDisabledHeaderSRV();
            fs.ClusterGridSRV = useClusteredLighting ? fs.ClusterCuller->GetActiveGridSRV() : fs.ClusterCuller->GetDisabledGridSRV();
            fs.ClusterIndicesSRV = useClusteredLighting ? fs.ClusterCuller->GetActiveIndicesSRV() : fs.ClusterCuller->GetDisabledIndicesSRV();
            fs.ClusterLightsSRV = useClusteredLighting ? fs.ClusterCuller->GetActiveLightsSRV() : fs.ClusterCuller->GetDisabledLightsSRV();
            if (!m_ForwardOpaquePass->UpdateActiveClusteredLights(
                    fs.ClusterHeaderSRV, fs.ClusterGridSRV, fs.ClusterIndicesSRV, fs.ClusterLightsSRV)) {
                useClusteredLighting = false;
                fs.UseClusteredLighting = false;
                clusterCullGuard.Prepared = false;
                fs.ClusterCuller->StampCompletion({});
                fs.ClusterHeaderSRV = fs.ClusterCuller->GetDisabledHeaderSRV();
                fs.ClusterGridSRV = fs.ClusterCuller->GetDisabledGridSRV();
                fs.ClusterIndicesSRV = fs.ClusterCuller->GetDisabledIndicesSRV();
                fs.ClusterLightsSRV = fs.ClusterCuller->GetDisabledLightsSRV();
                fs.ActiveClusteredLightSet = m_ForwardOpaquePass->GetClusteredLightFallbackDescriptorSet();
            } else {
                fs.ActiveClusteredLightSet = m_ForwardOpaquePass->GetClusteredLightDescriptorSet();
            }
            fs.ClusteredLightFallbackSet = m_ForwardOpaquePass->GetClusteredLightFallbackDescriptorSet();
        }

        m_PassScheduler.Clear();
        s.schedulerScope.Scheduler = &m_PassScheduler;

        GPUInstanceStreamSlice instanceSlice{};
        if (m_InstanceStream && m_InstanceStream->IsValid()) {
            instanceSlice = m_InstanceStream->BeginUploadSlice(
                world, m_GeometryArena.get(), &viewCtx, viewCtx.Commands(), &fs.DeformedSkinSlice);
            if (!instanceSlice.Valid && !instanceSlice.Diagnostic.empty()) {
                viewCtx.Diagnostics().AddFallback(instanceSlice.Diagnostic);
            }
        }
        fs.GeometryArena = m_GeometryArena.get();
        fs.InstanceStream = m_InstanceStream.get();
        fs.InstanceSlice = instanceSlice;
        s.instanceSliceGuard.Stream = m_InstanceStream.get();
        s.instanceSliceGuard.Slice = instanceSlice;
        s.instanceSliceGuard.Committed = false;

        bool worldHasAdmittedMeshlets = (fs.DeformedSkinSlice.ActiveSkinCount > 0u);
        if (!worldHasAdmittedMeshlets && m_GeometryArena && m_GeometryArena->IsValid() && fs.InstanceSlice.Valid) {
            for (const auto& geo : fs.InstanceSlice.WorldMeshArenaHandles) {
                if (geo.Valid &&
                    ((geo.HasMeshlets && geo.MeshletCount > 0u) ||
                     (geo.HasHierarchy && geo.HierarchyByteSize > 0ull))) {
                    worldHasAdmittedMeshlets = true;
                    break;
                }
            }
        }

        if (m_Device && !m_SimulateBindlessTierZeroForTest &&
            (settings.EnableBindlessMaterials ||
             settings.EnableVirtualShadowMaps ||
             explicitVisRequested ||
             (settings.GeometryRouteMode == GeometryVisibilityMode::Auto && worldHasAdmittedMeshlets))) {
            auto& bindlessReg = RHI::RHIBindlessRegistry::Get();
            if (!bindlessReg.IsInitialized() ||
                bindlessReg.GetMaterialHeapBuffer().GetHandle().Epoch != m_Device->GetEpoch()) {
                bindlessReg.InitWithDesc({});
            }
        }

        s.stage1GeomNormalRes = stage1GeomNormalRes;
        s.stage1LayerMaskRes = stage1LayerMaskRes;
        s.decalDBufferBaseColorRes = decalDBufferBaseColorRes;
        s.decalDBufferNormalRes = decalDBufferNormalRes;
        s.decalDBufferRoughMetalRes = decalDBufferRoughMetalRes;
        s.decalCorrespondenceRes = decalCorrespondenceRes;
        s.prevDecalCorrespondenceRes = prevDecalCorrespondenceRes;
        s.fxaa = fxaa;
        s.baseSceneColorRes = baseSceneColorRes;
        s.baseSceneTargetTexture = baseSceneTargetTexture;
        s.baseSceneTargetRTV = baseSceneTargetRTV;
        s.opaqueColor = opaqueColor;
        s.opaqueDepth = opaqueDepth;
        s.gtaoDepth = gtaoDepth;
        s.gtaoStorage = gtaoStorage;
        s.gtaoResolvedStorage = gtaoResolvedStorage;
        s.ssrStorage = ssrStorage;
        s.reflectionEnvironment = reflectionEnvironment;
        s.reflectionResponse = reflectionResponse;
        s.sssDiffuseRes = sssDiffuseRes;
        s.sssControlRes = sssControlRes;
        s.sssCrispRes = sssCrispRes;
        s.sssTempRes = sssTempRes;
        s.planarColorResource = planarColorResource;
        s.ssrColorResources = std::move(ssrColorResources);
        s.hizResources = std::move(hizResources);
        s.bloomResources = std::move(bloomResources);
        s.ddgiIrradTex = ddgiIrradTex;
        s.ddgiDistTex = ddgiDistTex;
        s.useDDGI = useDDGI;
        s.ddgiStartMatGen = ddgiStartMatGen;
        s.ddgiHash = ddgiHash;
        s.ddgiResetSeed = ddgiResetSeed;
        s.ddgiCaptureColorRes = ddgiCaptureColorRes;
        s.ddgiCaptureDepthRes = ddgiCaptureDepthRes;
        s.ddgiOutput = ddgiOutput;
        s.ddgiDistanceOutput = ddgiDistanceOutput;
        s.velocityTex = velocityTex;
        s.motionPreviousDepth = motionPreviousDepth;
        s.useVelocity = useVelocity;
        s.velocityTarget = velocityTarget;
        s.motionDepth = motionDepth;
        s.reactiveTex = reactiveTex;
        s.useReactive = useReactive;
        s.reactiveTarget = reactiveTarget;
        s.historyRead = historyRead;
        s.historyWrite = historyWrite;
        s.taaHistoryRead = taaHistoryRead;
        s.taaHistoryWrite = taaHistoryWrite;
        s.taaHistoryDepth = taaHistoryDepth;
        s.nextFog = std::move(nextFog);
        s.fogHistoryRead = fogHistoryRead;
        s.fogHistoryWrite = fogHistoryWrite;
        s.fogHistoryInput = fogHistoryInput;
        s.fogHistoryOutput = fogHistoryOutput;
        s.fogScattering = fogScattering;
        s.fogIntegrated = fogIntegrated;
        s.fogResolved = fogResolved;
        s.activeFogConstants = activeFogConstants;
        s.forwardOutSlot = forwardOutSlot;
        s.sssInSlot = sssInSlot;
        s.sssOutSlot = sssOutSlot;
        s.sssNeedsColorCopy = sssNeedsColorCopy;
        s.sssNeedsDepthCopy = sssNeedsDepthCopy;
        s.sssDepthTex = sssDepthTex;
        s.sssDepthRes = sssDepthRes;
        s.ssrInSlot = ssrInSlot;
        s.ssrOutSlot = ssrOutSlot;
        s.ssrNeedsColorCopy = ssrNeedsColorCopy;
        s.ssrNeedsDepthCopy = ssrNeedsDepthCopy;
        s.ssrDepthTex = ssrDepthTex;
        s.ssrDepthRes = ssrDepthRes;
        s.planarInSlot = planarInSlot;
        s.planarOutSlot = planarOutSlot;
        s.planarNeedsColorCopy = planarNeedsColorCopy;
        s.planarNeedsDepthCopy = planarNeedsDepthCopy;
        s.planarDepthTex = planarDepthTex;
        s.planarDepthRes = planarDepthRes;
        s.fogInSlot = fogInSlot;
        s.fogOutSlot = fogOutSlot;
        s.fogNeedsColorCopy = fogNeedsColorCopy;
        s.fogNeedsDepthCopy = fogNeedsDepthCopy;
        s.fogDepthTex = fogDepthTex;
        s.fogDepthRes = fogDepthRes;
        s.refractionNeedsDepthCopy = refractionNeedsDepthCopy;
        s.hasVFXPre = hasVFXPre;
        s.hasVFXPost = hasVFXPost;
        s.vfxPreDepthTex = vfxPreDepthTex;
        s.vfxPreDepthRes = vfxPreDepthRes;
        s.vfxPreCopyDepth = vfxPreCopyDepth;
        s.vfxPostDepthTex = vfxPostDepthTex;
        s.vfxPostDepthRes = vfxPostDepthRes;
        s.vfxPostCopyDepth = vfxPostCopyDepth;
        s.aeInputTex = aeInputTex;
        s.aeInputRes = aeInputRes;
        s.aeNeedsCopy = aeNeedsCopy;
        s.bloomInputTex = bloomInputTex;
        s.bloomInputRes = bloomInputRes;
        s.bloomOutputTex = bloomOutputTex;
        s.bloomOutputRes = bloomOutputRes;
        s.bloomNeedsCopy = bloomNeedsCopy;
        s.taaNeedsSourceCopy = taaNeedsSourceCopy;
        s.taaNeedsDepthCopy = taaNeedsDepthCopy;
        s.taaCopyColorToScene = taaCopyColorToScene;
        s.taaInputTex = taaInputTex;
        s.taaInputRes = taaInputRes;
        s.taaDepthTex = taaDepthTex;
        s.taaDepthRes = taaDepthRes;
        s.toneMapInputTex = toneMapInputTex;
        s.toneMapInputRes = toneMapInputRes;
        s.fs = std::move(fs);
        s.useClusteredLighting = useClusteredLighting;
        s.instanceSlice = instanceSlice;
        s.worldHasAdmittedMeshlets = worldHasAdmittedMeshlets;
        return true;
    }

}
