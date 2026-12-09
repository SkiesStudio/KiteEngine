#include "RHISceneRendererPasses.hpp"
#include "Passes/CaptureCoordinator.hpp"
#include "Passes/ClusterLightCullPass.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/DDGIPass.hpp"
#include "Passes/EnvironmentCoordinator.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/PhysicalAtmospherePass.hpp"
#include "Passes/VolumetricCloudPass.hpp"
#include "Passes/WaterReflectionPass.hpp"
#include "Passes/WaterRenderPass.hpp"
#include "Passes/GTAOPass.hpp"
#include "Passes/GeometrySurfacePass.hpp"
#include "Passes/HiZGenerationPass.hpp"
#include "Passes/PlanarReflectionPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/RayTracedShadowPass.hpp"
#include "Passes/RayTracedReflectionPass.hpp"
#include "Passes/ReflectionCapturePass.hpp"
#include "Passes/SceneDrawListBuilder.hpp"
#include "Passes/ScreenSpaceReflectionPass.hpp"
#include "Passes/ShadowPass.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/SubsurfaceScatteringPass.hpp"
#include "Passes/TerrainDeformationPass.hpp"
#include "Passes/TerrainHeightfieldPass.hpp"
#include "Passes/TerrainShadowPass.hpp"
#include "Passes/TransparentAndRefractionPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include "Passes/VFXSimulationPass.hpp"
#include "Passes/VFXParticleLightPass.hpp"
#include "Passes/VFXViewPreparePass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMShadowRaster.hpp"

