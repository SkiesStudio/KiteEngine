#include "CaptureCoordinator.hpp"
#include "EnvironmentCoordinator.hpp"
#include "ForwardOpaquePass.hpp"
#include "OctahedralPrefilterSource.hpp"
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

    CaptureCoordinator::FrameCacheScope::FrameCacheScope(CaptureCoordinator& owner)
        : m_Owner(owner),
          m_PreviousDynamic(owner.m_DynamicViewCache),
          m_PreviousPlanar(owner.m_PlanarViewCache),
          m_PreviousMemo(owner.m_ActiveCaptureMemo),
          m_Memo(std::make_unique<CaptureFrameMemo>()) {
        m_Owner.m_ActiveCaptureMemo = m_Memo.get();
    }

    CaptureCoordinator::FrameCacheScope::~FrameCacheScope() {
        m_Owner.m_DynamicViewCache = m_PreviousDynamic;
        m_Owner.m_PlanarViewCache = m_PreviousPlanar;
        m_Owner.m_ActiveCaptureMemo = m_PreviousMemo;
    }

    void CaptureCoordinator::FrameCacheScope::SelectSecondaryView(size_t viewIndex, bool overrideDynamicCache) {
        if (viewIndex > 0 && viewIndex <= SecondaryViewCount) {
            if (!overrideDynamicCache) {
                m_Owner.m_DynamicViewCache = m_Owner.m_SecondaryDynamicCaches[viewIndex - 1].get();
            }
            m_Owner.m_PlanarViewCache = m_Owner.m_SecondaryPlanarCaches[viewIndex - 1].get();
        }
    }

    namespace {
        constexpr uint64_t kFNVOffset = 1469598103934665603ull;
        constexpr uint64_t kFNVPrime = 1099511628211ull;

        void MixBytes(uint64_t& hash, const void* data, size_t size) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) {
                hash ^= bytes[i];
                hash *= kFNVPrime;
            }
        }

        template<typename... Ts>
        void MixVal(uint64_t& hash, const Ts&... values) {
            (MixBytes(hash, &values, sizeof(values)), ...);
        }

        void MixText(uint64_t& hash, const std::string& value) {
            MixVal(hash, value.size());
            for (char c : value) {
                MixVal(hash, c);
            }
        }

        void MixSkinCaptureIdentity(uint64_t& geometryHash, uint64_t& materialHash, const RenderSkinInstance& skin) {
            const auto vertHandle = skin.NativeView ? skin.NativeView->GetVertexHandle() : RHIResourceHandle{};
            const auto idxHandle = skin.NativeView ? skin.NativeView->GetIndexHandle() : RHIResourceHandle{};
            MixVal(geometryHash,
                skin.EntityID,
                static_cast<uint64_t>(skin.StableUUID),
                skin.Visible,
                skin.CastsShadows,
                skin.CaptureSurfaceMask,
                static_cast<bool>(skin.GLMesh != nullptr),
                vertHandle.Epoch, vertHandle.Slot, vertHandle.Generation,
                idxHandle.Epoch, idxHandle.Slot, idxHandle.Generation,
                skin.WorldTransform,
                skin.Color,
                skin.CurrPalette.size(),
                skin.BoneMatrices.size());
            if (!skin.CurrPalette.empty()) {
                MixBytes(geometryHash, skin.CurrPalette.data(), skin.CurrPalette.size() * sizeof(RenderPackedBoneMatrix3x4));
            }
            if (!skin.BoneMatrices.empty()) {
                MixBytes(geometryHash, skin.BoneMatrices.data(), skin.BoneMatrices.size() * sizeof(glm::mat4));
            }
            MixVal(materialHash, skin.SubmeshMaterials.size());
            for (const auto& subMat : skin.SubmeshMaterials) {
                const uintptr_t rhiPtr = reinterpret_cast<uintptr_t>(subMat.RHIMaterialAsset.get());
                const uintptr_t matPtr = reinterpret_cast<uintptr_t>(subMat.MaterialAsset.get());
                const uint8_t surfaceVal = subMat.RHIMaterialAsset
                    ? static_cast<uint8_t>(subMat.RHIMaterialAsset->GetSurfaceType())
                    : static_cast<uint8_t>(SurfaceType::Opaque);
                MixVal(materialHash,
                    rhiPtr, matPtr, subMat.ContentRevision, static_cast<uint64_t>(subMat.MaterialUUID),
                    subMat.AlbedoColor, subMat.Roughness, subMat.Metallic, surfaceVal);
                MixText(materialHash, subMat.MaterialPath);
                MixText(materialHash, subMat.AlbedoPath);
            }
        }

        void MixDecalFastIdentity(uint64_t& digest, const RenderDecalVolume& decal) {
            MixVal(digest,
                decal.EntityID,
                static_cast<uint64_t>(decal.StableUUID),
                decal.WorldTransform,
                decal.WorldToLocal,
                decal.BoundsCenter,
                decal.BoundsRadius,
                static_cast<uint64_t>(decal.MaterialHandle),
                decal.Priority,
                decal.SortOrder,
                decal.LayerMask,
                static_cast<uint32_t>(decal.ChannelMask),
                static_cast<uint8_t>(decal.NormalBlendMode),
                decal.FadeDistance,
                decal.FadeRange,
                decal.AngleFadeStart,
                decal.AngleFadeEnd,
                decal.TintColor,
                decal.Opacity,
                decal.RoughnessOverride,
                decal.MetallicOverride,
                decal.NormalStrength,
                decal.UVScale,
                decal.UVOffset,
                decal.AffectStaticMeshes,
                decal.AffectSkeletalMeshes,
                decal.EditorOnly);
            MixText(digest, decal.MaterialPath);
        }

        void MixDecalCaptureIdentity(
            uint64_t& geometryHash,
            uint64_t& materialHash,
            uint64_t& assetHash,
            const RenderDecalVolume& decal,
            uint64_t(*evalPathHash)(void*, const std::string&),
            void* evalCtx,
            std::vector<std::string>& trackedPaths) {
            MixVal(geometryHash,
                decal.EntityID,
                static_cast<uint64_t>(decal.StableUUID),
                decal.WorldTransform,
                decal.WorldToLocal,
                decal.BoundsCenter,
                decal.BoundsRadius,
                decal.Priority,
                decal.SortOrder,
                decal.LayerMask,
                static_cast<uint32_t>(decal.ChannelMask),
                static_cast<uint8_t>(decal.NormalBlendMode),
                decal.AffectStaticMeshes,
                decal.AffectSkeletalMeshes,
                decal.EditorOnly);
            MixVal(materialHash,
                static_cast<uint64_t>(decal.MaterialHandle),
                decal.FadeDistance,
                decal.FadeRange,
                decal.AngleFadeStart,
                decal.AngleFadeEnd,
                decal.TintColor,
                decal.Opacity,
                decal.RoughnessOverride,
                decal.MetallicOverride,
                decal.NormalStrength,
                decal.UVScale,
                decal.UVOffset);
            MixText(materialHash, decal.MaterialPath);
            if (!decal.MaterialPath.empty()) {
                MixVal(assetHash, evalPathHash(evalCtx, decal.MaterialPath));
                trackedPaths.push_back(decal.MaterialPath);
            }
        }

        uint64_t ComputeStaticMeshGeometryStamp(const RenderWorld& world) {
            uint64_t h = kFNVOffset;
            MixVal(h, world.Meshes.size());
            for (const auto& mesh : world.Meshes) {
                const int builtinVal = mesh.BuiltinId ? static_cast<int>(*mesh.BuiltinId) : -1;
                MixVal(h,
                    mesh.EntityID,
                    static_cast<uint64_t>(mesh.StableUUID),
                    mesh.WorldTransform,
                    mesh.CastsShadows,
                    mesh.MeshSourceUUID,
                    builtinVal);
                MixText(h, mesh.MeshURI);
            }
            return h;
        }

        ReflectionCaptureContract::ReflectionCapturePolicy BuildDefaultCapturePolicy(const RenderReflectionProbe& probe) {
            ReflectionCaptureContract::ReflectionCapturePolicy policy;
            policy.Resolution = probe.CaptureResolution;
            policy.SampleCount = 1u;
            policy.ColorFormat = nri::Format::RGBA16_SFLOAT;
            policy.DepthFormat = nri::Format::D32_SFLOAT;
            policy.IncludeOpaqueAndCutout = true;
            policy.IncludeSkybox = true;
            policy.IncludeSelectedShadows = probe.CaptureShadows;
            policy.IncludeDirectionalShadows = probe.CaptureShadows;
            policy.IncludeLocalShadows = probe.CaptureShadows;
            policy.IncludeTransparent = false;
            policy.IncludeParticles = false;
            policy.IncludeEditorOverlays = false;
            policy.AllowSSR = false;
            policy.AllowProbeSampling = false;
            policy.IsolateMainViewTAA = true;
            policy.NearPlane = probe.CaptureNearPlane;
            policy.FarPlane = probe.CaptureFarPlane;
            policy.ExcludeEntityID = probe.EntityID;
            return policy;
        }

        uint64_t ComputeCaptureWorldMeshFastDigest(const RenderWorld& world, uint64_t excludeEntity, UUID excludeUUID) {
            uint64_t h = kFNVOffset;
            MixVal(h, world.Meshes.size(), world.Skins.size(), world.Decals.size(), excludeEntity, static_cast<uint64_t>(excludeUUID));
            for (const auto& decal : world.Decals) {
                if ((excludeEntity != 0 && decal.EntityID == excludeEntity) ||
                    (excludeUUID != UUID(0) && decal.StableUUID == excludeUUID)) {
                    continue;
                }
                MixDecalFastIdentity(h, decal);
            }
            for (const auto& mesh : world.Meshes) {
                if (excludeEntity != 0 && mesh.EntityID == excludeEntity) continue;
                if (excludeUUID != UUID(0) && mesh.StableUUID == excludeUUID) continue;
                const int builtinVal = mesh.BuiltinId ? static_cast<int>(*mesh.BuiltinId) : -1;
                const uintptr_t rhiPtr = reinterpret_cast<uintptr_t>(mesh.Material.RHIMaterialAsset.get());
                const uintptr_t matPtr = reinterpret_cast<uintptr_t>(mesh.Material.MaterialAsset.get());
                const auto view = mesh.NativeView ? mesh.NativeView : mesh.NativeMesh ? mesh.NativeMesh->CaptureView() : nullptr;
                const auto handle = view ? view->GetVertexHandle() : RHIResourceHandle{};
                const auto indices = view ? view->GetIndexHandle() : RHIResourceHandle{};
                const auto& m = mesh.Material;
                MixVal(h, mesh.EntityID, static_cast<uint64_t>(mesh.StableUUID), mesh.WorldTransform,
                    mesh.CastsShadows, mesh.DecalReceiverMask, mesh.MeshSourceUUID, builtinVal, rhiPtr, matPtr,
                    m.ContentRevision, static_cast<uint64_t>(m.MaterialUUID),
                    handle.Epoch, handle.Slot, handle.Generation,
                    indices.Epoch, indices.Slot, indices.Generation,
                    m.AlbedoColor, m.SecondaryColor, m.TileScale, m.PatternMode,
                    m.Roughness, m.Metallic, m.Emission, m.UVScale, m.UVOffset, m.AO,
                    m.UseAlbedoMap, m.UseCustomShader, m.UseMaterialGraph, m.SheenEnabled, m.SheenColor, m.SheenRoughness,
                    m.SubsurfaceEnabled, m.SubsurfaceColor, m.SubsurfaceRadius,
                    m.AbsorptionEnabled, m.AbsorptionColor, m.Dispersion);
                MixText(h, mesh.MeshURI);
                MixText(h, m.MaterialPath);
                MixText(h, m.AlbedoMapPath);
                MixText(h, m.NormalMapPath);
                MixText(h, m.MetallicRoughnessMapPath);
                MixText(h, m.EmissiveMapPath);
                MixText(h, m.AlbedoPath);
                MixText(h, m.CustomShaderPath);
                for (const auto& ov : m.GraphOverrides) {
                    MixText(h, ov.Name);
                    MixVal(h, ov.Type, ov.Value);
                }
                for (const auto& prop : m.CustomProperties) {
                    MixText(h, prop.Desc.Name);
                    MixVal(h, prop.FloatVal, prop.Vec4Val, prop.IntVal, prop.BoolVal);
                    MixText(h, prop.TexturePath);
                }
            }
            for (const auto& skin : world.Skins) {
                if (excludeEntity != 0 && skin.EntityID == excludeEntity) continue;
                if (excludeUUID != UUID(0) && skin.StableUUID == excludeUUID) continue;
                MixSkinCaptureIdentity(h, h, skin);
            }
            return h;
        }

        template<typename TStamp>
        void HashLightingAndSkyDomain(TStamp& stamps,
                                      const RenderWorld& world,
                                      const SceneRenderSettings& settings,
                                      const EnvironmentCoordinator* env,
                                      const SkyboxAndResolvePass* skyboxPass,
                                      uint64_t (*evalFileTime)(void*, const std::string&),
                                      void* evalCtx) {
            MixVal(stamps.AssetStamp, stamps.DeviceEpoch);
            if (env) {
                for (const auto& texture : {env->GetIrradianceMap(), env->GetPrefilterMap(), env->GetBRDFLUT()}) {
                    const auto handle = texture ? texture->GetHandle() : RHIResourceHandle{};
                    MixVal(stamps.AssetStamp, handle.Epoch, handle.Slot, handle.Generation);
                }
            } else {
                const RHIResourceHandle empty{};
                for (int i = 0; i < 3; ++i) {
                    MixVal(stamps.AssetStamp, empty.Epoch, empty.Slot, empty.Generation);
                }
            }

            const bool useIBL = env ? env->GetUseIBL() : false;
            const bool iblAllowed = env ? env->IsIBLAllowed() : true;
            MixVal(stamps.LightingStamp,
                useIBL,
                iblAllowed,
                settings.EnableShadows,
                settings.EnableSkybox,
                settings.LocalShadowResolution,
                settings.MaxShadowedPointLights,
                settings.MaxShadowedSpotLights,
                settings.LocalShadowDistance,
                settings.ShadowCascadeCount,
                settings.EnableStudioLightLobes);

            const auto hashDirectional = [&](const RenderDirectionalLight& light) {
                MixVal(stamps.LightingStamp,
                    light.Direction, light.Color, light.Intensity, light.AmbientIntensity, light.SolarAngularRadius,
                    light.CastsShadows, light.ShadowQuality, light.ShadowBias, light.ShadowSlopeBias,
                    light.ShadowNormalBias, light.ShadowFilterRadius, light.MaxShadowDistance, light.CascadeSplitLambda);
            };
            MixVal(stamps.LightingStamp, world.DirectionalLight.has_value());
            if (world.DirectionalLight) {
                hashDirectional(*world.DirectionalLight);
            }
            MixVal(stamps.LightingStamp, world.AdditionalDirectionalLights.size());
            for (const auto& light : world.AdditionalDirectionalLights) {
                hashDirectional(light);
            }
            const auto hashShadow = [&](const LocalShadowSettings& s) {
                MixVal(stamps.LightingStamp, s.CastShadows, s.Bias, s.SlopeBias, s.NormalBias, s.FilterRadius, s.NearPlane);
            };
            MixVal(stamps.LightingStamp, world.PointLights.size(), world.SpotLights.size(), world.RectLights.size());
            for (const auto& light : world.PointLights) {
                MixVal(stamps.LightingStamp, light.EntityID, light.Position, light.Color, light.Intensity, light.Radius, light.Falloff);
                hashShadow(light.Shadows);
            }
            for (const auto& light : world.SpotLights) {
                MixVal(stamps.LightingStamp, light.EntityID, light.Position, light.Direction, light.Color, light.Intensity, light.Range, light.InnerAngle, light.OuterAngle);
                hashShadow(light.Shadows);
            }
            for (const auto& light : world.RectLights) {
                MixVal(stamps.LightingStamp, light.EntityID, light.Position, light.Direction, light.Up, light.Color, light.Intensity, light.Width, light.Height, light.Range, light.TwoSided, light.Shape, light.ShadowPolicy);
            }

            const auto& sky = world.Skybox;
            MixVal(stamps.LightingStamp,
                sky.Authored, sky.Enabled, sky.EnvironmentLighting, sky.SyncWithSun, sky.CustomAzimuth, sky.CustomElevation,
                sky.HemisphereAmbient, sky.SunSize, sky.SunGlow, sky.Turbidity, sky.Type, sky.SunDirection, sky.SunColor,
                sky.ZenithColor, sky.HorizonColor, sky.GroundColor, sky.Intensity, sky.Exposure, sky.EnvironmentRotation);
            if (!sky.HDRPath.empty()) {
                MixText(stamps.LightingStamp, sky.HDRPath);
            }
            MixVal(stamps.AssetStamp, evalFileTime(evalCtx, sky.HDRPath));
            if (!sky.Authored && skyboxPass) {
                const auto& sp = skyboxPass->GetSkyboxParameters();
                MixVal(stamps.LightingStamp,
                    sp.Enabled, sp.Type, sp.Intensity, sp.Exposure,
                    sp.ZenithColor, sp.HorizonColor, sp.GroundColor, sp.SunSize,
                    sp.SunGlow, sp.Turbidity, sp.EnvironmentRotation);
            }
        }
    } // namespace

    CaptureCoordinator::CaptureCoordinator()
        : m_CaptureTargets(std::make_unique<ReflectionCaptureTargets>()),
          m_MainDynamicCache(std::make_unique<DynamicCaptureViewCache>()),
          m_MainPlanarCache(std::make_unique<PlanarCaptureViewCache>()) {
        m_DynamicViewCache = m_MainDynamicCache.get();
        m_PlanarViewCache = m_MainPlanarCache.get();
        for (size_t i = 0; i < SecondaryViewCount; ++i) {
            m_SecondaryDynamicCaches[i] = std::make_unique<DynamicCaptureViewCache>();
            m_SecondaryPlanarCaches[i] = std::make_unique<PlanarCaptureViewCache>();
        }
    }

    CaptureCoordinator::~CaptureCoordinator() {
        Shutdown();
    }

    void CaptureCoordinator::BindHost(RHISceneRenderer& renderer,
                                      RHIDevice* device,
                                      EnvironmentCoordinator& envCoordinator,
                                      ForwardOpaquePass& forwardPass,
                                      SkyboxAndResolvePass& skyboxPass,
                                      SceneDrawListBuilder& drawListBuilder,
                                      ReflectionCapturePass* reflectionCapturePass,
                                      PlanarReflectionPass* planarReflectionPass,
                                      ReflectionService* reflectionService,
                                      CustomProgramCache* customProgramCache,
                                      const CaptureHostFrameRefs& hostRefs) {
        m_Renderer = &renderer;
        m_Device = device;
        m_Env = &envCoordinator;
        m_ForwardPass = &forwardPass;
        m_SkyboxPass = &skyboxPass;
        m_DrawListBuilder = &drawListBuilder;
        m_ReflectionCapturePass = reflectionCapturePass;
        m_PlanarReflectionPass = planarReflectionPass;
        m_ReflectionService = reflectionService;
        m_CustomProgramCache = customProgramCache;
        m_HostRefs = hostRefs;
    }

    bool CaptureCoordinator::Init(RHIDevice& device) {
        Shutdown();
        m_Device = &device;
        if (!m_CaptureTargets) {
            m_CaptureTargets = std::make_unique<ReflectionCaptureTargets>();
        }
        if (!CompileCubemapPrefilterShaders(device) ||
            !CreateCubemapPrefilterPipelineLayout() ||
            !CreateCubemapPrefilterPipelines()) {
            Shutdown();
            return false;
        }
        if (CompileOctahedralPrefilterShaders(device)) {
            (void)CreateOctahedralPrefilterPipelines();
        }
        if (!m_CapturePrefilterSampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge))) {
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc prefilterRingDesc{};
        prefilterRingDesc.PoolDesc.MaxDescriptorSets = ReflectionCaptureContract::MaxPrefilterMipCount * 4u;
        prefilterRingDesc.PoolDesc.MaxTextures = ReflectionCaptureContract::MaxPrefilterMipCount * 4u;
        prefilterRingDesc.PoolDesc.MaxSamplers = ReflectionCaptureContract::MaxPrefilterMipCount * 4u;
        prefilterRingDesc.PoolDesc.MaxStorageTextures = ReflectionCaptureContract::MaxPrefilterMipCount * 4u;
        prefilterRingDesc.PoolDesc.MaxConstantBuffers = 0;
        prefilterRingDesc.MinSlots = 3;
        prefilterRingDesc.MaxSlots = 8;
        prefilterRingDesc.DebugName = "CapturePrefilterRing";
        if (!m_CapturePrefilterRing.Init(prefilterRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.resize(ReflectionCaptureContract::MaxPrefilterMipCount * 4u, nullptr);
                for (uint32_t mip = 0; mip < ReflectionCaptureContract::MaxPrefilterMipCount; ++mip) {
                    const size_t base = static_cast<size_t>(mip) * 4u;
                    sets[base + 0u] = pool.AllocateDescriptorSet(m_CapturePrefilterPipelineLayout, 0);
                    sets[base + 1u] = pool.AllocateDescriptorSet(m_CapturePrefilterPipelineLayout, 1);
                    sets[base + 2u] = pool.AllocateDescriptorSet(m_CapturePrefilterPipelineLayout, 0);
                    sets[base + 3u] = pool.AllocateDescriptorSet(m_CapturePrefilterPipelineLayout, 1);
                    if (!sets[base + 0u] || !sets[base + 1u] || !sets[base + 2u] || !sets[base + 3u] ||
                        !pool.UpdateSampler(sets[base + 0u], 1, 0, m_CapturePrefilterSampler.GetNative()) ||
                        !pool.UpdateSampler(sets[base + 2u], 1, 0, m_CapturePrefilterSampler.GetNative())) {
                        return false;
                    }
                }
                return true;
            })) {
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc planarCopyRingDesc{};
        planarCopyRingDesc.PoolDesc.MaxDescriptorSets = 1;
        planarCopyRingDesc.PoolDesc.MaxTextures = 6;
        planarCopyRingDesc.PoolDesc.MaxSamplers = 1;
        planarCopyRingDesc.MinSlots = 3;
        planarCopyRingDesc.MaxSlots = 6;
        planarCopyRingDesc.LinearResetOnAcquire = true;
        planarCopyRingDesc.DebugName = "PlanarCopyDescriptorRing";
        RHIBufferRingDesc planarCopyCBDesc{};
        planarCopyCBDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(RHIPlanarReflectionConstants), RHIMemoryLocation::HostUpload, "PlanarCopyConstants");
        planarCopyCBDesc.MinSlots = 3;
        planarCopyCBDesc.MaxSlots = 6;
        if (!m_PlanarCopyRing.Init(planarCopyRingDesc) ||
            !m_PlanarCopyConstantRing.Init(planarCopyCBDesc)) {
            Shutdown();
            return false;
        }
        m_CapturePrefilterConstantSlots.resize(m_CapturePrefilterRing.GetSlotCount());
        for (size_t s = 0; s < m_CapturePrefilterConstantSlots.size(); ++s) {
            if (!EnsureCapturePrefilterSlotBuffers(s)) {
                Shutdown();
                return false;
            }
        }
        m_LastPrefilterGpuMs = { 0.0, 0.0 };
        if (device.GetCapabilities().TimestampFrequencyHz > 0u && device.GetNRICore().CreateQueryPool) {
            nri::QueryPoolDesc qpDesc{};
            qpDesc.queryType = nri::QueryType::TIMESTAMP;
            qpDesc.capacity = 2u;
            for (size_t i = 0; i < m_PrefilterTimestampSlots.size(); ++i) {
                auto& slot = m_PrefilterTimestampSlots[i];
                RHIBufferDesc rbDesc{};
                rbDesc.Size = 2u * sizeof(uint64_t);
                rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
                rbDesc.DebugName = (i == 0u) ? "CaptureCubePrefilterTimestampReadback" : "CaptureOctPrefilterTimestampReadback";
                if (device.GetNRICore().CreateQueryPool(*device.GetNRIDevice(), qpDesc, slot.Pool) != nri::Result::SUCCESS ||
                    !slot.Pool || !slot.Readback.Init(rbDesc)) {
                    slot.Readback.Shutdown();
                    if (slot.Pool && device.GetNRICore().DestroyQueryPool) {
                        device.GetNRICore().DestroyQueryPool(slot.Pool);
                    }
                    slot.Pool = nullptr;
                }
                slot.Pending = false;
                slot.PendingCompletion = {};
            }
        }
        m_Initialized = true;
        return true;
    }

    bool CaptureCoordinator::EnsureCapturePrefilterSlotBuffers(size_t slotIndex) {
        if (slotIndex >= m_CapturePrefilterConstantSlots.size()) {
            m_CapturePrefilterConstantSlots.resize(slotIndex + 1u);
        }
        auto& buffers = m_CapturePrefilterConstantSlots[slotIndex];
        for (size_t i = 0; i < buffers.size(); ++i) {
            if (buffers[i].IsValid()) continue;
            if (!buffers[i].Init(RHIBufferDesc::Constant(
                    sizeof(RHICubemapPrefilterConstants),
                    RHIMemoryLocation::HostUpload,
                    "CubemapPrefilterConstants_" + std::to_string(slotIndex) + "_" + std::to_string(i)))) {
                return false;
            }
        }
        return true;
    }

    void CaptureCoordinator::Shutdown() {
        WaitForDeviceToken(m_PlanarLastCompletion);
        m_PlanarLastCompletion = {};
        m_PlanarRenderSucceeded = false;
        m_PlanarSession = {};
        m_PlanarScratchViewTargets.reset();
        for (auto& slot : m_PlanarScratchSlots) {
            WaitForDeviceToken(slot.LastCompletion);
            slot.Color.Shutdown();
            slot.Depth.Shutdown();
            slot.LastCompletion = {};
        }
        m_ActivePlanarScratchSlot = 0;
        m_PlanarCopyConstantRing.Shutdown();
        m_PlanarViewCache = m_MainPlanarCache.get();
        if (m_MainPlanarCache) *m_MainPlanarCache = {};
        for (auto& cache : m_SecondaryPlanarCaches) {
            if (cache) *cache = {};
        }
        m_NextPlanarGenerationID = 1;

        WaitForDeviceToken(m_CaptureLastCompletion);
        for (auto& slot : m_PrefilterTimestampSlots) {
            WaitForDeviceToken(slot.PendingCompletion);
            slot.Readback.Shutdown();
            if (slot.Pool && m_Device && m_Device->GetNRICore().DestroyQueryPool) {
                m_Device->GetNRICore().DestroyQueryPool(slot.Pool);
            }
            slot.Pool = nullptr;
            slot.PendingCompletion = {};
            slot.Pending = false;
        }
        m_LastPrefilterGpuMs = { 0.0, 0.0 };
        m_CaptureLastCompletion = {};
        m_CaptureRenderSucceeded = false;
        m_CaptureSession = {};
        m_DynamicViewCache = m_MainDynamicCache.get();
        if (m_MainDynamicCache) *m_MainDynamicCache = {};
        for (auto& cache : m_SecondaryDynamicCaches) {
            if (cache) *cache = {};
        }
        m_DynamicCaptureTextures.clear();
        m_CaptureLRUClock = 0;
        m_DynamicCaptureBudgetOverrideBytes = 0;
        m_HasDynamicCaptureBudgetOverride = false;
        m_ScheduledReflectionProbeKeys.clear();
        m_CaptureInProgress = false;
        if (m_CaptureTargets) {
            m_CaptureTargets->Reset();
        }

        m_CaptureDownsamplePipeline = nullptr;
        m_CapturePrefilterPipeline = nullptr;
        m_OctahedralPrefilterPipeline = nullptr;
        m_OctahedralBorderPipeline = nullptr;
        m_CapturePrefilterPipelineLayout.Shutdown();
        m_CapturePrefilterRing.Shutdown();
        m_PlanarCopyRing.Shutdown();
        m_CapturePrefilterSampler.Shutdown();
        m_CapturePrefilterConstantSlots.clear();
        m_CaptureDownsampleComputeShader = {};
        m_CapturePrefilterComputeShader = {};
        m_OctahedralPrefilterComputeShader = {};
        m_OctahedralBorderComputeShader = {};
        m_Initialized = false;
    }

    bool CaptureCoordinator::CompileCubemapPrefilterShaders(RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string source;
        if (!LoadSceneShaderSource("CubemapPrefilter.hlsl", shaderPath, source, "CaptureCoordinator")) return false;

        RHIShaderCompileDesc downDesc;
        downDesc.Source = source;
        downDesc.SourcePath = PathToUtf8(shaderPath);
        downDesc.EntryPoint = "DownsampleCubeCS";
        downDesc.Stage = RHIShaderStage::Compute;
        downDesc.HLSLVersion = "2021";
        downDesc.ShaderModel = "6_0";
        downDesc.Format = device.GetCapabilities().ActiveBackend == RHIType::Vulkan ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        downDesc.Optimization = true;
        const auto downResult = RHIShaderCompiler::Get().Compile(downDesc);
        if (!downResult.Success) return false;
        m_CaptureDownsampleComputeShader = downResult.Bytecode;

        RHIShaderCompileDesc preDesc = downDesc;
        preDesc.EntryPoint = "PrefilterCubeCS";
        const auto preResult = RHIShaderCompiler::Get().Compile(preDesc);
        if (!preResult.Success) return false;
        m_CapturePrefilterComputeShader = preResult.Bytecode;
        return true;
    }

    bool CaptureCoordinator::CompileOctahedralPrefilterShaders(RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string source;
        if (!LoadSceneShaderSource("OctahedralPrefilter.hlsl", shaderPath, source, "CaptureCoordinator")) {
            source = kOctahedralPrefilterSource;
            shaderPath = std::filesystem::path("OctahedralPrefilter.hlsl");
        }

        RHIShaderCompileDesc preDesc;
        preDesc.Source = source;
        preDesc.SourcePath = PathToUtf8(shaderPath);
        preDesc.EntryPoint = "PrefilterOctahedralMipCS";
        preDesc.Stage = RHIShaderStage::Compute;
        preDesc.HLSLVersion = "2021";
        preDesc.ShaderModel = "6_0";
        preDesc.Format = device.GetCapabilities().ActiveBackend == RHIType::Vulkan ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        preDesc.Optimization = true;
        const auto preResult = RHIShaderCompiler::Get().Compile(preDesc);
        if (!preResult.Success) return false;
        m_OctahedralPrefilterComputeShader = preResult.Bytecode;

        RHIShaderCompileDesc borderDesc = preDesc;
        borderDesc.EntryPoint = "FillOctahedralBorderCS";
        const auto borderResult = RHIShaderCompiler::Get().Compile(borderDesc);
        if (!borderResult.Success) {
            m_OctahedralPrefilterComputeShader = {};
            return false;
        }
        m_OctahedralBorderComputeShader = borderResult.Bytecode;
        return true;
    }

    bool CaptureCoordinator::CreateCubemapPrefilterPipelineLayout() {
        nri::RootDescriptorDesc root{};
        root.registerIndex = 0;
        root.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        root.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc textureRanges[2]{};
        textureRanges[0].baseRegisterIndex = 0;
        textureRanges[0].descriptorNum = 1;
        textureRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        textureRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        textureRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        textureRanges[1].baseRegisterIndex = 0;
        textureRanges[1].descriptorNum = 1;
        textureRanges[1].descriptorType = nri::DescriptorType::SAMPLER;
        textureRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        textureRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc storageRange{};
        storageRange.baseRegisterIndex = 0;
        storageRange.descriptorNum = 1;
        storageRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        storageRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        storageRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc sets[2]{};
        sets[0].registerSpace = 1;
        sets[0].ranges = textureRanges;
        sets[0].rangeNum = 2;
        sets[1].registerSpace = 2;
        sets[1].ranges = &storageRange;
        sets[1].rangeNum = 1;

        nri::PipelineLayoutDesc layout{};
        layout.rootRegisterSpace = 0;
        layout.rootDescriptors = &root;
        layout.rootDescriptorNum = 1;
        layout.descriptorSets = sets;
        layout.descriptorSetNum = 2;
        layout.shaderStages = nri::StageBits::COMPUTE_SHADER;
        return m_CapturePrefilterPipelineLayout.Init(layout);
    }

    bool CaptureCoordinator::CreateCubemapPrefilterPipelines() {
        auto& cache = RHIPipelineCache::Get();
        RHIComputePipelineDesc downDesc;
        downDesc.Layout = &m_CapturePrefilterPipelineLayout;
        downDesc.ComputeShader = m_CaptureDownsampleComputeShader;
        m_CaptureDownsamplePipeline = cache.GetOrCreateComputePipeline(downDesc);

        RHIComputePipelineDesc preDesc;
        preDesc.Layout = &m_CapturePrefilterPipelineLayout;
        preDesc.ComputeShader = m_CapturePrefilterComputeShader;
        m_CapturePrefilterPipeline = cache.GetOrCreateComputePipeline(preDesc);
        return m_CaptureDownsamplePipeline != nullptr && m_CapturePrefilterPipeline != nullptr;
    }

    bool CaptureCoordinator::CreateOctahedralPrefilterPipelines() {
        auto& cache = RHIPipelineCache::Get();
        RHIComputePipelineDesc preDesc;
        preDesc.Layout = &m_CapturePrefilterPipelineLayout;
        preDesc.ComputeShader = m_OctahedralPrefilterComputeShader;
        m_OctahedralPrefilterPipeline = cache.GetOrCreateComputePipeline(preDesc);

        RHIComputePipelineDesc borderDesc;
        borderDesc.Layout = &m_CapturePrefilterPipelineLayout;
        borderDesc.ComputeShader = m_OctahedralBorderComputeShader;
        m_OctahedralBorderPipeline = cache.GetOrCreateComputePipeline(borderDesc);
        return m_OctahedralPrefilterPipeline != nullptr && m_OctahedralBorderPipeline != nullptr;
    }

    bool CaptureCoordinator::RecordDownsampleCubeMips(
        RHICommandBuffer& commands,
        RHIDescriptorPool& pool,
        const std::vector<nri::DescriptorSet*>& sets,
        std::array<RHIBuffer, MaxCapturePrefilterMips * 2>& slotConstants,
        RHITexture& rawCubemap,
        uint32_t resolution,
        uint32_t mipCount,
        std::string* outDiagnostic) {
        for (uint32_t mip = 1u; mip < mipCount; ++mip) {
            const uint32_t dstSize = std::max(1u, resolution >> mip);
            nri::Descriptor* srcMipSRV = rawCubemap.GetMipSRV(mip - 1u);
            nri::Descriptor* dstMipUAV = rawCubemap.GetMipUAV(mip);
            auto* texSet = sets[static_cast<size_t>(mip) * 4u + 0u];
            auto* storageSet = sets[static_cast<size_t>(mip) * 4u + 1u];
            auto& cb = slotConstants[mip];
            if (!srcMipSRV || !dstMipUAV || !texSet || !storageSet || !cb.IsValid()) {
                if (outDiagnostic) *outDiagnostic = "missing downsample per-mip views or descriptor set";
                return false;
            }

            RHICubemapPrefilterConstants constants{};
            constants.Dims = glm::uvec4(dstSize, resolution, mip, mipCount);
            constants.Params = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
            if (!cb.UpdateData(&constants, sizeof(constants)) ||
                !pool.UpdateTexture(texSet, 0, 0, srcMipSRV) ||
                !pool.UpdateStorageTexture(storageSet, 0, 0, dstMipUAV)) {
                if (outDiagnostic) *outDiagnostic = "failed to update downsample descriptor or constants";
                return false;
            }

            RHITextureBarrier toStorage(rawCubemap.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResourceStorage);
            toStorage.AfterStage = RHIPipelineStage::ComputeShader;
            toStorage.MipOffset = static_cast<uint16_t>(mip);
            toStorage.MipNum = 1u;
            toStorage.LayerOffset = 0u;
            toStorage.LayerNum = ReflectionCaptureContract::FaceCount;
            toStorage.Planes = nri::PlaneBits::COLOR;
            RHIBarrierGroup beginGroup;
            beginGroup.AddTexture(toStorage);
            commands.PipelineBarrier(beginGroup);

            commands.KeepAlive(cb.AcquireLease());
            commands.SetPipeline(m_CaptureDownsamplePipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_CapturePrefilterPipelineLayout);
            commands.SetRootDescriptor(0, cb.GetCBV(), 0, nri::BindPoint::COMPUTE);
            pool.Bind(commands.GetNative());
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, texSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1, storageSet, nri::BindPoint::COMPUTE);
            const uint32_t groups = (dstSize + 7u) / 8u;
            commands.Dispatch(groups, groups, ReflectionCaptureContract::FaceCount);

            RHITextureBarrier toSRV(rawCubemap.GetNative(), RHIResourceLayout::ShaderResourceStorage, RHIResourceLayout::ShaderResource);
            toSRV.BeforeStage = RHIPipelineStage::ComputeShader;
            toSRV.AfterStage = RHIPipelineStage::ComputeShader | RHIPipelineStage::FragmentShader;
            toSRV.MipOffset = static_cast<uint16_t>(mip);
            toSRV.MipNum = 1u;
            toSRV.LayerOffset = 0u;
            toSRV.LayerNum = ReflectionCaptureContract::FaceCount;
            toSRV.Planes = nri::PlaneBits::COLOR;
            RHIBarrierGroup endGroup;
            endGroup.AddTexture(toSRV);
            commands.PipelineBarrier(endGroup);
            if (!commands.IsRecording()) {
                if (outDiagnostic) *outDiagnostic = "downsample command recording failed";
                return false;
            }
        }
        return true;
    }

    void CaptureCoordinator::PreparePrefilterTimestampSlot(size_t kindIndex) {
        if (kindIndex >= m_PrefilterTimestampSlots.size() || !m_Device) return;
        auto& slot = m_PrefilterTimestampSlots[kindIndex];
        if (!slot.Pool || !slot.Readback.IsValid()) return;
        if (slot.Pending) {
            WaitForDeviceToken(slot.PendingCompletion);
            ResolvePrefilterTimestampSlot(kindIndex);
        }
    }

    void CaptureCoordinator::RecordPrefilterTimestampStart(RHICommandBuffer& cmd, size_t kindIndex) {
        if (kindIndex >= m_PrefilterTimestampSlots.size() || !m_Device || !cmd.GetNative()) return;
        auto& slot = m_PrefilterTimestampSlots[kindIndex];
        if (!slot.Pool || !slot.Readback.IsValid() || !m_Device->GetNRICore().ResetQueries || !m_Device->GetNRICore().CmdEndQuery) return;
        m_Device->GetNRICore().ResetQueries(*slot.Pool, 0u, 2u);
        m_Device->GetNRICore().CmdEndQuery(*cmd.GetNative(), *slot.Pool, 0u);
    }

    void CaptureCoordinator::RecordPrefilterTimestampEnd(RHICommandBuffer& cmd, size_t kindIndex) {
        if (kindIndex >= m_PrefilterTimestampSlots.size() || !m_Device || !cmd.GetNative()) return;
        auto& slot = m_PrefilterTimestampSlots[kindIndex];
        if (!slot.Pool || !slot.Readback.IsValid() || !m_Device->GetNRICore().CmdEndQuery || !m_Device->GetNRICore().CmdCopyQueries) return;
        m_Device->GetNRICore().CmdEndQuery(*cmd.GetNative(), *slot.Pool, 1u);
        m_Device->GetNRICore().CmdCopyQueries(*cmd.GetNative(), *slot.Pool, 0u, 2u, *slot.Readback.GetNative(), 0ull);
        cmd.KeepAlive(slot.Readback.AcquireLease());
    }

    void CaptureCoordinator::MarkPrefilterTimestampSubmitted(size_t kindIndex, const RHICompletionToken& token) {
        if (kindIndex >= m_PrefilterTimestampSlots.size()) return;
        auto& slot = m_PrefilterTimestampSlots[kindIndex];
        if (!slot.Pool || !slot.Readback.IsValid() || !token) return;
        slot.PendingCompletion = token;
        slot.Pending = true;
    }

    void CaptureCoordinator::ResolvePrefilterTimestampSlot(size_t kindIndex) const {
        if (kindIndex >= m_PrefilterTimestampSlots.size() || !m_Device) return;
        auto& slot = m_PrefilterTimestampSlots[kindIndex];
        if (!slot.Pending || !slot.Readback.IsValid()) return;
        if (m_Device->GetResources().IsInUse(slot.Readback.AcquireLease())) return;
        const uint64_t frequency = m_Device->GetCapabilities().TimestampFrequencyHz;
        if (frequency > 0u) {
            if (const void* mapped = slot.Readback.Map()) {
                uint64_t stamps[2]{};
                std::memcpy(stamps, mapped, sizeof(stamps));
                slot.Readback.Unmap();
                if (stamps[1] >= stamps[0]) {
                    m_LastPrefilterGpuMs[kindIndex] =
                        (static_cast<double>(stamps[1] - stamps[0]) * 1000.0) / static_cast<double>(frequency);
                }
            }
        }
        slot.Pending = false;
        slot.PendingCompletion = {};
    }

    bool CaptureCoordinator::PrefilterCapturedCubemap(
        RHITexture& rawCubemap,
        RHITexture& prefilteredCubemap,
        uint32_t resolution,
        uint32_t mipCount,
        std::string* outDiagnostic) {
        static_assert(MaxCapturePrefilterMips == ReflectionCaptureContract::MaxPrefilterMipCount,
            "MaxCapturePrefilterMips must match ReflectionCaptureContract::MaxPrefilterMipCount");
        if (outDiagnostic) outDiagnostic->clear();
        if (!m_Device || !m_Device->CanSubmit() ||
            !rawCubemap.IsValid() || !prefilteredCubemap.IsValid() ||
            !m_CaptureDownsamplePipeline || !m_CapturePrefilterPipeline ||
            !m_CapturePrefilterSampler.IsValid() ||
            mipCount == 0 || mipCount > ReflectionCaptureContract::MaxPrefilterMipCount ||
            rawCubemap.GetMipCount() < mipCount || prefilteredCubemap.GetMipCount() < mipCount) {
            if (outDiagnostic) *outDiagnostic = "prefilter pipeline or target cubemap prerequisites invalid";
            return false;
        }

        if (!m_CapturePrefilterRing.EnsureIdleSlot(false)) {
            if (outDiagnostic) *outDiagnostic = "failed to acquire idle capture prefilter descriptor slot";
            return false;
        }
        PreparePrefilterTimestampSlot(0u);
        const size_t prefilterSlotIdx = m_CapturePrefilterRing.GetActiveSlotIndex();
        if (!EnsureCapturePrefilterSlotBuffers(prefilterSlotIdx)) {
            if (outDiagnostic) *outDiagnostic = "failed to allocate capture prefilter constant buffers";
            return false;
        }
        auto& slotConstants = m_CapturePrefilterConstantSlots[prefilterSlotIdx];
        auto* prefilterPool = m_CapturePrefilterRing.GetActivePool();
        auto& prefilterSets = m_CapturePrefilterRing.GetActiveSets();
        if (!prefilterPool || prefilterSets.size() < ReflectionCaptureContract::MaxPrefilterMipCount * 4u) {
            if (outDiagnostic) *outDiagnostic = "prefilter descriptor ring slot unavailable";
            return false;
        }

        RHICommandBuffer commands;
        if (!commands.Init(m_Device->GetGraphicsQueue()) || !commands.Begin()) {
            if (outDiagnostic) *outDiagnostic = "failed to begin cubemap prefilter command buffer";
            return false;
        }
        RecordPrefilterTimestampStart(commands, 0u);

        commands.KeepAlive(rawCubemap.AcquireLease());
        commands.KeepAlive(prefilteredCubemap.AcquireLease());
        commands.KeepAlive(m_CapturePrefilterPipelineLayout.AcquireLease());
        commands.KeepAlive(m_CapturePrefilterSampler.AcquireLease());
        commands.KeepAlive(prefilterPool->AcquireLease());

        if (!RecordDownsampleCubeMips(commands, *prefilterPool, prefilterSets, slotConstants,
                                      rawCubemap, resolution, mipCount, outDiagnostic)) {
            return false;
        }

        {
            RHITextureBarrier prefilterWrite(prefilteredCubemap.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResourceStorage);
            prefilterWrite.AfterStage = RHIPipelineStage::ComputeShader;
            prefilterWrite.MipOffset = 0u;
            prefilterWrite.MipNum = static_cast<uint16_t>(mipCount);
            prefilterWrite.LayerOffset = 0u;
            prefilterWrite.LayerNum = ReflectionCaptureContract::FaceCount;
            prefilterWrite.Planes = nri::PlaneBits::COLOR;
            RHIBarrierGroup writeGroup;
            writeGroup.AddTexture(prefilterWrite);
            commands.PipelineBarrier(writeGroup);
        }

        nri::Descriptor* rawCubeSRV = rawCubemap.GetSRV();
        if (!rawCubeSRV) {
            if (outDiagnostic) *outDiagnostic = "source cubemap SRV missing";
            return false;
        }
        for (uint32_t mip = 0u; mip < mipCount; ++mip) {
            const uint32_t dstSize = std::max(1u, resolution >> mip);
            const float roughness = ReflectionCaptureContract::ComputePrefilterRoughness(mip, mipCount);
            nri::Descriptor* dstMipUAV = prefilteredCubemap.GetMipUAV(mip);
            auto* texSet = prefilterSets[static_cast<size_t>(mip) * 4u + 2u];
            auto* storageSet = prefilterSets[static_cast<size_t>(mip) * 4u + 3u];
            auto& cb = slotConstants[ReflectionCaptureContract::MaxPrefilterMipCount + mip];
            if (!dstMipUAV || !texSet || !storageSet || !cb.IsValid()) {
                if (outDiagnostic) *outDiagnostic = "missing prefilter per-mip UAV or descriptor set";
                return false;
            }

            RHICubemapPrefilterConstants constants{};
            constants.Dims = glm::uvec4(dstSize, resolution, mip, mipCount);
            constants.Params = glm::vec4(
                roughness,
                static_cast<float>(ReflectionCaptureContract::DefaultPrefilterSampleCount),
                0.0f,
                0.0f);
            if (!cb.UpdateData(&constants, sizeof(constants)) ||
                !prefilterPool->UpdateTexture(texSet, 0, 0, rawCubeSRV) ||
                !prefilterPool->UpdateStorageTexture(storageSet, 0, 0, dstMipUAV)) {
                if (outDiagnostic) *outDiagnostic = "failed to update prefilter descriptor or constants";
                return false;
            }

            commands.KeepAlive(cb.AcquireLease());
            commands.SetPipeline(m_CapturePrefilterPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_CapturePrefilterPipelineLayout);
            commands.SetRootDescriptor(0, cb.GetCBV(), 0, nri::BindPoint::COMPUTE);
            prefilterPool->Bind(commands.GetNative());
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, texSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1, storageSet, nri::BindPoint::COMPUTE);
            const uint32_t groups = (dstSize + 7u) / 8u;
            commands.Dispatch(groups, groups, ReflectionCaptureContract::FaceCount);
            if (!commands.IsRecording()) {
                if (outDiagnostic) *outDiagnostic = "prefilter dispatch recording failed";
                return false;
            }
        }

        {
            RHITextureBarrier prefilterRead(prefilteredCubemap.GetNative(), RHIResourceLayout::ShaderResourceStorage, RHIResourceLayout::ShaderResource);
            prefilterRead.BeforeStage = RHIPipelineStage::ComputeShader;
            prefilterRead.AfterStage = RHIPipelineStage::FragmentShader | RHIPipelineStage::ComputeShader;
            prefilterRead.MipOffset = 0u;
            prefilterRead.MipNum = static_cast<uint16_t>(mipCount);
            prefilterRead.LayerOffset = 0u;
            prefilterRead.LayerNum = ReflectionCaptureContract::FaceCount;
            prefilterRead.Planes = nri::PlaneBits::COLOR;
            RHIBarrierGroup readGroup;
            readGroup.AddTexture(prefilterRead);
            commands.PipelineBarrier(readGroup);
        }

        RecordPrefilterTimestampEnd(commands, 0u);
        if (!commands.End() || !commands.Submit()) {
            if (outDiagnostic) *outDiagnostic = "cubemap prefilter command submit failed";
            return false;
        }
        m_CaptureLastCompletion = m_Device->GetLastSubmittedToken();
        m_CapturePrefilterRing.StampActiveCompletion(m_CaptureLastCompletion);
        MarkPrefilterTimestampSubmitted(0u, m_CaptureLastCompletion);
        return static_cast<bool>(m_CaptureLastCompletion);
    }

    bool CaptureCoordinator::PrefilterCubemapToOctahedral(
        RHITexture& sourceCubemap,
        RHITexture& dstOctahedral,
        uint32_t srcResolution,
        uint32_t srcMipCount,
        uint32_t octMip0FullSize,
        uint32_t octMipCount,
        bool isAlreadyPrefiltered,
        std::string* outDiagnostic) {
        if (outDiagnostic) outDiagnostic->clear();
        if (ScopedRHIFault::Invoke("PrefilterOctahedral", [] { return nri::Result::SUCCESS; }) != nri::Result::SUCCESS) {
            if (outDiagnostic) *outDiagnostic = "octahedral prefilter fault injected";
            return false;
        }
        const bool isPOT = (octMip0FullSize != 0u) && ((octMip0FullSize & (octMip0FullSize - 1u)) == 0u);
        if (!m_Device || !m_Device->CanSubmit() ||
            !sourceCubemap.IsValid() || !dstOctahedral.IsValid() ||
            (!isAlreadyPrefiltered && !m_CaptureDownsamplePipeline) ||
            !m_OctahedralPrefilterPipeline || !m_OctahedralBorderPipeline ||
            !m_CapturePrefilterSampler.IsValid() ||
            !isPOT || octMip0FullSize < ReflectionCaptureContract::MinOctahedralMipSize ||
            srcMipCount == 0u || srcMipCount > ReflectionCaptureContract::MaxPrefilterMipCount ||
            octMipCount == 0u || octMipCount > ReflectionCaptureContract::MaxPrefilterMipCount ||
            sourceCubemap.GetMipCount() < srcMipCount ||
            dstOctahedral.GetMipCount() < octMipCount ||
            dstOctahedral.GetWidth() != octMip0FullSize ||
            dstOctahedral.GetHeight() != octMip0FullSize) {
            if (outDiagnostic) *outDiagnostic = "octahedral prefilter pipeline or texture prerequisites invalid";
            return false;
        }

        if (!m_CapturePrefilterRing.EnsureIdleSlot(false)) {
            if (outDiagnostic) *outDiagnostic = "failed to acquire idle capture prefilter descriptor slot";
            return false;
        }
        PreparePrefilterTimestampSlot(1u);
        const size_t prefilterSlotIdx = m_CapturePrefilterRing.GetActiveSlotIndex();
        if (!EnsureCapturePrefilterSlotBuffers(prefilterSlotIdx)) {
            if (outDiagnostic) *outDiagnostic = "failed to allocate octahedral prefilter constant buffers";
            return false;
        }
        auto& slotConstants = m_CapturePrefilterConstantSlots[prefilterSlotIdx];
        auto* prefilterPool = m_CapturePrefilterRing.GetActivePool();
        auto& prefilterSets = m_CapturePrefilterRing.GetActiveSets();
        if (!prefilterPool || prefilterSets.size() < ReflectionCaptureContract::MaxPrefilterMipCount * 4u) {
            if (outDiagnostic) *outDiagnostic = "octahedral prefilter descriptor ring slot unavailable";
            return false;
        }

        RHICommandBuffer commands;
        if (!commands.Init(m_Device->GetGraphicsQueue()) || !commands.Begin()) {
            if (outDiagnostic) *outDiagnostic = "failed to begin octahedral prefilter command buffer";
            return false;
        }
        RecordPrefilterTimestampStart(commands, 1u);

        commands.KeepAlive(sourceCubemap.AcquireLease());
        commands.KeepAlive(dstOctahedral.AcquireLease());
        commands.KeepAlive(m_CapturePrefilterPipelineLayout.AcquireLease());
        commands.KeepAlive(m_CapturePrefilterSampler.AcquireLease());
        commands.KeepAlive(prefilterPool->AcquireLease());

        if (!isAlreadyPrefiltered &&
            !RecordDownsampleCubeMips(commands, *prefilterPool, prefilterSets, slotConstants,
                                       sourceCubemap, srcResolution, srcMipCount, outDiagnostic)) {
            return false;
        }

        {
            RHITextureBarrier octWrite(dstOctahedral.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResourceStorage);
            octWrite.AfterStage = RHIPipelineStage::ComputeShader;
            octWrite.MipOffset = 0u;
            octWrite.MipNum = static_cast<uint16_t>(octMipCount);
            octWrite.LayerOffset = 0u;
            octWrite.LayerNum = 1u;
            octWrite.Planes = nri::PlaneBits::COLOR;
            RHIBarrierGroup writeGroup;
            writeGroup.AddTexture(octWrite);
            commands.PipelineBarrier(writeGroup);
        }

        nri::Descriptor* srcCubeSRV = sourceCubemap.GetSRV();
        if (!srcCubeSRV) {
            if (outDiagnostic) *outDiagnostic = "source cubemap SRV missing for octahedral prefilter";
            return false;
        }

        for (uint32_t mip = 0u; mip < octMipCount; ++mip) {
            const uint32_t dstFullSize = std::max(ReflectionCaptureContract::MinOctahedralMipSize, octMip0FullSize >> mip);
            const uint32_t dstInnerSize = dstFullSize - 2u;
            const float roughness = isAlreadyPrefiltered
                ? 0.0f
                : ReflectionCaptureContract::ComputePrefilterRoughness(mip, octMipCount);
            nri::Descriptor* dstMipUAV = dstOctahedral.GetMipUAV(mip);
            auto* texSet = prefilterSets[static_cast<size_t>(mip) * 4u + 2u];
            auto* storageSet = prefilterSets[static_cast<size_t>(mip) * 4u + 3u];
            auto& cb = slotConstants[ReflectionCaptureContract::MaxPrefilterMipCount + mip];
            if (!dstMipUAV || !texSet || !storageSet || !cb.IsValid()) {
                if (outDiagnostic) *outDiagnostic = "missing octahedral per-mip UAV or descriptor set";
                return false;
            }

            RHICubemapPrefilterConstants constants{};
            constants.Dims = glm::uvec4(dstFullSize, srcResolution, mip, srcMipCount);
            constants.Params = glm::vec4(
                roughness,
                static_cast<float>(ReflectionCaptureContract::DefaultPrefilterSampleCount),
                isAlreadyPrefiltered ? 1.0f : 0.0f,
                static_cast<float>(dstInnerSize));
            if (!cb.UpdateData(&constants, sizeof(constants)) ||
                !prefilterPool->UpdateTexture(texSet, 0, 0, srcCubeSRV) ||
                !prefilterPool->UpdateStorageTexture(storageSet, 0, 0, dstMipUAV)) {
                if (outDiagnostic) *outDiagnostic = "failed to update octahedral prefilter descriptors or constants";
                return false;
            }

            commands.KeepAlive(cb.AcquireLease());
            commands.SetPipeline(m_OctahedralPrefilterPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_CapturePrefilterPipelineLayout);
            commands.SetRootDescriptor(0, cb.GetCBV(), 0, nri::BindPoint::COMPUTE);
            prefilterPool->Bind(commands.GetNative());
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, texSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1, storageSet, nri::BindPoint::COMPUTE);
            const uint32_t innerGroups = (dstInnerSize + 7u) / 8u;
            commands.Dispatch(innerGroups, innerGroups, 1u);

            // Synchronize interior writes before mirrored 1-texel border fill reads interior texels.
            RHITextureBarrier uavSync(dstOctahedral.GetNative(),
                                      RHIResourceLayout::ShaderResourceStorage,
                                      RHIResourceLayout::ShaderResourceStorage);
            uavSync.BeforeStage = RHIPipelineStage::ComputeShader;
            uavSync.AfterStage = RHIPipelineStage::ComputeShader;
            uavSync.MipOffset = static_cast<uint16_t>(mip);
            uavSync.MipNum = 1u;
            uavSync.LayerOffset = 0u;
            uavSync.LayerNum = 1u;
            uavSync.Planes = nri::PlaneBits::COLOR;
            RHIBarrierGroup syncGroup;
            syncGroup.AddTexture(uavSync);
            commands.PipelineBarrier(syncGroup);

            commands.SetPipeline(m_OctahedralBorderPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_CapturePrefilterPipelineLayout);
            commands.SetRootDescriptor(0, cb.GetCBV(), 0, nri::BindPoint::COMPUTE);
            prefilterPool->Bind(commands.GetNative());
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, texSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1, storageSet, nri::BindPoint::COMPUTE);
            const uint32_t fullGroups = (dstFullSize + 7u) / 8u;
            commands.Dispatch(fullGroups, fullGroups, 1u);

            if (!commands.IsRecording()) {
                if (outDiagnostic) *outDiagnostic = "octahedral prefilter dispatch recording failed";
                return false;
            }
        }

        {
            RHITextureBarrier octRead(dstOctahedral.GetNative(), RHIResourceLayout::ShaderResourceStorage, RHIResourceLayout::ShaderResource);
            octRead.BeforeStage = RHIPipelineStage::ComputeShader;
            octRead.AfterStage = RHIPipelineStage::FragmentShader | RHIPipelineStage::ComputeShader;
            octRead.MipOffset = 0u;
            octRead.MipNum = static_cast<uint16_t>(octMipCount);
            octRead.LayerOffset = 0u;
            octRead.LayerNum = 1u;
            octRead.Planes = nri::PlaneBits::COLOR;
            RHIBarrierGroup readGroup;
            readGroup.AddTexture(octRead);
            commands.PipelineBarrier(readGroup);
        }

        RecordPrefilterTimestampEnd(commands, 1u);
        if (!commands.End() || !commands.Submit()) {
            if (outDiagnostic) *outDiagnostic = "octahedral prefilter command submit failed";
            return false;
        }
        m_CaptureLastCompletion = m_Device->GetLastSubmittedToken();
        m_CapturePrefilterRing.StampActiveCompletion(m_CaptureLastCompletion);
        MarkPrefilterTimestampSubmitted(1u, m_CaptureLastCompletion);
        return static_cast<bool>(m_CaptureLastCompletion);
    }

    std::string CaptureCoordinator::ResolveDynamicProbeKey(const RenderReflectionProbe& probe) {
        if (probe.StableUUID != 0) {
            return "dynamic:uuid:" + std::to_string(static_cast<uint64_t>(probe.StableUUID));
        }
        if (probe.EntityID != 0) {
            return "dynamic:entity:" + std::to_string(probe.EntityID);
        }
        const auto px = std::bit_cast<uint32_t>(probe.Position.x);
        const auto py = std::bit_cast<uint32_t>(probe.Position.y);
        const auto pz = std::bit_cast<uint32_t>(probe.Position.z);
        return "dynamic:anon:" + std::to_string(px) + ":" + std::to_string(py) + ":" + std::to_string(pz);
    }

    std::string CaptureCoordinator::ResolveDynamicProbeKey(uint64_t entityID, UUID stableUUID) {
        RenderReflectionProbe key{};
        key.EntityID = entityID;
        key.StableUUID = stableUUID;
        return ResolveDynamicProbeKey(key);
    }

    std::string CaptureCoordinator::ResolvePlanarReflectorKey(const RenderPlanarReflector& reflector) {
        if (reflector.StableUUID != 0) {
            return "planar:uuid:" + std::to_string(static_cast<uint64_t>(reflector.StableUUID));
        }
        if (reflector.EntityID != 0) {
            return "planar:entity:" + std::to_string(reflector.EntityID);
        }
        const auto px = std::bit_cast<uint32_t>(reflector.Position.x);
        const auto py = std::bit_cast<uint32_t>(reflector.Position.y);
        const auto pz = std::bit_cast<uint32_t>(reflector.Position.z);
        return "planar:anon:" + std::to_string(px) + ":" + std::to_string(py) + ":" + std::to_string(pz);
    }

    std::string CaptureCoordinator::ResolvePlanarReflectorKey(uint64_t entityID, UUID stableUUID) {
        RenderPlanarReflector key{};
        key.EntityID = entityID;
        key.StableUUID = stableUUID;
        return ResolvePlanarReflectorKey(key);
    }

    bool CaptureCoordinator::WaitForDeviceToken(RHICompletionToken& token) {
        if (token) {
            if (m_Device && token.Epoch == m_Device->GetEpoch()) {
                if (!m_Device->WaitForCompletion(token)) return false;
            } else {
                return false;
            }
            token = {};
        }
        return true;
    }

    uint64_t CaptureCoordinator::EffectiveDynamicCaptureBudgetBytes(const SceneRenderSettings& settings) const {
        if (m_HasDynamicCaptureBudgetOverride) {
            return m_DynamicCaptureBudgetOverrideBytes;
        }
        return settings.ReflectionCaptureCacheBudgetBytes;
    }

    void CaptureCoordinator::SetDynamicReflectionCaptureCacheBudget(uint64_t budgetBytes) {
        m_HasDynamicCaptureBudgetOverride = true;
        m_DynamicCaptureBudgetOverrideBytes = budgetBytes;
    }

    void CaptureCoordinator::ClearDynamicCaptureBudgetOverride() {
        m_HasDynamicCaptureBudgetOverride = false;
        m_DynamicCaptureBudgetOverrideBytes = 0;
    }

    void CaptureCoordinator::RequestDynamicReflectionCapture(const std::string& probeKey) {
        m_DynamicViewCache->ManualRequests[probeKey] = true;
        m_DynamicViewCache->FailedRevisions.erase(probeKey);
        if (auto it = m_DynamicViewCache->Statuses.find(probeKey); it != m_DynamicViewCache->Statuses.end()) {
            it->second.ManualRefreshRequired = false;
            it->second.Failed = false;
            it->second.Pending = true;
            it->second.State = DynamicCaptureLifecycleState::Pending;
            it->second.LastDiagnostic = "DYNAMIC_PROBE_PENDING: manual capture requested";
        }
    }

    void CaptureCoordinator::InvalidateDynamicReflectionProbe(const std::string& probeKey, const std::string& reason) {
        m_DynamicViewCache->Invalidations[probeKey] = reason.empty() ? std::string("manual_invalidation") : reason;
        m_DynamicViewCache->FailedRevisions.erase(probeKey);
        m_DynamicViewCache->Pending.erase(probeKey);
        if (auto it = m_DynamicViewCache->Statuses.find(probeKey); it != m_DynamicViewCache->Statuses.end()) {
            it->second.Stale = true;
            it->second.Pending = false;
            it->second.CompletedFaces = 0;
            if (it->second.HasGeneration) {
                it->second.State = DynamicCaptureLifecycleState::Stale;
            }
            it->second.LastDiagnostic = reason;
        }
    }

    std::shared_ptr<const DynamicReflectionProbeGeneration> CaptureCoordinator::GetDynamicReflectionProbe(
        const std::string& probeKey) const {
        const auto it = m_DynamicViewCache->Captures.find(probeKey);
        if (it == m_DynamicViewCache->Captures.end() || !it->second) {
            return nullptr;
        }
        const uint64_t epoch = m_Device ? m_Device->GetEpoch() : 0;
        if (!it->second->IsValidForDevice(epoch)) {
            return nullptr;
        }
        return it->second;
    }

    std::optional<DynamicReflectionProbeStatus> CaptureCoordinator::GetDynamicReflectionProbeStatus(
        const std::string& probeKey) const {
        const auto it = m_DynamicViewCache->Statuses.find(probeKey);
        if (it == m_DynamicViewCache->Statuses.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    DynamicReflectionCaptureCacheStats CaptureCoordinator::GetDynamicReflectionCaptureCacheStats() const {
        DynamicReflectionCaptureCacheStats stats;
        stats.BudgetBytes = m_HasDynamicCaptureBudgetOverride
            ? m_DynamicCaptureBudgetOverrideBytes : m_DynamicViewCache->BudgetBytes;
        stats.EvictionCount = m_DynamicViewCache->EvictionCount;
        stats.LRUClock = m_CaptureLRUClock;
        stats.LastScheduledProbes = m_DynamicViewCache->LastScheduledProbes;
        stats.LastScheduledFaces = m_DynamicViewCache->LastScheduledFaces;

        const uint64_t epoch = m_Device ? m_Device->GetEpoch() : 0;
        for (const auto& [key, gen] : m_DynamicViewCache->Captures) {
            if (gen && gen->IsValidForDevice(epoch)) {
                ++stats.CachedProbeCount;
                stats.UsedBytes += gen->CachedBytes;
            }
        }
        for (const auto& [key, job] : m_DynamicViewCache->Pending) {
            (void)key;
            if (!job) continue;
            ++stats.PendingJobCount;
            stats.UsedBytes += job->EstimatedCacheBytes;
        }
        for (const auto& [key, status] : m_DynamicViewCache->Statuses) {
            (void)key;
            if (status.Stale) ++stats.StaleProbeCount;
            if (status.Failed) ++stats.FailedProbeCount;
        }
        return stats;
    }

    OctahedralPrefilterStats CaptureCoordinator::GetOctahedralPrefilterStats() const {
        OctahedralPrefilterStats out{};
        if (m_Device) {
            m_Device->PollCompletedSubmissions();
            ResolvePrefilterTimestampSlot(0u);
            ResolvePrefilterTimestampSlot(1u);
        }
        out.LastCubemapPrefilterMs = m_LastPrefilterGpuMs[0];
        out.LastOctahedralPrefilterMs = m_LastPrefilterGpuMs[1];
        if (!m_DynamicViewCache) {
            return out;
        }
        const uint64_t epoch = m_Device ? m_Device->GetEpoch() : 0;
        for (const auto& [key, gen] : m_DynamicViewCache->Captures) {
            (void)key;
            if (!gen || !gen->IsValidForDevice(epoch)) {
                continue;
            }
            if (gen->EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral) {
                ++out.OctahedralProbeCount;
                out.TotalOctahedralBytes += gen->ResidentBytes;
                const uint64_t eqCubeBytes = ReflectionCaptureContract::EstimateCubemapTextureBytes(
                    gen->Resolution, gen->MipCount, nri::Format::RGBA16_SFLOAT);
                if (eqCubeBytes > gen->ResidentBytes) {
                    out.SavedVsCubemapBytes += (eqCubeBytes - gen->ResidentBytes);
                }
            } else if (!gen->FallbackReason.empty()) {
                ++out.CubemapFallbackCount;
            }
        }
        return out;
    }

    const DynamicReflectionCaptureResult& CaptureCoordinator::GetLastDynamicCaptureResult() const {
        return m_DynamicViewCache->LastResult;
    }

    void CaptureCoordinator::ClearDynamicReflectionProbes() {
        WaitForDeviceToken(m_PlanarLastCompletion);
        m_PlanarLastCompletion = {};
        m_PlanarRenderSucceeded = false;
        m_PlanarSession = {};
        m_PlanarScratchViewTargets.reset();
        m_PlanarViewCache->LastResult = {};
        ClearPlanarReflectionCaptures();
        WaitForDeviceToken(m_CaptureLastCompletion);
        for (auto& slot : m_PrefilterTimestampSlots) {
            WaitForDeviceToken(slot.PendingCompletion);
            slot.PendingCompletion = {};
            slot.Pending = false;
        }
        m_CaptureLastCompletion = {};
        m_DynamicViewCache->Captures.clear();
        m_DynamicViewCache->Pending.clear();
        m_DynamicViewCache->Statuses.clear();
        m_DynamicViewCache->ManualRequests.clear();
        m_DynamicViewCache->Invalidations.clear();
        m_DynamicViewCache->FailedRevisions.clear();
        if (m_Env) {
            m_Env->ClearActiveProbes();
        }
        m_DynamicViewCache->SceneInstanceID = 0;
        m_DynamicViewCache->SceneLifetimeEpoch = 0;
        m_DynamicViewCache->LastScheduledProbes = 0;
        m_DynamicViewCache->LastScheduledFaces = 0;
        m_DynamicViewCache->LastResult = {};
    }

    void CaptureCoordinator::RequestPlanarReflectionCapture(const std::string& reflectorKey) {
        m_PlanarViewCache->ManualRequests[reflectorKey] = true;
        m_PlanarViewCache->FailedRevisions.erase(reflectorKey);
        if (auto it = m_PlanarViewCache->Statuses.find(reflectorKey); it != m_PlanarViewCache->Statuses.end()) {
            it->second.ManualRefreshRequired = false;
            it->second.Failed = false;
            it->second.LastDiagnostic = "PLANAR_CAPTURE_REQUESTED";
        }
    }

    void CaptureCoordinator::InvalidatePlanarReflection(const std::string& reflectorKey, const std::string& reason) {
        const std::string diag = reason.empty() ? std::string("manual_invalidation") : reason;
        m_PlanarViewCache->Invalidations[reflectorKey] = diag;
        m_PlanarViewCache->FailedRevisions.erase(reflectorKey);
        if (auto it = m_PlanarViewCache->Statuses.find(reflectorKey); it != m_PlanarViewCache->Statuses.end()) {
            it->second.Stale = true;
            if (it->second.HasCapture) {
                it->second.State = PlanarCaptureLifecycleState::Stale;
            }
            it->second.LastDiagnostic = diag;
        }
    }

    std::optional<PlanarReflectionCaptureStatus> CaptureCoordinator::GetPlanarReflectionStatus(
        const std::string& reflectorKey) const {
        const auto it = m_PlanarViewCache->Statuses.find(reflectorKey);
        if (it == m_PlanarViewCache->Statuses.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    PlanarReflectionCacheStats CaptureCoordinator::GetPlanarReflectionCacheStats() const {
        PlanarReflectionCacheStats stats = m_PlanarViewCache->Stats;
        stats.ActiveEntries = static_cast<uint32_t>(m_PlanarViewCache->Published.size());
        stats.StaleEntries = 0;
        stats.FailedEntries = 0;
        for (const auto& [key, status] : m_PlanarViewCache->Statuses) {
            (void)key;
            if (status.Failed) {
                ++stats.FailedEntries;
            } else if (status.Stale) {
                ++stats.StaleEntries;
            }
        }
        return stats;
    }

    void CaptureCoordinator::ClearPlanarReflectionCaptures() {
        WaitForDeviceToken(m_PlanarLastCompletion);
        m_PlanarLastCompletion = {};
        for (auto& slot : m_PlanarScratchSlots) {
            WaitForDeviceToken(slot.LastCompletion);
            slot.Color.Shutdown();
            slot.Depth.Shutdown();
            slot.LastCompletion = {};
        }
        m_ActivePlanarScratchSlot = 0;
        m_PlanarViewCache->Published.clear();
        m_PlanarViewCache->Statuses.clear();
        m_PlanarViewCache->ManualRequests.clear();
        m_PlanarViewCache->Invalidations.clear();
        m_PlanarViewCache->FailedRevisions.clear();
        m_PlanarViewCache->SceneInstanceID = 0;
        m_PlanarViewCache->SceneLifetimeEpoch = 0;
        m_PlanarViewCache->Stats = {};
        m_PlanarViewCache->Resolve = {};
    }

    const PlanarReflectionCaptureResult& CaptureCoordinator::GetLastPlanarCaptureResult() const {
        return m_PlanarViewCache->LastResult;
    }

    const CaptureCoordinator::ActivePlanarResolveState& CaptureCoordinator::GetPlanarResolveState() const {
        return m_PlanarViewCache->Resolve;
    }

    bool CaptureCoordinator::IsCaptureFeedbackTexture(const RHITexture& texture) const {
        if (m_PlanarSession.Active &&
            m_PlanarSession.TargetColor &&
            m_PlanarSession.TargetColor->GetNative() == texture.GetNative()) {
            return true;
        }
        if (!m_CaptureSession.Active) return false;
        if (m_CaptureSession.CandidateCubemap && m_CaptureSession.CandidateCubemap->GetNative() == texture.GetNative()) return true;
        for (const auto& handle : m_DynamicCaptureTextures) {
            if (handle == texture.GetHandle()) return true;
        }
        return false;
    }

    void CaptureCoordinator::FillCaptureFeedbackHandles(const nri::Texture*& outPlanarTargetColor,
                                                        const nri::Texture*& outCaptureCandidateCubemap,
                                                        std::span<const RHIResourceHandle>& outDynamicHandles) const {
        outPlanarTargetColor = (m_PlanarSession.Active && m_PlanarSession.TargetColor)
            ? m_PlanarSession.TargetColor->GetNative() : nullptr;
        outCaptureCandidateCubemap = (m_CaptureSession.Active && m_CaptureSession.CandidateCubemap)
            ? m_CaptureSession.CandidateCubemap->GetNative() : nullptr;
        outDynamicHandles = m_CaptureSession.Active
            ? std::span<const RHIResourceHandle>(m_DynamicCaptureTextures.data(), m_DynamicCaptureTextures.size())
            : std::span<const RHIResourceHandle>{};
    }

    bool CaptureCoordinator::HasDynamicSceneMatch(const RenderWorld::SceneIdentity& probeSource) const {
        return probeSource.Instance != 0 &&
               probeSource.Instance == m_DynamicViewCache->SceneInstanceID &&
               probeSource.LifetimeEpoch == m_DynamicViewCache->SceneLifetimeEpoch;
    }

    ReflectionPublication CaptureCoordinator::LookupDynamicProbeForPublication(
        const std::string& probeKey,
        const RenderReflectionProbe& cand,
        uint64_t currentEpoch,
        bool canReadDynamicProbes,
        const std::optional<RenderWorld::SceneIdentity>& probeSource,
        std::shared_ptr<RHITexture>& outResolvedTexture,
        ReflectionProbePublication& outEntryPub) {
        if (!canReadDynamicProbes) {
            outEntryPub.Diagnostic = "dynamic_probe_unavailable: no published capture for this view's scene";
            return {};
        }
        std::shared_ptr<DynamicReflectionProbeGeneration> dynamicProbe;
        if (const auto probeIt = m_DynamicViewCache->Captures.find(probeKey);
            probeIt != m_DynamicViewCache->Captures.end() &&
            probeIt->second &&
            probeIt->second->IsValidForDevice(currentEpoch)) {
            dynamicProbe = probeIt->second;
        }

        if (const auto statusIt = m_DynamicViewCache->Statuses.find(probeKey);
            statusIt != m_DynamicViewCache->Statuses.end()) {
            outEntryPub.CapturePending = statusIt->second.Pending;
            outEntryPub.CaptureStale = statusIt->second.Stale;
            outEntryPub.CaptureFailed = statusIt->second.Failed;
            outEntryPub.CaptureCompletedFaces = statusIt->second.CompletedFaces;
            outEntryPub.CaptureTotalFaces = statusIt->second.TotalFaces;
            outEntryPub.Diagnostic = statusIt->second.LastDiagnostic;
            if (dynamicProbe && !probeSource) {
                statusIt->second.LastUsedSequence = dynamicProbe->LastUsedSequence;
            }
        } else {
            outEntryPub.CaptureTotalFaces = ReflectionCaptureContract::FaceCount;
            outEntryPub.CapturePending = (cand.CaptureMode == ReflectionProbeCaptureMode::Automatic);
        }

        std::shared_ptr<RHITexture> activeTex;
        if (dynamicProbe) {
            activeTex = (dynamicProbe->EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral)
                ? dynamicProbe->Octahedral
                : dynamicProbe->Cubemap;
        }
        if (activeTex && activeTex->IsValid() && !IsCaptureFeedbackTexture(*activeTex)) {
            outResolvedTexture = activeTex;
            outEntryPub.Ready = true;
            outEntryPub.PrefilterGeneration = activeTex->GetHandle();
            outEntryPub.ActiveGenerationID = dynamicProbe->GenerationID;
            if (!dynamicProbe->FallbackReason.empty() && !outEntryPub.CapturePending &&
                !outEntryPub.CaptureStale && !outEntryPub.CaptureFailed) {
                outEntryPub.Diagnostic = dynamicProbe->FallbackReason;
            } else if (!outEntryPub.CapturePending && !outEntryPub.CaptureStale && !outEntryPub.CaptureFailed) {
                outEntryPub.Diagnostic.clear();
            }
        } else if (outEntryPub.Diagnostic.empty()) {
            outEntryPub.Diagnostic = m_DynamicViewCache->LastResult.Diagnostic.empty()
                ? "dynamic probe cubemap not captured"
                : m_DynamicViewCache->LastResult.Diagnostic;
        }
        return {};
    }

    void CaptureCoordinator::MarkDynamicProbeUsed(const std::string& probeKey) {
        if (const auto probeIt = m_DynamicViewCache->Captures.find(probeKey);
            probeIt != m_DynamicViewCache->Captures.end() && probeIt->second) {
            probeIt->second->LastUsedSequence = ++m_CaptureLRUClock;
            if (auto statusIt = m_DynamicViewCache->Statuses.find(probeKey);
                statusIt != m_DynamicViewCache->Statuses.end()) {
                statusIt->second.LastUsedSequence = probeIt->second->LastUsedSequence;
            }
        }
    }

    std::shared_ptr<RHITexture> CaptureCoordinator::GetDynamicProbeCubemapForSlot(
        const std::string& probeKey, uint64_t currentEpoch) const {
        return GetDynamicProbeTextureForSlot(probeKey, currentEpoch);
    }

    std::shared_ptr<RHITexture> CaptureCoordinator::GetDynamicProbeTextureForSlot(
        const std::string& probeKey,
        uint64_t currentEpoch,
        ReflectionProbeStorageMode* outMode,
        uint32_t* outOctMip0Size,
        uint64_t* outResidentBytes,
        uint64_t* outEquivalentCubeBytes,
        std::string* outFallbackReason) const {
        if (outMode) *outMode = ReflectionProbeStorageMode::Cubemap;
        if (outOctMip0Size) *outOctMip0Size = 0u;
        if (outResidentBytes) *outResidentBytes = 0ull;
        if (outEquivalentCubeBytes) *outEquivalentCubeBytes = 0ull;
        if (outFallbackReason) outFallbackReason->clear();

        if (const auto probeIt = m_DynamicViewCache->Captures.find(probeKey);
            probeIt != m_DynamicViewCache->Captures.end() &&
            probeIt->second &&
            probeIt->second->IsValidForDevice(currentEpoch)) {
            const auto& gen = probeIt->second;
            if (outMode) *outMode = gen->EffectiveStorageMode;
            if (outOctMip0Size) *outOctMip0Size = gen->OctahedralMip0Size;
            if (outResidentBytes) *outResidentBytes = gen->ResidentBytes;
            if (outEquivalentCubeBytes) {
                *outEquivalentCubeBytes = ReflectionCaptureContract::EstimateCubemapTextureBytes(
                    gen->Resolution, gen->MipCount, nri::Format::RGBA16_SFLOAT);
            }
            if (outFallbackReason) *outFallbackReason = gen->FallbackReason;
            return (gen->EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral)
                ? gen->Octahedral
                : gen->Cubemap;
        }
        return nullptr;
    }

    ReflectionCaptureDomainStamps CaptureCoordinator::ComputeDynamicCaptureDomainStamps(
        const RenderWorld& world,
        const RenderReflectionProbe& probe,
        const SceneRenderSettings& settings) const {
        struct MemoEvalCtx {
            CaptureFrameMemo* Memo;
        } evalCtx{m_ActiveCaptureMemo};

        const auto evalPathFileTimeHash = [](void* rawCtx, const std::string& path) -> uint64_t {
            auto* ctx = static_cast<MemoEvalCtx*>(rawCtx);
            if (ctx->Memo) {
                if (const auto it = ctx->Memo->PathFileTimeHashes.find(path);
                    it != ctx->Memo->PathFileTimeHashes.end()) {
                    return it->second;
                }
            }
            uint64_t fh = kFNVOffset;
            MixText(fh, path);
            if (!path.empty()) {
                const auto resolved = FileSystem::ResolveAssetPath(PathFromUtf8(path));
                const auto stat = FileSystem::StatFile(resolved);
                MixVal(fh, stat.Exists, stat.IsRegularFile, stat.Size, stat.LastWriteTicks, stat.WriteRevision);
            }
            if (ctx->Memo) {
                ctx->Memo->PathFileTimeHashes.emplace(path, fh);
            }
            return fh;
        };

        ReflectionCaptureDomainStamps stamps{};
        stamps.TransformStamp = kFNVOffset;
        stamps.GeometryStamp = kFNVOffset;
        stamps.MaterialStamp = kFNVOffset;
        stamps.LightingStamp = kFNVOffset;
        stamps.AssetStamp = kFNVOffset;
        stamps.SettingsStamp = kFNVOffset;
        stamps.SceneRevision = world.SceneRevision;
        stamps.SceneInstanceID = world.SceneInstanceID;
        stamps.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        stamps.DeviceEpoch = m_Device ? m_Device->GetEpoch() : 0ull;

        MixVal(stamps.TransformStamp,
            probe.EntityID,
            static_cast<uint64_t>(probe.StableUUID),
            probe.Position,
            probe.BoxOffset,
            probe.BoxExtents,
            probe.Radius,
            probe.Shape,
            probe.WorldTransform,
            probe.ParallaxCorrected);

        MixVal(stamps.SettingsStamp,
            probe.CaptureResolution,
            probe.CaptureNearPlane,
            probe.CaptureFarPlane,
            probe.CaptureShadows,
            static_cast<uint8_t>(probe.CaptureMode),
            static_cast<uint8_t>(probe.StorageMode),
            static_cast<uint8_t>(settings.ProbeStorageMode),
            probe.Intensity);

        HashLightingAndSkyDomain(stamps, world, settings, m_Env, m_SkyboxPass, evalPathFileTimeHash, &evalCtx);

        const uint64_t sourceGeneration = FileSystem::GetSourceGeneration();
        const uint64_t fastDigest = (world.SceneInstanceID != 0 && m_DynamicViewCache)
            ? ComputeCaptureWorldMeshFastDigest(world, 0, UUID(0))
            : 0ull;
        bool dynamicMeshCacheHit = false;
        if (world.SceneInstanceID != 0 && m_DynamicViewCache && m_CustomProgramCache) {
            const auto& cached = m_DynamicViewCache->WorldMeshStampCache;
            if (cached.Valid &&
                cached.SceneInstanceID == world.SceneInstanceID &&
                cached.SceneLifetimeEpoch == world.SceneLifetimeEpoch &&
                cached.SceneRevision == world.SceneRevision &&
                cached.ViewSceneRevision == world.ViewSceneRevision &&
                cached.DeviceEpoch == stamps.DeviceEpoch &&
                cached.SourceGeneration == sourceGeneration &&
                cached.MeshCount == world.Meshes.size() &&
                cached.SkinCount == world.Skins.size() &&
                cached.DecalCount == world.Decals.size() &&
                cached.FastDigest == fastDigest) {
                bool assetsValid = true;
                for (size_t i = 0; i < world.Meshes.size(); ++i) {
                    if (world.Meshes[i].Material.RHIMaterialAsset.get() != cached.MaterialPtrs[i]) {
                        assetsValid = false;
                        break;
                    }
                }
                if (assetsValid) {
                    for (const auto& [path, expectedStat] : cached.AssetFileStats) {
                        const auto stat = FileSystem::StatFile(FileSystem::ResolveAssetPath(PathFromUtf8(path)));
                        if (stat.Exists != expectedStat.Exists ||
                            stat.IsRegularFile != expectedStat.IsRegularFile ||
                            stat.Size != expectedStat.Size ||
                            stat.LastWriteTicks != expectedStat.LastWriteTicks ||
                            stat.WriteRevision != expectedStat.WriteRevision) {
                            assetsValid = false;
                            break;
                        }
                    }
                }
                if (assetsValid) {
                    for (const auto& [key, expectedFp] : cached.CustomFingerprints) {
                        if (m_CustomProgramCache->ComputeFingerprint(key) != expectedFp) {
                            assetsValid = false;
                            break;
                        }
                    }
                }
                if (assetsValid) {
                    stamps.GeometryStamp = cached.GeometryStamp;
                    stamps.MaterialStamp = cached.MaterialStamp;
                    stamps.AssetStamp ^= cached.WorldAssetStamp;
                    stamps.AssetStamp *= kFNVPrime;
                    dynamicMeshCacheHit = true;
                }
            }
        }

        if (!dynamicMeshCacheHit) {
            const uint64_t assetBaseStamp = stamps.AssetStamp;
            uint64_t worldMeshAssetStamp = kFNVOffset;
            std::vector<std::string> trackedPaths;
            std::vector<CustomProgramKey> trackedCustomKeys;
            MixVal(stamps.GeometryStamp, world.Meshes.size(), world.Skins.size(), world.Decals.size());
            MixVal(stamps.MaterialStamp, world.Meshes.size());
            for (const auto& mesh : world.Meshes) {
                const int builtinVal = mesh.BuiltinId ? static_cast<int>(*mesh.BuiltinId) : -1;
                MixVal(stamps.GeometryStamp,
                    mesh.EntityID,
                    static_cast<uint64_t>(mesh.StableUUID),
                    mesh.WorldTransform,
                    mesh.CastsShadows,
                    mesh.DecalReceiverMask,
                    mesh.MeshSourceUUID,
                    builtinVal);
                MixText(stamps.GeometryStamp, mesh.MeshURI);

                uint64_t surfaceGen = 0;
                const std::vector<std::string>* cachedTexPaths = nullptr;
                std::vector<std::string> localTexPaths;
                if (m_ActiveCaptureMemo && mesh.Material.RHIMaterialAsset && mesh.Material.ContentRevision == 0) {
                    const auto* rhiPtr = mesh.Material.RHIMaterialAsset.get();
                    if (const auto it = m_ActiveCaptureMemo->AuthoredMaterialCache.find(rhiPtr);
                        it != m_ActiveCaptureMemo->AuthoredMaterialCache.end()) {
                        surfaceGen = it->second.Generation;
                        cachedTexPaths = &it->second.TexturePaths;
                    } else {
                        const auto resolved = MaterialResolver::Resolve(mesh.Material);
                        CaptureMaterialSummary summary;
                        summary.Generation = resolved.Generation;
                        summary.TexturePaths.reserve(resolved.Textures.size());
                        for (const auto& b : resolved.Textures) summary.TexturePaths.push_back(b.Path);
                        auto [insIt, _] = m_ActiveCaptureMemo->AuthoredMaterialCache.emplace(rhiPtr, std::move(summary));
                        surfaceGen = insIt->second.Generation;
                        cachedTexPaths = &insIt->second.TexturePaths;
                    }
                } else {
                    const auto resolved = MaterialResolver::Resolve(mesh.Material);
                    surfaceGen = resolved.Generation;
                    localTexPaths.reserve(resolved.Textures.size());
                    for (const auto& b : resolved.Textures) localTexPaths.push_back(b.Path);
                    cachedTexPaths = &localTexPaths;
                }
                MixVal(stamps.MaterialStamp,
                    mesh.EntityID,
                    surfaceGen,
                    static_cast<uint64_t>(mesh.Material.MaterialUUID),
                    mesh.Material.AlbedoColor,
                    mesh.Material.SecondaryColor,
                    mesh.Material.TileScale,
                    mesh.Material.PatternMode,
                    mesh.Material.Roughness,
                    mesh.Material.Metallic,
                    mesh.Material.Emission,
                    mesh.Material.UVScale,
                    mesh.Material.UVOffset,
                    mesh.Material.AO,
                    mesh.Material.UseAlbedoMap,
                    mesh.Material.UseCustomShader,
                    mesh.Material.UseMaterialGraph,
                    mesh.Material.SheenEnabled,
                    mesh.Material.SheenColor,
                    mesh.Material.SheenRoughness,
                    mesh.Material.SubsurfaceEnabled,
                    mesh.Material.SubsurfaceColor,
                    mesh.Material.SubsurfaceRadius,
                    mesh.Material.AbsorptionEnabled,
                    mesh.Material.AbsorptionColor,
                    mesh.Material.Dispersion);
                MixText(stamps.MaterialStamp, mesh.Material.MaterialPath);
                MixText(stamps.MaterialStamp, mesh.Material.CustomShaderPath);
                for (const auto& ov : mesh.Material.GraphOverrides) {
                    MixText(stamps.MaterialStamp, ov.Name);
                    MixVal(stamps.MaterialStamp, ov.Type, ov.Value);
                }

                for (const auto& texPath : *cachedTexPaths) {
                    MixText(stamps.MaterialStamp, texPath);
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, texPath));
                    if (!texPath.empty()) trackedPaths.push_back(texPath);
                }

                const auto view = mesh.NativeView ? mesh.NativeView : mesh.NativeMesh ? mesh.NativeMesh->CaptureView() : nullptr;
                const auto handle = view ? view->GetVertexHandle() : RHIResourceHandle{};
                MixVal(worldMeshAssetStamp, handle.Epoch, handle.Slot, handle.Generation);
                const auto indices = view ? view->GetIndexHandle() : RHIResourceHandle{};
                MixVal(worldMeshAssetStamp, indices.Epoch, indices.Slot, indices.Generation);

                MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, mesh.Material.CustomShaderPath));
                if (!mesh.Material.CustomShaderPath.empty()) trackedPaths.push_back(mesh.Material.CustomShaderPath);
                if (mesh.Material.UseMaterialGraph && !mesh.Material.MaterialPath.empty() &&
                    mesh.Material.MaterialPath != "__studio_private_preview__") {
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, mesh.Material.MaterialPath));
                    trackedPaths.push_back(mesh.Material.MaterialPath);
                    if (m_CustomProgramCache) {
                        const auto fp = m_CustomProgramCache->ComputeMaterialGraphFingerprint(
                            mesh.Material.MaterialPath, m_Device ? m_Device->GetBackend() : RHIType::None);
                        MixText(worldMeshAssetStamp, fp);
                    }
                }
                if (mesh.Material.UseCustomShader && !mesh.Material.CustomShaderPath.empty() && m_CustomProgramCache) {
                    CustomProgramKey key;
                    key.ShaderPath = PathToUtf8(FileSystem::ResolveAssetPath(PathFromUtf8(mesh.Material.CustomShaderPath)).lexically_normal());
                    key.Backend = m_Device ? m_Device->GetBackend() : RHIType::None;
                    std::string fp;
                    if (m_ActiveCaptureMemo) {
                        if (const auto fpIt = m_ActiveCaptureMemo->CustomFingerprints.find(key);
                            fpIt != m_ActiveCaptureMemo->CustomFingerprints.end()) {
                            fp = fpIt->second;
                        } else {
                            fp = m_CustomProgramCache->ComputeFingerprint(key);
                            m_ActiveCaptureMemo->CustomFingerprints.emplace(key, fp);
                        }
                    } else {
                        fp = m_CustomProgramCache->ComputeFingerprint(key);
                    }
                    MixText(worldMeshAssetStamp, fp);
                    trackedCustomKeys.push_back(key);
                }
                for (const auto& property : mesh.Material.CustomProperties) {
                    MixText(stamps.MaterialStamp, property.Desc.Name);
                    MixVal(stamps.MaterialStamp, property.FloatVal, property.Vec4Val, property.IntVal, property.BoolVal);
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, property.TexturePath));
                    if (!property.TexturePath.empty()) trackedPaths.push_back(property.TexturePath);
                }
            }

            for (const auto& skin : world.Skins) {
                MixSkinCaptureIdentity(stamps.GeometryStamp, stamps.MaterialStamp, skin);
            }
            for (const auto& decal : world.Decals) {
                MixDecalCaptureIdentity(
                    stamps.GeometryStamp, stamps.MaterialStamp, worldMeshAssetStamp,
                    decal, evalPathFileTimeHash, &evalCtx, trackedPaths);
            }

            stamps.AssetStamp = assetBaseStamp;
            stamps.AssetStamp ^= worldMeshAssetStamp;
            stamps.AssetStamp *= kFNVPrime;

            if (world.SceneInstanceID != 0 && m_DynamicViewCache && m_CustomProgramCache) {
                auto& cached = m_DynamicViewCache->WorldMeshStampCache;
                cached.Valid = true;
                cached.SceneInstanceID = world.SceneInstanceID;
                cached.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
                cached.SceneRevision = world.SceneRevision;
                cached.ViewSceneRevision = world.ViewSceneRevision;
                cached.DeviceEpoch = stamps.DeviceEpoch;
                cached.SourceGeneration = sourceGeneration;
                cached.ExcludeEntityID = 0;
                cached.ExcludeUUID = 0;
                cached.MeshCount = world.Meshes.size();
                cached.SkinCount = world.Skins.size();
                cached.DecalCount = world.Decals.size();
                cached.FastDigest = fastDigest;
                cached.MaterialPtrs.resize(world.Meshes.size());
                for (size_t i = 0; i < world.Meshes.size(); ++i) cached.MaterialPtrs[i] = world.Meshes[i].Material.RHIMaterialAsset.get();
                std::sort(trackedPaths.begin(), trackedPaths.end());
                trackedPaths.erase(std::unique(trackedPaths.begin(), trackedPaths.end()), trackedPaths.end());
                cached.AssetFileStats.clear();
                cached.AssetFileStats.reserve(trackedPaths.size());
                for (const auto& p : trackedPaths) {
                    cached.AssetFileStats.emplace_back(p, FileSystem::StatFile(FileSystem::ResolveAssetPath(PathFromUtf8(p))));
                }
                cached.CustomFingerprints.clear();
                for (const auto& key : trackedCustomKeys) {
                    if (std::none_of(cached.CustomFingerprints.begin(), cached.CustomFingerprints.end(),
                            [&](const auto& item) { return item.first == key; })) {
                        cached.CustomFingerprints.emplace_back(key, m_CustomProgramCache->ComputeFingerprint(key));
                    }
                }
                cached.GeometryStamp = stamps.GeometryStamp;
                cached.MaterialStamp = stamps.MaterialStamp;
                cached.WorldAssetStamp = worldMeshAssetStamp;
            }
        }

        stamps.CombinedStamp = kFNVOffset;
        MixVal(stamps.CombinedStamp,
            stamps.TransformStamp,
            stamps.SceneRevision,
            stamps.SceneInstanceID,
            stamps.SceneLifetimeEpoch,
            stamps.GeometryStamp,
            stamps.MaterialStamp,
            stamps.LightingStamp,
            stamps.AssetStamp,
            stamps.SettingsStamp,
            stamps.DeviceEpoch);
        if (stamps.CombinedStamp == 0) {
            stamps.CombinedStamp = 1;
        }
        return stamps;
    }

    uint64_t CaptureCoordinator::ComputeDynamicCaptureStamp(
        const RenderWorld& world,
        const RenderReflectionProbe& probe,
        const SceneRenderSettings& settings) const {
        return ComputeDynamicCaptureDomainStamps(world, probe, settings).CombinedStamp;
    }

    PlanarReflectionDomainStamps CaptureCoordinator::ComputePlanarCaptureDomainStamps(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        uint32_t targetWidth,
        uint32_t targetHeight,
        const SceneRenderSettings& settings) const {
        struct MemoEvalCtx {
            CaptureFrameMemo* Memo;
        } evalCtx{m_ActiveCaptureMemo};

        const auto evalPathFileTimeHash = [](void* rawCtx, const std::string& path) -> uint64_t {
            auto* ctx = static_cast<MemoEvalCtx*>(rawCtx);
            if (ctx->Memo) {
                if (const auto it = ctx->Memo->PathFileTimeHashes.find(path);
                    it != ctx->Memo->PathFileTimeHashes.end()) {
                    return it->second;
                }
            }
            uint64_t fh = kFNVOffset;
            MixText(fh, path);
            if (!path.empty()) {
                const auto resolved = FileSystem::ResolveAssetPath(PathFromUtf8(path));
                const auto stat = FileSystem::StatFile(resolved);
                MixVal(fh, stat.Exists, stat.IsRegularFile, stat.Size, stat.LastWriteTicks, stat.WriteRevision);
            }
            if (ctx->Memo) {
                ctx->Memo->PathFileTimeHashes.emplace(path, fh);
            }
            return fh;
        };

        PlanarReflectionContract::PlanarReflectionDomainStamps stamps{};
        stamps.PlaneStamp = kFNVOffset;
        stamps.CameraStamp = kFNVOffset;
        stamps.GeometryStamp = kFNVOffset;
        stamps.MaterialStamp = kFNVOffset;
        stamps.LightingStamp = kFNVOffset;
        stamps.AssetStamp = kFNVOffset;
        stamps.SettingsStamp = kFNVOffset;
        stamps.SceneRevision = world.SceneRevision;
        stamps.SceneInstanceID = world.SceneInstanceID;
        stamps.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        stamps.DeviceEpoch = m_Device ? m_Device->GetEpoch() : 0ull;
        stamps.TargetWidth = targetWidth;
        stamps.TargetHeight = targetHeight;

        MixVal(stamps.PlaneStamp,
            reflector.EntityID,
            static_cast<uint64_t>(reflector.StableUUID),
            reflector.Enabled,
            reflector.WorldTransform,
            reflector.Position,
            reflector.Normal,
            reflector.Tangent,
            reflector.Bitangent,
            reflector.HalfExtents,
            reflector.ClipPlaneOffset,
            reflector.ClipToExtents);

        const glm::mat4 camView = mainCamera.GetViewMatrix();
        const glm::mat4 camProj = mainCamera.GetProjectionMatrixZO();
        MixVal(stamps.CameraStamp,
            mainCamera.GetPosition(),
            mainCamera.GetFOV(),
            mainCamera.GetAspectRatio(),
            mainCamera.GetNearClip(),
            mainCamera.GetFarClip(),
            camView,
            camProj);

        MixVal(stamps.SettingsStamp,
            reflector.ResolutionScale,
            reflector.CaptureNearPlane,
            reflector.CaptureFarPlane,
            reflector.CaptureShadows,
            reflector.CaptureSkybox,
            static_cast<uint8_t>(reflector.CaptureMode),
            reflector.EdgeFadeDistance,
            reflector.MaxRoughness,
            reflector.Intensity,
            settings.EnableShadows,
            settings.EnableSkybox,
            settings.EnableStudioLightLobes);

        HashLightingAndSkyDomain(stamps, world, settings, m_Env, m_SkyboxPass, evalPathFileTimeHash, &evalCtx);

        const uint64_t sourceGeneration = FileSystem::GetSourceGeneration();
        const uint64_t fastDigest = (world.SceneInstanceID != 0 && m_PlanarViewCache)
            ? ComputeCaptureWorldMeshFastDigest(world, reflector.EntityID, reflector.StableUUID)
            : 0ull;
        bool planarMeshCacheHit = false;
        if (world.SceneInstanceID != 0 && m_PlanarViewCache && m_CustomProgramCache) {
            const auto& cached = m_PlanarViewCache->WorldMeshStampCache;
            if (cached.Valid &&
                cached.SceneInstanceID == world.SceneInstanceID &&
                cached.SceneLifetimeEpoch == world.SceneLifetimeEpoch &&
                cached.SceneRevision == world.SceneRevision &&
                cached.ViewSceneRevision == world.ViewSceneRevision &&
                cached.DeviceEpoch == stamps.DeviceEpoch &&
                cached.SourceGeneration == sourceGeneration &&
                cached.ExcludeEntityID == reflector.EntityID &&
                cached.ExcludeUUID == reflector.StableUUID &&
                cached.MeshCount == world.Meshes.size() &&
                cached.SkinCount == world.Skins.size() &&
                cached.DecalCount == world.Decals.size() &&
                cached.FastDigest == fastDigest) {
                bool assetsValid = true;
                for (size_t i = 0; i < world.Meshes.size(); ++i) {
                    if (world.Meshes[i].Material.RHIMaterialAsset.get() != cached.MaterialPtrs[i]) {
                        assetsValid = false;
                        break;
                    }
                }
                if (assetsValid) {
                    for (const auto& [path, expectedStat] : cached.AssetFileStats) {
                        const auto stat = FileSystem::StatFile(FileSystem::ResolveAssetPath(PathFromUtf8(path)));
                        if (stat.Exists != expectedStat.Exists ||
                            stat.IsRegularFile != expectedStat.IsRegularFile ||
                            stat.Size != expectedStat.Size ||
                            stat.LastWriteTicks != expectedStat.LastWriteTicks ||
                            stat.WriteRevision != expectedStat.WriteRevision) {
                            assetsValid = false;
                            break;
                        }
                    }
                }
                if (assetsValid) {
                    for (const auto& [key, expectedFp] : cached.CustomFingerprints) {
                        if (m_CustomProgramCache->ComputeFingerprint(key) != expectedFp) {
                            assetsValid = false;
                            break;
                        }
                    }
                }
                if (assetsValid) {
                    stamps.GeometryStamp = cached.GeometryStamp;
                    stamps.MaterialStamp = cached.MaterialStamp;
                    stamps.AssetStamp ^= cached.WorldAssetStamp;
                    stamps.AssetStamp *= kFNVPrime;
                    planarMeshCacheHit = true;
                }
            }
        }

        if (!planarMeshCacheHit) {
            const uint64_t assetBaseStamp = stamps.AssetStamp;
            uint64_t worldMeshAssetStamp = kFNVOffset;
            std::vector<std::string> trackedPaths;
            std::vector<CustomProgramKey> trackedCustomKeys;
            MixVal(stamps.GeometryStamp, world.Decals.size());
            for (const auto& mesh : world.Meshes) {
                if ((reflector.EntityID != 0 && mesh.EntityID == reflector.EntityID) ||
                    (reflector.StableUUID != UUID(0) && mesh.StableUUID == reflector.StableUUID)) {
                    continue;
                }
                const int builtinVal = mesh.BuiltinId ? static_cast<int>(*mesh.BuiltinId) : -1;
                MixVal(stamps.GeometryStamp,
                    mesh.EntityID,
                    static_cast<uint64_t>(mesh.StableUUID),
                    mesh.WorldTransform,
                    mesh.CastsShadows,
                    mesh.DecalReceiverMask,
                    mesh.MeshSourceUUID,
                    builtinVal);
                MixText(stamps.GeometryStamp, mesh.MeshURI);

                uint64_t surfaceGen = 0;
                const std::vector<std::string>* cachedTexPaths = nullptr;
                std::vector<std::string> localTexPaths;
                if (m_ActiveCaptureMemo && mesh.Material.RHIMaterialAsset && mesh.Material.ContentRevision == 0) {
                    const auto* rhiPtr = mesh.Material.RHIMaterialAsset.get();
                    if (const auto it = m_ActiveCaptureMemo->AuthoredMaterialCache.find(rhiPtr);
                        it != m_ActiveCaptureMemo->AuthoredMaterialCache.end()) {
                        surfaceGen = it->second.Generation;
                        cachedTexPaths = &it->second.TexturePaths;
                    } else {
                        const auto resolved = MaterialResolver::Resolve(mesh.Material);
                        CaptureMaterialSummary summary;
                        summary.Generation = resolved.Generation;
                        summary.TexturePaths.reserve(resolved.Textures.size());
                        for (const auto& b : resolved.Textures) summary.TexturePaths.push_back(b.Path);
                        auto [insIt, _] = m_ActiveCaptureMemo->AuthoredMaterialCache.emplace(rhiPtr, std::move(summary));
                        surfaceGen = insIt->second.Generation;
                        cachedTexPaths = &insIt->second.TexturePaths;
                    }
                } else {
                    const auto resolved = MaterialResolver::Resolve(mesh.Material);
                    surfaceGen = resolved.Generation;
                    localTexPaths.reserve(resolved.Textures.size());
                    for (const auto& b : resolved.Textures) localTexPaths.push_back(b.Path);
                    cachedTexPaths = &localTexPaths;
                }
                MixVal(stamps.MaterialStamp,
                    mesh.EntityID,
                    surfaceGen,
                    static_cast<uint64_t>(mesh.Material.MaterialUUID),
                    mesh.Material.AlbedoColor,
                    mesh.Material.SecondaryColor,
                    mesh.Material.TileScale,
                    mesh.Material.PatternMode,
                    mesh.Material.Roughness,
                    mesh.Material.Metallic,
                    mesh.Material.Emission,
                    mesh.Material.UVScale,
                    mesh.Material.UVOffset,
                    mesh.Material.AO,
                    mesh.Material.UseAlbedoMap,
                    mesh.Material.UseCustomShader,
                    mesh.Material.UseMaterialGraph);
                MixText(stamps.MaterialStamp, mesh.Material.MaterialPath);
                MixText(stamps.MaterialStamp, mesh.Material.CustomShaderPath);
                for (const auto& ov : mesh.Material.GraphOverrides) {
                    MixText(stamps.MaterialStamp, ov.Name);
                    MixVal(stamps.MaterialStamp, ov.Type, ov.Value);
                }

                for (const auto& texPath : *cachedTexPaths) {
                    MixText(stamps.MaterialStamp, texPath);
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, texPath));
                    if (!texPath.empty()) trackedPaths.push_back(texPath);
                }

                const auto view = mesh.NativeView ? mesh.NativeView : mesh.NativeMesh ? mesh.NativeMesh->CaptureView() : nullptr;
                const auto handle = view ? view->GetVertexHandle() : RHIResourceHandle{};
                MixVal(worldMeshAssetStamp, handle.Epoch, handle.Slot, handle.Generation);
                const auto indices = view ? view->GetIndexHandle() : RHIResourceHandle{};
                MixVal(worldMeshAssetStamp, indices.Epoch, indices.Slot, indices.Generation);

                MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, mesh.Material.CustomShaderPath));
                if (!mesh.Material.CustomShaderPath.empty()) trackedPaths.push_back(mesh.Material.CustomShaderPath);
                if (mesh.Material.UseMaterialGraph && !mesh.Material.MaterialPath.empty() &&
                    mesh.Material.MaterialPath != "__studio_private_preview__") {
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, mesh.Material.MaterialPath));
                    trackedPaths.push_back(mesh.Material.MaterialPath);
                    if (m_CustomProgramCache) {
                        const auto fp = m_CustomProgramCache->ComputeMaterialGraphFingerprint(
                            mesh.Material.MaterialPath, m_Device ? m_Device->GetBackend() : RHIType::None);
                        MixText(worldMeshAssetStamp, fp);
                    }
                }
                if (mesh.Material.UseCustomShader && !mesh.Material.CustomShaderPath.empty() && m_CustomProgramCache) {
                    CustomProgramKey key;
                    key.ShaderPath = PathToUtf8(FileSystem::ResolveAssetPath(PathFromUtf8(mesh.Material.CustomShaderPath)).lexically_normal());
                    key.Backend = m_Device ? m_Device->GetBackend() : RHIType::None;
                    std::string fp;
                    if (m_ActiveCaptureMemo) {
                        if (const auto fpIt = m_ActiveCaptureMemo->CustomFingerprints.find(key);
                            fpIt != m_ActiveCaptureMemo->CustomFingerprints.end()) {
                            fp = fpIt->second;
                        } else {
                            fp = m_CustomProgramCache->ComputeFingerprint(key);
                            m_ActiveCaptureMemo->CustomFingerprints.emplace(key, fp);
                        }
                    } else {
                        fp = m_CustomProgramCache->ComputeFingerprint(key);
                    }
                    MixText(worldMeshAssetStamp, fp);
                    trackedCustomKeys.push_back(key);
                }
                for (const auto& property : mesh.Material.CustomProperties) {
                    MixText(stamps.MaterialStamp, property.Desc.Name);
                    MixVal(stamps.MaterialStamp, property.FloatVal, property.Vec4Val, property.IntVal, property.BoolVal);
                    MixVal(worldMeshAssetStamp, evalPathFileTimeHash(&evalCtx, property.TexturePath));
                    if (!property.TexturePath.empty()) trackedPaths.push_back(property.TexturePath);
                }
            }

            for (const auto& skin : world.Skins) {
                if ((reflector.EntityID != 0 && skin.EntityID == reflector.EntityID) ||
                    (reflector.StableUUID != UUID(0) && skin.StableUUID == reflector.StableUUID)) {
                    continue;
                }
                MixSkinCaptureIdentity(stamps.GeometryStamp, stamps.MaterialStamp, skin);
            }
            for (const auto& decal : world.Decals) {
                if ((reflector.EntityID != 0 && decal.EntityID == reflector.EntityID) ||
                    (reflector.StableUUID != UUID(0) && decal.StableUUID == reflector.StableUUID)) {
                    continue;
                }
                MixDecalCaptureIdentity(
                    stamps.GeometryStamp, stamps.MaterialStamp, worldMeshAssetStamp,
                    decal, evalPathFileTimeHash, &evalCtx, trackedPaths);
            }

            stamps.AssetStamp = assetBaseStamp;
            stamps.AssetStamp ^= worldMeshAssetStamp;
            stamps.AssetStamp *= kFNVPrime;

            if (world.SceneInstanceID != 0 && m_PlanarViewCache && m_CustomProgramCache) {
                auto& cached = m_PlanarViewCache->WorldMeshStampCache;
                cached.Valid = true;
                cached.SceneInstanceID = world.SceneInstanceID;
                cached.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
                cached.SceneRevision = world.SceneRevision;
                cached.ViewSceneRevision = world.ViewSceneRevision;
                cached.DeviceEpoch = stamps.DeviceEpoch;
                cached.SourceGeneration = sourceGeneration;
                cached.ExcludeEntityID = reflector.EntityID;
                cached.ExcludeUUID = reflector.StableUUID;
                cached.MeshCount = world.Meshes.size();
                cached.SkinCount = world.Skins.size();
                cached.DecalCount = world.Decals.size();
                cached.FastDigest = fastDigest;
                cached.MaterialPtrs.resize(world.Meshes.size());
                for (size_t i = 0; i < world.Meshes.size(); ++i) cached.MaterialPtrs[i] = world.Meshes[i].Material.RHIMaterialAsset.get();
                std::sort(trackedPaths.begin(), trackedPaths.end());
                trackedPaths.erase(std::unique(trackedPaths.begin(), trackedPaths.end()), trackedPaths.end());
                cached.AssetFileStats.clear();
                cached.AssetFileStats.reserve(trackedPaths.size());
                for (const auto& p : trackedPaths) {
                    cached.AssetFileStats.emplace_back(p, FileSystem::StatFile(FileSystem::ResolveAssetPath(PathFromUtf8(p))));
                }
                cached.CustomFingerprints.clear();
                for (const auto& key : trackedCustomKeys) {
                    if (std::none_of(cached.CustomFingerprints.begin(), cached.CustomFingerprints.end(),
                            [&](const auto& item) { return item.first == key; })) {
                        cached.CustomFingerprints.emplace_back(key, m_CustomProgramCache->ComputeFingerprint(key));
                    }
                }
                cached.GeometryStamp = stamps.GeometryStamp;
                cached.MaterialStamp = stamps.MaterialStamp;
                cached.WorldAssetStamp = worldMeshAssetStamp;
            }
        }

        stamps.CombinedStamp = kFNVOffset;
        MixVal(stamps.CombinedStamp,
            stamps.PlaneStamp,
            stamps.CameraStamp,
            stamps.SceneRevision,
            stamps.SceneInstanceID,
            stamps.SceneLifetimeEpoch,
            stamps.GeometryStamp,
            stamps.MaterialStamp,
            stamps.LightingStamp,
            stamps.AssetStamp,
            stamps.SettingsStamp,
            stamps.DeviceEpoch,
            stamps.TargetWidth,
            stamps.TargetHeight);
        if (stamps.CombinedStamp == 0) {
            stamps.CombinedStamp = 1;
        }
        return stamps;
    }

    void CaptureCoordinator::EvictDynamicProbeEntry(const std::string& probeKey, const std::string& reason) {
        const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0;
        if (const auto capIt = m_DynamicViewCache->Captures.find(probeKey); capIt != m_DynamicViewCache->Captures.end()) {
            const auto& evicted = capIt->second;
            if (evicted) {
                if (m_HostRefs.LastCompletion && *m_HostRefs.LastCompletion && m_Device &&
                    m_HostRefs.LastCompletion->Epoch == currentEpoch) {
                    m_Device->WaitForCompletion(*m_HostRefs.LastCompletion);
                    *m_HostRefs.LastCompletion = {};
                }
                if (evicted->Completion && m_Device && evicted->Completion.Epoch == currentEpoch) {
                    m_Device->WaitForCompletion(evicted->Completion);
                }
                if (evicted->Cubemap && m_Env) {
                    m_Env->OnDynamicProbeEvicted(evicted->Cubemap->GetHandle());
                }
                if (evicted->Octahedral && m_Env) {
                    m_Env->OnDynamicProbeEvicted(evicted->Octahedral->GetHandle());
                }
            }
            m_DynamicViewCache->Captures.erase(capIt);
            ++m_DynamicViewCache->EvictionCount;
        }
        m_DynamicViewCache->Pending.erase(probeKey);
        if (auto statusIt = m_DynamicViewCache->Statuses.find(probeKey); statusIt != m_DynamicViewCache->Statuses.end()) {
            statusIt->second.HasGeneration = false;
            statusIt->second.Pending = false;
            statusIt->second.Stale = false;
            statusIt->second.CachedBytes = 0;
            statusIt->second.ResidentBytes = 0;
            statusIt->second.EffectiveStorageMode = ReflectionProbeStorageMode::Cubemap;
            statusIt->second.FallbackReason.clear();
            statusIt->second.ActiveGenerationID = 0;
            statusIt->second.ActiveInputStamp = 0;
            statusIt->second.CompletedFaces = 0;
            if (!statusIt->second.Failed) {
                statusIt->second.State = DynamicCaptureLifecycleState::Idle;
                statusIt->second.LastDiagnostic = reason;
            }
        }
    }

    bool CaptureCoordinator::SynchronizeDynamicCaptureCacheState(const RenderWorld& world) {
        const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0;
        if (m_Device) m_Device->PollCompletedSubmissions();
        if (m_CaptureLastCompletion &&
            (!m_Device || m_CaptureLastCompletion.Epoch != currentEpoch ||
             m_Device->IsCompleted(m_CaptureLastCompletion))) {
            m_CaptureLastCompletion = {};
        }

        const bool sceneReplaced =
            (world.SceneInstanceID != 0 && m_DynamicViewCache->SceneInstanceID != 0 &&
             (world.SceneInstanceID != m_DynamicViewCache->SceneInstanceID ||
              (world.SceneLifetimeEpoch != 0 && m_DynamicViewCache->SceneLifetimeEpoch != 0 &&
               world.SceneLifetimeEpoch != m_DynamicViewCache->SceneLifetimeEpoch)));

        std::vector<std::pair<std::string, std::string>> evictions;
        for (const auto& [key, gen] : m_DynamicViewCache->Captures) {
            if (!gen || !gen->IsValidForDevice(currentEpoch)) {
                evictions.emplace_back(key, "DYNAMIC_PROBE_EVICTED: device epoch reset");
                continue;
            }
            const bool entrySceneMismatch =
                (world.SceneInstanceID != 0 && gen->SceneInstanceID != 0 &&
                 (gen->SceneInstanceID != world.SceneInstanceID ||
                  (world.SceneLifetimeEpoch != 0 && gen->SceneLifetimeEpoch != 0 &&
                   gen->SceneLifetimeEpoch != world.SceneLifetimeEpoch)));
            if (sceneReplaced || entrySceneMismatch) {
                evictions.emplace_back(key, "DYNAMIC_PROBE_EVICTED: retired scene replaced");
            }
        }
        for (const auto& [key, reason] : evictions) {
            EvictDynamicProbeEntry(key, reason);
        }

        std::vector<std::string> staleJobs;
        for (const auto& [key, job] : m_DynamicViewCache->Pending) {
            if (!job) {
                staleJobs.push_back(key);
                continue;
            }
            const bool badDevice = (currentEpoch != 0 && job->DomainStamps.DeviceEpoch != currentEpoch);
            const bool badScene =
                sceneReplaced ||
                (world.SceneInstanceID != 0 && job->DomainStamps.SceneInstanceID != 0 &&
                 (job->DomainStamps.SceneInstanceID != world.SceneInstanceID ||
                  (world.SceneLifetimeEpoch != 0 && job->DomainStamps.SceneLifetimeEpoch != 0 &&
                   job->DomainStamps.SceneLifetimeEpoch != world.SceneLifetimeEpoch)));
            if (badDevice || badScene) {
                staleJobs.push_back(key);
            }
        }
        for (const auto& key : staleJobs) {
            m_DynamicViewCache->Pending.erase(key);
        }

        if (sceneReplaced) {
            m_DynamicViewCache->ManualRequests.clear();
            m_DynamicViewCache->Invalidations.clear();
            m_DynamicViewCache->FailedRevisions.clear();
            std::erase_if(m_DynamicViewCache->Statuses, [](const auto& item) {
                return !item.second.HasGeneration;
            });
        }

        if (world.SceneInstanceID != 0) {
            m_DynamicViewCache->SceneInstanceID = world.SceneInstanceID;
            m_DynamicViewCache->SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        }
        return true;
    }

    bool CaptureCoordinator::EnforceDynamicCaptureCacheBudget(
        const std::string& incomingKey,
        uint64_t incomingBytes,
        uint64_t budgetBytes,
        std::string* outReason) {
        std::vector<ReflectionCaptureContract::CaptureCacheSlotInfo> slots;
        slots.reserve(m_DynamicViewCache->Captures.size() + m_DynamicViewCache->Pending.size());
        for (const auto& [key, gen] : m_DynamicViewCache->Captures) {
            if (!gen) continue;
            const bool isViewPinned = std::find(m_ScheduledReflectionProbeKeys.begin(),
                                                m_ScheduledReflectionProbeKeys.end(),
                                                key) != m_ScheduledReflectionProbeKeys.end();
            slots.push_back(ReflectionCaptureContract::CaptureCacheSlotInfo{
                key,
                gen->CachedBytes,
                gen->LastUsedSequence,
                key == incomingKey || isViewPinned || m_DynamicViewCache->Pending.contains(key)
            });
        }
        for (const auto& [key, job] : m_DynamicViewCache->Pending) {
            if (key == incomingKey || !job) continue;
            slots.push_back(ReflectionCaptureContract::CaptureCacheSlotInfo{
                "pending:" + key,
                job->EstimatedCacheBytes,
                std::numeric_limits<uint64_t>::max(),
                true
            });
        }

        std::vector<std::string> evictKeys;
        if (!ReflectionCaptureContract::ComputeLRUCacheEvictionPlan(slots, budgetBytes, incomingBytes, &evictKeys, outReason)) {
            return false;
        }
        for (const auto& key : evictKeys) {
            EvictDynamicProbeEntry(key, "DYNAMIC_PROBE_EVICTED: LRU cache budget");
        }
        return true;
    }

    bool CaptureCoordinator::ValidateDynamicCaptureSetup(
        const RenderReflectionProbe& probe,
        const ReflectionCaptureContract::ReflectionCapturePolicy& policy,
        uint32_t* outPrefilterMips,
        std::string* outDiagnostic) const {
        const bool rendererInitialized = m_HostRefs.Initialized && *m_HostRefs.Initialized;
        if (!rendererInitialized || !m_Initialized || !m_Device || !m_Device->CanSubmit() || !m_Device->CanCreateResources()) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_DEVICE: native render owner is unavailable";
            return false;
        }
        if (!std::isfinite(probe.Position.x) || !std::isfinite(probe.Position.y) || !std::isfinite(probe.Position.z)) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_SETTINGS: non-finite probe position";
            return false;
        }
        std::string policyReason;
        if (!ReflectionCaptureContract::ValidateCapturePolicy(policy, &policyReason)) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_SETTINGS: " + policyReason;
            return false;
        }
        const uint32_t prefilterMips = ReflectionCaptureContract::ComputePrefilterMipCount(policy.Resolution);
        ReflectionCaptureContract::ReflectionPrefilterPolicy prefilterPolicy;
        prefilterPolicy.Resolution = policy.Resolution;
        prefilterPolicy.MipCount = prefilterMips;
        prefilterPolicy.SampleCount = ReflectionCaptureContract::DefaultPrefilterSampleCount;
        prefilterPolicy.ColorFormat = policy.ColorFormat;
        std::string prefilterPolicyReason;
        if (!ReflectionCaptureContract::ValidatePrefilterPolicy(prefilterPolicy, &prefilterPolicyReason)) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_SETTINGS: " + prefilterPolicyReason;
            return false;
        }
        for (uint32_t face = 0; face < ReflectionCaptureContract::FaceCount; ++face) {
            const auto basis = ReflectionCaptureContract::GetCubeFaceBasis(face);
            std::string basisReason;
            if (!ReflectionCaptureContract::ValidateCubeFaceBasis(basis, &basisReason)) {
                if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_BASIS: " + basisReason;
                return false;
            }
        }
        const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
        if (!backendPolicy.Supports(BackendFeature::Compute) ||
            !backendPolicy.Supports(BackendFeature::StorageTextures) ||
            !m_ReflectionCapturePass || !m_ReflectionCapturePass->IsInitialized() ||
            !m_CaptureDownsamplePipeline ||
            !m_CapturePrefilterPipeline ||
            !m_CapturePrefilterSampler.IsValid()) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_UNAVAILABLE: compute capture/prefilter pipeline unavailable on active backend";
            return false;
        }
        if (outPrefilterMips) *outPrefilterMips = prefilterMips;
        return true;
    }

    DynamicReflectionCaptureResult CaptureCoordinator::RecordDynamicCaptureFailure(
        const std::string& probeKey,
        const RenderReflectionProbe& probe,
        uint64_t targetInputStamp,
        const std::string& diagnostic,
        uint32_t capturedFaces,
        bool suppressAutoRetry) {
        WaitForDeviceToken(m_CaptureLastCompletion);
        m_CaptureSession = {};
        const std::string keyCopy = probeKey;
        const std::string diagnosticCopy = diagnostic;
        const RenderReflectionProbe probeCopy = probe;
        m_DynamicViewCache->Pending.erase(keyCopy);
        m_DynamicViewCache->ManualRequests.erase(keyCopy);

        const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0;
        const auto prevIt = m_DynamicViewCache->Captures.find(keyCopy);
        const std::shared_ptr<DynamicReflectionProbeGeneration> existing =
            (prevIt != m_DynamicViewCache->Captures.end() &&
             prevIt->second &&
             prevIt->second->IsValidForDevice(currentEpoch))
            ? prevIt->second
            : nullptr;
        const bool hasPrevious = bool(existing);
        const uint64_t prevGenerationID = hasPrevious ? existing->GenerationID : 0;

        m_DynamicViewCache->LastResult = {};
        m_DynamicViewCache->LastResult.Success = false;
        m_DynamicViewCache->LastResult.CapturedFaces = capturedFaces;
        m_DynamicViewCache->LastResult.PublishedGenerationID = prevGenerationID;
        m_DynamicViewCache->LastResult.PreservedPreviousGeneration = hasPrevious;
        m_DynamicViewCache->LastResult.ProbeKey = keyCopy;
        m_DynamicViewCache->LastResult.Diagnostic = diagnosticCopy;

        auto& status = m_DynamicViewCache->Statuses[keyCopy];
        status.ProbeKey = keyCopy;
        status.EntityID = probeCopy.EntityID;
        status.StableUUID = probeCopy.StableUUID;
        status.CaptureMode = probeCopy.CaptureMode;
        status.HasGeneration = hasPrevious;
        status.Stale = hasPrevious;
        status.Pending = false;
        status.Failed = true;
        status.State = DynamicCaptureLifecycleState::Failed;
        status.ActiveGenerationID = prevGenerationID;
        status.ActiveInputStamp = hasPrevious ? existing->InputStamp : 0;
        status.TargetInputStamp = targetInputStamp;
        status.CachedBytes = hasPrevious ? existing->CachedBytes : 0;
        status.ResidentBytes = hasPrevious ? existing->ResidentBytes : 0;
        status.EffectiveStorageMode = hasPrevious ? existing->EffectiveStorageMode : ReflectionProbeStorageMode::Cubemap;
        status.FallbackReason = hasPrevious ? existing->FallbackReason : std::string{};
        status.LastUsedSequence = hasPrevious ? existing->LastUsedSequence : 0;
        status.CompletedFaces = capturedFaces;
        status.TotalFaces = ReflectionCaptureContract::FaceCount;
        ++status.FailureCount;
        status.LastDiagnostic = diagnosticCopy;

        if (suppressAutoRetry && diagnosticCopy.starts_with("DYNAMIC_PROBE_SETTINGS:")) {
            m_DynamicViewCache->FailedRevisions[keyCopy] = targetInputStamp;
        } else {
            m_DynamicViewCache->FailedRevisions.erase(keyCopy);
        }
        return m_DynamicViewCache->LastResult;
    }

    DynamicReflectionCaptureResult CaptureCoordinator::PublishDynamicProbeGeneration(
        const std::string& probeKey,
        const RenderReflectionProbe& probe,
        const ReflectionCaptureDomainStamps& domainStamps,
        uint64_t inputStampValue,
        uint32_t resolution,
        uint32_t prefilterMips,
        uint64_t cachedBytes,
        uint64_t residentBytes,
        ReflectionProbeStorageMode effectiveMode,
        uint32_t octMip0Size,
        const std::string& fallbackReason,
        const std::shared_ptr<RHITexture>& rawCubemap,
        const std::shared_ptr<RHITexture>& prefilteredCubemap,
        const std::shared_ptr<RHITexture>& prefilteredOctahedral) {
        const std::string keyCopy = probeKey;
        const RenderReflectionProbe probeCopy = probe;
        const ReflectionCaptureDomainStamps stampsCopy = domainStamps;
        const auto rawCopy = rawCubemap;
        const auto prefilteredCopy = prefilteredCubemap;
        const auto octCopy = prefilteredOctahedral;
        const std::string fallbackCopy = fallbackReason;

        m_DynamicViewCache->Pending.erase(keyCopy);
        m_DynamicViewCache->FailedRevisions.erase(keyCopy);
        m_DynamicViewCache->Invalidations.erase(keyCopy);
        m_DynamicViewCache->ManualRequests.erase(keyCopy);

        auto published = std::make_shared<DynamicReflectionProbeGeneration>();
        published->ProbeKey = keyCopy;
        published->EntityID = probeCopy.EntityID;
        published->StableUUID = probeCopy.StableUUID;
        published->GenerationID = m_NextDynamicCaptureGenerationID++;
        published->SceneRevision = stampsCopy.SceneRevision;
        published->SceneInstanceID = stampsCopy.SceneInstanceID;
        published->SceneLifetimeEpoch = stampsCopy.SceneLifetimeEpoch;
        published->InputStamp = inputStampValue;
        published->DomainStamps = stampsCopy;
        published->DeviceEpoch = stampsCopy.DeviceEpoch;
        published->CachedBytes = cachedBytes;
        published->ResidentBytes = residentBytes;
        published->EffectiveStorageMode = effectiveMode;
        published->OctahedralMip0Size = octMip0Size;
        published->FallbackReason = fallbackCopy;
        published->LastUsedSequence = ++m_CaptureLRUClock;
        published->Resolution = resolution;
        published->MipCount = prefilterMips;
        published->CaptureMode = probeCopy.CaptureMode;
        published->Position = probeCopy.Position;
        published->Cubemap = prefilteredCopy;
        published->Octahedral = octCopy;
        published->RawCubemap = rawCopy;
        published->Completion = m_CaptureLastCompletion;
        m_DynamicViewCache->Captures[keyCopy] = published;
        std::erase_if(m_DynamicCaptureTextures, [&](const auto& handle) { return !m_Device->GetResources().Acquire(handle).IsLive(); });
        if (prefilteredCopy && prefilteredCopy->IsValid()) {
            m_DynamicCaptureTextures.push_back(prefilteredCopy->GetHandle());
        }
        if (octCopy && octCopy->IsValid()) {
            m_DynamicCaptureTextures.push_back(octCopy->GetHandle());
        }
        if (rawCopy && rawCopy->IsValid()) {
            m_DynamicCaptureTextures.push_back(rawCopy->GetHandle());
        }

        auto& status = m_DynamicViewCache->Statuses[keyCopy];
        status.ProbeKey = keyCopy;
        status.EntityID = probeCopy.EntityID;
        status.StableUUID = probeCopy.StableUUID;
        status.CaptureMode = probeCopy.CaptureMode;
        status.State = DynamicCaptureLifecycleState::Ready;
        status.HasGeneration = true;
        status.Stale = false;
        status.Pending = false;
        status.Failed = false;
        status.ManualRefreshRequired = false;
        status.ActiveGenerationID = published->GenerationID;
        status.ActiveInputStamp = published->InputStamp;
        status.TargetInputStamp = stampsCopy.CombinedStamp;
        status.CachedBytes = cachedBytes;
        status.ResidentBytes = residentBytes;
        status.EffectiveStorageMode = effectiveMode;
        status.FallbackReason = fallbackCopy;
        status.LastUsedSequence = published->LastUsedSequence;
        status.CompletedFaces = ReflectionCaptureContract::FaceCount;
        status.TotalFaces = ReflectionCaptureContract::FaceCount;
        status.PendingInvalidation = {};
        status.LastDiagnostic = fallbackCopy;

        m_DynamicViewCache->LastResult = {};
        m_DynamicViewCache->LastResult.Success = true;
        m_DynamicViewCache->LastResult.CapturedFaces = ReflectionCaptureContract::FaceCount;
        m_DynamicViewCache->LastResult.PublishedGenerationID = published->GenerationID;
        m_DynamicViewCache->LastResult.PreservedPreviousGeneration = false;
        m_DynamicViewCache->LastResult.ProbeKey = keyCopy;
        m_DynamicViewCache->LastResult.Diagnostic = fallbackCopy;
        return m_DynamicViewCache->LastResult;
    }

    bool CaptureCoordinator::FinalizeAndPublishDynamicProbe(
        const std::string& probeKey,
        const RenderReflectionProbe& probe,
        const ReflectionCaptureDomainStamps& domainStamps,
        uint64_t inputStampValue,
        const ReflectionCaptureContract::ReflectionCapturePolicy& policy,
        const SceneRenderSettings& settings,
        uint32_t prefilterMips,
        uint64_t effectiveBudget,
        const std::shared_ptr<RHITexture>& rawCubemap,
        DynamicReflectionCaptureResult* outResult,
        std::string* outFailureDiagnostic) {
        if (!rawCubemap || !rawCubemap->IsValid()) {
            if (outFailureDiagnostic) *outFailureDiagnostic = "DYNAMIC_PROBE_ALLOCATION: source raw cubemap invalid";
            return false;
        }

        const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
        std::string fallbackReason;
        const ReflectionProbeStorageMode targetMode =
            ReflectionCaptureContract::ResolveProbeEffectiveStorageMode(backendPolicy, settings, probe, &fallbackReason);

        if (targetMode == ReflectionProbeStorageMode::Octahedral) {
            const uint32_t octSize = ReflectionCaptureContract::ComputeOctahedralMip0Size(policy.Resolution);
            const uint32_t octMips = ReflectionCaptureContract::ComputeOctahedralMipCount(octSize, prefilterMips);

            bool octSucceeded = false;
            std::string octFailureReason;
            std::shared_ptr<RHITexture> candidateOct;
            if (octSize < ReflectionCaptureContract::MinOctahedralMipSize || octMips == 0u) {
                octFailureReason = "OCTAHEDRAL_UNAVAILABLE: invalid POT octahedral dimensions for resolution " +
                    std::to_string(policy.Resolution);
            } else {
                candidateOct = std::make_shared<RHITexture>();
                RHITextureDesc octDesc = RHITextureDesc::StorageTexture2D(
                    octSize, octSize, RHITextureFormat::RGBA16_FLOAT,
                    "DynamicReflectionProbeOctahedral_" + probeKey);
                octDesc.MipLevels = octMips;
                if (!candidateOct->Init(octDesc) || !candidateOct->IsValid()) {
                    octFailureReason = "OCTAHEDRAL_ALLOCATION_FAILED: candidate octahedral texture allocation failed (" + probeKey + ")";
                } else {
                    std::string octDiag;
                    if (!PrefilterCubemapToOctahedral(
                            *rawCubemap, *candidateOct, policy.Resolution, prefilterMips,
                            octSize, octMips, false, &octDiag)) {
                        octFailureReason = "OCTAHEDRAL_PREFILTER_FAILED: " + octDiag;
                    } else {
                        octSucceeded = true;
                    }
                }
            }

            if (octSucceeded) {
                const uint64_t octBytes = ReflectionCaptureContract::EstimateOctahedralTextureBytes(
                    octSize, octMips, policy.ColorFormat);
                std::string budgetReason;
                if (!EnforceDynamicCaptureCacheBudget(probeKey, octBytes, effectiveBudget, &budgetReason)) {
                    if (outFailureDiagnostic) *outFailureDiagnostic = "DYNAMIC_PROBE_BUDGET: " + budgetReason;
                    return false;
                }
                const auto res = PublishDynamicProbeGeneration(
                    probeKey, probe, domainStamps, inputStampValue,
                    policy.Resolution, octMips, octBytes, octBytes,
                    ReflectionProbeStorageMode::Octahedral, octSize, std::string{},
                    nullptr, nullptr, candidateOct);
                if (outResult) *outResult = res;
                return true;
            }

            fallbackReason = octFailureReason;
        }

        const uint64_t cubeResBytes = ReflectionCaptureContract::EstimateCubemapTextureBytes(
            policy.Resolution, prefilterMips, policy.ColorFormat);
        const uint64_t cubeCacheBytes = ReflectionCaptureContract::EstimateDynamicProbeCacheBytes(
            policy.Resolution, prefilterMips, policy.ColorFormat);
        std::string budgetReason;
        if (!EnforceDynamicCaptureCacheBudget(probeKey, cubeCacheBytes, effectiveBudget, &budgetReason)) {
            if (outFailureDiagnostic) *outFailureDiagnostic = "DYNAMIC_PROBE_BUDGET: " + budgetReason;
            return false;
        }

        auto candidateCubemap = std::make_shared<RHITexture>();
        if (!candidateCubemap->Init(RHITextureDesc::CubemapStorage(
                policy.Resolution,
                prefilterMips,
                RHITextureFormat::RGBA16_FLOAT,
                "DynamicReflectionProbeCubemap_" + probeKey)) ||
            !candidateCubemap->IsValid()) {
            if (outFailureDiagnostic) {
                *outFailureDiagnostic = fallbackReason.empty()
                    ? std::string("DYNAMIC_PROBE_ALLOCATION: candidate prefiltered cubemap allocation failed")
                    : ("DYNAMIC_PROBE_ALLOCATION: candidate prefiltered cubemap allocation failed (" + fallbackReason + ")");
            }
            return false;
        }

        std::string cubeDiag;
        if (!PrefilterCapturedCubemap(*rawCubemap, *candidateCubemap, policy.Resolution, prefilterMips, &cubeDiag)) {
            if (outFailureDiagnostic) {
                *outFailureDiagnostic = fallbackReason.empty()
                    ? ("DYNAMIC_PROBE_PREFILTER_FAILED: " + cubeDiag)
                    : ("DYNAMIC_PROBE_PREFILTER_FAILED: " + cubeDiag + " (after " + fallbackReason + ")");
            }
            return false;
        }

        const auto res = PublishDynamicProbeGeneration(
            probeKey, probe, domainStamps, inputStampValue,
            policy.Resolution, prefilterMips, cubeCacheBytes, cubeResBytes,
            ReflectionProbeStorageMode::Cubemap, 0u, fallbackReason,
            rawCubemap, candidateCubemap, nullptr);
        if (outResult) *outResult = res;
        return true;
    }

    bool CaptureCoordinator::CaptureSingleProbeFace(
        const RenderWorld& filteredWorld,
        const RenderReflectionProbe& probe,
        const ReflectionCaptureContract::ReflectionCapturePolicy& policy,
        const SceneRenderSettings& captureSettings,
        const std::shared_ptr<RHI::RHITexture>& candidateRawCubemap,
        uint32_t faceIndex,
        std::string* outDiagnostic) {
        if (!m_Renderer || !m_CaptureTargets || !m_CaptureTargets->FaceColor ||
            !m_CaptureTargets->FaceDepth || !m_CaptureTargets->OrientedColor) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_ALLOCATION: capture scratch targets unavailable";
            return false;
        }
        if (m_HostRefs.CurrentColorFormat) *m_HostRefs.CurrentColorFormat = nri::Format::RGBA16_SFLOAT;
        if (m_HostRefs.CurrentDepthFormat) *m_HostRefs.CurrentDepthFormat = nri::Format::D32_SFLOAT;
        if (m_HostRefs.CurrentMSAASamples) *m_HostRefs.CurrentMSAASamples = 1;

        m_CaptureSession.Active = true;
        m_CaptureSession.FaceIndex = faceIndex;
        m_CaptureSession.Resolution = policy.Resolution;
        m_CaptureSession.FlipHorizontal = ReflectionCaptureContract::GetCubeFaceBasis(faceIndex).FlipHorizontalForCubemapCopy;
        m_CaptureSession.IncludeTransparent = policy.IncludeTransparent;
        m_CaptureSession.IncludeParticles = policy.IncludeParticles;
        m_CaptureSession.IncludeEditorOverlays = policy.IncludeEditorOverlays;
        m_CaptureSession.CandidateCubemap = candidateRawCubemap;
        m_CaptureSession.SourceFace = m_CaptureTargets->FaceColor.get();
        m_CaptureSession.OrientedFace = m_CaptureTargets->OrientedColor.get();

        const PerspectiveCamera faceCamera = ReflectionCaptureContract::BuildCubeFaceCamera(
            probe.Position, faceIndex, policy.NearPlane, policy.FarPlane);

        m_Renderer->RenderWorldView(
            filteredWorld,
            faceCamera,
            m_CaptureTargets->FaceColor->GetNative(),
            m_CaptureTargets->FaceColor->GetRTV(),
            m_CaptureTargets->FaceDepth->GetNative(),
            m_CaptureTargets->FaceDepth->GetDSV(),
            policy.Resolution,
            policy.Resolution,
            captureSettings,
            nullptr,
            m_CaptureTargets->ViewTargets);

        m_CaptureSession = {};
        if (!m_CaptureRenderSucceeded || !m_CaptureLastCompletion) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_FACE_FAILED: face " + std::to_string(faceIndex) + " capture failed";
            return false;
        }
        return true;
    }

    DynamicReflectionCaptureResult CaptureCoordinator::CaptureDynamicReflectionProbe(
        const RenderWorld& world,
        const RenderReflectionProbe& probe,
        const SceneRenderSettings& settings,
        const ReflectionCaptureContract::ReflectionCapturePolicy* policyOverride) {
        if (m_CaptureInProgress) {
            DynamicReflectionCaptureResult rejected;
            rejected.Diagnostic = "DYNAMIC_PROBE_RECURSION: nested reflection capture is forbidden";
            return rejected;
        }
        m_CaptureInProgress = true;
        struct CaptureGuard { bool& Active; ~CaptureGuard() { Active = false; } } captureGuard{m_CaptureInProgress};

        const std::string probeKey = ResolveDynamicProbeKey(probe);
        if (!SynchronizeDynamicCaptureCacheState(world)) {
            return RecordDynamicCaptureFailure(probeKey, probe, 0,
                "DYNAMIC_PROBE_COMPLETION: prior work did not complete", 0, false);
        }
        m_DynamicViewCache->BudgetBytes = settings.ReflectionCaptureCacheBudgetBytes;
        m_DynamicViewCache->Pending.erase(probeKey);
        const ReflectionCaptureDomainStamps domainStamps = ComputeDynamicCaptureDomainStamps(world, probe, settings);
        const uint64_t inputStamp = domainStamps.CombinedStamp;

        auto failCapture = [&](const std::string& diagnostic, uint32_t capturedFaces = 0) {
            return RecordDynamicCaptureFailure(probeKey, probe, inputStamp, diagnostic, capturedFaces, policyOverride == nullptr);
        };

        if (!world.ErrorMessage.empty()) {
            return failCapture("DYNAMIC_PROBE_WORLD_INVALID: " + world.ErrorMessage);
        }

        const ReflectionCaptureContract::ReflectionCapturePolicy policy =
            policyOverride ? *policyOverride : BuildDefaultCapturePolicy(probe);
        uint32_t prefilterMips = 1u;
        std::string setupDiag;
        if (!ValidateDynamicCaptureSetup(probe, policy, &prefilterMips, &setupDiag)) {
            return failCapture(setupDiag);
        }

        const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
        const ReflectionProbeStorageMode targetStorage =
            ReflectionCaptureContract::ResolveProbeEffectiveStorageMode(backendPolicy, settings, probe);
        const uint64_t estimatedCacheBytes = (targetStorage == ReflectionProbeStorageMode::Octahedral)
            ? ReflectionCaptureContract::EstimateOctahedralProbeCacheBytes(
                policy.Resolution, prefilterMips, policy.ColorFormat)
            : ReflectionCaptureContract::EstimateDynamicProbeCacheBytes(
                policy.Resolution, prefilterMips, policy.ColorFormat);
        const uint64_t effectiveBudget = EffectiveDynamicCaptureBudgetBytes(settings);
        std::string budgetReason;
        if (!EnforceDynamicCaptureCacheBudget(probeKey, estimatedCacheBytes, effectiveBudget, &budgetReason)) {
            return failCapture("DYNAMIC_PROBE_BUDGET: " + budgetReason);
        }

        if (!m_CaptureTargets || !m_CaptureTargets->Configure(policy.Resolution)) {
            return failCapture("DYNAMIC_PROBE_ALLOCATION: scratch face target allocation failed");
        }

        auto candidateRawCubemap = std::make_shared<RHITexture>();
        if (!candidateRawCubemap->Init(RHITextureDesc::CubemapStorage(
                policy.Resolution,
                prefilterMips,
                RHITextureFormat::RGBA16_FLOAT,
                "DynamicReflectionProbeRawCubemap_" + probeKey)) ||
            !candidateRawCubemap->IsValid()) {
            return failCapture("DYNAMIC_PROBE_ALLOCATION: candidate raw cubemap allocation failed");
        }

        const SceneRenderSettings captureSettings = backendPolicy.ResolveSettings(
            ReflectionCaptureContract::SanitizeCaptureSettings(settings, policy));
        const RenderWorld filteredWorld = ReflectionCaptureContract::FilterCaptureWorld(world, policy);

        CaptureViewStateGuard viewStateGuard(*this);

        for (uint32_t face = 0; face < ReflectionCaptureContract::FaceCount; ++face) {
            std::string faceDiag;
            if (!CaptureSingleProbeFace(filteredWorld, probe, policy, captureSettings, candidateRawCubemap, face, &faceDiag)) {
                return failCapture(faceDiag, face);
            }
        }

        DynamicReflectionCaptureResult pubResult;
        std::string finalizeDiag;
        if (!FinalizeAndPublishDynamicProbe(
                probeKey, probe, domainStamps, policyOverride ? 0 : inputStamp,
                policy, settings, prefilterMips, effectiveBudget,
                candidateRawCubemap, &pubResult, &finalizeDiag)) {
            return failCapture(finalizeDiag, ReflectionCaptureContract::FaceCount);
        }
        return pubResult;
    }

    void CaptureCoordinator::ScheduleDynamicReflectionCaptures(
        const RenderWorld& world,
        const glm::vec3& cameraPosition,
        const SceneRenderSettings& requestedSettings) {
        if (m_CaptureInProgress) {
            return;
        }
        m_CaptureInProgress = true;
        struct CaptureGuard { bool& Active; ~CaptureGuard() { Active = false; } } captureGuard{m_CaptureInProgress};
        m_DynamicViewCache->LastScheduledProbes = 0;
        m_DynamicViewCache->LastScheduledFaces = 0;
        m_DynamicViewCache->BudgetBytes = requestedSettings.ReflectionCaptureCacheBudgetBytes;

        if (!SynchronizeDynamicCaptureCacheState(world)) return;

        std::unordered_set<std::string> liveKeys;
        for (const auto& probe : world.ReflectionProbes) {
            if (probe.DynamicCapture && probe.CubemapPath.empty()) liveKeys.insert(ResolveDynamicProbeKey(probe));
        }
        std::unordered_set<std::string> retiredKeys;
        for (const auto& [key, gen] : m_DynamicViewCache->Captures) if (!liveKeys.contains(key)) retiredKeys.insert(key);
        for (const auto& [key, job] : m_DynamicViewCache->Pending) if (!liveKeys.contains(key)) retiredKeys.insert(key);
        for (const auto& key : retiredKeys) EvictDynamicProbeEntry(key, "DYNAMIC_PROBE_EVICTED: probe removed");
        std::erase_if(m_DynamicViewCache->Statuses, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_DynamicViewCache->ManualRequests, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_DynamicViewCache->Invalidations, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_DynamicViewCache->FailedRevisions, [&](const auto& item) { return !liveKeys.contains(item.first); });

        const auto samplePoints = EnvironmentCoordinator::CollectReflectionSampleBounds(world);
        const auto previewReflection = m_ReflectionService
            ? m_ReflectionService->PrepareView(world, cameraPosition, {}, requestedSettings.EnableSSR, world.SceneRevision, samplePoints)
            : ReflectionFrame{};
        std::vector<std::string> viewPriorityKeys;
        viewPriorityKeys.reserve(previewReflection.ActiveProbes.size());
        for (const auto& active : previewReflection.ActiveProbes) {
            if (active.DynamicCapture) {
                viewPriorityKeys.push_back(ResolveDynamicProbeKey(active.Probe));
            }
        }
        m_ScheduledReflectionProbeKeys.clear();
        auto pinCandidates = previewReflection.ActiveProbes;
        pinCandidates.insert(pinCandidates.end(), previewReflection.AdditionalCandidates.begin(), previewReflection.AdditionalCandidates.end());
        for (const auto& active : pinCandidates) {
            if (active.DynamicCapture && GetDynamicReflectionProbe(ResolveDynamicProbeKey(active.Probe))) {
                m_ScheduledReflectionProbeKeys.push_back(ResolveDynamicProbeKey(active.Probe));
                if (m_ScheduledReflectionProbeKeys.size() == MaxActiveReflectionProbes) break;
            }
        }
        struct SelectionGuard {
            std::vector<std::string>& Keys;
            ~SelectionGuard() { Keys.clear(); }
        } selectionGuard{m_ScheduledReflectionProbeKeys};

        struct CandidateProbe {
            const RenderReflectionProbe* Probe = nullptr;
            std::string ProbeKey;
            ReflectionCaptureDomainStamps CurrentStamps{};
            uint64_t PriorityScore = 0;
            bool ManualRequested = false;
        };
        std::vector<CandidateProbe> candidates;
        candidates.reserve(world.ReflectionProbes.size());
        std::vector<ReflectionCaptureContract::ScheduledCaptureWork> workQueue;

        const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0;
        const uint64_t effectiveBudget = EffectiveDynamicCaptureBudgetBytes(requestedSettings);

        for (size_t idx = 0; idx < world.ReflectionProbes.size(); ++idx) {
            const auto& probe = world.ReflectionProbes[idx];
            if (!probe.DynamicCapture || !probe.CubemapPath.empty()) {
                continue;
            }
            const std::string probeKey = ResolveDynamicProbeKey(probe);
            const ReflectionCaptureDomainStamps currentStamps = ComputeDynamicCaptureDomainStamps(world, probe, requestedSettings);

            const auto existingIt = m_DynamicViewCache->Captures.find(probeKey);
            const std::shared_ptr<DynamicReflectionProbeGeneration> existing =
                (existingIt != m_DynamicViewCache->Captures.end() &&
                 existingIt->second &&
                 existingIt->second->IsValidForDevice(currentEpoch))
                ? existingIt->second
                : nullptr;

            const bool forcedInvalidation = m_DynamicViewCache->Invalidations.contains(probeKey);
            const bool manualRequested = m_DynamicViewCache->ManualRequests.contains(probeKey);
            ReflectionInvalidation invalidation;
            if (existing && m_ReflectionService) {
                invalidation = m_ReflectionService->EvaluateInvalidation(existing->DomainStamps, currentStamps, manualRequested);
                if (existing->InputStamp == 0) {
                    invalidation.SettingsChanged = true;
                }
            } else {
                invalidation = ReflectionInvalidation{true, true, true, true, true, true, true, true, manualRequested};
            }

            const bool needsCapture = !existing || invalidation.Any() || forcedInvalidation;
            auto pendingIt = m_DynamicViewCache->Pending.find(probeKey);
            if (pendingIt != m_DynamicViewCache->Pending.end()) {
                const auto& job = pendingIt->second;
                const uint64_t currentStructuralRev = world.ViewSceneRevision.value_or(world.SceneRevision);
                const uint64_t currentStaticGeom = ComputeStaticMeshGeometryStamp(world);
                // Hold one frozen skin pose generation across scheduled cubemap faces while in flight.
                const bool incompatible = !job ||
                    (job->Policy.Resolution != probe.CaptureResolution) ||
                    (job->DomainStamps.DeviceEpoch != currentStamps.DeviceEpoch) ||
                    (job->DomainStamps.SceneInstanceID != currentStamps.SceneInstanceID) ||
                    (job->DomainStamps.SceneLifetimeEpoch != currentStamps.SceneLifetimeEpoch) ||
                    (job->DomainStamps.TransformStamp != currentStamps.TransformStamp) ||
                    (job->DomainStamps.SettingsStamp != currentStamps.SettingsStamp) ||
                    (job->DomainStamps.LightingStamp != currentStamps.LightingStamp) ||
                    (job->DomainStamps.MaterialStamp != currentStamps.MaterialStamp) ||
                    (job->DomainStamps.AssetStamp != currentStamps.AssetStamp) ||
                    (job->StructuralSceneRevision != currentStructuralRev) ||
                    (job->StaticGeometryStamp != currentStaticGeom);
                if (incompatible) {
                    m_DynamicViewCache->Pending.erase(pendingIt);
                    pendingIt = m_DynamicViewCache->Pending.end();
                }
            }
            const bool hasPendingJob = (pendingIt != m_DynamicViewCache->Pending.end() && pendingIt->second != nullptr);

            auto& status = m_DynamicViewCache->Statuses[probeKey];
            status.ProbeKey = probeKey;
            status.EntityID = probe.EntityID;
            status.StableUUID = probe.StableUUID;
            status.CaptureMode = probe.CaptureMode;
            status.HasGeneration = bool(existing);
            status.ActiveGenerationID = existing ? existing->GenerationID : 0;
            status.ActiveInputStamp = existing ? existing->InputStamp : 0;
            status.TargetInputStamp = currentStamps.CombinedStamp;
            status.CachedBytes = existing ? existing->CachedBytes : 0;
            status.ResidentBytes = existing ? existing->ResidentBytes : 0;
            status.EffectiveStorageMode = existing ? existing->EffectiveStorageMode : ReflectionProbeStorageMode::Cubemap;
            status.FallbackReason = existing ? existing->FallbackReason : std::string{};
            status.LastUsedSequence = existing ? existing->LastUsedSequence : 0;
            status.TotalFaces = ReflectionCaptureContract::FaceCount;
            status.PendingInvalidation = needsCapture ? invalidation : ReflectionInvalidation{};

            if (probe.CaptureMode == ReflectionProbeCaptureMode::Manual && !manualRequested && !hasPendingJob) {
                status.Pending = false;
                if (needsCapture) {
                    status.ManualRefreshRequired = true;
                    status.Stale = bool(existing);
                    status.CompletedFaces = existing ? ReflectionCaptureContract::FaceCount : 0u;
                    if (!status.Failed) {
                        status.State = existing ? DynamicCaptureLifecycleState::Stale : DynamicCaptureLifecycleState::Idle;
                        status.LastDiagnostic = existing
                            ? (forcedInvalidation ? m_DynamicViewCache->Invalidations[probeKey] : std::string("DYNAMIC_PROBE_STALE: manual probe awaiting capture"))
                            : std::string("DYNAMIC_PROBE_MANUAL_IDLE: awaiting manual capture request");
                    }
                } else {
                    status.ManualRefreshRequired = false;
                    status.Stale = false;
                    status.Failed = false;
                    status.State = DynamicCaptureLifecycleState::Ready;
                    status.CompletedFaces = ReflectionCaptureContract::FaceCount;
                    if (!status.FallbackReason.empty()) {
                        status.LastDiagnostic = status.FallbackReason;
                    } else {
                        status.LastDiagnostic.clear();
                    }
                }
                continue;
            }

            if (!needsCapture && !hasPendingJob) {
                status.State = DynamicCaptureLifecycleState::Ready;
                status.Stale = false;
                status.Pending = false;
                status.Failed = false;
                status.ManualRefreshRequired = false;
                status.CompletedFaces = ReflectionCaptureContract::FaceCount;
                if (!status.FallbackReason.empty()) {
                    status.LastDiagnostic = status.FallbackReason;
                } else {
                    status.LastDiagnostic.clear();
                }
                continue;
            }

            const auto failedIt = m_DynamicViewCache->FailedRevisions.find(probeKey);
            if (failedIt != m_DynamicViewCache->FailedRevisions.end() &&
                failedIt->second == currentStamps.CombinedStamp &&
                !manualRequested) {
                status.State = DynamicCaptureLifecycleState::Failed;
                status.Failed = true;
                status.Pending = false;
                status.Stale = bool(existing);
                status.CompletedFaces = existing ? ReflectionCaptureContract::FaceCount : 0u;
                continue;
            }

            uint64_t priorityScore = static_cast<uint64_t>(world.ReflectionProbes.size() - idx);
            if (std::find(viewPriorityKeys.begin(), viewPriorityKeys.end(), probeKey) != viewPriorityKeys.end()) {
                priorityScore += 1000000ull;
            }
            if (hasPendingJob) priorityScore += 10000ull;
            if (manualRequested) priorityScore += 1000ull;

            status.State = DynamicCaptureLifecycleState::Pending;
            status.Pending = true;
            status.Failed = false;
            status.ManualRefreshRequired = false;
            status.Stale = bool(existing) || invalidation.Any();
            status.CompletedFaces = hasPendingJob ? pendingIt->second->CompletedFaces : 0u;
            status.LastDiagnostic = hasPendingJob
                ? ("DYNAMIC_PROBE_PENDING: captured " + std::to_string(pendingIt->second->CompletedFaces) + "/6 faces")
                : "DYNAMIC_PROBE_PENDING: queued for bounded capture";

            candidates.push_back(CandidateProbe{&probe, probeKey, currentStamps, priorityScore, manualRequested});
            workQueue.push_back(ReflectionCaptureContract::ScheduledCaptureWork{
                probeKey,
                hasPendingJob ? (ReflectionCaptureContract::FaceCount - pendingIt->second->CompletedFaces)
                              : ReflectionCaptureContract::FaceCount,
                priorityScore
            });
        }

        if (workQueue.empty()) {
            return;
        }

        const auto plan = ReflectionCaptureContract::ComputeFrameCaptureSchedule(
            workQueue,
            requestedSettings.ReflectionCaptureMaxProbesPerFrame,
            requestedSettings.ReflectionCaptureMaxFacesPerFrame);
        if (plan.empty()) {
            return;
        }

        auto findCandidate = [&](const std::string& key) -> const CandidateProbe* {
            for (const auto& c : candidates) {
                if (c.ProbeKey == key) return &c;
            }
            return nullptr;
        };

        CaptureViewStateGuard viewStateGuard(*this);

        for (const auto& step : plan) {
            const CandidateProbe* candidate = findCandidate(step.ProbeKey);
            if (!candidate) continue;
            const RenderReflectionProbe& probe = *candidate->Probe;
            const std::string& probeKey = candidate->ProbeKey;

            const auto prevIt = m_DynamicViewCache->Captures.find(probeKey);
            const bool hasPrevious = (prevIt != m_DynamicViewCache->Captures.end() &&
                                      prevIt->second &&
                                      prevIt->second->IsValidForDevice(currentEpoch));

            auto failScheduled = [&](const std::string& diagnostic, uint32_t capturedFaces) {
                RecordDynamicCaptureFailure(
                    probeKey, probe, candidate->CurrentStamps.CombinedStamp, diagnostic, capturedFaces, true);
            };

            if (!m_DynamicViewCache->Pending.contains(probeKey)) {
                const ReflectionCaptureContract::ReflectionCapturePolicy policy = BuildDefaultCapturePolicy(probe);
                uint32_t prefilterMips = 1u;
                std::string setupDiag;
                if (!ValidateDynamicCaptureSetup(probe, policy, &prefilterMips, &setupDiag)) {
                    failScheduled(setupDiag, 0);
                    continue;
                }

                const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
                const ReflectionProbeStorageMode targetStorage =
                    ReflectionCaptureContract::ResolveProbeEffectiveStorageMode(backendPolicy, requestedSettings, probe);
                const uint64_t estimatedBytes = (targetStorage == ReflectionProbeStorageMode::Octahedral)
                    ? ReflectionCaptureContract::EstimateOctahedralProbeCacheBytes(
                        policy.Resolution, prefilterMips, policy.ColorFormat)
                    : ReflectionCaptureContract::EstimateDynamicProbeCacheBytes(
                        policy.Resolution, prefilterMips, policy.ColorFormat);
                std::string budgetReason;
                if (!EnforceDynamicCaptureCacheBudget(probeKey, estimatedBytes, effectiveBudget, &budgetReason)) {
                    failScheduled("DYNAMIC_PROBE_BUDGET: " + budgetReason, 0);
                    continue;
                }

                if (!m_CaptureTargets || !m_CaptureTargets->Configure(policy.Resolution)) {
                    failScheduled("DYNAMIC_PROBE_ALLOCATION: scratch face target allocation failed", 0);
                    continue;
                }

                auto candidateRawCubemap = std::make_shared<RHITexture>();
                if (!candidateRawCubemap->Init(RHITextureDesc::CubemapStorage(
                        policy.Resolution,
                        prefilterMips,
                        RHITextureFormat::RGBA16_FLOAT,
                        "DynamicReflectionProbeRawCubemap_" + probeKey)) ||
                    !candidateRawCubemap->IsValid()) {
                    failScheduled("DYNAMIC_PROBE_ALLOCATION: candidate raw cubemap allocation failed", 0);
                    continue;
                }

                auto newJob = std::make_unique<PendingCaptureJob>();
                newJob->ProbeKey = probeKey;
                newJob->Probe = probe;
                newJob->DomainStamps = candidate->CurrentStamps;
                newJob->StructuralSceneRevision = world.ViewSceneRevision.value_or(world.SceneRevision);
                newJob->StaticGeometryStamp = ComputeStaticMeshGeometryStamp(world);
                newJob->Policy = policy;
                newJob->CaptureSettings = backendPolicy.ResolveSettings(
                    ReflectionCaptureContract::SanitizeCaptureSettings(requestedSettings, policy));
                newJob->FilteredWorld = ReflectionCaptureContract::FilterCaptureWorld(world, policy);
                newJob->PrefilterMips = prefilterMips;
                newJob->EstimatedCacheBytes = estimatedBytes;
                newJob->CompletedFaces = 0;
                newJob->RequestedStorageMode = requestedSettings.ProbeStorageMode;
                newJob->CandidateRawCubemap = std::move(candidateRawCubemap);
                newJob->ManualTrigger = candidate->ManualRequested;
                m_DynamicViewCache->Pending.emplace(probeKey, std::move(newJob));
            } else {
                const uint32_t priorFaces = m_DynamicViewCache->Pending[probeKey]->CompletedFaces;
                if (!m_CaptureTargets || !m_CaptureTargets->Configure(m_DynamicViewCache->Pending[probeKey]->Policy.Resolution)) {
                    failScheduled("DYNAMIC_PROBE_ALLOCATION: scratch face target allocation failed", priorFaces);
                    continue;
                }
            }

            PendingCaptureJob& job = *m_DynamicViewCache->Pending.at(probeKey);
            bool aborted = false;
            for (uint32_t i = 0; i < step.FacesToRun && job.CompletedFaces < ReflectionCaptureContract::FaceCount; ++i) {
                std::string faceDiag;
                if (!CaptureSingleProbeFace(
                        job.FilteredWorld, job.Probe, job.Policy, job.CaptureSettings,
                        job.CandidateRawCubemap, job.CompletedFaces, &faceDiag)) {
                    failScheduled(faceDiag, job.CompletedFaces);
                    aborted = true;
                    break;
                }
                ++job.CompletedFaces;
                ++m_DynamicViewCache->LastScheduledFaces;
            }
            if (aborted) continue;

            ++m_DynamicViewCache->LastScheduledProbes;
            if (job.CompletedFaces < ReflectionCaptureContract::FaceCount) {
                auto& status = m_DynamicViewCache->Statuses[probeKey];
                status.State = DynamicCaptureLifecycleState::Pending;
                status.Pending = true;
                status.Failed = false;
                status.HasGeneration = hasPrevious;
                status.Stale = hasPrevious;
                status.CompletedFaces = job.CompletedFaces;
                status.LastDiagnostic = "DYNAMIC_PROBE_PENDING: captured " + std::to_string(job.CompletedFaces) + "/6 faces";
                continue;
            }

            SceneRenderSettings finalizeSettings = requestedSettings;
            finalizeSettings.ProbeStorageMode = job.RequestedStorageMode;
            std::string finalizeDiag;
            if (!FinalizeAndPublishDynamicProbe(
                    probeKey, job.Probe, job.DomainStamps, job.DomainStamps.CombinedStamp,
                    job.Policy, finalizeSettings, job.PrefilterMips, effectiveBudget,
                    job.CandidateRawCubemap, nullptr, &finalizeDiag)) {
                failScheduled(finalizeDiag, job.CompletedFaces);
                continue;
            }
        }
    }

    PlanarReflectionCaptureResult CaptureCoordinator::CapturePlanarReflection(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        RHITexture* targetColor,
        RHITexture* targetDepth,
        const SceneRenderSettings& settings,
        const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride) {
        return CapturePlanarReflectionInternal(
            world,
            mainCamera,
            reflector,
            targetColor,
            targetDepth,
            settings,
            policyOverride,
            true);
    }

    PlanarReflectionCaptureResult CaptureCoordinator::CapturePlanarReflectionInternal(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        RHITexture* targetColor,
        RHITexture* targetDepth,
        const SceneRenderSettings& settings,
        const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride,
        bool waitForCompletion) {
        PlanarReflectionCaptureResult result{};
        result.ReflectorEntityID = reflector.EntityID;
        result.ReflectorUUID = reflector.StableUUID;
        auto finish = [&](const PlanarReflectionCaptureResult& out) {
            m_PlanarViewCache->LastResult = out;
            return out;
        };
        auto failCapture = [&](const std::string& diagnostic) {
            result.Success = false;
            result.Diagnostic = diagnostic;
            return finish(result);
        };

        const bool rendererInitialized = m_HostRefs.Initialized && *m_HostRefs.Initialized;
        if (!rendererInitialized || !m_Device || !m_Device->CanSubmit()) {
            return failCapture("PLANAR_CAPTURE_NOT_READY: renderer device cannot submit");
        }
        if (m_PlanarSession.Active) {
            return failCapture("PLANAR_RECURSION_BLOCKED: planar capture cannot re-enter itself");
        }
        if (!world.ErrorMessage.empty()) {
            return failCapture("PLANAR_WORLD_INVALID: " + world.ErrorMessage);
        }
        if (!targetColor || !targetColor->IsValid() || !targetColor->GetRTV() ||
            !targetDepth || !targetDepth->IsValid() || !targetDepth->GetDSV()) {
            return failCapture("PLANAR_TARGET_INVALID: valid planar color RTV and depth DSV required");
        }
        const uint64_t currentEpoch = m_Device->GetEpoch();
        if (targetColor->GetHandle().Epoch != currentEpoch || targetDepth->GetHandle().Epoch != currentEpoch) {
            return failCapture("PLANAR_TARGET_EPOCH_MISMATCH: planar target generation belongs to a stale device epoch");
        }
        if (targetColor->GetWidth() == 0u || targetColor->GetHeight() == 0u ||
            targetColor->GetWidth() != targetDepth->GetWidth() ||
            targetColor->GetHeight() != targetDepth->GetHeight() ||
            targetColor->GetDesc().SampleCount != 1u || targetDepth->GetDesc().SampleCount != 1u) {
            return failCapture("PLANAR_TARGET_MISMATCH: planar color and depth must be single-sample with matching extents");
        }

        const PlanarReflectionContract::PlanarReflectionSurface surface =
            PlanarReflectionContract::BuildSurfaceFromReflector(reflector);
        PlanarReflectionContract::PlanarReflectionPolicy policy;
        if (policyOverride) {
            policy = *policyOverride;
        } else {
            policy.ResolutionScale = reflector.ResolutionScale;
            policy.IncludeSkybox = reflector.CaptureSkybox;
            policy.IncludeShadows = reflector.CaptureShadows;
            policy.ExcludeEntityID = reflector.EntityID;
        }

        const PlanarReflectionContract::MirroredCameraResult mirrored =
            PlanarReflectionContract::BuildMirroredCamera(mainCamera, surface, policy);
        if (!mirrored.Valid) {
            return failCapture(mirrored.Diagnostic.empty() ? "PLANAR_CAMERA_INVALID" : mirrored.Diagnostic);
        }

        const uint32_t targetW = targetColor->GetWidth();
        const uint32_t targetH = targetColor->GetHeight();
        RHIViewTargetDesc scratchDesc{};
        scratchDesc.Width = targetW;
        scratchDesc.Height = targetH;
        scratchDesc.ColorFormat = targetColor->GetFormat();
        scratchDesc.DepthFormat = targetDepth->GetFormat();
        scratchDesc.EnableDepth = true;
        scratchDesc.Samples = 1u;
        scratchDesc.OwnPrimary = false;
        scratchDesc.EnablePlanarReflection = false;
        if (!m_PlanarScratchViewTargets) {
            m_PlanarScratchViewTargets = std::make_shared<RHIViewTargets>();
        }
        if (!m_PlanarScratchViewTargets->IsValid() ||
            m_PlanarScratchViewTargets->GetDesc() != scratchDesc ||
            !m_PlanarScratchViewTargets->Get(RHIViewTarget::Color) ||
            m_PlanarScratchViewTargets->Get(RHIViewTarget::Color)->GetNative() != targetColor->GetNative() ||
            !m_PlanarScratchViewTargets->Get(RHIViewTarget::Depth) ||
            m_PlanarScratchViewTargets->Get(RHIViewTarget::Depth)->GetNative() != targetDepth->GetNative()) {
            if (!m_PlanarScratchViewTargets->Configure(scratchDesc, targetColor, targetDepth)) {
                return failCapture("PLANAR_SCRATCH_TARGETS_FAILED: unable to configure planar capture view targets");
            }
        }

        const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
        const SceneRenderSettings captureSettings = backendPolicy.ResolveSettings(
            PlanarReflectionContract::SanitizeCaptureSettings(settings, policy));
        const RenderWorld filteredWorld = PlanarReflectionContract::FilterCaptureWorld(world, reflector, policy);

        CaptureViewStateGuard viewStateGuard(*this);
        if (m_HostRefs.CurrentColorFormat) *m_HostRefs.CurrentColorFormat = ToNRIFormat(targetColor->GetFormat());
        if (m_HostRefs.CurrentDepthFormat) *m_HostRefs.CurrentDepthFormat = ToNRIFormat(targetDepth->GetFormat());
        if (m_HostRefs.CurrentMSAASamples) *m_HostRefs.CurrentMSAASamples = 1u;

        m_PlanarSession = {};
        m_PlanarSession.Active = true;
        m_PlanarSession.ReverseWinding = mirrored.ReverseWinding;
        m_PlanarSession.IncludeTransparent = policy.IncludeTransparent;
        m_PlanarSession.IncludeParticles = policy.IncludeParticles;
        m_PlanarSession.IncludeEditorOverlays = policy.IncludeEditorOverlays;
        m_PlanarSession.ExcludeEntityID = reflector.EntityID;
        m_PlanarSession.TargetColor = targetColor;
        m_PlanarSession.TargetDepth = targetDepth;
        m_PlanarSession.WorldPlane = mirrored.WorldPlane;

        std::erase_if(m_PlanarViewCache->Published, [&](const auto& item) {
            if (item.second.PublishedColorHandle != targetColor->GetHandle()) return false;
            if (auto st = m_PlanarViewCache->Statuses.find(item.first); st != m_PlanarViewCache->Statuses.end()) {
                st->second = {};
                st->second.LastDiagnostic = "PLANAR_EVICTED: explicit capture replaced published pixels";
            }
            return true;
        });
        if (m_PlanarViewCache->Resolve.PublishedColorHandle == targetColor->GetHandle()) {
            m_PlanarViewCache->Resolve = {};
        }

        if (!m_Renderer) {
            m_PlanarSession = {};
            return failCapture("PLANAR_CAPTURE_NOT_READY: renderer host unbound");
        }

        m_Renderer->RenderWorldView(
            filteredWorld,
            mirrored.Camera,
            targetColor->GetNative(),
            targetColor->GetRTV(),
            targetDepth->GetNative(),
            targetDepth->GetDSV(),
            targetW,
            targetH,
            captureSettings,
            nullptr,
            m_PlanarScratchViewTargets);

        m_PlanarSession = {};
        if (!m_PlanarRenderSucceeded || !m_PlanarLastCompletion ||
            (waitForCompletion && !WaitForDeviceToken(m_PlanarLastCompletion))) {
            return failCapture("PLANAR_CAPTURE_RENDER_FAILED: planar scene render or completion failed");
        }

        result.Success = true;
        result.ObliqueClippingApplied = mirrored.ObliqueClippingApplied;
        result.ReverseWindingApplied = mirrored.ReverseWinding;
        result.TargetWidth = targetW;
        result.TargetHeight = targetH;
        result.WorldPlane = mirrored.WorldPlane;
        result.ViewPlane = mirrored.ViewPlane;
        return finish(result);
    }

    PlanarReflectionCaptureResult CaptureCoordinator::CapturePlanarReflectionToTargets(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        RHIViewTargets& viewTargets,
        const SceneRenderSettings& settings,
        const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride) {
        if (!viewTargets.Validate() || !viewTargets.GetDesc().EnablePlanarReflection) {
            PlanarReflectionCaptureResult fail{};
            fail.ReflectorEntityID = reflector.EntityID;
            fail.ReflectorUUID = reflector.StableUUID;
            fail.Diagnostic = "PLANAR_TARGETS_DISABLED: RHIViewTargets does not enable valid planar targets";
            m_PlanarViewCache->LastResult = fail;
            return fail;
        }
        return CapturePlanarReflection(
            world,
            mainCamera,
            reflector,
            viewTargets.GetPlanarColor(),
            viewTargets.GetPlanarDepth(),
            settings,
            policyOverride);
    }

    bool CaptureCoordinator::SynchronizePlanarCaptureCacheState(const RenderWorld& world) {
        const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0;
        if (m_Device) {
            m_Device->PollCompletedSubmissions();
        }
        if (m_PlanarLastCompletion) {
            if (!m_Device || currentEpoch == 0 || m_PlanarLastCompletion.Epoch != currentEpoch ||
                m_Device->IsCompleted(m_PlanarLastCompletion)) {
                m_PlanarLastCompletion = {};
            }
        }

        const bool sceneReplaced =
            (world.SceneInstanceID != 0 && m_PlanarViewCache->SceneInstanceID != 0 &&
             (world.SceneInstanceID != m_PlanarViewCache->SceneInstanceID ||
              (world.SceneLifetimeEpoch != 0 && m_PlanarViewCache->SceneLifetimeEpoch != 0 &&
               world.SceneLifetimeEpoch != m_PlanarViewCache->SceneLifetimeEpoch)));

        std::vector<std::pair<std::string, std::string>> evictions;
        for (const auto& [key, entry] : m_PlanarViewCache->Published) {
            if (currentEpoch != 0 && entry.DeviceEpoch != currentEpoch) {
                evictions.emplace_back(key, "PLANAR_EVICTED: device epoch reset");
                continue;
            }
            const bool entrySceneMismatch =
                (world.SceneInstanceID != 0 && entry.SceneInstanceID != 0 &&
                 (entry.SceneInstanceID != world.SceneInstanceID ||
                  (world.SceneLifetimeEpoch != 0 && entry.SceneLifetimeEpoch != 0 &&
                   entry.SceneLifetimeEpoch != world.SceneLifetimeEpoch)));
            if (sceneReplaced || entrySceneMismatch) {
                evictions.emplace_back(key, "PLANAR_EVICTED: retired scene replaced");
            }
        }
        if ((sceneReplaced || !evictions.empty()) && m_PlanarLastCompletion && m_Device &&
            currentEpoch != 0 && m_PlanarLastCompletion.Epoch == currentEpoch) {
            if (!m_Device->WaitForCompletion(m_PlanarLastCompletion)) return false;
            m_PlanarLastCompletion = {};
        }
        for (const auto& [key, reason] : evictions) {
            m_PlanarViewCache->Published.erase(key);
            if (auto st = m_PlanarViewCache->Statuses.find(key); st != m_PlanarViewCache->Statuses.end()) {
                st->second.HasCapture = false;
                st->second.Stale = false;
                st->second.PreservedPreviousGeneration = false;
                st->second.ActiveGenerationID = 0;
                st->second.ActiveInputStamp = 0;
                st->second.State = PlanarCaptureLifecycleState::Idle;
                st->second.LastDiagnostic = reason;
            }
        }

        if (sceneReplaced) {
            m_PlanarViewCache->Statuses.clear();
            m_PlanarViewCache->ManualRequests.clear();
            m_PlanarViewCache->Invalidations.clear();
            m_PlanarViewCache->FailedRevisions.clear();
        }
        if (world.SceneInstanceID != 0) {
            m_PlanarViewCache->SceneInstanceID = world.SceneInstanceID;
            m_PlanarViewCache->SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        }
        return true;
    }

    bool CaptureCoordinator::PublishPlanarScratchCopy(RHITexture& srcColor, RHITexture& dstColor, std::string* outDiagnostic) {
        auto fail = [&](const char* reason) { if (outDiagnostic) *outDiagnostic = reason; return false; };
        if (!m_Device || !m_Device->CanSubmit() || !srcColor.IsValid() || !dstColor.IsValid())
            return fail("PLANAR_PUBLISH_COPY_INVALID: invalid scratch/target");
        if (ScopedRHIFault::Invoke("PlanarPublishCopy", [] { return nri::Result::SUCCESS; }) != nri::Result::SUCCESS)
            return fail("PLANAR_PUBLISH_COPY_FAULT: publication blocked");

        m_Device->PollCompletedSubmissions();
        RHITexture candidate;
        auto desc = RHITextureDesc::RenderTarget2D(dstColor.GetWidth(), dstColor.GetHeight(),
            dstColor.GetFormat(), "PlanarPublicationCandidate");
        if (!candidate.Init(desc)) return fail("PLANAR_PUBLISH_ALLOC_FAILED");
        RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) return fail("PLANAR_PUBLISH_COPY_FAILED");
        RHIBuffer* copyConstants = nullptr;
        if (srcColor.GetWidth() == candidate.GetWidth() && srcColor.GetHeight() == candidate.GetHeight()) {
            cmd.CopyTexture(*candidate.GetNative(), nullptr, *srcColor.GetNative(), nullptr);
            cmd.TransitionTexture(candidate.GetNative(), RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
        } else {
            if (!m_PlanarCopyRing.EnsureIdleSlot(true) || !m_PlanarCopyRing.GetActivePool()) {
                return fail("PLANAR_RESAMPLE_SETUP_FAILED");
            }
            copyConstants = m_PlanarCopyConstantRing.AcquireIdle(sizeof(RHIPlanarReflectionConstants));
            if (!copyConstants) {
                return fail("PLANAR_RESAMPLE_SETUP_FAILED");
            }
            std::string resampleDiag;
            if (!m_PlanarReflectionPass ||
                !m_PlanarReflectionPass->RecordScratchResample(cmd, srcColor, candidate, *m_PlanarCopyRing.GetActivePool(), *copyConstants, resampleDiag)) {
                return fail(resampleDiag.empty() ? "PLANAR_RESAMPLE_SETUP_FAILED" : resampleDiag.c_str());
            }
            cmd.KeepAlive(copyConstants->AcquireLease());
        }
        if (!cmd.End() || !cmd.Submit())
            return fail("PLANAR_PUBLISH_COPY_SUBMIT_FAILED");
        const RHICompletionToken publishToken = m_Device->GetLastSubmittedToken();
        m_PlanarLastCompletion = publishToken;
        m_PlanarCopyRing.StampAllActiveInUse(publishToken);
        m_PlanarCopyConstantRing.StampAllActiveInUse(publishToken);
        if (m_ActivePlanarScratchSlot < m_PlanarScratchSlots.size()) {
            m_PlanarScratchSlots[m_ActivePlanarScratchSlot].LastCompletion = publishToken;
        }
        if (ScopedRHIFault::Invoke("PlanarPublishAfterSubmit", [] { return nri::Result::SUCCESS; }) != nri::Result::SUCCESS)
            return fail("PLANAR_PUBLISH_AFTER_SUBMIT_FAILED");
        const auto retiredHandle = dstColor.GetHandle();
        dstColor = std::move(candidate);
        std::erase_if(m_PlanarViewCache->Published, [&](const auto& value) {
            if (value.second.PublishedColorHandle != retiredHandle) return false;
            if (auto st = m_PlanarViewCache->Statuses.find(value.first); st != m_PlanarViewCache->Statuses.end()) {
                st->second.HasCapture = false;
                st->second.ActiveGenerationID = 0;
                st->second.State = PlanarCaptureLifecycleState::Idle;
                st->second.LastDiagnostic = "PLANAR_EVICTED: published view slot replaced";
            }
            return true;
        });
        return true;
    }

    bool CaptureCoordinator::AcquirePlanarScratchSlot(
        uint32_t targetW,
        uint32_t targetH,
        RHI::RHITextureFormat colorFormat,
        RHI::RHITextureFormat depthFormat,
        std::string* outDiagnostic) {
        auto fail = [&](const std::string& reason) {
            if (outDiagnostic) *outDiagnostic = reason;
            return false;
        };
        if (!m_Device) return fail("PLANAR_SCRATCH_ALLOC_FAILED: device missing");
        const uint64_t currentEpoch = m_Device->GetEpoch();
        m_Device->PollCompletedSubmissions();

        size_t chosen = m_PlanarScratchSlots.size();
        size_t oldestBusy = 0;
        uint64_t oldestValue = UINT64_MAX;
        for (size_t i = 0; i < m_PlanarScratchSlots.size(); ++i) {
            const auto& slot = m_PlanarScratchSlots[i];
            const bool idle = !slot.LastCompletion ||
                              slot.LastCompletion.Epoch != currentEpoch ||
                              m_Device->IsCompleted(slot.LastCompletion);
            if (idle) {
                chosen = i;
                break;
            }
            if (slot.LastCompletion.Value < oldestValue) {
                oldestValue = slot.LastCompletion.Value;
                oldestBusy = i;
            }
        }
        if (chosen >= m_PlanarScratchSlots.size()) {
            chosen = oldestBusy;
            if (!WaitForDeviceToken(m_PlanarScratchSlots[chosen].LastCompletion)) {
                return fail("PLANAR_COMPLETION_FAILED: prior planar scratch slot synchronization failed");
            }
        }

        auto& slot = m_PlanarScratchSlots[chosen];
        if (!slot.Color.IsValid() ||
            slot.Color.GetHandle().Epoch != currentEpoch ||
            slot.Color.GetWidth() != targetW ||
            slot.Color.GetHeight() != targetH ||
            slot.Color.GetFormat() != colorFormat) {
            RHITextureDesc scratchColorDesc = RHITextureDesc::RenderTarget2D(
                targetW, targetH, colorFormat, "PlanarPublishScratchColor");
            if (!slot.Color.Init(scratchColorDesc)) {
                return fail("PLANAR_SCRATCH_ALLOC_FAILED: unable to allocate planar scratch color target");
            }
        }
        if (!slot.Depth.IsValid() ||
            slot.Depth.GetHandle().Epoch != currentEpoch ||
            slot.Depth.GetWidth() != targetW ||
            slot.Depth.GetHeight() != targetH ||
            slot.Depth.GetFormat() != depthFormat) {
            RHITextureDesc scratchDepthDesc = RHITextureDesc::DepthStencil2D(
                targetW, targetH, depthFormat, "PlanarPublishScratchDepth");
            if (!slot.Depth.Init(scratchDepthDesc)) {
                return fail("PLANAR_SCRATCH_DEPTH_ALLOC_FAILED: unable to allocate planar scratch depth target");
            }
        }
        slot.LastCompletion = {};
        m_ActivePlanarScratchSlot = chosen;
        return true;
    }

    void CaptureCoordinator::SchedulePlanarReflectionCaptures(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const SceneRenderSettings& requestedSettings,
        RHIViewTargets* viewTargets) {
        m_PlanarViewCache->Resolve = {};
        const bool rendererInitialized = m_HostRefs.Initialized && *m_HostRefs.Initialized;
        if (!rendererInitialized || !m_Device || !m_Device->CanSubmit()) {
            return;
        }
        if (!SynchronizePlanarCaptureCacheState(world)) {
            return;
        }

        std::unordered_set<std::string> liveKeys;
        const RenderPlanarReflector* primaryReflector = nullptr;
        float bestDistanceSq = std::numeric_limits<float>::max();
        bool primaryValid = false;
        for (const auto& reflector : world.PlanarReflectors) {
            if (!reflector.Enabled) {
                continue;
            }
            liveKeys.insert(ResolvePlanarReflectorKey(reflector));
            const glm::vec3 d = reflector.Position - mainCamera.GetPosition();
            const float distSq = glm::dot(d, d);
            const auto surface = PlanarReflectionContract::BuildSurfaceFromReflector(reflector);
            const bool valid = PlanarReflectionContract::BuildMirroredCamera(mainCamera, surface).Valid;
            if (!primaryReflector || (valid && !primaryValid) || (valid == primaryValid && distSq < bestDistanceSq)) {
                primaryReflector = &reflector;
                primaryValid = valid;
                bestDistanceSq = distSq;
            }
        }
        std::erase_if(m_PlanarViewCache->Published, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_PlanarViewCache->Statuses, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_PlanarViewCache->ManualRequests, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_PlanarViewCache->Invalidations, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_PlanarViewCache->FailedRevisions, [&](const auto& item) { return !liveKeys.contains(item.first); });

        if (!primaryReflector || !requestedSettings.EnablePlanarReflections ||
            !viewTargets || !viewTargets->IsValid() || !viewTargets->GetDesc().EnablePlanarReflection) {
            return;
        }
        RHITexture* dstColor = viewTargets->GetPlanarColor();
        RHITexture* dstDepth = viewTargets->GetPlanarDepth();
        if (!dstColor || !dstColor->IsValid() || !dstDepth || !dstDepth->IsValid()) {
            return;
        }

        const uint64_t currentEpoch = m_Device->GetEpoch();
        const float componentScale = std::isfinite(primaryReflector->ResolutionScale)
            ? std::clamp(primaryReflector->ResolutionScale, 0.25f, 1.0f) : 0.5f;
        const float captureScale = std::min(viewTargets->GetDesc().PlanarResolutionScale, componentScale);
        const uint32_t targetW = RHIViewTargets::ComputePlanarTargetDimension(viewTargets->GetDesc().Width, captureScale);
        const uint32_t targetH = RHIViewTargets::ComputePlanarTargetDimension(viewTargets->GetDesc().Height, captureScale);
        const std::string key = ResolvePlanarReflectorKey(*primaryReflector);
        const PlanarReflectionContract::PlanarReflectionDomainStamps currentStamps =
            ComputePlanarCaptureDomainStamps(world, mainCamera, *primaryReflector, targetW, targetH, requestedSettings);

        const auto existingIt = m_PlanarViewCache->Published.find(key);
        const bool hasPrevious =
            (existingIt != m_PlanarViewCache->Published.end() &&
             existingIt->second.DeviceEpoch == currentEpoch &&
             existingIt->second.PublishedColorHandle == dstColor->GetHandle());

        const bool forcedInvalidation = m_PlanarViewCache->Invalidations.contains(key);
        const bool manualRequested = m_PlanarViewCache->ManualRequests.contains(key);
        PlanarReflectionContract::PlanarReflectionInvalidation invalidation;
        if (hasPrevious) {
            invalidation = PlanarReflectionContract::EvaluateInvalidation(
                existingIt->second.DomainStamps, currentStamps, manualRequested);
        } else {
            invalidation = PlanarReflectionContract::PlanarReflectionInvalidation{
                true, true, true, true, true, true, true, true, true, true, manualRequested};
        }
        const bool needsCapture = !hasPrevious || invalidation.AnyChange() || forcedInvalidation;

        auto& status = m_PlanarViewCache->Statuses[key];
        status.ReflectorKey = key;
        status.EntityID = primaryReflector->EntityID;
        status.StableUUID = primaryReflector->StableUUID;
        status.CaptureMode = primaryReflector->CaptureMode;
        status.HasCapture = hasPrevious;
        status.ActiveGenerationID = hasPrevious ? existingIt->second.GenerationID : 0;
        status.ActiveInputStamp = hasPrevious ? existingIt->second.DomainStamps.CombinedStamp : 0;
        status.TargetInputStamp = currentStamps.CombinedStamp;
        status.TargetWidth = targetW;
        status.TargetHeight = targetH;
        status.PendingInvalidation = needsCapture ? invalidation : PlanarReflectionContract::PlanarReflectionInvalidation{};
        if (hasPrevious) {
            status.ObliqueClippingApplied = existingIt->second.ObliqueClippingApplied;
            status.ReverseWindingApplied = existingIt->second.ReverseWindingApplied;
        }

        auto activateExistingResolve = [&] {
            if (hasPrevious) {
                m_PlanarViewCache->Resolve.ValidForResolve = true;
                m_PlanarViewCache->Resolve.ReflectorKey = key;
                m_PlanarViewCache->Resolve.Reflector = *primaryReflector;
                m_PlanarViewCache->Resolve.ReflectedViewProj = existingIt->second.ReflectedViewProj;
                m_PlanarViewCache->Resolve.PublishedColorHandle = existingIt->second.PublishedColorHandle;
            }
        };

        if (primaryReflector->CaptureMode == PlanarReflectionCaptureMode::Manual && !manualRequested) {
            status.ManualRefreshRequired = needsCapture;
            status.Stale = hasPrevious && needsCapture;
            if (needsCapture) {
                if (!status.Failed) {
                    status.State = hasPrevious ? PlanarCaptureLifecycleState::Stale : PlanarCaptureLifecycleState::Idle;
                    status.LastDiagnostic = hasPrevious
                        ? (forcedInvalidation ? m_PlanarViewCache->Invalidations[key] : std::string("PLANAR_STALE: manual reflector awaiting capture"))
                        : std::string("PLANAR_MANUAL_IDLE: awaiting manual capture request");
                }
            } else {
                status.State = PlanarCaptureLifecycleState::Ready;
                status.Failed = false;
                status.PreservedPreviousGeneration = false;
                status.LastDiagnostic.clear();
                ++m_PlanarViewCache->Stats.CacheHits;
            }
            activateExistingResolve();
            return;
        }

        if (!needsCapture) {
            status.State = PlanarCaptureLifecycleState::Ready;
            status.Stale = false;
            status.Failed = false;
            status.ManualRefreshRequired = false;
            status.PreservedPreviousGeneration = false;
            status.LastDiagnostic.clear();
            ++m_PlanarViewCache->Stats.CacheHits;
            activateExistingResolve();
            return;
        }

        if (const auto failedIt = m_PlanarViewCache->FailedRevisions.find(key);
            failedIt != m_PlanarViewCache->FailedRevisions.end() &&
            failedIt->second == currentStamps.CombinedStamp &&
            !manualRequested) {
            status.State = PlanarCaptureLifecycleState::Failed;
            status.Failed = true;
            status.Stale = hasPrevious;
            status.PreservedPreviousGeneration = hasPrevious;
            activateExistingResolve();
            return;
        }

        auto failScheduled = [&](const std::string& diagnostic, bool retryable = true) {
            m_PlanarViewCache->ManualRequests.erase(key);
            if (retryable) m_PlanarViewCache->FailedRevisions.erase(key);
            else m_PlanarViewCache->FailedRevisions[key] = currentStamps.CombinedStamp;
            ++m_PlanarViewCache->Stats.FailedCaptures;
            status.State = PlanarCaptureLifecycleState::Failed;
            status.Failed = true;
            status.HasCapture = hasPrevious;
            status.Stale = hasPrevious;
            status.ManualRefreshRequired = (primaryReflector->CaptureMode == PlanarReflectionCaptureMode::Manual);
            status.PreservedPreviousGeneration = hasPrevious;
            status.LastDiagnostic = diagnostic;
            activateExistingResolve();
        };

        const PlanarReflectionContract::PlanarReflectionSurface surface =
            PlanarReflectionContract::BuildSurfaceFromReflector(*primaryReflector);
        PlanarReflectionContract::PlanarReflectionPolicy policy;
        policy.ResolutionScale = primaryReflector->ResolutionScale;
        policy.IncludeSkybox = primaryReflector->CaptureSkybox;
        policy.IncludeShadows = primaryReflector->CaptureShadows;
        policy.ExcludeEntityID = primaryReflector->EntityID;

        const PlanarReflectionContract::MirroredCameraResult mirrored =
            PlanarReflectionContract::BuildMirroredCamera(mainCamera, surface, policy);
        if (!surface.Valid || !mirrored.Valid) {
            failScheduled(mirrored.Diagnostic.empty() ? "PLANAR_CAMERA_INVALID" : mirrored.Diagnostic, false);
            return;
        }

        std::string scratchDiag;
        if (!AcquirePlanarScratchSlot(targetW, targetH, dstColor->GetFormat(), dstDepth->GetFormat(), &scratchDiag)) {
            failScheduled(scratchDiag);
            return;
        }
        auto& scratchSlot = m_PlanarScratchSlots[m_ActivePlanarScratchSlot];

        const PlanarReflectionCaptureResult capRes = CapturePlanarReflectionInternal(
            world,
            mainCamera,
            *primaryReflector,
            &scratchSlot.Color,
            &scratchSlot.Depth,
            requestedSettings,
            &policy,
            false);
        scratchSlot.LastCompletion = m_PlanarLastCompletion;
        if (!capRes.Success) {
            failScheduled(capRes.Diagnostic.empty() ? "PLANAR_CAPTURE_FAILED" : capRes.Diagnostic);
            return;
        }

        std::string copyDiag;
        if (!PublishPlanarScratchCopy(scratchSlot.Color, *dstColor, &copyDiag)) {
            failScheduled(copyDiag);
            return;
        }

        m_PlanarViewCache->ManualRequests.erase(key);
        m_PlanarViewCache->Invalidations.erase(key);
        m_PlanarViewCache->FailedRevisions.erase(key);

        PublishedPlanarEntry entry{};
        entry.ReflectorKey = key;
        entry.EntityID = primaryReflector->EntityID;
        entry.StableUUID = primaryReflector->StableUUID;
        entry.GenerationID = m_NextPlanarGenerationID++;
        entry.SceneInstanceID = world.SceneInstanceID;
        entry.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        entry.DeviceEpoch = currentEpoch;
        entry.PublishedColorHandle = dstColor->GetHandle();
        entry.TargetWidth = targetW;
        entry.TargetHeight = targetH;
        entry.DomainStamps = currentStamps;
        entry.Reflector = *primaryReflector;
        entry.MirroredCamera = mirrored.Camera;
        entry.ReflectedViewProj = mirrored.Camera.GetProjectionMatrixZO() * mirrored.Camera.GetViewMatrix();
        entry.ObliqueClippingApplied = capRes.ObliqueClippingApplied;
        entry.ReverseWindingApplied = capRes.ReverseWindingApplied;
        m_PlanarViewCache->Published[key] = entry;

        if (hasPrevious && invalidation.AnyChange()) {
            ++m_PlanarViewCache->Stats.InvalidatedCaptures;
        }
        ++m_PlanarViewCache->Stats.SuccessfulCaptures;
        m_PlanarViewCache->Stats.CurrentGenerationID = entry.GenerationID;

        status.State = PlanarCaptureLifecycleState::Ready;
        status.HasCapture = true;
        status.Stale = false;
        status.Failed = false;
        status.ManualRefreshRequired = false;
        status.PreservedPreviousGeneration = false;
        status.ObliqueClippingApplied = entry.ObliqueClippingApplied;
        status.ReverseWindingApplied = entry.ReverseWindingApplied;
        status.ActiveGenerationID = entry.GenerationID;
        status.ActiveInputStamp = currentStamps.CombinedStamp;
        status.PendingInvalidation = {};
        status.LastDiagnostic.clear();

        m_PlanarViewCache->Resolve.ValidForResolve = true;
        m_PlanarViewCache->Resolve.ReflectorKey = key;
        m_PlanarViewCache->Resolve.Reflector = entry.Reflector;
        m_PlanarViewCache->Resolve.ReflectedViewProj = entry.ReflectedViewProj;
        m_PlanarViewCache->Resolve.PublishedColorHandle = entry.PublishedColorHandle;
    }
}
