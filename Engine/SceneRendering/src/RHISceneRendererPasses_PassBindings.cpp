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


    bool RHISceneRenderer::BindFramePasses(FrameRecordState& s) {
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
        const auto& explicitVisRequested = s.explicitVisRequested;
        const auto& earlyHasNaniteDeformOptIn = s.earlyHasNaniteDeformOptIn;
        const auto& hasIsolatedVSMState = s.hasIsolatedVSMState;
        const auto& activeBindlessTier = s.activeBindlessTier;
        const auto& backendPolicy = s.backendPolicy;
        const auto& viewKey = s.viewKey;
        const auto& activeDecalIndices = s.activeDecalIndices;
        const auto& decalTelemetry = s.decalTelemetry;
        const auto& preserveColor = s.preserveColor;
        const auto& preserveDepth = s.preserveDepth;
        const auto& clearDepthSubRect = s.clearDepthSubRect;
        const auto& captureLinearHdr = s.captureLinearHdr;
        const auto& usePostOpaqueSurfaceNormal = s.usePostOpaqueSurfaceNormal;
        const auto& prevDecalCorrespondenceRes = s.prevDecalCorrespondenceRes;
        const auto& captureActive = s.captureActive;
        const auto& planarActive = s.planarActive;
        const auto& reverseWinding = s.reverseWinding;
        const auto& allowCaptureTransparent = s.allowCaptureTransparent;
        const auto& allowCaptureParticlesAndOverlays = s.allowCaptureParticlesAndOverlays;
        const auto& sceneDepthWrapper = s.sceneDepthWrapper;
        const auto& sceneDepthHasSRV = s.sceneDepthHasSRV;
        const auto& useDecals = s.useDecals;
        const auto& useGTAO = s.useGTAO;
        const auto& useSSR = s.useSSR;
        const auto& useHiZVisual = s.useHiZVisual;
        const auto& visLevel = s.visLevel;
        const auto& usePlanarResolve = s.usePlanarResolve;
        const auto& useSSS = s.useSSS;
        const auto& geometrySurfaceReady = s.geometrySurfaceReady;
        const auto& useSurfaceNormalPrepass = s.useSurfaceNormalPrepass;
        const auto& useSurfaceNormal = s.useSurfaceNormal;
        const auto& normalPassName = s.normalPassName;
        const auto& useFog = s.useFog;
        const auto& useDDGI = s.useDDGI;
        const auto& useVelocity = s.useVelocity;
        const auto& useReactive = s.useReactive;
        const auto& useTAA = s.useTAA;
        const auto& useAutoExposure = s.useAutoExposure;
        const auto& useBloom = s.useBloom;
        const auto& resetAutoExposure = s.resetAutoExposure;
        const auto& needDecalZeroClear = s.needDecalZeroClear;
        const auto& decalHashActiveThisFrame = s.decalHashActiveThisFrame;
        const auto& copyVFXDepth = s.copyVFXDepth;
        const auto& wantVisBufferGBuffer = s.wantVisBufferGBuffer;
        const auto& wantVisBufferSW = s.wantVisBufferSW;
        const auto& swUsesBufferFallback = s.swUsesBufferFallback;
        const auto& visGBufferTex = s.visGBufferTex;
        const auto& visBuffer64ImageTex = s.visBuffer64ImageTex;
        const auto& visBuffer64Buf = s.visBuffer64Buf;
        const auto& sceneColor = s.sceneColor;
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
        const auto& gtaoDepth = s.gtaoDepth;
        const auto& gtaoStorage = s.gtaoStorage;
        const auto& gtaoResolvedStorage = s.gtaoResolvedStorage;
        const auto& ssrStorage = s.ssrStorage;
        const auto& reflectionEnvironment = s.reflectionEnvironment;
        const auto& reflectionResponse = s.reflectionResponse;
        const auto& ssrColorResources = s.ssrColorResources;
        const auto& hizResources = s.hizResources;
        const auto& ssrColorTargets = s.ssrColorTargets;
        const auto& sssDiffuseRes = s.sssDiffuseRes;
        const auto& sssControlRes = s.sssControlRes;
        const auto& sssCrispRes = s.sssCrispRes;
        const auto& sssTempRes = s.sssTempRes;
        const auto& planarColorResource = s.planarColorResource;
        const auto& bloomResources = s.bloomResources;
        const auto& bloomTargets = s.bloomTargets;
        const auto& ddgiCaptureColorRes = s.ddgiCaptureColorRes;
        const auto& ddgiCaptureDepthRes = s.ddgiCaptureDepthRes;
        const auto& ddgiOutput = s.ddgiOutput;
        const auto& ddgiDistanceOutput = s.ddgiDistanceOutput;
        const auto& velocityTex = s.velocityTex;
        const auto& motionPreviousDepth = s.motionPreviousDepth;
        const auto& velocityTarget = s.velocityTarget;
        const auto& motionDepth = s.motionDepth;
        const auto& reactiveTex = s.reactiveTex;
        const auto& reactiveTarget = s.reactiveTarget;
        const auto& temporalSelection = s.temporalSelection;
        const auto& historyRead = s.historyRead;
        const auto& historyWrite = s.historyWrite;
        const auto& taaHistoryRead = s.taaHistoryRead;
        const auto& taaHistoryWrite = s.taaHistoryWrite;
        const auto& taaHistoryDepth = s.taaHistoryDepth;
        const auto& fogHistoryRead = s.fogHistoryRead;
        const auto& fogHistoryWrite = s.fogHistoryWrite;
        const auto& fogHistoryInput = s.fogHistoryInput;
        const auto& fogHistoryOutput = s.fogHistoryOutput;
        const auto& fogScattering = s.fogScattering;
        const auto& fogIntegrated = s.fogIntegrated;
        const auto& fogResolved = s.fogResolved;
        const auto& activeFogConstants = s.activeFogConstants;
        const auto& forwardOutSlot = s.forwardOutSlot;
        const auto& sssInSlot = s.sssInSlot;
        const auto& sssOutSlot = s.sssOutSlot;
        const auto& sssNeedsColorCopy = s.sssNeedsColorCopy;
        const auto& sssNeedsDepthCopy = s.sssNeedsDepthCopy;
        const auto& sssDepthTex = s.sssDepthTex;
        const auto& sssDepthRes = s.sssDepthRes;
        const auto& ssrInSlot = s.ssrInSlot;
        const auto& ssrOutSlot = s.ssrOutSlot;
        const auto& ssrNeedsColorCopy = s.ssrNeedsColorCopy;
        const auto& ssrNeedsDepthCopy = s.ssrNeedsDepthCopy;
        const auto& ssrDepthTex = s.ssrDepthTex;
        const auto& ssrDepthRes = s.ssrDepthRes;
        const auto& planarInSlot = s.planarInSlot;
        const auto& planarOutSlot = s.planarOutSlot;
        const auto& planarNeedsColorCopy = s.planarNeedsColorCopy;
        const auto& planarNeedsDepthCopy = s.planarNeedsDepthCopy;
        const auto& planarDepthTex = s.planarDepthTex;
        const auto& planarDepthRes = s.planarDepthRes;
        const auto& fogInSlot = s.fogInSlot;
        const auto& fogOutSlot = s.fogOutSlot;
        const auto& fogNeedsColorCopy = s.fogNeedsColorCopy;
        const auto& fogNeedsDepthCopy = s.fogNeedsDepthCopy;
        const auto& fogDepthTex = s.fogDepthTex;
        const auto& fogDepthRes = s.fogDepthRes;
        const auto& refractionNeedsDepthCopy = s.refractionNeedsDepthCopy;
        const auto& hasVFXPre = s.hasVFXPre;
        const auto& hasVFXPost = s.hasVFXPost;
        const auto& vfxPreDepthTex = s.vfxPreDepthTex;
        const auto& vfxPreDepthRes = s.vfxPreDepthRes;
        const auto& vfxPreCopyDepth = s.vfxPreCopyDepth;
        const auto& vfxPostDepthTex = s.vfxPostDepthTex;
        const auto& vfxPostDepthRes = s.vfxPostDepthRes;
        const auto& vfxPostCopyDepth = s.vfxPostCopyDepth;
        const auto& aeInputTex = s.aeInputTex;
        const auto& aeInputRes = s.aeInputRes;
        const auto& aeNeedsCopy = s.aeNeedsCopy;
        const auto& bloomInputTex = s.bloomInputTex;
        const auto& bloomInputRes = s.bloomInputRes;
        const auto& bloomOutputTex = s.bloomOutputTex;
        const auto& bloomOutputRes = s.bloomOutputRes;
        const auto& bloomNeedsCopy = s.bloomNeedsCopy;
        const auto& taaNeedsSourceCopy = s.taaNeedsSourceCopy;
        const auto& taaNeedsDepthCopy = s.taaNeedsDepthCopy;
        const auto& taaCopyColorToScene = s.taaCopyColorToScene;
        const auto& taaInputTex = s.taaInputTex;
        const auto& taaInputRes = s.taaInputRes;
        const auto& taaDepthTex = s.taaDepthTex;
        const auto& taaDepthRes = s.taaDepthRes;
        const auto& toneMapInputTex = s.toneMapInputTex;
        const auto& toneMapInputRes = s.toneMapInputRes;
        const auto& stage1GeomNormalTex = s.stage1GeomNormalTex;
        const auto& stage1LayerMaskTex = s.stage1LayerMaskTex;
        const auto& decalDBufferBaseColorTex = s.decalDBufferBaseColorTex;
        const auto& decalDBufferNormalTex = s.decalDBufferNormalTex;
        const auto& decalDBufferRoughMetalTex = s.decalDBufferRoughMetalTex;
        const auto& decalCorrespondenceTex = s.decalCorrespondenceTex;
        const auto& prevDecalCorrespondenceTex = s.prevDecalCorrespondenceTex;
        const auto& stage1GeomNormalRes = s.stage1GeomNormalRes;
        const auto& stage1LayerMaskRes = s.stage1LayerMaskRes;
        const auto& decalDBufferBaseColorRes = s.decalDBufferBaseColorRes;
        const auto& decalDBufferNormalRes = s.decalDBufferNormalRes;
        const auto& decalDBufferRoughMetalRes = s.decalDBufferRoughMetalRes;
        const auto& decalCorrespondenceRes = s.decalCorrespondenceRes;
        const auto& captureOriented = s.captureOriented;
        const auto& captureCubemap = s.captureCubemap;
        const auto& worldHasAdmittedMeshlets = s.worldHasAdmittedMeshlets;
        const auto& useClusteredLighting = s.useClusteredLighting;
        auto& fs = s.fs;

        fs.EnableBindlessMaterials = settings.EnableBindlessMaterials &&
            !m_SimulateBindlessTierZeroForTest &&
            RHI::RHIBindlessRegistry::Get().IsInitialized();

        ViewRoutePolicyInput routeInput{};
        routeInput.ViewKind = view.Kind;
        routeInput.EffectiveMSAASamples = activeSampleCount;
        routeInput.HasDepth = (sceneDepthTexture != nullptr);
        routeInput.IsSubCapture = captureActive || planarActive;
        routeInput.HasAdmittedMeshletProducts = explicitVisRequested || worldHasAdmittedMeshlets;
        routeInput.HasSkeletalMeshes = !world.Skins.empty();
        routeInput.HasNaniteDeformationOptInSkins = earlyHasNaniteDeformOptIn;
        routeInput.HasIsolatedVSMState = hasIsolatedVSMState;
        routeInput.HasDeformedVertexArena = (fs.DeformedSkinSlice.ActiveSkinCount > 0u);
        routeInput.RequestClusteredLighting = settings.EnableClusteredLighting;
        routeInput.RequestBindlessMaterials = settings.EnableBindlessMaterials;
        routeInput.RequestRayTracing = requestRayTracing;
        routeInput.ActiveDecalCount = static_cast<uint32_t>(activeDecalIndices.size());
        routeInput.BindlessTier = activeBindlessTier;
        m_LastEffectiveViewRoute = ResolveEffectiveViewRoute(backendPolicy, settings, routeInput);
        const uint64_t vsmViewKey = (view.Kind == RenderViewKind::Main)
            ? 0ull
            : (m_ActiveViewOverrides ? m_ActiveViewOverrides->ViewInstanceKey : 0ull);
        VirtualShadowMapManager* activeVSMManager = nullptr;
        bool useVSM =
            m_LastEffectiveViewRoute.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps &&
            !captureActive && !planarActive && activeSampleCount == 1 &&
            sceneDepthTexture != nullptr && sceneDepthDSV != nullptr && sceneDepthHasSRV &&
            sceneDepthWrapper != nullptr && sceneDepthWrapper->IsValid() && sceneDepthWrapper->GetSRV() != nullptr &&
            m_VSMRenderPass && m_VSMRenderPass->IsInitialized() && m_VSMRenderPass->SupportsVSM();
        bool vsmExhaustionFallback = false;
        if (useVSM) {
            auto& mgrSlotPtr = m_VSMManagersByView[vsmViewKey];
            if (!mgrSlotPtr) {
                mgrSlotPtr = std::make_unique<VirtualShadowMapManager>();
            }
            if (!mgrSlotPtr->Init(*m_Device, settings.VSMPhysicalPoolBudgetMB)) {
                useVSM = false;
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
                if (!mgrSlotPtr->BeginFrame(world, camera, settings, width, height, viewCtx.Diagnostics().GetFrame().FrameIndex)) {
                    useVSM = false;
                } else if (settings.VSMAllowM23ExhaustionFallback && mgrSlotPtr->IsExhaustionM23FallbackRecommended()) {
                    useVSM = false;
                    vsmExhaustionFallback = true;
                } else {
                    activeVSMManager = mgrSlotPtr.get();
                }
            }
        }
        if (!useVSM && m_LastEffectiveViewRoute.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps) {
            m_LastEffectiveViewRoute.ShadowRoute = EffectiveShadowRoute::M23CascadedAndLocal;
            m_LastEffectiveViewRoute.ForwardDepthPrepassRequired = false;
            if (vsmExhaustionFallback) {
                m_LastEffectiveViewRoute.ShadowRouteReason = "vsm_pool_exhaustion_m23_fallback";
            } else {
                m_LastEffectiveViewRoute.ShadowRouteReason = !sceneDepthHasSRV
                    ? "vsm_depth_srv_unavailable"
                    : "vsm_route_prerequisites_unavailable";
            }
            viewCtx.Diagnostics().AddFallback(
                "VirtualShadowMaps fell back to M23CascadedAndLocal: " + m_LastEffectiveViewRoute.ShadowRouteReason);
        }
        const bool useForwardDepthPrepass = useVSM && !useDecals;
        fs.UseVSM = useVSM;
        fs.ActiveVSMManager = activeVSMManager;
        fs.UseForwardDepthPrepass = useForwardDepthPrepass;
        if (!useDecals && m_LastEffectiveViewRoute.DecalRoute == EffectiveDecalRoute::NativeDBuffer) {
            m_LastEffectiveViewRoute.DecalRoute = EffectiveDecalRoute::FallbackBaseSurface;
            m_LastEffectiveViewRoute.DecalRouteReason = !sceneDepthHasSRV
                ? "decal_depth_srv_unavailable"
                : "decal_buffer_pass_unavailable";
            viewCtx.Diagnostics().AddFallback(
                "Projected decals fell back to base surface: " + m_LastEffectiveViewRoute.DecalRouteReason);
        }

        RenderDecalDiagnostic decalDiag{};
        decalDiag.ActiveDecalCount = (m_LastEffectiveViewRoute.DecalRoute == EffectiveDecalRoute::NativeDBuffer)
            ? static_cast<uint32_t>(activeDecalIndices.size())
            : 0u;
        decalDiag.OmittedViewDecalCount = decalTelemetry.OmittedViewDecals;
        if (m_DecalBufferPass && useDecals) {
            const auto gpuTele = m_DecalBufferPass->GetLatestTelemetry();
            decalDiag.TileOverflowCount = gpuTele.TileOverflowCount;
            decalDiag.MaxTileOccupancy = gpuTele.MaxTileDecalOccupancy;
        }
        decalDiag.EffectiveDecalRoute = DecalRouteName(m_LastEffectiveViewRoute.DecalRoute);
        decalDiag.ProbeStorageSummary = ProbeStorageModeName(m_LastEffectiveViewRoute.ProbeStorageMode);
        viewCtx.Diagnostics().SetDecalDiagnostic(std::move(decalDiag));

        bool useVisibilityBuffer = m_LastEffectiveViewRoute.VisibilityBufferActive &&
            (settings.GeometryRouteMode == GeometryVisibilityMode::Auto ||
             settings.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed ||
             settings.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader) &&
            !captureActive && !planarActive && activeSampleCount == 1 &&
            sceneDepthTexture != nullptr && sceneDepthDSV != nullptr && sceneDepthHasSRV &&
            sceneDepthWrapper != nullptr && sceneDepthWrapper->IsValid() && sceneDepthWrapper->GetSRV() != nullptr &&
            viewportPixelRect.IsFullTarget(width, height) &&
            m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->IsValid() &&
            fs.GeometryArena && fs.GeometryArena->IsValid() && fs.InstanceSlice.Valid;
        if (m_LastEffectiveViewRoute.VisibilityBufferActive && !useVisibilityBuffer) {
            m_LastEffectiveViewRoute.VisibilityBufferActive = false;
            m_LastEffectiveViewRoute.ReceiverSurfacePrepRequired = false;
            m_LastEffectiveViewRoute.GeometryRoute = EffectiveGeometryRoute::CPUForward;
            m_LastEffectiveViewRoute.GeometryReason = "visibility_buffer_runtime_preconditions_unmet";
            viewCtx.Diagnostics().AddFallback(
                "visibility_buffer_fallback: runtime preconditions unmet; using CPUForward");
        }
        if (useVisibilityBuffer) {
            m_LastEffectiveViewRoute.SharedDepthForwardArbitrationRequired = !world.Skins.empty() || !world.Meshes.empty();
        }
        fs.DeferOpaqueBatchPrep = useVisibilityBuffer;
        fs.OpaqueBatchesPrepared = false;
        fs.OpaqueBatchPrepCount = 0u;
        fs.ClearStage1Targets = useDecals && !useVisibilityBuffer;
        viewCtx.Diagnostics().SetEffectiveRoute(BuildEffectiveRouteReport(
            m_LastEffectiveViewRoute,
            GetActiveProbeStorageSummary(
                m_LastEffectiveViewRoute.ProbeStorageMode == EffectiveProbeStorageMode::Octahedral
                    ? ReflectionProbeStorageMode::Octahedral
                    : ReflectionProbeStorageMode::Cubemap)));

        const uint64_t visViewKey = viewKey;
        if (m_VisibilityBufferScenePass && (!useVisibilityBuffer || view.CameraCut)) {
            m_VisibilityBufferScenePass->ResetViewHistory(visViewKey);
        }

        Passes::VisibilityBufferSceneBinding visBinding{};
        RenderGraph::Resource visReceiverNormalRes = UINT32_MAX;
        const RHI::RHITexture* visReceiverNormalTex = nullptr;
        RenderGraph::Resource visReceiverMotionRes = UINT32_MAX;
        const RHI::RHITexture* visReceiverMotionTex = nullptr;
        if (useVisibilityBuffer) {
            auto* viewVis = m_VisibilityBufferScenePass->EnsureViewResources(
                visViewKey, width, height, m_Device->GetEpoch());
            if (!viewVis) {
                return false;
            }
            const uint32_t currSlot = viewVis->CorrespondenceSlot & 1u;
            const uint32_t prevSlot = currSlot ^ 1u;
            visBinding.Enabled = true;
            visBinding.ViewKey = visViewKey;
            visBinding.FrameState = &fs;
            visBinding.EffectiveRoute = &m_LastEffectiveViewRoute;
            visBinding.VisBufferTarget = graph.Import("VisBufferTarget", viewVis->VisBuffer.GetNative());
            visBinding.SceneDepth = sceneDepth;
            visBinding.ForwardOutColor = forwardOutSlot.Res;
            visBinding.ScratchResolveColor = graph.Import("VisScratchResolve", viewVis->ResolveColor.GetNative());
            visBinding.ReceiverNormal = graph.Import("VisReceiverNormal", viewVis->ReceiverNormal.GetNative());
            visReceiverNormalRes = visBinding.ReceiverNormal;
            visReceiverNormalTex = &viewVis->ReceiverNormal;
            visBinding.ReceiverMaterial = graph.Import("VisReceiverMaterial", viewVis->ReceiverMaterial.GetNative());
            visBinding.ReceiverMotionValidity = graph.Import("VisReceiverMotionValidity", viewVis->ReceiverMotionValidity.GetNative());
            visReceiverMotionRes = visBinding.ReceiverMotionValidity;
            visReceiverMotionTex = &viewVis->ReceiverMotionValidity;
            visBinding.CurrCorrespondence = graph.Import("VisCurrCorr", viewVis->Correspondence[currSlot].GetNative());
            visBinding.PrevCorrespondence = viewVis->HasPrevCorrespondence
                ? graph.Import("VisPrevCorr", viewVis->Correspondence[prevSlot].GetNative(), true)
                : visBinding.CurrCorrespondence;
            visBinding.ReflectionEnvironment = reflectionEnvironment;
            visBinding.ReflectionResponse = reflectionResponse;
            visBinding.GTAOResolved = gtaoResolvedStorage;
            visBinding.OpaqueSceneDepth = gtaoDepth;
            visBinding.DDGIOutput = ddgiOutput;
            visBinding.DDGIDistanceOutput = ddgiDistanceOutput;
            visBinding.ReflectionEnvironmentTex = viewTargets->Get(RHIViewTarget::ReflectionEnvironment);
            visBinding.ReflectionResponseTex = viewTargets->Get(RHIViewTarget::ReflectionResponse);
            const auto histPtrs = viewVis->OcclusionHiZ.GetHistoryLevelPtrs();
            const auto curPtrs = viewVis->OcclusionHiZ.GetCurrentLevelPtrs();
            visBinding.HistoryHiZResources.reserve(histPtrs.size());
            visBinding.CurrentHiZResources.reserve(curPtrs.size());
            for (size_t li = 0u; li < histPtrs.size(); ++li) {
                visBinding.HistoryHiZResources.push_back(
                    graph.Import("VisHiZHist_" + std::to_string(li), histPtrs[li]->GetNative(), true));
            }
            for (size_t li = 0u; li < curPtrs.size(); ++li) {
                visBinding.CurrentHiZResources.push_back(
                    graph.Import("VisHiZCur_" + std::to_string(li), curPtrs[li]->GetNative(), false));
            }
            if (auto* failOpen = viewVis->OcclusionHiZ.GetFailOpenTexture(); failOpen && failOpen->IsValid()) {
                visBinding.FailOpenHiZResource = graph.Import("VisHiZFailOpen", failOpen->GetNative(), true);
            }
            visBinding.DepthTargetGeneration = std::max<uint64_t>(1ull, sceneDepthWrapper->GetHandle().Generation);
            visBinding.DepthTextureWrapper = sceneDepthWrapper;
            visBinding.SceneDepthDSV = sceneDepthDSV;
            visBinding.ForwardOutTextureWrapper = forwardOutSlot.Tex;
            visBinding.ForwardOutNative = forwardOutSlot.Native;
            visBinding.ForwardOutRTV = forwardOutSlot.RTV;
            visBinding.SceneTargetFormat = sceneTargetFormat;
            visBinding.DepthFormat = m_CurrentDepthFormat;
            visBinding.Width = width;
            visBinding.Height = height;
            visBinding.PreserveDepth = preserveDepth;
            visBinding.LinearHDROutput = (useToneMap || captureLinearHdr);
            visBinding.ResolveInPlace = (forwardOutSlot.Tex && forwardOutSlot.Tex->IsValid() &&
                forwardOutSlot.Tex->GetFormat() == RHITextureFormat::RGBA16_FLOAT &&
                forwardOutSlot.Tex->GetUAV() != nullptr);
            visBinding.RunStage1Extract = useDecals;
            visBinding.Stage1GeomNormalRes = stage1GeomNormalRes;
            visBinding.Stage1LayerMaskRes = stage1LayerMaskRes;
            visBinding.Stage1GeomNormalTex = stage1GeomNormalTex;
            visBinding.Stage1LayerMaskTex = stage1LayerMaskTex;
            visBinding.DecalDBufferBaseColorRes = useDecals ? decalDBufferBaseColorRes : UINT32_MAX;
            visBinding.DecalDBufferNormalRes = useDecals ? decalDBufferNormalRes : UINT32_MAX;
            visBinding.DecalDBufferRoughMetalRes = useDecals ? decalDBufferRoughMetalRes : UINT32_MAX;
            visBinding.DecalCorrespondenceHashRes = decalHashActiveThisFrame ? decalCorrespondenceRes : UINT32_MAX;
            visBinding.DecalDBufferBaseColorTex = useDecals ? decalDBufferBaseColorTex : nullptr;
            visBinding.DecalDBufferNormalTex = useDecals ? decalDBufferNormalTex : nullptr;
            visBinding.DecalDBufferRoughMetalTex = useDecals ? decalDBufferRoughMetalTex : nullptr;
            visBinding.DecalCorrespondenceHashTex = decalHashActiveThisFrame ? decalCorrespondenceTex : nullptr;
            visBinding.ViewProjectionZO = viewProjZO;
            visBinding.UnjitteredViewProjectionZO = unjitteredViewProjZO;
            visBinding.TimeParams = { world.SceneTime, world.PrevSceneTime, view.DeltaTime, 0.0f };
            visBinding.VisualizeMode = (!captureActive && !planarActive)
                ? settings.NaniteVisualize
                : NaniteVisualizeMode::None;
            visBinding.VisualizeTargetRes = output;
            visBinding.VisualizeTargetRTV = colorRTV;
            visBinding.VisualizeTargetFormat = m_CurrentColorFormat;
            if (visGBufferTex[0] && visGBufferTex[1] && visGBufferTex[2] && visGBufferTex[3]) {
                for (size_t gi = 0u; gi < 4u; ++gi) {
                    visBinding.GBuffer[gi] = visGBufferTex[gi];
                    visBinding.GBufferRes[gi] = graph.Import("VisGBuffer_" + std::to_string(gi), visGBufferTex[gi]->GetNative());
                }
            } else {
                if (!m_VisibilityBufferScenePass->EnsureFallbackGBuffer(*viewVis)) {
                    return false;
                }
                for (size_t gi = 0u; gi < 4u; ++gi) {
                    visBinding.GBuffer[gi] = &viewVis->FallbackGBuffer[gi];
                    visBinding.GBufferRes[gi] = graph.Import("VisGBuffer_" + std::to_string(gi), viewVis->FallbackGBuffer[gi].GetNative());
                }
            }
            const bool useVisBufferSW =
                m_VisibilityBufferScenePass->IsSWRasterAvailable() &&
                settings.NaniteSWThresholdPx > 0.0f;
            if (useVisBufferSW) {
                visBinding.EnableSWRasterAndDepthExport = true;
                visBinding.VisBuffer64UsesBufferFallback =
                    m_VisibilityBufferScenePass->UsesSWBufferFallback() ||
                    (settings.ForceNaniteSWBufferFallback && m_VisibilityBufferScenePass->SupportsSWBufferFallback());
                if (visBinding.VisBuffer64UsesBufferFallback) {
                    if (visBuffer64Buf && visBuffer64Buf->IsValid()) {
                        visBinding.VisBuffer64Buffer = visBuffer64Buf;
                    } else if (m_VisibilityBufferScenePass->EnsureFallbackVisBuffer64(*viewVis, true)) {
                        visBinding.VisBuffer64Buffer = &viewVis->FallbackVisBuffer64Buffer;
                    } else {
                        visBinding.EnableSWRasterAndDepthExport = false;
                    }
                } else {
                    if (visBuffer64ImageTex && visBuffer64ImageTex->IsValid()) {
                        visBinding.VisBuffer64ImageTex = visBuffer64ImageTex;
                        visBinding.VisBuffer64ImageRes = graph.Import(
                            "VisBuffer64", visBuffer64ImageTex->GetNative(), false);
                    } else if (m_VisibilityBufferScenePass->EnsureFallbackVisBuffer64(*viewVis, false)) {
                        visBinding.VisBuffer64ImageTex = &viewVis->FallbackVisBuffer64Image;
                        visBinding.VisBuffer64ImageRes = graph.Import(
                            "VisBuffer64", viewVis->FallbackVisBuffer64Image.GetNative(), false);
                    } else {
                        visBinding.EnableSWRasterAndDepthExport = false;
                    }
                }
            }
        }
        if (m_VisibilityBufferScenePass) {
            m_VisibilityBufferScenePass->SetFrameInputs(visBinding);
        }
        if (!captureActive && !planarActive &&
            settings.NaniteVisualize != NaniteVisualizeMode::None &&
            (!useVisibilityBuffer || !m_VisibilityBufferScenePass ||
             !m_VisibilityBufferScenePass->IsNaniteVisualizeAvailable())) {
            viewCtx.Diagnostics().AddFallback(
                "nanite_visualize_unavailable: VisibilityBuffer route inactive (MSAA 1x and Visibility route required)");
        }
        s.visSceneGuard.Pass = m_VisibilityBufferScenePass.get();
        s.visSceneGuard.Stamped = false;

        if (m_VFXSimulationPass) {
            m_VFXSimulationPass->SetFrameInputs({
                settings.EnableParticles && m_VFXSimulationPass->HasPendingOrActiveGpuWork(),
                &fs.DispatchCount
            });
        }
        if (m_VFXViewPreparePass) {
            m_VFXViewPreparePass->SetFrameInputs({
                settings.EnableParticles && m_VFXViewPreparePass->HasPendingWork(),
                &fs.DispatchCount
            });
        }
        if (m_VFXTranslucentPass) {
            m_VFXTranslucentPass->ResetViewPreparation();
        }
        m_ForwardOpaquePass->LightingAndShadowsStage().SetFrameInputs({
            &fs, &m_MaterialTextures, &m_LightingService, &m_ReflectionService,
            &reflectionFrame, &m_LastLightingFrame, &m_LastReflectionFrame,
            EffectiveReflectionCaptureSource(world)
        });

        if (m_ClusterLightCullPass) {
            m_ClusterLightCullPass->SetFrameInputs({
                useClusteredLighting,
                m_ClusterLightCuller.get(),
                &fs.DispatchCount
            });
        }

        const bool copyVisNormalsToSurface =
            usePostOpaqueSurfaceNormal && useVisibilityBuffer && visReceiverNormalTex != nullptr;
        m_GeometrySurfacePass->SurfaceNormalStage().SetFrameInputs({
            Passes::GeometrySurfaceMode::SurfaceNormals, useSurfaceNormal, normalPassName,
            sceneDepth, useSurfaceNormalPrepass ? gtaoDepth : sceneDepth, sceneNormal, {}, {}, {},
            useSurfaceNormalPrepass, &fs.DrawList, m_DrawListBuilder.get(),
            m_OpaqueSceneNormal, m_OpaqueSceneDepth, nullptr, nullptr, nullptr,
            sceneDepthDSV, m_CurrentDepthFormat, activeSampleCount, width, height,
            useSurfaceNormalPrepass, reverseWinding, settings.EnableParticles, m_VFXTranslucentPass.get(),
            viewProjZO, unjitteredViewProjZO, temporalSelection,
            &m_ForwardOpaquePass->GetDescriptorPool(), m_ForwardOpaquePass->GetDefaultDescriptorSet(),
            m_ForwardOpaquePass->GetSceneConstantBuffer().GetCBV(),
            m_ForwardOpaquePass->GetDefaultInstanceBuffer().GetCBV(), &m_LastDrawCallCount, &fs,
            nullptr, nullptr, nullptr, nullptr, nullptr,
            useVisibilityBuffer && (useDecals || !useGTAO),
            copyVisNormalsToSurface,
            copyVisNormalsToSurface,
            visReceiverNormalRes,
            visReceiverNormalTex
        });

        m_GTAOPass->SetFrameInputs({
            useGTAO, true,
            {baseSceneColorRes, output, sceneDepth, gtaoDepth, useDecals ? stage1GeomNormalRes : sceneNormal, gtaoStorage, gtaoResolvedStorage, useDecals},
            &world, &camera, &settings, viewTargets, projZO,
            baseSceneTargetTexture, sceneDepthTexture, baseSceneTargetRTV, sceneTargetFormat,
            width, height, &fs.DispatchCount,
            m_OpaqueSceneColor, m_OpaqueSceneDepth, useDecals ? stage1GeomNormalTex : m_OpaqueSceneNormal,
            useDecals
        });

        if (m_DecalBufferPass) {
            Passes::DecalBufferFrameBinding decalBind{};
            decalBind.Enabled = useDecals;
            if (useDecals) {
                decalBind.World = &world;
                decalBind.Camera = &camera;
                decalBind.Settings = &settings;
                decalBind.MaterialTextures = &m_MaterialTextures;
                decalBind.ActiveDecalIndices = activeDecalIndices;
                decalBind.OmittedViewDecalCount = decalTelemetry.OmittedViewDecals;
                decalBind.ViewProjectionZO = viewProjZO;
                decalBind.InvViewProjectionZO = glm::inverse(viewProjZO);
                decalBind.Jitter = { jitterX, jitterY };
                decalBind.Width = width;
                decalBind.Height = height;
                decalBind.SceneDepthTex = sceneDepthWrapper;
                decalBind.Stage1GeomNormalTex = stage1GeomNormalTex;
                decalBind.Stage1LayerMaskTex = stage1LayerMaskTex;
                decalBind.DBufferBaseColorTex = decalDBufferBaseColorTex;
                decalBind.DBufferNormalTex = decalDBufferNormalTex;
                decalBind.DBufferRoughMetalTex = decalDBufferRoughMetalTex;
                decalBind.CorrespondenceHashTex = decalCorrespondenceTex;
                decalBind.SceneDepthRes = sceneDepth;
                decalBind.Stage1GeomNormalRes = stage1GeomNormalRes;
                decalBind.Stage1LayerMaskRes = stage1LayerMaskRes;
                decalBind.DBufferBaseColorRes = decalDBufferBaseColorRes;
                decalBind.DBufferNormalRes = decalDBufferNormalRes;
                decalBind.DBufferRoughMetalRes = decalDBufferRoughMetalRes;
                decalBind.CorrespondenceHashRes = decalCorrespondenceRes;
                decalBind.DispatchCount = &fs.DispatchCount;
                decalBind.Diagnostics = &viewCtx.Diagnostics();
            }
            m_DecalBufferPass->SetFrameInputs(std::move(decalBind));
        }
        s.decalScopeGuard.Pass = m_DecalBufferPass.get();
        if (m_DecalBufferPass) {
            m_DecalBufferPass->SetClearCorrespondenceTarget(
                needDecalZeroClear ? decalCorrespondenceTex : nullptr,
                needDecalZeroClear ? decalCorrespondenceRes : UINT32_MAX,
                width, height, &fs.DispatchCount);
        }

        if (m_VSMRenderPass) {
            Passes::VSMMarkPagesBinding vsmBind{};
            vsmBind.Enabled = useVSM && (activeVSMManager != nullptr);
            if (vsmBind.Enabled) {
                vsmBind.ShadowRasterActive =
                    m_VSMShadowRaster && m_VSMShadowRaster->IsRasterReady() &&
                    m_VSMClusterCull && m_VSMClusterCull->IsComputeReady();
                vsmBind.Manager = activeVSMManager;
                vsmBind.SceneDepthTex = sceneDepthWrapper;
                vsmBind.SceneDepthRes = sceneDepth;
                vsmBind.Width = width;
                vsmBind.Height = height;
                vsmBind.DispatchCount = &fs.DispatchCount;
                if (useVisibilityBuffer) {
                    vsmBind.AfterPasses.emplace_back(
                        (visBinding.EnableSWRasterAndDepthExport && sceneDepthDSV != nullptr)
                            ? "VisBufferDepthExport"
                            : "VisBufferRaster");
                }
                if (useDecals) {
                    vsmBind.AfterPasses.emplace_back("DecalProject");
                } else if (useForwardDepthPrepass) {
                    vsmBind.AfterPasses.emplace_back("ForwardDepthPrepass");
                }
            }
            m_VSMRenderPass->SetFrameInputs(vsmBind);
        }
        if (m_VSMClusterCull) {
            Passes::VSMClusterCullBinding cullBind{};
            cullBind.Enabled = useVSM && (activeVSMManager != nullptr) && m_VSMClusterCull->IsComputeReady();
            if (cullBind.Enabled) {
                cullBind.Manager = activeVSMManager;
                cullBind.GeometryArenaBuffer = (fs.GeometryArena && fs.GeometryArena->IsValid())
                    ? fs.GeometryArena->GetBuffer()
                    : nullptr;
                cullBind.DeformedArenaBuffer = fs.DeformedSkinSlice.DeformedArenaBuffer;
                cullBind.InstancesBuffer = fs.InstanceSlice.Valid ? fs.InstanceSlice.Buffer : nullptr;
                cullBind.InstanceCount = fs.InstanceSlice.Valid ? fs.InstanceSlice.InstanceCount : 0u;
                cullBind.SWThresholdPx = settings.NaniteSWThresholdPx;
                const uint32_t arenaDepth = (fs.GeometryArena && fs.GeometryArena->IsValid())
                    ? fs.GeometryArena->GetMaxAdmittedBVHDepth()
                    : 0u;
                const uint32_t minDepth = fs.DeformedSkinSlice.DeformedArenaBuffer ? 5u : 1u;
                cullBind.MaxActiveBVHDepth = std::clamp(std::max(arenaDepth + 1u, minDepth), 1u, kVSMMaxBVHDepth);
                cullBind.VPAGPageRequestBuffer = nullptr;
                cullBind.DispatchCount = &fs.DispatchCount;
            }
            m_VSMClusterCull->SetFrameInputs(cullBind);
        }
        if (m_VSMShadowRaster) {
            Passes::VSMShadowRasterBinding rastBind{};
            rastBind.Enabled = useVSM && (activeVSMManager != nullptr) &&
                               m_VSMClusterCull && m_VSMClusterCull->IsComputeReady() &&
                               m_VSMShadowRaster->IsRasterReady();
            if (rastBind.Enabled) {
                rastBind.Manager = activeVSMManager;
                rastBind.ClusterCull = m_VSMClusterCull.get();
                rastBind.World = &world;
                rastBind.InstanceSlice = &fs.InstanceSlice;
                rastBind.GeometryArenaBuffer = (fs.GeometryArena && fs.GeometryArena->IsValid())
                    ? fs.GeometryArena->GetBuffer()
                    : nullptr;
                rastBind.DeformedArenaBuffer = fs.DeformedSkinSlice.DeformedArenaBuffer;
                rastBind.InstancesBuffer = fs.InstanceSlice.Valid ? fs.InstanceSlice.Buffer : nullptr;
                rastBind.WindCBV = fs.ForwardPass ? fs.ForwardPass->GetWindConstantBuffer().GetCBV() : nullptr;
                rastBind.ProgramCache = fs.ProgramCache;
                rastBind.MaterialTextures = fs.MaterialTextures;
                rastBind.InstanceCount = fs.InstanceSlice.Valid ? fs.InstanceSlice.InstanceCount : 0u;
                rastBind.TimeSeconds = world.SceneTime;
                rastBind.ForceHWIndexedFallback = m_ForceVSMHWIndexedFallbackForTest;
                rastBind.DispatchCount = &fs.DispatchCount;
            }
            m_VSMShadowRaster->SetFrameInputs(rastBind);
        }
        s.vsmScopeGuard.Pass = m_VSMRenderPass.get();
        s.vsmScopeGuard.CullPass = m_VSMClusterCull.get();
        s.vsmScopeGuard.RasterPass = m_VSMShadowRaster.get();

        m_DDGIPass->SetFrameInputs({
            useDDGI, &fs.DDGIPlanData,
            ddgiCaptureColorRes, ddgiCaptureDepthRes, ddgiOutput, ddgiDistanceOutput,
            output, output, false, false, {}, {},
            &m_LastDrawCallCount, &fs.DispatchCount, &fs
        });

        m_ForwardOpaquePass->SetFrameInputs({
            &fs, forwardOutSlot.Native, forwardOutSlot.RTV, sceneDepthTexture, sceneDepthDSV, activePipeline,
            forwardOutSlot.Res, sceneDepth, reflectionEnvironment, reflectionResponse,
            sssDiffuseRes, sssControlRes, sssCrispRes, ddgiOutput, ddgiDistanceOutput, output,
            sceneTargetFormat, m_CurrentDepthFormat, activeSampleCount, width, height,
            viewportPixelRect, preserveColor, preserveDepth || useVisibilityBuffer,
            clearDepthSubRect && !useVisibilityBuffer,
            useSSR, usePlanarResolve, useSSS, useDDGI, useSurfaceNormal,
            m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid() && geometrySurfaceReady,
            !useVisibilityBuffer && m_LastEffectiveViewRoute.GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD,
            useDecals,
            useForwardDepthPrepass
        });

        {
            Passes::GeometrySurfaceFrameBinding mvBind{};
            mvBind.Mode = Passes::GeometrySurfaceMode::MotionVectors;
            mvBind.Enabled = useVelocity;
            mvBind.SurfaceNormalPassName = "SurfaceNormal";
            mvBind.SceneDepth = sceneDepth;
            mvBind.TargetDepth = motionDepth;
            mvBind.Velocity = velocityTarget;
            mvBind.MotionPreviousDepth = motionDepth;
            mvBind.DrawList = &fs.DrawList;
            mvBind.Builder = m_DrawListBuilder.get();
            mvBind.VelocityTexture = velocityTex;
            mvBind.MotionPreviousDepthTexture = motionPreviousDepth;
            mvBind.SceneDepthDSV = sceneDepthDSV;
            mvBind.DepthFormat = m_CurrentDepthFormat;
            mvBind.SampleCount = activeSampleCount;
            mvBind.Width = width;
            mvBind.Height = height;
            mvBind.ReverseWinding = reverseWinding;
            mvBind.RenderParticles = settings.EnableParticles;
            mvBind.VFXPass = m_VFXTranslucentPass.get();
            mvBind.ViewProjectionZO = viewProjZO;
            mvBind.UnjitteredViewProjectionZO = unjitteredViewProjZO;
            mvBind.TemporalSelection = temporalSelection;
            mvBind.ForwardDescriptorPool = &m_ForwardOpaquePass->GetDescriptorPool();
            mvBind.DefaultDescriptorSet = m_ForwardOpaquePass->GetDefaultDescriptorSet();
            mvBind.DrawCallCount = &m_LastDrawCallCount;
            mvBind.FrameState = &fs;
            mvBind.CurrDecalCorrespondenceHash = decalHashActiveThisFrame ? decalCorrespondenceTex : nullptr;
            mvBind.PrevDecalCorrespondenceHash = (decalHashActiveThisFrame && prevDecalCorrespondenceTex) ? prevDecalCorrespondenceTex : nullptr;
            mvBind.CurrDecalHashRes = decalHashActiveThisFrame ? decalCorrespondenceRes : UINT32_MAX;
            mvBind.PrevDecalHashRes = (decalHashActiveThisFrame && prevDecalCorrespondenceTex) ? prevDecalCorrespondenceRes : UINT32_MAX;
            mvBind.EnableDecalCorrespondenceCheck = decalHashActiveThisFrame;
            mvBind.SkipVisibilityBufferItems = useVisibilityBuffer && visBinding.Enabled;
            m_GeometrySurfacePass->MotionVectorsStage().SetFrameInputs(mvBind);

            Passes::GeometrySurfaceFrameBinding mvVisBind{};
            mvVisBind.Mode = Passes::GeometrySurfaceMode::MotionVectorsVisComposite;
            mvVisBind.Enabled = useVelocity && useVisibilityBuffer && visBinding.Enabled;
            mvVisBind.Velocity = velocityTarget;
            mvVisBind.MotionPreviousDepth = motionDepth;
            mvVisBind.DrawList = &fs.DrawList;
            mvVisBind.Builder = m_DrawListBuilder.get();
            mvVisBind.VelocityTexture = velocityTex;
            mvVisBind.MotionPreviousDepthTexture = motionPreviousDepth;
            mvVisBind.Width = width;
            mvVisBind.Height = height;
            mvVisBind.ForwardDescriptorPool = &m_ForwardOpaquePass->GetDescriptorPool();
            mvVisBind.DrawCallCount = &m_LastDrawCallCount;
            mvVisBind.FrameState = &fs;
            mvVisBind.VisReceiverMotionValidity = visReceiverMotionRes;
            mvVisBind.VisReceiverMotionValidityTex = visReceiverMotionTex;
            m_GeometrySurfacePass->MotionVectorsVisCompositeStage().SetFrameInputs(mvVisBind);
        }


        s.activeVSMManager = activeVSMManager;
        s.useVSM = useVSM;
        s.vsmExhaustionFallback = vsmExhaustionFallback;
        s.useForwardDepthPrepass = useForwardDepthPrepass;
        s.decalDiag = std::move(decalDiag);
        s.useVisibilityBuffer = useVisibilityBuffer;
        s.visBinding = std::move(visBinding);
        s.visReceiverNormalRes = visReceiverNormalRes;
        s.visReceiverNormalTex = visReceiverNormalTex;
        s.visReceiverMotionRes = visReceiverMotionRes;
        s.visReceiverMotionTex = visReceiverMotionTex;
        return true;
    }

}
