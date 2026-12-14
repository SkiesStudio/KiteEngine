#include "RHISceneRendererPasses.hpp"
#include "Passes/CaptureCoordinator.hpp"
#include "Passes/DDGIPass.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/EnvironmentCoordinator.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/PhysicalAtmospherePass.hpp"
#include "Passes/VolumetricCloudPass.hpp"
#include "Passes/WaterCausticsPass.hpp"
#include "Passes/WaterReflectionPass.hpp"
#include "Passes/WaterRenderPass.hpp"
#include "Passes/WaterSimulationPass.hpp"
#include "Passes/UnderwaterPass.hpp"
#include "Passes/TerrainDeformationPass.hpp"
#include "Passes/TerrainHeightfieldPass.hpp"
#include "Passes/TerrainShadowPass.hpp"
#include "Passes/GTAOPass.hpp"
#include "Passes/HiZGenerationPass.hpp"
#include "Passes/PlanarReflectionPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/RayTracedShadowPass.hpp"
#include "Passes/RayTracedReflectionPass.hpp"
#include "Passes/RTDebugViewPass.hpp"
#include "Passes/ReflectionCapturePass.hpp"
#include "Passes/SceneDrawListBuilder.hpp"
#include "Passes/ScreenSpaceReflectionPass.hpp"
#include "Passes/ShadowPass.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/SubsurfaceScatteringPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include "Passes/VFXSimulationPass.hpp"
#include "Passes/VFXParticleLightPass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include "Passes/VFXViewPreparePass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMShadowRaster.hpp"

#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/RayTracingASManager.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHIPhysicsDebugRenderer.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIPipeline.hpp>

#include <algorithm>
#include <chrono>

namespace Kite {
    using namespace RHI;

