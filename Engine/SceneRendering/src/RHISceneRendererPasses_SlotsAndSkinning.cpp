#include "RHISceneRendererPasses.hpp"
#include "Passes/CaptureCoordinator.hpp"
#include "Passes/DDGIPass.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/EnvironmentCoordinator.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/VolumetricCloudPass.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/VFXSimulationPass.hpp"
#include "Passes/VFXParticleLightPass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include "Passes/VFXViewPreparePass.hpp"

#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIBindless.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

namespace Kite {
    using namespace RHI;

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
        const auto& inputs = s.inputs;
        const auto& world = inputs.world;
        ViewContext& viewCtx = s.viewCtx;
        const auto& viewTargets = s.viewTargets;
        RenderGraph& graph = s.graph;
        const auto& view = viewCtx.GetInput();
        const auto& camera = view.Camera;
        const auto& settings = view.Settings;
        const uint32_t width = view.Width;
        const uint32_t height = view.Height;

        auto& base = s.base;
        auto& vis = s.vis;
        auto& lt = s.lighting;
        auto& pp = s.post;
        const Graph::Resource output = base.Output;

        vis.Stage1GeomNormalRes = vis.UseDecals
            ? graph.Import("Stage1ReceiverGeomNormal", vis.Stage1GeomNormalTex->GetNative()) : output;
        vis.Stage1LayerMaskRes = vis.UseDecals
            ? graph.Import("Stage1ReceiverLayerMask", vis.Stage1LayerMaskTex->GetNative()) : output;
        vis.DecalDBufferBaseColorRes = vis.UseDecals
            ? graph.Import("DecalDBufferBaseColor", vis.DecalDBufferBaseColorTex->GetNative()) : output;
        vis.DecalDBufferNormalRes = vis.UseDecals
            ? graph.Import("DecalDBufferNormal", vis.DecalDBufferNormalTex->GetNative()) : output;
        vis.DecalDBufferRoughMetalRes = vis.UseDecals
            ? graph.Import("DecalDBufferRoughMetal", vis.DecalDBufferRoughMetalTex->GetNative()) : output;
        vis.DecalCorrespondenceRes = vis.DecalHashActiveThisFrame
            ? graph.Import("DecalCorrespondenceHash", vis.DecalCorrespondenceTex->GetNative()) : output;
        vis.PrevDecalCorrespondenceRes = (vis.DecalHashActiveThisFrame && vis.PrevDecalCorrespondenceTex)
            ? graph.Import("PrevDecalCorrespondenceHash", vis.PrevDecalCorrespondenceTex->GetNative(), true) : output;

        base.FXAA = base.UseFXAA && m_IntermediateFXAATarget
            ? graph.Import("FXAA", m_IntermediateFXAATarget->GetNative()) : output;
        const bool fxaaIsPrimary = !base.UseMSAA && !base.UseToneMap && base.UseFXAA && m_IntermediateFXAATarget;
        base.BaseSceneColorRes = fxaaIsPrimary ? base.FXAA : (base.UseMSAA || !base.UseToneMap ? base.SceneColor : base.HDR);
        base.BaseSceneTargetTexture = fxaaIsPrimary ? m_IntermediateFXAATarget->GetNative() : inputs.sceneTargetTexture;
        base.BaseSceneTargetRTV = fxaaIsPrimary ? m_IntermediateFXAATarget->GetRTV() : inputs.sceneTargetRTV;

        base.OpaqueColor = (m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid())
            ? graph.Import("OpaqueColor", m_OpaqueSceneColor->GetNative()) : output;
        base.OpaqueDepth = (m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid())
            ? graph.Import("OpaqueDepth", m_OpaqueSceneDepth->GetNative()) : base.SceneDepth;
        lt.GTAODepth = (lt.UseGTAO || vis.UseSurfaceNormalPrepass) ? base.OpaqueDepth : base.SceneDepth;
        lt.GTAOStorage = lt.UseGTAO ? graph.Import("GTAOStorage", viewTargets->GetGTAO()->GetNative()) : output;
        lt.GTAOResolvedStorage = lt.UseGTAO ? graph.Import("GTAOResolvedStorage", viewTargets->GetGTAOResolved()->GetNative()) : output;
        lt.SSRStorage = lt.UseSSR ? graph.Import("SSRStorage", m_ScreenStorageTarget->GetNative()) : output;
        lt.ReflectionEnvironment = lt.UseReflectionMRTAtSetup
            ? graph.Import("ReflectionEnvironment", viewTargets->Get(RHIViewTarget::ReflectionEnvironment)->GetNative()) : output;
        lt.ReflectionResponse = lt.UseReflectionMRTAtSetup
            ? graph.Import("ReflectionResponse", viewTargets->Get(RHIViewTarget::ReflectionResponse)->GetNative()) : output;
        lt.SSSDiffuseRes = lt.UseSSS ? graph.Import("SSSDiffuse", viewTargets->GetSubsurfaceDiffuse()->GetNative()) : output;
        lt.SSSControlRes = lt.UseSSS ? graph.Import("SSSControl", viewTargets->GetSubsurfaceControl()->GetNative()) : output;
        lt.SSSCrispRes = lt.UseSSS ? graph.Import("SSSCrisp", viewTargets->GetSubsurfaceCrisp()->GetNative()) : output;
        lt.SSSTempRes = (lt.UseSSS && m_SubsurfaceTempTarget) ? graph.Import("SSSTemp", m_SubsurfaceTempTarget->GetNative()) : output;
        lt.PlanarColorResource = lt.UsePlanarResolve ? graph.Import("PlanarColor", lt.PlanarColorTex->GetNative(), true) : output;

        lt.SSRColorResourceCount = 0u;
        if (lt.UseSSR) {
            for (uint32_t level = 0; level < SSRRaymarchContract::ColorPyramidLevels; ++level) {
                auto* ssrColor = lt.SSRColorTargets[level];
                if (!ssrColor || !ssrColor->IsValid()) return false;
                lt.SSRColorResources[lt.SSRColorResourceCount++] =
                    graph.Import("SSRColor" + std::to_string(level), ssrColor->GetNative());
            }
        }
        lt.HiZResourceCount = 0u;
        if (lt.NeedHiZ) {
            const uint32_t maxLevels = (std::min<uint32_t>)(lt.HiZLevelCount, static_cast<uint32_t>(lt.HiZResources.size()));
            for (uint32_t level = 0; level < maxLevels; ++level) {
                auto* hiz = viewTargets->GetHiZ(level);
                if (!hiz || !hiz->IsValid()) return false;
                lt.HiZResources[lt.HiZResourceCount++] =
                    graph.Import("HiZ" + std::to_string(level), hiz->GetNative());
            }
        }

        if (pp.UseBloom) {
            for (uint32_t level = 0; level < 6u; ++level) {
                auto* bloom = pp.BloomTargets[level];
                if (!bloom || !bloom->IsValid() || !bloom->GetSRV() || !bloom->GetUAV() || !bloom->GetRTV()) return false;
                pp.BloomResources[level] = graph.Import("Bloom" + std::to_string(level), bloom->GetNative());
            }
        }

