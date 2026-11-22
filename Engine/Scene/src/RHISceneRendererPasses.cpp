#include "RHISceneRendererPasses.hpp"
#include "Passes/GTAOPass.hpp"
#include "Passes/HiZGenerationPass.hpp"
#include "Passes/ScreenSpaceReflectionPass.hpp"
#include "Passes/PlanarReflectionPass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/ReflectionCapturePass.hpp"
#include "Passes/DDGIPass.hpp"
#include "Passes/SubsurfaceScatteringPass.hpp"
#include "Passes/ShadowPass.hpp"
#include "Passes/SceneDrawListBuilder.hpp"
#include "Passes/GeometrySurfacePass.hpp"
#include <Axle/Path.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/SceneLighting.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/ShaderSurface.hpp>
#include <Axle/MaterialSurfaceShader.hpp>
#include <Axle/RHIParticleRenderer.hpp>
#include <Axle/RHIPhysicsDebugRenderer.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/RenderParticleData.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace Axle {
    using namespace RHI;
    static_assert(MaxLightingPointLights==MAX_POINT_LIGHTS && MaxLightingSpotLights==MAX_SPOT_LIGHTS);
    static_assert(MaxLightingRectLights==sizeof(RHIMultiLightBufferData{}.RectLights)/sizeof(RHIGPURectLight));

    static uint64_t HashFroxelMedium(const FroxelFogContract::FroxelMediaState& media,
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
        // The unjittered projection catches lens and projection changes while allowing camera motion.
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 4; ++row)
                mix(projection[column][row]);
        return key;
    }

    bool RHISceneRenderer::RecordFramePasses(const FramePassInputs& inputs) {
        const auto& [
            world, reflectionFrame, physicsScene,
            colorTarget, colorRTV, useMSAA, useToneMap, useFXAA,
            activeSampleCount, sceneTargetTexture, sceneTargetRTV, sceneDepthTexture,
            sceneDepthDSV, sceneTargetFormat, activePipeline,
            projZO, viewProjZO, unjitteredViewProjZO, giFrame, capabilities
        ] = inputs;
        // The ViewContext has observed the final target generation and jitter
        // before this call. Every scheduled pass reads that same view snapshot.
        ViewContext& viewCtx = ActiveViewContext();
        if (!viewCtx.IsFrameActive()) {
            AXLE_CORE_ERROR("Cannot record view passes without an active ViewContext frame");
            return false;
        }
        const auto& view = viewCtx.GetInput();
        const auto viewTargets = viewCtx.GetTargets();
        if (!viewTargets || !viewTargets->IsValid()) {
            AXLE_CORE_ERROR("Cannot record view passes without valid ViewContext targets");
            return false;
        }
        const auto& camera = view.Camera;
        const auto& settings = view.Settings;
        const auto width = view.Width;
        const auto height = view.Height;
        const auto jitterX = view.Jitter.x;
        const auto jitterY = view.Jitter.y;
        uint32_t dispatchCount = 0;
        // Declare the actual sequential passes before recording. Attachments
        // start undefined for this view; only an explicit CLEAR/write defines
        // their contents. Imported targets retain their external owners.
        using Graph = RenderGraph;
        using Access = Graph::Access;
        using Load = Graph::Load;
        using Layout = RHIResourceLayout;
        Graph graph;
        const auto sceneColor = graph.Import("SceneColor", sceneTargetTexture);
        const auto sceneDepth = graph.Import("SceneDepth", sceneDepthTexture);
        const auto output = graph.Import("Output", colorTarget);
        const bool captureActive = m_CaptureSession.Active &&
            m_CaptureSession.CandidateCubemap && m_CaptureSession.CandidateCubemap->IsValid() &&
            m_CaptureSession.SourceFace && m_CaptureSession.SourceFace->IsValid();
        const bool planarActive = m_PlanarSession.Active &&
            m_PlanarSession.TargetColor && m_PlanarSession.TargetColor->IsValid();
        const bool reverseWinding = m_PlanarSession.Active && m_PlanarSession.ReverseWinding;
        const bool captureLinearHdr = captureActive || planarActive;
        const bool allowCaptureTransparent = (!captureActive || m_CaptureSession.IncludeTransparent) &&
                                             (!planarActive || m_PlanarSession.IncludeTransparent);
        const bool allowCaptureParticlesAndOverlays =
            (!captureActive || m_CaptureSession.IncludeParticles || m_CaptureSession.IncludeEditorOverlays) &&
            (!planarActive || m_PlanarSession.IncludeParticles || m_PlanarSession.IncludeEditorOverlays);
        const auto captureOriented = captureActive && m_CaptureSession.FlipHorizontal &&
            m_CaptureSession.OrientedFace && m_CaptureSession.OrientedFace->IsValid()
            ? graph.Import("CaptureOriented", m_CaptureSession.OrientedFace->GetNative()) : output;
        const auto captureCubemap = captureActive
            ? graph.Import("CaptureCubemap", m_CaptureSession.CandidateCubemap->GetNative(), true) : output;
        const auto sceneNormal = m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid()
            ? graph.Import("SceneNormal", m_OpaqueSceneNormal->GetNative()) : output;
        const auto hdr = useToneMap ? graph.Import("HDR", m_IntermediateHDRTarget->GetNative()) : output;
        const auto fxaa = useFXAA ? graph.Import("FXAA", m_IntermediateFXAATarget->GetNative()) : output;
        const bool copyRefraction = allowCaptureTransparent && activeSampleCount == 1 && sceneDepthDSV && sceneDepthTexture &&
            std::any_of(world.Meshes.begin(), world.Meshes.end(), [](const auto& mesh) {
                const auto& material = mesh.Material.RHIMaterialAsset;
                return mesh.NativeView && mesh.NativeView->IsValid() && material &&
                    material->GetSurfaceType() == SurfaceType::Transparent && material->GetDesc().RefractionEnabled;
            });
        const bool copyParticleDepth = allowCaptureParticlesAndOverlays && settings.EnableParticles && m_ParticleRenderer &&
            std::any_of(world.Particles.begin(), world.Particles.end(), [](const auto& particle) {
                return particle && particle->Config.SoftnessDistance > 0.0f;
            }) && activeSampleCount == 1 && sceneDepthDSV && sceneDepthTexture;
        const auto opaqueColor = copyRefraction ? graph.Import("OpaqueColor", m_OpaqueSceneColor->GetNative()) : output;
        const auto opaqueDepth = copyRefraction ? graph.Import("OpaqueDepth", m_OpaqueSceneDepth->GetNative()) : sceneDepth;
        const auto particleDepthImage = copyParticleDepth ? graph.Import("ParticleDepth", m_ParticleSceneDepth->GetNative()) : sceneDepth;
        const bool useGTAO = (settings.EnableGTAO || settings.EnableContactShadows) && activeSampleCount == 1 && sceneDepthTexture && sceneDepthDSV &&
            m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid() &&
            m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid() && m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid() &&
            m_GTAOPass && m_GTAOPass->IsInitialized() &&
            viewTargets->GetGTAO() && viewTargets->GetGTAO()->IsValid() && viewTargets->GetGTAO()->GetUAV() != nullptr &&
            viewTargets->GetGTAOResolved() && viewTargets->GetGTAOResolved()->IsValid() && viewTargets->GetGTAOResolved()->GetUAV() != nullptr;
        const auto gtaoDepth = useGTAO ? graph.Import("GTAODepth", m_OpaqueSceneDepth->GetNative()) : sceneDepth;
        const auto gtaoStorage = useGTAO ? graph.Import("GTAOStorage", viewTargets->GetGTAO()->GetNative()) : output;
        const auto gtaoResolvedStorage = useGTAO ? graph.Import("GTAOResolvedStorage", viewTargets->GetGTAOResolved()->GetNative()) : output;

        const uint32_t hiZLevelCount = viewTargets->GetHiZLevelCount();
        bool useSSR = settings.EnableSSR && activeSampleCount == 1 && sceneDepthTexture && sceneDepthDSV &&
            m_SSRPass && m_SSRPass->IsInitialized() && m_HiZPass && m_HiZPass->IsInitialized() &&
            m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid() &&
            m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid() &&
            m_ScreenStorageTarget && m_ScreenStorageTarget->IsValid() && m_ScreenStorageTarget->GetUAV() != nullptr &&
            hiZLevelCount >= RHIViewTargets::MinSSRHiZLevels &&
            viewTargets->Get(RHIViewTarget::ReflectionEnvironment) && viewTargets->Get(RHIViewTarget::ReflectionResponse);
        if (useSSR) {
            for (uint32_t level = 0; level < SSRRaymarchContract::ColorPyramidLevels; ++level) {
                auto* ssrColor = viewTargets->GetSSRColor(level);
                if (!ssrColor || !ssrColor->IsValid()) {
                    useSSR = false;
                    break;
                }
            }
        }
        const bool useHiZVisual = settings.HiZVisualizationLevel >= 0 && activeSampleCount == 1 && sceneDepthTexture && sceneDepthDSV &&
            m_HiZPass && m_HiZPass->IsInitialized() &&
            m_HiZPass->IsVisualizeReady(sceneTargetFormat) &&
            m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid() && hiZLevelCount > 0;
        const bool needHiZ = useSSR || useHiZVisual;
        const uint32_t visLevel = useHiZVisual
            ? std::clamp<uint32_t>(static_cast<uint32_t>(settings.HiZVisualizationLevel), 0u, hiZLevelCount - 1u)
            : 0u;
        if (settings.HiZVisualizationLevel >= 0 && !useHiZVisual) {
            viewCtx.Diagnostics().AddFallback("hiz_visualization_unavailable: single-sample depth and Hi-Z targets required");
        } else if (useHiZVisual && static_cast<uint32_t>(settings.HiZVisualizationLevel) >= viewTargets->GetHiZUsefulLevelCount()) {
            viewCtx.Diagnostics().AddFallback("hiz_visualization_clamped_or_tail: requested level exceeds useful pyramid depth");
        }
        RHI::RHITexture* planarColorTex = (settings.EnablePlanarReflections && !captureActive && !planarActive && viewTargets)
            ? viewTargets->GetPlanarColor() : nullptr;
        bool usePlanarResolve = settings.EnablePlanarReflections && !captureActive && !planarActive &&
            activeSampleCount == 1 && sceneDepthTexture && sceneDepthDSV &&
            m_PlanarReflectionPass && m_PlanarReflectionPass->IsInitialized() &&
            m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid() &&
            m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid() &&
            m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid() &&
            viewTargets->Get(RHIViewTarget::ReflectionEnvironment) &&
            viewTargets->Get(RHIViewTarget::ReflectionResponse) &&
            planarColorTex && planarColorTex->IsValid() &&
            m_PlanarViewCache->Resolve.ValidForResolve &&
            m_PlanarViewCache->Resolve.PublishedColorHandle == planarColorTex->GetHandle();
        if (settings.EnablePlanarReflections && !captureActive && !planarActive && activeSampleCount > 1) {
            viewCtx.Diagnostics().AddFallback("planar_reflection_unavailable: single-sample depth, normal, and reflection terms required");
        }
        const bool useReflectionMRTAtSetup = useSSR || usePlanarResolve;
        const bool wantsSSS = !captureActive && !planarActive &&
            Passes::SubsurfaceScatteringPass::SceneRequiresSubsurfacePass(world, settings, activeSampleCount);
        auto* sssCompositePipeline = wantsSSS && m_SubsurfaceScatteringPass && m_SubsurfaceScatteringPass->IsInitialized()
            ? m_SubsurfaceScatteringPass->GetOrCreateCompositePipeline(sceneTargetFormat) : nullptr;
        bool useSSS = wantsSSS && sceneDepthTexture && sceneDepthDSV &&
            sssCompositePipeline != nullptr &&
            m_SSSPixelShader.IsValid() && m_ReflectionSSSPixelShader.IsValid() &&
            m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid() &&
            m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid() &&
            m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid() &&
            viewTargets->GetSubsurfaceDiffuse() && viewTargets->GetSubsurfaceDiffuse()->IsValid() &&
            viewTargets->GetSubsurfaceControl() && viewTargets->GetSubsurfaceControl()->IsValid() &&
            viewTargets->GetSubsurfaceCrisp() && viewTargets->GetSubsurfaceCrisp()->IsValid() &&
            viewTargets->GetSubsurfaceTemp() && viewTargets->GetSubsurfaceTemp()->IsValid();
        if (wantsSSS && !useSSS) {
            viewCtx.Diagnostics().AddFallback("sss_targets_unavailable: single-sample depth, normal, and subsurface targets required");
        }
        const bool geometrySurfaceReady = m_GeometrySurfacePass && m_GeometrySurfacePass->IsInitialized();
        bool useSurfaceNormal = (useGTAO || useReflectionMRTAtSetup || useSSS) && m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid() && geometrySurfaceReady;
        const char* normalPassName = useGTAO ? "SurfaceNormalPrepass" : "SurfaceNormal";
        const auto ssrInput = useReflectionMRTAtSetup ? graph.Import("SSRInput", m_OpaqueSceneColor->GetNative()) : output;
        const auto ssrDepth = (needHiZ || usePlanarResolve) ? graph.Import("SSRDepth", m_OpaqueSceneDepth->GetNative()) : sceneDepth;
        const auto ssrStorage = useSSR ? graph.Import("SSRStorage", m_ScreenStorageTarget->GetNative()) : output;
        const auto reflectionEnvironment = useReflectionMRTAtSetup ? graph.Import("ReflectionEnvironment", viewTargets->Get(RHIViewTarget::ReflectionEnvironment)->GetNative()) : output;
        const auto reflectionResponse = useReflectionMRTAtSetup ? graph.Import("ReflectionResponse", viewTargets->Get(RHIViewTarget::ReflectionResponse)->GetNative()) : output;
        const auto sssInput = useSSS ? graph.Import("SSSInput", m_OpaqueSceneColor->GetNative()) : output;
        const auto sssDepth = useSSS ? graph.Import("SSSDepth", m_OpaqueSceneDepth->GetNative()) : sceneDepth;
        const auto sssDiffuseRes = useSSS ? graph.Import("SSSDiffuse", viewTargets->GetSubsurfaceDiffuse()->GetNative()) : output;
        const auto sssControlRes = useSSS ? graph.Import("SSSControl", viewTargets->GetSubsurfaceControl()->GetNative()) : output;
        const auto sssCrispRes = useSSS ? graph.Import("SSSCrisp", viewTargets->GetSubsurfaceCrisp()->GetNative()) : output;
        const auto sssTempRes = useSSS ? graph.Import("SSSTemp", viewTargets->GetSubsurfaceTemp()->GetNative()) : output;
        const auto planarColorResource = usePlanarResolve ? graph.Import("PlanarColor", planarColorTex->GetNative(), true) : output;
        std::vector<Graph::Resource> ssrColorResources;
        if (useSSR) {
            ssrColorResources.reserve(SSRRaymarchContract::ColorPyramidLevels);
            for (uint32_t level = 0; level < SSRRaymarchContract::ColorPyramidLevels; ++level) {
                auto* ssrColor = viewTargets->GetSSRColor(level);
                if (!ssrColor || !ssrColor->IsValid()) { return false; }
                ssrColorResources.push_back(graph.Import("SSRColor" + std::to_string(level), ssrColor->GetNative()));
            }
        }
        std::vector<Graph::Resource> hizResources;
        if (needHiZ) {
            hizResources.reserve(hiZLevelCount);
            for (uint32_t level = 0; level < hiZLevelCount; ++level) {
                auto* hiz = viewTargets->GetHiZ(level);
                if (!hiz || !hiz->IsValid()) { return false; }
                hizResources.push_back(graph.Import("HiZ" + std::to_string(level), hiz->GetNative()));
            }
        }

        const bool useBloom = settings.EnableBloom && activeSampleCount == 1 &&
            m_PostProcessPass && m_PostProcessPass->IsBloomReady() &&
            m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid() && m_OpaqueSceneColor->GetSRV();
        const auto bloomInput = useBloom ? graph.Import("BloomInput", m_OpaqueSceneColor->GetNative()) : output;
        std::array<Graph::Resource, 6> bloomResources{};
        if (useBloom) {
            for (uint32_t level = 0; level < bloomResources.size(); ++level) {
                auto* bloom = viewTargets->GetBloom(level);
                if (!bloom || !bloom->IsValid() || !bloom->GetSRV() || !bloom->GetUAV() || !bloom->GetRTV()) { return false; }
                bloomResources[level] = graph.Import("Bloom" + std::to_string(level), bloom->GetNative());
            }
        }
        const bool useAutoExposure = settings.EnableAutoExposure && activeSampleCount == 1 &&
            m_PostProcessPass && m_PostProcessPass->IsAutoExposureReady() &&
            (useToneMap ? (m_IntermediateHDRTarget && m_IntermediateHDRTarget->IsValid())
                        : (m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid())) &&
            viewTargets->GetExposure() && viewTargets->GetExposure()->IsValid() &&
            viewTargets->GetExposure()->GetUAV() && viewTargets->GetExposure()->GetSRV();
        const ExposureHistoryFrame prevExposureHistory = viewCtx.GetExposureHistory();
        const bool resetAutoExposure = useAutoExposure && (!prevExposureHistory.Valid || !prevExposureHistory.AutoExposureEnabled);
        auto* ddgiIrradTex = viewTargets ? viewTargets->GetDDGI() : nullptr;
        auto* ddgiDistTex = viewTargets ? viewTargets->GetDDGIDistance() : nullptr;
        nri::Pipeline* ddgiCapturePipeline = giFrame.UpdateScheduled ? GetOrCreateDDGICapturePipeline() : nullptr;
        bool useDDGI = giFrame.UpdateScheduled && activeSampleCount == 1 && !captureActive && !planarActive &&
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
            if (prevDDGI.StateHash != ddgiHash || prevDDGI.ProbeCount != giFrame.ProbeCount)
                prevDDGI = {};
        }
        const bool ddgiResetSeed = useDDGI && !prevDDGI.Valid;
        const auto ddgiCaptureColorRes = useDDGI ? graph.Import("DDGICaptureColor", m_DDGIPass->GetCaptureColor().GetNative()) : output;
        const auto ddgiCaptureDepthRes = useDDGI ? graph.Import("DDGICaptureDepth", m_DDGIPass->GetCaptureDepth().GetNative()) : sceneDepth;
        const auto ddgiOutput = useDDGI ? graph.Import("DDGIOutput", ddgiIrradTex->GetNative(), !ddgiResetSeed) : output;
        const auto ddgiDistanceOutput = useDDGI ? graph.Import("DDGIDistanceOutput", ddgiDistTex->GetNative(), !ddgiResetSeed) : output;
        nri::Descriptor* activeForwardDDGICBV = useDDGI
            ? m_DDGIPass->GetConstantBuffer().GetCBV()
            : m_DDGIPass->GetDisabledConstantBuffer().GetCBV();
        Passes::DDGIPlan ddgiPlan;
        const auto exposureInput = useAutoExposure ? graph.Import("ExposureInput", useToneMap ? m_IntermediateHDRTarget->GetNative() : m_OpaqueSceneColor->GetNative()) : output;
        const auto exposureHistogram = useAutoExposure ? graph.Import("ExposureHistogram", m_PostProcessPass->GetAutoExposureHistogram().GetNative()) : output;
        const auto exposureOutput = useAutoExposure ? graph.Import("ExposureOutput", viewTargets->GetExposure()->GetNative(), !resetAutoExposure) : output;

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

        RHITexture* history0 = viewTargets ? viewTargets->Get(RHIViewTarget::History0) : nullptr;
        RHITexture* history1 = viewTargets ? viewTargets->Get(RHIViewTarget::History1) : nullptr;
        RHITexture* historyRead = nullptr;
        RHITexture* historyWrite = nullptr;
        RHITexture* historyDepth = viewTargets ? viewTargets->Get(RHIViewTarget::TAAHistoryDepth) : nullptr;
        const bool useTAA = settings.EnableTAA && activeSampleCount == 1 && sceneDepthTexture && sceneDepthDSV &&
            m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid() &&
            m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid() &&
            m_PostProcessPass && m_PostProcessPass->IsTAAReady() &&
            history0 && history0->IsValid() && history1 && history1->IsValid() &&
            historyDepth && historyDepth->IsValid() && historyDepth->GetSRV();
        if (settings.EnableTAA && !useTAA)
            viewCtx.Diagnostics().AddFallback("taa_disabled: single-sample depth and temporal targets required");
        auto temporalSelection = viewCtx.Temporal().Begin(useTAA ? 2 : 0, { jitterX, jitterY });
        historyRead = (temporalSelection.ReadSlot == 0) ? history0 : history1;
        historyWrite = (temporalSelection.WriteSlot == 0) ? history0 : history1;
        // The first frame deliberately reads an uninitialized slot but the
        // shader bypasses it through the explicit HistoryValid flag below.
        const auto taaColor = useTAA ? graph.Import("TAAColor", m_OpaqueSceneColor->GetNative()) : output;
        const auto taaDepth = useTAA ? graph.Import("TAADepth", m_OpaqueSceneDepth->GetNative()) : sceneDepth;
        const auto taaHistoryRead = useTAA ? graph.Import("TAAHistoryRead", historyRead->GetNative(), true) : output;
        const auto taaHistoryWrite = useTAA ? graph.Import("TAAHistoryWrite", historyWrite->GetNative()) : output;
        const auto taaHistoryDepth = useTAA ? graph.Import("TAAHistoryDepth", historyDepth->GetNative(), true) : output;
        auto attachments = [&](Load load) {
            std::vector<Graph::Use> uses{{sceneColor, Layout::ColorAttachment, Access::Write, load}};
            if (sceneDepthDSV) uses.push_back({sceneDepth, Layout::DepthStencilWrite, Access::Write, load});
            return uses;
        };
        RHITexture* shadowAtlas = nullptr;
        RHITexture* localAtlas = nullptr;
        Graph::Resource shadows = output, localShadows = output;
        auto lightingFrame = m_LightingService.BuildFrame(world, settings);
        const auto& lighting = lightingFrame.Scene;
        const auto froxelMedia = settings.EnableVolumetricFog
            ? FroxelFogContract::ResolveMediaState(world, settings, lightingFrame)
            : FroxelFogContract::FroxelMediaState{};
        auto* froxelScatteringTex = viewTargets ? viewTargets->GetFroxelScattering() : nullptr;
        auto* froxelIntegratedTex = viewTargets ? viewTargets->GetFroxelIntegrated() : nullptr;
        const bool froxelTargetsReady = froxelScatteringTex && froxelScatteringTex->IsValid() &&
            froxelScatteringTex->GetUAV() != nullptr && froxelScatteringTex->GetSRV() != nullptr &&
            froxelIntegratedTex && froxelIntegratedTex->IsValid() &&
            froxelIntegratedTex->GetUAV() != nullptr && froxelIntegratedTex->GetSRV() != nullptr;
        const bool fogPipelinesReady = m_FroxelFogPass && m_FroxelFogPass->IsInitialized() &&
            m_LightBuffer.IsValid() && m_LightBuffer.GetCBV() != nullptr;
        const bool injectFogShadows = m_FroxelFogPass && m_FroxelFogPass->SupportsShadowInjection();
        const bool useFog = settings.EnableVolumetricFog && froxelMedia.Valid && activeSampleCount == 1 &&
            sceneDepthTexture && sceneDepthDSV &&
            m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid() &&
            m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid() &&
            froxelTargetsReady && fogPipelinesReady && m_FroxelFogPass->EnsureDescriptorSets();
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
        RHIBuffer* fogReprojectUniform = nullptr;
        const float historyWeight = std::isfinite(settings.FogTemporalWeight)
            ? std::clamp(settings.FogTemporalWeight, 0.0f, 0.9f) : 0.0f;
        if (useFog && historyWeight > 0.0f) {
            const auto ready = [froxelScatteringTex](const RHITexture* texture) {
                return texture && texture->IsValid() && texture->GetSRV() && texture->GetUAV() &&
                    texture->GetWidth() == froxelScatteringTex->GetWidth() &&
                    texture->GetHeight() == froxelScatteringTex->GetHeight() &&
                    texture->GetDepth() == froxelScatteringTex->GetDepth();
            };
            auto* history0 = viewTargets->GetFroxelHistory(0);
            auto* history1 = viewTargets->GetFroxelHistory(1);
            if (m_FroxelFogPass && m_FroxelFogPass->HasReprojectionSupport() && ready(history0) && ready(history1))
                fogReprojectUniform = viewCtx.PreparePassUniform("FogReproject", sizeof(RHIVolumetricFogConstants));
            if (fogReprojectUniform) {
                const auto mediumKey = HashFroxelMedium(froxelMedia, camera.GetProjectionMatrixZO());
                const bool reuse = previousFog.Valid && previousFog.MediumKey == mediumKey;
                const auto& viewMatrix = camera.GetViewMatrix();
                nextFog.ViewProjection = viewProjZO;
                nextFog.ViewDepthRow = -glm::vec4(viewMatrix[0][2], viewMatrix[1][2], viewMatrix[2][2], viewMatrix[3][2]);
                nextFog.MediumKey = mediumKey;
                nextFog.Slot = reuse ? (previousFog.Slot ^ 1u) : 0u;
                nextFog.Valid = true;
                if (reuse) fogHistoryRead = previousFog.Slot == 0 ? history0 : history1;
                fogHistoryWrite = nextFog.Slot == 0 ? history0 : history1;
            } else {
                viewCtx.Diagnostics().AddFallback("froxel_temporal_unavailable:history_or_gpu_resources");
            }
        }
        const auto fogHistoryInput = fogHistoryRead
            ? graph.Import("FogHistoryRead", fogHistoryRead->GetNative(), true) : output;
        const auto fogHistoryOutput = fogHistoryWrite
            ? graph.Import("FogHistoryWrite", fogHistoryWrite->GetNative()) : output;
        const auto fogInput = useFog ? graph.Import("FogInput", m_OpaqueSceneColor->GetNative()) : output;
        const auto fogDepth = useFog ? graph.Import("FogDepth", m_OpaqueSceneDepth->GetNative()) : sceneDepth;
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
        nri::Descriptor* activeForwardFogCBV = m_DisabledFogConstantBuffer.GetCBV();
        nri::Descriptor* transparentFogCBV = m_DisabledFogConstantBuffer.GetCBV();
        nri::Descriptor* additiveFogCBV = m_DisabledFogConstantBuffer.GetCBV();
        nri::DescriptorSet* activeForwardFogSet = m_ForwardFogFallbackDescriptorSet;
        nri::DescriptorSet* transparentFogSet = m_ForwardFogFallbackDescriptorSet;
        ReflectionPublication reflectionPublication;
        RHISceneConstants sceneConstants;
        // 3. Begin Rendering Pass
        nri::AttachmentDesc colorAttachment = {};
        colorAttachment.descriptor = sceneTargetRTV;
        colorAttachment.loadOp = nri::LoadOp::CLEAR;
        colorAttachment.storeOp = nri::StoreOp::STORE;
        colorAttachment.clearValue.color.f = { settings.ClearColor.r, settings.ClearColor.g, settings.ClearColor.b, settings.ClearColor.a };

        nri::AttachmentDesc depthAttachment = {};
        if (sceneDepthDSV) {
            depthAttachment.descriptor = sceneDepthDSV;
            depthAttachment.loadOp = nri::LoadOp::CLEAR;
            depthAttachment.storeOp = nri::StoreOp::STORE;
            depthAttachment.clearValue.depthStencil.depth = 1.0f;
            depthAttachment.clearValue.depthStencil.stencil = 0;
        }

        nri::RenderingDesc renderingDesc = {};
        renderingDesc.colors = &colorAttachment;
        renderingDesc.colorNum = 1;
        if (sceneDepthDSV) {
            renderingDesc.depth = depthAttachment;
        }

        // Viewport & Scissor Setup
        nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };

        nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height) };


        bool diagnosticsPassActive = false;
        std::string activePass;
        struct PreparedParticle {
            std::shared_ptr<const RenderParticleData> Batch;
            EffectiveParticleRenderSettings Material;
            std::shared_ptr<RHITexture> Texture, Normal;
        };
        std::vector<PreparedParticle> preparedParticles;
        std::string activeGraphPass;
        std::unordered_map<std::string, RHIBuffer*> passUniforms;
        auto passUniform = [&]() -> RHIBuffer& { return *passUniforms.at(activeGraphPass); };
        auto declareUniform = [&](const std::string& name, RHIBuffer* buffer) {
            if (!buffer || !graph.DeclareRead(name, buffer->GetCBV())) return false;
            return passUniforms.emplace(name, buffer).second;
        };
        auto uniform = [&](const std::string& name, size_t size) {
            return declareUniform(name, viewCtx.PreparePassUniform(name, size));
        };
        auto beginPass = [&](std::string_view name) {
            EndGPUTimestampPass();
            if (diagnosticsPassActive) {
                viewCtx.Diagnostics().EndPass();
                diagnosticsPassActive = false;
            }
            activePass = name;
            if (graph.BeginPass(name, Commands())) {
                activeGraphPass = name;
                BeginGPUTimestampPass(name);
                viewCtx.Diagnostics().BeginPass(std::string(name));
                diagnosticsPassActive = true;
                return true;
            }
            viewCtx.Diagnostics().AddError("graph_begin_failed:" + std::string(name));
            return false;
        };
        auto fail = [&] {
            return RenderPassResult::Failed(activePass + ": recording failed" +
                (graph.GetError().empty() ? std::string{} : " (" + graph.GetError() + ")"));
        };
        auto bindDescriptorSet = [&](uint32_t setIndex, nri::DescriptorSet* set,
                                     nri::BindPoint bindPoint = nri::BindPoint::GRAPHICS) {
            if (!graph.DeclareDescriptorRead(set, Commands())) return false;
            RHIDescriptorPool::BindDescriptorSet(Commands().GetNative(), setIndex, set, bindPoint);
            return Commands().IsRecording();
        };
        bool renderingActive = false;
        auto beginRendering = [&](const nri::RenderingDesc& desc) {
            Commands().BeginRendering(desc);
            renderingActive = true;
        };
        auto endRendering = [&] {
            if (renderingActive) Commands().EndRendering();
            renderingActive = false;
        };
        Passes::SceneDrawList drawList;
        const Passes::PassRecordOps frameOps{
            beginPass, passUniform,
            [&](uint32_t index, nri::DescriptorSet* set, nri::BindPoint bindPoint) {
                return bindDescriptorSet(index, set, bindPoint);
            }, beginRendering, endRendering};
        auto computeSkyboxState = [&](const PerspectiveCamera& skyCam, bool applyJitter, bool linearHdrOutput,
                                      bool reflectionMRT, bool sssMRT, nri::Format targetColorFormat, nri::Format targetDepthFormat,
                                      uint8_t targetSamples, RHISkyboxConstants& outConstants,
                                      nri::Pipeline*& outPipeline) -> bool {
            outConstants = RHISkyboxConstants{};
            outPipeline = nullptr;
            if (!(settings.EnableSkybox && m_SkyboxPipeline && lighting.Environment)) {
                return false;
            }
            SkyboxComponent activeSkybox = m_SkyboxParams;
            if (world.Skybox.Authored) {
                activeSkybox.Enabled = world.Skybox.Enabled;
                activeSkybox.Type = static_cast<SkyboxType>(world.Skybox.Type);
                activeSkybox.Intensity = world.Skybox.Intensity; activeSkybox.Exposure = world.Skybox.Exposure;
                activeSkybox.ZenithColor = glm::vec3(world.Skybox.ZenithColor);
                activeSkybox.HorizonColor = glm::vec3(world.Skybox.HorizonColor);
                activeSkybox.GroundColor = glm::vec3(world.Skybox.GroundColor);
                activeSkybox.SunSize = world.Skybox.SunSize; activeSkybox.SunGlow = world.Skybox.SunGlow;
                activeSkybox.Turbidity = world.Skybox.Turbidity;
                activeSkybox.SyncWithSun = world.Skybox.SyncWithSun;
                activeSkybox.CustomAzimuth = world.Skybox.CustomAzimuth;
                activeSkybox.CustomElevation = world.Skybox.CustomElevation;
                activeSkybox.EnvironmentRotation = world.Skybox.EnvironmentRotation;
            }
            const bool hdrEnvironment = activeSkybox.Type == SkyboxType::HDRCubemap && bool(m_Environment.Ready());
            if (!(activeSkybox.Enabled && (activeSkybox.Type == SkyboxType::ProceduralAtmospheric || hdrEnvironment))) {
                return false;
            }
            glm::vec3 sunDir = world.DirectionalLight && activeSkybox.SyncWithSun
                ? lighting.SunDirection : glm::vec3(world.Skybox.SunDirection);
            if (glm::length(sunDir) > 1e-4f) sunDir = glm::normalize(sunDir);
            else sunDir = glm::vec3(0.0f, 1.0f, 0.0f);

            const float sunElev = sunDir.y;
            const float dayFactor = std::clamp(sunElev * 3.0f + 0.5f, 0.0f, 1.0f);
            const float sunsetFactor = std::clamp(1.0f - std::abs(sunElev) * 2.5f, 0.0f, 1.0f);

            glm::mat4 skyboxProjZO = skyCam.GetUnclippedProjectionMatrixZO();
            if (applyJitter && settings.EnableTAA) {
                skyboxProjZO = TAAContract::ApplyProjectionJitter(skyboxProjZO, {jitterX, jitterY});
            }
            outConstants.InvViewProjection = glm::inverse(skyboxProjZO * skyCam.GetViewMatrix());
            outConstants.CameraPosition = glm::vec4(skyCam.GetPosition(), 1.0f);
            outConstants.SunDirection = glm::vec4(sunDir, sunElev);
            const float sunIntensity = world.DirectionalLight.has_value()
                ? std::max(0.0f, world.DirectionalLight->Intensity) : 0.0f;
            outConstants.SunColor = glm::vec4(glm::vec3(lighting.SunColor) * sunIntensity * activeSkybox.Intensity, dayFactor);
            outConstants.ZenithColor = glm::vec4(activeSkybox.ZenithColor, sunsetFactor);
            outConstants.HorizonColor = glm::vec4(activeSkybox.HorizonColor, activeSkybox.Turbidity);
            outConstants.GroundColor = glm::vec4(activeSkybox.GroundColor, activeSkybox.Exposure);
            const float skyboxToneMode = linearHdrOutput ? -1.0f : static_cast<float>(settings.ToneMappingMode);
            outConstants.Params = glm::vec4(activeSkybox.SunSize, activeSkybox.SunGlow, skyboxToneMode, linearHdrOutput ? 1.0f : settings.Gamma);
            if (hdrEnvironment) {
                const double authoredScale = std::isfinite(activeSkybox.Intensity) && std::isfinite(activeSkybox.Exposure)
                    ? std::clamp(double(activeSkybox.Intensity) * std::max(0.0, double(activeSkybox.Exposure)), 0.0, 1e12) : 0.0;
                const float rotation = std::isfinite(activeSkybox.EnvironmentRotation)
                    ? glm::radians(activeSkybox.EnvironmentRotation) : 0.0f;
                outConstants.Reserved[0] = glm::vec4(1, static_cast<float>(authoredScale * m_Environment.SourceExposure()), rotation, 0);
                outConstants.Params.z = linearHdrOutput ? -1.f : 0.f;
                outConstants.Params.w = linearHdrOutput ? 1.f : 2.2f;
            }
            outPipeline = (reflectionMRT || sssMRT)
                ? GetOrCreateSkyboxPipeline(targetColorFormat, targetDepthFormat, targetSamples, reflectionMRT, sssMRT)
                : (targetColorFormat == nri::Format::RGBA16_SFLOAT && targetDepthFormat == nri::Format::D32_SFLOAT && m_SkyboxPipelineHDR && targetSamples == 1)
                    ? m_SkyboxPipelineHDR
                    : (targetColorFormat == nri::Format::RGBA8_UNORM && targetDepthFormat == nri::Format::D32_SFLOAT && m_SkyboxPipeline && targetSamples == 1)
                        ? m_SkyboxPipeline
                        : GetOrCreateSkyboxPipeline(targetColorFormat, targetDepthFormat, targetSamples);
            return outPipeline != nullptr;
        };
        auto RenderSkybox=[&]() -> bool {
        // 5. Procedural Atmospheric Skybox Pass (Rayleigh & Mie scattering at infinity)
        if (settings.EnableSkybox && m_SkyboxPipeline && lighting.Environment) {
            RHISkyboxConstants skyboxConstants{};
            nri::Pipeline* activeSkyboxPipeline = nullptr;
            const bool linearHdrOutput = settings.EnableToneMapping || captureLinearHdr;
            const bool reflectionMRT = useSSR || usePlanarResolve;
            const bool sssMRT = useSSS;
            if (computeSkyboxState(camera, true, linearHdrOutput, reflectionMRT, sssMRT, sceneTargetFormat, m_CurrentDepthFormat, activeSampleCount, skyboxConstants, activeSkyboxPipeline)) {
                skyboxConstants.CameraPosition = sceneConstants.CameraPosition;
                if (!m_SkyboxConstantBuffer.UpdateData(&skyboxConstants, sizeof(RHISkyboxConstants))) return false;
                if (!activeSkyboxPipeline) return false;
                Commands().SetPipeline(activeSkyboxPipeline);
                Commands().SetPipelineLayout(nri::BindPoint::GRAPHICS, m_SkyboxPipelineLayout);
                if (m_SkyboxConstantBuffer.IsValid() && m_SkyboxConstantBuffer.GetCBV()) {
                    Commands().SetRootDescriptor(0, m_SkyboxConstantBuffer.GetCBV());
                }

                m_DescriptorPool.Bind(Commands().GetNative());
                if (!bindDescriptorSet(0, m_SkyboxDescriptorSet)) return false;
                // 5. Draw full-screen triangle on far plane (SV_VertexID unproject)
                Commands().Draw(3, 1, 0, 0);
                m_LastDrawCallCount++;
            }
        }

        return true;
        };

        auto makeFeedbackFilter = [&]() {
            Passes::CaptureFeedbackFilter filter;
            if (m_PlanarSession.Active && m_PlanarSession.TargetColor) {
                filter.PlanarTargetColor = m_PlanarSession.TargetColor->GetNative();
            }
            if (m_CaptureSession.Active && m_CaptureSession.CandidateCubemap) {
                filter.CaptureCandidateCubemap = m_CaptureSession.CandidateCubemap->GetNative();
            }
            if (m_CaptureSession.Active) {
                filter.DynamicCaptureTextures = m_DynamicCaptureTextures;
            }
            return filter;
        };
        auto makeBuiltinBindCtx = [&]() {
            Passes::BuiltinMaterialBindContext ctx;
            ctx.MaterialTextures = &m_MaterialTextures;
            ctx.FeedbackFilter = makeFeedbackFilter();
            ctx.ForwardDescriptorPool = &m_DescriptorPool;
            ctx.IrradianceSRV = ActiveIrradiance() ? ActiveIrradiance()->GetSRV() : nullptr;
            ctx.PrefilterSRV = ActivePrefilter() ? ActivePrefilter()->GetSRV() : nullptr;
            ctx.BrdfLUTSRV = ActiveBRDF() ? ActiveBRDF()->GetSRV() : nullptr;
            ctx.OpaqueSceneColor = m_OpaqueSceneColor;
            ctx.OpaqueSceneDepth = m_OpaqueSceneDepth;
            ctx.CascadeShadowSRV = m_ShadowPass->GetCascadedShadows().GetSRV();
            ctx.LocalShadowSRV = m_ShadowPass->GetLocalShadows().GetSRV();
            ctx.Width = width;
            ctx.Height = height;
            return ctx;
        };
        auto makePrepareCtx = [&]() {
            Passes::SceneDrawPrepareContext ctx;
            ctx.Device = m_Device;
            ctx.MaterialTextures = &m_MaterialTextures;
            ctx.FeedbackFilter = makeFeedbackFilter();
            ctx.ForwardPipelineLayout = &m_PipelineLayout;
            ctx.ForwardDescriptorPool = &m_DescriptorPool;
            ctx.DefaultPipelineSDR = m_Pipeline;
            ctx.DefaultPipelineHDR = m_PipelineHDR;
            ctx.CreateBuiltinPipeline = [this](nri::Format colorFmt, nri::Format depthFmt, uint8_t samples,
                                               SurfaceType surface, CullMode cull, bool depthWrite,
                                               bool reflectionMRT, bool reverseWind, bool sssMRT) {
                return GetOrCreatePipeline(colorFmt, depthFmt, samples, surface, cull, depthWrite,
                                           reflectionMRT, reverseWind, sssMRT);
            };
            ctx.SceneTargetFormat = sceneTargetFormat;
            ctx.DepthFormat = m_CurrentDepthFormat;
            ctx.SampleCount = activeSampleCount;
            ctx.UseSSR = useSSR;
            ctx.UsePlanarResolve = usePlanarResolve;
            ctx.UseSSS = useSSS;
            ctx.UseFog = useFog;
            ctx.UseGTAO = useGTAO;
            ctx.UseDDGI = useDDGI;
            ctx.ReverseWinding = reverseWinding;
            ctx.OpaqueSceneColor = m_OpaqueSceneColor;
            ctx.OpaqueSceneDepth = m_OpaqueSceneDepth;
            ctx.LightCBV = m_LightBuffer.GetCBV();
            ctx.CascadeShadowCBV = m_ShadowPass->GetCascadedShadows().GetConstantsCBV();
            ctx.LocalShadowCBV = m_ShadowPass->GetLocalShadows().GetConstantsCBV();
            ctx.ReflectionProbeCBV = m_ReflectionProbeBuffer.GetCBV();
            ctx.ActiveForwardDDGICBV = activeForwardDDGICBV;
            ctx.DisabledFogCBV = m_DisabledFogConstantBuffer.GetCBV();
            ctx.TransparentFogCBV = transparentFogCBV;
            ctx.AdditiveFogCBV = additiveFogCBV;
            ctx.FroxelIntegratedSRV = froxelIntegratedTex ? froxelIntegratedTex->GetSRV() : nullptr;
            ctx.FroxelResolvedSRV = resolvedFogMediaTex ? resolvedFogMediaTex->GetSRV() : nullptr;
            ctx.GTAOResolvedSRV = (useGTAO && viewTargets->GetGTAOResolved()) ? viewTargets->GetGTAOResolved()->GetSRV() : nullptr;
            ctx.AreaLightLTC = m_AreaLightLTC.IsValid() ? &m_AreaLightLTC : nullptr;
            ctx.DDGIIrradianceSRV = (useDDGI && ddgiIrradTex) ? ddgiIrradTex->GetSRV() : nullptr;
            ctx.DDGIDistanceSRV = (useDDGI && ddgiDistTex) ? ddgiDistTex->GetSRV() : nullptr;
            ctx.ActiveReflectionProbePrefilters = m_ActiveReflectionProbePrefilters;
            ctx.IrradianceSRV = ActiveIrradiance() ? ActiveIrradiance()->GetSRV() : nullptr;
            ctx.PrefilterSRV = ActivePrefilter() ? ActivePrefilter()->GetSRV() : nullptr;
            ctx.BrdfLUTSRV = ActiveBRDF() ? ActiveBRDF()->GetSRV() : nullptr;
            ctx.CascadeShadowSRV = m_ShadowPass->GetCascadedShadows().GetSRV();
            ctx.LocalShadowSRV = m_ShadowPass->GetLocalShadows().GetSRV();
            ctx.Width = width;
            ctx.Height = height;
            return ctx;
        };
        bool drawFailed = false;
        auto renderDrawItem = [&](const Passes::DrawItem& item) {
            const Passes::ForwardDrawBindState state{
                &m_PipelineLayout, &m_DescriptorPool,
                m_SceneConstantBuffer.GetCBV(), m_LightBuffer.GetCBV(),
                m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
                m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
                m_ReflectionProbeBuffer.GetCBV(),
                activeForwardFogCBV, activeForwardDDGICBV,
                m_ForwardOcclusionDescriptorSet, activeForwardFogSet};
            if (!m_DrawListBuilder->RenderDrawItem(Commands(), item, state, frameOps,
                                                   m_LastDrawCallCount, m_LastRenderedEntityCount,
                                                   m_LastStreamedTransformBytes)) {
                drawFailed = true;
            }
        };

        // All adapters borrow this frame's inputs. Registration order is shared
        // by declaration, preparation and recording, including interleaved
        // normal/refraction/transparent work.
        m_PassScheduler.Clear();
        auto releaseFrame = [&](RenderPassScheduler* scheduler) {
            endRendering();
            scheduler->Clear();
        };
        // Also covers an exception while registering adapters, before Execute.
        std::unique_ptr<RenderPassScheduler, decltype(releaseFrame)> frameScope(&m_PassScheduler, releaseFrame);
        auto addPass = [&](const char* name, CallbackRenderPass::Callback record,
                           CallbackRenderPass::DeclareCallback declare,
                           CallbackRenderPass::Callback prepare = {},
                           CallbackRenderPass::Callback configure = {}) {
            m_PassScheduler.Add(std::make_unique<CallbackRenderPass>(name,
                std::move(prepare), std::move(record), std::move(declare),
                [name, configure = std::move(configure)](const RenderPassContext& context) {
                    if (!context.World || !context.Camera || !context.Settings || !context.View ||
                        !context.Graph || !context.Commands || !context.Commands->IsRecording())
                        return RenderPassResult::Failed(std::string(name) + ": incomplete active frame context");
                    if (!context.Capabilities.NativeRHI)
                        return RenderPassResult::Failed(std::string(name) + ": native RHI unavailable");
                    return configure ? configure(context) : RenderPassResult{};
                }));
        };
        addPass("LightingAndShadows", [&](const RenderPassContext&) -> RenderPassResult {
            std::string shadowDiag;
            if (!m_ShadowPass->Record(Commands(), frameOps, m_LastDrawCallCount, &shadowDiag)) {
                return RenderPassResult::Failed(shadowDiag);
            }
            return RenderPassResult{};
        }, [&](RenderGraph& graph) {
            const auto shadowResources = m_ShadowPass->DeclareShadowAtlases(graph);
            shadowAtlas = shadowResources.SampledCascadeAtlas;
            localAtlas = shadowResources.SampledLocalAtlas;
            shadows = shadowResources.CascadeAtlas;
            localShadows = shadowResources.LocalShadowAtlas;
        }, [&](const RenderPassContext&) -> RenderPassResult {
            const ShadowPublication shadowPublication{
                m_ShadowPass->GetCascadedShadows().IsActive(), m_ShadowPass->GetLocalShadows().IsActive(),
                shadowAtlas ? shadowAtlas->GetHandle() : RHIResourceHandle{},
                localAtlas ? localAtlas->GetHandle() : RHIResourceHandle{}};
            lightingFrame = m_LightingService.BuildFrame(world, settings, shadowPublication);
            m_LastLightingFrame=lightingFrame;
            if (lightingFrame.Status == LightingFrameStatus::Fallback && !lightingFrame.Diagnostic.empty())
                viewCtx.Diagnostics().AddFallback(lightingFrame.Diagnostic);
            auto* localShadowSRV = m_ShadowPass->GetLocalShadows().GetSRV();
            const auto localIdentity=m_Device->GetResources().AcquireNative(localShadowSRV).GetHandle();
            if(localIdentity!=m_BoundLocalAtlas) {
                if(!m_DrawListBuilder->UpdateAllMaterialTexture(m_DescriptorPool, m_DefaultDescriptorSet, 0, 16, localShadowSRV))return RenderPassResult::Failed("lighting/environment preparation failed");
                m_BoundLocalAtlas=localIdentity;
            }
            if (!m_Environment.Prepare(world.Skybox)) return RenderPassResult::Failed("lighting/environment preparation failed");
            m_PreparedManualIBL=m_UseIBL && world.Skybox.Type==1 && world.Skybox.HDRPath.empty();
            const bool skyIBLAvailable=m_IBLAllowed && (m_Environment.Ready() || m_PreparedManualIBL) && lighting.EnvironmentLighting;
            m_LastReflectionFrame=m_ReflectionService.ResolvePublication(reflectionFrame, reflectionPublication, useSSR, skyIBLAvailable);
            if (m_LastReflectionFrame.State==ReflectionState::Fallback || !m_LastReflectionFrame.Diagnostic.empty())
                viewCtx.Diagnostics().AddFallback(m_LastReflectionFrame.Diagnostic);
            const std::array<std::shared_ptr<RHITexture>,3> ibl={ActiveIrradiance(),ActivePrefilter(),ActiveBRDF()};
            std::array<RHIResourceHandle,3> identities;
            std::vector<nri::Descriptor*> descriptors;
            for(size_t i=0;i<3;++i){if(!ibl[i]||!ibl[i]->GetSRV())return RenderPassResult::Failed("lighting/environment preparation failed");identities[i]=ibl[i]->GetHandle();descriptors.push_back(ibl[i]->GetSRV());}
            if(identities!=m_BoundIBL) {
                if(!m_DrawListBuilder->UpdateAllMaterialTextures(m_DescriptorPool, m_DefaultDescriptorSet, 0, 6, descriptors))return RenderPassResult::Failed("lighting/environment preparation failed");
                m_BoundIBL=identities;
            }
            const auto skyTexture=m_Environment.Ready()?m_Environment.Ready()->Radiance:RHIMaterial::GetDefaultIrradianceCubemap();
            if(!skyTexture||!m_DescriptorPool.UpdateTexture(m_SkyboxDescriptorSet,0,0,skyTexture->GetSRV()))return RenderPassResult::Failed("lighting/environment preparation failed");
            auto* cascadeShadowSRV = m_ShadowPass->GetCascadedShadows().GetSRV();
            const auto shadowIdentity=m_Device->GetResources().AcquireNative(cascadeShadowSRV).GetHandle();
            if (shadowIdentity!=m_BoundCascadeAtlas) {
                // Every cached set owns its last texture dependency. Refresh unused
                // sets too, so a removed mesh cannot retain a retired Ultra atlas.
                if (!m_DrawListBuilder->UpdateAllMaterialTexture(m_DescriptorPool, m_DefaultDescriptorSet, 0, 15, cascadeShadowSRV)) return RenderPassResult::Failed("lighting/environment preparation failed");
                m_BoundCascadeAtlas=shadowIdentity;
            }
            sceneConstants.ViewProjection = viewProjZO;
            sceneConstants.View = camera.GetViewMatrix();
            sceneConstants.Projection = projZO;
            sceneConstants.CameraPosition = glm::vec4(camera.GetPosition(), (settings.EnableToneMapping || captureLinearHdr) ? 1.0f : 0.0f);
            sceneConstants.AmbientLight = glm::vec4(0.22f, 0.25f, 0.32f, lighting.AmbientIntensity);
            sceneConstants.SunDirection = glm::vec4(lighting.SunDirection,0.0f);
            sceneConstants.SunColor = glm::vec4(1.0f, 0.98f, 0.92f, 1.0f);

            RHIMultiLightBufferData lightData{};
            lightData.CameraPosAndExposure = glm::vec4(camera.GetPosition(), 1.0f);
            lightData.ReservedHeader[0].x = settings.EnableStudioLightLobes ? 0.0f : 1.0f;
            lightData.ReservedHeader[1].y = useGTAO && settings.EnableGTAO ? 1.0f : 0.0f;
            lightData.ReservedHeader[1].z = useGTAO && settings.EnableContactShadows && world.DirectionalLight ? 1.0f : 0.0f;
            lightData.ReservedHeader[1].w = useGTAO && settings.EnableGTAO ? std::clamp(settings.GTAOMultiBounce, 0.0f, 1.0f) : 0.0f;
            auto* neutral = RHIMaterial::GetDefaultWhiteTexture().get();
            auto* defaultPrefilter = RHIMaterial::GetDefaultPrefilterCubemap().get();
            if (!neutral || !defaultPrefilter) return fail();
            std::vector<nri::Descriptor*> probeSRVs(MaxActiveReflectionProbes, defaultPrefilter->GetSRV());
            for (uint32_t slot = 0; slot < MaxActiveReflectionProbes; ++slot) {
                const auto& probeTex = m_ActiveReflectionProbePrefilters[slot];
                if (probeTex && probeTex->IsValid() && !IsCaptureFeedbackTexture(*probeTex)) {
                    probeSRVs[slot] = probeTex->GetSRV();
                }
            }
            if (!m_DescriptorPool.UpdateTextureRange(m_ForwardOcclusionDescriptorSet, 0, 0,
                    {useGTAO ? viewTargets->GetGTAOResolved()->GetSRV() : neutral->GetSRV(),
                     useGTAO ? m_OpaqueSceneDepth->GetSRV() : neutral->GetSRV()}) ||
                !m_DescriptorPool.UpdateTextureRange(m_ForwardOcclusionDescriptorSet, 1, 0, probeSRVs) ||
                !m_DescriptorPool.UpdateTextureRange(m_ForwardOcclusionDescriptorSet, 3, 0,
                    {neutral->GetSRV(), neutral->GetSRV()}) ||
                !m_DescriptorPool.UpdateTextureRange(m_DDGICaptureOcclusionSet, 1, 0, probeSRVs) ||
                !m_DescriptorPool.UpdateTextureRange(m_DDGICaptureOcclusionSet, 3, 0,
                    {neutral->GetSRV(), neutral->GetSRV()})) return fail();
            if (!useGTAO && (settings.EnableGTAO || settings.EnableContactShadows))
                viewCtx.Diagnostics().AddFallback("occlusion_unavailable: single-sample depth/normal/storage required; neutral visibility");

            const auto& lightingSun=lightingFrame.Sun;
            lightData.SunLight.DirectionAndIlluminance = glm::vec4(lightingSun.Direction, lightingSun.Illuminance);
            lightData.SunLight.ColorAndAmbient = glm::vec4(lightingSun.Color, lightingSun.AmbientIntensity);
            lightData.SunLight.AmbientColor = glm::vec4(lightingSun.AmbientColor, 1.0f);
            lightData.SunLight.ShadowParams = glm::vec4(lightingSun.ShadowBias, lightingSun.ShadowFilterRadius,
                lightingSun.SolarAngularRadius, 0.0f);
            lightData.LightCounts.z = 1;

            for (uint32_t i=0; i<lightingFrame.PointCount; ++i) {
                const auto& source=lightingFrame.PointLights[i];
                auto& target=lightData.PointLights[i];
                target.PositionAndRadius = glm::vec4(source.Position, source.Radius);
                target.ColorAndIntensity = glm::vec4(source.Color, source.Intensity);
                target.Params = glm::vec4(source.Falloff, source.MinRadius * source.MinRadius,
                    source.Directional ? 1.0f : 0.0f, 0.0f);
            }
            lightData.LightCounts.x = lightingFrame.PointCount;

            for (uint32_t i=0; i<lightingFrame.SpotCount; ++i) {
                const auto& source=lightingFrame.SpotLights[i];
                auto& target=lightData.SpotLights[i];
                target.PositionAndRange = glm::vec4(source.Position, source.Range);
                target.DirectionAndIntensity = glm::vec4(source.Direction, source.Intensity);
                target.ColorAndInnerAngle = glm::vec4(source.Color, source.CosInnerAngle);
                target.AngleParams = glm::vec4(source.CosOuterAngle, source.Falloff, 0.0f, 0.0f);
            }
            lightData.LightCounts.y = lightingFrame.SpotCount;

            for (uint32_t i=0; i<lightingFrame.RectCount; ++i) {
                const auto& source=lightingFrame.RectLights[i];
                auto& target=lightData.RectLights[i];
                const float signedHeight = (source.Shape == AreaLightShape::Disk) ? -source.Height : source.Height;
                target.PositionAndWidth = glm::vec4(source.Position, source.Width);
                target.DirectionAndHeight = glm::vec4(source.Direction, signedHeight);
                target.UpAndRange = glm::vec4(source.Up, source.Range);
                target.ColorAndIntensity = glm::vec4(source.Color, source.SignedIntensity);
            }
            lightData.ReservedHeader[1].x = static_cast<float>(lightingFrame.RectCount);

            bool useIBL = m_IBLAllowed && (m_Environment.Ready() || m_PreparedManualIBL) && lighting.EnvironmentLighting;
            lightData.ReservedHeader[0].y = lighting.AmbientIntensity*(lighting.EnvironmentLighting ? m_Environment.SourceExposure() : 1.0f);
            lightData.ReservedHeader[0].z = lighting.EnvironmentLighting && !useIBL ? 1.f : 0.f;
            lightData.ReservedHeader[0].w = lighting.EnvironmentLighting && useIBL && world.Skybox.Type==1 && std::isfinite(world.Skybox.EnvironmentRotation)
                ? glm::radians(world.Skybox.EnvironmentRotation) : 0.0f;
            lightData.LightCounts.w = useIBL ? 1u : 0u;

            if (!m_LightBuffer.Update(lightData))
                return RenderPassResult::Failed("light uniform update failed");

            {
                const float envIntensity = lighting.AmbientIntensity * (lighting.EnvironmentLighting ? m_Environment.SourceExposure() : 1.0f);
                const bool diffuseOnlyFlag = lighting.EnvironmentLighting && !useIBL;
                const float skyRotationRad = lightData.ReservedHeader[0].w;
                const auto probeBufferData = BuildReflectionProbeBufferData(
                    m_LastReflectionFrame,
                    useIBL,
                    useSSR,
                    envIntensity,
                    glm::vec3(lightData.SunLight.AmbientColor),
                    diffuseOnlyFlag,
                    skyRotationRad);
                if (!m_ReflectionProbeBuffer.IsValid() ||
                    !m_ReflectionProbeBuffer.UpdateData(&probeBufferData, sizeof(probeBufferData))) {
                    return RenderPassResult::Failed("reflection probe uniform update failed");
                }
            }

                if (m_ParticleRenderer) {
                    ParticleLightEnvironment environment;
                    environment.SunDirection = glm::vec3(lightData.SunLight.DirectionAndIlluminance);
                    environment.SunColor = glm::vec3(lightData.SunLight.ColorAndAmbient) *
                                           lightData.SunLight.DirectionAndIlluminance.w * 0.000035f;
                    environment.AmbientColor =
                        glm::vec3(lightData.SunLight.AmbientColor) * lightData.SunLight.ColorAndAmbient.w;
                    for (uint32_t i = 0; i < lightData.LightCounts.x && environment.PointLights.size() < 4; ++i) {
                        const auto &point = lightData.PointLights[i];
                        if (point.Params.z > 0.5f)
                            continue;
                        environment.PointLights.push_back({glm::vec3(point.PositionAndRadius),
                                                           glm::vec3(point.ColorAndIntensity),
                                                           point.PositionAndRadius.w, point.ColorAndIntensity.w});
                    }
                    m_ParticleRenderer->SetLightEnvironment(environment);
                }

            const auto& sun = lightData.SunLight;
            sceneConstants.SunDirection = glm::vec4(sun.DirectionAndIlluminance.x,
                                                    sun.DirectionAndIlluminance.y,
                                                    sun.DirectionAndIlluminance.z,
                                                    sun.DirectionAndIlluminance.w);
            sceneConstants.SunColor = sun.ColorAndAmbient;
            sceneConstants.AmbientLight = glm::vec4(sun.AmbientColor.r, sun.AmbientColor.g, sun.AmbientColor.b, sun.ColorAndAmbient.w);

            if (!m_SceneConstantBuffer.IsValid() ||
                !m_SceneConstantBuffer.UpdateData(&sceneConstants, sizeof(RHISceneConstants)))
                return RenderPassResult::Failed("scene uniform update failed");

            return m_LastReflectionFrame.State==ReflectionState::Fallback
                ? RenderPassResult::Fallback(m_LastReflectionFrame.Diagnostic) : RenderPassResult{};
        }, [&](const RenderPassContext&) -> RenderPassResult {
            reflectionPublication=PrepareReflectionProbe(reflectionFrame, world);
            std::string shadowDiag;
            if (!m_ShadowPass->PrepareShadowMaps(world, camera, settings, m_MaterialTextures, &shadowDiag))
                return RenderPassResult::Failed(shadowDiag);
            return {};
        });

        auto registerSurfaceNormal = [&] {
            addPass("SurfaceNormals", [&](const RenderPassContext&) -> RenderPassResult {
                if (!useSurfaceNormal)
                    return RenderPassResult{};
                const Passes::SurfaceNormalRecordInputs normalInputs{
                    &drawList, m_DrawListBuilder.get(),
                    m_OpaqueSceneNormal, m_OpaqueSceneDepth, sceneDepthDSV,
                    m_CurrentDepthFormat, activeSampleCount, width, height,
                    useGTAO, reverseWinding, normalPassName,
                    &m_DescriptorPool, m_DefaultDescriptorSet, m_SceneConstantBuffer.GetCBV(),
                    m_LastDrawCallCount};
                if (!m_GeometrySurfacePass->RecordSurfaceNormal(Commands(), viewCtx, normalInputs, frameOps))
                    return RenderPassResult::Failed("SurfaceNormal: recording failed");
                return RenderPassResult{};
            }, [&](RenderGraph& graph) {
                if (useSurfaceNormal) {
                    Passes::GeometrySurfacePass::DeclareSurfaceNormal(
                        graph, normalPassName, useGTAO ? gtaoDepth : sceneDepth, sceneNormal, useGTAO);
                }
            });
        };
        if (useGTAO) registerSurfaceNormal();

        addPass("GTAOPreLighting", [&](const RenderPassContext&) -> RenderPassResult {
            if (!useGTAO) return {};
            const Passes::PassRecordOps ops{beginPass, passUniform,
                [&](uint32_t index, nri::DescriptorSet* set, nri::BindPoint bindPoint) {
                    return bindDescriptorSet(index, set, bindPoint);
                }, beginRendering, endRendering};
            if (!m_GTAOPass->RecordPreLighting(Commands(),
                {world, camera, settings, viewTargets, projZO, sceneTargetTexture,
                 sceneDepthTexture, sceneTargetRTV, sceneTargetFormat, width, height, dispatchCount,
                 m_OpaqueSceneColor, m_OpaqueSceneDepth, m_OpaqueSceneNormal}, ops)) return fail();
            return {};
        }, [&](RenderGraph& graph) {
            if (useGTAO) m_GTAOPass->DeclarePreLighting(graph,
                {sceneColor, output, sceneDepth, gtaoDepth, sceneNormal, gtaoStorage, gtaoResolvedStorage});
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (useGTAO && (!uniform("GTAOCompute", sizeof(RHIGTAOConstants)) ||
                            !uniform("GTAOUpsample", sizeof(RHIGTAOConstants)))) return fail();
            return {};
        });

        bool sceneQueuesPrepared = false;
        RenderPassResult sceneQueuesResult;
        auto buildAndPrepareSceneQueues = [&]() -> RenderPassResult {
            if (sceneQueuesPrepared) return sceneQueuesResult;
            sceneQueuesPrepared = true;
            std::string buildDiag;
            if (!m_DrawListBuilder->BuildQueues(world, camera, sceneConstants, useSSS,
                                                m_CustomProgramCache, *m_Device, viewCtx,
                                                drawList, &buildDiag)) {
                return sceneQueuesResult = RenderPassResult::Failed(buildDiag);
            }
            if (useFog) {
                auto* fogUniform = viewCtx.PreparePassUniform("TransparentFog", sizeof(activeFogConstants));
                if (!fogUniform || !fogUniform->UpdateData(&activeFogConstants, sizeof(activeFogConstants))) return sceneQueuesResult = fail();
                transparentFogCBV = fogUniform->GetCBV();
                if (std::any_of(drawList.TransparentQueue.begin(), drawList.TransparentQueue.end(), [](const auto& item) {
                        return item.UseCustomShader && item.SurfaceType == SurfaceType::Additive;
                    })) {
                    auto additiveFog = activeFogConstants;
                    additiveFog.FogParams.w = 1.0f;
                    auto* additiveUniform = viewCtx.PreparePassUniform("AdditiveFog", sizeof(additiveFog));
                    if (!additiveUniform || !additiveUniform->UpdateData(&additiveFog, sizeof(additiveFog))) return sceneQueuesResult = fail();
                    additiveFogCBV = additiveUniform->GetCBV();
                }
            }
            const auto prepareCtx = makePrepareCtx();
            std::string prepError;
            if (!m_DrawListBuilder->PrepareQueueResources(graph, "OpaqueAndSky", drawList.OpaqueQueue, false, prepareCtx, viewCtx, &prepError) ||
                (allowCaptureTransparent &&
                 !m_DrawListBuilder->PrepareQueueResources(graph, "Transparent", drawList.TransparentQueue, copyRefraction, prepareCtx, viewCtx, &prepError))) {
                return sceneQueuesResult = RenderPassResult::Failed(
                    "material input preparation failed: " + (graph.GetError().empty() ? prepError : graph.GetError()));
            }
            return sceneQueuesResult = {};
        };

        nri::Pipeline* ddgiSkyboxPipeline = nullptr;
        addPass("DDGIUpdate", [&](const RenderPassContext&) -> RenderPassResult {
            if (!useDDGI || !ddgiPlan.Active) return {};
            const Passes::PassRecordOps ddgiOps{
                beginPass, passUniform,
                [&](uint32_t index, nri::DescriptorSet* set, nri::BindPoint bindPoint) {
                    return bindDescriptorSet(index, set, bindPoint);
                }, beginRendering, endRendering};
            const Passes::DDGICaptureRecordInputs capInputs{
                ddgiCapturePipeline, ddgiSkyboxPipeline,
                &m_PipelineLayout, &m_SkyboxPipelineLayout, &m_DescriptorPool,
                m_LightBuffer.GetCBV(), m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
                m_ShadowPass->GetLocalShadows().GetConstantsCBV(), m_ReflectionProbeBuffer.GetCBV(),
                m_DisabledFogConstantBuffer.GetCBV(),
                m_DDGICaptureOcclusionSet, m_ForwardFogFallbackDescriptorSet, m_SkyboxDescriptorSet};
            if (!m_DDGIPass->RecordCapture(Commands(), ddgiPlan, capInputs, ddgiOps, m_LastDrawCallCount) ||
                !m_DDGIPass->RecordSeedAndUpdate(Commands(), ddgiPlan, ddgiOps, dispatchCount)) {
                return fail();
            }
            return {};
        }, [&](RenderGraph& graph) {
            if (!useDDGI) return;
            Passes::DDGIPlan declareStub{};
            declareStub.Active = true;
            declareStub.ResetSeed = ddgiResetSeed;
            Passes::DDGIPass::Declare(graph, declareStub,
                ddgiCaptureColorRes, ddgiCaptureDepthRes, ddgiOutput, ddgiDistanceOutput,
                shadows, localShadows, shadowAtlas != nullptr, localAtlas != nullptr);
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (!useDDGI) return {};
            if (auto res = buildAndPrepareSceneQueues(); !res) return res;
            std::vector<Passes::DDGICaptureDraw> ddgiDraws;
            std::string ddgiDrawError;
            if (!m_DrawListBuilder->BuildDDGICaptureDraws(drawList.OpaqueQueue, makeBuiltinBindCtx(),
                                                          m_PipelineLayout, m_DescriptorPool, ddgiDraws, &ddgiDrawError)) {
                return RenderPassResult::Failed(ddgiDrawError);
            }
            RHISkyboxConstants skyboxBase{};
            const bool hasSkyDraw = computeSkyboxState(
                camera, false, true, false, false, nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT, 1,
                skyboxBase, ddgiSkyboxPipeline);
            std::array<nri::Descriptor*, MaxActiveReflectionProbes> activeProbeSRVs{};
            for (uint32_t slot = 0; slot < MaxActiveReflectionProbes; ++slot) {
                const auto& probeTex = m_ActiveReflectionProbePrefilters[slot];
                if (probeTex && probeTex->IsValid() && !IsCaptureFeedbackTexture(*probeTex)) {
                    activeProbeSRVs[slot] = probeTex->GetSRV();
                }
            }
            const Passes::DDGIGraphBindingInputs graphBindings{
                ddgiIrradTex, ddgiDistTex, &m_DescriptorPool,
                m_ForwardOcclusionDescriptorSet, m_DDGICaptureOcclusionSet,
                m_ForwardFogFallbackDescriptorSet, m_DisabledFogConstantBuffer.GetCBV(),
                m_DefaultDescriptorSet, m_LightBuffer.GetCBV(),
                m_ShadowPass->GetCascadedShadows().GetConstantsCBV(), m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
                m_ReflectionProbeBuffer.GetCBV(), activeProbeSRVs,
                hasSkyDraw, m_SkyboxDescriptorSet};
            if (!m_DDGIPass->BuildPlan(viewCtx, world, prevDDGI, ddgiHash, giFrame, sceneConstants,
                    hasSkyDraw ? &skyboxBase : nullptr, hasSkyDraw, viewTargets.get(), std::move(ddgiDraws), ddgiPlan) ||
                ddgiPlan.ResetSeed != ddgiResetSeed ||
                !m_DDGIPass->PrepareGraphBindings(graph, ddgiPlan, graphBindings)) {
                return fail();
            }
            if (ddgiPlan.ResetSeed && !uniform("DDGISeed", sizeof(RHIDDGIConstants))) return fail();
            if (!uniform("DDGIUpdate", sizeof(RHIDDGIConstants))) return fail();
            m_LastGIFrame.IrradianceAvailable = true;
            m_LastGIFrame.VisibilityAvailable = true;
            m_LastGIFrame.SamplingEnabled = true;
            m_LastGIFrame.UpdatedProbeCount = ddgiPlan.UpdateCount;
            m_LastGIFrame.ProbeCursor = ddgiPlan.StartProbeCursor;
            m_LastGIFrame.Diagnostic = ddgiPlan.ResetSeed
                ? "ddgi_experimental_seeded_and_sampling: world-space capture + diffuse GI active"
                : "ddgi_experimental_active: world-space capture + diffuse GI sampling";
            return {};
        });

        addPass("OpaqueAndSky", [&](const RenderPassContext&) -> RenderPassResult {
            if (!beginPass("OpaqueAndSky")) return fail();
            const bool reflectionMRT = useSSR || usePlanarResolve;
            const bool sssMRT = useSSS;
            auto opaqueRendering = renderingDesc;
            nri::AttachmentDesc opaqueAttachments[6]{colorAttachment};
            if (reflectionMRT || sssMRT) {
                uint32_t attCount = 1;
                if (reflectionMRT) {
                    opaqueAttachments[attCount].descriptor = viewTargets->Get(RHIViewTarget::ReflectionEnvironment)->GetRTV();
                    opaqueAttachments[attCount].loadOp = nri::LoadOp::CLEAR;
                    opaqueAttachments[attCount].storeOp = nri::StoreOp::STORE;
                    opaqueAttachments[attCount].clearValue.color.f = {0.0f, 0.0f, 0.0f, -1.0f};
                    ++attCount;
                    opaqueAttachments[attCount].descriptor = viewTargets->Get(RHIViewTarget::ReflectionResponse)->GetRTV();
                    opaqueAttachments[attCount].loadOp = nri::LoadOp::CLEAR;
                    opaqueAttachments[attCount].storeOp = nri::StoreOp::STORE;
                    opaqueAttachments[attCount].clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
                    ++attCount;
                }
                if (sssMRT) {
                    for (const auto* target : {viewTargets->GetSubsurfaceDiffuse(), viewTargets->GetSubsurfaceControl(),
                                               viewTargets->GetSubsurfaceCrisp()}) {
                        auto& attachment = opaqueAttachments[attCount++];
                        attachment.descriptor = target->GetRTV();
                        attachment.loadOp = nri::LoadOp::CLEAR;
                        attachment.storeOp = nri::StoreOp::STORE;
                        attachment.clearValue.color.f = {0.0f, 0.0f, 0.0f, 0.0f};
                    }
                }
                opaqueRendering.colors = opaqueAttachments;
                opaqueRendering.colorNum = attCount;
            }
            beginRendering(opaqueRendering);
            Commands().SetViewport(vp);
            Commands().SetScissor(scissor);
            // Bind Graphics Pipeline & Layout matching active color & depth formats and sample count
            if (!reflectionMRT && !sssMRT) Commands().SetPipeline(activePipeline);
            Commands().SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);

            // Bind Root Descriptors: [0] SceneConstants (b1), [1] MultiLightBuffer (b2)
            if (m_SceneConstantBuffer.IsValid() && m_SceneConstantBuffer.GetCBV()) {
                Commands().SetRootDescriptor(0, m_SceneConstantBuffer.GetCBV());
            }
            if (m_LightBuffer.IsValid() && m_LightBuffer.GetCBV()) {
                Commands().SetRootDescriptor(1, m_LightBuffer.GetCBV());
            }

            Commands().SetRootDescriptor(3,m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
            Commands().SetRootDescriptor(4,m_ShadowPass->GetLocalShadows().GetConstantsCBV());
            Commands().SetRootDescriptor(5,m_ReflectionProbeBuffer.GetCBV());
            activeForwardFogCBV = m_DisabledFogConstantBuffer.GetCBV();
            activeForwardFogSet = m_ForwardFogFallbackDescriptorSet;
            Commands().SetRootDescriptor(6, activeForwardFogCBV);
            Commands().SetRootDescriptor(7, activeForwardDDGICBV);

            // Bind Descriptor Pool & Material Descriptor Set (Space 1: 6 PBR textures + 16x Aniso Sampler)
            if (m_DescriptorPool.IsValid()) {
                m_DescriptorPool.Bind(Commands().GetNative());
                if (m_DefaultDescriptorSet && !bindDescriptorSet(0, m_DefaultDescriptorSet)) {
                    endRendering();
                    return fail();
                }
            }

            std::sort(drawList.OpaqueQueue.begin(), drawList.OpaqueQueue.end(), [](const Passes::DrawItem& a, const Passes::DrawItem& b) {
                return a.RenderQueue < b.RenderQueue;
            });
            // 4a. Render Opaque & Cutout Queue
            for (auto& item : drawList.OpaqueQueue) {
                renderDrawItem(item);
                if (drawFailed) { endRendering(); return fail(); }
            }

            if (!RenderSkybox()) { endRendering(); return fail(); }
            endRendering();

            return {};
        }, [&](RenderGraph& graph) {
            auto opaqueUses=attachments(Load::Clear);
            if (useSSR || usePlanarResolve) {
                opaqueUses.push_back({reflectionEnvironment,Layout::ColorAttachment,Access::Write,Load::Clear});
                opaqueUses.push_back({reflectionResponse,Layout::ColorAttachment,Access::Write,Load::Clear});
            }
            if (useSSS) {
                opaqueUses.push_back({sssDiffuseRes,Layout::ColorAttachment,Access::Write,Load::Clear});
                opaqueUses.push_back({sssControlRes,Layout::ColorAttachment,Access::Write,Load::Clear});
                opaqueUses.push_back({sssCrispRes,Layout::ColorAttachment,Access::Write,Load::Clear});
            }
            if(localAtlas)opaqueUses.push_back({localShadows,Layout::ShaderResource});
            if (shadowAtlas) opaqueUses.push_back({shadows,Layout::ShaderResource});
            if (useDDGI) {
                opaqueUses.push_back({ddgiOutput, Layout::ShaderResource});
                opaqueUses.push_back({ddgiDistanceOutput, Layout::ShaderResource});
            }
            graph.AddPass("OpaqueAndSky", std::move(opaqueUses));
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (auto res = buildAndPrepareSceneQueues(); !res) return res;
            auto declareForwardPass = [&](const char* pass) {
                if (!graph.DeclareRead(pass, m_ForwardOcclusionDescriptorSet)) return false;
                for (auto* cbv : {m_SceneConstantBuffer.GetCBV(), m_LightBuffer.GetCBV(),
                    m_ShadowPass->GetCascadedShadows().GetConstantsCBV(), m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
                    m_ReflectionProbeBuffer.GetCBV(), activeForwardDDGICBV})
                    if (!graph.DeclareRead(pass,cbv)) return false;
                for (uint32_t slot = 0; slot < MaxActiveReflectionProbes; ++slot) {
                    const auto& probeTex = m_ActiveReflectionProbePrefilters[slot];
                    if (probeTex && probeTex->IsValid() && !IsCaptureFeedbackTexture(*probeTex)) {
                        if (!graph.DeclareRead(pass, probeTex->GetSRV())) return false;
                    }
                }
                return true;
            };
            if (!declareForwardPass("OpaqueAndSky")) return fail();
            if (!graph.DeclareRead("OpaqueAndSky", m_ForwardFogFallbackDescriptorSet) ||
                !graph.DeclareRead("OpaqueAndSky", m_DisabledFogConstantBuffer.GetCBV())) return fail();
            if (allowCaptureTransparent && !declareForwardPass("Transparent")) return fail();
            if (allowCaptureTransparent) {
                if (useFog && !drawList.TransparentQueue.empty()) {
                    auto& resources = m_Device->GetResources();
                    nri::DescriptorSet* chosenSet = nullptr;
                    for (auto* candidate : m_ForwardFogSets) {
                        if (!candidate) continue;
                        auto lease = resources.AcquireNative(candidate);
                        if (lease.IsLive() && !resources.IsInUse(lease)) {
                            chosenSet = candidate;
                            break;
                        }
                    }
                    if (!chosenSet) {
                        chosenSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 2);
                        if (chosenSet) m_ForwardFogSets.push_back(chosenSet);
                    }
                    if (!chosenSet ||
                        !graph.DeclareRead("Transparent", transparentFogCBV) ||
                        !m_DescriptorPool.UpdateTexture(chosenSet, 0, 0, froxelIntegratedTex->GetSRV()) ||
                        !m_DescriptorPool.UpdateTexture(chosenSet, 1, 0, resolvedFogMediaTex->GetSRV()) ||
                        !graph.DeclareRead("Transparent", chosenSet)) return fail();
                    transparentFogSet = chosenSet;
                } else {
                    if (!graph.DeclareRead("Transparent", m_ForwardFogFallbackDescriptorSet) ||
                        !graph.DeclareRead("Transparent", m_DisabledFogConstantBuffer.GetCBV())) return fail();
                }
            }
            if (!graph.DeclareRead("OpaqueAndSky",m_DefaultDescriptorSet)) return fail();
            if (settings.EnableSkybox && m_SkyboxPipeline && lighting.Environment &&
                (!graph.DeclareRead("OpaqueAndSky",m_SkyboxDescriptorSet) ||
                 !graph.DeclareRead("OpaqueAndSky",m_SkyboxConstantBuffer.GetCBV()))) return fail();
            if (useSurfaceNormal &&
                !m_GeometrySurfacePass->PrepareSurfaceNormal(graph, *m_Device, normalPassName, drawList, *m_DrawListBuilder,
                                                             m_DefaultDescriptorSet, m_SceneConstantBuffer.GetCBV())) {
                return fail();
            }
            return {};
        }, [&](const RenderPassContext&) -> RenderPassResult {
            // Configure runs before graph declaration. A raw custom shader may
            // not export the terms needed for a correct reflection/SSS replacement.
            m_DrawListBuilder->FilterCustomCapabilities(
                world, m_CustomProgramCache, *m_Device,
                useSSR, usePlanarResolve, useSSS, useSurfaceNormal,
                m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid() && geometrySurfaceReady,
                viewCtx);
            return {};
        });

        if (!useGTAO) registerSurfaceNormal();

        addPass("MotionVectors", [&](const RenderPassContext&) -> RenderPassResult {
            if (!useVelocity) return {};
            const Passes::MotionVectorsRecordInputs velInputs{
                &drawList, m_DrawListBuilder.get(),
                velocityTex, motionPreviousDepth, sceneDepthDSV,
                m_CurrentDepthFormat, width, height, reverseWinding,
                viewProjZO, unjitteredViewProjZO, temporalSelection,
                &m_DescriptorPool, m_DefaultDescriptorSet, m_LastDrawCallCount};
            if (!m_GeometrySurfacePass->RecordMotionVectors(Commands(), viewCtx, velInputs, frameOps)) return fail();
            return {};
        }, [&](RenderGraph& graph) {
            if (useVelocity) {
                Passes::GeometrySurfacePass::DeclareMotionVectors(graph, sceneDepth, velocityTarget, motionDepth);
            }
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (auto res = buildAndPrepareSceneQueues(); !res) return res;
            if (!useVelocity) return {};
            RHIBuffer* velUniform = nullptr;
            if (!m_GeometrySurfacePass->PrepareMotionVectors(graph, *m_Device, viewCtx, drawList, *m_DrawListBuilder,
                                                             m_DefaultDescriptorSet, velUniform) ||
                !passUniforms.emplace("MotionVectors", velUniform).second) {
                return fail();
            }
            return {};
        });

        addPass("SubsurfaceScatteringPass", [&](const RenderPassContext&) -> RenderPassResult {
            if (!useSSS) return {};
            const Passes::PassRecordOps ops{
                beginPass, passUniform,
                [&](uint32_t index, nri::DescriptorSet* set, nri::BindPoint bindPoint) {
                    return bindDescriptorSet(index, set, bindPoint);
                }, beginRendering, endRendering};
            if (!m_SubsurfaceScatteringPass->Record(Commands(),
                {settings, viewTargets, projZO, sceneTargetTexture, sceneDepthTexture,
                 sceneTargetRTV, sssCompositePipeline, width, height,
                 m_OpaqueSceneColor, m_OpaqueSceneDepth, m_OpaqueSceneNormal}, ops)) {
                return fail();
            }
            return {};
        }, [&](RenderGraph& graph) {
            if (useSSS) {
                Passes::SubsurfaceScatteringPass::Declare(graph,
                    {sceneColor, sssInput, sceneDepth, sssDepth, sceneNormal,
                     sssDiffuseRes, sssControlRes, sssCrispRes, sssTempRes});
            }
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (useSSS && (!uniform("SSSBlurH", sizeof(RHISSSConstants)) ||
                           !uniform("SSSBlurV", sizeof(RHISSSConstants)))) {
                return fail();
            }
            return {};
        });

        addPass("ScreenSpaceReflectionPass", [&](const RenderPassContext&) -> RenderPassResult {
            // 7.6. Screen-Space Reflections with probe fallback (and optional Hi-Z visualization).
            const Passes::PassRecordOps ops{
                beginPass, passUniform,
                [&](uint32_t index, nri::DescriptorSet* set, nri::BindPoint bindPoint) {
                    return bindDescriptorSet(index, set, bindPoint);
                }, beginRendering, endRendering};
            if (useSSR) {
                if (!m_SSRPass->Record(Commands(),
                    {camera, settings, viewTargets, projZO, sceneTargetTexture, sceneDepthTexture,
                     sceneTargetRTV, sceneTargetFormat, width, height, dispatchCount,
                     m_HiZPass.get(), m_OpaqueSceneColor, m_OpaqueSceneDepth, m_OpaqueSceneNormal,
                     m_ScreenStorageTarget,
                     m_HasActiveReflectionProbe ? &m_ActiveReflectionProbe : nullptr}, ops))
                    return fail();
            } else if (useHiZVisual) {
                if (!beginPass("HiZCopy")) return fail();
                Commands().CopyTexture(*m_OpaqueSceneDepth->GetNative(), nullptr, *sceneDepthTexture, nullptr);
                if (!m_HiZPass->Record(Commands(), {m_OpaqueSceneDepth, viewTargets, dispatchCount}, ops)) return fail();
            }
            if (useHiZVisual && !m_HiZPass->RecordVisualization(
                Commands(), {viewTargets, sceneTargetRTV, sceneTargetFormat, width, height, visLevel}, ops)) {
                return fail();
            }

            return {};
        }, [&](RenderGraph& graph) {
            if (useSSR) {
                m_SSRPass->Declare(graph, {sceneColor, ssrInput, sceneDepth,
                    ssrDepth, sceneNormal, ssrStorage, hizResources, ssrColorResources,
                    reflectionEnvironment, reflectionResponse});
            } else if (useHiZVisual) {
                graph.AddPass("HiZCopy", {
                    {sceneDepth, Layout::CopySource}, {ssrDepth, Layout::CopyDest, Access::Write}});
                m_HiZPass->Declare(graph, {ssrDepth, hizResources});
            }
            if (useHiZVisual) {
                m_HiZPass->DeclareVisualization(graph, {hizResources[visLevel], sceneColor});
            }
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (useSSR) {
                if (!uniform("SSRCompute",sizeof(RHISSRConstants)) || !uniform("SSRApply",sizeof(RHISSRConstants))) return fail();
                for (uint32_t i=0; i<hizResources.size(); ++i) if (!uniform("HiZ"+std::to_string(i),sizeof(RHIHiZConstants))) return fail();
                for (uint32_t i=0; i<ssrColorResources.size(); ++i) if (!uniform("SSRColor"+std::to_string(i),sizeof(RHIHiZConstants))) return fail();
            } else if (useHiZVisual) {
                for (uint32_t i=0; i<hizResources.size(); ++i) if (!uniform("HiZ"+std::to_string(i),sizeof(RHIHiZConstants))) return fail();
            }
            if (useHiZVisual) {
                if (!m_HiZPass->GetOrCreateVisualizePipeline(sceneTargetFormat) || !uniform("HiZVisualize", sizeof(RHIHiZConstants))) return fail();
            }
            return {};
        });

        addPass("PlanarReflectionPass", [&](const RenderPassContext&) -> RenderPassResult {
            if (!usePlanarResolve) return {};
            const Passes::PassRecordOps ops{
                beginPass, passUniform,
                [&](uint32_t index, nri::DescriptorSet* set, nri::BindPoint bindPoint) {
                    return bindDescriptorSet(index, set, bindPoint);
                }, beginRendering, endRendering};
            if (!m_PlanarReflectionPass->Record(Commands(),
                {camera, settings, m_PlanarViewCache->Resolve.Reflector,
                 m_PlanarViewCache->Resolve.ReflectedViewProj, projZO, viewTargets,
                 sceneTargetTexture, sceneDepthTexture, sceneTargetRTV, sceneTargetFormat,
                 width, height, !useSSR, !useSSR && !useHiZVisual,
                 m_OpaqueSceneColor, m_OpaqueSceneDepth, m_OpaqueSceneNormal, m_LastDrawCallCount}, ops)) {
                return fail();
            }
            return {};
        }, [&](RenderGraph& graph) {
            if (usePlanarResolve) {
                m_PlanarReflectionPass->Declare(graph, {
                    sceneColor, ssrInput, sceneDepth, ssrDepth,
                    sceneNormal, reflectionEnvironment, reflectionResponse, planarColorResource,
                    !useSSR, !useSSR && !useHiZVisual});
            }
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (usePlanarResolve && !uniform("PlanarResolve", sizeof(RHIPlanarReflectionConstants))) return fail();
            return {};
        });

        // 7.7. Volumetric fog and atmospheric media composite opaque + sky before transparent/particle depth interaction.
        auto observeMaterialGeneration = [&] {
            m_DrawListBuilder->ObserveMaterialGeneration(
                drawList, allowCaptureTransparent, viewCtx, useTAA, jitterX, jitterY, temporalSelection);
        };
        addPass("FroxelFogPass", [&](const RenderPassContext&) -> RenderPassResult {
            observeMaterialGeneration();
            if (useFog) {
                const Passes::PassRecordOps ops{
                    beginPass, passUniform,
                    [&](uint32_t index, nri::DescriptorSet* set, nri::BindPoint bindPoint) {
                        return bindDescriptorSet(index, set, bindPoint);
                    }, beginRendering, endRendering};
                const bool reuseFog = fogHistoryRead && viewCtx.GetFroxelHistory().Valid;
                auto fogPassConstants = activeFogConstants;
                if (!reuseFog) fogPassConstants.TemporalParams.x = 0.0f;
                if (!m_FroxelFogPass->Record(Commands(),
                    {fogPassConstants, viewTargets,
                     reuseFog ? fogHistoryRead : nullptr, fogHistoryWrite,
                     sceneTargetTexture, sceneDepthTexture, sceneTargetRTV, sceneTargetFormat,
                     width, height, dispatchCount,
                     m_OpaqueSceneColor, m_OpaqueSceneDepth,
                     m_LightBuffer.GetCBV(),
                     m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
                     m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
                     m_ShadowPass->GetCascadedShadows().GetSampledAtlas(),
                     m_ShadowPass->GetLocalShadows().GetSampledAtlas()}, ops))
                    return fail();
            }

            return {};
        }, [&](RenderGraph& graph) {
            if (useFog) {
                Passes::FroxelFogPass::Declare(graph, {
                    sceneColor, fogInput, sceneDepth, fogDepth, fogScattering, fogIntegrated,
                    shadows, localShadows, injectFogShadows && shadowAtlas, injectFogShadows && localAtlas,
                    fogHistoryInput, fogHistoryOutput, fogHistoryWrite != nullptr, fogHistoryRead != nullptr});
            }
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (useFog && (!uniform("FogInject", sizeof(RHIVolumetricFogConstants)) ||
                !uniform("FogIntegrate", sizeof(RHIVolumetricFogConstants)) ||
                !uniform("FogApply", sizeof(RHIVolumetricFogConstants)) ||
                !graph.DeclareRead("FogInject", m_LightBuffer.GetCBV()))) return fail();
            if (fogReprojectUniform && !declareUniform("FogReproject", fogReprojectUniform)) return fail();
            if (useFog && injectFogShadows &&
                (!graph.DeclareRead("FogInject", m_ShadowPass->GetCascadedShadows().GetConstantsCBV()) ||
                 !graph.DeclareRead("FogInject", m_ShadowPass->GetLocalShadows().GetConstantsCBV()))) return fail();
            return {};
        });

        if (allowCaptureTransparent) {
        addPass("Transparent", [&](const RenderPassContext&) -> RenderPassResult {
            if (copyRefraction) {
                if (!beginPass("RefractionCopy")) return fail();
                Commands().CopyTexture(*m_OpaqueSceneColor->GetNative(), nullptr, *sceneTargetTexture, nullptr);
                Commands().CopyTexture(*m_OpaqueSceneDepth->GetNative(), nullptr, *sceneDepthTexture, nullptr);
            }
            if (!beginPass("Transparent")) return fail();
            if (useFog && !drawList.TransparentQueue.empty()) {
                activeForwardFogCBV = transparentFogCBV;
                activeForwardFogSet = transparentFogSet;
            } else {
                activeForwardFogCBV = m_DisabledFogConstantBuffer.GetCBV();
                activeForwardFogSet = m_ForwardFogFallbackDescriptorSet;
            }
            colorAttachment.loadOp = nri::LoadOp::LOAD;
            depthAttachment.loadOp = nri::LoadOp::LOAD;
            if (sceneDepthDSV) renderingDesc.depth = depthAttachment;
            beginRendering(renderingDesc);
            Commands().SetViewport(vp);
            Commands().SetScissor(scissor);
            // Skybox changes the entire binding layout. Restore all built-in
            // receiver state before transparent or custom material draws.
            Commands().SetPipelineLayout(nri::BindPoint::GRAPHICS,m_PipelineLayout);
            m_DescriptorPool.Bind(Commands().GetNative());
            Commands().SetRootDescriptor(0,m_SceneConstantBuffer.GetCBV());
            Commands().SetRootDescriptor(1,m_LightBuffer.GetCBV());
            Commands().SetRootDescriptor(3,m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
            Commands().SetRootDescriptor(4,m_ShadowPass->GetLocalShadows().GetConstantsCBV());
            Commands().SetRootDescriptor(5,m_ReflectionProbeBuffer.GetCBV());
            Commands().SetRootDescriptor(6,activeForwardFogCBV);
            Commands().SetRootDescriptor(7,activeForwardDDGICBV);

            // 4b. Render Transparent & Additive Queue (Sorted Back-to-Front)
            if (!drawList.TransparentQueue.empty()) {
                std::sort(drawList.TransparentQueue.begin(), drawList.TransparentQueue.end(), [](const Passes::DrawItem& a, const Passes::DrawItem& b) {
                    return a.RenderQueue == b.RenderQueue ? a.DistanceSq > b.DistanceSq : a.RenderQueue < b.RenderQueue;
                });
                for (auto& item : drawList.TransparentQueue) {
                    renderDrawItem(item);
                    if (drawFailed) { endRendering(); return fail(); }
                }
            }

            endRendering();
            return {};
        }, [&](RenderGraph& graph) {
            if (copyRefraction) graph.AddPass("RefractionCopy", {
                {sceneColor,Layout::CopySource}, {sceneDepth,Layout::CopySource},
                {opaqueColor,Layout::CopyDest,Access::Write}, {opaqueDepth,Layout::CopyDest,Access::Write}});
            auto transparentUses = attachments(Load::Load);
            if(localAtlas)transparentUses.push_back({localShadows,Layout::ShaderResource});
            if (shadowAtlas) transparentUses.push_back({shadows,Layout::ShaderResource});
            if (copyRefraction) {
                transparentUses.push_back({opaqueColor,Layout::ShaderResource});
                transparentUses.push_back({opaqueDepth,Layout::ShaderResource});
            }
            if (useFog) {
                transparentUses.push_back({fogIntegrated,Layout::ShaderResource});
                transparentUses.push_back({fogResolved,Layout::ShaderResource});
            }
            if (useDDGI) {
                transparentUses.push_back({ddgiOutput, Layout::ShaderResource});
                transparentUses.push_back({ddgiDistanceOutput, Layout::ShaderResource});
            }
            graph.AddPass("Transparent", std::move(transparentUses));
        });
        }

        const bool hasPhysicsDebug = m_PhysicsDebugRenderer && ((settings.ShowPhysicsDebug && physicsScene) || HasAnyDebugLines(world));
        const bool deferPhysicsDebugOverlay = hasPhysicsDebug && (useTAA || useAutoExposure || useBloom);
        if (allowCaptureParticlesAndOverlays || useMSAA) {
        addPass("ParticlesAndResolve", [&](const RenderPassContext&) -> RenderPassResult {
            if (copyParticleDepth) {
                if (!beginPass("ParticleDepthCopy")) return fail();
                Commands().CopyTexture(*m_ParticleSceneDepth->GetNative(), nullptr, *sceneDepthTexture, nullptr);
            }
            if (!beginPass("ParticlesAndPhysics")) return fail();
            beginRendering(renderingDesc);
            // Particle simulation remains external to rendering; only owned batches
            // and the declared depth snapshot are consumed here.
            if (settings.EnableParticles && m_ParticleRenderer && !world.Particles.empty()) {
                m_ParticleRenderer->ResetMetrics();
                RHITexture* particleDepth = copyParticleDepth ? m_ParticleSceneDepth : nullptr;
                // MSAA uses depth testing with soft intersections disabled until a compatible depth resolve exists.
                m_ParticleRenderer->SetVolumetricFog(
                    useFog ? transparentFogCBV : nullptr,
                    useFog ? froxelIntegratedTex : nullptr,
                    useFog ? resolvedFogMediaTex : nullptr);
                m_ParticleRenderer->Begin(Commands(), camera, sceneTargetFormat, m_CurrentDepthFormat, activeSampleCount);
                m_ParticleRenderer->SetSceneDepth(particleDepth, width, height);
                for (const auto& prepared : preparedParticles) {
                    const auto& batch=prepared.Batch;
                    const auto& effective=prepared.Material;
                    const auto& texture=prepared.Texture;
                    const auto& normal=prepared.Normal;
                    auto config = batch->Config;
                    config.BlendMode = effective.BlendMode; config.LightingEnabled = effective.LightingEnabled;
                    config.WrapLighting = effective.WrapLighting; config.ScatteringFactor = effective.ScatteringFactor;
                    config.NormalMapStrength = effective.NormalMapStrength;
                    if (!m_ParticleRenderer->Render(Commands(), batch->Pool, config, texture.get(), normal.get(), config.SoftnessDistance,
                        batch->Position, batch->Rotation, batch->Scale, &effective)) {
                        m_ParticleRenderer->End(); endRendering();
                        return RenderPassResult::Failed("particle upload or recording failed");
                    }
                }
                m_ParticleRenderer->End();
                m_LastDrawCallCount += m_ParticleRenderer->GetDrawCallCount();
            }

            // 6.5. Jolt Physics Debug Wireframe Pass (Colliders, wheel suspension raycasts, bounds)
            if (!deferPhysicsDebugOverlay && hasPhysicsDebug) {
                PhysicsScene* activePhysics = physicsScene;
                {
                    m_PhysicsDebugRenderer->Begin(camera.GetPosition(),
                                                 unjitteredViewProjZO,
                                                 sceneTargetFormat,
                                                 m_CurrentDepthFormat,
                                                 activeSampleCount,
                                                 true,
                                                 settings.PhysicsDepthBias,
                                                 settings.PhysicsAlphaMultiplier);

                    if (settings.ShowPhysicsDebug && activePhysics) activePhysics->DrawDebug(*m_PhysicsDebugRenderer, settings.PhysicsDrawSettings);
                    ForEachDebugLine(world, [&](const RenderDebugLine& line) {
                        m_PhysicsDebugRenderer->DrawLineSegment(line.From, line.To, line.Color);
                    });

                    if (!m_PhysicsDebugRenderer->End(Commands())) {
                        endRendering(); return RenderPassResult::Failed("physics debug upload or recording failed");
                    }
                    m_LastDrawCallCount += m_PhysicsDebugRenderer->GetDrawCallCount();
                }
            }

            // 7. End Scene Rendering Pass
            endRendering();

            // 7. Resolve Hardware MSAA if enabled
            if (useMSAA && m_MSAAColorTarget && m_MSAAColorTarget->IsValid()) {
                nri::Texture* resolveDstTexture = colorTarget;
                if (useToneMap) {
                    resolveDstTexture = m_IntermediateHDRTarget->GetNative();
                } else if (useFXAA) {
                    resolveDstTexture = m_IntermediateFXAATarget->GetNative();
                }

                if (!beginPass("Resolve")) return fail();
                Commands().ResolveTexture(resolveDstTexture, m_MSAAColorTarget->GetNative(), nri::ResolveOp::AVERAGE);
            }

            return {};
        }, [&](RenderGraph& graph) {
            if (copyParticleDepth) graph.AddPass("ParticleDepthCopy", {
                {sceneDepth,Layout::CopySource}, {particleDepthImage,Layout::CopyDest,Access::Write}});
            auto overlayUses = attachments(Load::Load);
            if (copyParticleDepth) overlayUses.push_back({particleDepthImage,Layout::ShaderResource});
            if (useFog && settings.EnableParticles && m_ParticleRenderer && !world.Particles.empty()) {
                overlayUses.push_back({fogIntegrated,Layout::ShaderResource});
                overlayUses.push_back({fogResolved,Layout::ShaderResource});
            }
            graph.AddPass("ParticlesAndPhysics", std::move(overlayUses));
            if (useMSAA) graph.AddPass("Resolve", {
                {sceneColor,Layout::ResolveSource}, {useToneMap ? hdr : fxaa,Layout::ResolveDest,Access::Write}});
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (settings.EnableParticles && m_ParticleRenderer) {
                m_ParticleRenderer->SetVolumetricFog(
                    useFog ? transparentFogCBV : nullptr,
                    useFog ? froxelIntegratedTex : nullptr,
                    useFog ? resolvedFogMediaTex : nullptr);
                m_ParticleRenderer->BeginPreparation();
                for (const auto& batch : world.Particles) {
                    if (!batch) return RenderPassResult::Failed("null particle snapshot");
                    auto effective=batch->MaterialResolved?batch->Material:ParticleMaterialAdapter::Resolve(batch->Config,batch->Resources);
                    auto texture=effective.UseTexture?m_MaterialTextures.Get(effective.TexturePath,true):nullptr;
                    auto normal=effective.UseNormalMap?m_MaterialTextures.Get(effective.NormalMapPath,false):nullptr;
                    if (!m_ParticleRenderer->PrepareInputs(graph,"ParticlesAndPhysics",batch->Pool,
                        texture?texture->GetSRV():nullptr,normal?normal->GetSRV():nullptr,
                        copyParticleDepth?m_ParticleSceneDepth->GetSRV():nullptr,
                        useReactive ? std::string_view("ReactiveMask") : std::string_view{})) return fail();
                    preparedParticles.push_back({batch,std::move(effective),std::move(texture),std::move(normal)});
                }
            }
            if (!deferPhysicsDebugOverlay && hasPhysicsDebug) {
                if (!graph.DeclareRead("ParticlesAndPhysics",m_PhysicsDebugRenderer->GetConstantBuffer().GetCBV()) ||
                    !graph.DeclareBuffer("ParticlesAndPhysics",m_PhysicsDebugRenderer->GetVertexBuffer().AcquireLease(),RHIAccess::VertexBuffer)) return fail();
            }
            return {};
        });
        }

        if (useReactive) {
        addPass("ReactiveMask", [&](const RenderPassContext&) -> RenderPassResult {
            const Passes::ReactiveMaskRecordInputs reactInputs{
                &drawList, m_DrawListBuilder.get(),
                reactiveTex, sceneDepthDSV, m_CurrentDepthFormat,
                activeSampleCount, width, height, reverseWinding,
                settings.EnableParticles, !preparedParticles.empty(), m_ParticleRenderer.get(),
                viewProjZO, unjitteredViewProjZO,
                &m_DescriptorPool, m_DefaultDescriptorSet, m_LastDrawCallCount};
            if (!m_GeometrySurfacePass->RecordReactiveMask(Commands(), reactInputs, frameOps)) return fail();
            return {};
        }, [&](RenderGraph& graph) {
            Passes::GeometrySurfacePass::DeclareReactiveMask(graph, sceneDepth, reactiveTarget);
        }, [&](const RenderPassContext&) -> RenderPassResult {
            RHIBuffer* reactUniform = nullptr;
            if (!m_GeometrySurfacePass->PrepareReactiveMask(graph, *m_Device, viewCtx, drawList, *m_DrawListBuilder,
                                                            m_DefaultDescriptorSet, reactUniform) ||
                !passUniforms.emplace("ReactiveMask", reactUniform).second) {
                return fail();
            }
            return {};
        });
        }

        addPass("PostProcessPass", [&](const RenderPassContext&) -> RenderPassResult {
            const Passes::PassRecordOps postOps{
                beginPass, passUniform,
                [&](uint32_t index, nri::DescriptorSet* set, nri::BindPoint bindPoint) {
                    return bindDescriptorSet(index, set, bindPoint);
                }, beginRendering, endRendering};
            if (!m_PostProcessPass->Record(Commands(),
                {settings, viewTargets, temporalSelection, viewProjZO, unjitteredViewProjZO,
                 viewCtx.Temporal().GetPreviousUnjitteredViewProjection(),
                 sceneTargetTexture, sceneTargetRTV, colorTarget, colorRTV,
                 sceneTargetFormat, m_CurrentColorFormat, width, height,
                 jitterX, jitterY, view.DeltaTime, resetAutoExposure,
                 useBloom, useAutoExposure, useTAA, useVelocity, useReactive, useToneMap, useFXAA && !useTAA,
                 historyRead, historyWrite, velocityTex, reactiveTex, historyDepth, motionPreviousDepth,
                 m_OpaqueSceneColor, m_OpaqueSceneDepth, m_IntermediateHDRTarget, m_IntermediateFXAATarget,
                 sceneDepthTexture, dispatchCount, m_LastDrawCallCount}, postOps)) return fail();

            return {};
        }, [&](RenderGraph& graph) {
            Passes::PostProcessPass::Declare(graph, {sceneColor, sceneDepth, output, hdr, fxaa,
                bloomInput, exposureInput, exposureHistogram, exposureOutput,
                taaColor, taaDepth, velocityTarget, reactiveTarget, taaHistoryRead, taaHistoryWrite,
                taaHistoryDepth, motionDepth, bloomResources, useBloom, useAutoExposure, useTAA, useVelocity,
                useReactive, useToneMap, useFXAA && !useTAA, resetAutoExposure});
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (useBloom) {
                if (!uniform("BloomApply",sizeof(RHIBloomConstants))) return fail();
                for (uint32_t i=0; i<bloomResources.size(); ++i) if (!uniform("BloomDown"+std::to_string(i),sizeof(RHIBloomConstants))) return fail();
                for (int i=static_cast<int>(bloomResources.size())-2; i>=0; --i)
                    if (!uniform("BloomUp"+std::to_string(i),sizeof(RHIBloomConstants))) return fail();
            }
            if (useAutoExposure &&
                (!uniform("AutoExposureHistogramClear",sizeof(RHIExposureConstants)) ||
                 !uniform("AutoExposureHistogram",sizeof(RHIExposureConstants)) ||
                 !uniform("AutoExposure",sizeof(RHIExposureConstants)))) return fail();
            if (useTAA) {
                nri::Descriptor* taaCurrentSRV = (useToneMap && m_IntermediateHDRTarget) ? m_IntermediateHDRTarget->GetSRV() : m_OpaqueSceneColor->GetSRV();
                nri::Descriptor* taaDepthSRV = m_OpaqueSceneDepth->GetSRV();
                nri::Descriptor* taaVelSRV = (useVelocity && velocityTex && velocityTex->IsValid())
                    ? velocityTex->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
                nri::Descriptor* taaReactSRV = (useReactive && reactiveTex && reactiveTex->IsValid())
                    ? reactiveTex->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
                nri::Descriptor* taaMotionPrevSRV = useVelocity ? motionPreviousDepth->GetSRV() : taaDepthSRV;
                auto* taaSet = (taaCurrentSRV && taaDepthSRV && taaVelSRV && taaReactSRV && taaMotionPrevSRV &&
                    m_PostProcessPass->PrepareTAADescriptors(
                        taaCurrentSRV, taaDepthSRV, historyRead->GetSRV(),
                        taaVelSRV, taaReactSRV, historyDepth->GetSRV(), taaMotionPrevSRV))
                    ? m_PostProcessPass->GetTAADescriptorSet() : nullptr;
                if (!taaSet ||
                    !uniform("TAAResolve",sizeof(RHITAAConstants)) ||
                    !graph.DeclareRead("TAAResolve", taaSet) ||
                    !graph.DeclareRead("TAAResolve", taaCurrentSRV) ||
                    !graph.DeclareRead("TAAResolve", taaDepthSRV) ||
                    !graph.DeclareRead("TAAResolve",historyRead->GetSRV()) ||
                    !graph.DeclareRead("TAAResolve",historyDepth->GetSRV()) ||
                    (useVelocity && !graph.DeclareRead("TAAResolve",motionPreviousDepth->GetSRV())) ||
                    !graph.DeclareRead("TAAResolve",taaVelSRV) ||
                    !graph.DeclareRead("TAAResolve",taaReactSRV)) return fail();
            }
            if (useToneMap && !uniform("ToneMapping",sizeof(RHIToneMappingConstants))) return fail();
            if (useToneMap && useAutoExposure &&
                !graph.DeclareRead("ToneMapping",viewTargets->GetExposure()->GetSRV())) return fail();
            if (useFXAA && !useTAA && (!uniform("FXAA",sizeof(RHIFXAAConstants)) ||
                !graph.DeclareRead("FXAA",RHIMaterial::GetDefaultWhiteTexture()->GetSRV()))) return fail();
            return {};
        });

        if (deferPhysicsDebugOverlay) {
        addPass("PhysicsDebugOverlay", [&](const RenderPassContext&) -> RenderPassResult {
            if (!beginPass("PhysicsDebugOverlay")) return fail();

            nri::AttachmentDesc dbgColor = {};
            dbgColor.descriptor = colorRTV;
            dbgColor.loadOp = nri::LoadOp::LOAD;
            dbgColor.storeOp = nri::StoreOp::STORE;
            nri::AttachmentDesc dbgDepth = {};
            dbgDepth.descriptor = sceneDepthDSV;
            dbgDepth.loadOp = nri::LoadOp::LOAD;
            dbgDepth.storeOp = nri::StoreOp::STORE;
            nri::RenderingDesc dbgRender = {};
            dbgRender.colors = &dbgColor;
            dbgRender.colorNum = 1;
            dbgRender.depth = dbgDepth;
            beginRendering(dbgRender);
            nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
            Commands().SetViewport(vp);
            nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height) };
            Commands().SetScissor(scissor);

            m_PhysicsDebugRenderer->Begin(camera.GetPosition(),
                                         unjitteredViewProjZO,
                                         m_CurrentColorFormat,
                                         m_CurrentDepthFormat,
                                         1,
                                         true,
                                         settings.PhysicsDepthBias,
                                         settings.PhysicsAlphaMultiplier);
            PhysicsScene* activePhysics = settings.ShowPhysicsDebug ? physicsScene : nullptr;
            if (settings.ShowPhysicsDebug && activePhysics) activePhysics->DrawDebug(*m_PhysicsDebugRenderer, settings.PhysicsDrawSettings);
            ForEachDebugLine(world, [&](const RenderDebugLine& line) {
                m_PhysicsDebugRenderer->DrawLineSegment(line.From, line.To, line.Color);
            });
            if (!m_PhysicsDebugRenderer->End(Commands())) {
                endRendering(); return fail();
            }
            m_LastDrawCallCount += m_PhysicsDebugRenderer->GetDrawCallCount();
            endRendering();
            return {};
        }, [&](RenderGraph& graph) {
            graph.AddPass("PhysicsDebugOverlay", {
                {output, Layout::ColorAttachment, Access::ReadWrite, Load::Load},
                {sceneDepth, Layout::DepthStencilWrite, Access::Write, Load::Load}});
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (!graph.DeclareRead("PhysicsDebugOverlay", m_PhysicsDebugRenderer->GetConstantBuffer().GetCBV()) ||
                !graph.DeclareBuffer("PhysicsDebugOverlay", m_PhysicsDebugRenderer->GetVertexBuffer().AcquireLease(), RHIAccess::VertexBuffer)) return fail();
            return {};
        });
        }

        if (captureActive) {
            addPass("ReflectionCapturePass", [&](const RenderPassContext&) -> RenderPassResult {
                const Passes::PassRecordOps captureOps{
                    beginPass, passUniform,
                    [&](uint32_t index, nri::DescriptorSet* set, nri::BindPoint bindPoint) {
                        return bindDescriptorSet(index, set, bindPoint);
                    }, beginRendering, endRendering};
                if (!m_ReflectionCapturePass->RecordOrientAndCopy(
                        Commands(),
                        {m_CaptureSession.SourceFace,
                         m_CaptureSession.OrientedFace,
                         m_CaptureSession.CandidateCubemap.get(),
                         m_CaptureSession.FaceIndex,
                         m_CaptureSession.Resolution,
                         m_CaptureSession.FlipHorizontal,
                         dispatchCount},
                        captureOps)) {
                    return fail();
                }
                return {};
            }, [&](RenderGraph& graph) {
                m_ReflectionCapturePass->DeclareOrientAndCopy(
                    graph, {sceneColor, captureOriented, captureCubemap, m_CaptureSession.FlipHorizontal});
            }, [&](const RenderPassContext&) -> RenderPassResult {
                if (m_CaptureSession.FlipHorizontal && !uniform("CaptureOrient", sizeof(RHICubemapCaptureConstants))) {
                    return fail();
                }
                return {};
            });
        }

        addPass("Export", [&](const RenderPassContext&) -> RenderPassResult {
            if (!beginPass("Export")) return fail();
            if (m_ActiveGPUTimestampSlot != static_cast<size_t>(-1)) {
                EndGPUTimestampPass();
                auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
                auto& core = m_Device->GetNRICore();
                core.CmdEndQuery(*Commands().GetNative(), *slot.Pool, 1);
                Commands().TransitionBuffer(slot.Readback.GetNative(), RHIAccess::None, RHIAccess::CopyDest);
                if (!Commands().IsRecording()) return fail();
                core.CmdCopyQueries(*Commands().GetNative(), *slot.Pool, 0, slot.QueryCount,
                    *slot.Readback.GetNative(), 0);
            }

            if (!graph.IsComplete()) return fail();
            return {};
        }, [&](RenderGraph& graph) {
            std::vector<Graph::Use> exports{{output,Layout::ShaderResource}};
            if (sceneDepthDSV) exports.push_back({sceneDepth,Layout::DepthStencilRead});
            if (captureActive) exports.push_back({captureCubemap,Layout::ShaderResource});
            if (useDDGI) {
                exports.push_back({ddgiOutput,Layout::ShaderResource});
                exports.push_back({ddgiDistanceOutput,Layout::ShaderResource});
            }
            graph.AddPass("Export", std::move(exports));
        }, [&](const RenderPassContext&) -> RenderPassResult {
            if (m_ActiveGPUTimestampSlot != static_cast<size_t>(-1) &&
                !graph.DeclareBuffer("Export",m_GPUTimestampSlots[m_ActiveGPUTimestampSlot].Readback.AcquireLease(),
                    RHIAccess::CopyDest,Access::Write)) return fail();
            return {};
        });

        RenderPassContext passContext;
        passContext.World = &world;
        passContext.Camera = &camera;
        passContext.Settings = &settings;
        passContext.View = &viewCtx;
        passContext.Graph = &graph;
        passContext.Commands = &Commands();
        passContext.Capabilities = capabilities;
        const auto frameResult = m_PassScheduler.Execute(passContext, true);
        if (!frameResult) {
            endRendering();
            if (diagnosticsPassActive) viewCtx.Diagnostics().EndPass(DiagnosticStatus::Failed);
            viewCtx.Diagnostics().AddError(m_PassScheduler.GetDiagnostic());
            AXLE_CORE_ERROR("View pass failed: {0}", m_PassScheduler.GetDiagnostic());
            return false;
        }
        if (diagnosticsPassActive) viewCtx.Diagnostics().EndPass();
        graph.EndRecording();
        if (!viewCtx.EndFrameAndSubmit()) {
            AXLE_CORE_ERROR("View command finalization or submit failed");
            return false;
        }
        viewCtx.CommitFroxelHistory(nextFog);
        if (ddgiPlan.Active) {
            if (!ddgiPlan.ResetSeed && ddgiStartMatGen != 0 && viewCtx.GetInput().MaterialGeneration != ddgiStartMatGen) {
                viewCtx.InvalidateDDGIHistory();
            } else {
                DDGIHistoryFrame committed{};
                committed.StateHash = ddgiPlan.StateHash;
                committed.NextProbeCursor = ddgiPlan.NextProbeCursor;
                committed.ProbeCount = ddgiPlan.ProbeCount;
                committed.UpdatedProbeCount = ddgiPlan.UpdateCount;
                committed.Valid = true;
                viewCtx.CommitDDGIHistory(committed);
            }
        } else if (!giFrame.UpdateScheduled) {
            viewCtx.InvalidateDDGIHistory();
        }
        std::vector<std::pair<TemporalObjectKey, glm::mat4>> frameObjectTransforms;
        if (useTAA) {
            frameObjectTransforms.reserve(world.Meshes.size());
            for (const auto& meshInst : world.Meshes) {
                if (meshInst.NativeView && meshInst.NativeView->IsValid()) {
                    frameObjectTransforms.emplace_back(
                        MakeTemporalObjectKey(meshInst.EntityID, meshInst.StableUUID),
                        meshInst.WorldTransform);
                }
            }
        }
        viewCtx.Temporal().Commit(viewProjZO, useTAA, unjitteredViewProjZO);
        viewCtx.CommitTemporalObjectTransforms(frameObjectTransforms, useTAA);
        if (!captureActive && !planarActive) {
            if (useAutoExposure) {
                viewCtx.CommitExposureHistory({true, true});
            } else {
                viewCtx.InvalidateExposureHistory();
            }
        }
        m_ShadowPass->OnSubmitted();
        if (m_PlanarSession.Active) {
            m_PlanarLastCompletion = viewCtx.GetCompletion();
            m_PlanarRenderSucceeded = static_cast<bool>(m_PlanarLastCompletion);
            viewCtx.Diagnostics().SetCounters(m_LastDrawCallCount, dispatchCount);
            return m_PlanarRenderSucceeded;
        }
        if (m_CaptureSession.Active) {
            m_CaptureLastCompletion = viewCtx.GetCompletion();
            m_CaptureRenderSucceeded = static_cast<bool>(m_CaptureLastCompletion);
            viewCtx.Diagnostics().SetCounters(m_LastDrawCallCount, dispatchCount);
            return m_CaptureRenderSucceeded;
        }
        m_LastCompletion = viewCtx.GetCompletion();
        m_LastProductViewCompletion = m_LastCompletion;
        m_LastRenderSucceeded = static_cast<bool>(m_LastCompletion);
        if (m_LastRenderSucceeded && m_ActiveGPUTimestampSlot != static_cast<size_t>(-1)) {
            auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
            slot.Completion = m_LastCompletion;
            slot.Context = &viewCtx;
            slot.Pending = true;
        }
        m_ActiveGPUTimestampSlot = static_cast<size_t>(-1);
        viewCtx.Diagnostics().SetCounters(m_LastDrawCallCount, dispatchCount);
        return m_LastRenderSucceeded;
    }
}
