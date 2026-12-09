#pragma once

#include <Kite/RHISceneRenderer.hpp>
#include "RHISceneRendererFrameState.hpp"
#include "Passes/CaptureCoordinator.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/PhysicalAtmospherePass.hpp"
#include "Passes/TerrainDeformationPass.hpp"
#include "Passes/TerrainHeightfieldPass.hpp"
#include "Passes/TerrainShadowPass.hpp"
#include "Passes/VolumetricCloudPass.hpp"
#include "Passes/SceneFrameState.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMShadowRaster.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include <Kite/ClusterLightCuller.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/LightingService.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/TemporalService.hpp>
#include <Kite/VirtualGeometryStreamer.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace Kite {

    // Borrowed inputs for synchronous pass execution. No pass callback may
    // outlive this call; GPU dependencies are retained by the command journal.
    struct RHISceneRenderer::FramePassInputs {
        const RenderWorld& world;
        const ReflectionFrame& reflectionFrame;
        PhysicsScene* physicsScene;
        nri::Texture* colorTarget;
        nri::Descriptor* colorRTV;
        bool useMSAA;
        bool useToneMap;
        bool useFXAA;
        uint8_t activeSampleCount;
        nri::Texture* sceneTargetTexture;
        nri::Descriptor* sceneTargetRTV;
        nri::Texture* sceneDepthTexture;
        nri::Descriptor* sceneDepthDSV;
        nri::Format sceneTargetFormat;
        nri::Pipeline* activePipeline;
        const glm::mat4& projZO;
        const glm::mat4& viewProjZO;
        const glm::mat4& unjitteredViewProjZO;
        const GIFrame& giFrame;
        RenderPassCapabilities capabilities;
        ViewClearMode clearMode;
        ViewPixelRect viewportPixelRect;
        bool requestRayTracing = false;
    };

    struct RHISceneRenderer::FrameRecordState {
        struct TransientBorrowGuard {
            RenderTransientBorrowScope* Scope = nullptr;
            bool Submitted = false;
            ~TransientBorrowGuard() {
                if (Scope && !Submitted) {
                    Scope->Abandon();
                }
            }
        };

        struct ComputeSkinScopeGuard {
            ComputeSkinningArena* Arena = nullptr;
            bool Submitted = false;
            ~ComputeSkinScopeGuard() {
                if (Arena && !Submitted) {
                    Arena->ClearPreparedFrame();
                }
            }
        };

        struct ClusterCullScopeGuard {
            ClusterLightCuller* Culler = nullptr;
            bool Prepared = false;
            bool Stamped = false;
            ~ClusterCullScopeGuard() {
                if (Culler && Prepared && !Stamped) {
                    Culler->StampCompletion({});
                }
            }
        };

        struct SchedulerScopeGuard {
            RenderPassScheduler* Scheduler = nullptr;
            ~SchedulerScopeGuard() {
                if (Scheduler) {
                    Scheduler->Clear();
                }
            }
        };

        struct InstanceSliceScopeGuard {
            GPUInstanceStream* Stream = nullptr;
            GPUInstanceStreamSlice Slice{};
            bool Committed = false;
            ~InstanceSliceScopeGuard() {
                if (Stream && Slice.Valid && !Committed) {
                    Stream->AbandonSlice(Slice, "frame_recording_aborted");
                }
            }
        };

        struct VisSceneScopeGuard {
            Passes::VisibilityBufferScenePass* Pass = nullptr;
            bool Stamped = false;
            ~VisSceneScopeGuard() {
                if (Pass && !Stamped) {
                    Pass->ClearFrameInputs();
                }
            }
        };

        struct DecalScopeGuard {
            Passes::DecalBufferPass* Pass = nullptr;
            ~DecalScopeGuard() {
                if (Pass) {
                    Pass->ClearFrameInputs();
                    Pass->ClearClearCorrespondenceTarget();
                }
            }
        };

        struct VSMScopeGuard {
            Passes::VSMRenderPass* Pass = nullptr;
            Passes::VSMClusterCull* CullPass = nullptr;
            Passes::VSMShadowRaster* RasterPass = nullptr;
            ~VSMScopeGuard() {
                if (Pass) Pass->ClearFrameInputs();
                if (CullPass) CullPass->ClearFrameInputs();
                if (RasterPass) RasterPass->ClearFrameInputs();
            }
        };

        struct TerrainScopeGuard {
            Passes::TerrainDeformationPass* DeformationPass = nullptr;
            Passes::TerrainHeightfieldPass* HeightfieldPass = nullptr;
            Passes::TerrainShadowPass* ShadowPass = nullptr;
            ~TerrainScopeGuard() {
                if (DeformationPass) DeformationPass->ClearFrameInputs();
                if (HeightfieldPass) HeightfieldPass->ClearFrameInputs();
                if (ShadowPass) ShadowPass->ClearFrameInputs();
            }
        };

        FrameRecordState(const FramePassInputs& inInputs,
                         ViewContext& inViewCtx,
                         std::shared_ptr<RHI::RHIViewTargets> inViewTargets,
                         RenderGraph& inGraph,
                         std::chrono::steady_clock::time_point inViewCpuStart,
                         TrackedTempArena* inBlackboardArena = nullptr)
            : inputs(inInputs),
              viewCtx(inViewCtx),
              viewTargets(std::move(inViewTargets)),
              graph(inGraph),
              viewCpuStart(inViewCpuStart),
              blackboard(inBlackboardArena),
              base(blackboard.Emplace<BlackboardBaseTargets>()),
              vis(blackboard.Emplace<BlackboardVisibility>()),
              shadow(blackboard.Emplace<BlackboardShadow>()),
              lighting(blackboard.Emplace<BlackboardLighting>()),
              post(blackboard.Emplace<BlackboardPostProcess>()),
              atmosphere(blackboard.Emplace<BlackboardAtmosphere>()),
              water(blackboard.Emplace<BlackboardWater>()),
              terrain(blackboard.Emplace<BlackboardTerrainClipmap>()),
              transient(blackboard.Emplace<BlackboardTransientPlan>()),
              scene(blackboard.Emplace<BlackboardSceneBindings>()) {}

        const FramePassInputs& inputs;
        ViewContext& viewCtx;
        std::shared_ptr<RHI::RHIViewTargets> viewTargets;
        RenderGraph& graph;
        std::chrono::steady_clock::time_point viewCpuStart;

        RenderFrameBlackboard blackboard;
        BlackboardBaseTargets& base;
        BlackboardVisibility& vis;
        BlackboardShadow& shadow;
        BlackboardLighting& lighting;
        BlackboardPostProcess& post;
        BlackboardAtmosphere& atmosphere;
        BlackboardWater& water;
        BlackboardTerrainClipmap& terrain;
        BlackboardTransientPlan& transient;
        BlackboardSceneBindings& scene;

        // Non-POD / complex frame-working state (outside trivially-destructible domain blocks)
        std::vector<uint32_t> activeDecalIndices;
        DecalOverflowTelemetry decalTelemetry{};
        RenderBackendPolicy backendPolicy{};
        EffectiveViewRouteDecision earlyRoute{};
        LightingFrame lightingFrame{};
        FroxelFogContract::FroxelMediaState froxelMedia{};
        ViewDecalCorrespondenceHistory* decalHist = nullptr;
        RenderTransientBorrowScope* activeTransientScope = nullptr;
        TemporalHistorySelection temporalSelection{};
        FroxelHistoryFrame nextFog{};
        RHIVolumetricFogConstants activeFogConstants{};
        Passes::SceneFrameState fs{};
        GPUInstanceStreamSlice instanceSlice{};
        RenderDecalDiagnostic decalDiag{};
        Passes::VisibilityBufferSceneBinding visBinding{};
        RenderFeatureContext featureCtx{};
        RenderPassContext passContext{};

        // RAII scope guards in exact original declaration order
        TransientBorrowGuard transientGuard{};
        ComputeSkinScopeGuard computeSkinGuard{};
        ClusterCullScopeGuard clusterCullGuard{};
        SchedulerScopeGuard schedulerScope{};
        InstanceSliceScopeGuard instanceSliceGuard{};
        VisSceneScopeGuard visSceneGuard{};
        DecalScopeGuard decalScopeGuard{};
        VSMScopeGuard vsmScopeGuard{};
        TerrainScopeGuard terrainScopeGuard{};
    };

}