        lt.DDGIIrradTex = viewTargets ? viewTargets->GetDDGI() : nullptr;
        lt.DDGIDistTex = viewTargets ? viewTargets->GetDDGIDistance() : nullptr;
        const bool isRTDDGI = (inputs.giFrame.EffectiveBackend == DDGIBackendMode::RTDDGI) &&
            m_DDGIPass && m_DDGIPass->SupportsRayTracing();
        nri::Pipeline* ddgiCapturePipeline = (inputs.giFrame.UpdateScheduled && !isRTDDGI)
            ? GetOrCreateDDGICapturePipeline() : nullptr;
        lt.UseDDGI = inputs.giFrame.UpdateScheduled && base.SampleCount == 1 && !base.CaptureActive && !base.PlanarActive &&
            m_DDGIPass && m_DDGIPass->IsInitialized() && (isRTDDGI || ddgiCapturePipeline) &&
            inputs.sceneDepthTexture && inputs.sceneDepthDSV && world.DDGIProbeGrid &&
            lt.DDGIIrradTex && lt.DDGIIrradTex->IsValid() && lt.DDGIIrradTex->GetUAV() && lt.DDGIIrradTex->GetSRV() &&
            lt.DDGIDistTex && lt.DDGIDistTex->IsValid() && lt.DDGIDistTex->GetUAV() && lt.DDGIDistTex->GetSRV() &&
            m_DDGIPass->EnsureScratchTargets();
        if (inputs.giFrame.UpdateScheduled && !lt.UseDDGI) {
            m_LastGIFrame.UpdateScheduled = false;
            m_LastGIFrame.IrradianceAvailable = false;
            m_LastGIFrame.VisibilityAvailable = false;
            m_LastGIFrame.SamplingEnabled = false;
            m_LastGIFrame.Status = GIFrameStatus::Fallback;
            m_LastGIFrame.Diagnostic = "ddgi_native_update_unavailable: IBL diffuse fallback";
            viewCtx.Diagnostics().AddFallback(m_LastGIFrame.Diagnostic);
        }
        lt.DDGIStartMatGen = view.MaterialGeneration;
        lt.DDGIHash = 0ull;
        lt.DDGIScrollStep = {};
        lt.DDGINeedsClearPass = false;
        DDGIHistoryFrame prevDDGI{};
        if (lt.UseDDGI) {
            lt.DDGIHash = DDGIContract::ComputeStateHash(world, settings);
            prevDDGI = viewCtx.GetDDGIHistory();
            if (prevDDGI.StateHash != lt.DDGIHash ||
                prevDDGI.ProbeCount != inputs.giFrame.ProbeCount ||
                prevDDGI.ProbesPerCascade != inputs.giFrame.ProbesPerCascade ||
                prevDDGI.CascadeCount != inputs.giFrame.CascadeCount) {
                prevDDGI = {};
            }
            lt.DDGIScrollStep = DDGIContract::EvaluateCascadeScrollStep(
                *world.DDGIProbeGrid, inputs.giFrame.CascadeCount, camera.GetPosition(), prevDDGI);
        }
        lt.DDGIResetSeed = lt.UseDDGI && !prevDDGI.Valid;
        lt.DDGINeedsClearPass = lt.UseDDGI && (lt.DDGIResetSeed || lt.DDGIScrollStep.AnyInvalidation);
        lt.DDGICaptureColorRes = lt.UseDDGI ? graph.Import("DDGICaptureColor", m_DDGIPass->GetCaptureColor().GetNative()) : output;
        lt.DDGICaptureDepthRes = lt.UseDDGI ? graph.Import("DDGICaptureDepth", m_DDGIPass->GetCaptureDepth().GetNative()) : base.SceneDepth;
        lt.DDGIOutput = lt.UseDDGI ? graph.Import("DDGIOutput", lt.DDGIIrradTex->GetNative(), !lt.DDGIResetSeed) : output;
        lt.DDGIDistanceOutput = lt.UseDDGI ? graph.Import("DDGIDistanceOutput", lt.DDGIDistTex->GetNative(), !lt.DDGIResetSeed) : output;
        if (!lt.UseDDGI && m_DDGIPass) {
            m_DDGIPass->ResetMemoryTelemetry();
        }

        pp.VelocityTex = viewTargets ? viewTargets->GetVelocity() : nullptr;
        pp.MotionPreviousDepth = viewTargets ? viewTargets->Get(RHIViewTarget::MotionPreviousDepth) : nullptr;
        pp.UseVelocity = (settings.EnableTAA || settings.EnableMotionBlur || lt.UseRTReflections ||
                          (viewTargets && viewTargets->GetDesc().EnableVelocity)) &&
            base.SampleCount == 1 && !base.CaptureActive && !base.PlanarActive &&
            inputs.sceneDepthTexture && inputs.sceneDepthDSV && vis.GeometrySurfaceReady &&
            pp.VelocityTex && pp.VelocityTex->IsValid() && pp.VelocityTex->GetRTV() && pp.VelocityTex->GetSRV() &&
            pp.MotionPreviousDepth && pp.MotionPreviousDepth->IsValid() &&
            pp.MotionPreviousDepth->GetRTV() && pp.MotionPreviousDepth->GetSRV();
        pp.VelocityTarget = pp.UseVelocity ? graph.Import("Velocity", pp.VelocityTex->GetNative()) : output;
        pp.MotionDepth = pp.UseVelocity ? graph.Import("MotionPreviousDepth", pp.MotionPreviousDepth->GetNative()) : output;

        pp.ReactiveTex = viewTargets ? viewTargets->GetReactive() : nullptr;
        pp.UseReactive = (settings.EnableTAA || (viewTargets && viewTargets->GetDesc().EnableReactive)) &&
            base.SampleCount == 1 && !base.CaptureActive && !base.PlanarActive &&
            inputs.sceneDepthTexture && inputs.sceneDepthDSV && vis.GeometrySurfaceReady &&
            pp.ReactiveTex && pp.ReactiveTex->IsValid() && pp.ReactiveTex->GetRTV() && pp.ReactiveTex->GetSRV();
        pp.ReactiveTarget = pp.UseReactive ? graph.Import("Reactive", pp.ReactiveTex->GetNative()) : output;

        if (settings.EnableTAA && !pp.UseTAA) {
            viewCtx.Diagnostics().AddFallback("taa_disabled: single-sample depth and temporal targets required");
        }
        if (settings.EnableDepthOfField && !pp.UseDOF) {
            viewCtx.Diagnostics().AddFallback("dof_disabled: requires_single_sample_hdr");
        }
        if (settings.EnableMotionBlur && !pp.UseMotionBlur) {
            viewCtx.Diagnostics().AddFallback("motion_blur_disabled: requires_single_sample_hdr");
        }
        s.temporalSelection = viewCtx.Temporal().Begin((pp.UseTAA || pp.UseVelocity) ? 2 : 0, view.Jitter);
        pp.HistoryRead = (s.temporalSelection.ReadSlot == 0) ? pp.History0 : pp.History1;
        pp.HistoryWrite = (s.temporalSelection.WriteSlot == 0) ? pp.History0 : pp.History1;
        pp.TAAHistoryRead = pp.UseTAA ? graph.Import("TAAHistoryRead", pp.HistoryRead->GetNative(), true) : output;
        pp.TAAHistoryWrite = pp.UseTAA ? graph.Import("TAAHistoryWrite", pp.HistoryWrite->GetNative()) : output;
        pp.TAAHistoryDepth = pp.UseTAA ? graph.Import("TAAHistoryDepth", pp.HistoryDepth->GetNative(), true) : output;

        if (settings.EnableVolumetricFog) {
            if (!s.froxelMedia.Valid && !s.froxelMedia.Diagnostic.empty()) {
                viewCtx.Diagnostics().AddFallback(s.froxelMedia.Diagnostic);
            } else if (!pp.UseFog && !base.CaptureActive && !base.PlanarActive) {
                viewCtx.Diagnostics().AddFallback("froxel_fog_unavailable:targets_or_gpu_resources");
            } else if (pp.UseFog && !s.froxelMedia.Diagnostic.empty()) {
                viewCtx.Diagnostics().AddFallback(s.froxelMedia.Diagnostic);
            }
            if (pp.UseFog && settings.EnableShadows && !pp.InjectFogShadows) {
                viewCtx.Diagnostics().AddFallback("froxel_shadows_unavailable:unshadowed_lighting");
            }
        }

        auto previousFog = viewCtx.GetFroxelHistory();
        if (previousFog.Valid && previousFog.ViewOriginD != world.ViewOriginD) {
            previousFog.ViewProjection = LWCContract::RebaseViewProjectionForOriginShift(
                previousFog.ViewProjection, previousFog.ViewOriginD, world.ViewOriginD);
        }
        s.nextFog = {};
        pp.FogHistoryRead = nullptr;
        pp.FogHistoryWrite = nullptr;
        const float historyWeight = std::isfinite(settings.FogTemporalWeight)
            ? std::clamp(settings.FogTemporalWeight, 0.0f, 0.9f) : 0.0f;
        if (pp.UseFog && historyWeight > 0.0f) {
            const auto ready = [scatterTex = pp.FroxelScatteringTex](const RHITexture* texture) {
                return texture && texture->IsValid() && texture->GetSRV() && texture->GetUAV() &&
                    texture->GetWidth() == scatterTex->GetWidth() &&
                    texture->GetHeight() == scatterTex->GetHeight() &&
                    texture->GetDepth() == scatterTex->GetDepth();
            };
            auto* fHist0 = viewTargets->GetFroxelHistory(0);
            auto* fHist1 = viewTargets->GetFroxelHistory(1);
            RHIBuffer* fogReprojectUniform = nullptr;
            if (m_FroxelFogPass && m_FroxelFogPass->HasReprojectionSupport() && ready(fHist0) && ready(fHist1)) {
                fogReprojectUniform = viewCtx.PreparePassUniform("FogReproject", sizeof(RHIVolumetricFogConstants));
            }
            if (fogReprojectUniform) {
                const auto mediumKey = HashFroxelMedium(s.froxelMedia, camera.GetProjectionMatrixZO());
                const bool reuse = previousFog.Valid && previousFog.MediumKey == mediumKey;
                const auto& viewMatrix = camera.GetViewMatrix();
                s.nextFog.ViewProjection = inputs.viewProjZO;
                s.nextFog.ViewDepthRow = -glm::vec4(viewMatrix[0][2], viewMatrix[1][2], viewMatrix[2][2], viewMatrix[3][2]);
                s.nextFog.ViewOriginD = world.ViewOriginD;
                s.nextFog.MediumKey = mediumKey;
                s.nextFog.Slot = reuse ? (previousFog.Slot ^ 1u) : 0u;
                s.nextFog.Valid = true;
                if (reuse) pp.FogHistoryRead = previousFog.Slot == 0 ? fHist0 : fHist1;
                pp.FogHistoryWrite = s.nextFog.Slot == 0 ? fHist0 : fHist1;
            } else {
                viewCtx.Diagnostics().AddFallback("froxel_temporal_unavailable:history_or_gpu_resources");
            }
        }
        pp.FogHistoryInput = pp.FogHistoryRead
            ? graph.Import("FogHistoryRead", pp.FogHistoryRead->GetNative(), true) : output;
        pp.FogHistoryOutput = pp.FogHistoryWrite
            ? graph.Import("FogHistoryWrite", pp.FogHistoryWrite->GetNative()) : output;
        pp.FogScattering = pp.UseFog ? graph.Import("FogScattering", pp.FroxelScatteringTex->GetNative()) : output;
        pp.FogIntegrated = pp.UseFog ? graph.Import("FogIntegrated", pp.FroxelIntegratedTex->GetNative()) : output;

