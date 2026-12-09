#include "RHISceneRendererPasses.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMShadowRaster.hpp"
#include "Passes/TerrainDeformationPass.hpp"
#include "Passes/TerrainHeightfieldPass.hpp"
#include "Passes/TerrainShadowPass.hpp"

#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIBindless.hpp>

#include <algorithm>
#include <string>

namespace Kite {
    using namespace RHI;

    bool RHISceneRenderer::BindFramePasses(FrameRecordState& s) {
        const auto& inputs = s.inputs;
        const auto& world = inputs.world;
        ViewContext& viewCtx = s.viewCtx;
        const auto& viewTargets = s.viewTargets;
        RenderGraph& graph = s.graph;
        const auto& view = viewCtx.GetInput();
        const auto& settings = view.Settings;
        const auto& base = s.base;
        auto& vis = s.vis;
        auto& sh = s.shadow;
        auto& lt = s.lighting;
        auto& fs = s.fs;

        fs.EnableBindlessMaterials = settings.EnableBindlessMaterials &&
            !m_SimulateBindlessTierZeroForTest &&
            RHI::RHIBindlessRegistry::Get().IsInitialized();

        ViewRoutePolicyInput routeInput{};
        routeInput.ViewKind = view.Kind;
        routeInput.EffectiveMSAASamples = base.SampleCount;
        routeInput.HasDepth = (inputs.sceneDepthTexture != nullptr);
        routeInput.IsSubCapture = base.CaptureActive || base.PlanarActive;
        routeInput.HasAdmittedMeshletProducts = vis.ExplicitVisRequested || vis.WorldHasAdmittedMeshlets;
        routeInput.HasSkeletalMeshes = !world.Skins.empty();
        routeInput.HasNaniteDeformationOptInSkins = vis.EarlyHasNaniteDeformOptIn;
        routeInput.HasIsolatedVSMState = sh.HasIsolatedVSMState;
        routeInput.HasDeformedVertexArena = (fs.DeformedSkinSlice.ActiveSkinCount > 0u);
        routeInput.RequestClusteredLighting = settings.EnableClusteredLighting;
        routeInput.RequestBindlessMaterials = settings.EnableBindlessMaterials;
        routeInput.RequestRayTracing = inputs.requestRayTracing;
        routeInput.ActiveDecalCount = static_cast<uint32_t>(s.activeDecalIndices.size());
        routeInput.BindlessTier = vis.ActiveBindlessTier;
        m_LastEffectiveViewRoute = ResolveEffectiveViewRoute(s.backendPolicy, settings, routeInput);

        const uint64_t vsmViewKey = (view.Kind == RenderViewKind::Main)
            ? 0ull
            : (m_ActiveViewOverrides ? m_ActiveViewOverrides->ViewInstanceKey : 0ull);
        VirtualShadowMapManager* activeVSMManager = nullptr;
        sh.UseVSM =
            m_LastEffectiveViewRoute.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps &&
            !base.CaptureActive && !base.PlanarActive && base.SampleCount == 1 &&
            inputs.sceneDepthTexture != nullptr && inputs.sceneDepthDSV != nullptr && base.SceneDepthHasSRV &&
            base.SceneDepthWrapper != nullptr && base.SceneDepthWrapper->IsValid() && base.SceneDepthWrapper->GetSRV() != nullptr &&
            m_VSMRenderPass && m_VSMRenderPass->IsInitialized() && m_VSMRenderPass->SupportsVSM();
        sh.VSMExhaustionFallback = false;
        if (sh.UseVSM) {
            auto& mgrSlotPtr = m_VSMManagersByView[vsmViewKey];
            if (!mgrSlotPtr) {
                mgrSlotPtr = std::make_unique<VirtualShadowMapManager>();
            }
            if (!mgrSlotPtr->Init(*m_Device, settings.VSMPhysicalPoolBudgetMB)) {
                sh.UseVSM = false;
            } else {
                mgrSlotPtr->ClearDeformedCasterBounds();
                for (const auto& alloc : fs.DeformedSkinSlice.SkinAllocations) {
                    if (alloc.Valid && alloc.SkinIndex < world.Skins.size()) {
                        mgrSlotPtr->SetDeformedCasterBounds(
                            VSMPageCache::MakeSkinCasterKey(world.Skins[alloc.SkinIndex], alloc.SkinIndex),
                            alloc.ConservativeWorldMin,
                            alloc.ConservativeWorldMax);
                    }
                }
                if (!mgrSlotPtr->BeginFrame(world, view.Camera, settings, base.Width, base.Height, viewCtx.Diagnostics().GetFrame().FrameIndex)) {
                    sh.UseVSM = false;
                } else if (settings.VSMAllowM23ExhaustionFallback && mgrSlotPtr->IsExhaustionM23FallbackRecommended()) {
                    sh.UseVSM = false;
                    sh.VSMExhaustionFallback = true;
                } else {
                    activeVSMManager = mgrSlotPtr.get();
                }
            }
        }
        if (!sh.UseVSM && m_LastEffectiveViewRoute.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps) {
            m_LastEffectiveViewRoute.ShadowRoute = EffectiveShadowRoute::M23CascadedAndLocal;
            m_LastEffectiveViewRoute.ForwardDepthPrepassRequired = false;
            m_LastEffectiveViewRoute.ShadowRouteReason = sh.VSMExhaustionFallback
                ? "vsm_pool_exhaustion_m23_fallback"
                : (!base.SceneDepthHasSRV ? "vsm_depth_srv_unavailable" : "vsm_route_prerequisites_unavailable");
            viewCtx.Diagnostics().AddFallback(
                "VirtualShadowMaps fell back to M23CascadedAndLocal: " + m_LastEffectiveViewRoute.ShadowRouteReason);
        }
        vis.UseForwardDepthPrepass = sh.UseVSM && !vis.UseDecals;
        fs.UseVSM = sh.UseVSM;
        fs.ActiveVSMManager = activeVSMManager;
        fs.UseForwardDepthPrepass = vis.UseForwardDepthPrepass;
        s.terrain.UpdateVSMShadows = s.terrain.UpdateVSMShadows && sh.UseVSM;
        s.terrain.EnableRTProxy = s.terrain.EnableRTProxy &&
            (m_LastEffectiveViewRoute.RayTracingMode == RayTracingIntegrationMode::ActiveM16RT);

        if (!vis.UseDecals && m_LastEffectiveViewRoute.DecalRoute == EffectiveDecalRoute::NativeDBuffer) {
            m_LastEffectiveViewRoute.DecalRoute = EffectiveDecalRoute::FallbackBaseSurface;
            m_LastEffectiveViewRoute.DecalRouteReason = !base.SceneDepthHasSRV
                ? "decal_depth_srv_unavailable" : "decal_buffer_pass_unavailable";
            viewCtx.Diagnostics().AddFallback(
                "Projected decals fell back to base surface: " + m_LastEffectiveViewRoute.DecalRouteReason);
        }

        s.decalDiag = {};
        s.decalDiag.ActiveDecalCount = (m_LastEffectiveViewRoute.DecalRoute == EffectiveDecalRoute::NativeDBuffer)
            ? static_cast<uint32_t>(s.activeDecalIndices.size()) : 0u;
        s.decalDiag.OmittedViewDecalCount = s.decalTelemetry.OmittedViewDecals;
        if (m_DecalBufferPass && vis.UseDecals) {
            const auto gpuTele = m_DecalBufferPass->GetLatestTelemetry();
            s.decalDiag.TileOverflowCount = gpuTele.TileOverflowCount;
            s.decalDiag.MaxTileOccupancy = gpuTele.MaxTileDecalOccupancy;
        }
        s.decalDiag.EffectiveDecalRoute = DecalRouteName(m_LastEffectiveViewRoute.DecalRoute);
        s.decalDiag.ProbeStorageSummary = ProbeStorageModeName(m_LastEffectiveViewRoute.ProbeStorageMode);
        viewCtx.Diagnostics().SetDecalDiagnostic(s.decalDiag);

        vis.UseVisibilityBuffer = m_LastEffectiveViewRoute.VisibilityBufferActive &&
            (settings.GeometryRouteMode == GeometryVisibilityMode::Auto ||
             settings.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed ||
             settings.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader) &&
            !base.CaptureActive && !base.PlanarActive && base.SampleCount == 1 &&
            inputs.sceneDepthTexture != nullptr && inputs.sceneDepthDSV != nullptr && base.SceneDepthHasSRV &&
            base.SceneDepthWrapper != nullptr && base.SceneDepthWrapper->IsValid() && base.SceneDepthWrapper->GetSRV() != nullptr &&
            inputs.viewportPixelRect.IsFullTarget(base.Width, base.Height) &&
            m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->IsValid() &&
            fs.GeometryArena && fs.GeometryArena->IsValid() && fs.InstanceSlice.Valid;
        if (m_LastEffectiveViewRoute.VisibilityBufferActive && !vis.UseVisibilityBuffer) {
            m_LastEffectiveViewRoute.VisibilityBufferActive = false;
            m_LastEffectiveViewRoute.ReceiverSurfacePrepRequired = false;
            m_LastEffectiveViewRoute.GeometryRoute = EffectiveGeometryRoute::CPUForward;
            m_LastEffectiveViewRoute.GeometryReason = "visibility_buffer_runtime_preconditions_unmet";
            viewCtx.Diagnostics().AddFallback(
                "visibility_buffer_fallback: runtime preconditions unmet; using CPUForward");
        }
        if (vis.UseVisibilityBuffer) {
            m_LastEffectiveViewRoute.SharedDepthForwardArbitrationRequired = !world.Skins.empty() || !world.Meshes.empty();
        }
        if (m_LastEffectiveViewRoute.RayTracingMode != RayTracingIntegrationMode::ActiveM16RT) {
            lt.UseRTShadows = false;
        }
        vis.UseForwardDepthPrepass = (sh.UseVSM || (lt.UseRTShadows && !vis.UseVisibilityBuffer)) && !vis.UseDecals;
        fs.UseForwardDepthPrepass = vis.UseForwardDepthPrepass;
        fs.UseVisibilityBuffer = vis.UseVisibilityBuffer;
        fs.UseRTShadows = lt.UseRTShadows;
        fs.DeferOpaqueBatchPrep = vis.UseVisibilityBuffer;
        fs.OpaqueBatchesPrepared = false;
        fs.OpaqueBatchPrepCount = 0u;
        fs.ClearStage1Targets = vis.UseDecals && !vis.UseVisibilityBuffer;
        viewCtx.Diagnostics().SetEffectiveRoute(BuildEffectiveRouteReport(
            m_LastEffectiveViewRoute,
            GetActiveProbeStorageSummary(
                m_LastEffectiveViewRoute.ProbeStorageMode == EffectiveProbeStorageMode::Octahedral
                    ? ReflectionProbeStorageMode::Octahedral
                    : ReflectionProbeStorageMode::Cubemap)));

        const uint64_t visViewKey = base.ViewKey;
        if (m_VisibilityBufferScenePass && (!vis.UseVisibilityBuffer || view.CameraCut)) {
            m_VisibilityBufferScenePass->ResetViewHistory(visViewKey);
        }

        s.visBinding = {};
        vis.VisReceiverNormalRes = UINT32_MAX;
        vis.VisReceiverNormalTex = nullptr;
        vis.VisReceiverMotionRes = UINT32_MAX;
        vis.VisReceiverMotionTex = nullptr;
        if (vis.UseVisibilityBuffer) {
            auto* viewVis = m_VisibilityBufferScenePass->EnsureViewResources(visViewKey, base.Width, base.Height, base.DeviceEpoch);
            if (!viewVis) return false;
            const uint32_t currSlot = viewVis->CorrespondenceSlot & 1u;
            const uint32_t prevSlot = currSlot ^ 1u;
            auto& vb = s.visBinding;
            vb.Enabled = true; vb.ViewKey = visViewKey; vb.FrameState = &fs; vb.EffectiveRoute = &m_LastEffectiveViewRoute;
            vb.VisBufferTarget = graph.Import("VisBufferTarget", viewVis->VisBuffer.GetNative());
            vb.SceneDepth = base.SceneDepth; vb.ForwardOutColor = base.ForwardOutSlot.Res;
            vb.ScratchResolveColor = graph.Import("VisScratchResolve", viewVis->ResolveColor.GetNative());
            vb.ReceiverNormal = graph.Import("VisReceiverNormal", viewVis->ReceiverNormal.GetNative());
            vis.VisReceiverNormalRes = vb.ReceiverNormal; vis.VisReceiverNormalTex = &viewVis->ReceiverNormal;
            vb.ReceiverMaterial = graph.Import("VisReceiverMaterial", viewVis->ReceiverMaterial.GetNative());
            vb.ReceiverMotionValidity = graph.Import("VisReceiverMotionValidity", viewVis->ReceiverMotionValidity.GetNative());
            vis.VisReceiverMotionRes = vb.ReceiverMotionValidity; vis.VisReceiverMotionTex = &viewVis->ReceiverMotionValidity;
            vb.CurrCorrespondence = graph.Import("VisCurrCorr", viewVis->Correspondence[currSlot].GetNative());
            vb.PrevCorrespondence = viewVis->HasPrevCorrespondence
                ? graph.Import("VisPrevCorr", viewVis->Correspondence[prevSlot].GetNative(), true)
                : vb.CurrCorrespondence;
            vb.ReflectionEnvironment = lt.ReflectionEnvironment; vb.ReflectionResponse = lt.ReflectionResponse;
            vb.GTAOResolved = lt.GTAOResolvedStorage; vb.OpaqueSceneDepth = lt.GTAODepth;
            vb.DDGIOutput = lt.DDGIOutput; vb.DDGIDistanceOutput = lt.DDGIDistanceOutput;
            vb.ReflectionEnvironmentTex = viewTargets->Get(RHIViewTarget::ReflectionEnvironment);
            vb.ReflectionResponseTex = viewTargets->Get(RHIViewTarget::ReflectionResponse);
            const auto histPtrs = viewVis->OcclusionHiZ.GetHistoryLevelPtrs();
            const auto curPtrs = viewVis->OcclusionHiZ.GetCurrentLevelPtrs();
            vb.HistoryHiZResources.reserve(histPtrs.size());
            vb.CurrentHiZResources.reserve(curPtrs.size());
            for (size_t li = 0u; li < histPtrs.size(); ++li) {
                vb.HistoryHiZResources.push_back(graph.Import("VisHiZHist_" + std::to_string(li), histPtrs[li]->GetNative(), true));
            }
            for (size_t li = 0u; li < curPtrs.size(); ++li) {
                vb.CurrentHiZResources.push_back(graph.Import("VisHiZCur_" + std::to_string(li), curPtrs[li]->GetNative(), false));
            }
            if (auto* failOpen = viewVis->OcclusionHiZ.GetFailOpenTexture(); failOpen && failOpen->IsValid()) {
                vb.FailOpenHiZResource = graph.Import("VisHiZFailOpen", failOpen->GetNative(), true);
            }
            vb.DepthTargetGeneration = std::max<uint64_t>(1ull, base.SceneDepthWrapper->GetHandle().Generation);
            vb.DepthTextureWrapper = base.SceneDepthWrapper;
            vb.SceneDepthDSV = inputs.sceneDepthDSV;
            vb.ForwardOutTextureWrapper = base.ForwardOutSlot.Tex;
            vb.ForwardOutNative = base.ForwardOutSlot.Native;
            vb.ForwardOutRTV = base.ForwardOutSlot.RTV;
            vb.SceneTargetFormat = base.SceneTargetFormat;
            vb.DepthFormat = base.DepthFormat;
            vb.Width = base.Width;
            vb.Height = base.Height;
            vb.ViewOriginD = world.ViewOriginD;
            vb.PreserveDepth = base.PreserveDepth;
            vb.LinearHDROutput = (base.UseToneMap || base.CaptureLinearHdr);
            vb.ResolveInPlace = (base.ForwardOutSlot.Tex && base.ForwardOutSlot.Tex->IsValid() &&
                base.ForwardOutSlot.Tex->GetFormat() == RHITextureFormat::RGBA16_FLOAT &&
                base.ForwardOutSlot.Tex->GetUAV() != nullptr);
            vb.RunStage1Extract = vis.UseDecals;
            vb.Stage1GeomNormalRes = vis.Stage1GeomNormalRes;
            vb.Stage1LayerMaskRes = vis.Stage1LayerMaskRes;
            vb.Stage1GeomNormalTex = vis.Stage1GeomNormalTex;
            vb.Stage1LayerMaskTex = vis.Stage1LayerMaskTex;
            vb.DecalDBufferBaseColorRes = vis.UseDecals ? vis.DecalDBufferBaseColorRes : UINT32_MAX;
            vb.DecalDBufferNormalRes = vis.UseDecals ? vis.DecalDBufferNormalRes : UINT32_MAX;
            vb.DecalDBufferRoughMetalRes = vis.UseDecals ? vis.DecalDBufferRoughMetalRes : UINT32_MAX;
            vb.DecalCorrespondenceHashRes = vis.DecalHashActiveThisFrame ? vis.DecalCorrespondenceRes : UINT32_MAX;
            vb.DecalDBufferBaseColorTex = vis.UseDecals ? vis.DecalDBufferBaseColorTex : nullptr;
            vb.DecalDBufferNormalTex = vis.UseDecals ? vis.DecalDBufferNormalTex : nullptr;
            vb.DecalDBufferRoughMetalTex = vis.UseDecals ? vis.DecalDBufferRoughMetalTex : nullptr;
            vb.DecalCorrespondenceHashTex = vis.DecalHashActiveThisFrame ? vis.DecalCorrespondenceTex : nullptr;
            vb.ViewProjectionZO = inputs.viewProjZO;
            vb.UnjitteredViewProjectionZO = inputs.unjitteredViewProjZO;
            vb.TimeParams = { world.SceneTime, world.PrevSceneTime, view.DeltaTime, 0.0f };
            vb.VisualizeMode = (!base.CaptureActive && !base.PlanarActive)
                ? settings.NaniteVisualize : NaniteVisualizeMode::None;
            vis.EnableNaniteVisualize = (vb.VisualizeMode != NaniteVisualizeMode::None);
            vb.VisualizeTargetRes = base.Output;
            vb.VisualizeTargetRTV = inputs.colorRTV;
            vb.VisualizeTargetFormat = base.DisplayColorFormat;
            vb.VGBindings = fs.VGBindings;

            if (vis.VisGBufferTex[0] && vis.VisGBufferTex[1] && vis.VisGBufferTex[2] && vis.VisGBufferTex[3]) {
                for (size_t gi = 0u; gi < 4u; ++gi) {
                    vb.GBuffer[gi] = vis.VisGBufferTex[gi];
                    vb.GBufferRes[gi] = graph.Import("VisGBuffer_" + std::to_string(gi), vis.VisGBufferTex[gi]->GetNative());
                }
            } else {
                if (!m_VisibilityBufferScenePass->EnsureFallbackGBuffer(*viewVis)) {
                    return false;
                }
                for (size_t gi = 0u; gi < 4u; ++gi) {
                    vb.GBuffer[gi] = &viewVis->FallbackGBuffer[gi];
                    vb.GBufferRes[gi] = graph.Import("VisGBuffer_" + std::to_string(gi), viewVis->FallbackGBuffer[gi].GetNative());
                }
            }
            const bool useVisBufferSW =
                m_VisibilityBufferScenePass->IsSWRasterAvailable() &&
                (settings.NaniteSWThresholdPx > 0.0f || settings.EnableNaniteTessellation);
            if (useVisBufferSW) {
                vb.EnableSWRasterAndDepthExport = true;
                vb.VisBuffer64UsesBufferFallback =
                    m_VisibilityBufferScenePass->UsesSWBufferFallback() ||
                    (settings.ForceNaniteSWBufferFallback && m_VisibilityBufferScenePass->SupportsSWBufferFallback());
                if (vb.VisBuffer64UsesBufferFallback) {
                    if (vis.VisBuffer64Buf && vis.VisBuffer64Buf->IsValid()) {
                        vb.VisBuffer64Buffer = vis.VisBuffer64Buf;
                    } else if (m_VisibilityBufferScenePass->EnsureFallbackVisBuffer64(*viewVis, true)) {
                        vb.VisBuffer64Buffer = &viewVis->FallbackVisBuffer64Buffer;
                    } else {
                        vb.EnableSWRasterAndDepthExport = false;
                    }
                } else {
                    if (vis.VisBuffer64ImageTex && vis.VisBuffer64ImageTex->IsValid()) {
                        vb.VisBuffer64ImageTex = vis.VisBuffer64ImageTex;
                        vb.VisBuffer64ImageRes = graph.Import("VisBuffer64", vis.VisBuffer64ImageTex->GetNative(), false);
                    } else if (m_VisibilityBufferScenePass->EnsureFallbackVisBuffer64(*viewVis, false)) {
                        vb.VisBuffer64ImageTex = &viewVis->FallbackVisBuffer64Image;
                        vb.VisBuffer64ImageRes = graph.Import("VisBuffer64", viewVis->FallbackVisBuffer64Image.GetNative(), false);
                    } else {
                        vb.EnableSWRasterAndDepthExport = false;
                    }
                }
            }
        }
        s.visSceneGuard.Pass = m_VisibilityBufferScenePass.get();
        s.visSceneGuard.Stamped = false;
        s.decalScopeGuard.Pass = m_DecalBufferPass.get();
        s.vsmScopeGuard.Pass = m_VSMRenderPass.get();
        s.vsmScopeGuard.CullPass = m_VSMClusterCull.get();
        s.vsmScopeGuard.RasterPass = m_VSMShadowRaster.get();
        s.terrainScopeGuard.DeformationPass = m_TerrainDeformationPass.get();
        s.terrainScopeGuard.HeightfieldPass = m_TerrainHeightfieldPass.get();
        s.terrainScopeGuard.ShadowPass = m_TerrainShadowPass.get();
        return true;
    }

}