    bool RHISceneRenderer::FinalizeSubmittedFrame(FrameRecordState& s) {
        const auto& inputs = s.inputs;
        const auto& world = inputs.world;
        const auto& base = s.base;
        const auto& vis = s.vis;
        const auto& sh = s.shadow;
        const auto& lt = s.lighting;
        const auto& pp = s.post;
        auto& fs = s.fs;
        ViewContext& viewCtx = s.viewCtx;
        const auto& view = viewCtx.GetInput();
        const auto& settings = view.Settings;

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
            skinRTDiag.DDGICapturePolicy = lt.UseDDGI
                ? "DDGI_SKINNED_RASTER_CAPTURE_ACTIVE: Opaque/cutout skinned actors are rasterized into DDGI probe captures using active frame skin palettes."
                : "DDGI_INACTIVE: DDGI probe capture disabled for this view; skinned actors use IBL/SSR diffuse environment.";
            if (skinRTDiag.ComputePreDeformedCount > 0u) {
                viewCtx.Diagnostics().AddFallback(
                    "SKINNING_COMPUTE_ROUTE_FALLBACK: SkinningRoutePolicy::ComputePreDeformedVB is deferred to M16 RT/M23; executing VertexShader skinning.");
            }
            viewCtx.Diagnostics().SetSkinningRTDiagnostic(skinRTDiag);

            if (!base.CaptureActive && !base.PlanarActive && skinRTDiag.DeferredRTOmittedCount > 0u) {
                const uint64_t currentEpoch = base.DeviceEpoch;
                const uint64_t currentRev = view.SceneRevision;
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
        s.graph.EndRecording();
        if (!viewCtx.EndFrameAndSubmit()) {
            KITE_CORE_ERROR("View command finalization or submit failed");
            return false;
        }
        const auto frameCompletion = viewCtx.GetCompletion();
        if (m_GeometryArena) {
            m_GeometryArena->StampPendingStaging(frameCompletion);
            m_GeometryArena->ReclaimCompletedAllocations();
        }
        if (s.instanceSliceGuard.Stream && s.instanceSliceGuard.Slice.Valid) {
            s.instanceSliceGuard.Stream->CommitSlice(s.instanceSliceGuard.Slice, frameCompletion);
            s.instanceSliceGuard.Committed = true;
        }
        if (s.activeTransientScope) {
            s.activeTransientScope->MarkSubmitted(frameCompletion);
            s.transientGuard.Submitted = true;
        }
        m_LastStage1ReceiverNormal = vis.UseDecals ? vis.Stage1GeomNormalTex : nullptr;
        m_LastStage1ReceiverMask = vis.UseDecals ? vis.Stage1LayerMaskTex : nullptr;
        m_LastDecalDBufferBaseColor = vis.UseDecals ? vis.DecalDBufferBaseColorTex : nullptr;
        m_LastDecalDBufferNormal = vis.UseDecals ? vis.DecalDBufferNormalTex : nullptr;
        m_LastDecalDBufferRoughMetal = vis.UseDecals ? vis.DecalDBufferRoughMetalTex : nullptr;
        m_LastDecalCorrespondence = vis.DecalHashActiveThisFrame ? vis.DecalCorrespondenceTex : nullptr;
        m_LastPrevDecalCorrespondence = (vis.DecalHashActiveThisFrame && vis.PrevDecalCorrespondenceTex)
            ? vis.PrevDecalCorrespondenceTex : nullptr;
        if (vis.DecalHashActiveThisFrame && s.decalHist) {
            s.decalHist->PrevHadActiveDecals = vis.UseDecals;
            s.decalHist->HasPrevValid = true;
            s.decalHist->CurrSlot = (s.decalHist->CurrSlot & 1u) ^ 1u;
        }
        m_LastDecalDBufferLayout = RHIResourceLayout::ShaderResourceStorage;
        m_LastDecalDispatchWidth = vis.UseDecals ? base.Width : 0u;
        m_LastDecalDispatchHeight = vis.UseDecals ? base.Height : 0u;
        m_LastOpaqueSceneNormal = vis.UseSurfaceNormal ? m_OpaqueSceneNormal : nullptr;
        m_EnvironmentCoordinator->StampCompletion(frameCompletion);
        m_ForwardOpaquePass->MarkFrameSubmitted(frameCompletion);
        if (m_DecalBufferPass && (vis.UseDecals || vis.NeedDecalZeroClear)) {
            m_DecalBufferPass->StampCompletion(frameCompletion);
        }
        if (m_ComputeSkinningArena && m_ComputeSkinningArena->HasActiveDispatches()) {
            m_ComputeSkinningArena->MarkSlotSubmitted(frameCompletion);
            s.computeSkinGuard.Submitted = true;
        }
        if (m_RayTracingASManager && m_RayTracingASManager->HasActiveWork()) {
            m_RayTracingASManager->StampCompletion(frameCompletion);
        }
        if (m_RayTracedShadowPass && lt.UseRTShadows) {
            m_RayTracedShadowPass->StampCompletion(frameCompletion);
        }
        if (m_RayTracedReflectionPass && lt.UseRTReflections) {
            m_RayTracedReflectionPass->StampCompletion(frameCompletion);
        }
        if (m_RTDebugViewPass && settings.RTDebugView != RTDebugViewMode::None) {
            m_RTDebugViewPass->StampCompletion(frameCompletion);
        }
        if (sh.UseVSM && fs.ActiveVSMManager && m_VSMRenderPass) {
            fs.ActiveVSMManager->MarkSlotSubmitted(frameCompletion);
            m_VSMRenderPass->MarkSubmitted(frameCompletion);
            if (m_VSMClusterCull && m_VSMClusterCull->IsComputeReady()) {
                m_VSMClusterCull->MarkSubmitted(frameCompletion);
                if (m_VSMShadowRaster && m_VSMShadowRaster->IsRasterReady()) {
                    m_VSMShadowRaster->MarkSubmitted(frameCompletion);
                }
            }
        }
        if (m_VirtualGeometryStreamer && m_VirtualGeometryStreamer->IsValid() && fs.VGBindings.Active) {
            m_VirtualGeometryStreamer->StampFrameCompletion(frameCompletion);
        }
        if (m_VisibilityBufferScenePass) {
            if (vis.UseVisibilityBuffer) {
                m_VisibilityBufferScenePass->StampCompletion(frameCompletion);
                s.visSceneGuard.Stamped = true;
                m_LastReceiverSurfaceStats = m_VisibilityBufferScenePass->GetLastStats();
            } else {
                m_VisibilityBufferScenePass->ClearFrameInputs();
                s.visSceneGuard.Stamped = true;
                uint32_t skeletalDrawCount = 0u;
                for (const auto& item : fs.DrawList.OpaqueQueue) {
                    if (item.IsSkinned) ++skeletalDrawCount;
                }
                ReceiverSurfaceStats fwdStats{};
                fwdStats.Width = base.Width;
                fwdStats.Height = base.Height;
                fwdStats.FallbackForwardDrawCount = static_cast<uint32_t>(fs.DrawList.OpaqueQueue.size());
                fwdStats.SkeletalForwardDrawCount = skeletalDrawCount;
                fwdStats.MaterialGraphBindlessDrawCount = fs.BindlessGraphDrawCount;
                fwdStats.MaterialGraphFixedFallbackCount = fs.BindlessGraphFallbackCount;
                m_LastReceiverSurfaceStats = fwdStats;
            }
        }
        {
            // Baseline inactive VSM diagnostic (overwritten by VirtualShadowFeature::PublishDiagnostics when enabled)
            RenderVSMDiagnostic vsmDiag{};
            vsmDiag.EffectiveShadowRoute = ShadowRouteName(m_LastEffectiveViewRoute.ShadowRoute);
            vsmDiag.PhysicalPoolBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes;
            vsmDiag.PhysicalPoolBudgetBytes = static_cast<uint64_t>(settings.VSMPhysicalPoolBudgetMB) * 1024ull * 1024ull;
            viewCtx.Diagnostics().SetVSMDiagnostic(std::move(vsmDiag));
        }

        {
            RenderDDGIDiagnostic ddgiDiag{};
            ddgiDiag.Active = lt.UseDDGI && m_LastGIFrame.SamplingEnabled;
            ddgiDiag.CascadeCount = m_LastGIFrame.CascadeCount;
            ddgiDiag.ProbesPerCascade = m_LastGIFrame.ProbesPerCascade;
            ddgiDiag.TotalProbeCount = m_LastGIFrame.ProbeCount;
            ddgiDiag.UpdatedProbeCount = m_LastGIFrame.UpdatedProbeCount;
            ddgiDiag.PendingDirtyCount = m_LastGIFrame.PendingDirtyCount;
            ddgiDiag.ActiveProbeCount = m_LastGIFrame.ActiveProbeCount;
            ddgiDiag.RelocatedProbeCount = m_LastGIFrame.RelocatedProbeCount;
            ddgiDiag.InactiveProbeCount = m_LastGIFrame.InactiveProbeCount;
            ddgiDiag.AtlasBytes = m_LastGIFrame.AtlasBytes;
            ddgiDiag.ProbeRelocationEnabled = m_LastGIFrame.EnableProbeRelocation;
            ddgiDiag.ProbeClassificationEnabled = m_LastGIFrame.EnableProbeClassification;
            ddgiDiag.CoarseLODCaptureEnabled = m_LastGIFrame.UseCoarseLODCapture;
            ddgiDiag.RTRequestedFallbackActive =
                (m_LastGIFrame.RequestedBackend == DDGIBackendMode::RTDDGI &&
                 m_LastGIFrame.EffectiveBackend == DDGIBackendMode::RasterCapture);
            ddgiDiag.EffectiveBackend =
                (m_LastGIFrame.EffectiveBackend == DDGIBackendMode::RTDDGI) ? "RTDDGI" : "RasterCapture";
            ddgiDiag.Diagnostic = m_LastGIFrame.Diagnostic;
            viewCtx.Diagnostics().SetDDGIDiagnostic(std::move(ddgiDiag));
        }

        if (s.clusterCullGuard.Prepared && m_ClusterLightCuller) {
            m_ClusterLightCuller->StampCompletion(frameCompletion);
            s.clusterCullGuard.Stamped = true;
        }
        if (m_VFXSimulationPass) m_VFXSimulationPass->StampCompletion(frameCompletion);
        if (m_VFXParticleLightPass) m_VFXParticleLightPass->StampCompletion(frameCompletion);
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
        if (m_PhysicalAtmospherePass) m_PhysicalAtmospherePass->StampCompletion(frameCompletion);
        if (m_VolumetricCloudPass) m_VolumetricCloudPass->StampCompletion(frameCompletion);
        if (m_WaterSimulationPass) m_WaterSimulationPass->StampCompletion(frameCompletion);
        if (m_WaterCausticsPass) m_WaterCausticsPass->StampCompletion(frameCompletion);
        if (m_WaterReflectionPass) m_WaterReflectionPass->StampCompletion(frameCompletion);
        if (m_WaterRenderPass) m_WaterRenderPass->StampCompletion(frameCompletion);
        if (m_UnderwaterPass) m_UnderwaterPass->StampCompletion(frameCompletion);
        if (m_TerrainDeformationPass) m_TerrainDeformationPass->StampCompletion(frameCompletion);
        if (m_TerrainHeightfieldPass) m_TerrainHeightfieldPass->StampCompletion(frameCompletion);
        if (m_TerrainShadowPass) m_TerrainShadowPass->StampCompletion(frameCompletion);
        if (m_DDGIPass) m_DDGIPass->StampCompletion(frameCompletion);
        if (m_PostProcessPass) m_PostProcessPass->StampCompletion(frameCompletion);

        viewCtx.CommitFroxelHistory(s.nextFog);
        if (fs.DDGIPlanData.Active) {
            if (!fs.DDGIPlanData.ResetSeed && lt.DDGIStartMatGen != 0 && view.MaterialGeneration != lt.DDGIStartMatGen) {
                viewCtx.InvalidateDDGIHistory();
            } else {
                DDGIHistoryFrame committed{};
                committed.StateHash = fs.DDGIPlanData.StateHash;
                committed.NextProbeCursor = fs.DDGIPlanData.NextProbeCursor;
                committed.ProbeCount = fs.DDGIPlanData.ProbeCount;
                committed.ProbesPerCascade = fs.DDGIPlanData.ProbesPerCascade;
                committed.CascadeCount = fs.DDGIPlanData.CascadeCount;
                committed.UpdatedProbeCount = fs.DDGIPlanData.UpdateCount;
                committed.PendingDirtyCount = fs.DDGIPlanData.PendingDirtyCount;
                committed.NextCascadeCursor = fs.DDGIPlanData.NextCascadeCursor;
                for (uint32_t c = 0u; c < fs.DDGIPlanData.CascadeCount && c < 3u; ++c) {
                    committed.Cascades[c].OriginCell = fs.DDGIPlanData.ScrollStep.OriginCell[c];
                    committed.Cascades[c].ScrollOffset = fs.DDGIPlanData.ScrollStep.ScrollOffset[c];
                    committed.Cascades[c].RoundRobinCursor = fs.DDGIPlanData.NextCascadeCursors[c];
                    committed.Cascades[c].Initialized = true;
                }
                committed.Valid = true;
                viewCtx.CommitDDGIHistory(committed);
            }
        } else if (!inputs.giFrame.UpdateScheduled) {
            viewCtx.InvalidateDDGIHistory();
        }

        std::vector<std::pair<TemporalObjectKey, glm::mat4>> frameObjectTransforms;
        std::vector<std::pair<TemporalObjectKey, TemporalSkinHistory>> frameSkinStates;
        if (pp.UseTAA || pp.UseVelocity) {
            frameObjectTransforms.reserve(world.Meshes.size() + world.Skins.size());
            frameSkinStates.reserve(world.Skins.size());
            for (const auto& meshInst : world.Meshes) {
                const auto* meshRec = world.FindMeshRecord(meshInst);
                if (meshRec && meshRec->NativeView && meshRec->NativeView->IsValid()) {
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
                        skinHistory.ActiveMorphWeights = skinInst.ActiveMorphWeights;
                        frameSkinStates.emplace_back(objKey, std::move(skinHistory));
                    }
                }
            }
        }
        viewCtx.Temporal().Commit(inputs.viewProjZO, pp.UseTAA || pp.UseVelocity, inputs.unjitteredViewProjZO, world.ViewOriginD);
        viewCtx.CommitTemporalObjectTransforms(frameObjectTransforms, pp.UseTAA || pp.UseVelocity, std::move(frameSkinStates));
        viewCtx.CommitLODSelectionHistory();
        if (!base.CaptureActive && !base.PlanarActive) {
            if (pp.UseAutoExposure) {
                viewCtx.CommitExposureHistory({ true, true });
            } else {
                viewCtx.InvalidateExposureHistory();
            }
            if (pp.UseTAA && pp.HistoryDepth && pp.HistoryDepth->IsValid()) {
                VFXDepthHistoryFrame vfxDepthHist{};
                vfxDepthHist.Valid = true;
                vfxDepthHist.UsesTAAHistoryTarget = true;
                vfxDepthHist.UnjitteredViewProj = inputs.unjitteredViewProjZO;
                vfxDepthHist.Proj = view.Camera.GetProjectionMatrixZO();
                vfxDepthHist.CameraPosLocal = view.Camera.GetPosition();
                vfxDepthHist.ViewOriginD = world.ViewOriginD;
                vfxDepthHist.Width = base.Width;
                vfxDepthHist.Height = base.Height;
                viewCtx.CommitVFXDepthHistory(vfxDepthHist);
            } else if (fs.VFXDepthHistoryCopied && inputs.sceneDepthTexture && base.SampleCount == 1u) {
                VFXDepthHistoryFrame vfxDepthHist{};
                vfxDepthHist.Valid = true;
                vfxDepthHist.UsesTAAHistoryTarget = false;
                vfxDepthHist.UnjitteredViewProj = inputs.unjitteredViewProjZO;
                vfxDepthHist.Proj = view.Camera.GetProjectionMatrixZO();
                vfxDepthHist.CameraPosLocal = view.Camera.GetPosition();
                vfxDepthHist.ViewOriginD = world.ViewOriginD;
                vfxDepthHist.Width = base.Width;
                vfxDepthHist.Height = base.Height;
                viewCtx.CommitVFXDepthHistory(vfxDepthHist);
            } else {
                viewCtx.InvalidateVFXDepthHistory();
            }
        }
        m_ShadowPass->OnSubmitted(frameCompletion);
        m_LastDrawBatchStats = {
            fs.DrawList.Stats.TotalOpaqueCandidates,
            fs.DrawList.Stats.CulledOpaqueCount,
            fs.DrawList.Stats.TotalTransparentCandidates,
            fs.DrawList.Stats.CulledTransparentCount,
            fs.DrawList.Stats.OpaqueBatchCount,
            fs.DrawList.Stats.OpaqueInstancedDrawsSaved,
            fs.DrawListBuilder ? fs.DrawListBuilder->GetLastBindlessCustomSpace0Updates() : 0u,
            fs.DrawList.Stats.BindlessCustomBatchedDrawCalls,
            fs.DrawList.Stats.BindlessCustomCollapsedDraws,
            fs.DrawList.Stats.MeshCulling
        };
        if (m_VisibilityBufferScenePass)
            m_VisibilityBufferScenePass->PollInstanceTelemetry(base.ViewKey, m_LastDrawBatchStats.GPUInstances);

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
        // Baseline inactive RT diagnostic (overwritten by RayTracingFeature::PublishDiagnostics when enabled)
        {
            RenderRayTracingDiagnostic rtDiag{};
            const auto& rhiCaps = m_Device ? m_Device->GetCapabilities() : RHI::RHIDeviceCapabilities{};
            rtDiag.RayQuerySupported = rhiCaps.SupportsRayQuery;
            rtDiag.PipelineSupported = rhiCaps.SupportsRayTracingPipeline;
            rtDiag.OpacityMicromapSupported = rhiCaps.SupportsOpacityMicromap;
            rtDiag.HardwareTier = rhiCaps.RayTracingTier;
            rtDiag.FallbackActive = settings.ForceRayTracingRasterFallback ||
                (m_LastEffectiveViewRoute.RayTracingReason == "rt_forced_raster_fallback") ||
                settings.EnableRayTracing;
            rtDiag.EffectiveMode = RayTracingModeName(m_LastEffectiveViewRoute.RayTracingMode);
            rtDiag.Diagnostic = m_LastEffectiveViewRoute.RayTracingReason;
            if (m_RayTracingASManager) {
                rtDiag.CachedStaticBLASCount = static_cast<uint32_t>(m_RayTracingASManager->GetTelemetry().CachedStaticBLASCount);
            }
            viewCtx.Diagnostics().SetRayTracingDiagnostic(std::move(rtDiag));
        }

        m_FeatureRegistry.PublishAllDiagnostics(s.featureCtx);
        if (m_LastRenderSucceeded && !base.CaptureActive && !base.PlanarActive && view.Kind == RenderViewKind::Main) {
            RenderWorld pickSnapshot;
            pickSnapshot.Camera = world.Camera;
            pickSnapshot.ViewOriginD = world.ViewOriginD;
            pickSnapshot.HasViewOrigin = world.HasViewOrigin;
            pickSnapshot.Meshes = world.Meshes;
            pickSnapshot.MeshTable = world.MeshTable;
            pickSnapshot.MaterialTable = world.MaterialTable;
            pickSnapshot.SubmeshMaterialIndices = world.SubmeshMaterialIndices;
            pickSnapshot.Skins = world.Skins;
            pickSnapshot.EntityToStableUUID = world.EntityToStableUUID;
            pickSnapshot.SceneRevision = world.SceneRevision;
            pickSnapshot.ViewSceneRevision = world.ViewSceneRevision;
            pickSnapshot.SceneInstanceID = world.SceneInstanceID;
            pickSnapshot.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
            m_LastPresentedPickWorld = std::move(pickSnapshot);
            m_LastPresentedPickCamera = view.Camera;
            m_LastPresentedPickLODs = viewCtx.CaptureLODPickSnapshot();
            m_LastPresentedPickWidth = base.Width;
            m_LastPresentedPickHeight = base.Height;
            m_LastPresentedOutputWidth = view.OutputDisplayExtent().x;
            m_LastPresentedOutputHeight = view.OutputDisplayExtent().y;
            m_LastPresentedRenderScale = settings.RenderScale;
            m_LastPresentedPickDeviceEpoch = base.DeviceEpoch;
            m_HasLastPresentedPickWorld = true;
        }
        const double cmdRecMs = m_PassScheduler.GetLastTimings().RecordMs;
        if (!base.CaptureActive && !base.PlanarActive && view.Kind == RenderViewKind::Main) {
            auto& memReg = MemoryTelemetryRegistry::Get();
            const int64_t nowNs = std::chrono::steady_clock::now().time_since_epoch().count();
            const bool refreshVram = !m_HasCachedMainVRAMInfo ||
                m_CachedMainVRAMDeviceEpoch != base.DeviceEpoch ||
                (nowNs - m_CachedMainVRAMTimestampNs) >= 250000000ll;
            if (refreshVram) {
                m_CachedMainVRAMInfo = RHI::RHIMemoryManager::QueryVRAMInfo(RHI::RHIMemoryLocation::Device);
                m_CachedMainVRAMDeviceEpoch = base.DeviceEpoch;
                m_CachedMainVRAMTimestampNs = nowNs;
                m_HasCachedMainVRAMInfo = true;
            }
            const RHI::RHIVideoMemoryInfo vram = m_CachedMainVRAMInfo;
            const bool vramValid = vram.BudgetBytes > 0ull;
            memReg.SetVRAMInfo(vram.UsageBytes, vram.BudgetBytes, vramValid);
            const auto transientDiag = GetTransientDiagnostics();
            memReg.SetGauge(MemoryDomain::RHITransientUnaliased, transientDiag.NativeRequestedBytes);
            memReg.SetGauge(MemoryDomain::RHITransientAliased, transientDiag.AllocatedBackingBytes);
            if (m_GeometryArena) {
                memReg.SetGauge(MemoryDomain::UnifiedGeometryArena, m_GeometryArena->GetStats().CapacityBytes);
            }

            viewCtx.Diagnostics().SetMemoryTelemetry(
                vram.UsageBytes, vram.BudgetBytes, vramValid,
                transientDiag.NativeRequestedBytes, transientDiag.AllocatedBackingBytes);

            if (m_LastGPUTimingFrame.ProfilerFrameIndex != 0 ||
                m_LastGPUTimingFrame.Validity != DiagnosticValidity::Unknown) {
                viewCtx.Diagnostics().SetFrameGPUTime(
                    m_LastGPUTimingFrame.Milliseconds, m_LastGPUTimingFrame.Validity, m_LastGPUTimingFrame.ProfilerFrameIndex);
                for (const auto& gpuPass : m_LastGPUTimingFrame.Passes) {
                    viewCtx.Diagnostics().ApplyResolvedPassGPUTime(
                        gpuPass.Name, gpuPass.Milliseconds, gpuPass.Validity);
                }
            }

            const double totalViewCpuMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - s.viewCpuStart).count();
            viewCtx.Diagnostics().RecordFrameTimingHistory(
                totalViewCpuMs, m_LastGPUTimingFrame.Milliseconds, m_LastGPUTimingFrame.Validity);

            if (m_LastRenderSucceeded && m_ActiveGPUTimestampSlot != static_cast<size_t>(-1)) {
                auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
                slot.VRAMCommittedBytes = vram.UsageBytes;
                slot.VRAMBudgetBytes = vram.BudgetBytes;
                slot.TransientAliasingRatio = viewCtx.Diagnostics().GetFrame().TransientAliasingRatio;
                slot.TransientUnaliasedBytes = transientDiag.NativeRequestedBytes;
                slot.TransientAliasedBytes = transientDiag.AllocatedBackingBytes;
                slot.CommandRecordMs = cmdRecMs;
                slot.DeferredTileBinning = viewCtx.Diagnostics().GetFrame().DeferredTileBinningTelemetry;
                const uint32_t mqAsyncBatches = viewCtx.Frame().GetAsyncComputeBatchCount();
                slot.AsyncQueueOverlapRatio = (mqAsyncBatches > 0u && !slot.Passes.empty())
                    ? std::min(1.0, static_cast<double>(mqAsyncBatches) / static_cast<double>(slot.Passes.size()))
                    : 0.0;
                slot.Completion = m_LastCompletion;
                slot.Context = &viewCtx;
                slot.Pending = true;
            }
        } else if (m_LastRenderSucceeded && m_ActiveGPUTimestampSlot != static_cast<size_t>(-1)) {
            auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
            slot.CommandRecordMs = cmdRecMs;
            slot.DeferredTileBinning = viewCtx.Diagnostics().GetFrame().DeferredTileBinningTelemetry;
            slot.Completion = m_LastCompletion;
            slot.Context = &viewCtx;
            slot.Pending = true;
        }
        m_ActiveGPUTimestampSlot = static_cast<size_t>(-1);
        const auto cmdCounters = viewCtx.Frame().GetTotalCounters();
        viewCtx.Diagnostics().SetCounters(
            std::max(m_LastDrawCallCount, cmdCounters.DrawCalls),
            std::max(fs.DispatchCount, cmdCounters.Dispatches),
            cmdCounters.IndirectDrawCalls,
            cmdCounters.TrianglesSubmitted,
            cmdCounters.PrimitivesSubmitted,
            0ull);
        {
            RenderMultiQueueDiagnostic mqDiag{};
            mqDiag.AsyncComputeSupported = m_Device && m_Device->HasHardwareComputeQueue();
            mqDiag.AsyncCopySupported = m_Device && m_Device->HasHardwareCopyQueue();
            mqDiag.AsyncComputeBatchCount = viewCtx.Frame().GetAsyncComputeBatchCount();
            mqDiag.CrossQueueFenceWaits = viewCtx.Frame().GetCrossQueueFenceWaits();
            mqDiag.AsyncComputeUsed = (mqDiag.AsyncComputeBatchCount > 0u);
            mqDiag.AsyncCopySubmissionCount = (m_Device && m_Device->HasHardwareCopyQueue())
                ? static_cast<uint32_t>(m_Device->GetQueueSubmittedValue(RHI::RHIQueueType::AsyncCopy)) : 0u;
            const auto asyncPSO = RHI::RHIPipelineCache::Get().GetAsyncStats();
            mqDiag.AsyncPSOSubmitted = asyncPSO.Submitted;
            mqDiag.AsyncPSOCompleted = asyncPSO.Completed;
            mqDiag.AsyncPSOPending = asyncPSO.InFlight;
            mqDiag.InternalRenderWidth = view.InternalRenderExtent().x;
            mqDiag.InternalRenderHeight = view.InternalRenderExtent().y;
            mqDiag.OutputDisplayWidth = view.OutputDisplayExtent().x;
            mqDiag.OutputDisplayHeight = view.OutputDisplayExtent().y;
            mqDiag.RenderScale = settings.RenderScale;
            mqDiag.LastBreadcrumbSummary = m_Device ? m_Device->CaptureBreadcrumbReport().FormatSummary() : std::string{};
            viewCtx.Diagnostics().SetMultiQueueDiagnostic(std::move(mqDiag));
        }
        return m_LastRenderSucceeded;
    }

}