        if (s.atmosphere.UsePhysicalAtmosphere && m_PhysicalAtmospherePass) {
            s.atmosphere.TransmittanceLUT = m_PhysicalAtmospherePass->GetTransmittanceLUT();
            s.atmosphere.MultiScatteringLUT = m_PhysicalAtmospherePass->GetMultiScatteringLUT();
            s.atmosphere.SkyViewLUT = m_PhysicalAtmospherePass->GetSkyViewLUT();
            s.atmosphere.AerialPerspectiveLUT = m_PhysicalAtmospherePass->GetAerialPerspectiveLUT();
            s.atmosphere.AerialTransmittanceLUT = m_PhysicalAtmospherePass->GetAerialTransmittanceLUT();

            const bool hasStaticLUTs = m_PhysicalAtmospherePass->HasStaticLUTHistory();
            s.atmosphere.TransmittanceRes = (s.atmosphere.TransmittanceLUT && s.atmosphere.TransmittanceLUT->IsValid())
                ? graph.Import("AtmoTransmittanceLUT", s.atmosphere.TransmittanceLUT->GetNative(), hasStaticLUTs)
                : output;
            s.atmosphere.MultiScatteringRes = (s.atmosphere.MultiScatteringLUT && s.atmosphere.MultiScatteringLUT->IsValid())
                ? graph.Import("AtmoMultiScatteringLUT", s.atmosphere.MultiScatteringLUT->GetNative(), hasStaticLUTs)
                : output;
            s.atmosphere.SkyViewRes = (s.atmosphere.SkyViewLUT && s.atmosphere.SkyViewLUT->IsValid())
                ? graph.Import("AtmoSkyViewLUT", s.atmosphere.SkyViewLUT->GetNative(), false)
                : output;
            const bool importAerial = pp.UseFog && s.atmosphere.AerialPerspectiveIntensity > 0.0f;
            s.atmosphere.AerialPerspectiveRes = (importAerial &&
                                                 s.atmosphere.AerialPerspectiveLUT && s.atmosphere.AerialPerspectiveLUT->IsValid())
                ? graph.Import("AtmoAerialPerspectiveLUT", s.atmosphere.AerialPerspectiveLUT->GetNative(), false)
                : UINT32_MAX;
            s.atmosphere.AerialTransmittanceRes = (importAerial &&
                                                   s.atmosphere.AerialTransmittanceLUT && s.atmosphere.AerialTransmittanceLUT->IsValid())
                ? graph.Import("AtmoAerialTransmittanceLUT", s.atmosphere.AerialTransmittanceLUT->GetNative(), false)
                : UINT32_MAX;

            const bool iblCap = m_PhysicalAtmospherePass->HasDynamicIBLCaptureThisFrame();
            const bool iblConv = m_PhysicalAtmospherePass->HasDynamicIBLConvolveThisFrame();
            if (iblCap || iblConv) {
                auto* skyCube = m_PhysicalAtmospherePass->GetDynamicSkyCube();
                s.atmosphere.DynamicSkyCubeRes = (skyCube && skyCube->IsValid())
                    ? graph.Import("AtmoDynamicSkyCube", skyCube->GetNative(), true)
                    : output;
            }
            if (iblConv) {
                auto* irradWrite = m_PhysicalAtmospherePass->GetDynamicIBLWriteIrradiance();
                auto* prefilterWrite = m_PhysicalAtmospherePass->GetDynamicIBLWritePrefilter();
                s.atmosphere.DynamicIBLIrradRes = (irradWrite && irradWrite->IsValid())
                    ? graph.Import("AtmoDynamicIBLIrrad", irradWrite->GetNative(), true)
                    : output;
                s.atmosphere.DynamicIBLPrefilterRes = (prefilterWrite && prefilterWrite->IsValid())
                    ? graph.Import("AtmoDynamicIBLPrefilter", prefilterWrite->GetNative(), true)
                    : output;
            }
        }
        if (m_EnvironmentCoordinator) {
            if (s.atmosphere.UsePhysicalAtmosphere && settings.EnableDynamicSkyIBL &&
                m_PhysicalAtmospherePass && m_PhysicalAtmospherePass->HasPublishedDynamicSkyIBL()) {
                const auto pubIrrad = m_PhysicalAtmospherePass->GetPublishedDynamicSkyIrradiance();
                const auto pubPref = m_PhysicalAtmospherePass->GetPublishedDynamicSkyPrefilter();
                m_EnvironmentCoordinator->SetDynamicSkyIBL(pubIrrad, pubPref);
                if (pubIrrad && pubIrrad->IsValid()) {
                    s.atmosphere.PublishedDynamicIBLIrradRes =
                        graph.Import("PublishedDynamicSkyIrrad", pubIrrad->GetNative(), true);
                }
                if (pubPref && pubPref->IsValid()) {
                    s.atmosphere.PublishedDynamicIBLPrefilterRes =
                        graph.Import("PublishedDynamicSkyPrefilter", pubPref->GetNative(), true);
                }
            } else {
                m_EnvironmentCoordinator->ClearDynamicSkyIBL();
            }
        }
        RHITexture* resolvedFogMediaTex = pp.UseFog ? (pp.FogHistoryWrite ? pp.FogHistoryWrite : pp.FroxelScatteringTex) : nullptr;
        pp.FogResolved = pp.UseFog ? (pp.FogHistoryWrite ? pp.FogHistoryOutput : pp.FogScattering) : output;
        s.activeFogConstants = pp.UseFog
            ? Passes::FroxelFogPass::BuildConstants(
                s.froxelMedia, camera, inputs.projZO, viewTargets.get(),
                previousFog, viewCtx.GetFroxelHistory().Valid && pp.FogHistoryRead != nullptr,
                historyWeight, width, height)
            : RHIVolumetricFogConstants{};

        if (s.atmosphere.UseVolumetricClouds && m_VolumetricCloudPass) {
            bool cloudHasHist = false;
            RHITexture* cloudCurr = nullptr;
            RHITexture* cloudPrev = nullptr;
            m_VolumetricCloudPass->PrepareViewHistory(
                base.ViewKey, width, height, base.DeviceEpoch, true,
                camera.GetPosition(), world.VolumetricClouds,
                s.atmosphere.CloudShadowParams, cloudCurr, cloudPrev, cloudHasHist);
            if (cloudCurr && cloudCurr->IsValid()) {
                s.atmosphere.CloudColorTex = cloudCurr;
                s.atmosphere.CloudPrevColorTex = cloudPrev;
                s.atmosphere.CloudHasHistory = cloudHasHist;
                s.atmosphere.CloudShadowMapTex = m_VolumetricCloudPass->GetCloudShadowMap();
                s.atmosphere.UseCloudShadows =
                    world.VolumetricClouds.Coverage > 0.001f &&
                    world.VolumetricClouds.Density > 0.0001f &&
                    world.VolumetricClouds.ShadowIntensity > 0.001f &&
                    s.atmosphere.CloudShadowMapTex && s.atmosphere.CloudShadowMapTex->IsValid();
                s.atmosphere.CloudColorRes = graph.Import("VolumetricCloudColor", cloudCurr->GetNative(), false);
                s.atmosphere.CloudPrevColorRes = (cloudHasHist && cloudPrev && cloudPrev->IsValid())
                    ? graph.Import("VolumetricCloudPrev", cloudPrev->GetNative(), true)
                    : output;
                s.atmosphere.CloudShadowMapRes = s.atmosphere.UseCloudShadows
                    ? graph.Import("CloudShadowMap", s.atmosphere.CloudShadowMapTex->GetNative(), true)
                    : output;
            } else {
                s.atmosphere.UseVolumetricClouds = false;
            }
        }
        s.activeFogConstants.CloudShadowParams = s.atmosphere.UseCloudShadows
            ? s.atmosphere.CloudShadowParams : glm::vec4(0.0f);

