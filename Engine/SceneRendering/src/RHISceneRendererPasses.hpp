#pragma once

#include <Kite/RHISceneRenderer.hpp>
#include "RHISceneRendererFrameState.hpp"
#include "Passes/CaptureCoordinator.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/FroxelFogPass.hpp"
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
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/TemporalService.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <array>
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
        struct ColorSlot {
            RHI::RHITexture* Tex = nullptr;
            RenderGraph::Resource Res = UINT32_MAX;
            nri::Texture* Native = nullptr;
            nri::Descriptor* RTV = nullptr;
        };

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
              blackboard(inBlackboardArena) {}

        const FramePassInputs& inputs;
        ViewContext& viewCtx;
        std::shared_ptr<RHI::RHIViewTargets> viewTargets;
        RenderGraph& graph;
        std::chrono::steady_clock::time_point viewCpuStart;

        // Phase 1: Route & feature policy state
        bool preserveColor = false;
        bool preserveDepth = false;
        bool clearDepthSubRect = false;
        RenderGraph::Resource sceneColor = UINT32_MAX;
        RenderGraph::Resource sceneDepth = UINT32_MAX;
        RenderGraph::Resource output = UINT32_MAX;
        bool captureActive = false;
        bool planarActive = false;
        bool reverseWinding = false;
        bool captureLinearHdr = false;
        bool allowCaptureTransparent = false;
        bool allowCaptureParticlesAndOverlays = false;
        RenderGraph::Resource captureOriented = UINT32_MAX;
        RenderGraph::Resource captureCubemap = UINT32_MAX;
        RenderGraph::Resource sceneNormal = UINT32_MAX;
        RenderGraph::Resource hdr = UINT32_MAX;
        bool useTransientIntermediates = false;
        RHI::RHITexture* sceneDepthWrapper = nullptr;
        bool sceneDepthHasSRV = false;
        bool copyRefraction = false;
        bool copyVFXDepth = false;
        std::vector<uint32_t> activeDecalIndices;
        DecalOverflowTelemetry decalTelemetry{};
        bool explicitVisRequested = false;
        bool earlyHasNaniteDeformOptIn = false;
        uint32_t activeBindlessTier = 0u;
        RenderBackendPolicy backendPolicy{};
        bool hasIsolatedVSMState = false;
        EffectiveViewRouteDecision earlyRoute{};
        bool useDecals = false;
        bool useGTAO = false;
        uint32_t hiZLevelCount = 0u;
        bool useSSR = false;
        bool useHiZVisual = false;
        bool needHiZ = false;
        uint32_t visLevel = 0u;
        RHI::RHITexture* planarColorTex = nullptr;
        bool usePlanarResolve = false;
        bool useSSS = false;
        bool geometrySurfaceReady = false;
        bool useSurfaceNormalPrepass = false;
        bool usePostOpaqueSurfaceNormal = false;
        bool useSurfaceNormal = false;
        bool useReflectionMRTAtSetup = false;
        const char* normalPassName = "SurfaceNormal";
        bool useBloom = false;
        bool useAutoExposure = false;
        bool resetAutoExposure = false;
        LightingFrame lightingFrame{};
        FroxelFogContract::FroxelMediaState froxelMedia{};
        RHI::RHITexture* froxelScatteringTex = nullptr;
        RHI::RHITexture* froxelIntegratedTex = nullptr;
        bool injectFogShadows = false;
        bool useFog = false;
        RHI::RHITexture* history0 = nullptr;
        RHI::RHITexture* history1 = nullptr;
        RHI::RHITexture* historyDepth = nullptr;
        bool useTAA = false;
        bool postOpaqueNeedsOwnDepth = false;
        uint32_t preTransparentSwaps = 0u;
        bool needsTransientOpaqueDepth = false;
        bool needsTransientOpaqueColor = false;
        bool needsTransientFXAA = false;
        std::array<RHI::RHITexture*, 4> ssrColorTargets{};
        std::array<RHI::RHITexture*, 6> bloomTargets{};
        bool isSubCaptureView = false;
        uint64_t viewKey = 0ull;
        uint64_t curEpoch = 0ull;
        ViewDecalCorrespondenceHistory* decalHist = nullptr;
        bool needDecalZeroClear = false;
        bool decalHashActiveThisFrame = false;
        RHI::RHITexture* stage1GeomNormalTex = nullptr;
        RHI::RHITexture* stage1LayerMaskTex = nullptr;
        RHI::RHITexture* decalDBufferBaseColorTex = nullptr;
        RHI::RHITexture* decalDBufferNormalTex = nullptr;
        RHI::RHITexture* decalDBufferRoughMetalTex = nullptr;
        RHI::RHITexture* decalCorrespondenceTex = nullptr;
        RHI::RHITexture* prevDecalCorrespondenceTex = nullptr;
        bool wantVisBufferGBuffer = false;
        bool wantVisBufferSW = false;
        bool swUsesBufferFallback = false;
        std::array<RHI::RHITexture*, 4> visGBufferTex{};
        RHI::RHITexture* visBuffer64ImageTex = nullptr;
        RHI::RHIBuffer* visBuffer64Buf = nullptr;

        // Phase 2: Transient intermediates state
        RenderTransientBorrowScope* activeTransientScope = nullptr;

        // Phase 3: Graph imports, ping-pong slots, SceneFrameState & skinning
        RenderGraph::Resource stage1GeomNormalRes = UINT32_MAX;
        RenderGraph::Resource stage1LayerMaskRes = UINT32_MAX;
        RenderGraph::Resource decalDBufferBaseColorRes = UINT32_MAX;
        RenderGraph::Resource decalDBufferNormalRes = UINT32_MAX;
        RenderGraph::Resource decalDBufferRoughMetalRes = UINT32_MAX;
        RenderGraph::Resource decalCorrespondenceRes = UINT32_MAX;
        RenderGraph::Resource prevDecalCorrespondenceRes = UINT32_MAX;
        RenderGraph::Resource fxaa = UINT32_MAX;
        RenderGraph::Resource baseSceneColorRes = UINT32_MAX;
        nri::Texture* baseSceneTargetTexture = nullptr;
        nri::Descriptor* baseSceneTargetRTV = nullptr;
        RenderGraph::Resource opaqueColor = UINT32_MAX;
        RenderGraph::Resource opaqueDepth = UINT32_MAX;
        RenderGraph::Resource gtaoDepth = UINT32_MAX;
        RenderGraph::Resource gtaoStorage = UINT32_MAX;
        RenderGraph::Resource gtaoResolvedStorage = UINT32_MAX;
        RenderGraph::Resource ssrStorage = UINT32_MAX;
        RenderGraph::Resource reflectionEnvironment = UINT32_MAX;
        RenderGraph::Resource reflectionResponse = UINT32_MAX;
        RenderGraph::Resource sssDiffuseRes = UINT32_MAX;
        RenderGraph::Resource sssControlRes = UINT32_MAX;
        RenderGraph::Resource sssCrispRes = UINT32_MAX;
        RenderGraph::Resource sssTempRes = UINT32_MAX;
        RenderGraph::Resource planarColorResource = UINT32_MAX;
        std::vector<RenderGraph::Resource> ssrColorResources;
        std::vector<RenderGraph::Resource> hizResources;
        std::array<RenderGraph::Resource, 6> bloomResources{};
        RHI::RHITexture* ddgiIrradTex = nullptr;
        RHI::RHITexture* ddgiDistTex = nullptr;
        bool useDDGI = false;
        uint64_t ddgiStartMatGen = 0ull;
        uint64_t ddgiHash = 0ull;
        bool ddgiResetSeed = false;
        RenderGraph::Resource ddgiCaptureColorRes = UINT32_MAX;
        RenderGraph::Resource ddgiCaptureDepthRes = UINT32_MAX;
        RenderGraph::Resource ddgiOutput = UINT32_MAX;
        RenderGraph::Resource ddgiDistanceOutput = UINT32_MAX;
        RHI::RHITexture* velocityTex = nullptr;
        RHI::RHITexture* motionPreviousDepth = nullptr;
        bool useVelocity = false;
        RenderGraph::Resource velocityTarget = UINT32_MAX;
        RenderGraph::Resource motionDepth = UINT32_MAX;
        RHI::RHITexture* reactiveTex = nullptr;
        bool useReactive = false;
        RenderGraph::Resource reactiveTarget = UINT32_MAX;
        TemporalHistorySelection temporalSelection{};
        RHI::RHITexture* historyRead = nullptr;
        RHI::RHITexture* historyWrite = nullptr;
        RenderGraph::Resource taaHistoryRead = UINT32_MAX;
        RenderGraph::Resource taaHistoryWrite = UINT32_MAX;
        RenderGraph::Resource taaHistoryDepth = UINT32_MAX;
        FroxelHistoryFrame nextFog{};
        RHI::RHITexture* fogHistoryRead = nullptr;
        RHI::RHITexture* fogHistoryWrite = nullptr;
        RenderGraph::Resource fogHistoryInput = UINT32_MAX;
        RenderGraph::Resource fogHistoryOutput = UINT32_MAX;
        RenderGraph::Resource fogScattering = UINT32_MAX;
        RenderGraph::Resource fogIntegrated = UINT32_MAX;
        RenderGraph::Resource fogResolved = UINT32_MAX;
        RHIVolumetricFogConstants activeFogConstants{};
        ColorSlot forwardOutSlot{};
        ColorSlot sssInSlot{};
        ColorSlot sssOutSlot{};
        bool sssNeedsColorCopy = false;
        bool sssNeedsDepthCopy = false;
        RHI::RHITexture* sssDepthTex = nullptr;
        RenderGraph::Resource sssDepthRes = UINT32_MAX;
        ColorSlot ssrInSlot{};
        ColorSlot ssrOutSlot{};
        bool ssrNeedsColorCopy = false;
        bool ssrNeedsDepthCopy = false;
        RHI::RHITexture* ssrDepthTex = nullptr;
        RenderGraph::Resource ssrDepthRes = UINT32_MAX;
        ColorSlot planarInSlot{};
        ColorSlot planarOutSlot{};
        bool planarNeedsColorCopy = false;
        bool planarNeedsDepthCopy = false;
        RHI::RHITexture* planarDepthTex = nullptr;
        RenderGraph::Resource planarDepthRes = UINT32_MAX;
        ColorSlot fogInSlot{};
        ColorSlot fogOutSlot{};
        bool fogNeedsColorCopy = false;
        bool fogNeedsDepthCopy = false;
        RHI::RHITexture* fogDepthTex = nullptr;
        RenderGraph::Resource fogDepthRes = UINT32_MAX;
        bool refractionNeedsDepthCopy = false;
        bool hasVFXPre = false;
        bool hasVFXPost = false;
        RHI::RHITexture* vfxPreDepthTex = nullptr;
        RenderGraph::Resource vfxPreDepthRes = UINT32_MAX;
        bool vfxPreCopyDepth = false;
        RHI::RHITexture* vfxPostDepthTex = nullptr;
        RenderGraph::Resource vfxPostDepthRes = UINT32_MAX;
        bool vfxPostCopyDepth = false;
        RHI::RHITexture* aeInputTex = nullptr;
        RenderGraph::Resource aeInputRes = UINT32_MAX;
        bool aeNeedsCopy = false;
        RHI::RHITexture* bloomInputTex = nullptr;
        RenderGraph::Resource bloomInputRes = UINT32_MAX;
        RHI::RHITexture* bloomOutputTex = nullptr;
        RenderGraph::Resource bloomOutputRes = UINT32_MAX;
        bool bloomNeedsCopy = false;
        bool taaNeedsSourceCopy = false;
        bool taaNeedsDepthCopy = false;
        bool taaCopyColorToScene = false;
        RHI::RHITexture* taaInputTex = nullptr;
        RenderGraph::Resource taaInputRes = UINT32_MAX;
        RHI::RHITexture* taaDepthTex = nullptr;
        RenderGraph::Resource taaDepthRes = UINT32_MAX;
        RHI::RHITexture* toneMapInputTex = nullptr;
        RenderGraph::Resource toneMapInputRes = UINT32_MAX;
        Passes::SceneFrameState fs{};
        bool useClusteredLighting = false;
        GPUInstanceStreamSlice instanceSlice{};
        bool worldHasAdmittedMeshlets = false;

        // Phase 4: Pass bindings & feature scheduling state
        VirtualShadowMapManager* activeVSMManager = nullptr;
        bool useVSM = false;
        bool vsmExhaustionFallback = false;
        bool useForwardDepthPrepass = false;
        RenderDecalDiagnostic decalDiag{};
        bool useVisibilityBuffer = false;
        Passes::VisibilityBufferSceneBinding visBinding{};
        RenderGraph::Resource visReceiverNormalRes = UINT32_MAX;
        const RHI::RHITexture* visReceiverNormalTex = nullptr;
        RenderGraph::Resource visReceiverMotionRes = UINT32_MAX;
        const RHI::RHITexture* visReceiverMotionTex = nullptr;
        RenderFrameBlackboard blackboard;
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
    };

}
