#include "RHISceneRendererPasses.hpp"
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

        class RendererGraphPassObserver final : public IRenderGraphPassObserver {
        public:
            using BeginFn = void(*)(void*, std::string_view);
            using EndFn = void(*)(void*, double, uint32_t, uint32_t, uint32_t, uint64_t, uint64_t);

            RendererGraphPassObserver(void* ctx, ViewContext* viewCtx, bool recordTimestamps,
                                      BeginFn beginFn, EndFn endFn)
                : m_Ctx(ctx),
                  m_ViewCtx(viewCtx),
                  m_RecordTimestamps(recordTimestamps),
                  m_BeginFn(beginFn),
                  m_EndFn(endFn) {}

            void OnPassBegin(std::string_view passName, const RHI::RHICommandBuffer& commands) override {
                m_PassStartTime = std::chrono::steady_clock::now();
                m_StartCounters = commands.GetCounters();
                if (m_ViewCtx) {
                    m_ViewCtx->Diagnostics().BeginPass(std::string(passName));
                }
                if (m_RecordTimestamps && m_BeginFn) {
                    m_BeginFn(m_Ctx, passName);
                }
            }

            void OnPassEnd(std::string_view /*passName*/, const RHI::RHICommandBuffer& commands) override {
                const double cpuMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - m_PassStartTime).count();
                const auto& endCounters = commands.GetCounters();
                const auto deltaU32 = [](uint32_t endVal, uint32_t startVal) -> uint32_t {
                    return (endVal >= startVal) ? (endVal - startVal) : 0u;
                };
                const auto deltaU64 = [](uint64_t endVal, uint64_t startVal) -> uint64_t {
                    return (endVal >= startVal) ? (endVal - startVal) : 0ull;
                };
                const uint32_t drawCalls = deltaU32(endCounters.DrawCalls, m_StartCounters.DrawCalls);
                const uint32_t indirectDraws = deltaU32(endCounters.IndirectDrawCalls, m_StartCounters.IndirectDrawCalls);
                const uint32_t dispatches = deltaU32(endCounters.Dispatches, m_StartCounters.Dispatches);
                const uint64_t trianglesSub = deltaU64(endCounters.TrianglesSubmitted, m_StartCounters.TrianglesSubmitted);
                const uint64_t primitivesSub = deltaU64(endCounters.PrimitivesSubmitted, m_StartCounters.PrimitivesSubmitted);

                if (m_RecordTimestamps && m_EndFn) {
                    m_EndFn(m_Ctx, cpuMs, drawCalls, indirectDraws, dispatches, trianglesSub, primitivesSub);
                }
                if (m_ViewCtx && m_ViewCtx->Diagnostics().IsPassActive()) {
                    m_ViewCtx->Diagnostics().EndPass(
                        DiagnosticStatus::Success,
                        cpuMs,
                        0.0,
                        DiagnosticValidity::Unknown,
                        drawCalls,
                        dispatches,
                        {},
                        indirectDraws,
                        trianglesSub,
                        primitivesSub,
                        0ull);
                }
            }

        private:
            void* m_Ctx = nullptr;
            ViewContext* m_ViewCtx = nullptr;
            bool m_RecordTimestamps = false;
            BeginFn m_BeginFn = nullptr;
            EndFn m_EndFn = nullptr;
            std::chrono::steady_clock::time_point m_PassStartTime{};
            RHI::RHICommandCounters m_StartCounters{};
        };
    } // namespace

    bool RHISceneRenderer::RecordFramePasses(const FramePassInputs& inputs) {
        const auto& [
            world, reflectionFrame, physicsScene,
            colorTarget, colorRTV, useMSAA, useToneMap, useFXAA,
            activeSampleCount, sceneTargetTexture, sceneTargetRTV, sceneDepthTexture,
            sceneDepthDSV, sceneTargetFormat, activePipeline,
            projZO, viewProjZO, unjitteredViewProjZO, giFrame, capabilities,
            clearMode, viewportPixelRect, requestRayTracing
        ] = inputs;

        ViewContext& viewCtx = ActiveViewContext();
        const auto viewCpuStart = std::chrono::steady_clock::now();
        if (!viewCtx.IsFrameActive()) {
            KITE_CORE_ERROR("Cannot record view passes without an active ViewContext frame");
            return false;
        }
        const auto& view = viewCtx.GetInput();
        const auto viewTargets = viewCtx.GetTargets();
        if (!viewTargets || !viewTargets->IsValid()) {
            KITE_CORE_ERROR("Cannot record view passes without valid ViewContext targets");
            return false;
        }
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

        using Graph = RenderGraph;
        Graph graph;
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
            if (auto* vtDepth = viewTargets->Get(RHIViewTarget::Depth);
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
                return mesh.NativeView && mesh.NativeView->IsValid() && materialRequiresRefraction(mesh.Material);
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
                if (m_GeometryArena->HasMeshletsForMeshView(meshInst.NativeView)) {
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

        RenderTransientBorrowScope* activeTransientScope = nullptr;
        struct TransientBorrowGuard {
            RenderTransientBorrowScope* Scope = nullptr;
            bool Submitted = false;
            ~TransientBorrowGuard() {
                if (Scope && !Submitted) Scope->Abandon();
            }
        } transientGuard{};

        if (useTransientIntermediates) {
            using TGraph = RenderTransientGraph;
            using TUsage = TGraph::Usage;
            using TAccess = TGraph::Access;
            using TLoad = TGraph::Load;

            TGraph tgraph;
            const auto sceneColorFmt = FromNRIFormat(sceneTargetFormat);
            const auto depthFmt = FromNRIFormat(m_CurrentDepthFormat);
            const auto displayColorFmt = FromNRIFormat(m_CurrentColorFormat);
            const RHITextureUsage kAliasedHDRUsage =
                RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment | RHITextureUsage::Storage;

            constexpr TGraph::Resource kInvalidTRes = UINT32_MAX;
            TGraph::Resource resOpaqueColor = kInvalidTRes;
            TGraph::Resource resOpaqueDepth = kInvalidTRes;
            TGraph::Resource resStage1GeomNormal = kInvalidTRes;
            TGraph::Resource resStage1LayerMask = kInvalidTRes;
            TGraph::Resource resDBufferBaseColor = kInvalidTRes;
            TGraph::Resource resDBufferNormal = kInvalidTRes;
            TGraph::Resource resDBufferRoughMetal = kInvalidTRes;
            std::array<TGraph::Resource, 4> resVisGBuffers{ kInvalidTRes, kInvalidTRes, kInvalidTRes, kInvalidTRes };
            TGraph::Resource resVisBuffer64 = kInvalidTRes;
            TGraph::Resource resSSSTemp = kInvalidTRes;
            TGraph::Resource resScreenStorage = kInvalidTRes;
            TGraph::Resource resFXAA = kInvalidTRes;
            std::array<TGraph::Resource, 4> resSSRColors{kInvalidTRes, kInvalidTRes, kInvalidTRes, kInvalidTRes};
            std::array<TGraph::Resource, 6> resBloomLevels{kInvalidTRes, kInvalidTRes, kInvalidTRes, kInvalidTRes, kInvalidTRes, kInvalidTRes};

            auto addTransientTex = [&](std::string name, RHITextureDesc desc, bool allowAlias = true) {
                const uint64_t bpp = (desc.Format == RHITextureFormat::RGBA16_FLOAT || desc.Format == RHITextureFormat::R64_UINT) ? 8ull :
                                     desc.Format == RHITextureFormat::RGBA32_FLOAT ? 16ull : 4ull;
                const uint64_t estBytes = static_cast<uint64_t>(std::max(desc.Width, 1u)) *
                                          static_cast<uint64_t>(std::max(desc.Height, 1u)) * bpp;
                return tgraph.AddResource({ std::move(name), TGraph::Kind::TransientTexture, std::move(desc), {estBytes, 1, 1, 0, false}, false, allowAlias });
            };

            if (useDecals) {
                auto normDesc = RHITextureDesc::RenderTarget2D(width, height, RHITextureFormat::RGBA16_FLOAT, "Transient_Stage1GeomNormal");
                normDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                                 RHITextureUsage::Storage | RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resStage1GeomNormal = addTransientTex("Stage1GeomNormal", std::move(normDesc), true);

                auto maskDesc = RHITextureDesc::RenderTarget2D(width, height, RHITextureFormat::R32_UINT, "Transient_Stage1LayerMask");
                maskDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                                 RHITextureUsage::Storage | RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resStage1LayerMask = addTransientTex("Stage1LayerMask", std::move(maskDesc), true);

                auto dbBaseDesc = RHITextureDesc::StorageTexture2D(width, height, kDBufferBaseColorFormat, "Transient_DBufferBaseColor");
                dbBaseDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                                   RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resDBufferBaseColor = addTransientTex("DBufferBaseColor", std::move(dbBaseDesc), true);

                auto dbNormDesc = RHITextureDesc::StorageTexture2D(width, height, kDBufferNormalFormat, "Transient_DBufferNormal");
                dbNormDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                                   RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resDBufferNormal = addTransientTex("DBufferNormal", std::move(dbNormDesc), true);

                auto dbRoughDesc = RHITextureDesc::StorageTexture2D(width, height, kDBufferRoughMetalWeightFormat, "Transient_DBufferRoughMetal");
                dbRoughDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                                    RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resDBufferRoughMetal = addTransientTex("DBufferRoughMetal", std::move(dbRoughDesc), true);
            }

            if (needsTransientOpaqueColor) {
                auto desc = RHITextureDesc::RenderTarget2D(width, height, sceneColorFmt, "Transient_OpaqueColor");
                desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                             RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resOpaqueColor = addTransientTex("OpaqueColor", std::move(desc));
            }
            if (needsTransientOpaqueDepth) {
                auto desc = RHITextureDesc::DepthStencil2D(width, height, depthFmt, "Transient_OpaqueDepth");
                desc.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource |
                             RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resOpaqueDepth = addTransientTex("OpaqueDepth", std::move(desc));
            }
            if (wantVisBufferGBuffer) {
                const std::array<RHITextureFormat, 4> gbFmts = {
                    kVisGBuffer0Format, kVisGBuffer1Format, kVisGBuffer2Format, kVisGBuffer3Format
                };
                for (size_t gi = 0u; gi < 4u; ++gi) {
                    auto gbDesc = RHITextureDesc::StorageTexture2D(
                        width, height, gbFmts[gi],
                        "Transient_VisGBuffer" + std::to_string(gi));
                    gbDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                                   RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                    resVisGBuffers[gi] = addTransientTex("VisGBuffer" + std::to_string(gi), std::move(gbDesc));
                }
            }
            if (wantVisBufferSW) {
                if (swUsesBufferFallback) {
                    auto bufDesc = VisBufferSWRasterizer::MakeTransientBufferDesc(
                        width, height, "Transient_VisBuffer64Buf");
                    const uint64_t estBytes = ComputeVisBuffer64SwizzledElementCount(width, height) * sizeof(uint64_t);
                    resVisBuffer64 = tgraph.AddResource({
                        "VisBuffer64",
                        TGraph::Kind::TransientBuffer,
                        std::move(bufDesc),
                        { estBytes, 1, 1, 0, false },
                        false,
                        false
                    });
                } else {
                    auto imgDesc = VisBufferSWRasterizer::MakeTransientImageDesc(
                        width, height, "Transient_VisBuffer64");
                    resVisBuffer64 = addTransientTex("VisBuffer64", std::move(imgDesc), true);
                }
            }
            if (useSSS) {
                auto desc = RHITextureDesc::RenderTarget2D(width, height, RHITextureFormat::RGBA16_FLOAT, "Transient_SSSTemp");
                desc.Usage = kAliasedHDRUsage;
                resSSSTemp = addTransientTex("SubsurfaceTemp", std::move(desc));
            }
            if (useSSR) {
                auto desc = RHITextureDesc::StorageTexture2D(
                    width, height,
                    viewTargets->GetDesc().HDR ? RHITextureFormat::RGBA16_FLOAT : displayColorFmt,
                    "Transient_ScreenStorage");
                desc.Usage = kAliasedHDRUsage;
                resScreenStorage = addTransientTex("ScreenStorage", std::move(desc));
                for (uint32_t level = 0; level < 4u; ++level) {
                    const uint32_t lw = std::max(1u, width >> (level + 1u));
                    const uint32_t lh = std::max(1u, height >> (level + 1u));
                    auto cDesc = RHITextureDesc::StorageTexture2D(lw, lh, RHITextureFormat::RGBA16_FLOAT,
                        "Transient_SSRColor" + std::to_string(level));
                    cDesc.Usage = kAliasedHDRUsage;
                    resSSRColors[level] = addTransientTex("SSRColor" + std::to_string(level), std::move(cDesc));
                }
            }
            if (useBloom) {
                for (uint32_t level = 0; level < 6u; ++level) {
                    uint32_t bw = 1u, bh = 1u;
                    RHIViewTargets::ComputeBloomExtent(width, height, level, bw, bh);
                    auto bDesc = RHITextureDesc::StorageTexture2D(bw, bh, RHITextureFormat::RGBA16_FLOAT,
                        "Transient_Bloom" + std::to_string(level));
                    bDesc.Usage = kAliasedHDRUsage;
                    resBloomLevels[level] = addTransientTex("Bloom" + std::to_string(level), std::move(bDesc));
                }
            }
            if (needsTransientFXAA) {
                auto desc = RHITextureDesc::RenderTarget2D(width, height, displayColorFmt, "Transient_FXAA");
                resFXAA = addTransientTex("FXAA", std::move(desc));
            }

            TGraph::PassId lastPass = UINT32_MAX;
            auto addSeqPass = [&](std::string name, std::vector<TGraph::Use> uses) {
                if (uses.empty()) return;
                std::vector<TGraph::PassId> deps;
                if (lastPass != UINT32_MAX) deps.push_back(lastPass);
                lastPass = tgraph.AddPass({ std::move(name), std::move(uses), std::move(deps) });
            };

            const bool canPingPongPreTransp = useToneMap || (useFXAA && needsTransientFXAA && !useBloom && !useTAA && !useAutoExposure);
            const bool forwardWritesOpaqueColor = needsTransientOpaqueColor &&
                (canPingPongPreTransp ? (preTransparentSwaps % 2u == 1u) : (preTransparentSwaps >= 1u));

            if (wantVisBufferSW && resVisBuffer64 != kInvalidTRes) {
                addSeqPass("VisBufferSWRaster", {
                    { resVisBuffer64, TUsage::Storage, TAccess::Write, TLoad::None }
                });
                addSeqPass("VisBufferDepthExport", {
                    { resVisBuffer64,
                      swUsesBufferFallback ? TUsage::ShaderResource : TUsage::Storage,
                      swUsesBufferFallback ? TAccess::Read : TAccess::ReadWrite,
                      TLoad::None }
                });
            }

            if (useDecals && resStage1GeomNormal != kInvalidTRes && resStage1LayerMask != kInvalidTRes) {
                addSeqPass("Stage1Write", {
                    { resStage1GeomNormal, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear },
                    { resStage1LayerMask, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear }
                });
                if (useGTAO) {
                    if (resOpaqueDepth != kInvalidTRes) {
                        addSeqPass("Stage1GTAODepthCopy", {
                            { resOpaqueDepth, TUsage::CopyDest, TAccess::Write, TLoad::None }
                        });
                    }
                    std::vector<TGraph::Use> gtaoReadUses{
                        { resStage1GeomNormal, TUsage::ShaderResource, TAccess::Read }
                    };
                    if (resOpaqueDepth != kInvalidTRes) {
                        gtaoReadUses.push_back({ resOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
                    }
                    addSeqPass("Stage1GTAORead", std::move(gtaoReadUses));
                }
                if (resDBufferBaseColor != kInvalidTRes && resDBufferNormal != kInvalidTRes &&
                    resDBufferRoughMetal != kInvalidTRes) {
                    std::vector<TGraph::Use> s2Uses{
                        { resStage1GeomNormal, TUsage::ShaderResource, TAccess::Read },
                        { resStage1LayerMask, TUsage::ShaderResource, TAccess::Read },
                        { resDBufferBaseColor, TUsage::Storage, TAccess::Write, TLoad::None },
                        { resDBufferNormal, TUsage::Storage, TAccess::Write, TLoad::None },
                        { resDBufferRoughMetal, TUsage::Storage, TAccess::Write, TLoad::None }
                    };
                    if (useGTAO && resOpaqueDepth != kInvalidTRes) {
                        s2Uses.push_back({ resOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
                    }
                    addSeqPass("Stage2DecalProject", std::move(s2Uses));
                }
            }
            if (useSurfaceNormalPrepass && resOpaqueDepth != kInvalidTRes) {
                addSeqPass("PreOpaqueDepthWrite", { { resOpaqueDepth, TUsage::DepthAttachment, TAccess::Write, TLoad::Clear } });
                addSeqPass("PreOpaqueDepthRead", { { resOpaqueDepth, TUsage::ShaderResource, TAccess::Read } });
            }

            bool simFXAAWritten = false;
            {
                std::vector<TGraph::Use> opqUses;
                if ((useSurfaceNormalPrepass || (useDecals && useGTAO)) && resOpaqueDepth != kInvalidTRes) {
                    opqUses.push_back({ resOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
                }
                if (useDecals && resStage1GeomNormal != kInvalidTRes && resStage1LayerMask != kInvalidTRes) {
                    opqUses.push_back({ resStage1GeomNormal, TUsage::ShaderResource, TAccess::Read });
                    opqUses.push_back({ resStage1LayerMask, TUsage::ShaderResource, TAccess::Read });
                    if (resDBufferBaseColor != kInvalidTRes && resDBufferNormal != kInvalidTRes &&
                        resDBufferRoughMetal != kInvalidTRes) {
                        opqUses.push_back({ resDBufferBaseColor, TUsage::ShaderResource, TAccess::Read });
                        opqUses.push_back({ resDBufferNormal, TUsage::ShaderResource, TAccess::Read });
                        opqUses.push_back({ resDBufferRoughMetal, TUsage::ShaderResource, TAccess::Read });
                    }
                }
                if (forwardWritesOpaqueColor && resOpaqueColor != kInvalidTRes) {
                    opqUses.push_back({ resOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                } else if (!useToneMap && resFXAA != kInvalidTRes) {
                    opqUses.push_back({ resFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                    simFXAAWritten = true;
                }
                addSeqPass("Opaque", std::move(opqUses));
            }

            if (wantVisBufferGBuffer && resVisGBuffers[0] != kInvalidTRes) {
                addSeqPass("VisBinClassify", {
                    { resVisGBuffers[2], TUsage::Storage, TAccess::Write, TLoad::None }
                });
                std::vector<TGraph::Use> matUses = {
                    { resVisGBuffers[0], TUsage::Storage, TAccess::Write, TLoad::None },
                    { resVisGBuffers[1], TUsage::Storage, TAccess::Write, TLoad::None },
                    { resVisGBuffers[2], TUsage::Storage, TAccess::ReadWrite, TLoad::None },
                    { resVisGBuffers[3], TUsage::Storage, TAccess::Write, TLoad::None }
                };
                if (useDecals && resDBufferBaseColor != kInvalidTRes && resDBufferNormal != kInvalidTRes &&
                    resDBufferRoughMetal != kInvalidTRes) {
                    matUses.push_back({ resDBufferBaseColor, TUsage::ShaderResource, TAccess::Read });
                    matUses.push_back({ resDBufferNormal, TUsage::ShaderResource, TAccess::Read });
                    matUses.push_back({ resDBufferRoughMetal, TUsage::ShaderResource, TAccess::Read });
                }
                addSeqPass("VisMaterialEvaluate", std::move(matUses));

                std::vector<TGraph::Use> lightUses;
                for (size_t gi = 0u; gi < 4u; ++gi) {
                    lightUses.push_back({ resVisGBuffers[gi], TUsage::ShaderResource, TAccess::Read });
                }
                addSeqPass("VisDeferredLighting", std::move(lightUses));
            }
            if (usePostOpaqueSurfaceNormal && useDecals &&
                resDBufferBaseColor != kInvalidTRes && resDBufferNormal != kInvalidTRes &&
                resDBufferRoughMetal != kInvalidTRes) {
                addSeqPass("SurfaceNormalPostVis", {
                    { resDBufferBaseColor, TUsage::ShaderResource, TAccess::Read },
                    { resDBufferNormal, TUsage::ShaderResource, TAccess::Read },
                    { resDBufferRoughMetal, TUsage::ShaderResource, TAccess::Read }
                });
            }

            bool depthPopulatedAfterOpaque = false;
            auto ensurePostOpaqueDepthReady = [&](const char* tag) {
                if (resOpaqueDepth == kInvalidTRes || !postOpaqueNeedsOwnDepth || depthPopulatedAfterOpaque) return;
                depthPopulatedAfterOpaque = true;
                addSeqPass(std::string(tag) + "_DepthCopy", { { resOpaqueDepth, TUsage::CopyDest, TAccess::Write, TLoad::None } });
            };
            auto pushPostOpaqueDepthRead = [&](std::vector<TGraph::Use>& uses) {
                if (resOpaqueDepth != kInvalidTRes && postOpaqueNeedsOwnDepth) {
                    uses.push_back({ resOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
                }
            };

            bool simInSlotB = forwardWritesOpaqueColor;
            bool simSSROpaqueInputWasB = false;

            if (useSSS) {
                ensurePostOpaqueDepthReady("SSS");
                bool readsOpaque = false;
                bool writesOpaque = false;
                if (resOpaqueColor != kInvalidTRes) {
                    if (simInSlotB) {
                        readsOpaque = true;
                    } else if (canPingPongPreTransp) {
                        writesOpaque = true;
                    } else {
                        addSeqPass("SSS_ColorCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                        readsOpaque = true;
                    }
                }
                if (canPingPongPreTransp) simInSlotB = !simInSlotB;

                std::vector<TGraph::Use> blurHUses{ { resSSSTemp, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear } };
                if (readsOpaque) blurHUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                pushPostOpaqueDepthRead(blurHUses);
                addSeqPass("SSSBlurH", std::move(blurHUses));

                std::vector<TGraph::Use> blurVUses{ { resSSSTemp, TUsage::ShaderResource, TAccess::Read } };
                if (writesOpaque) blurVUses.push_back({ resOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                else if (readsOpaque) blurVUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                else if (!useToneMap && !simFXAAWritten && resFXAA != kInvalidTRes) {
                    blurVUses.push_back({ resFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                    simFXAAWritten = true;
                }
                pushPostOpaqueDepthRead(blurVUses);
                addSeqPass("SSSBlurV", std::move(blurVUses));
            }

            if (useSSR || useHiZVisual) {
                ensurePostOpaqueDepthReady("SSR");
                if (useSSR) {
                    bool readsOpaque = false;
                    bool writesOpaque = false;
                    if (resOpaqueColor != kInvalidTRes) {
                        if (simInSlotB) {
                            readsOpaque = true;
                            simSSROpaqueInputWasB = true;
                        } else if (canPingPongPreTransp) {
                            writesOpaque = true;
                            simSSROpaqueInputWasB = false;
                        } else {
                            addSeqPass("SSR_ColorCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                            readsOpaque = true;
                            simSSROpaqueInputWasB = true;
                        }
                    }
                    if (canPingPongPreTransp) simInSlotB = !simInSlotB;

                    std::vector<TGraph::Use> ssrGenUses;
                    for (uint32_t level = 0; level < 4u; ++level) {
                        ssrGenUses.push_back({ resSSRColors[level], TUsage::Storage, TAccess::Write, TLoad::None });
                    }
                    if (readsOpaque) ssrGenUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    addSeqPass("SSRColorPyramid", std::move(ssrGenUses));

                    std::vector<TGraph::Use> ssrCompUses{ { resScreenStorage, TUsage::Storage, TAccess::Write, TLoad::None } };
                    if (readsOpaque) ssrCompUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    pushPostOpaqueDepthRead(ssrCompUses);
                    addSeqPass("SSRCompute", std::move(ssrCompUses));

                    std::vector<TGraph::Use> ssrApplyUses{ { resScreenStorage, TUsage::ShaderResource, TAccess::Read } };
                    for (uint32_t level = 0; level < 4u; ++level) {
                        ssrApplyUses.push_back({ resSSRColors[level], TUsage::ShaderResource, TAccess::Read });
                    }
                    if (writesOpaque) ssrApplyUses.push_back({ resOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                    else if (readsOpaque) ssrApplyUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    else if (!useToneMap && !simFXAAWritten && resFXAA != kInvalidTRes) {
                        ssrApplyUses.push_back({ resFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                        simFXAAWritten = true;
                    }
                    pushPostOpaqueDepthRead(ssrApplyUses);
                    addSeqPass("SSRApply", std::move(ssrApplyUses));
                } else {
                    std::vector<TGraph::Use> hizUses;
                    pushPostOpaqueDepthRead(hizUses);
                    addSeqPass("HiZVis", std::move(hizUses));
                }
            }

            if (usePlanarResolve) {
                ensurePostOpaqueDepthReady("Planar");
                std::vector<TGraph::Use> planarUses;
                if (resOpaqueColor != kInvalidTRes) {
                    if (useSSR) {
                        if (simSSROpaqueInputWasB) planarUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    } else {
                        addSeqPass("Planar_ColorCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                        planarUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    }
                }
                pushPostOpaqueDepthRead(planarUses);
                addSeqPass("PlanarResolve", std::move(planarUses));
            }

            if (useFog) {
                ensurePostOpaqueDepthReady("Fog");
                bool readsOpaque = false;
                bool writesOpaque = false;
                if (resOpaqueColor != kInvalidTRes) {
                    if (simInSlotB) {
                        readsOpaque = true;
                    } else if (canPingPongPreTransp) {
                        writesOpaque = true;
                    } else {
                        addSeqPass("Fog_ColorCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                        readsOpaque = true;
                    }
                }
                if (canPingPongPreTransp) simInSlotB = !simInSlotB;

                std::vector<TGraph::Use> fogUses;
                if (writesOpaque) fogUses.push_back({ resOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                else if (readsOpaque) fogUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                pushPostOpaqueDepthRead(fogUses);
                addSeqPass("FogApply", std::move(fogUses));
            }

            if (copyRefraction) {
                ensurePostOpaqueDepthReady("Refraction");
                if (resOpaqueColor != kInvalidTRes) {
                    addSeqPass("RefractionCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                }
                std::vector<TGraph::Use> refrUses;
                if (resOpaqueColor != kInvalidTRes) refrUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                pushPostOpaqueDepthRead(refrUses);
                addSeqPass("TransparentRefraction", std::move(refrUses));
            }

            if (copyVFXDepth) {
                ensurePostOpaqueDepthReady("VFX");
                std::vector<TGraph::Use> vfxUses;
                pushPostOpaqueDepthRead(vfxUses);
                addSeqPass("VFXTranslucent", std::move(vfxUses));
            }

            if (useAutoExposure && !useToneMap && !useFXAA && resOpaqueColor != kInvalidTRes) {
                addSeqPass("AutoExposureCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                addSeqPass("AutoExposureHistogram", { { resOpaqueColor, TUsage::ShaderResource, TAccess::Read } });
            }

            if (useBloom) {
                if (!useToneMap && resOpaqueColor != kInvalidTRes) {
                    addSeqPass("BloomCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                }
                std::vector<TGraph::Use> bloomDownUses;
                for (uint32_t level = 0; level < 6u; ++level) {
                    bloomDownUses.push_back({ resBloomLevels[level], TUsage::Storage, TAccess::Write, TLoad::None });
                }
                if (!useToneMap && resOpaqueColor != kInvalidTRes) {
                    bloomDownUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                }
                addSeqPass("BloomDown", std::move(bloomDownUses));

                std::vector<TGraph::Use> bloomApplyUses;
                for (uint32_t level = 0; level < 6u; ++level) {
                    bloomApplyUses.push_back({ resBloomLevels[level], TUsage::ShaderResource, TAccess::Read });
                }
                if (useToneMap && resOpaqueColor != kInvalidTRes) {
                    bloomApplyUses.push_back({ resOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                } else if (!useToneMap && resOpaqueColor != kInvalidTRes) {
                    bloomApplyUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                }
                addSeqPass("BloomApply", std::move(bloomApplyUses));
            }

            if (useTAA) {
                ensurePostOpaqueDepthReady("Post");
                if (!useToneMap && !useFXAA && resOpaqueColor != kInvalidTRes) {
                    addSeqPass("TAASourceCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                }
                std::vector<TGraph::Use> taaUses;
                if ((!useToneMap && !useFXAA && resOpaqueColor != kInvalidTRes) ||
                    (useToneMap && useBloom && resOpaqueColor != kInvalidTRes)) {
                    taaUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                }
                pushPostOpaqueDepthRead(taaUses);
                addSeqPass("TAAResolve", std::move(taaUses));
            }

            if (useToneMap) {
                std::vector<TGraph::Use> toneUses;
                if (!useTAA && useBloom && resOpaqueColor != kInvalidTRes) {
                    toneUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                }
                if (resFXAA != kInvalidTRes) {
                    toneUses.push_back({ resFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                    simFXAAWritten = true;
                }
                addSeqPass("ToneMapping", std::move(toneUses));
            }

            if (useFXAA && !useTAA && resFXAA != kInvalidTRes) {
                if (!simFXAAWritten) {
                    addSeqPass("PreFXAA", { { resFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear } });
                }
                addSeqPass("FXAA", { { resFXAA, TUsage::ShaderResource, TAccess::Read } });
            }

            const bool anyTransientResource = (resOpaqueColor != kInvalidTRes || resOpaqueDepth != kInvalidTRes ||
                resStage1GeomNormal != kInvalidTRes || resStage1LayerMask != kInvalidTRes ||
                resDBufferBaseColor != kInvalidTRes || resDBufferNormal != kInvalidTRes ||
                resDBufferRoughMetal != kInvalidTRes ||
                resSSSTemp != kInvalidTRes || resScreenStorage != kInvalidTRes || resFXAA != kInvalidTRes ||
                useSSR || useBloom);
            if (anyTransientResource) {
                TGraph::Plan transientPlan;
                std::string transientCompileError;
                if (!tgraph.Compile(transientPlan, TGraph::Options{true}, &transientCompileError)) {
                    KITE_CORE_ERROR("Transient frame graph compile failed: {0}", transientCompileError);
                    return false;
                }
                uint64_t sig = 0x5511d200ull;
                auto mixFlag = [&](bool b, uint32_t bit) { if (b) sig |= (1ull << bit); };
                mixFlag(useGTAO, 0); mixFlag(useSSS, 1); mixFlag(useSSR, 2);
                mixFlag(usePlanarResolve, 3); mixFlag(useFog, 4); mixFlag(copyRefraction, 5);
                mixFlag(useBloom, 6); mixFlag(useAutoExposure, 7); mixFlag(useTAA, 8);
                mixFlag(useToneMap, 9); mixFlag(useFXAA, 10); mixFlag(useHiZVisual, 11);
                mixFlag(postOpaqueNeedsOwnDepth, 12); mixFlag(useDecals, 13); mixFlag(useSurfaceNormalPrepass, 14);
                mixFlag(wantVisBufferGBuffer, 15); mixFlag(wantVisBufferSW, 16); mixFlag(swUsesBufferFallback, 17);
                sig ^= static_cast<uint64_t>(sceneTargetFormat) << 24;
                sig ^= static_cast<uint64_t>(m_CurrentColorFormat) << 32;
                sig ^= static_cast<uint64_t>(m_CurrentDepthFormat) << 40;

                if (!m_TransientScope.Prepare(
                        m_TransientCache, viewTargets->GetDesc(), viewTargets->GetGeneration(),
                        transientPlan, RenderTransientFrame::AllocationMode::AliasingIfValidated, sig) ||
                    !m_TransientScope.KeepAliveAll(Commands())) {
                    KITE_CORE_ERROR("Transient frame graph preparation failed: {0}", m_TransientScope.GetError());
                    return false;
                }
                activeTransientScope = &m_TransientScope;
                transientGuard.Scope = activeTransientScope;

                if (resOpaqueColor != kInvalidTRes) m_OpaqueSceneColor = m_TransientScope.GetTexture(resOpaqueColor);
                if (resOpaqueDepth != kInvalidTRes) m_OpaqueSceneDepth = m_TransientScope.GetTexture(resOpaqueDepth);
                for (size_t gi = 0u; gi < 4u; ++gi) {
                    if (resVisGBuffers[gi] != kInvalidTRes) {
                        visGBufferTex[gi] = m_TransientScope.GetTexture(resVisGBuffers[gi]);
                    }
                }
                if (resVisBuffer64 != kInvalidTRes) {
                    if (swUsesBufferFallback) {
                        visBuffer64Buf = m_TransientScope.GetBuffer(resVisBuffer64);
                    } else {
                        visBuffer64ImageTex = m_TransientScope.GetTexture(resVisBuffer64);
                    }
                }
                if (resStage1GeomNormal != kInvalidTRes) stage1GeomNormalTex = m_TransientScope.GetTexture(resStage1GeomNormal);
                if (resStage1LayerMask != kInvalidTRes) stage1LayerMaskTex = m_TransientScope.GetTexture(resStage1LayerMask);
                if (resDBufferBaseColor != kInvalidTRes) decalDBufferBaseColorTex = m_TransientScope.GetTexture(resDBufferBaseColor);
                if (resDBufferNormal != kInvalidTRes) decalDBufferNormalTex = m_TransientScope.GetTexture(resDBufferNormal);
                if (resDBufferRoughMetal != kInvalidTRes) decalDBufferRoughMetalTex = m_TransientScope.GetTexture(resDBufferRoughMetal);
                if (resSSSTemp != kInvalidTRes) m_SubsurfaceTempTarget = m_TransientScope.GetTexture(resSSSTemp);
                if (resScreenStorage != kInvalidTRes) m_ScreenStorageTarget = m_TransientScope.GetTexture(resScreenStorage);
                if (resFXAA != kInvalidTRes) m_IntermediateFXAATarget = m_TransientScope.GetTexture(resFXAA);
                for (uint32_t level = 0; level < 4u; ++level) {
                    if (resSSRColors[level] != kInvalidTRes) ssrColorTargets[level] = m_TransientScope.GetTexture(resSSRColors[level]);
                }
                for (uint32_t level = 0; level < 6u; ++level) {
                    if (resBloomLevels[level] != kInvalidTRes) bloomTargets[level] = m_TransientScope.GetTexture(resBloomLevels[level]);
                }

                graph.SetPrePassAliasHook([this](std::string_view,
                                                 const std::vector<nri::Texture*>& textures,
                                                 const std::vector<RHIResourceLayout>& layouts,
                                                 RHICommandBuffer& cmds) {
                    return m_TransientScope.EmitAliasesForTextures(cmds, textures, layouts);
                });
            }
        }

        if (useDecals && !useTransientIntermediates) {
            const uint64_t curEpoch = m_Device->GetEpoch();
            auto ensureFallbackTex = [&](RHITexture& tex, RHITextureFormat fmt, const char* name) -> bool {
                if (tex.IsValid() && tex.GetWidth() == width && tex.GetHeight() == height &&
                    tex.GetFormat() == fmt && tex.GetHandle().Epoch == curEpoch) {
                    return true;
                }
                tex.Shutdown();
                auto desc = RHITextureDesc::RenderTarget2D(width, height, fmt, name);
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
            stage1GeomNormalTex = &m_Stage1ReceiverNormalFallback;
            stage1LayerMaskTex = &m_Stage1ReceiverMaskFallback;
            decalDBufferBaseColorTex = &m_DecalDBufferBaseColorFallback;
            decalDBufferNormalTex = &m_DecalDBufferNormalFallback;
            decalDBufferRoughMetalTex = &m_DecalDBufferRoughMetalFallback;
        }
        if (useDecals && (!stage1GeomNormalTex || !stage1GeomNormalTex->IsValid() || !stage1LayerMaskTex || !stage1LayerMaskTex->IsValid() ||
                          !decalDBufferBaseColorTex || !decalDBufferBaseColorTex->IsValid() ||
                          !decalDBufferNormalTex || !decalDBufferNormalTex->IsValid() ||
                          !decalDBufferRoughMetalTex || !decalDBufferRoughMetalTex->IsValid())) {
            return false;
        }
        if (decalHashActiveThisFrame && (!decalCorrespondenceTex || !decalCorrespondenceTex->IsValid())) {
            return false;
        }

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
        auto temporalSelection = viewCtx.Temporal().Begin(useTAA ? 2 : 0, { jitterX, jitterY });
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

        struct ColorSlot {
            RHITexture* Tex = nullptr;
            Graph::Resource Res{};
            nri::Texture* Native = nullptr;
            nri::Descriptor* RTV = nullptr;
        };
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
        fs.TemporalSelection = &temporalSelection;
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

        struct ComputeSkinScopeGuard {
            ComputeSkinningArena* Arena = nullptr;
            bool Submitted = false;
            ~ComputeSkinScopeGuard() {
                if (Arena && !Submitted) {
                    Arena->ClearPreparedFrame();
                }
            }
        } computeSkinGuard{ m_ComputeSkinningArena.get(), false };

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

        struct ClusterCullScopeGuard {
            ClusterLightCuller* Culler = nullptr;
            bool Prepared = false;
            bool Stamped = false;
            ~ClusterCullScopeGuard() {
                if (Culler && Prepared && !Stamped) {
                    Culler->StampCompletion({});
                }
            }
        } clusterCullGuard{ m_ClusterLightCuller.get(), false, false };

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
        struct SchedulerScopeGuard {
            RenderPassScheduler& Scheduler;
            ~SchedulerScopeGuard() { Scheduler.Clear(); }
        } schedulerScope{m_PassScheduler};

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
        struct InstanceSliceScopeGuard {
            GPUInstanceStream* Stream = nullptr;
            GPUInstanceStreamSlice Slice{};
            bool Committed = false;
            ~InstanceSliceScopeGuard() {
                if (Stream && Slice.Valid && !Committed) {
                    Stream->AbandonSlice(Slice, "frame_recording_aborted");
                }
            }
        } instanceSliceGuard{ m_InstanceStream.get(), instanceSlice, false };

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
        struct VisSceneScopeGuard {
            Passes::VisibilityBufferScenePass* Pass = nullptr;
            bool Stamped = false;
            ~VisSceneScopeGuard() {
                if (Pass && !Stamped) {
                    Pass->ClearFrameInputs();
                }
            }
        } visSceneGuard{ m_VisibilityBufferScenePass.get(), false };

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
        struct DecalScopeGuard {
            Passes::DecalBufferPass* Pass = nullptr;
            ~DecalScopeGuard() {
                if (Pass) {
                    Pass->ClearFrameInputs();
                    Pass->ClearClearCorrespondenceTarget();
                }
            }
        } decalScopeGuard{ m_DecalBufferPass.get() };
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
                rastBind.InstanceCount = fs.InstanceSlice.Valid ? fs.InstanceSlice.InstanceCount : 0u;
                rastBind.TimeSeconds = world.SceneTime;
                rastBind.ForceHWIndexedFallback = m_ForceVSMHWIndexedFallbackForTest;
                rastBind.DispatchCount = &fs.DispatchCount;
            }
            m_VSMShadowRaster->SetFrameInputs(rastBind);
        }
        struct VSMScopeGuard {
            Passes::VSMRenderPass* Pass = nullptr;
            Passes::VSMClusterCull* CullPass = nullptr;
            Passes::VSMShadowRaster* RasterPass = nullptr;
            ~VSMScopeGuard() {
                if (Pass) Pass->ClearFrameInputs();
                if (CullPass) CullPass->ClearFrameInputs();
                if (RasterPass) RasterPass->ClearFrameInputs();
            }
        } vsmScopeGuard{ m_VSMRenderPass.get(), m_VSMClusterCull.get(), m_VSMShadowRaster.get() };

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
        const bool deferPhysicsDebugOverlay = hasPhysicsDebug && (useTAA || useAutoExposure || useBloom);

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
            sceneTargetFormat, m_CurrentColorFormat, width, height,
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

        // Register persistent IRenderPass objects / stages cleanly with RenderPassScheduler.
        if (m_VFXSimulationPass) {
            m_PassScheduler.AddBorrowed(*m_VFXSimulationPass);
        }
        if (m_VFXViewPreparePass) {
            m_PassScheduler.AddBorrowed(*m_VFXViewPreparePass);
        }
        m_PassScheduler.AddBorrowed(m_ForwardOpaquePass->LightingAndShadowsStage());
        if (m_ClusterLightCullPass) {
            m_PassScheduler.AddBorrowed(*m_ClusterLightCullPass);
        }
        if (!useDecals) {
            if (useGTAO) {
                m_PassScheduler.AddBorrowed(m_GeometrySurfacePass->SurfaceNormalStage());
            }
            m_PassScheduler.AddBorrowed(*m_GTAOPass);
        }
        m_PassScheduler.AddBorrowed(*m_DDGIPass);
        if (m_ComputeSkinningArena && m_ComputeSkinningArena->HasActiveDispatches()) {
            m_PassScheduler.AddBorrowed(m_ComputeSkinningArena->StagePass());
        }
        if (useVisibilityBuffer && m_VisibilityBufferScenePass) {
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->DAGSelectStage());
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->Phase1CullStage());
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->RasterStage());
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->HiZMaxStage());
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->Phase2RetestStage());
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->Phase2RasterStage());
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->SWRasterStage());
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->DepthExportStage());
            if (useDecals) {
                m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->Stage1ExtractStage());
            }
        }
        m_PassScheduler.AddBorrowed(m_ForwardOpaquePass->CameraIndirectCullStage());
        if (useDecals) {
            m_PassScheduler.AddBorrowed(m_ForwardOpaquePass->PreOpaqueStage());
            m_PassScheduler.AddBorrowed(*m_GTAOPass);
            if (m_DecalBufferPass) {
                m_PassScheduler.AddBorrowed(m_DecalBufferPass->TileCullStage());
                m_PassScheduler.AddBorrowed(m_DecalBufferPass->ProjectStage());
            }
        } else {
            if (useForwardDepthPrepass) {
                m_PassScheduler.AddBorrowed(m_ForwardOpaquePass->ForwardDepthPrepassStage());
            }
            if (needDecalZeroClear && m_DecalBufferPass) {
                m_PassScheduler.AddBorrowed(m_DecalBufferPass->ClearCorrespondenceStage());
            }
        }
        if (useVSM && m_VSMRenderPass) {
            m_PassScheduler.AddBorrowed(m_VSMRenderPass->MarkPagesStage());
            m_PassScheduler.AddBorrowed(m_VSMRenderPass->DirtyPyramidStage());
            if (m_VSMClusterCull && m_VSMClusterCull->IsComputeReady()) {
                m_PassScheduler.AddBorrowed(m_VSMClusterCull->StagePass());
                if (m_VSMShadowRaster && m_VSMShadowRaster->IsRasterReady()) {
                    m_PassScheduler.AddBorrowed(m_VSMShadowRaster->StagePass());
                }
            }
        }
        m_PassScheduler.AddBorrowed(*m_ForwardOpaquePass);
        if (useVisibilityBuffer && m_VisibilityBufferScenePass) {
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->BinClassifyStage());
            if (m_VisibilityBufferScenePass->IsTwoStageResolveAvailable()) {
                m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->MaterialEvaluateStage());
                m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->DeferredLightingStage());
            } else {
                m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->ResolveStage());
            }
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->CompositeStage());
        }
        if (!useSurfaceNormalPrepass) {
            m_PassScheduler.AddBorrowed(m_GeometrySurfacePass->SurfaceNormalStage());
        }
        m_PassScheduler.AddBorrowed(m_GeometrySurfacePass->MotionVectorsStage());
        if (useVelocity && useVisibilityBuffer && m_VisibilityBufferScenePass) {
            m_PassScheduler.AddBorrowed(m_GeometrySurfacePass->MotionVectorsVisCompositeStage());
        }
        m_PassScheduler.AddBorrowed(*m_SubsurfaceScatteringPass);
        m_PassScheduler.AddBorrowed(*m_SSRPass);
        m_PassScheduler.AddBorrowed(*m_PlanarReflectionPass);
        m_PassScheduler.AddBorrowed(*m_FroxelFogPass);
        if (m_VFXTranslucentPass) {
            m_PassScheduler.AddBorrowed(m_VFXTranslucentPass->PreTransparentStage());
        }
        m_PassScheduler.AddBorrowed(*m_TransparentAndRefractionPass);
        if (m_VFXTranslucentPass) {
            m_PassScheduler.AddBorrowed(m_VFXTranslucentPass->PostTransparentStage());
        }
        m_PassScheduler.AddBorrowed(m_SkyboxAndResolvePass->ParticlesAndResolveStage());
        m_PassScheduler.AddBorrowed(m_GeometrySurfacePass->ReactiveMaskStage());
        m_PassScheduler.AddBorrowed(*m_PostProcessPass);
        if (useVisibilityBuffer && m_VisibilityBufferScenePass &&
            visBinding.VisualizeMode != NaniteVisualizeMode::None) {
            m_PassScheduler.AddBorrowed(m_VisibilityBufferScenePass->NaniteVisualizeStage());
        }
        m_PassScheduler.AddBorrowed(m_SkyboxAndResolvePass->PhysicsDebugOverlayStage());
        m_PassScheduler.AddBorrowed(*m_ReflectionCapturePass);
        m_PassScheduler.AddBorrowed(m_SkyboxAndResolvePass->ExportStage());

        RenderPassContext passContext;
        passContext.World = &world;
        passContext.Camera = &camera;
        passContext.Settings = &settings;
        passContext.View = &viewCtx;
        passContext.Graph = &graph;
        passContext.Commands = &Commands();
        passContext.Capabilities = capabilities;
        passContext.TimestampSink = nullptr;

        if (useVisibilityBuffer) {
            using M23Pass = M23GraphContract::M23PassKind;
            std::vector<M23Pass> passOrder = { M23Pass::InstanceUploadAndAdmission };
            if (useClusteredLighting) passOrder.push_back(M23Pass::ClusterLightCulling);
            passOrder.push_back(M23Pass::ClusterCutAndPhase1Cull);
            passOrder.push_back(M23Pass::Phase1VisibilityRaster);
            passOrder.push_back(M23Pass::BuildConservativeHiZ);
            passOrder.push_back(M23Pass::Phase2RetestDeferred);
            passOrder.push_back(M23Pass::Phase2VisibilityRaster);
            if (visBinding.EnableSWRasterAndDepthExport) {
                passOrder.push_back(M23Pass::SoftwareVisibilityRaster);
                passOrder.push_back(M23Pass::VisibilityDepthExport);
            }
            passOrder.push_back(M23Pass::ForwardFallbackAndSkeletalCoverage);
            passOrder.push_back(M23Pass::ReceiverSurfacePrep);
            passOrder.push_back(M23Pass::VisibilityResolve);
            if (useSSR || usePlanarResolve) passOrder.push_back(M23Pass::SharedIndirectSpecularResolve);
            if (allowCaptureTransparent) passOrder.push_back(M23Pass::TransparentForward);
            if (useToneMap || useBloom || useFXAA || useTAA) passOrder.push_back(M23Pass::PostProcess);
            std::string orderErr;
            if (!M23GraphContract::ValidateHybridPassOrder(passOrder, m_LastEffectiveViewRoute, orderErr)) {
                KITE_CORE_ERROR("M23 hybrid pass order contract failed: {0}", orderErr);
                return false;
            }
        }
        if (useDecals || useVisibilityBuffer) {
            using P8 = M23GraphContract::M28PassKind;
            std::vector<P8> m28Order;
            if (useVisibilityBuffer && visBinding.EnableSWRasterAndDepthExport) {
                m28Order.push_back(P8::VisibilityDepthExport);
            }
            if (useDecals) {
                if (useVisibilityBuffer) {
                    m28Order.push_back(P8::Stage1VisExtract);
                }
                m28Order.push_back(P8::PreOpaqueReceiverPrep);
                if (useGTAO) m28Order.push_back(P8::GTAO);
                m28Order.push_back(P8::DecalTileCull);
                m28Order.push_back(P8::DecalProject);
            }
            m28Order.push_back(P8::ForwardOpaque);
            if (useVisibilityBuffer) {
                if (m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->IsTwoStageResolveAvailable()) {
                    m28Order.push_back(P8::VisMaterialEvaluate);
                    m28Order.push_back(P8::VisDeferredLighting);
                } else {
                    m28Order.push_back(P8::VisibilityResolve);
                }
            }
            if (useVelocity) {
                m28Order.push_back(P8::MotionVectors);
                if (useVisibilityBuffer) {
                    m28Order.push_back(P8::MotionVectorsVisComposite);
                }
            }
            if (allowCaptureTransparent) m28Order.push_back(P8::TransparentAndRefraction);
            if (useToneMap || useBloom || useFXAA || useTAA) m28Order.push_back(P8::PostProcess);
            std::string m28Err;
            if (!M23GraphContract::ValidateM28PassOrder(m28Order, m_LastEffectiveViewRoute, m28Err)) {
                KITE_CORE_ERROR("M28 pass order contract failed: {0}", m28Err);
                return false;
            }
        }
        if (useVSM) {
            using P9 = M23GraphContract::M29PassKind;
            std::vector<P9> m29Order;
            if (useVisibilityBuffer && visBinding.EnableSWRasterAndDepthExport) {
                m29Order.push_back(P9::VisibilityDepthExport);
            }
            if (useDecals) {
                if (useVisibilityBuffer) {
                    m29Order.push_back(P9::Stage1VisExtract);
                }
                m29Order.push_back(P9::PreOpaqueReceiverPrep);
            } else if (useForwardDepthPrepass) {
                m29Order.push_back(P9::ForwardDepthPrepass);
            }
            m29Order.push_back(P9::VSMMarkPages);
            m29Order.push_back(P9::VSMDirtyPyramid);
            if (m_VSMClusterCull && m_VSMClusterCull->IsComputeReady()) {
                m29Order.push_back(P9::VSMClusterCull);
                if (m_VSMShadowRaster && m_VSMShadowRaster->IsRasterReady()) {
                    m29Order.push_back(P9::VSMShadowRaster);
                }
            }
            m29Order.push_back(P9::ForwardOpaque);
            if (useVisibilityBuffer && m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->IsTwoStageResolveAvailable()) {
                m29Order.push_back(P9::VisMaterialEvaluate);
                m29Order.push_back(P9::VisDeferredLighting);
            }
            if (useToneMap || useBloom || useFXAA || useTAA) {
                m29Order.push_back(P9::PostProcess);
            }
            std::string m29Err;
            if (!M23GraphContract::ValidateM29PassOrder(m29Order, m_LastEffectiveViewRoute, m29Err)) {
                KITE_CORE_ERROR("M29 pass order contract failed: {0}", m29Err);
                return false;
            }
        }

        RendererGraphPassObserver graphObserver(
            this,
            &viewCtx,
            m_ActiveGPUTimestampSlot != static_cast<size_t>(-1),
            [](void* ctx, std::string_view passName) {
                static_cast<RHISceneRenderer*>(ctx)->BeginGPUTimestampPass(passName);
            },
            [](void* ctx, double cpuMs, uint32_t drawCalls, uint32_t indirectDraws,
               uint32_t dispatches, uint64_t trianglesSub, uint64_t primitivesSub) {
                static_cast<RHISceneRenderer*>(ctx)->EndGPUTimestampPass(
                    cpuMs, drawCalls, indirectDraws, dispatches, trianglesSub, primitivesSub);
            });
        const auto frameResult = [&]() {
            graph.SetPassObserver(&graphObserver);
            struct ClearObserverGuard {
                RenderGraph& Graph;
                ~ClearObserverGuard() {
                    Graph.EndRecording();
                    Graph.SetPassObserver(nullptr);
                }
            } clearObserver{graph};
            return m_PassScheduler.Execute(passContext, true);
        }();
        if (!frameResult) {
            m_ForwardOpaquePass->MarkFrameSubmitted({});
            if (viewCtx.Diagnostics().IsPassActive()) {
                viewCtx.Diagnostics().EndPass(DiagnosticStatus::Failed);
            }
            viewCtx.Diagnostics().AddError(m_PassScheduler.GetDiagnostic());
            KITE_CORE_ERROR("View pass failed: {0}", m_PassScheduler.GetDiagnostic());
            return false;
        }
        if (viewCtx.Diagnostics().IsPassActive()) {
            viewCtx.Diagnostics().EndPass();
        }
        {
            RenderSkinningRTDiagnostic skinRTDiag{};
            const auto summary = world.SummarizeSkinningRouting();
            skinRTDiag.TotalVisibleSkins = summary.TotalVisibleSkins;
            skinRTDiag.VertexShaderSkinnedCount = summary.VertexShaderSkinnedCount;
            skinRTDiag.ComputePreDeformedCount = summary.ComputePreDeformedCount;
            skinRTDiag.DeferredRTOmittedCount = summary.DeferredRTOmittedCount;
            skinRTDiag.OmissionReason = summary.OmissionReason;
            skinRTDiag.PaletteUsedJoints = m_SkinningPalettePool.GetStagedJointCount();
            skinRTDiag.PaletteCapacityJoints = m_SkinningPalettePool.GetActiveJointCapacity();
            for (const auto& item : fs.DrawList.OpaqueQueue) {
                if (item.IsSkinned) ++skinRTDiag.SkinnedDrawCount;
            }
            for (const auto& item : fs.DrawList.TransparentQueue) {
                if (item.IsSkinned) ++skinRTDiag.SkinnedDrawCount;
            }
            skinRTDiag.DDGICapturePolicy = useDDGI
                ? "DDGI_SKINNED_RASTER_CAPTURE_ACTIVE: Opaque/cutout skinned actors are rasterized into DDGI probe captures using active frame skin palettes."
                : "DDGI_INACTIVE: DDGI probe capture disabled for this view; skinned actors use IBL/SSR diffuse environment.";
            if (skinRTDiag.ComputePreDeformedCount > 0u) {
                viewCtx.Diagnostics().AddFallback(
                    "SKINNING_COMPUTE_ROUTE_FALLBACK: SkinningRoutePolicy::ComputePreDeformedVB is deferred to M16 RT/M23; executing VertexShader skinning.");
            }
            viewCtx.Diagnostics().SetSkinningRTDiagnostic(skinRTDiag);

            if (!captureActive && !planarActive && skinRTDiag.DeferredRTOmittedCount > 0u) {
                const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0ull;
                const uint64_t currentRev = viewCtx.GetInput().SceneRevision;
                if (m_LastLoggedSkinningRTEpoch != currentEpoch || m_LastLoggedSkinningRTRevision != currentRev) {
                    m_LastLoggedSkinningRTEpoch = currentEpoch;
                    m_LastLoggedSkinningRTRevision = currentRev;
                    KITE_CORE_INFO("Skinned RT/DDGI policy (epoch={}, rev={}): omitted={} (VS={}), ddgi='{}'",
                                   currentEpoch, currentRev,
                                   skinRTDiag.DeferredRTOmittedCount,
                                   skinRTDiag.VertexShaderSkinnedCount,
                                   skinRTDiag.DDGICapturePolicy);
                }
            }
        }
        fs.ObserveMaterialGenerationOnce();
        graph.EndRecording();
        if (!viewCtx.EndFrameAndSubmit()) {
            KITE_CORE_ERROR("View command finalization or submit failed");
            return false;
        }
        const auto frameCompletion = viewCtx.GetCompletion();
        if (m_GeometryArena) {
            m_GeometryArena->StampPendingStaging(frameCompletion);
            m_GeometryArena->ReclaimCompletedAllocations();
        }
        if (instanceSliceGuard.Stream && instanceSliceGuard.Slice.Valid) {
            instanceSliceGuard.Stream->CommitSlice(instanceSliceGuard.Slice, frameCompletion);
            instanceSliceGuard.Committed = true;
        }
        if (activeTransientScope) {
            activeTransientScope->MarkSubmitted(frameCompletion);
            transientGuard.Submitted = true;
        }
        m_LastStage1ReceiverNormal = useDecals ? stage1GeomNormalTex : nullptr;
        m_LastStage1ReceiverMask = useDecals ? stage1LayerMaskTex : nullptr;
        m_LastDecalDBufferBaseColor = useDecals ? decalDBufferBaseColorTex : nullptr;
        m_LastDecalDBufferNormal = useDecals ? decalDBufferNormalTex : nullptr;
        m_LastDecalDBufferRoughMetal = useDecals ? decalDBufferRoughMetalTex : nullptr;
        m_LastDecalCorrespondence = decalHashActiveThisFrame ? decalCorrespondenceTex : nullptr;
        m_LastPrevDecalCorrespondence = (decalHashActiveThisFrame && prevDecalCorrespondenceTex) ? prevDecalCorrespondenceTex : nullptr;
        if (decalHashActiveThisFrame && decalHist) {
            decalHist->PrevHadActiveDecals = useDecals;
            decalHist->HasPrevValid = true;
            decalHist->CurrSlot = (decalHist->CurrSlot & 1u) ^ 1u;
        }
        m_LastDecalDBufferLayout = RHIResourceLayout::ShaderResourceStorage;
        m_LastDecalDispatchWidth = useDecals ? width : 0u;
        m_LastDecalDispatchHeight = useDecals ? height : 0u;
        m_LastOpaqueSceneNormal = useSurfaceNormal ? m_OpaqueSceneNormal : nullptr;
        m_EnvironmentCoordinator->StampCompletion(frameCompletion);
        m_ForwardOpaquePass->MarkFrameSubmitted(frameCompletion);
        if (m_DecalBufferPass && (useDecals || needDecalZeroClear)) {
            m_DecalBufferPass->StampCompletion(frameCompletion);
        }
        if (m_ComputeSkinningArena && m_ComputeSkinningArena->HasActiveDispatches()) {
            m_ComputeSkinningArena->MarkSlotSubmitted(frameCompletion);
            computeSkinGuard.Submitted = true;
        }
        if (useVSM && activeVSMManager && m_VSMRenderPass) {
            activeVSMManager->MarkSlotSubmitted(frameCompletion);
            m_VSMRenderPass->MarkSubmitted(frameCompletion);
            if (m_VSMClusterCull && m_VSMClusterCull->IsComputeReady()) {
                m_VSMClusterCull->MarkSubmitted(frameCompletion);
                if (m_VSMShadowRaster && m_VSMShadowRaster->IsRasterReady()) {
                    m_VSMShadowRaster->MarkSubmitted(frameCompletion);
                }
            }
        }
        if (m_VisibilityBufferScenePass) {
            if (useVisibilityBuffer) {
                m_VisibilityBufferScenePass->StampCompletion(frameCompletion);
                visSceneGuard.Stamped = true;
                m_LastReceiverSurfaceStats = m_VisibilityBufferScenePass->GetLastStats();
            } else {
                m_VisibilityBufferScenePass->ClearFrameInputs();
                visSceneGuard.Stamped = true;
                uint32_t skeletalDrawCount = 0u;
                for (const auto& item : fs.DrawList.OpaqueQueue) {
                    if (item.IsSkinned) ++skeletalDrawCount;
                }
                ReceiverSurfaceStats fwdStats{};
                fwdStats.Width = width;
                fwdStats.Height = height;
                fwdStats.FallbackForwardDrawCount = static_cast<uint32_t>(fs.DrawList.OpaqueQueue.size());
                fwdStats.SkeletalForwardDrawCount = skeletalDrawCount;
                fwdStats.MaterialGraphBindlessDrawCount = fs.BindlessGraphDrawCount;
                fwdStats.MaterialGraphFixedFallbackCount = fs.BindlessGraphFallbackCount;
                m_LastReceiverSurfaceStats = fwdStats;
            }
        }
        {
            RenderNaniteDiagnostic naniteDiag{};
            naniteDiag.Active = useVisibilityBuffer && (m_VisibilityBufferScenePass != nullptr);
            naniteDiag.TwoStageResolveActive = naniteDiag.Active && m_VisibilityBufferScenePass->IsTwoStageResolveAvailable();
            naniteDiag.SWRasterActive = naniteDiag.Active && m_VisibilityBufferScenePass->WasLastSWRasterActive();
            naniteDiag.SWUsesBufferFallback = naniteDiag.Active &&
                m_VisibilityBufferScenePass->WasLastSWRasterActive() &&
                (m_VisibilityBufferScenePass->UsesSWBufferFallback() ||
                 (settings.ForceNaniteSWBufferFallback && m_VisibilityBufferScenePass->SupportsSWBufferFallback()));
            naniteDiag.MeshShaderRouteActive = naniteDiag.Active && m_VisibilityBufferScenePass->WasLastMeshShaderUsed();
            naniteDiag.VisualizeMode = NaniteVisualizeModeName(settings.NaniteVisualize);
            naniteDiag.EligibleVisDrawCount = m_LastReceiverSurfaceStats.EligibleVisDrawCount;
            naniteDiag.FallbackForwardDrawCount = m_LastReceiverSurfaceStats.FallbackForwardDrawCount;
            naniteDiag.SkeletalForwardDrawCount = m_LastReceiverSurfaceStats.SkeletalForwardDrawCount;
            naniteDiag.MaterialGraphBindlessDrawCount = m_LastReceiverSurfaceStats.MaterialGraphBindlessDrawCount;
            naniteDiag.DAGCandidateInstances = naniteDiag.Active ? m_VisibilityBufferScenePass->GetLastDAGCandidateCount() : 0u;
            naniteDiag.ActiveCullBucketMask = naniteDiag.Active ? m_VisibilityBufferScenePass->GetLastActiveCullMask() : 0u;
            naniteDiag.ActiveWPOPassCount = naniteDiag.Active ? m_VisibilityBufferScenePass->GetLastActiveWPOCount() : 0u;
            naniteDiag.VisBufferBytes = m_LastReceiverSurfaceStats.VisBufferBytes;
            naniteDiag.PagePoolUsedBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes;
            naniteDiag.StreamingActive = (naniteDiag.PagePoolUsedBytes > 0ull);
            viewCtx.Diagnostics().SetNaniteDiagnostic(std::move(naniteDiag));

            RenderVSMDiagnostic vsmDiag{};
            vsmDiag.EffectiveShadowRoute = ShadowRouteName(m_LastEffectiveViewRoute.ShadowRoute);
            vsmDiag.PhysicalPoolBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes;
            vsmDiag.PhysicalPoolBudgetBytes = static_cast<uint64_t>(settings.VSMPhysicalPoolBudgetMB) * 1024ull * 1024ull;
            if (useVSM && activeVSMManager && activeVSMManager->IsInitialized()) {
                const auto& t = activeVSMManager->GetTelemetry();
                vsmDiag.Active = t.Active;
                vsmDiag.ActiveDirectionalClipmaps = t.ActiveDirectionalClipmaps;
                vsmDiag.ActiveLocalVSMViews = t.ActiveLocalVSMViews;
                vsmDiag.RequestedPages = t.RequestedPagesThisFrame;
                vsmDiag.CachedPagesReused = t.CachedPagesReused;
                vsmDiag.DirtyPagesInvalidated = t.DirtyPagesInvalidated;
                vsmDiag.PhysicalPagesAllocated = t.PhysicalPagesAllocated;
                vsmDiag.PhysicalPoolCapacityPages = t.PhysicalPagesCapacity;
                vsmDiag.OverflowDowngradedPages = t.OverflowDowngradedPages;
                vsmDiag.CacheHitRate = t.CacheHitRate;
                vsmDiag.PhysicalPoolBudgetBytes = static_cast<uint64_t>(t.PhysicalPoolBudgetMB) * 1024ull * 1024ull;
            }
            viewCtx.Diagnostics().SetVSMDiagnostic(std::move(vsmDiag));

            RenderSkeletalNaniteDiagnostic skelDiag{};
            skelDiag.DeformedArenaBudgetBytes = static_cast<uint64_t>(settings.SkeletalDeformedArenaBudgetMB) * 1024ull * 1024ull;
            if (m_ComputeSkinningArena && m_ComputeSkinningArena->IsInitialized()) {
                const auto st = m_ComputeSkinningArena->GetTelemetry();
                skelDiag.ActiveSkinCount = st.ActiveSkinCount;
                skelDiag.DeformedVertexCount = st.DeformedVertexCount;
                skelDiag.DeformedClusterCount = st.DeformedClusterCount;
                skelDiag.FallbackToSpace6Count = st.FallbackToSpace6Count;
                skelDiag.DeformedArenaUsedBytes = st.UsedBytes;
                skelDiag.DeformedArenaCapacityBytes = st.CapacityBytes;
                if (st.BudgetBytes > 0ull) {
                    skelDiag.DeformedArenaBudgetBytes = st.BudgetBytes;
                }
                skelDiag.Active = (st.ActiveSkinCount > 0u);
            }
            viewCtx.Diagnostics().SetSkeletalNaniteDiagnostic(std::move(skelDiag));
        }
        if (clusterCullGuard.Prepared && m_ClusterLightCuller) {
            m_ClusterLightCuller->StampCompletion(frameCompletion);
            clusterCullGuard.Stamped = true;
        }
        if (m_VFXSimulationPass) m_VFXSimulationPass->StampCompletion(frameCompletion);
        if (m_VFXViewPreparePass) m_VFXViewPreparePass->StampCompletion(frameCompletion);
        if (m_VFXTranslucentPass) m_VFXTranslucentPass->StampCompletion(frameCompletion);
        m_SkyboxAndResolvePass->StampCompletion(frameCompletion);
        m_DrawListBuilder->StampCompletion(frameCompletion);
        m_SkinningPalettePool.EndFrame(frameCompletion);
        if (m_PhysicsDebugRenderer) m_PhysicsDebugRenderer->StampCompletion(frameCompletion);
        if (m_HiZPass) m_HiZPass->StampCompletion(frameCompletion);
        if (m_GTAOPass) m_GTAOPass->StampCompletion(frameCompletion);
        if (m_SSRPass) m_SSRPass->StampCompletion(frameCompletion);
        if (m_PlanarReflectionPass) m_PlanarReflectionPass->StampCompletion(frameCompletion);
        if (m_ReflectionCapturePass) m_ReflectionCapturePass->StampCompletion(frameCompletion);
        if (m_SubsurfaceScatteringPass) m_SubsurfaceScatteringPass->StampCompletion(frameCompletion);
        if (m_FroxelFogPass) m_FroxelFogPass->StampCompletion(frameCompletion);
        if (m_DDGIPass) m_DDGIPass->StampCompletion(frameCompletion);
        if (m_PostProcessPass) m_PostProcessPass->StampCompletion(frameCompletion);

        viewCtx.CommitFroxelHistory(nextFog);
        if (fs.DDGIPlanData.Active) {
            if (!fs.DDGIPlanData.ResetSeed && ddgiStartMatGen != 0 && viewCtx.GetInput().MaterialGeneration != ddgiStartMatGen) {
                viewCtx.InvalidateDDGIHistory();
            } else {
                DDGIHistoryFrame committed{};
                committed.StateHash = fs.DDGIPlanData.StateHash;
                committed.NextProbeCursor = fs.DDGIPlanData.NextProbeCursor;
                committed.ProbeCount = fs.DDGIPlanData.ProbeCount;
                committed.UpdatedProbeCount = fs.DDGIPlanData.UpdateCount;
                committed.Valid = true;
                viewCtx.CommitDDGIHistory(committed);
            }
        } else if (!giFrame.UpdateScheduled) {
            viewCtx.InvalidateDDGIHistory();
        }

        std::vector<std::pair<TemporalObjectKey, glm::mat4>> frameObjectTransforms;
        std::vector<std::pair<TemporalObjectKey, TemporalSkinHistory>> frameSkinStates;
        if (useTAA) {
            frameObjectTransforms.reserve(world.Meshes.size() + world.Skins.size());
            frameSkinStates.reserve(world.Skins.size());
            for (const auto& meshInst : world.Meshes) {
                if (meshInst.NativeView && meshInst.NativeView->IsValid()) {
                    frameObjectTransforms.emplace_back(
                        MakeTemporalObjectKey(meshInst.EntityID, meshInst.StableUUID),
                        meshInst.WorldTransform);
                }
            }
            for (const auto& skinInst : world.Skins) {
                if (skinInst.Visible && skinInst.NativeView && skinInst.NativeView->IsValid()) {
                    const TemporalObjectKey objKey = MakeTemporalObjectKey(skinInst.EntityID, skinInst.StableUUID);
                    frameObjectTransforms.emplace_back(objKey, skinInst.WorldTransform);
                    if (!skinInst.CurrPalette.empty()) {
                        TemporalSkinHistory skinHistory{};
                        skinHistory.WorldTransform = skinInst.WorldTransform;
                        skinHistory.InstanceGeneration = skinInst.InstanceGeneration;
                        skinHistory.ContinuityEpoch = skinInst.ContinuityEpoch;
                        skinHistory.Palette = skinInst.CurrPalette;
                        frameSkinStates.emplace_back(objKey, std::move(skinHistory));
                    }
                }
            }
        }
        viewCtx.Temporal().Commit(viewProjZO, useTAA, unjitteredViewProjZO);
        viewCtx.CommitTemporalObjectTransforms(frameObjectTransforms, useTAA, std::move(frameSkinStates));
        viewCtx.CommitLODSelectionHistory();
        if (!captureActive && !planarActive) {
            if (useAutoExposure) {
                viewCtx.CommitExposureHistory({true, true});
            } else {
                viewCtx.InvalidateExposureHistory();
            }
        }
        m_ShadowPass->OnSubmitted(frameCompletion);
        m_LastDrawBatchStats = {
            fs.DrawList.Stats.TotalOpaqueCandidates,
            fs.DrawList.Stats.CulledOpaqueCount,
            fs.DrawList.Stats.TotalTransparentCandidates,
            fs.DrawList.Stats.CulledTransparentCount,
            fs.DrawList.Stats.OpaqueBatchCount,
            fs.DrawList.Stats.OpaqueInstancedDrawsSaved};

        viewCtx.Diagnostics().SetEffectiveRoute(BuildEffectiveRouteReport(
            m_LastEffectiveViewRoute,
            GetActiveProbeStorageSummary(
                m_LastEffectiveViewRoute.ProbeStorageMode == EffectiveProbeStorageMode::Octahedral
                    ? ReflectionProbeStorageMode::Octahedral
                    : ReflectionProbeStorageMode::Cubemap)));
        if (m_CaptureCoordinator->GetPlanarSession().Active) {
            m_CaptureCoordinator->GetPlanarLastCompletion() = viewCtx.GetCompletion();
            m_CaptureCoordinator->GetPlanarRenderSucceeded() = static_cast<bool>(m_CaptureCoordinator->GetPlanarLastCompletion());
            viewCtx.Diagnostics().SetCounters(m_LastDrawCallCount, fs.DispatchCount);
            return m_CaptureCoordinator->GetPlanarRenderSucceeded();
        }
        if (m_CaptureCoordinator->GetCaptureSession().Active) {
            m_CaptureCoordinator->GetCaptureLastCompletion() = viewCtx.GetCompletion();
            m_CaptureCoordinator->GetCaptureRenderSucceeded() = static_cast<bool>(m_CaptureCoordinator->GetCaptureLastCompletion());
            viewCtx.Diagnostics().SetCounters(m_LastDrawCallCount, fs.DispatchCount);
            return m_CaptureCoordinator->GetCaptureRenderSucceeded();
        }
        m_LastCompletion = viewCtx.GetCompletion();
        m_LastProductViewCompletion = m_LastCompletion;
        m_LastRenderSucceeded = static_cast<bool>(m_LastCompletion);
        if (m_LastRenderSucceeded && !captureActive && !planarActive && view.Kind == RenderViewKind::Main) {
            RenderWorld pickSnapshot;
            pickSnapshot.Camera = world.Camera;
            pickSnapshot.Meshes = world.Meshes;
            pickSnapshot.Skins = world.Skins;
            pickSnapshot.EntityToStableUUID = world.EntityToStableUUID;
            pickSnapshot.SceneRevision = world.SceneRevision;
            pickSnapshot.ViewSceneRevision = world.ViewSceneRevision;
            pickSnapshot.SceneInstanceID = world.SceneInstanceID;
            pickSnapshot.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
            m_LastPresentedPickWorld = std::move(pickSnapshot);
            m_LastPresentedPickCamera = camera;
            m_LastPresentedPickLODs = viewCtx.CaptureLODPickSnapshot();
            m_LastPresentedPickWidth = width;
            m_LastPresentedPickHeight = height;
            m_LastPresentedPickDeviceEpoch = m_Device ? m_Device->GetEpoch() : 0ull;
            m_HasLastPresentedPickWorld = true;
        }
        if (!captureActive && !planarActive && view.Kind == RenderViewKind::Main) {
            auto& memReg = MemoryTelemetryRegistry::Get();
            const RHI::RHIVideoMemoryInfo vram = RHI::RHIMemoryManager::QueryVRAMInfo(RHI::RHIMemoryLocation::Device);
            const bool vramValid = vram.BudgetBytes > 0ull;
            memReg.SetVRAMInfo(vram.UsageBytes, vram.BudgetBytes, vramValid);
            const auto transientDiag = GetTransientDiagnostics();
            memReg.SetGauge(MemoryDomain::RHITransientUnaliased, transientDiag.NativeRequestedBytes);
            memReg.SetGauge(MemoryDomain::RHITransientAliased, transientDiag.AllocatedBackingBytes);
            if (m_GeometryArena) {
                memReg.SetGauge(MemoryDomain::UnifiedGeometryArena, m_GeometryArena->GetStats().CapacityBytes);
            }

            viewCtx.Diagnostics().SetMemoryTelemetry(
                vram.UsageBytes,
                vram.BudgetBytes,
                vramValid,
                transientDiag.NativeRequestedBytes,
                transientDiag.AllocatedBackingBytes);

            if (m_LastGPUTimingFrame.ProfilerFrameIndex != 0 ||
                m_LastGPUTimingFrame.Validity != DiagnosticValidity::Unknown) {
                viewCtx.Diagnostics().SetFrameGPUTime(
                    m_LastGPUTimingFrame.Milliseconds,
                    m_LastGPUTimingFrame.Validity,
                    m_LastGPUTimingFrame.ProfilerFrameIndex);
                for (const auto& gpuPass : m_LastGPUTimingFrame.Passes) {
                    viewCtx.Diagnostics().ApplyResolvedPassGPUTime(
                        gpuPass.Name, gpuPass.Milliseconds, gpuPass.Validity);
                }
            }

            const double totalViewCpuMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - viewCpuStart).count();
            viewCtx.Diagnostics().RecordFrameTimingHistory(
                totalViewCpuMs, m_LastGPUTimingFrame.Milliseconds, m_LastGPUTimingFrame.Validity);

            if (m_LastRenderSucceeded && m_ActiveGPUTimestampSlot != static_cast<size_t>(-1)) {
                auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
                slot.VRAMCommittedBytes = vram.UsageBytes;
                slot.VRAMBudgetBytes = vram.BudgetBytes;
                slot.TransientAliasingRatio = viewCtx.Diagnostics().GetFrame().TransientAliasingRatio;
                slot.Completion = m_LastCompletion;
                slot.Context = &viewCtx;
                slot.Pending = true;
            }
        } else if (m_LastRenderSucceeded && m_ActiveGPUTimestampSlot != static_cast<size_t>(-1)) {
            auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
            slot.Completion = m_LastCompletion;
            slot.Context = &viewCtx;
            slot.Pending = true;
        }
        m_ActiveGPUTimestampSlot = static_cast<size_t>(-1);
        const auto& cmdCounters = Commands().GetCounters();
        viewCtx.Diagnostics().SetCounters(
            std::max(m_LastDrawCallCount, cmdCounters.DrawCalls),
            std::max(fs.DispatchCount, cmdCounters.Dispatches),
            cmdCounters.IndirectDrawCalls,
            cmdCounters.TrianglesSubmitted,
            cmdCounters.PrimitivesSubmitted,
            0ull);
        return m_LastRenderSucceeded;
    }
}