        using ColorSlot = BlackboardBaseTargets::ColorSlot;
        RHITexture* slotATex = !base.UseMSAA
            ? (base.UseToneMap ? m_IntermediateHDRTarget : (fxaaIsPrimary ? m_IntermediateFXAATarget : nullptr)) : nullptr;
        const ColorSlot slotA{ slotATex, base.BaseSceneColorRes, base.BaseSceneTargetTexture, base.BaseSceneTargetRTV };
        const bool hasSlotB = m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid() &&
            m_OpaqueSceneColor->GetRTV() && m_OpaqueSceneColor->GetSRV();
        const ColorSlot slotB{
            hasSlotB ? m_OpaqueSceneColor : nullptr,
            hasSlotB ? base.OpaqueColor : base.BaseSceneColorRes,
            hasSlotB ? m_OpaqueSceneColor->GetNative() : base.BaseSceneTargetTexture,
            hasSlotB ? m_OpaqueSceneColor->GetRTV() : base.BaseSceneTargetRTV
        };
        const bool canPingPongPreTransp = !base.UseMSAA && hasSlotB && slotA.Tex && slotA.Tex->IsValid() &&
            slotA.Tex->GetSRV() && slotA.Tex->GetRTV() &&
            slotA.Tex->GetFormat() == slotB.Tex->GetFormat() &&
            (base.UseToneMap || (fxaaIsPrimary && !pp.UseBloom && !pp.UseTAA && !pp.UseAutoExposure));
        const bool forwardStartsInSlotB = !base.UseMSAA && hasSlotB &&
            (canPingPongPreTransp ? (base.PreTransparentSwaps % 2u == 1u) : (base.PreTransparentSwaps >= 1u));

