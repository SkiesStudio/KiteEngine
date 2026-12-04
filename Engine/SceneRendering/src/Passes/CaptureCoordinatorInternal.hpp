#pragma once

#include "CaptureCoordinator.hpp"
#include "EnvironmentCoordinator.hpp"
#include "ForwardOpaquePass.hpp"
#include "PassShaderUtils.hpp"
#include "PlanarReflectionPass.hpp"
#include "ReflectionCapturePass.hpp"
#include "SceneDrawListBuilder.hpp"
#include "SkyboxAndResolvePass.hpp"
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace Kite::Passes {
    using namespace Kite::RHI;

    struct CaptureCoordinator::PendingCaptureJob {
        std::string ProbeKey;
        RenderReflectionProbe Probe{};
        ReflectionCaptureDomainStamps DomainStamps{};
        uint64_t StructuralSceneRevision = 0;
        uint64_t StaticGeometryStamp = 0;
        ReflectionCaptureContract::ReflectionCapturePolicy Policy{};
        SceneRenderSettings CaptureSettings{};
        RenderWorld FilteredWorld;
        uint32_t PrefilterMips = 1;
        uint64_t EstimatedCacheBytes = 0;
        uint32_t CompletedFaces = 0;
        ReflectionProbeStorageMode RequestedStorageMode = ReflectionProbeStorageMode::Cubemap;
        std::shared_ptr<RHI::RHITexture> CandidateRawCubemap;
        bool ManualTrigger = false;
    };

    struct CaptureCoordinator::CachedWorldMeshStamps {
        bool Valid = false;
        uint64_t SceneInstanceID = 0;
        uint64_t SceneLifetimeEpoch = 0;
        uint64_t SceneRevision = 0;
        std::optional<uint64_t> ViewSceneRevision;
        uint64_t DeviceEpoch = 0;
        uint64_t SourceGeneration = 0;
        uint64_t ExcludeEntityID = 0;
        UUID ExcludeUUID = 0;
        size_t MeshCount = 0;
        size_t SkinCount = 0;
        size_t DecalCount = 0;
        uint64_t FastDigest = 0;
        std::vector<const RHI::RHIMaterial*> MaterialPtrs;
        std::vector<std::pair<std::string, FileSystem::FileStatResult>> AssetFileStats;
        std::vector<std::pair<CustomProgramKey, std::string>> CustomFingerprints;
        uint64_t GeometryStamp = 0;
        uint64_t MaterialStamp = 0;
        uint64_t WorldAssetStamp = 0;
    };

    struct CaptureCoordinator::CaptureMaterialSummary {
        uint64_t Generation = 0;
        std::vector<std::string> TexturePaths;
    };

    struct CaptureCoordinator::CaptureFrameMemo {
        std::unordered_map<std::string, uint64_t> PathFileTimeHashes;
        std::unordered_map<const RHI::RHIMaterial*, CaptureMaterialSummary> AuthoredMaterialCache;
        std::unordered_map<CustomProgramKey, std::string, CustomProgramKeyHash> CustomFingerprints;
    };

    struct CaptureCoordinator::DynamicCaptureViewCache {
        std::unordered_map<std::string, std::shared_ptr<DynamicReflectionProbeGeneration>> Captures;
        std::unordered_map<std::string, std::unique_ptr<PendingCaptureJob>> Pending;
        std::unordered_map<std::string, DynamicReflectionProbeStatus> Statuses;
        std::unordered_map<std::string, bool> ManualRequests;
        std::unordered_map<std::string, std::string> Invalidations;
        std::unordered_map<std::string, uint64_t> FailedRevisions;
        mutable CachedWorldMeshStamps WorldMeshStampCache;
        uint64_t EvictionCount = 0;
        uint64_t BudgetBytes = 64ull * 1024ull * 1024ull;
        uint64_t SceneInstanceID = 0;
        uint64_t SceneLifetimeEpoch = 0;
        uint32_t LastScheduledProbes = 0;
        uint32_t LastScheduledFaces = 0;
        DynamicReflectionCaptureResult LastResult;
    };

    struct CaptureCoordinator::PublishedPlanarEntry {
        std::string ReflectorKey;
        uint64_t EntityID = 0;
        UUID StableUUID = 0;
        uint64_t GenerationID = 0;
        uint64_t SceneInstanceID = 0;
        uint64_t SceneLifetimeEpoch = 0;
        uint64_t DeviceEpoch = 0;
        RHI::RHIResourceHandle PublishedColorHandle{};
        uint32_t TargetWidth = 0;
        uint32_t TargetHeight = 0;
        PlanarReflectionDomainStamps DomainStamps{};
        RenderPlanarReflector Reflector{};
        PerspectiveCamera MirroredCamera;
        glm::mat4 ReflectedViewProj{ 1.0f };
        bool ObliqueClippingApplied = false;
        bool ReverseWindingApplied = false;
    };

    struct CaptureCoordinator::PlanarCaptureViewCache {
        std::unordered_map<std::string, PublishedPlanarEntry> Published;
        std::unordered_map<std::string, PlanarReflectionCaptureStatus> Statuses;
        std::unordered_map<std::string, bool> ManualRequests;
        std::unordered_map<std::string, std::string> Invalidations;
        std::unordered_map<std::string, uint64_t> FailedRevisions;
        mutable CachedWorldMeshStamps WorldMeshStampCache;
        uint64_t SceneInstanceID = 0;
        uint64_t SceneLifetimeEpoch = 0;
        PlanarReflectionCacheStats Stats{};
        ActivePlanarResolveState Resolve{};
        PlanarReflectionCaptureResult LastResult;
    };

    struct CaptureCoordinator::CaptureViewStateGuard {
        CaptureCoordinator& Owner;
        PlanarCaptureSessionState SavedPlanarSession;
        EnvironmentCoordinator::CaptureStateSnapshot SavedEnvironmentState;
        nri::Format SavedColorFormat{};
        nri::Format SavedDepthFormat{};
        uint8_t SavedMSAASamples = 1;
        std::weak_ptr<RHI::RHIViewTargets> SavedActiveViewTargets;
        RHI::RHITexture* SavedMSAAColor = nullptr;
        RHI::RHITexture* SavedMSAADepth = nullptr;
        RHI::RHITexture* SavedHDR = nullptr;
        RHI::RHITexture* SavedFXAA = nullptr;
        RHI::RHITexture* SavedOpaqueColor = nullptr;
        RHI::RHITexture* SavedOpaqueDepth = nullptr;
        RHI::RHITexture* SavedParticleDepth = nullptr;
        RHI::RHITexture* SavedOpaqueNormal = nullptr;
        RHI::RHITexture* SavedScreenStorage = nullptr;
        const RHI::RHITexture* SavedStage1ReceiverNormal = nullptr;
        const RHI::RHITexture* SavedStage1ReceiverMask = nullptr;
        const RHI::RHITexture* SavedDecalDBufferBaseColor = nullptr;
        const RHI::RHITexture* SavedDecalDBufferNormal = nullptr;
        const RHI::RHITexture* SavedDecalDBufferRoughMetal = nullptr;
        const RHI::RHITexture* SavedDecalCorrespondence = nullptr;
        const RHI::RHITexture* SavedPrevDecalCorrespondence = nullptr;
        RHI::RHIResourceLayout SavedDecalDBufferLayout = RHI::RHIResourceLayout::ShaderResourceStorage;
        uint32_t SavedDecalDispatchWidth = 0u;
        uint32_t SavedDecalDispatchHeight = 0u;
        EffectiveViewRouteDecision SavedEffectiveViewRoute{};
        LightingFrame SavedLightingFrame{};
        ReflectionFrame SavedReflectionFrame{};
        GIFrame SavedGIFrame{};
        std::unordered_map<uint32_t, std::string> SavedMaterialDiagnostics;
        std::unordered_map<uint32_t, MaterialFeedbackRecord> SavedMaterialFeedback;
        uint32_t SavedDrawCalls = 0;
        uint32_t SavedEntityCount = 0;
        uint64_t SavedStreamedBytes = 0;
        bool SavedRenderSucceeded = false;
        RHICompletionToken SavedCompletion{};

        explicit CaptureViewStateGuard(CaptureCoordinator& owner)
            : Owner(owner),
              SavedPlanarSession(owner.m_PlanarSession),
              SavedEnvironmentState(owner.m_Env ? owner.m_Env->SnapshotCaptureState() : EnvironmentCoordinator::CaptureStateSnapshot{}),
              SavedColorFormat(owner.m_HostRefs.CurrentColorFormat ? *owner.m_HostRefs.CurrentColorFormat : nri::Format::RGBA8_UNORM),
              SavedDepthFormat(owner.m_HostRefs.CurrentDepthFormat ? *owner.m_HostRefs.CurrentDepthFormat : nri::Format::D32_SFLOAT),
              SavedMSAASamples(owner.m_HostRefs.CurrentMSAASamples ? *owner.m_HostRefs.CurrentMSAASamples : 1),
              SavedActiveViewTargets(owner.m_HostRefs.ActiveViewTargets ? *owner.m_HostRefs.ActiveViewTargets : std::weak_ptr<RHIViewTargets>{}),
              SavedMSAAColor(owner.m_HostRefs.MSAAColorTarget ? *owner.m_HostRefs.MSAAColorTarget : nullptr),
              SavedMSAADepth(owner.m_HostRefs.MSAADepthTarget ? *owner.m_HostRefs.MSAADepthTarget : nullptr),
              SavedHDR(owner.m_HostRefs.IntermediateHDRTarget ? *owner.m_HostRefs.IntermediateHDRTarget : nullptr),
              SavedFXAA(owner.m_HostRefs.IntermediateFXAATarget ? *owner.m_HostRefs.IntermediateFXAATarget : nullptr),
              SavedOpaqueColor(owner.m_HostRefs.OpaqueSceneColor ? *owner.m_HostRefs.OpaqueSceneColor : nullptr),
              SavedOpaqueDepth(owner.m_HostRefs.OpaqueSceneDepth ? *owner.m_HostRefs.OpaqueSceneDepth : nullptr),
              SavedParticleDepth(owner.m_HostRefs.ParticleSceneDepth ? *owner.m_HostRefs.ParticleSceneDepth : nullptr),
              SavedOpaqueNormal(owner.m_HostRefs.OpaqueSceneNormal ? *owner.m_HostRefs.OpaqueSceneNormal : nullptr),
              SavedScreenStorage(owner.m_HostRefs.ScreenStorageTarget ? *owner.m_HostRefs.ScreenStorageTarget : nullptr),
              SavedStage1ReceiverNormal(owner.m_HostRefs.LastStage1ReceiverNormal ? *owner.m_HostRefs.LastStage1ReceiverNormal : nullptr),
              SavedStage1ReceiverMask(owner.m_HostRefs.LastStage1ReceiverMask ? *owner.m_HostRefs.LastStage1ReceiverMask : nullptr),
              SavedDecalDBufferBaseColor(owner.m_HostRefs.LastDecalDBufferBaseColor ? *owner.m_HostRefs.LastDecalDBufferBaseColor : nullptr),
              SavedDecalDBufferNormal(owner.m_HostRefs.LastDecalDBufferNormal ? *owner.m_HostRefs.LastDecalDBufferNormal : nullptr),
              SavedDecalDBufferRoughMetal(owner.m_HostRefs.LastDecalDBufferRoughMetal ? *owner.m_HostRefs.LastDecalDBufferRoughMetal : nullptr),
              SavedDecalCorrespondence(owner.m_HostRefs.LastDecalCorrespondence ? *owner.m_HostRefs.LastDecalCorrespondence : nullptr),
              SavedPrevDecalCorrespondence(owner.m_HostRefs.LastPrevDecalCorrespondence ? *owner.m_HostRefs.LastPrevDecalCorrespondence : nullptr),
              SavedDecalDBufferLayout(owner.m_HostRefs.LastDecalDBufferLayout ? *owner.m_HostRefs.LastDecalDBufferLayout : RHI::RHIResourceLayout::ShaderResourceStorage),
              SavedDecalDispatchWidth(owner.m_HostRefs.LastDecalDispatchWidth ? *owner.m_HostRefs.LastDecalDispatchWidth : 0u),
              SavedDecalDispatchHeight(owner.m_HostRefs.LastDecalDispatchHeight ? *owner.m_HostRefs.LastDecalDispatchHeight : 0u),
              SavedEffectiveViewRoute(owner.m_HostRefs.LastEffectiveViewRoute ? *owner.m_HostRefs.LastEffectiveViewRoute : EffectiveViewRouteDecision{}),
              SavedLightingFrame(owner.m_HostRefs.LastLightingFrame ? *owner.m_HostRefs.LastLightingFrame : LightingFrame{}),
              SavedReflectionFrame(owner.m_HostRefs.LastReflectionFrame ? *owner.m_HostRefs.LastReflectionFrame : ReflectionFrame{}),
              SavedGIFrame(owner.m_HostRefs.LastGIFrame ? *owner.m_HostRefs.LastGIFrame : GIFrame{}),
              SavedMaterialDiagnostics(owner.m_DrawListBuilder ? owner.m_DrawListBuilder->GetMaterialDiagnostics() : std::unordered_map<uint32_t, std::string>{}),
              SavedMaterialFeedback(owner.m_DrawListBuilder ? owner.m_DrawListBuilder->GetMaterialFeedback() : std::unordered_map<uint32_t, MaterialFeedbackRecord>{}),
              SavedDrawCalls(owner.m_HostRefs.LastDrawCallCount ? *owner.m_HostRefs.LastDrawCallCount : 0u),
              SavedEntityCount(owner.m_HostRefs.LastRenderedEntityCount ? *owner.m_HostRefs.LastRenderedEntityCount : 0u),
              SavedStreamedBytes(owner.m_HostRefs.LastStreamedTransformBytes ? *owner.m_HostRefs.LastStreamedTransformBytes : 0ull),
              SavedRenderSucceeded(owner.m_HostRefs.LastRenderSucceeded ? *owner.m_HostRefs.LastRenderSucceeded : false),
              SavedCompletion(owner.m_HostRefs.LastCompletion ? *owner.m_HostRefs.LastCompletion : RHICompletionToken{}) {}

        ~CaptureViewStateGuard() {
            Owner.m_CaptureSession = {};
            Owner.m_PlanarSession = SavedPlanarSession;
            if (Owner.m_Env) {
                Owner.m_Env->RestoreCaptureState(std::move(SavedEnvironmentState));
            }
            if (Owner.m_HostRefs.CurrentColorFormat) *Owner.m_HostRefs.CurrentColorFormat = SavedColorFormat;
            if (Owner.m_HostRefs.CurrentDepthFormat) *Owner.m_HostRefs.CurrentDepthFormat = SavedDepthFormat;
            if (Owner.m_HostRefs.CurrentMSAASamples) *Owner.m_HostRefs.CurrentMSAASamples = SavedMSAASamples;
            if (Owner.m_HostRefs.ActiveViewTargets) *Owner.m_HostRefs.ActiveViewTargets = SavedActiveViewTargets;
            if (Owner.m_HostRefs.MSAAColorTarget) *Owner.m_HostRefs.MSAAColorTarget = SavedMSAAColor;
            if (Owner.m_HostRefs.MSAADepthTarget) *Owner.m_HostRefs.MSAADepthTarget = SavedMSAADepth;
            if (Owner.m_HostRefs.IntermediateHDRTarget) *Owner.m_HostRefs.IntermediateHDRTarget = SavedHDR;
            if (Owner.m_HostRefs.IntermediateFXAATarget) *Owner.m_HostRefs.IntermediateFXAATarget = SavedFXAA;
            if (Owner.m_HostRefs.OpaqueSceneColor) *Owner.m_HostRefs.OpaqueSceneColor = SavedOpaqueColor;
            if (Owner.m_HostRefs.OpaqueSceneDepth) *Owner.m_HostRefs.OpaqueSceneDepth = SavedOpaqueDepth;
            if (Owner.m_HostRefs.ParticleSceneDepth) *Owner.m_HostRefs.ParticleSceneDepth = SavedParticleDepth;
            if (Owner.m_HostRefs.OpaqueSceneNormal) *Owner.m_HostRefs.OpaqueSceneNormal = SavedOpaqueNormal;
            if (Owner.m_HostRefs.ScreenStorageTarget) *Owner.m_HostRefs.ScreenStorageTarget = SavedScreenStorage;
            if (Owner.m_HostRefs.LastStage1ReceiverNormal) *Owner.m_HostRefs.LastStage1ReceiverNormal = SavedStage1ReceiverNormal;
            if (Owner.m_HostRefs.LastStage1ReceiverMask) *Owner.m_HostRefs.LastStage1ReceiverMask = SavedStage1ReceiverMask;
            if (Owner.m_HostRefs.LastDecalDBufferBaseColor) *Owner.m_HostRefs.LastDecalDBufferBaseColor = SavedDecalDBufferBaseColor;
            if (Owner.m_HostRefs.LastDecalDBufferNormal) *Owner.m_HostRefs.LastDecalDBufferNormal = SavedDecalDBufferNormal;
            if (Owner.m_HostRefs.LastDecalDBufferRoughMetal) *Owner.m_HostRefs.LastDecalDBufferRoughMetal = SavedDecalDBufferRoughMetal;
            if (Owner.m_HostRefs.LastDecalCorrespondence) *Owner.m_HostRefs.LastDecalCorrespondence = SavedDecalCorrespondence;
            if (Owner.m_HostRefs.LastPrevDecalCorrespondence) *Owner.m_HostRefs.LastPrevDecalCorrespondence = SavedPrevDecalCorrespondence;
            if (Owner.m_HostRefs.LastDecalDBufferLayout) *Owner.m_HostRefs.LastDecalDBufferLayout = SavedDecalDBufferLayout;
            if (Owner.m_HostRefs.LastDecalDispatchWidth) *Owner.m_HostRefs.LastDecalDispatchWidth = SavedDecalDispatchWidth;
            if (Owner.m_HostRefs.LastDecalDispatchHeight) *Owner.m_HostRefs.LastDecalDispatchHeight = SavedDecalDispatchHeight;
            if (Owner.m_HostRefs.LastEffectiveViewRoute) *Owner.m_HostRefs.LastEffectiveViewRoute = SavedEffectiveViewRoute;
            if (Owner.m_HostRefs.LastLightingFrame) *Owner.m_HostRefs.LastLightingFrame = SavedLightingFrame;
            if (Owner.m_HostRefs.LastReflectionFrame) *Owner.m_HostRefs.LastReflectionFrame = SavedReflectionFrame;
            if (Owner.m_HostRefs.LastGIFrame) *Owner.m_HostRefs.LastGIFrame = SavedGIFrame;
            if (Owner.m_DrawListBuilder) {
                Owner.m_DrawListBuilder->MaterialDiagnostics() = SavedMaterialDiagnostics;
                Owner.m_DrawListBuilder->MaterialFeedback() = SavedMaterialFeedback;
            }
            if (Owner.m_HostRefs.LastDrawCallCount) *Owner.m_HostRefs.LastDrawCallCount = SavedDrawCalls;
            if (Owner.m_HostRefs.LastRenderedEntityCount) *Owner.m_HostRefs.LastRenderedEntityCount = SavedEntityCount;
            if (Owner.m_HostRefs.LastStreamedTransformBytes) *Owner.m_HostRefs.LastStreamedTransformBytes = SavedStreamedBytes;
            if (Owner.m_HostRefs.LastRenderSucceeded) *Owner.m_HostRefs.LastRenderSucceeded = SavedRenderSucceeded;
            if (Owner.m_HostRefs.LastCompletion) *Owner.m_HostRefs.LastCompletion = SavedCompletion;
        }
    };

    namespace CaptureCoordinatorInternal {
        uint64_t ComputeStaticMeshGeometryStamp(const RenderWorld& world);
        ReflectionCaptureContract::ReflectionCapturePolicy BuildDefaultCapturePolicy(const RenderReflectionProbe& probe);
    } // namespace CaptureCoordinatorInternal

} // namespace Kite::Passes