#include <Kite/Log.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <chrono>
#include <optional>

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

        struct FrameGraphGuard {
            bool& Flag;
            RenderGraph& CachedGraph;
            std::optional<RenderGraph> FallbackGraph;
            RenderGraph* ActiveGraph = nullptr;
            FrameGraphGuard(bool& flag, RenderGraph& cachedGraph)
                : Flag(flag), CachedGraph(cachedGraph) {
                if (!Flag) {
                    Flag = true;
                    CachedGraph.Reset();
                    ActiveGraph = &CachedGraph;
                } else {
                    ActiveGraph = &FallbackGraph.emplace();
                }
            }
            ~FrameGraphGuard() {
                if (!FallbackGraph.has_value()) {
                    CachedGraph.Reset();
                    Flag = false;
                }
            }
        } graphGuard(m_FrameGraphInUse, m_FrameGraph);
        RenderGraph& graph = *graphGuard.ActiveGraph;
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

    void RHISceneRenderer::PopulateSceneBindings(FrameRecordState& s) {
        const auto& view = s.viewCtx.GetInput();
        auto& bs = s.scene;
        bs = {};
        bs.VFXSimulationPass = m_VFXSimulationPass.get();
        bs.VFXParticleLightPass = m_VFXParticleLightPass.get();
        bs.VFXViewPreparePass = m_VFXViewPreparePass.get();
        bs.VFXTranslucentPass = m_VFXTranslucentPass.get();
        bs.ForwardOpaquePass = m_ForwardOpaquePass.get();
        bs.ClusterLightCullPass = m_ClusterLightCullPass.get();
        bs.GeometrySurfacePass = m_GeometrySurfacePass.get();
        bs.GTAOPass = m_GTAOPass.get();
        bs.DDGIPass = m_DDGIPass.get();
        bs.ComputeSkinningArenaPtr = m_ComputeSkinningArena.get();
        bs.RayTracingASManagerPtr = m_RayTracingASManager.get();
        bs.RayTracedShadowPass = m_RayTracedShadowPass.get();
        bs.RayTracedReflectionPass = m_RayTracedReflectionPass.get();
        bs.RTDebugViewPass = m_RTDebugViewPass.get();
        bs.VisibilityBufferScenePass = m_VisibilityBufferScenePass.get();
        bs.DecalBufferPass = m_DecalBufferPass.get();
        bs.VSMRenderPass = m_VSMRenderPass.get();
        bs.VSMClusterCull = m_VSMClusterCull.get();
        bs.VSMShadowRaster = m_VSMShadowRaster.get();
        bs.SubsurfaceScatteringPass = m_SubsurfaceScatteringPass.get();
        bs.SSRPass = m_SSRPass.get();
        bs.PlanarReflectionPass = m_PlanarReflectionPass.get();
        bs.FroxelFogPass = m_FroxelFogPass.get();
        bs.PhysicalAtmospherePass = m_PhysicalAtmospherePass.get();
        bs.VolumetricCloudPass = m_VolumetricCloudPass.get();
        bs.TransparentAndRefractionPass = m_TransparentAndRefractionPass.get();
        bs.SkyboxAndResolvePass = m_SkyboxAndResolvePass.get();
        bs.PostProcessPass = m_PostProcessPass.get();
        bs.ReflectionCapturePass = m_ReflectionCapturePass.get();

        bs.EnvCoordinator = m_EnvironmentCoordinator.get();
        bs.CaptureCoordinator = m_CaptureCoordinator.get();
        bs.ShadowPass = m_ShadowPass.get();
        bs.DrawListBuilder = m_DrawListBuilder.get();
        bs.HiZPass = m_HiZPass.get();
        bs.ClusterCuller = m_ClusterLightCuller.get();
        bs.GeometryArena = m_GeometryArena.get();
        bs.InstanceStream = m_InstanceStream.get();
        bs.PhysicsDebugRenderer = m_PhysicsDebugRenderer.get();
        bs.ActiveVSMManager = s.fs.ActiveVSMManager;

        bs.MaterialTextures = &m_MaterialTextures;
        bs.LightTextures = &m_LightTextures;
        bs.LightingSvc = &m_LightingService;
        bs.ReflectionSvc = &m_ReflectionService;
        bs.OutLightingFrame = &m_LastLightingFrame;
        bs.OutReflectionFrame = &m_LastReflectionFrame;

        bs.SceneFrame = &s.fs;
        bs.VisBinding = &s.visBinding;
        bs.ViewOverrides = m_ActiveViewOverrides;
        bs.Physics = s.inputs.physicsScene;
        bs.Reflection = &s.inputs.reflectionFrame;
        bs.TemporalSelection = &s.temporalSelection;
        bs.ActiveFogConstants = &s.activeFogConstants;
        bs.ActiveDecalIndices = &s.activeDecalIndices;
        bs.DecalTelemetry = &s.decalTelemetry;
        bs.EffectiveRoute = &m_LastEffectiveViewRoute;
        bs.LastReceiverSurfaceStats = &m_LastReceiverSurfaceStats;

        bs.OpaqueSceneNormal = m_OpaqueSceneNormal;
        bs.IntermediateHDRTarget = m_IntermediateHDRTarget;
        bs.MSAAColorTarget = m_MSAAColorTarget;
        bs.ColorTarget = s.inputs.colorTarget;
        bs.ColorRTV = s.inputs.colorRTV;
        bs.SceneDepthTexture = s.inputs.sceneDepthTexture;
        bs.SceneDepthDSV = s.inputs.sceneDepthDSV;
        bs.ActivePipeline = s.inputs.activePipeline;

        bs.ProjZO = s.inputs.projZO;
        bs.ViewProjZO = s.inputs.viewProjZO;
        bs.UnjitteredViewProjZO = s.inputs.unjitteredViewProjZO;
        bs.ViewportPixelRect = s.inputs.viewportPixelRect;
        bs.LastDrawCallCount = &m_LastDrawCallCount;
        bs.ForceVSMHWIndexedFallback = m_ForceVSMHWIndexedFallbackForTest;

        const bool showPhysicsOverlay = view.Settings.ShowPhysicsDebug ||
            (view.Settings.DebugDraw.Enabled && view.Settings.DebugDraw.ShowPhysicsDebug);
        bs.HasPhysicsDebug = m_PhysicsDebugRenderer &&
            ((showPhysicsOverlay && s.inputs.physicsScene) || HasAnyDebugLines(s.inputs.world));
        bs.DeferPhysicsDebugOverlay = bs.HasPhysicsDebug &&
            !view.IsDynamicResolutionScaled() &&
            (s.post.UseTAA || s.post.UseAutoExposure || s.post.UseBloom);
        bs.EffectiveReflectionSource = EffectiveReflectionCaptureSource(s.inputs.world);

        if (m_ActiveGPUTimestampSlot != static_cast<size_t>(-1)) {
            auto& tsSlot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
            bs.TimestampPool = tsSlot.Pool;
            bs.TimestampReadback = &tsSlot.Readback;
            bs.TimestampQueryCount = &tsSlot.QueryCount;
            bs.TimestampDevice = m_Device;
        }
        bs.VGUpdatePass = m_VGUpdatePass.get();
        bs.VGFeedbackPass = m_VGFeedbackPass.get();
        bs.WaterSimulationPass = m_WaterSimulationPass.get();
        bs.WaterCausticsPass = m_WaterCausticsPass.get();
        bs.WaterReflectionPass = m_WaterReflectionPass.get();
        bs.WaterRenderPass = m_WaterRenderPass.get();
        bs.UnderwaterPass = m_UnderwaterPass.get();
        bs.TerrainDeformationPass = m_TerrainDeformationPass.get();
        bs.TerrainHeightfieldPass = m_TerrainHeightfieldPass.get();
        bs.TerrainShadowPass = m_TerrainShadowPass.get();
    }

    void RHISceneRenderer::BindPostProcessAndFeatures(FrameRecordState& s) {
        const auto& view = s.viewCtx.GetInput();
        PopulateSceneBindings(s);

        s.featureCtx = {};
        s.featureCtx.Renderer = this;
        s.featureCtx.View = &s.viewCtx;
        s.featureCtx.Graph = &s.graph;
        s.featureCtx.World = &s.inputs.world;
        s.featureCtx.Settings = &view.Settings;
        s.featureCtx.Policy = &s.backendPolicy;
        s.featureCtx.Blackboard = &s.blackboard;

        m_FeatureRegistry.SetupAll(s.featureCtx);
        m_FeatureRegistry.RegisterAllPasses(s.featureCtx, m_PassScheduler);

        s.passContext = {};
        s.passContext.World = &s.inputs.world;
        s.passContext.Camera = &view.Camera;
        s.passContext.Settings = &view.Settings;
        s.passContext.View = &s.viewCtx;
        s.passContext.Graph = &s.graph;
        s.passContext.Commands = &Commands();
        s.passContext.Capabilities = s.inputs.capabilities;
        s.passContext.TimestampSink = nullptr;
        s.passContext.Blackboard = &s.blackboard;
    }

}