        ColorSlot curColor = forwardStartsInSlotB ? slotB : slotA;
        base.ForwardOutSlot = curColor;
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
            if (!base.PostOpaqueNeedsOwnDepth && base.SceneDepthHasSRV) {
                outDepthTex = base.SceneDepthWrapper;
                outDepthRes = base.SceneDepth;
                outNeedsDepthCopy = false;
            } else {
                outDepthTex = m_OpaqueSceneDepth;
                outDepthRes = base.OpaqueDepth;
                outNeedsDepthCopy = !opaqueDepthCopied;
                opaqueDepthCopied = true;
            }
        };

        lt.SSSDepthTex = m_OpaqueSceneDepth;
        lt.SSSDepthRes = base.OpaqueDepth;
        if (lt.UseSSS) {
            nextColorPass(lt.SSSInSlot, lt.SSSOutSlot, lt.SSSNeedsColorCopy);
            nextDepthPass(lt.SSSDepthTex, lt.SSSDepthRes, lt.SSSNeedsDepthCopy);
        }

        lt.SSRDepthTex = m_OpaqueSceneDepth;
        lt.SSRDepthRes = base.OpaqueDepth;
        if (lt.UseSSR || lt.UseRTReflections) {
            nextColorPass(lt.SSRInSlot, lt.SSROutSlot, lt.SSRNeedsColorCopy);
            nextDepthPass(lt.SSRDepthTex, lt.SSRDepthRes, lt.SSRNeedsDepthCopy);
        } else if (lt.UseHiZVisual) {
            lt.SSROutSlot = curColor;
            nextDepthPass(lt.SSRDepthTex, lt.SSRDepthRes, lt.SSRNeedsDepthCopy);
        }

        lt.PlanarOutSlot = curColor;
        lt.PlanarDepthTex = m_OpaqueSceneDepth;
        lt.PlanarDepthRes = base.OpaqueDepth;
        if (lt.UsePlanarResolve) {
            lt.PlanarOutSlot = curColor;
            if (lt.UseSSR || lt.UseRTReflections) {
                lt.PlanarInSlot = lt.SSRInSlot;
                lt.PlanarNeedsColorCopy = false;
            } else {
                lt.PlanarInSlot = (curColor.Tex == slotA.Tex) ? slotB : slotA;
                lt.PlanarNeedsColorCopy = true;
            }
            nextDepthPass(lt.PlanarDepthTex, lt.PlanarDepthRes, lt.PlanarNeedsDepthCopy);
        }

        if (s.atmosphere.UseVolumetricClouds) {
            ColorSlot cloudColorSlot = curColor;
            if (!cloudColorSlot.RTV) {
                cloudColorSlot = { nullptr, base.BaseSceneColorRes, base.BaseSceneTargetTexture, base.BaseSceneTargetRTV };
            }
            s.atmosphere.CloudColorTargetTex = cloudColorSlot.Tex;
            s.atmosphere.CloudTargetRes = cloudColorSlot.Res;
            s.atmosphere.CloudColorTargetRTV = cloudColorSlot.RTV;
            nextDepthPass(s.atmosphere.CloudDepthTex, s.atmosphere.CloudDepthRes, s.atmosphere.CloudNeedsDepthCopy);
            if (!s.atmosphere.CloudColorTargetRTV || !s.atmosphere.CloudDepthTex || !s.atmosphere.CloudDepthTex->GetSRV()) {
                s.atmosphere.UseVolumetricClouds = false;
                s.atmosphere.UseCloudShadows = false;
                s.activeFogConstants.CloudShadowParams = glm::vec4(0.0f);
            }
        }
        const bool activeAerialFog =
            pp.UseFog &&
            s.atmosphere.UsePhysicalAtmosphere &&
            s.atmosphere.AerialPerspectiveIntensity > 0.0f &&
            s.atmosphere.AerialPerspectiveRes != UINT32_MAX;
        s.activeFogConstants.TemporalParams.z = activeAerialFog ? s.atmosphere.AerialPerspectiveMaxDistMeters : 0.0f;
        s.activeFogConstants.TemporalParams.w = activeAerialFog ? s.atmosphere.AerialPerspectiveIntensity : 0.0f;
        s.activeFogConstants.AerialExtraParams = glm::vec4(
            activeAerialFog ? s.atmosphere.AerialPerspectiveStartDistMeters : 0.0f,
            (activeAerialFog && s.atmosphere.UseCloudShadows) ? s.atmosphere.CrepuscularRayIntensity : 0.0f,
            0.0f,
            0.0f);

        pp.FogDepthTex = m_OpaqueSceneDepth;
        pp.FogDepthRes = base.OpaqueDepth;
        if (pp.UseFog) {
            nextColorPass(pp.FogInSlot, pp.FogOutSlot, pp.FogNeedsColorCopy);
            nextDepthPass(pp.FogDepthTex, pp.FogDepthRes, pp.FogNeedsDepthCopy);
        }

        auto& water = s.water;
        if (water.UseWater) {
            water.NeedsBackdropCopy = (base.SampleCount == 1u) &&
                m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid() &&
                m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid();
            const bool needDepthCopy = water.NeedsBackdropCopy && !opaqueDepthCopied;
            if (needDepthCopy && water.UseCaustics) {
                water.CausticsNeedsDepthCopy = true;
                water.BackdropNeedsDepthCopy = false;
                opaqueDepthCopied = true;
            } else {
                water.CausticsNeedsDepthCopy = false;
                water.BackdropNeedsDepthCopy = needDepthCopy;
                if (water.BackdropNeedsDepthCopy) {
                    opaqueDepthCopied = true;
                }
            }
        }

        pp.RefractionNeedsDepthCopy = false;
        if (base.CopyRefraction && base.TransparentNeedsRefraction) {
            pp.RefractionNeedsDepthCopy = true;
            opaqueDepthCopied = true;
        }

        pp.HasVFXPre = base.AllowCaptureParticlesAndOverlays && settings.EnableParticles &&
            m_VFXTranslucentPass && world.VFX.HasPreTransparent();
        pp.HasVFXPost = base.AllowCaptureParticlesAndOverlays && settings.EnableParticles &&
            m_VFXTranslucentPass && world.VFX.HasPostTransparent();
        pp.VFXPreDepthTex = nullptr;
        pp.VFXPreDepthRes = base.SceneDepth;
        pp.VFXPreCopyDepth = false;
        if (pp.HasVFXPre && base.CopyVFXDepth) {
            nextDepthPass(pp.VFXPreDepthTex, pp.VFXPreDepthRes, pp.VFXPreCopyDepth);
        }
        pp.VFXPostDepthTex = nullptr;
        pp.VFXPostDepthRes = base.SceneDepth;
        pp.VFXPostCopyDepth = false;
        if (pp.HasVFXPost && base.CopyVFXDepth) {
            nextDepthPass(pp.VFXPostDepthTex, pp.VFXPostDepthRes, pp.VFXPostCopyDepth);
        }

        // PostProcess passes start after Transparent/Particles (MSAA resolves into HDR/FXAA/Output)
        ColorSlot postCur = base.UseMSAA
            ? (base.UseToneMap
                   ? ColorSlot{ m_IntermediateHDRTarget, base.HDR, m_IntermediateHDRTarget->GetNative(), m_IntermediateHDRTarget->GetRTV() }
                   : (base.UseFXAA && m_IntermediateFXAATarget
                          ? ColorSlot{ m_IntermediateFXAATarget, base.FXAA, m_IntermediateFXAATarget->GetNative(), m_IntermediateFXAATarget->GetRTV() }
                          : ColorSlot{ nullptr, output, inputs.colorTarget, inputs.colorRTV }))
            : slotA;
        pp.AEInputTex = pp.UseAutoExposure
            ? ((postCur.Tex && postCur.Tex->GetSRV()) ? postCur.Tex : m_OpaqueSceneColor) : nullptr;
        pp.AEInputRes = pp.UseAutoExposure
            ? ((postCur.Tex && postCur.Tex->GetSRV()) ? postCur.Res : base.OpaqueColor) : output;
        pp.AENeedsCopy = pp.UseAutoExposure && !(postCur.Tex && postCur.Tex->GetSRV());

        const bool canBloomPingPong = pp.UseBloom && base.UseToneMap && postCur.Tex && postCur.Tex->GetSRV() &&
            hasSlotB && slotB.Tex != postCur.Tex;
        pp.BloomInputTex = pp.UseBloom ? (canBloomPingPong ? postCur.Tex : m_OpaqueSceneColor) : nullptr;
        pp.BloomInputRes = pp.UseBloom ? (canBloomPingPong ? postCur.Res : base.OpaqueColor) : output;
        pp.BloomOutputTex = canBloomPingPong ? slotB.Tex : nullptr;
        pp.BloomOutputRes = canBloomPingPong ? slotB.Res : base.BaseSceneColorRes;
        pp.BloomNeedsCopy = pp.UseBloom && !canBloomPingPong;
        if (canBloomPingPong) postCur = slotB;

        pp.TAANeedsSourceCopy = pp.UseTAA && !(postCur.Tex && postCur.Tex->GetSRV());
        pp.TAAInputTex = pp.UseTAA ? (!pp.TAANeedsSourceCopy ? postCur.Tex : m_OpaqueSceneColor) : nullptr;
        pp.TAAInputRes = pp.UseTAA ? (!pp.TAANeedsSourceCopy ? postCur.Res : base.OpaqueColor) : output;
        pp.TAADepthTex = m_OpaqueSceneDepth;
        pp.TAADepthRes = base.OpaqueDepth;
        pp.TAANeedsDepthCopy = false;
        if (pp.UseTAA) nextDepthPass(pp.TAADepthTex, pp.TAADepthRes, pp.TAANeedsDepthCopy);
        pp.TAACopyColorToScene = !base.UseToneMap;
        if (pp.UseTAA && base.UseToneMap) {
            postCur = { pp.HistoryWrite, pp.TAAHistoryWrite, pp.HistoryWrite->GetNative(), pp.HistoryWrite->GetRTV() };
        }
        const uint32_t postW = (pp.UseTAA && pp.HistoryWrite) ? pp.HistoryWrite->GetWidth() : width;
        const uint32_t postH = (pp.UseTAA && pp.HistoryWrite) ? pp.HistoryWrite->GetHeight() : height;
        if (pp.UseDOF) {
            RHITexture* dofOut = base.UseTransientIntermediates
                ? pp.DOFOutputTex
                : m_PostProcessPass->EnsureFallbackDOFTarget(postW, postH);
            if (!postCur.Tex || !postCur.Tex->GetSRV() || !dofOut || !dofOut->IsValid() || !dofOut->GetRTV()) {
                pp.UseDOF = false;
                viewCtx.Diagnostics().AddFallback("dof_disabled: missing_intermediate_or_output_target");
            } else {
                pp.DOFInputTex = postCur.Tex;
                pp.DOFInputRes = postCur.Res;
                nextDepthPass(pp.DOFDepthTex, pp.DOFDepthRes, pp.DOFNeedsDepthCopy);
                pp.DOFOutputTex = dofOut;
                pp.DOFOutputRes = graph.Import("DOFOutput", dofOut->GetNative());
                postCur = { dofOut, pp.DOFOutputRes, dofOut->GetNative(), dofOut->GetRTV() };
            }
        }
        if (pp.UseMotionBlur) {
            RHITexture* mbOut = base.UseTransientIntermediates
                ? pp.MotionBlurOutputTex
                : m_PostProcessPass->EnsureFallbackMotionBlurTarget(postW, postH);
            if (!postCur.Tex || !postCur.Tex->GetSRV() || !mbOut || !mbOut->IsValid() || !mbOut->GetRTV()) {
                pp.UseMotionBlur = false;
                viewCtx.Diagnostics().AddFallback("motion_blur_disabled: missing_intermediate_or_output_target");
            } else {
                pp.MotionBlurInputTex = postCur.Tex;
                pp.MotionBlurInputRes = postCur.Res;
                nextDepthPass(pp.MotionBlurDepthTex, pp.MotionBlurDepthRes, pp.MotionBlurNeedsDepthCopy);
                pp.MotionBlurOutputTex = mbOut;
                pp.MotionBlurOutputRes = graph.Import("MotionBlurOutput", mbOut->GetNative());
                postCur = { mbOut, pp.MotionBlurOutputRes, mbOut->GetNative(), mbOut->GetRTV() };
            }
        }
        pp.ToneMapInputTex = base.UseToneMap ? postCur.Tex : nullptr;
        pp.ToneMapInputRes = base.UseToneMap ? postCur.Res : base.HDR;

        uint32_t fullResCopyCount = 0;
        if (lt.UseSSS) fullResCopyCount += (lt.SSSNeedsColorCopy ? 1u : 0u) + (lt.SSSNeedsDepthCopy ? 1u : 0u);
        if (lt.UseSSR || lt.UseRTReflections) fullResCopyCount += (lt.SSRNeedsColorCopy ? 1u : 0u) + (lt.SSRNeedsDepthCopy ? 1u : 0u);
        else if (lt.UseHiZVisual) fullResCopyCount += (lt.SSRNeedsDepthCopy ? 1u : 0u);
        if (lt.UsePlanarResolve) fullResCopyCount += (lt.PlanarNeedsColorCopy ? 1u : 0u) + (lt.PlanarNeedsDepthCopy ? 1u : 0u);
        if (pp.UseFog) fullResCopyCount += (pp.FogNeedsColorCopy ? 1u : 0u) + (pp.FogNeedsDepthCopy ? 1u : 0u);
        if (water.UseWater && water.NeedsBackdropCopy) {
            fullResCopyCount += 1u + ((water.CausticsNeedsDepthCopy || water.BackdropNeedsDepthCopy) ? 1u : 0u);
        }
        if (water.UseWater && water.UseUnderwater && water.NeedsBackdropCopy) {
            fullResCopyCount += 1u;
        }
        if (base.CopyRefraction && base.TransparentNeedsRefraction) {
            fullResCopyCount += 1u + (pp.RefractionNeedsDepthCopy ? 1u : 0u);
        }
        if (pp.VFXPreCopyDepth || pp.VFXPostCopyDepth) fullResCopyCount += 1u;
        if (pp.UseAutoExposure && pp.AENeedsCopy) fullResCopyCount += 1u;
        if (pp.UseBloom && pp.BloomNeedsCopy) fullResCopyCount += 1u;
        if (pp.UseTAA) {
            fullResCopyCount += (pp.TAANeedsSourceCopy ? 1u : 0u) + (pp.TAANeedsDepthCopy ? 1u : 0u) +
                                (pp.TAACopyColorToScene ? 1u : 0u) + 1u;
        }
        if (!base.CaptureLinearHdr) m_LastFullResCopyCount = fullResCopyCount;

        auto& fs = s.fs;
        fs = {};
        fs.Lighting = s.lightingFrame;
        fs.SceneConstants.ViewProjection = inputs.viewProjZO;
        fs.SceneConstants.Projection = inputs.projZO;
        LWCContract::DecomposeViewOrigin(world.ViewOriginD, world.HasViewOrigin,
                                         fs.SceneConstants.ViewOriginTile,
                                         fs.SceneConstants.ViewOriginFrac);
        fs.SceneConstants.WaterWetnessParams = water.UseWater
            ? glm::vec4(water.PrimaryWaterSurfaceY, water.PrimaryWaterWetnessHeight, 1.0f, world.SceneTime)
            : glm::vec4(0.0f);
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
        fs.VFXDepthHistoryCopied = false;
        fs.LastGIFrame = &m_LastGIFrame;
        fs.TemporalSelection = &s.temporalSelection;
        fs.ViewOverrides = m_ActiveViewOverrides;
        fs.DDGIHash = lt.DDGIHash;
        fs.DDGIStartMatGen = lt.DDGIStartMatGen;
        fs.DDGIResetSeed = lt.DDGIResetSeed;
        fs.DDGINeedsClearPass = lt.DDGINeedsClearPass;
        fs.DDGIScrollStep = lt.DDGIScrollStep;
        fs.CurrentGIFrame = inputs.giFrame;
        fs.DDGIPlanData.Active = lt.UseDDGI;
        fs.DDGIPlanData.ResetSeed = lt.DDGIResetSeed;
        fs.DDGIPlanData.NeedsClearPass = lt.DDGINeedsClearPass;
        fs.DDGIPlanData.HasHistory = !lt.DDGIResetSeed;
        fs.DDGIPlanData.EffectiveBackend = inputs.giFrame.EffectiveBackend;
        fs.OpaqueSceneColor = m_OpaqueSceneColor;
        fs.OpaqueSceneDepth = m_OpaqueSceneDepth;
        fs.FroxelIntegratedTex = pp.FroxelIntegratedTex;
        fs.ResolvedFogMediaTex = resolvedFogMediaTex;
        fs.DDGIIrradTex = lt.DDGIIrradTex;
        fs.DDGIDistTex = lt.DDGIDistTex;
        fs.ActiveForwardDDGICBV = lt.UseDDGI
            ? m_DDGIPass->GetConstantBuffer().GetCBV()
            : m_DDGIPass->GetDisabledConstantBuffer().GetCBV();
        fs.TransparentFogCBV = m_ForwardOpaquePass->GetDisabledFogConstantBuffer().GetCBV();
        fs.AdditiveFogCBV = m_ForwardOpaquePass->GetDisabledFogConstantBuffer().GetCBV();
        fs.TransparentFogSet = m_ForwardOpaquePass->GetForwardFogFallbackDescriptorSet();
        fs.ActiveFogConstants = s.activeFogConstants;
        m_CaptureCoordinator->FillCaptureFeedbackHandles(
            fs.FeedbackFilter.PlanarTargetColor,
            fs.FeedbackFilter.CaptureCandidateCubemap,
            fs.FeedbackFilter.DynamicCaptureTextures);
        fs.CaptureActive = base.CaptureActive;
        fs.PlanarActive = base.PlanarActive;
        fs.ReverseWinding = base.ReverseWinding;
        fs.CaptureLinearHdr = base.CaptureLinearHdr;
        fs.AllowCaptureTransparent = base.AllowCaptureTransparent;
        fs.CopyRefraction = base.CopyRefraction;
        fs.UseSSR = lt.UseSSR || lt.UseRTReflections;
        fs.UsePlanarResolve = lt.UsePlanarResolve;
        fs.UseSSS = lt.UseSSS;
        fs.UseFog = pp.UseFog;
        fs.UseGTAO = lt.UseGTAO;
        fs.UseDDGI = lt.UseDDGI;
        fs.UseRTShadows = lt.UseRTShadows;
        fs.RTShadowMaskRes = UINT32_MAX;
        fs.RTShadowMaskFlags = 0u;
        fs.RTShadowLocalKey0 = 0xFFFFFFFFu;
        fs.RTShadowLocalKey1 = 0xFFFFFFFFu;
        fs.RTShadowMaskSRV = nullptr;
        fs.UseTAA = pp.UseTAA;
        fs.UseDecals = vis.UseDecals;
        fs.Atmosphere = &s.atmosphere;
        fs.ClearStage1Targets = false;
        fs.Stage1ReceiverGeomNormal = vis.Stage1GeomNormalTex;
        fs.Stage1ReceiverLayerMask = vis.Stage1LayerMaskTex;
        fs.Stage1ReceiverGeomNormalRes = vis.Stage1GeomNormalRes;
        fs.Stage1ReceiverLayerMaskRes = vis.Stage1LayerMaskRes;
        fs.DecalDBufferBaseColor = vis.UseDecals ? vis.DecalDBufferBaseColorTex : nullptr;
        fs.DecalDBufferNormal = vis.UseDecals ? vis.DecalDBufferNormalTex : nullptr;
        fs.DecalDBufferRoughMetal = vis.UseDecals ? vis.DecalDBufferRoughMetalTex : nullptr;
        fs.DecalDBufferBaseColorRes = vis.UseDecals ? vis.DecalDBufferBaseColorRes : UINT32_MAX;
        fs.DecalDBufferNormalRes = vis.UseDecals ? vis.DecalDBufferNormalRes : UINT32_MAX;
        fs.DecalDBufferRoughMetalRes = vis.UseDecals ? vis.DecalDBufferRoughMetalRes : UINT32_MAX;
        fs.SceneTargetFormat = base.SceneTargetFormat;
        fs.DepthFormat = base.DepthFormat;
        fs.SampleCount = base.SampleCount;
        fs.Width = width;
        fs.Height = height;
        fs.JitterX = view.Jitter.x;
        fs.JitterY = view.Jitter.y;
        fs.DrawCallCount = &m_LastDrawCallCount;
        fs.RenderedEntityCount = &m_LastRenderedEntityCount;
        fs.StreamedTransformBytes = &m_LastStreamedTransformBytes;
        fs.DispatchCount = 0;

        fs.Skinning.SkinAllocations.resize(world.Skins.size());
        fs.Skinning.MotionHistory.assign(world.Skins.size(), {});
        fs.Skinning.LODSelections.assign(world.Skins.size(), {});
        const LODSelectionPolicy frameLODPolicy = LODSelectionPolicy::FromSettings(settings);
        viewCtx.BeginLODSelectionFrame(frameLODPolicy, pp.UseTAA);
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
                    skinGeomGen, camera, inputs.projZO, width, height, view.DeltaTime);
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
            const TemporalSkinHistory* cachedPrev = ((pp.UseTAA || pp.UseVelocity) && s.temporalSelection.HistoryValid)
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
            static_assert(sizeof(RenderActiveMorphWeight) == sizeof(RHI::RHIMorphActiveWeight));

            RHI::RHISkinMorphParams morphParams{};
            std::vector<RHI::RHIMorphActiveWeight> resolvedMorphWeights;
            bool useMorph = false;
            const auto morphSourceView = skin.NativeView
                ? skin.NativeView
                : ((!skin.LODEntries.empty() && skin.LODEntries[0].NativeView) ? skin.LODEntries[0].NativeView : nullptr);
            const bool hasCurrOrPrevMorph = !skin.ActiveMorphWeights.empty() ||
                (cachedPrev && !cachedPrev->ActiveMorphWeights.empty());
            if (hasCurrOrPrevMorph && morphSourceView && morphSourceView->HasMorphDeltas()) {
                RHI::RHIMorphDeltaAllocation morphAlloc{};
                if (m_MorphDeltaArena.EnsureMeshUploaded(
                        morphSourceView->GetMorphSourceId(), morphSourceView->GetMorphDeltas(), morphAlloc) &&
                    morphAlloc.Valid) {
                    if (skin.HasPrevMorphWeights || !cachedPrev || cachedPrev->ActiveMorphWeights.empty()) {
                        const size_t wCount = std::min<size_t>(
                            skin.ActiveMorphWeights.size(), RHI::RHISkinningPalettePool::kMaxActiveMorphTargetsPerDraw);
                        resolvedMorphWeights.resize(wCount);
                        if (wCount > 0u) {
                            std::memcpy(resolvedMorphWeights.data(), skin.ActiveMorphWeights.data(),
                                        wCount * sizeof(RHI::RHIMorphActiveWeight));
                        }
                        morphParams.HasPrevMorphWeights = skin.HasPrevMorphWeights;
                    } else {
                        resolvedMorphWeights.reserve(
                            skin.ActiveMorphWeights.size() + cachedPrev->ActiveMorphWeights.size());
                        for (const auto& cur : skin.ActiveMorphWeights) {
                            float prevW = cur.PrevWeight;
                            for (const auto& prv : cachedPrev->ActiveMorphWeights) {
                                if (prv.TargetIndex == cur.TargetIndex) {
                                    prevW = prv.CurrWeight;
                                    break;
                                }
                            }
                            resolvedMorphWeights.push_back(RHI::RHIMorphActiveWeight{
                                cur.TargetIndex, cur.CurrWeight, prevW, 0u });
                        }
                        for (const auto& prv : cachedPrev->ActiveMorphWeights) {
                            bool found = false;
                            for (const auto& cur : skin.ActiveMorphWeights) {
                                if (cur.TargetIndex == prv.TargetIndex) {
                                    found = true;
                                    break;
                                }
                            }
                            if (!found && std::abs(prv.CurrWeight) > 1e-6f) {
                                resolvedMorphWeights.push_back(RHI::RHIMorphActiveWeight{
                                    prv.TargetIndex, 0.0f, prv.CurrWeight, 0u });
                            }
                        }
                        if (resolvedMorphWeights.size() > RHI::RHISkinningPalettePool::kMaxActiveMorphTargetsPerDraw) {
                            std::sort(resolvedMorphWeights.begin(), resolvedMorphWeights.end(),
                                      [](const RHI::RHIMorphActiveWeight& a, const RHI::RHIMorphActiveWeight& b) {
                                          const float ma = std::max(std::abs(a.CurrWeight), std::abs(a.PrevWeight));
                                          const float mb = std::max(std::abs(b.CurrWeight), std::abs(b.PrevWeight));
                                          if (ma != mb) return ma > mb;
                                          return a.TargetIndex < b.TargetIndex;
                                      });
                            resolvedMorphWeights.resize(RHI::RHISkinningPalettePool::kMaxActiveMorphTargetsPerDraw);
                        }
                        std::sort(resolvedMorphWeights.begin(), resolvedMorphWeights.end(),
                                  [](const RHI::RHIMorphActiveWeight& a, const RHI::RHIMorphActiveWeight& b) {
                                      return a.TargetIndex < b.TargetIndex;
                                  });
                        morphParams.HasPrevMorphWeights = true;
                    }

                    if (!resolvedMorphWeights.empty()) {
                        morphParams.MorphDeltaBaseOffset = morphAlloc.BaseDeltaOffset;
                        morphParams.ActiveWeights = resolvedMorphWeights;
                        useMorph = true;
                    }
                }
            }

            std::string skinDiag;
            const auto alloc = m_SkinningPalettePool.AppendActorPalette(
                currRows, prevRows,
                requiredJointCount,
                hasPrevHistory, &skinDiag,
                useMorph ? &morphParams : nullptr,
                static_cast<RHI::RHISkinningMode>(skin.SkinningMode),
                skin.HybridDQSBlendFactor);
            if (!alloc.Valid) {
                if (!skinDiag.empty()) {
                    viewCtx.Diagnostics().AddFallback(skinDiag);
                }
                continue;
            }
            fs.Skinning.SkinAllocations[skinIdx] = alloc;
            if (cachedPrev) {
                glm::mat4 prevSkinWorld = cachedPrev->WorldTransform;
                if (const auto prevOriginD = viewCtx.GetPreviousTemporalObjectViewOriginD(); prevOriginD.has_value()) {
                    prevSkinWorld = LWCContract::RebaseModelForOriginShift(prevSkinWorld, *prevOriginD, world.ViewOriginD);
                }
                fs.Skinning.MotionHistory[skinIdx] = { prevSkinWorld, true };
            } else {
                fs.Skinning.MotionHistory[skinIdx] = hasPrevHistory
                    ? Passes::ResolvedSkinMotionHistory{ skin.PrevWorldTransform, true }
                    : Passes::ResolvedSkinMotionHistory{ glm::mat4(0.0f), false };
            }
            fs.Skinning.HasActiveSkins = true;
        }
        if (fs.Skinning.HasActiveSkins) {
            const bool skinFlushOk = m_SkinningPalettePool.IsValid() && m_SkinningPalettePool.FlushToGPU();
            const bool skinBindOk = skinFlushOk && m_ForwardOpaquePass->UpdateActiveSkinningPalette(
                m_SkinningPalettePool.GetActivePaletteSRV(),
                m_MorphDeltaArena.GetArenaSRV(),
                m_SkinningPalettePool.GetActiveMorphWeightsSRV());
            if (!skinBindOk) {
                viewCtx.Diagnostics().AddFallback("SKIN_PALETTE_UPLOAD_FAILED: skinning palette pool flush or descriptor update failed");
                fs.Skinning.SkinAllocations.clear();
                fs.Skinning.HasActiveSkins = false;
            } else {
                fs.Skinning.PaletteBuffer = m_SkinningPalettePool.GetActivePaletteBuffer();
                fs.Skinning.PaletteSRV = m_SkinningPalettePool.GetActivePaletteSRV();
                fs.Skinning.MorphDeltaArenaSRV = m_MorphDeltaArena.GetArenaSRV();
                fs.Skinning.MorphActiveWeightsSRV = m_SkinningPalettePool.GetActiveMorphWeightsSRV();
                fs.Skinning.DrawConstantsBuffer = m_SkinningPalettePool.GetActiveDrawConstantsBuffer();
                fs.Skinning.DrawConstantsCBV = m_SkinningPalettePool.GetActiveDrawConstantsCBV();
                fs.Skinning.ForwardSkinningSet = m_ForwardOpaquePass->GetSkinningPaletteDescriptorSet();
                fs.Skinning.PoolSlotGeneration = m_SkinningPalettePool.GetActiveSlotGeneration();
                if (m_VFXSimulationPass && m_VFXSimulationPass->IsInitialized()) {
                    Passes::VFXSkinnedSurfaceBindingContext vfxSkinCtx{};
                    vfxSkinCtx.World = &world;
                    vfxSkinCtx.SkinAllocations = fs.Skinning.SkinAllocations.data();
                    vfxSkinCtx.SkinAllocationCount = fs.Skinning.SkinAllocations.size();
                    vfxSkinCtx.PaletteBuffer = fs.Skinning.PaletteBuffer;
                    vfxSkinCtx.PaletteSRV = fs.Skinning.PaletteSRV;
                    vfxSkinCtx.MorphDeltaBuffer = m_MorphDeltaArena.GetArenaBuffer();
                    vfxSkinCtx.MorphDeltaSRV = fs.Skinning.MorphDeltaArenaSRV;
                    vfxSkinCtx.MorphWeightsBuffer = m_SkinningPalettePool.GetActiveMorphWeightsBuffer();
                    vfxSkinCtx.MorphWeightsSRV = fs.Skinning.MorphActiveWeightsSRV;
                    (void)m_VFXSimulationPass->BindSkinnedSurfaceContext(vfxSkinCtx);
                }
            }
        } else if (m_SkinningPalettePool.IsValid()) {
            m_ForwardOpaquePass->UpdateActiveSkinningPalette(
                m_SkinningPalettePool.GetActivePaletteSRV(),
                m_MorphDeltaArena.GetArenaSRV(),
                m_SkinningPalettePool.GetActiveMorphWeightsSRV());
        }

        s.computeSkinGuard.Arena = m_ComputeSkinningArena.get();
        s.computeSkinGuard.Submitted = false;

        s.clusterCullGuard.Culler = m_ClusterLightCuller.get();
        s.clusterCullGuard.Prepared = false;
        s.clusterCullGuard.Stamped = false;

        bool useClusteredLighting = settings.EnableClusteredLighting &&
                                    inputs.capabilities.Compute &&
                                    m_ClusterLightCuller &&
                                    m_ClusterLightCuller->IsValid() &&
                                    m_ClusterLightCullPass != nullptr;
        const bool hasGpuParticleLights = useClusteredLighting &&
                                          settings.EnableParticles &&
                                          m_VFXSimulationPass &&
                                          m_VFXParticleLightPass &&
                                          m_VFXParticleLightPass->IsInitialized() &&
                                          world.VFX.HasAnyGpuLightEmitters();
        if (m_VFXParticleLightPass) {
            m_VFXParticleLightPass->ClearPendingWork();
        }
        if (useClusteredLighting) {
            const uint32_t clusterW = inputs.viewportPixelRect.Width > 0u ? inputs.viewportPixelRect.Width : width;
            const uint32_t clusterH = inputs.viewportPixelRect.Height > 0u ? inputs.viewportPixelRect.Height : height;
            const LightProfileResolver lightProfileResolver{
                [](void* u, const std::string& p) { return static_cast<LightTextureCache*>(u)->ResolveIESFile(p); },
                [](void* u, const std::string& p) { return static_cast<LightTextureCache*>(u)->ResolveCookieFile(p); },
                &m_LightTextures
            };
            if (m_ClusterLightCuller->PrepareFromWorld(
                    world,
                    camera.GetViewMatrix(),
                    inputs.projZO,
                    clusterW,
                    clusterH,
                    camera.GetNearClip(),
                    camera.GetFarClip(),
                    true,
                    static_cast<float>(inputs.viewportPixelRect.X),
                    static_cast<float>(inputs.viewportPixelRect.Y),
                    m_TestClusterMaxPerClusterOverride,
                    m_TestClusterMaxTotalIndicesOverride,
                    &lightProfileResolver,
                    hasGpuParticleLights)) {
                s.clusterCullGuard.Prepared = true;
                if (hasGpuParticleLights &&
                    !m_VFXParticleLightPass->PrepareFrame(world, *m_VFXSimulationPass, *m_ClusterLightCuller)) {
                    m_VFXParticleLightPass->ClearPendingWork();
                }
            } else {
                useClusteredLighting = false;
                if (!m_ClusterLightCuller->GetDiagnostic().empty()) {
                    viewCtx.Diagnostics().AddFallback(m_ClusterLightCuller->GetDiagnostic());
                } else {
                    viewCtx.Diagnostics().AddFallback("CLUSTER_LIGHT_CULLER_PREPARE: falling back to disabled cluster buffers");
                }
            }
        }
        lt.UseClusteredLighting = useClusteredLighting;
        fs.ClusterCuller = (m_ClusterLightCuller && m_ClusterLightCuller->IsValid()) ? m_ClusterLightCuller.get() : nullptr;
        fs.UseClusteredLighting = useClusteredLighting;
        if (fs.ClusterCuller) {
            fs.ClusterHeaderSRV = useClusteredLighting ? fs.ClusterCuller->GetActiveHeaderSRV() : fs.ClusterCuller->GetDisabledHeaderSRV();
            fs.ClusterGridSRV = useClusteredLighting ? fs.ClusterCuller->GetActiveGridSRV() : fs.ClusterCuller->GetDisabledGridSRV();
            fs.ClusterIndicesSRV = useClusteredLighting ? fs.ClusterCuller->GetActiveIndicesSRV() : fs.ClusterCuller->GetDisabledIndicesSRV();
            fs.ClusterLightsSRV = useClusteredLighting ? fs.ClusterCuller->GetActiveLightsSRV() : fs.ClusterCuller->GetDisabledLightsSRV();
            if (!m_ForwardOpaquePass->UpdateActiveClusteredLights(
                    fs.ClusterHeaderSRV, fs.ClusterGridSRV, fs.ClusterIndicesSRV, fs.ClusterLightsSRV)) {
                lt.UseClusteredLighting = false;
                fs.UseClusteredLighting = false;
                s.clusterCullGuard.Prepared = false;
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

        if (m_GeometryArena && m_GeometryArena->IsValid()) {
            auto* uploadCmd = (viewCtx.Commands() && viewCtx.Commands()->IsRecording())
                ? viewCtx.Commands()
                : nullptr;
            for (const auto& rec : world.MeshTable) {
                if (!rec.NativeView || !rec.NativeView->IsValid() ||
                    !rec.CBVHBlob || rec.CBVHBlob->empty()) {
                    continue;
                }
                if (!m_GeometryArena->HasMeshletsForMeshView(rec.NativeView)) {
                    AssetGeometryAdmissionRequest admReq{};
                    admReq.AssetKey = rec.ProceduralAssetKey;
                    admReq.AssetName = rec.MeshURI;
                    admReq.FallbackMeshView = rec.NativeView;
                    admReq.OptionalMeshlets = (rec.OptionalMeshlets && !rec.OptionalMeshlets->Empty())
                        ? rec.OptionalMeshlets.get()
                        : nullptr;
                    admReq.OptionalHierarchyData = rec.CBVHBlob->data();
                    admReq.OptionalHierarchyBytes = rec.CBVHBlob->size();
                    m_GeometryArena->AdmitAssetGeneration(admReq, uploadCmd, nullptr);
                }
            }
        }

        if ((fs.Skinning.HasActiveSkins || !world.SplineDeforms.empty()) &&
            m_ComputeSkinningArena && m_ComputeSkinningArena->IsInitialized()) {
            std::vector<glm::mat4> prevWorlds(world.Skins.size(), glm::mat4(1.0f));
            std::vector<uint8_t> hasMotions(world.Skins.size(), 0u);
            for (size_t si = 0u; si < world.Skins.size() && si < fs.Skinning.MotionHistory.size(); ++si) {
                if (fs.Skinning.MotionHistory[si].Valid) {
                    prevWorlds[si] = fs.Skinning.MotionHistory[si].PrevWorldTransform;
                    hasMotions[si] = 1u;
                }
            }
            auto* uploadCmd = (viewCtx.Commands() && viewCtx.Commands()->IsRecording())
                ? viewCtx.Commands()
                : nullptr;
            if (!m_ComputeSkinningArena->PrepareFrame(
                    world,
                    fs.Skinning.SkinAllocations,
                    fs.Skinning.PaletteSRV,
                    fs.Skinning.DrawConstantsCBV,
                    settings.SkeletalDeformedArenaBudgetMB,
                    fs.DeformedSkinSlice,
                    nullptr,
                    prevWorlds,
                    hasMotions,
                    m_GeometryArena.get(),
                    uploadCmd,
                    fs.Skinning.MorphDeltaArenaSRV,
                    fs.Skinning.MorphActiveWeightsSRV)) {
                viewCtx.Diagnostics().AddFallback(
                    "COMPUTE_SKINNING_ARENA_PREPFAILED: " + m_ComputeSkinningArena->GetDiagnostic());
                fs.DeformedSkinSlice = {};
            }
        }

        GPUInstanceStreamSlice instanceSlice{};
        if (m_InstanceStream && m_InstanceStream->IsValid()) {
            instanceSlice = m_InstanceStream->BeginUploadSlice(
                world, m_GeometryArena.get(), &viewCtx, viewCtx.Commands(), &fs.DeformedSkinSlice);
            if (!instanceSlice.Valid && !instanceSlice.Diagnostic.empty()) {
                viewCtx.Diagnostics().AddFallback(instanceSlice.Diagnostic);
            }
        }
        s.instanceSlice = instanceSlice;
        fs.GeometryArena = m_GeometryArena.get();
        fs.InstanceStream = m_InstanceStream.get();
        fs.InstanceSlice = instanceSlice;
        s.instanceSliceGuard.Stream = m_InstanceStream.get();
        s.instanceSliceGuard.Slice = instanceSlice;
        s.instanceSliceGuard.Committed = false;
        SyncVirtualGeometryStreaming(s);

        vis.WorldHasAdmittedMeshlets = (fs.DeformedSkinSlice.ActiveSkinCount > 0u || fs.DeformedSkinSlice.ActiveSplineCount > 0u);
        if (!vis.WorldHasAdmittedMeshlets && m_GeometryArena && m_GeometryArena->IsValid() && fs.InstanceSlice.Valid) {
            for (const auto& geo : fs.InstanceSlice.WorldMeshArenaHandles) {
                if (geo.Valid &&
                    ((geo.HasMeshlets && geo.MeshletCount > 0u) ||
                     (geo.HasHierarchy && geo.HierarchyByteSize > 0ull))) {
                    vis.WorldHasAdmittedMeshlets = true;
                    break;
                }
            }
            if (!vis.WorldHasAdmittedMeshlets) {
                for (const auto& range : fs.InstanceSlice.WorldInstancedBatchRanges) {
                    const auto& geo = range.ArenaHandle;
                    if (range.InstanceCount > 0u && geo.Valid &&
                        ((geo.HasMeshlets && geo.MeshletCount > 0u) ||
                         (geo.HasHierarchy && geo.HierarchyByteSize > 0ull))) {
                        vis.WorldHasAdmittedMeshlets = true;
                        break;
                    }
                }
            }
        }
        if (!vis.WorldHasAdmittedMeshlets) {
            for (const auto& tc : world.TerrainClipmaps) {
                if ((tc.Flags & RenderTerrainClipmapFlagVisible) != 0u &&
                    tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->IsValid()) {
                    vis.WorldHasAdmittedMeshlets = true;
                    break;
                }
            }
        }

        if (m_Device && !m_SimulateBindlessTierZeroForTest &&
            (settings.EnableBindlessMaterials ||
             settings.EnableVirtualShadowMaps ||
             vis.ExplicitVisRequested ||
             (settings.GeometryRouteMode == GeometryVisibilityMode::Auto && vis.WorldHasAdmittedMeshlets))) {
            auto& bindlessReg = RHI::RHIBindlessRegistry::Get();
            if (!bindlessReg.IsInitialized() ||
                bindlessReg.GetMaterialHeapBuffer().GetHandle().Epoch != base.DeviceEpoch) {
                bindlessReg.InitWithDesc({});
            }
        }

        return true;
    }

}
