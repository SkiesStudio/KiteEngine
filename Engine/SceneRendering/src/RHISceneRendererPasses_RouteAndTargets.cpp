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


    bool RHISceneRenderer::PrepareFrameRouteAndPolicies(FrameRecordState& s) {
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

        const bool preserveColor = (clearMode != ViewClearMode::ClearColorAndDepth);
        const bool preserveDepth = (clearMode == ViewClearMode::DontClear) ||
            (clearMode == ViewClearMode::ClearDepthOnly && !viewportPixelRect.IsFullTarget(width, height));
        const bool clearDepthSubRect = (clearMode == ViewClearMode::ClearDepthOnly &&
            !viewportPixelRect.IsFullTarget(width, height));

        const auto sceneColor = graph.Import("SceneColor", sceneTargetTexture, preserveColor);
        const auto sceneDepth = graph.Import("SceneDepth", sceneDepthTexture, preserveDepth);
        const auto output = graph.Import("Output", colorTarget, preserveColor);

        const auto& capSession = m_CaptureCoordinator->GetCaptureSession();
        const auto& planarSession = m_CaptureCoordinator->GetPlanarSession();
        const bool captureActive = capSession.Active &&
            capSession.CandidateCubemap && capSession.CandidateCubemap->IsValid() &&
            capSession.SourceFace && capSession.SourceFace->IsValid();
        const bool planarActive = planarSession.Active &&
            planarSession.TargetColor && planarSession.TargetColor->IsValid();
        const bool reverseWinding = planarSession.Active && planarSession.ReverseWinding;
        const bool captureLinearHdr = captureActive || planarActive;
        const bool allowCaptureTransparent = (!captureActive || capSession.IncludeTransparent) &&
                                             (!planarActive || planarSession.IncludeTransparent);
        const bool allowCaptureParticlesAndOverlays =
            (!captureActive || capSession.IncludeParticles || capSession.IncludeEditorOverlays) &&
            (!planarActive || planarSession.IncludeParticles || planarSession.IncludeEditorOverlays);

        const auto captureOriented = captureActive && capSession.FlipHorizontal &&
            capSession.OrientedFace && capSession.OrientedFace->IsValid()
            ? graph.Import("CaptureOriented", capSession.OrientedFace->GetNative()) : output;
        const auto captureCubemap = captureActive
            ? graph.Import("CaptureCubemap", capSession.CandidateCubemap->GetNative(), true) : output;
        const auto sceneNormal = m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid()
            ? graph.Import("SceneNormal", m_OpaqueSceneNormal->GetNative()) : output;
        const auto hdr = useToneMap ? graph.Import("HDR", m_IntermediateHDRTarget->GetNative()) : output;
        m_LastStage1ReceiverNormal = nullptr;
        m_LastStage1ReceiverMask = nullptr;
        m_LastDecalDBufferBaseColor = nullptr;
        m_LastDecalDBufferNormal = nullptr;
        m_LastDecalDBufferRoughMetal = nullptr;
        m_LastDecalCorrespondence = nullptr;
        m_LastPrevDecalCorrespondence = nullptr;
        m_LastDecalDispatchWidth = 0u;
        m_LastDecalDispatchHeight = 0u;
        m_LastOpaqueSceneNormal = nullptr;

        const size_t transientViewIdx = static_cast<size_t>(view.Kind);
        if (!captureLinearHdr && viewTargets && transientViewIdx < m_TransientGenerationByView.size()) {
            const uint64_t curGen = viewTargets->GetGeneration();
            const uint64_t prevGen = m_TransientGenerationByView[transientViewIdx];
            if (prevGen != 0 && prevGen != curGen) {
                bool sharedElsewhere = false;
                for (size_t j = 0; j < m_TransientGenerationByView.size(); ++j) {
                    if (j != transientViewIdx && m_TransientGenerationByView[j] == prevGen) {
                        sharedElsewhere = true;
                        break;
                    }
                }
                if (!sharedElsewhere) m_TransientCache.RetireGeneration(prevGen);
            }
            m_TransientGenerationByView[transientViewIdx] = curGen;
        }
        const bool useTransientIntermediates = viewTargets->GetDesc().UseTransientIntermediates &&
            !captureActive && !planarActive && activeSampleCount == 1;
        RHITexture* sceneDepthWrapper = nullptr;
        if (sceneDepthTexture) {
            if (auto* vtInternalDepth = viewTargets->Get(RHIViewTarget::InternalDepth);
                vtInternalDepth && vtInternalDepth->IsValid() && vtInternalDepth->GetNative() == sceneDepthTexture) {
                sceneDepthWrapper = vtInternalDepth;
            } else if (auto* vtDepth = viewTargets->Get(RHIViewTarget::Depth);
                       vtDepth && vtDepth->IsValid() && vtDepth->GetNative() == sceneDepthTexture) {
                sceneDepthWrapper = vtDepth;
            } else if (m_ExternalDepthTarget && m_ExternalDepthTarget->IsValid() &&
                       m_ExternalDepthTarget->GetNative() == sceneDepthTexture) {
                sceneDepthWrapper = m_ExternalDepthTarget;
            }
        }
        const bool sceneDepthHasSRV = sceneDepthWrapper && sceneDepthWrapper->GetSRV() != nullptr;
        const bool hasCommittedColor = m_OpaqueSceneColor && m_OpaqueSceneColor->IsValid();
        const bool hasCommittedDepth = m_OpaqueSceneDepth && m_OpaqueSceneDepth->IsValid();

        std::unordered_map<std::string, std::string> refractionGraphFingerprints;
        auto materialRequiresRefraction = [&](const RenderMaterialData& mat) -> bool {
            if (mat.UseMaterialGraph) {
                if (m_ActiveViewOverrides && m_ActiveViewOverrides->MaterialGraphGenerationOverride) {
                    auto directGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(m_ActiveViewOverrides->MaterialGraphGenerationOverride);
                    if (directGen && directGen->DeviceEpoch == m_Device->GetEpoch() &&
                        directGen->Program.SurfaceType == "Transparent" &&
                        directGen->Program.Graph.UsesRefraction) {
                        return true;
                    }
                }
                const auto selected = m_CustomProgramCache.SelectMaterialGraph(mat.MaterialPath, *m_Device, refractionGraphFingerprints);
                if (selected.Generation && selected.Generation->Program.SurfaceType == "Transparent" &&
                    selected.Generation->Program.Graph.UsesRefraction) {
                    return true;
                }
            }
            const auto& material = mat.RHIMaterialAsset;
            return material && material->GetSurfaceType() == SurfaceType::Transparent && material->GetDesc().RefractionEnabled;
        };
        const bool copyRefraction = allowCaptureTransparent && activeSampleCount == 1 && sceneDepthDSV && sceneDepthTexture &&
            (useTransientIntermediates || (hasCommittedColor && hasCommittedDepth)) &&
            (std::any_of(world.Meshes.begin(), world.Meshes.end(), [&](const auto& mesh) {
                const auto* meshRec = world.FindMeshRecord(mesh);
                return meshRec && meshRec->NativeView && meshRec->NativeView->IsValid() &&
                       materialRequiresRefraction(world.GetMaterialRecord(mesh));
            }) ||
            std::any_of(world.Skins.begin(), world.Skins.end(), [&](const auto& skin) {
                if (!skin.Visible || !skin.NativeView || !skin.NativeView->IsValid()) return false;
                return std::any_of(skin.SubmeshMaterials.begin(), skin.SubmeshMaterials.end(), materialRequiresRefraction);
            }));
        const bool hasSoftVFX = allowCaptureParticlesAndOverlays && settings.EnableParticles &&
            m_VFXTranslucentPass && !world.VFX.IsEmpty() && world.VFX.AnySoftParticles();
        const bool copyVFXDepth = hasSoftVFX && activeSampleCount == 1 && sceneDepthDSV && sceneDepthTexture;

        std::vector<uint32_t> activeDecalIndices;
        DecalOverflowTelemetry decalTelemetry{};
        if (settings.EnableDecals && settings.MaxDecalsPerView > 0u && !world.Decals.empty()) {
            const glm::mat4 decalFrustumVP = projZO * camera.GetViewMatrix();
            const glm::vec3 decalCamPos = camera.GetPosition();
            std::vector<DecalViewCandidateRank> decalCandidates;
            decalCandidates.reserve(world.Decals.size());
            for (uint32_t di = 0u; di < static_cast<uint32_t>(world.Decals.size()); ++di) {
                const auto& d = world.Decals[di];
                if (d.EditorOnly && ((captureActive && !capSession.IncludeEditorOverlays) ||
                                     (planarActive && !planarSession.IncludeEditorOverlays))) {
                    continue;
                }
                const glm::vec3 diff = d.BoundsCenter - decalCamPos;
                const float distSq = glm::dot(diff, diff);
                const float maxVisibleDist = d.FadeDistance + std::max(0.0f, d.FadeRange) + std::max(0.0f, d.BoundsRadius);
                if (d.FadeDistance > 0.0f && distSq > maxVisibleDist * maxVisibleDist) {
                    continue;
                }
                if (!FrustumIntersectsBounds(decalFrustumVP, d.WorldTransform, glm::vec3(-0.5f), glm::vec3(0.5f))) {
                    continue;
                }
                const uint32_t stableKey = d.StableUUID != 0
                    ? static_cast<uint32_t>((d.StableUUID ^ (d.StableUUID >> 32)) & 0xFFFFFFFFu)
                    : (d.EntityID != 0 ? d.EntityID : di);
                const int32_t rankOrder = ComputeEffectiveDecalSortOrder(d.Priority, d.SortOrder);
                decalCandidates.push_back({ di, rankOrder, distSq, stableKey });
            }
            if (!decalCandidates.empty()) {
                activeDecalIndices = SelectHighestPriorityViewDecals(
                    std::move(decalCandidates), settings.MaxDecalsPerView, &decalTelemetry);
                std::sort(activeDecalIndices.begin(), activeDecalIndices.end());
            }
        }

        const bool decalsRequestedForView = settings.EnableDecals && !activeDecalIndices.empty();
        const bool explicitVisRequested =
            (settings.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed ||
             settings.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader);
        bool earlyHasAdmittedMeshlets = false;
        if (m_GeometryArena && m_GeometryArena->IsValid()) {
            for (const auto& meshInst : world.Meshes) {
                const auto* meshRec = world.FindMeshRecord(meshInst);
                if (meshRec && m_GeometryArena->HasMeshletsForMeshView(meshRec->NativeView)) {
                    earlyHasAdmittedMeshlets = true;
                    break;
                }
            }
        }
        bool earlyHasNaniteDeformOptIn = false;
        for (const auto& skin : world.Skins) {
            if (!skin.Visible || !skin.EnableNaniteDeformation || !skin.NativeView || !skin.NativeView->IsValid()) continue;
            earlyHasNaniteDeformOptIn = true;
            if (skin.NativeView->HasClusterMetadata()) {
                earlyHasAdmittedMeshlets = true;
            }
        }
        if (m_Device && !m_SimulateBindlessTierZeroForTest &&
            (settings.EnableBindlessMaterials ||
             decalsRequestedForView ||
             explicitVisRequested ||
             (settings.GeometryRouteMode == GeometryVisibilityMode::Auto && earlyHasAdmittedMeshlets))) {
            auto& bindlessReg = RHI::RHIBindlessRegistry::Get();
            if (!bindlessReg.IsInitialized() ||
                bindlessReg.GetMaterialHeapBuffer().GetHandle().Epoch != m_Device->GetEpoch()) {
                bindlessReg.InitWithDesc({});
            }
        }
        const uint32_t activeBindlessTier = m_SimulateBindlessTierZeroForTest
            ? 0u
            : (RHI::RHIBindlessRegistry::Get().IsInitialized()
                ? static_cast<uint32_t>(RHI::RHIBindlessRegistry::Get().GetTierBudget().Tier)
                : [&]() -> uint32_t {
                    const auto budget = RHI::RHIBindlessRegistry::EvaluateTierBudget(m_Device->GetCapabilities());
                    return budget.Supported ? static_cast<uint32_t>(budget.Tier) : 0u;
                }());
        const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
        const bool hasIsolatedVSMState =
            (view.Kind == RenderViewKind::Main) ||
            (view.Kind == RenderViewKind::SecondaryCamera &&
             m_ActiveViewOverrides && m_ActiveViewOverrides->ViewInstanceKey != 0u);
        ViewRoutePolicyInput earlyRouteInput{};
        earlyRouteInput.ViewKind = view.Kind;
        earlyRouteInput.EffectiveMSAASamples = activeSampleCount;
        earlyRouteInput.HasDepth = (sceneDepthTexture != nullptr);
        earlyRouteInput.IsSubCapture = captureActive || planarActive;
        earlyRouteInput.HasAdmittedMeshletProducts = explicitVisRequested || earlyHasAdmittedMeshlets;
        earlyRouteInput.HasSkeletalMeshes = !world.Skins.empty();
        earlyRouteInput.HasNaniteDeformationOptInSkins = earlyHasNaniteDeformOptIn;
        earlyRouteInput.HasIsolatedVSMState = hasIsolatedVSMState;
        earlyRouteInput.RequestClusteredLighting = settings.EnableClusteredLighting;
        earlyRouteInput.RequestBindlessMaterials = settings.EnableBindlessMaterials;
        earlyRouteInput.RequestRayTracing = requestRayTracing;
        earlyRouteInput.ActiveDecalCount = static_cast<uint32_t>(activeDecalIndices.size());
        earlyRouteInput.BindlessTier = activeBindlessTier;
        const auto earlyRoute = ResolveEffectiveViewRoute(backendPolicy, settings, earlyRouteInput);
        bool useDecals = decalsRequestedForView &&
            earlyRoute.DecalRoute == EffectiveDecalRoute::NativeDBuffer &&
            activeSampleCount == 1 && sceneDepthTexture != nullptr && sceneDepthDSV != nullptr &&
            sceneDepthHasSRV && m_DecalBufferPass && m_DecalBufferPass->IsInitialized() &&
            m_DecalBufferPass->SupportsComputeDecals();

        const bool useGTAO = (settings.EnableGTAO || settings.EnableContactShadows) && activeSampleCount == 1 && sceneDepthTexture && sceneDepthDSV &&
            (useDecals || (m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid())) &&
            (useTransientIntermediates || (hasCommittedColor && hasCommittedDepth)) &&
            m_GTAOPass && m_GTAOPass->IsInitialized() &&
            viewTargets->GetGTAO() && viewTargets->GetGTAO()->IsValid() && viewTargets->GetGTAO()->GetUAV() != nullptr &&
            viewTargets->GetGTAOResolved() && viewTargets->GetGTAOResolved()->IsValid() && viewTargets->GetGTAOResolved()->GetUAV() != nullptr;

        const uint32_t hiZLevelCount = viewTargets->GetHiZLevelCount();
        bool useSSR = settings.EnableSSR && activeSampleCount == 1 && sceneDepthTexture && sceneDepthDSV &&
            m_SSRPass && m_SSRPass->IsInitialized() && m_HiZPass && m_HiZPass->IsInitialized() &&
            (useTransientIntermediates
                ? (viewTargets->GetDesc().EnableScreenStorage && viewTargets->GetDesc().EnableReflectionTerms)
                : (hasCommittedColor && hasCommittedDepth &&
                   m_ScreenStorageTarget && m_ScreenStorageTarget->IsValid() && m_ScreenStorageTarget->GetUAV() != nullptr)) &&
            hiZLevelCount >= RHIViewTargets::MinSSRHiZLevels &&
            viewTargets->Get(RHIViewTarget::ReflectionEnvironment) && viewTargets->Get(RHIViewTarget::ReflectionResponse);
        if (useSSR && !useTransientIntermediates) {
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
            (useTransientIntermediates || hasCommittedDepth) && hiZLevelCount > 0;
        const bool needHiZ = useSSR || useHiZVisual;
        const uint32_t visLevel = useHiZVisual
            ? std::clamp<uint32_t>(static_cast<uint32_t>(settings.HiZVisualizationLevel), 0u, hiZLevelCount - 1u)
            : 0u;
        if (settings.HiZVisualizationLevel >= 0 && !useHiZVisual) {
            viewCtx.Diagnostics().AddFallback("hiz_visualization_unavailable: single-sample depth and Hi-Z targets required");
        } else if (useHiZVisual && static_cast<uint32_t>(settings.HiZVisualizationLevel) >= viewTargets->GetHiZUsefulLevelCount()) {
            viewCtx.Diagnostics().AddFallback("hiz_visualization_clamped_or_tail: requested level exceeds useful pyramid depth");
        }

        const auto& planarResolve = m_CaptureCoordinator->GetPlanarResolveState();
        RHITexture* planarColorTex = (settings.EnablePlanarReflections && !captureActive && !planarActive && viewTargets)
            ? viewTargets->GetPlanarColor() : nullptr;
        bool usePlanarResolve = settings.EnablePlanarReflections && !captureActive && !planarActive &&
            activeSampleCount == 1 && sceneDepthTexture && sceneDepthDSV &&
            m_PlanarReflectionPass && m_PlanarReflectionPass->IsInitialized() &&
            (useTransientIntermediates || (hasCommittedColor && hasCommittedDepth)) &&
            m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid() &&
            viewTargets->Get(RHIViewTarget::ReflectionEnvironment) &&
            viewTargets->Get(RHIViewTarget::ReflectionResponse) &&
            planarColorTex && planarColorTex->IsValid() &&
            planarResolve.ValidForResolve &&
            planarResolve.PublishedColorHandle == planarColorTex->GetHandle();
        if (settings.EnablePlanarReflections && !captureActive && !planarActive && activeSampleCount > 1) {
            viewCtx.Diagnostics().AddFallback("planar_reflection_unavailable: single-sample depth, normal, and reflection terms required");
        }

        const bool wantsSSS = !captureActive && !planarActive &&
            Passes::SubsurfaceScatteringPass::SceneRequiresSubsurfacePass(world, settings, activeSampleCount);
        auto* sssCompositePipeline = wantsSSS && m_SubsurfaceScatteringPass && m_SubsurfaceScatteringPass->IsInitialized()
            ? m_SubsurfaceScatteringPass->GetOrCreateCompositePipeline(sceneTargetFormat) : nullptr;
        bool useSSS = wantsSSS && sceneDepthTexture && sceneDepthDSV &&
            sssCompositePipeline != nullptr &&
            m_ForwardOpaquePass && m_ForwardOpaquePass->HasValidSSSPixelShaders() &&
            m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid() &&
            viewTargets->GetSubsurfaceDiffuse() && viewTargets->GetSubsurfaceDiffuse()->IsValid() &&
            viewTargets->GetSubsurfaceControl() && viewTargets->GetSubsurfaceControl()->IsValid() &&
            viewTargets->GetSubsurfaceCrisp() && viewTargets->GetSubsurfaceCrisp()->IsValid() &&
            (useTransientIntermediates ||
             (hasCommittedColor && hasCommittedDepth &&
              viewTargets->GetSubsurfaceTemp() && viewTargets->GetSubsurfaceTemp()->IsValid()));
        if (wantsSSS && !useSSS) {
            viewCtx.Diagnostics().AddFallback("sss_targets_unavailable: single-sample depth, normal, and subsurface targets required");
        }

        const bool geometrySurfaceReady = m_GeometrySurfacePass && m_GeometrySurfacePass->IsInitialized();
        const bool hasValidNormalTarget = m_OpaqueSceneNormal && m_OpaqueSceneNormal->IsValid() && geometrySurfaceReady;
        const bool useSurfaceNormalPrepass = !useDecals && useGTAO && hasValidNormalTarget;
        const bool usePostOpaqueSurfaceNormal = (useSSR || usePlanarResolve || useSSS) && hasValidNormalTarget && (useDecals || !useGTAO);
        bool useSurfaceNormal = useSurfaceNormalPrepass || usePostOpaqueSurfaceNormal;
        m_DrawListBuilder->FilterCustomCapabilities(
            world, m_CustomProgramCache, *m_Device,
            useSSR, usePlanarResolve, useSSS, useSurfaceNormal,
            hasValidNormalTarget, viewCtx, m_ActiveViewOverrides);
        if (useSurfaceNormalPrepass) {
            useSurfaceNormal = true;
        }
        const bool useReflectionMRTAtSetup = useSSR || usePlanarResolve;
        const char* normalPassName = useSurfaceNormalPrepass ? "SurfaceNormalPrepass" : "SurfaceNormal";

        bool useBloom = settings.EnableBloom && activeSampleCount == 1 &&
            m_PostProcessPass && m_PostProcessPass->IsBloomReady() &&
            (useTransientIntermediates ? viewTargets->GetDesc().EnableBloom
                                       : (hasCommittedColor && m_OpaqueSceneColor->GetSRV()));
        if (useBloom && !useTransientIntermediates) {
            for (uint32_t level = 0; level < 6u; ++level) {
                auto* bloom = viewTargets->GetBloom(level);
                if (!bloom || !bloom->IsValid() || !bloom->GetSRV() || !bloom->GetUAV() || !bloom->GetRTV()) {
                    useBloom = false;
                    break;
                }
            }
        }
        const bool useAutoExposure = settings.EnableAutoExposure && activeSampleCount == 1 &&
            m_PostProcessPass && m_PostProcessPass->IsAutoExposureReady() &&
            (useToneMap ? (m_IntermediateHDRTarget && m_IntermediateHDRTarget->IsValid())
                        : (useTransientIntermediates || hasCommittedColor)) &&
            viewTargets->GetExposure() && viewTargets->GetExposure()->IsValid() &&
            viewTargets->GetExposure()->GetUAV() && viewTargets->GetExposure()->GetSRV();
        const ExposureHistoryFrame prevExposureHistory = viewCtx.GetExposureHistory();
        const bool resetAutoExposure = useAutoExposure && (!prevExposureHistory.Valid || !prevExposureHistory.AutoExposureEnabled);

        auto lightingFrame = m_LightingService.BuildFrame(world, settings);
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
            m_ForwardOpaquePass->GetLightBuffer().IsValid() && m_ForwardOpaquePass->GetLightBuffer().GetCBV() != nullptr;
        const bool injectFogShadows = m_FroxelFogPass && m_FroxelFogPass->SupportsShadowInjection();
        const bool useFog = settings.EnableVolumetricFog && froxelMedia.Valid && activeSampleCount == 1 &&
            sceneDepthTexture && sceneDepthDSV &&
            (useTransientIntermediates || (hasCommittedColor && hasCommittedDepth)) &&
            froxelTargetsReady && fogPipelinesReady && m_FroxelFogPass->EnsureDescriptorSets();

        RHITexture* history0 = viewTargets ? viewTargets->Get(RHIViewTarget::History0) : nullptr;
        RHITexture* history1 = viewTargets ? viewTargets->Get(RHIViewTarget::History1) : nullptr;
        RHITexture* historyDepth = viewTargets ? viewTargets->Get(RHIViewTarget::TAAHistoryDepth) : nullptr;
        const bool useTAA = settings.EnableTAA && activeSampleCount == 1 && sceneDepthTexture && sceneDepthDSV &&
            (useTransientIntermediates || (hasCommittedColor && hasCommittedDepth)) &&
            m_PostProcessPass && m_PostProcessPass->IsTAAReady() &&
            history0 && history0->IsValid() && history1 && history1->IsValid() &&
            historyDepth && historyDepth->IsValid() && historyDepth->GetSRV();

        const bool anyPostOpaqueDepthConsumer = useSSS || needHiZ || usePlanarResolve || useFog || copyRefraction || copyVFXDepth || useTAA;
        const bool postOpaqueNeedsOwnDepth = anyPostOpaqueDepthConsumer && (!sceneDepthHasSRV || copyRefraction || copyVFXDepth);
        const bool needsTransientOpaqueDepth = useTransientIntermediates && (useSurfaceNormalPrepass || (useDecals && useGTAO) || postOpaqueNeedsOwnDepth);
        const uint32_t preTransparentSwaps = (useSSS ? 1u : 0u) + (useSSR ? 1u : 0u) + (useFog ? 1u : 0u);
        const bool needsTransientOpaqueColor = useTransientIntermediates &&
            (preTransparentSwaps > 0u || usePlanarResolve || copyRefraction || useBloom ||
             (!useToneMap && (useAutoExposure || useTAA)));
        const bool needsTransientFXAA = useTransientIntermediates && useFXAA;

        std::array<RHITexture*, 4> ssrColorTargets{};
        std::array<RHITexture*, 6> bloomTargets{};
        if (!useTransientIntermediates) {
            if (!captureLinearHdr) m_SubsurfaceTempTarget = viewTargets->GetSubsurfaceTemp();
            for (uint32_t level = 0; level < 4u; ++level) ssrColorTargets[level] = viewTargets->GetSSRColor(level);
            for (uint32_t level = 0; level < 6u; ++level) bloomTargets[level] = viewTargets->GetBloom(level);
        }

        const bool isSubCaptureView = captureActive || planarActive;
        const uint64_t viewKey = (!captureLinearHdr && m_ActiveViewOverrides && m_ActiveViewOverrides->ViewInstanceKey != 0u)
            ? ((static_cast<uint64_t>(view.Kind) << 56u) ^ m_ActiveViewOverrides->ViewInstanceKey)
            : static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&viewCtx));
        if (!isSubCaptureView) {
            m_LastViewKey = viewKey;
        }
        const DecalViewHistoryKey decalViewKey{ viewKey, width, height };
        const uint64_t curEpoch = m_Device->GetEpoch();
        ViewDecalCorrespondenceHistory* decalHist = nullptr;
        if (!isSubCaptureView) {
            if (auto it = m_DecalViewHistories.find(decalViewKey); it != m_DecalViewHistories.end()) {
                decalHist = &it->second;
                const bool sizeOrEpochMismatch =
                    decalHist->Width != width || decalHist->Height != height || decalHist->DeviceEpoch != curEpoch ||
                    !decalHist->Hashes[0].IsValid() || !decalHist->Hashes[1].IsValid();
                const bool hardViewReset = view.CameraCut ||
                    Any(viewCtx.GetResetReasons() & (ViewResetReason::Initial | ViewResetReason::Resize |
                                                     ViewResetReason::ViewSwitch | ViewResetReason::CameraCut |
                                                     ViewResetReason::SceneRevision | ViewResetReason::TargetGeneration |
                                                     ViewResetReason::DeviceEpoch));
                if (sizeOrEpochMismatch || hardViewReset) {
                    if (sizeOrEpochMismatch) {
                        decalHist->Hashes[0].Shutdown();
                        decalHist->Hashes[1].Shutdown();
                    }
                    decalHist->HasPrevValid = false;
                    decalHist->PrevHadActiveDecals = false;
                    decalHist->CurrSlot = 0u;
                }
            }
        }
        const bool needDecalZeroClear = !isSubCaptureView && !useDecals && (decalHist != nullptr) && decalHist->PrevHadActiveDecals &&
            (activeSampleCount == 1) && m_DecalBufferPass && m_DecalBufferPass->IsInitialized();
        const bool decalHashActiveThisFrame = useDecals || needDecalZeroClear;

        RHITexture* stage1GeomNormalTex = nullptr;
        RHITexture* stage1LayerMaskTex = nullptr;
        RHITexture* decalDBufferBaseColorTex = nullptr;
        RHITexture* decalDBufferNormalTex = nullptr;
        RHITexture* decalDBufferRoughMetalTex = nullptr;
        RHITexture* decalCorrespondenceTex = nullptr;
        RHITexture* prevDecalCorrespondenceTex = nullptr;
        if (decalHashActiveThisFrame) {
            auto ensureHashTex = [&](RHITexture& tex, const char* name) -> bool {
                tex.Shutdown();
                auto desc = RHITextureDesc::StorageTexture2D(width, height, kDecalCorrespondenceHashFormat, name);
                desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                             RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                return tex.Init(desc);
            };
            if (isSubCaptureView) {
                if (!m_SubCaptureDecalHash.IsValid() ||
                    m_SubCaptureDecalHash.GetWidth() != width ||
                    m_SubCaptureDecalHash.GetHeight() != height ||
                    m_SubCaptureDecalHash.GetHandle().Epoch != curEpoch) {
                    if (!ensureHashTex(m_SubCaptureDecalHash, "SubCaptureDecalCorrHash")) {
                        return false;
                    }
                }
                decalCorrespondenceTex = &m_SubCaptureDecalHash;
                prevDecalCorrespondenceTex = nullptr;
            } else {
                if (!decalHist) {
                    decalHist = &m_DecalViewHistories[decalViewKey];
                }
                if (!decalHist->Hashes[0].IsValid() || !decalHist->Hashes[1].IsValid() ||
                    decalHist->Width != width || decalHist->Height != height || decalHist->DeviceEpoch != curEpoch) {
                    if (!ensureHashTex(decalHist->Hashes[0], "ViewDecalCorrHash0") ||
                        !ensureHashTex(decalHist->Hashes[1], "ViewDecalCorrHash1")) {
                        return false;
                    }
                    decalHist->Width = width;
                    decalHist->Height = height;
                    decalHist->DeviceEpoch = curEpoch;
                    decalHist->CurrSlot = 0u;
                    decalHist->HasPrevValid = false;
                    decalHist->PrevHadActiveDecals = false;
                }
                const uint32_t currSlot = decalHist->CurrSlot & 1u;
                const uint32_t prevSlot = currSlot ^ 1u;
                decalCorrespondenceTex = &decalHist->Hashes[currSlot];
                prevDecalCorrespondenceTex = decalHist->HasPrevValid ? &decalHist->Hashes[prevSlot] : nullptr;
            }
        }
        const bool wantVisBufferGBuffer = earlyRoute.VisibilityBufferActive &&
            (settings.GeometryRouteMode == GeometryVisibilityMode::Auto ||
             settings.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed ||
             settings.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader) &&
            !captureActive && !planarActive && activeSampleCount == 1 &&
            sceneDepthTexture != nullptr && sceneDepthDSV != nullptr && sceneDepthHasSRV &&
            sceneDepthWrapper != nullptr && sceneDepthWrapper->IsValid() && sceneDepthWrapper->GetSRV() != nullptr &&
            viewportPixelRect.IsFullTarget(width, height) &&
            m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->IsValid() &&
            m_GeometryArena && m_GeometryArena->IsValid();
        std::array<RHITexture*, 4> visGBufferTex{};
        const bool wantVisBufferSW = wantVisBufferGBuffer &&
            m_VisibilityBufferScenePass->IsSWRasterAvailable() &&
            settings.NaniteSWThresholdPx > 0.0f;
        const bool swUsesBufferFallback = wantVisBufferSW &&
            (m_VisibilityBufferScenePass->UsesSWBufferFallback() ||
             (settings.ForceNaniteSWBufferFallback && m_VisibilityBufferScenePass->SupportsSWBufferFallback()));
        RHITexture* visBuffer64ImageTex = nullptr;
        RHIBuffer* visBuffer64Buf = nullptr;


        s.preserveColor = preserveColor;
        s.preserveDepth = preserveDepth;
        s.clearDepthSubRect = clearDepthSubRect;
        s.sceneColor = sceneColor;
        s.sceneDepth = sceneDepth;
        s.output = output;
        s.captureActive = captureActive;
        s.planarActive = planarActive;
        s.reverseWinding = reverseWinding;
        s.captureLinearHdr = captureLinearHdr;
        s.allowCaptureTransparent = allowCaptureTransparent;
        s.allowCaptureParticlesAndOverlays = allowCaptureParticlesAndOverlays;
        s.captureOriented = captureOriented;
        s.captureCubemap = captureCubemap;
        s.sceneNormal = sceneNormal;
        s.hdr = hdr;
        s.useTransientIntermediates = useTransientIntermediates;
        s.sceneDepthWrapper = sceneDepthWrapper;
        s.sceneDepthHasSRV = sceneDepthHasSRV;
        s.copyRefraction = copyRefraction;
        s.copyVFXDepth = copyVFXDepth;
        s.activeDecalIndices = std::move(activeDecalIndices);
        s.decalTelemetry = decalTelemetry;
        s.explicitVisRequested = explicitVisRequested;
        s.earlyHasNaniteDeformOptIn = earlyHasNaniteDeformOptIn;
        s.activeBindlessTier = activeBindlessTier;
        s.backendPolicy = std::move(backendPolicy);
        s.hasIsolatedVSMState = hasIsolatedVSMState;
        s.earlyRoute = std::move(earlyRoute);
        s.useDecals = useDecals;
        s.useGTAO = useGTAO;
        s.hiZLevelCount = hiZLevelCount;
        s.useSSR = useSSR;
        s.useHiZVisual = useHiZVisual;
        s.needHiZ = needHiZ;
        s.visLevel = visLevel;
        s.planarColorTex = planarColorTex;
        s.usePlanarResolve = usePlanarResolve;
        s.useSSS = useSSS;
        s.geometrySurfaceReady = geometrySurfaceReady;
        s.useSurfaceNormalPrepass = useSurfaceNormalPrepass;
        s.usePostOpaqueSurfaceNormal = usePostOpaqueSurfaceNormal;
        s.useSurfaceNormal = useSurfaceNormal;
        s.useReflectionMRTAtSetup = useReflectionMRTAtSetup;
        s.normalPassName = normalPassName;
        s.useBloom = useBloom;
        s.useAutoExposure = useAutoExposure;
        s.resetAutoExposure = resetAutoExposure;
        s.lightingFrame = std::move(lightingFrame);
        s.froxelMedia = std::move(froxelMedia);
        s.froxelScatteringTex = froxelScatteringTex;
        s.froxelIntegratedTex = froxelIntegratedTex;
        s.injectFogShadows = injectFogShadows;
        s.useFog = useFog;
        s.history0 = history0;
        s.history1 = history1;
        s.historyDepth = historyDepth;
        s.useTAA = useTAA;
        s.postOpaqueNeedsOwnDepth = postOpaqueNeedsOwnDepth;
        s.preTransparentSwaps = preTransparentSwaps;
        s.needsTransientOpaqueDepth = needsTransientOpaqueDepth;
        s.needsTransientOpaqueColor = needsTransientOpaqueColor;
        s.needsTransientFXAA = needsTransientFXAA;
        s.ssrColorTargets = std::move(ssrColorTargets);
        s.bloomTargets = std::move(bloomTargets);
        s.isSubCaptureView = isSubCaptureView;
        s.viewKey = viewKey;
        s.curEpoch = curEpoch;
        s.decalHist = decalHist;
        s.needDecalZeroClear = needDecalZeroClear;
        s.decalHashActiveThisFrame = decalHashActiveThisFrame;
        s.stage1GeomNormalTex = stage1GeomNormalTex;
        s.stage1LayerMaskTex = stage1LayerMaskTex;
        s.decalDBufferBaseColorTex = decalDBufferBaseColorTex;
        s.decalDBufferNormalTex = decalDBufferNormalTex;
        s.decalDBufferRoughMetalTex = decalDBufferRoughMetalTex;
        s.decalCorrespondenceTex = decalCorrespondenceTex;
        s.prevDecalCorrespondenceTex = prevDecalCorrespondenceTex;
        s.wantVisBufferGBuffer = wantVisBufferGBuffer;
        s.wantVisBufferSW = wantVisBufferSW;
        s.swUsesBufferFallback = swUsesBufferFallback;
        s.visGBufferTex = std::move(visGBufferTex);
        s.visBuffer64ImageTex = visBuffer64ImageTex;
        s.visBuffer64Buf = visBuffer64Buf;
        return true;
    }

}
