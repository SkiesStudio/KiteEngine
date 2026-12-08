#include <Kite/SceneExtraction.hpp>
#include <Kite/PersistentGrassBendMap.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/LocalShadowMap.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/SimulationClock.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/WindField.hpp>
#include <Kite/WindRenderTypes.hpp>
#include <Kite/VFXMaterialBinding.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/TrackedTempArena.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/AnimationPose.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>
#include <type_traits>
#include <unordered_map>

#include "SceneExtractionInternal.hpp"

namespace Kite {
    using namespace Detail::SceneExtract;

    namespace {
        struct AtomicScratchStats {
            std::atomic<uint64_t> CapacityBytes{ TrackedTempArena::kDefaultCapacityBytes };
            std::atomic<uint64_t> LastUsedBytes{ 0ull };
            std::atomic<uint64_t> PeakUsedBytes{ 0ull };
            std::atomic<uint64_t> CurrentUsedBytes{ 0ull };
            std::atomic<uint64_t> OverflowCount{ 0ull };
            std::atomic<uint64_t> ExtractCount{ 0ull };
        };
        AtomicScratchStats& GetAtomicScratchStats() {
            static AtomicScratchStats s_Stats;
            return s_Stats;
        }
        TrackedTempArena& GetThreadLocalExtractionScratch() {
            thread_local TrackedTempArena s_Arena(TrackedTempArena::kDefaultCapacityBytes, MemoryDomain::RenderExtractionScratch);
            return s_Arena;
        }
    }

    namespace Detail::SceneExtract {
        bool PassesCullingMask(const entt::registry& registry, entt::entity entity, uint32_t cullingMask) {
            if (cullingMask == 0xFFFFFFFFu) return true;
            const uint8_t layer = GetEntityLayerIndex(registry, entity);
            return (cullingMask & (1u << (layer & 31u))) != 0u;
        }

        bool PresentationMotionResolver::HasInterpolatedRigAncestor(entt::entity e) const {
            if (!Registry) return false;
            entt::entity cur = e;
            for (int depth = 0; depth < 64 && Registry->valid(cur); ++depth) {
                const auto* hc = Registry->try_get<HierarchyComponent>(cur);
                if (!hc || hc->Parent == entt::null || !Registry->valid(hc->Parent)) break;
                cur = hc->Parent;
                if (const auto* bsc = Registry->try_get<BoneSocketComponent>(cur); bsc && bsc->Enabled) return true;
                if (const auto* ac = Registry->try_get<AnimatorComponent>(cur); ac && ac->AnimatorInstance) return true;
            }
            return false;
        }

        glm::dvec3 PresentationMotionResolver::ResolveWorldTranslationD(entt::entity e) const {
            if (!Registry || !Registry->valid(e)) {
                return glm::dvec3(0.0);
            }
            if (const auto* tc = Registry->try_get<TransformComponent>(e)) {
                return tc->GetWorldTranslationD();
            }
            return ScenePtr ? glm::dvec3(glm::vec3(ScenePtr->GetWorldTransform(e)[3])) : glm::dvec3(0.0);
        }

        glm::mat4 PresentationMotionResolver::ResolveWorld(entt::entity e, int depth) const {
            auto applyShift = [&](glm::mat4 mat) {
                if (!ApplyOrigin) return mat;
                if (Registry && Registry->valid(e) && !HasInterpolatedRigAncestor(e) &&
                    !Registry->try_get<BoneSocketComponent>(e) && !Registry->try_get<AnimatorComponent>(e)) {
                    mat[3] = glm::vec4(glm::vec3(ResolveWorldTranslationD(e) - ViewOriginD), 1.0f);
                } else {
                    mat[3] = glm::vec4(glm::vec3(glm::dvec3(glm::vec3(mat[3])) - ViewOriginD), 1.0f);
                }
                return mat;
            };
            if (!ScenePtr || !Registry || !Registry->valid(e) || depth > 64) {
                return applyShift(ScenePtr ? ScenePtr->GetWorldTransform(e) : glm::mat4(1.0f));
            }
            if (const auto* bsc = Registry->try_get<BoneSocketComponent>(e); bsc && bsc->Enabled) {
                glm::mat4 socketWorld(1.0f);
                if (SceneAnimationSystem::ResolvePresentationSocketTransform(*ScenePtr, e, PresentationAlpha, socketWorld)) {
                    return applyShift(socketWorld);
                }
            }
            if (const auto* ac = Registry->try_get<AnimatorComponent>(e); ac && ac->AnimatorInstance) {
                if (const auto* cached = SceneAnimationSystem::GetOrSamplePresentationPose(*ScenePtr, e, PresentationAlpha)) {
                    return applyShift(cached->WorldTransform);
                }
            }
            if (!HasInterpolatedRigAncestor(e)) {
                glm::mat4 sampledWorld(1.0f);
                if (ScenePtr->SamplePresentationWorldTransform(e, PresentationAlpha, sampledWorld)) {
                    return applyShift(sampledWorld);
                }
            }
            if (const auto* hc = Registry->try_get<HierarchyComponent>(e);
                hc && hc->Parent != entt::null && Registry->valid(hc->Parent) && Registry->all_of<TransformComponent>(e)) {
                const PresentationMotionResolver rawSelf{ ScenePtr, Registry, PresentationAlpha, glm::dvec3(0.0), false };
                const glm::mat4 parentWorld = rawSelf.ResolveWorld(hc->Parent, depth + 1);
                return applyShift(InheritedParentTransform(parentWorld, *hc) * Registry->get<TransformComponent>(e).GetTransform());
            }
            return applyShift(ScenePtr->GetWorldTransform(e));
        }

        void PresentationMotionResolver::ResolveMotion(entt::entity e, glm::mat4& outCurr, glm::mat4& outPrev, bool& outHasPrev, int depth) const {
            auto finalizeMotion = [&]() {
                if (!ApplyOrigin) return;
                const bool exactDouble = Registry && Registry->valid(e) && !HasInterpolatedRigAncestor(e) &&
                    !Registry->try_get<BoneSocketComponent>(e) && !Registry->try_get<AnimatorComponent>(e);
                const glm::vec3 currRel = exactDouble
                    ? glm::vec3(ResolveWorldTranslationD(e) - ViewOriginD)
                    : glm::vec3(glm::dvec3(glm::vec3(outCurr[3])) - ViewOriginD);
                if (outHasPrev) {
                    const glm::vec3 delta = glm::vec3(outCurr[3]) - glm::vec3(outPrev[3]);
                    outCurr[3] = glm::vec4(currRel, 1.0f);
                    outPrev[3] = glm::vec4(currRel - delta, 1.0f);
                } else {
                    outCurr[3] = glm::vec4(currRel, 1.0f);
                    outPrev[3] = glm::vec4(currRel, 1.0f);
                }
            };
            if (!ScenePtr || !Registry || !Registry->valid(e) || depth > 64) {
                outCurr = ScenePtr ? ScenePtr->GetWorldTransform(e) : glm::mat4(1.0f);
                outPrev = outCurr;
                outHasPrev = false;
                finalizeMotion();
                return;
            }
            if (const auto* bsc = Registry->try_get<BoneSocketComponent>(e); bsc && bsc->Enabled) {
                glm::mat4 socketWorld(1.0f);
                if (SceneAnimationSystem::ResolvePresentationSocketTransform(*ScenePtr, e, PresentationAlpha, socketWorld)) {
                    outCurr = socketWorld;
                    outPrev = socketWorld;
                    outHasPrev = false;
                    finalizeMotion();
                    return;
                }
            }
            if (const auto* ac = Registry->try_get<AnimatorComponent>(e); ac && ac->AnimatorInstance) {
                if (const auto* cached = SceneAnimationSystem::GetOrSamplePresentationPose(*ScenePtr, e, PresentationAlpha)) {
                    outCurr = cached->WorldTransform;
                    outPrev = cached->PrevWorldTransform;
                    outHasPrev = true;
                    finalizeMotion();
                    return;
                }
            }
            if (!HasInterpolatedRigAncestor(e)) {
                glm::mat4 sampledCurr(1.0f);
                glm::mat4 sampledPrev(1.0f);
                bool hasPair = false;
                if (ScenePtr->SamplePresentationWorldTransform(e, PresentationAlpha, sampledCurr, &sampledPrev, &hasPair)) {
                    outCurr = sampledCurr;
                    outPrev = hasPair ? sampledPrev : sampledCurr;
                    outHasPrev = hasPair;
                    finalizeMotion();
                    return;
                }
            }
            if (const auto* hc = Registry->try_get<HierarchyComponent>(e);
                hc && hc->Parent != entt::null && Registry->valid(hc->Parent) && Registry->all_of<TransformComponent>(e)) {
                const PresentationMotionResolver rawSelf{ ScenePtr, Registry, PresentationAlpha, glm::dvec3(0.0), false };
                glm::mat4 parentCurr(1.0f), parentPrev(1.0f);
                bool parentHasPrev = false;
                rawSelf.ResolveMotion(hc->Parent, parentCurr, parentPrev, parentHasPrev, depth + 1);
                const glm::mat4 localMat = Registry->get<TransformComponent>(e).GetTransform();
                outCurr = InheritedParentTransform(parentCurr, *hc) * localMat;
                outPrev = InheritedParentTransform(parentPrev, *hc) * localMat;
                outHasPrev = parentHasPrev;
                finalizeMotion();
                return;
            }
            outCurr = ScenePtr->GetWorldTransform(e);
            outPrev = outCurr;
            outHasPrev = false;
            finalizeMotion();
        }
    }

    SceneExtractionScratchStats GetSceneExtractionScratchStats() {
        const auto& s = GetAtomicScratchStats();
        SceneExtractionScratchStats out{};
        out.CapacityBytes = s.CapacityBytes.load(std::memory_order_relaxed);
        out.LastUsedBytes = s.LastUsedBytes.load(std::memory_order_relaxed);
        out.PeakUsedBytes = s.PeakUsedBytes.load(std::memory_order_relaxed);
        out.CurrentUsedBytes = s.CurrentUsedBytes.load(std::memory_order_relaxed);
        out.OverflowCount = s.OverflowCount.load(std::memory_order_relaxed);
        out.ExtractCount = s.ExtractCount.load(std::memory_order_relaxed);
        return out;
    }

    void ResetSceneExtractionScratchStatsForTest() {
        auto& s = GetAtomicScratchStats();
        s.LastUsedBytes.store(0ull, std::memory_order_relaxed);
        s.PeakUsedBytes.store(0ull, std::memory_order_relaxed);
        s.CurrentUsedBytes.store(0ull, std::memory_order_relaxed);
        s.OverflowCount.store(0ull, std::memory_order_relaxed);
        s.ExtractCount.store(0ull, std::memory_order_relaxed);
    }

    static void ExtractInternalInto(const Scene& scene, RenderWorld& world, const SceneExtractionOptions& options) {
        world.ResetForReuse();
        if (!scene.CanMutate()) { world.ErrorMessage = "Extraction requires the scene owner boundary"; return; }
        TrackedTempArena& scratch = GetThreadLocalExtractionScratch();
        const uint64_t overflowBefore = scratch.OverflowAllocCount();
        TrackedTempArena::Scope scratchScope(scratch);
        struct ScratchTelemetryGuard {
            TrackedTempArena& Arena;
            uint64_t OverflowBefore;
            ~ScratchTelemetryGuard() {
                auto& s = GetAtomicScratchStats();
                s.CapacityBytes.store(static_cast<uint64_t>(Arena.CapacityBytes()), std::memory_order_relaxed);
                const uint64_t used = static_cast<uint64_t>(Arena.UsedBytes());
                s.LastUsedBytes.store(used, std::memory_order_relaxed);
                uint64_t prevPeak = s.PeakUsedBytes.load(std::memory_order_relaxed);
                while (used > prevPeak && !s.PeakUsedBytes.compare_exchange_weak(prevPeak, used, std::memory_order_relaxed)) {}
                const uint64_t overflows = Arena.OverflowAllocCount() - OverflowBefore;
                if (overflows > 0ull) {
                    s.OverflowCount.fetch_add(overflows, std::memory_order_relaxed);
                }
                s.ExtractCount.fetch_add(1ull, std::memory_order_relaxed);
                s.CurrentUsedBytes.store(0ull, std::memory_order_relaxed);
            }
        } scratchTelemetryGuard{ scratch, overflowBefore };

        const auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeActive();
        const bool isGameplayView = options.IsGameplayViewOverride.value_or(isRuntime);
        const float presentationAlpha = options.PresentationAlphaOverride.value_or(scene.GetPresentationAlpha());
        if (options.SceneTimeOverride) {
            world.SceneTime = *options.SceneTimeOverride;
            world.PrevSceneTime = options.PrevSceneTimeOverride.value_or(world.SceneTime);
        } else if (const auto* clock = scene.GetObservedSimulationClock(); clock != nullptr) {
            const double totalSim = clock->GetDiagnostics().TotalSimulationTime;
            const double frameDt = static_cast<double>(std::max(0.0f, clock->GetFrameSimulationDelta()));
            world.SceneTime = static_cast<float>(totalSim);
            world.PrevSceneTime = static_cast<float>(std::max(0.0, totalSim - frameDt));
        }
        world.SkipTargetTextureId = RuntimeRenderTargetRegistry::NormalizeTargetId(options.SkipTargetTextureId);

        const PresentationMotionResolver rawMotionResolver{ &scene, &registry, presentationAlpha, glm::dvec3(0.0), false };

        // 1. Camera extraction & Camera-Relative LWC Origin Selection
        bool hasFrustumCullMatrix = false;
        glm::mat4 cameraFrustumVPZO(1.0f);
        bool hasExtractedCam = false;
        PerspectiveCamera baseCam;
        glm::dvec3 camWorldPosD(0.0);
        if (options.CameraOverride) {
            baseCam = *options.CameraOverride;
            camWorldPosD = baseCam.GetWorldPositionD();
            hasExtractedCam = true;
        } else {
            auto cameraView = registry.view<TransformComponent, CameraComponent>();
            entt::entity bestEntity = entt::null;
            int bestPriority = std::numeric_limits<int>::min();
            bool bestPrimary = false;
            uint64_t bestUUID = std::numeric_limits<uint64_t>::max();
            for (auto entity : cameraView) {
                if (!IsEntityActive(registry, entity, isRuntime)) continue;
                const auto& cam = cameraView.get<CameraComponent>(entity);
                if (!cam.TargetTextureId.empty()) continue;
                const uint64_t uuid = registry.all_of<IDComponent>(entity)
                    ? static_cast<uint64_t>(registry.get<IDComponent>(entity).ID)
                    : static_cast<uint64_t>(static_cast<uint32_t>(entity));
                bool better = false;
                if (bestEntity == entt::null) better = true;
                else if (cam.Priority != bestPriority) better = (cam.Priority > bestPriority);
                else if (cam.Primary != bestPrimary) better = cam.Primary;
                else better = (uuid < bestUUID);
                if (better) {
                    bestEntity = entity;
                    bestPriority = cam.Priority;
                    bestPrimary = cam.Primary;
                    bestUUID = uuid;
                }
            }
            if (bestEntity != entt::null) {
                const auto& cam = cameraView.get<CameraComponent>(bestEntity);
                cam.ApplyToCamera(baseCam, options.FallbackAspectRatio);
                camWorldPosD = rawMotionResolver.ResolveWorldTranslationD(bestEntity);
                baseCam.SetWorldTransformD(rawMotionResolver.ResolveWorld(bestEntity), camWorldPosD);
                hasExtractedCam = true;
            }
        }

        glm::dvec3 viewOriginD(0.0);
        bool hasViewOrigin = false;
        if (options.ViewOriginOverrideD.has_value()) {
            viewOriginD = *options.ViewOriginOverrideD;
            hasViewOrigin = true;
        } else if (options.CameraRelativeMode != CameraRelativeOriginMode::Disabled) {
            const glm::dvec3 sceneOriginD = scene.GetWorldOriginFrame().OriginD;
            if (sceneOriginD != glm::dvec3(0.0)) {
                viewOriginD = sceneOriginD;
                hasViewOrigin = true;
            } else if (hasExtractedCam && options.CameraRelativeMode == CameraRelativeOriginMode::ExactCamera) {
                viewOriginD = camWorldPosD;
                hasViewOrigin = true;
            } else if (hasExtractedCam) {
                viewOriginD = LWCContract::SnapViewOriginToTile(camWorldPosD);
                hasViewOrigin = (viewOriginD != glm::dvec3(0.0));
            }
        }
        world.ViewOriginD = viewOriginD;
        world.HasViewOrigin = hasViewOrigin;
        if (options.PrevViewOriginOverrideD.has_value()) {
            world.PrevViewOriginD = *options.PrevViewOriginOverrideD;
            world.HasPrevViewOrigin = true;
        }
        if (hasExtractedCam) {
            const PerspectiveCamera relCam = (hasViewOrigin && viewOriginD != glm::dvec3(0.0))
                ? baseCam.MakeRelativeToOrigin(viewOriginD)
                : baseCam;
            world.Camera.Position = relCam.GetPosition();
            world.Camera.WorldPositionD = camWorldPosD;
            world.Camera.ViewMatrix = relCam.GetViewMatrix();
            world.Camera.ProjectionMatrix = relCam.GetProjectionMatrix();
            world.Camera.ViewProjectionMatrix = relCam.GetViewProjectionMatrix();
            world.Camera.NearClip = relCam.GetNearClip();
            world.Camera.FarClip = relCam.GetFarClip();
            world.Camera.FOV = relCam.GetFOV();
            world.Camera.AspectRatio = relCam.GetAspectRatio();
            cameraFrustumVPZO = relCam.GetViewProjectionMatrixZO();
            hasFrustumCullMatrix = true;
        }
        const PresentationMotionResolver motionResolver{
            &scene, &registry, presentationAlpha, viewOriginD, hasViewOrigin && viewOriginD != glm::dvec3(0.0)
        };

        // 2. Directional Light extraction
        auto dirLightView = registry.view<DirectionalLightComponent>();
        std::vector<RenderDirectionalLight> extractedDirs;
        for (auto entity : dirLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& dl = dirLightView.get<DirectionalLightComponent>(entity);
            RenderDirectionalLight rdl;
            rdl.Color = dl.Color;
            rdl.Intensity = dl.Intensity;
            rdl.AmbientIntensity = dl.AmbientIntensity;
            rdl.SolarAngularRadius = dl.GetSolarAngularRadiusRad();
            rdl.UseTemperature = dl.UseTemperature;
            rdl.TemperatureK = std::clamp(dl.TemperatureK, 1500.0f, 15000.0f);
            rdl.AtmosphereSunLight = dl.AtmosphereSunLight;
            rdl.AtmosphereSunIndex = std::clamp(dl.AtmosphereSunIndex, 0, 1);
            rdl.CastsShadows = dl.CastShadows;
            rdl.ShadowQuality = dl.ShadowQuality; rdl.ShadowBias = dl.ShadowBias;
            rdl.ShadowSlopeBias = dl.ShadowSlopeBias; rdl.ShadowNormalBias = dl.ShadowNormalBias;
            rdl.ShadowFilterRadius = dl.ShadowFilterRadius; rdl.MaxShadowDistance = dl.MaxShadowDistance;
            rdl.CascadeSplitLambda = dl.CascadeSplitLambda; rdl.Exposure = dl.Exposure;
            rdl.Gamma = dl.Gamma; rdl.ToneMappingMode = dl.ToneMappingMode;
            rdl.LightChannelMask = dl.LightChannelMask;
            rdl.CookieTexturePath = dl.CookieTexturePath;
            rdl.CookieScale = dl.CookieScale;

            if (dl.DirectionMode == SunDirectionMode::TransformRotation && registry.all_of<TransformComponent>(entity)) {
                glm::mat4 worldMat = motionResolver.ResolveWorld(entity);
                glm::vec3 rotDir = glm::mat3(worldMat) * glm::vec3(0.0f, 0.0f, 1.0f);
                const float lenSq = glm::dot(rotDir, rotDir);
                rdl.Direction = (lenSq > 1e-8f) ? (rotDir / std::sqrt(lenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);
            } else {
                rdl.Direction = dl.GetDirection();
            }
            extractedDirs.push_back(std::move(rdl));
        }
        if (!extractedDirs.empty()) {
            // Prefer AtmosphereSunIndex == 0 unless it is well below horizon while Moon (Index 1) is active above horizon.
            std::stable_sort(extractedDirs.begin(), extractedDirs.end(),
                [](const RenderDirectionalLight& a, const RenderDirectionalLight& b) {
                    const int keyA = a.AtmosphereSunLight ? a.AtmosphereSunIndex : 100;
                    const int keyB = b.AtmosphereSunLight ? b.AtmosphereSunIndex : 100;
                    return keyA < keyB;
                });
            size_t primaryIdx = 0u;
            const auto& first = extractedDirs[0];
            if (first.AtmosphereSunLight && first.AtmosphereSunIndex == 0 && first.Direction.y < -0.04f) {
                for (size_t i = 1u; i < extractedDirs.size(); ++i) {
                    if (extractedDirs[i].AtmosphereSunLight && extractedDirs[i].AtmosphereSunIndex == 1 &&
                        extractedDirs[i].Intensity > 0.0f && extractedDirs[i].Direction.y > first.Direction.y) {
                        primaryIdx = i;
                        break;
                    }
                }
            }
            world.DirectionalLight = extractedDirs[primaryIdx];
            for (size_t i = 0u; i < extractedDirs.size(); ++i) {
                if (i != primaryIdx) {
                    world.AdditionalDirectionalLights.push_back(extractedDirs[i]);
                }
            }
        }

        // 3. Point Lights extraction
        auto pointLightView = registry.view<TransformComponent, PointLightComponent>();
        for (auto entity : pointLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& pl = pointLightView.get<PointLightComponent>(entity);
            glm::mat4 worldMat = motionResolver.ResolveWorld(entity);
            RenderPointLight rpl;
            rpl.Shadows = pl.Shadows;
            rpl.EntityID = static_cast<uint32_t>(entity);
            rpl.Position = glm::vec3(worldMat[3]);
            rpl.Color = pl.Color;
            rpl.Intensity = pl.Intensity;
            rpl.Radius = pl.Radius;
            rpl.Falloff = pl.Falloff;
            rpl.LightChannelMask = pl.LightChannelMask;
            rpl.IESProfilePath = pl.IESProfilePath;
            world.PointLights.push_back(rpl);
        }

        // 4. Spot Lights extraction
        auto spotLightView = registry.view<TransformComponent, SpotLightComponent>();
        for (auto entity : spotLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& sl = spotLightView.get<SpotLightComponent>(entity);
            if (!sl.Enabled) continue;
            glm::mat4 worldMat = motionResolver.ResolveWorld(entity);
            RenderSpotLight rsl;
            rsl.Shadows = sl.Shadows;
            rsl.EntityID = static_cast<uint32_t>(entity);
            rsl.Position = glm::vec3(worldMat[3]);
            rsl.Direction = glm::normalize(glm::mat3(worldMat) * glm::vec3(0.0f, 0.0f, -1.0f));
            rsl.Color = sl.Color;
            rsl.Intensity = sl.Intensity;
            rsl.Range = sl.Range;
            rsl.InnerAngle = sl.InnerConeAngle;
            rsl.OuterAngle = sl.OuterConeAngle;
            rsl.LightChannelMask = sl.LightChannelMask;
            rsl.IESProfilePath = sl.IESProfilePath;
            rsl.CookieTexturePath = sl.CookieTexturePath;
            world.SpotLights.push_back(rsl);
        }

        // 4.1. Reflection Probes extraction
        auto probeView = registry.view<TransformComponent, ReflectionProbeComponent>();
        for (auto entity : probeView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& probe = probeView.get<ReflectionProbeComponent>(entity);
            if (!probe.Enabled) continue;
            glm::mat4 worldMat = motionResolver.ResolveWorld(entity);
            RenderReflectionProbe rprobe;
            rprobe.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                rprobe.StableUUID = registry.get<IDComponent>(entity).ID;
                world.EntityToStableUUID.Set(static_cast<uint32_t>(entity), rprobe.StableUUID);
            }
            rprobe.WorldTransform = worldMat;
            rprobe.Position = glm::vec3(worldMat[3]) + probe.BoxOffset;
            rprobe.BoxExtents = probe.BoxExtents;
            rprobe.BoxOffset = probe.BoxOffset;
            rprobe.Radius = probe.Radius;
            rprobe.Intensity = probe.Intensity;
            rprobe.Shape = static_cast<int>(probe.Shape);
            rprobe.ParallaxCorrected = probe.ParallaxCorrected;
            rprobe.CubemapPath = probe.CubemapPath;
            rprobe.DynamicCapture = probe.DynamicCapture;
            rprobe.CaptureResolution = probe.CaptureResolution;
            rprobe.CaptureShadows = probe.CaptureShadows;
            rprobe.CaptureNearPlane = probe.CaptureNearPlane;
            rprobe.CaptureFarPlane = probe.CaptureFarPlane;
            rprobe.CaptureMode = probe.CaptureMode;
            rprobe.StorageMode = probe.StorageMode;
            rprobe.BlendDistance = probe.BlendDistance;
            world.ReflectionProbes.push_back(rprobe);
        }

        // 4.1b. Planar Reflectors extraction (M15-U5-46)
        auto planarView = registry.view<TransformComponent, PlanarReflectionComponent>();
        for (auto entity : planarView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& pr = planarView.get<PlanarReflectionComponent>(entity);
            if (!pr.Enabled) continue;
            glm::mat4 worldMat = motionResolver.ResolveWorld(entity);
            auto safeNormalize = [](const glm::vec3& v, const glm::vec3& fallback) {
                const float lenSq = glm::dot(v, v);
                return (std::isfinite(lenSq) && lenSq > 1e-12f) ? (v * (1.0f / std::sqrt(lenSq))) : fallback;
            };
            const glm::mat3 basis(worldMat);
            const float basisDet = glm::determinant(basis);
            const glm::mat3 normalMat = (std::isfinite(basisDet) && std::abs(basisDet) > 1e-8f)
                ? glm::transpose(glm::inverse(basis))
                : basis;
            const glm::vec3 n = safeNormalize(normalMat * glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::vec3 rawT = basis * glm::vec3(1.0f, 0.0f, 0.0f);
            glm::vec3 orthoT = rawT - n * glm::dot(rawT, n);
            if (glm::dot(orthoT, orthoT) <= 1e-10f) {
                const glm::vec3 fallbackAxis = (std::abs(n.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f);
                orthoT = glm::cross(fallbackAxis, n);
            }
            const glm::vec3 t = safeNormalize(orthoT, glm::vec3(1.0f, 0.0f, 0.0f));
            const glm::vec3 b = safeNormalize(glm::cross(n, t), glm::vec3(0.0f, 0.0f, 1.0f));

            RenderPlanarReflector rpr;
            rpr.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                rpr.StableUUID = registry.get<IDComponent>(entity).ID;
                world.EntityToStableUUID.Set(static_cast<uint32_t>(entity), rpr.StableUUID);
            }
            rpr.Enabled = pr.Enabled;
            rpr.WorldTransform = worldMat;
            rpr.Position = glm::vec3(worldMat[3]);
            rpr.Normal = n;
            rpr.Tangent = t;
            rpr.Bitangent = b;
            rpr.HalfExtents = glm::vec2(
                std::isfinite(pr.HalfExtents.x) ? std::max(0.01f, pr.HalfExtents.x) : 5.0f,
                std::isfinite(pr.HalfExtents.y) ? std::max(0.01f, pr.HalfExtents.y) : 5.0f);
            rpr.ResolutionScale = std::isfinite(pr.ResolutionScale) ? std::clamp(pr.ResolutionScale, 0.25f, 1.0f) : 0.5f;
            rpr.ClipPlaneOffset = std::isfinite(pr.ClipPlaneOffset) ? pr.ClipPlaneOffset : 0.0f;
            rpr.EdgeFadeDistance = std::isfinite(pr.EdgeFadeDistance) ? std::max(0.0f, pr.EdgeFadeDistance) : 0.15f;
            rpr.MaxRoughness = std::isfinite(pr.MaxRoughness) ? std::clamp(pr.MaxRoughness, 0.02f, 1.0f) : 0.45f;
            rpr.Intensity = std::isfinite(pr.Intensity) ? std::clamp(pr.Intensity, 0.0f, 10.0f) : 1.0f;
            rpr.CaptureNearPlane = std::isfinite(pr.CaptureNearPlane) ? std::max(0.01f, pr.CaptureNearPlane) : 0.1f;
            rpr.CaptureFarPlane = std::isfinite(pr.CaptureFarPlane) ? std::max(rpr.CaptureNearPlane + 0.1f, pr.CaptureFarPlane) : 1000.0f;
            rpr.CaptureShadows = pr.CaptureShadows;
            rpr.CaptureSkybox = pr.CaptureSkybox;
            rpr.ClipToExtents = pr.ClipToExtents;
            rpr.CaptureMode = pr.CaptureMode;
            world.PlanarReflectors.push_back(rpr);
        }

        // 4.1c. Decal Volumes extraction (M24-A2.2)
        for (auto entity : registry.view<TransformComponent, DecalVolumeComponent>()) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            DecalVolumeComponent decal = registry.get<DecalVolumeComponent>(entity);
            if (!decal.Enabled) continue;
            if (isGameplayView && decal.EditorOnly) continue;
            SanitizeDecalVolumeComponent(decal);

            const glm::mat4 entityWorld = motionResolver.ResolveWorld(entity);
            const glm::mat4 scaledWorld = entityWorld * glm::scale(glm::mat4(1.0f), decal.BoxExtents);
            if (std::abs(glm::determinant(scaledWorld)) <= 1e-8f) continue;

            if (hasFrustumCullMatrix &&
                !FrustumIntersectsBounds(cameraFrustumVPZO, scaledWorld, glm::vec3(-0.5f), glm::vec3(0.5f))) {
                continue;
            }

            RenderDecalVolume rdecal;
            rdecal.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                rdecal.StableUUID = registry.get<IDComponent>(entity).ID;
                world.EntityToStableUUID.Set(rdecal.EntityID, rdecal.StableUUID);
            }
            rdecal.WorldTransform = scaledWorld;
            rdecal.WorldToLocal = glm::inverse(scaledWorld);
            rdecal.BoundsCenter = glm::vec3(scaledWorld[3]);
            const glm::vec3 halfX = glm::vec3(scaledWorld[0]) * 0.5f;
            const glm::vec3 halfY = glm::vec3(scaledWorld[1]) * 0.5f;
            const glm::vec3 halfZ = glm::vec3(scaledWorld[2]) * 0.5f;
            rdecal.BoundsRadius = glm::length(glm::abs(halfX) + glm::abs(halfY) + glm::abs(halfZ));
            rdecal.MaterialPath = decal.MaterialPath;
            rdecal.MaterialHandle = decal.MaterialHandle;
            rdecal.Priority = decal.Priority;
            rdecal.SortOrder = decal.SortOrder;
            rdecal.LayerMask = decal.LayerMask;
            rdecal.ChannelMask = decal.ChannelMask;
            rdecal.NormalBlendMode = decal.NormalBlendMode;
            rdecal.FadeDistance = decal.FadeDistance;
            rdecal.FadeRange = decal.FadeRange;
            rdecal.AngleFadeStart = decal.AngleFadeStart;
            rdecal.AngleFadeEnd = decal.AngleFadeEnd;
            rdecal.TintColor = decal.TintColor;
            rdecal.Opacity = decal.Opacity;
            rdecal.OverrideRoughness = decal.OverrideRoughness;
            rdecal.RoughnessOverride = decal.RoughnessOverride;
            rdecal.OverrideMetallic = decal.OverrideMetallic;
            rdecal.MetallicOverride = decal.MetallicOverride;
            rdecal.NormalStrength = decal.NormalStrength;
            rdecal.UVScale = decal.UVScale;
            rdecal.UVOffset = decal.UVOffset;
            rdecal.AffectStaticMeshes = decal.AffectStaticMeshes;
            rdecal.AffectSkeletalMeshes = decal.AffectSkeletalMeshes;
            rdecal.EditorOnly = decal.EditorOnly;
            rdecal.Selected = options.SelectedEntities &&
                              (options.SelectedEntities->find(rdecal.EntityID) != options.SelectedEntities->end());
            rdecal.DistanceToCamera = hasFrustumCullMatrix
                ? glm::distance(world.Camera.Position, rdecal.BoundsCenter)
                : glm::length(rdecal.BoundsCenter);
            world.Decals.push_back(std::move(rdecal));
        }
        std::sort(world.Decals.begin(), world.Decals.end(), [](const RenderDecalVolume& a, const RenderDecalVolume& b) {
            const int32_t orderA = GetEffectiveDecalSortOrder(a.Priority, a.SortOrder);
            const int32_t orderB = GetEffectiveDecalSortOrder(b.Priority, b.SortOrder);
            if (orderA != orderB) return orderA < orderB;
            if (a.StableUUID != b.StableUUID) return a.StableUUID < b.StableUUID;
            return a.EntityID < b.EntityID;
        });

        // 4.2. Rect Lights extraction
        auto rectLightView = registry.view<TransformComponent, RectLightComponent>();
        for (auto entity : rectLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& rl = rectLightView.get<RectLightComponent>(entity);
            if (!rl.Enabled) continue;
            glm::mat4 worldMat = motionResolver.ResolveWorld(entity);
            auto safeNormalize = [](const glm::vec3& v, const glm::vec3& fallback) {
                const float lenSq = glm::dot(v, v);
                return (std::isfinite(lenSq) && lenSq > 1e-12f) ? (v * (1.0f / std::sqrt(lenSq))) : fallback;
            };
            const glm::mat3 basis(worldMat);
            const glm::vec3 rawDir = basis * glm::vec3(0.0f, 0.0f, -1.0f);
            const glm::vec3 rawUp = basis * glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3 dir = safeNormalize(rawDir, glm::vec3(0.0f, 0.0f, -1.0f));
            const glm::vec3 fallbackUpAxis = (std::abs(dir.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
            const glm::vec3 orthoUp = safeNormalize(rawUp - dir * glm::dot(rawUp, dir),
                safeNormalize(glm::cross(fallbackUpAxis, dir), glm::vec3(0.0f, 1.0f, 0.0f)));

            RenderRectLight rrl;
            rrl.EntityID = static_cast<uint32_t>(entity);
            rrl.Position = glm::vec3(worldMat[3]);
            rrl.Direction = dir;
            rrl.Up = orthoUp;
            rrl.Color = rl.Color;
            rrl.Intensity = rl.Intensity;
            rrl.Width = rl.Width;
            rrl.Height = rl.Height;
            rrl.Range = rl.Range;
            rrl.TwoSided = rl.TwoSided;
            rrl.Shape = rl.Shape;
            rrl.ShadowPolicy = rl.ShadowPolicy;
            rrl.Shadows = rl.Shadows;
            rrl.LightChannelMask = rl.LightChannelMask;
            rrl.CookieTexturePath = rl.CookieTexturePath;
            world.RectLights.push_back(rrl);
        }

        // 4.3. Volumetric Fog extraction
        world.VolumetricFog = ExtractVolumetricFog(scene);

        // 4.4. DDGI Probe Grid extraction
        world.DDGIProbeGrid = ExtractDDGIProbeGridWithOrigin(scene, motionResolver.ApplyOrigin ? viewOriginD : glm::dvec3(0.0));

        // 5. Skybox extraction
        auto skyboxView = registry.view<SkyboxComponent>();
        for (auto entity : skyboxView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& sc = skyboxView.get<SkyboxComponent>(entity);
            world.Skybox.Authored = true;
            world.Skybox.EnvironmentLighting = sc.EnvironmentLighting;
            world.Skybox.SyncWithSun = sc.SyncWithSun;
            world.Skybox.CustomAzimuth = sc.CustomAzimuth;
            world.Skybox.CustomElevation = sc.CustomElevation;
            world.Skybox.Enabled = sc.Enabled;
            world.Skybox.HemisphereAmbient = sc.HemisphereAmbient;
            world.Skybox.Type = static_cast<int>(sc.Type);
            world.Skybox.HDRPath = sc.HDRPath;
            world.Skybox.Intensity = sc.Intensity;
            world.Skybox.Exposure = sc.Exposure;
            world.Skybox.EnvironmentRotation = sc.EnvironmentRotation;
            world.Skybox.SunSize = sc.SunSize; world.Skybox.SunGlow = sc.SunGlow; world.Skybox.Turbidity = sc.Turbidity;
            world.Skybox.ZenithColor = glm::vec4(sc.ZenithColor, 1.0f);
            world.Skybox.HorizonColor = glm::vec4(sc.HorizonColor, 1.0f);
            world.Skybox.GroundColor = glm::vec4(sc.GroundColor, 1.0f);
            world.Skybox.PhysicalSunAngularRadius = sc.PhysicalSunAngularRadius;
            world.Skybox.PlanetRadiusKm = sc.PlanetRadiusKm;
            world.Skybox.AtmosphereHeightKm = sc.AtmosphereHeightKm;
            world.Skybox.RayleighScattering = sc.RayleighScattering;
            world.Skybox.RayleighScaleHeightKm = sc.RayleighScaleHeightKm;
            world.Skybox.MieScattering = sc.MieScattering;
            world.Skybox.MieExtinction = sc.MieExtinction;
            world.Skybox.MieScaleHeightKm = sc.MieScaleHeightKm;
            world.Skybox.MieAnisotropy = sc.MieAnisotropy;
            world.Skybox.OzoneAbsorption = sc.OzoneAbsorption;
            world.Skybox.OzoneCenterKm = sc.OzoneCenterKm;
            world.Skybox.OzoneWidthKm = sc.OzoneWidthKm;
            world.Skybox.GroundAlbedo = sc.GroundAlbedo;
            world.Skybox.AerialPerspectiveDistanceKm = sc.AerialPerspectiveDistanceKm;
            world.Skybox.AerialPerspectiveIntensity = sc.AerialPerspectiveIntensity;
            world.Skybox.AtmosphericWeatherTurbidity = sc.AtmosphericWeatherTurbidity;
            const RenderDirectionalLight* skySun = nullptr;
            if (world.DirectionalLight && world.DirectionalLight->AtmosphereSunLight &&
                world.DirectionalLight->AtmosphereSunIndex == 0) {
                skySun = &*world.DirectionalLight;
            } else {
                for (const auto& extra : world.AdditionalDirectionalLights) {
                    if (extra.AtmosphereSunLight && extra.AtmosphereSunIndex == 0) {
                        skySun = &extra;
                        break;
                    }
                }
            }
            if (!skySun && world.DirectionalLight.has_value()) {
                skySun = &*world.DirectionalLight;
            }
            if (skySun != nullptr) {
                world.Skybox.SunDirection = glm::vec4(skySun->Direction, 0.0f);
                world.Skybox.SunColor = glm::vec4(skySun->Color * skySun->Intensity, 1.0f);
            } else world.Skybox.SunColor = glm::vec4(0);
            if(!sc.SyncWithSun) {
                const float azimuth=glm::radians(sc.CustomAzimuth), elevation=glm::radians(sc.CustomElevation);
                world.Skybox.SunDirection=glm::vec4(std::cos(elevation)*std::sin(azimuth),std::sin(elevation),std::cos(elevation)*std::cos(azimuth),0);
            }
            break;
        }

        // 5b. Volumetric Clouds extraction
        world.VolumetricClouds = RenderVolumetricClouds{};
        auto cloudView = registry.view<VolumetricCloudComponent>();
        for (auto entity : cloudView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& vc = cloudView.get<VolumetricCloudComponent>(entity);
            world.VolumetricClouds.Authored = true;
            world.VolumetricClouds.Enabled = vc.Enabled;
            world.VolumetricClouds.BottomAltitudeKm = vc.BottomAltitudeKm;
            world.VolumetricClouds.TopAltitudeKm = vc.TopAltitudeKm;
            world.VolumetricClouds.Coverage = vc.Coverage;
            world.VolumetricClouds.Density = vc.Density;
            world.VolumetricClouds.DetailErosion = vc.DetailErosion;
            world.VolumetricClouds.SilverLiningIntensity = vc.SilverLiningIntensity;
            world.VolumetricClouds.SilverLiningSpread = vc.SilverLiningSpread;
            world.VolumetricClouds.MultiScatterContribution = vc.MultiScatterContribution;
            world.VolumetricClouds.WindSpeedScale = vc.WindSpeedScale;
            world.VolumetricClouds.ShadowExtentMeters = vc.ShadowExtentMeters;
            world.VolumetricClouds.ShadowIntensity = vc.ShadowIntensity;
            world.VolumetricClouds.TemporalBlendFactor = vc.TemporalBlendFactor;
            world.VolumetricClouds.MaxRaymarchSteps = vc.MaxRaymarchSteps;
            world.VolumetricClouds.Albedo = vc.Albedo;
            break;
        }

        // 6. Mesh instances extraction
        std::shared_ptr<SceneExtractionMaterialCache> matCacheHolder;
        auto getMatCache = [&]() -> SceneExtractionMaterialCache* {
            if (!matCacheHolder) {
                matCacheHolder = AcquireSceneExtractionMaterialCache(scene);
            }
            return matCacheHolder.get();
        };
        auto meshView = registry.view<TransformComponent, MeshInstance3D>();
        const size_t meshHint = meshView.size_hint();
        world.Meshes.reserve(meshHint);
        world.EntityToStableUUID.Reserve(meshHint + world.ReflectionProbes.size() + world.PlanarReflectors.size() + world.Decals.size());

        struct SnapshotMeshKey {
            uintptr_t NativePtr = 0u;
            uintptr_t SourcePtr = 0u;
            std::string_view URI;
            bool operator==(const SnapshotMeshKey&) const noexcept = default;
        };
        struct SnapshotMeshKeyHasher {
            size_t operator()(const SnapshotMeshKey& k) const noexcept {
                size_t h = static_cast<size_t>(k.NativePtr);
                h ^= static_cast<size_t>(k.SourcePtr) * 0x517cc1b727220a95ull;
                h ^= std::hash<std::string_view>{}(k.URI) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                return h;
            }
        };
        TrackedArenaFlatMap<SnapshotMeshKey, uint32_t, SnapshotMeshKeyHasher> snapshotMeshTable(
            scratch, std::clamp<size_t>(meshHint, 16u, 512u));
        TrackedArenaFlatMap<MaterialHash128, uint32_t, MaterialHash128Hasher> snapshotMaterialTable(
            scratch, std::clamp<size_t>(meshHint, 16u, 512u));

        auto computePlainMaterialHash = [](const MeshInstance3D& mc) -> MaterialHash128 {
            MaterialHash128 h;
            auto mixVal = [&](const auto& v) {
                const auto* bytes = reinterpret_cast<const uint8_t*>(&v);
                for (size_t i = 0; i < sizeof(v); ++i) {
                    h.Lo ^= bytes[i];
                    h.Lo *= 1099511628211ull;
                    h.Hi ^= static_cast<uint64_t>(bytes[i]) + 0x517cc1b727220a95ull + (h.Hi << 6) + (h.Hi >> 2);
                }
            };
            mixVal(mc.Color1);
            mixVal(mc.Color2);
            mixVal(mc.TileScale);
            mixVal(mc.PatternMode);
            return h;
        };

        for (auto entity : meshView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            const auto& mc = meshView.get<MeshInstance3D>(entity);
            // An empty component has no geometry assignment. It must not abort
            // otherwise valid meshes; nonempty missing references still fail.
            if (mc.AssetPath.empty() && !mc.RHIMeshAsset && !mc.Source) continue;

            RenderMeshInstance rmi{};
            rmi.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                rmi.StableUUID = registry.get<IDComponent>(entity).ID;
            }
            world.EntityToStableUUID.Set(rmi.EntityID, rmi.StableUUID);

            const SnapshotMeshKey meshKey{
                reinterpret_cast<uintptr_t>(mc.RHIMeshAsset.get()),
                reinterpret_cast<uintptr_t>(mc.Source.get()),
                std::string_view(mc.AssetPath)
            };
            if (const uint32_t* mIt = snapshotMeshTable.Find(meshKey); mIt != nullptr) {
                rmi.MeshIndex = *mIt;
            } else {
                RenderMeshRecord meshRec{};
                meshRec.MeshURI = mc.AssetPath;
                meshRec.BuiltinId = ParseBuiltinMesh(mc.AssetPath);
                meshRec.NativeMesh = mc.RHIMeshAsset;
                if (meshRec.NativeMesh) meshRec.NativeView = meshRec.NativeMesh->CaptureView();
                meshRec.Source = mc.Source;
                const uint32_t newMeshIdx = world.AddMeshRecord(std::move(meshRec));
                snapshotMeshTable.Emplace(SnapshotMeshKey{
                    meshKey.NativePtr,
                    meshKey.SourcePtr,
                    std::string_view(world.MeshTable[newMeshIdx].MeshURI)
                }, newMeshIdx);
                rmi.MeshIndex = newMeshIdx;
            }

            motionResolver.ResolveMotion(entity, rmi.WorldTransform, rmi.PrevWorldTransform, rmi.HasMotionHistory);
            rmi.TransformEpoch = meshView.get<TransformComponent>(entity).TransformEpoch;
            rmi.Selected = options.SelectedEntities && (options.SelectedEntities->find(rmi.EntityID) != options.SelectedEntities->end());

            // Material properties (deduplicated once per unique material per snapshot)
            if (registry.all_of<MaterialComponent>(entity)) {
                const auto& srcMat = registry.get<MaterialComponent>(entity);
                const MaterialHash128 hash = ComputeEffectiveMaterialHash(srcMat, mc);
                if (const uint32_t* matIt = snapshotMaterialTable.Find(hash); matIt != nullptr) {
                    rmi.MaterialIndex = *matIt;
                } else {
                    auto* matCache = getMatCache();
                    auto& entry = matCache->Entities[rmi.EntityID];
                    if (!(entry.FromMaterialComponent && entry.Hash == hash &&
                          (entry.Data.UseMaterialGraph || entry.Data.MaterialAsset) && entry.Data.RHIMaterialAsset)) {
                        if (const auto sharedIt = matCache->SharedPool.find(hash); sharedIt != matCache->SharedPool.end()) {
                            entry.Data = sharedIt->second;
                        } else {
                            entry.Data = BuildMaterialSnapshotUncached(srcMat, mc);
                            if (matCache->SharedPool.size() < 4096) {
                                matCache->SharedPool.emplace(hash, entry.Data);
                            }
                        }
                        entry.FromMaterialComponent = true;
                        entry.Hash = hash;
                    }
                    const uint32_t newMatIdx = world.AddMaterialRecord(entry.Data);
                    snapshotMaterialTable.Emplace(hash, newMatIdx);
                    rmi.MaterialIndex = newMatIdx;
                }
            } else if (mc.RHIMaterialAsset) {
                const MaterialHash128 hash = ComputeMeshRHIMaterialHash(mc);
                if (const uint32_t* matIt = snapshotMaterialTable.Find(hash); matIt != nullptr) {
                    rmi.MaterialIndex = *matIt;
                } else {
                    auto* matCache = getMatCache();
                    auto& entry = matCache->Entities[rmi.EntityID];
                    if (!(!entry.FromMaterialComponent && entry.Hash == hash && entry.Data.RHIMaterialAsset)) {
                        RenderMaterialData data;
                        if (const auto sharedIt = matCache->SharedPool.find(hash); sharedIt != matCache->SharedPool.end()) {
                            data = sharedIt->second;
                        } else {
                            data.RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>(*mc.RHIMaterialAsset);
                            data.AlbedoColor = mc.Color1;
                            data.SecondaryColor = mc.Color2;
                            data.TileScale = glm::vec2(mc.TileScale);
                            data.PatternMode = mc.PatternMode;
                            if (matCache->SharedPool.size() < 4096) {
                                matCache->SharedPool.emplace(hash, data);
                            }
                        }
                        entry.FromMaterialComponent = false;
                        entry.Hash = hash;
                        entry.Data = std::move(data);
                    }
                    const uint32_t newMatIdx = world.AddMaterialRecord(entry.Data);
                    snapshotMaterialTable.Emplace(hash, newMatIdx);
                    rmi.MaterialIndex = newMatIdx;
                }
            } else {
                const MaterialHash128 hash = computePlainMaterialHash(mc);
                if (const uint32_t* matIt = snapshotMaterialTable.Find(hash); matIt != nullptr) {
                    rmi.MaterialIndex = *matIt;
                } else {
                    RenderMaterialRecord data;
                    data.AlbedoColor = mc.Color1;
                    data.SecondaryColor = mc.Color2;
                    data.TileScale = glm::vec2(mc.TileScale);
                    data.PatternMode = mc.PatternMode;
                    const uint32_t newMatIdx = world.AddMaterialRecord(std::move(data));
                    snapshotMaterialTable.Emplace(hash, newMatIdx);
                    rmi.MaterialIndex = newMatIdx;
                }
            }

            const uint32_t entityLayerBit = 1u << (GetEntityLayerIndex(registry, entity) & 31u);
            rmi.DecalReceiverMask = mc.ReceiveDecals ? (mc.DecalReceiverMask & entityLayerBit) : 0u;
            rmi.LightChannelMask = mc.LightChannelMask;
            rmi.MaxWPOExtent = std::max(0.0f, mc.MaxWPOExtent);
            world.Meshes.push_back(rmi);
        }

        ExtractProceduralAndFoliage(scene, options, isGameplayView, hasFrustumCullMatrix, cameraFrustumVPZO, motionResolver, world);
        ExtractSkeletalAndVFX(scene, options, isGameplayView, presentationAlpha, motionResolver, world);

        // Pack deterministic Wind environment & top-16 spatial zones into RenderWorld::Wind.
        {
            const WindField& windField = scene.GetWindField();
            const GlobalWindComponent effGlobal = windField.GetEffectiveGlobalWind();
            world.Wind = {};
            world.Wind.GlobalDirAndSpeed = glm::vec4(effGlobal.Direction, effGlobal.BaseSpeed);
            world.Wind.GlobalGustAndTurb = glm::vec4(
                effGlobal.GustStrength,
                effGlobal.GustFrequency,
                effGlobal.TurbulenceStrength,
                effGlobal.TurbulenceFrequency);
            world.Wind.Enabled = effGlobal.Enabled ? 1u : 0u;
            world.Wind.WindSimTime = static_cast<float>(scene.GetInterpolatedWindSimTimeSeconds());

            const auto& allZones = windField.GetSortedZones();
            if (!allZones.empty()) {
                struct RankedWindZone {
                    size_t Index = 0;
                    int32_t Priority = 0;
                    float DistSqToCamera = 0.0f;
                    uint64_t UUID = 0;
                };
                const size_t zoneCount = allZones.size();
                RankedWindZone* ranked = scratch.AllocateArray<RankedWindZone>(zoneCount);
                for (size_t i = 0; i < zoneCount; ++i) {
                    const auto& z = allZones[i];
                    const glm::vec3 relPos = glm::vec3(glm::dvec3(z.WorldPos) - viewOriginD);
                    const glm::vec3 diff = relPos - world.Camera.Position;
                    ranked[i] = RankedWindZone{
                        i,
                        z.Priority,
                        glm::dot(diff, diff),
                        z.EntityUUID
                    };
                }
                const size_t keepCount = std::min<size_t>(zoneCount, kMaxRenderWindZones);
                if (zoneCount > keepCount) {
                    std::nth_element(ranked, ranked + keepCount, ranked + zoneCount,
                        [](const RankedWindZone& a, const RankedWindZone& b) {
                            if (a.Priority != b.Priority) return a.Priority > b.Priority;
                            if (a.DistSqToCamera != b.DistSqToCamera) return a.DistSqToCamera < b.DistSqToCamera;
                            return a.UUID < b.UUID;
                        });
                }
                // Re-sort the retained zones in ascending Priority (+ UUID tie-break) so GPU evaluation order matches CPU.
                std::sort(ranked, ranked + keepCount, [](const RankedWindZone& a, const RankedWindZone& b) {
                    if (a.Priority != b.Priority) return a.Priority < b.Priority;
                    return a.UUID < b.UUID;
                });

                world.Wind.ZoneCount = static_cast<uint32_t>(keepCount);
                for (size_t i = 0; i < keepCount; ++i) {
                    const WindZoneSnapshot& src = allZones[ranked[i].Index];
                    RenderWindZoneGPU& dst = world.Wind.Zones[i];
                    dst.WorldPosAndRadius = glm::vec4(glm::vec3(glm::dvec3(src.WorldPos) - viewOriginD), src.Radius);
                    dst.WorldDirAndStrength = glm::vec4(src.WorldDir, src.Strength);
                    dst.HalfExtentsAndTurb = glm::vec4(src.HalfExtents, src.Turbulence);
                    dst.GustFrequency = src.GustFrequency;
                    dst.GustAmplitude = src.GustAmplitude;
                    dst.PackedFlags =
                        (src.Shape & 0x3u) |
                        ((src.Mode & 0x3u) << 2u) |
                        ((src.Falloff & 0x3u) << 4u);
                    dst.AffectLayerMask = src.AffectLayerMask;
                }
            }
        }

        world.SceneRevision = scene.GetEffectiveTransformRevision();
        world.ViewSceneRevision = scene.GetSceneGeneration();
        world.SceneInstanceID = scene.GetInstanceId();
        const auto sceneLifetime = scene.GetLifetime();
        world.SceneLifetimeEpoch = sceneLifetime ? sceneLifetime->Epoch.load(std::memory_order_relaxed) : 0;
        ExtractDebugOverlayLines(scene, options, world);
        world.EntityToStableUUID.Finalize();
        if (auto* matCache = matCacheHolder.get()) {
            if (matCache->Entities.size() > world.Meshes.size() * 2 + 64) {
                std::erase_if(matCache->Entities, [&](const auto& kv) {
                    return !world.EntityToStableUUID.Contains(kv.first);
                });
                if (matCache->SharedPool.size() > 4096) matCache->SharedPool.clear();
            }
        }
        world.TotalEntities = registry.storage<entt::entity>() ? static_cast<uint32_t>(registry.storage<entt::entity>()->size()) : 0;
    }

    bool RenderWorldNeedsResourceResolution(const RenderWorld& world, bool forNativeRHI) {
        if (!world.ErrorMessage.empty()) return true;
        for (const auto& mesh : world.MeshTable) {
            if (forNativeRHI) {
                if (!mesh.NativeMesh || !mesh.NativeMesh->IsValid() || !mesh.NativeView || !mesh.NativeView->IsValid()) {
                    if (!mesh.MeshURI.empty() || mesh.BuiltinId || mesh.Source) return true;
                }
            }
        }
        for (const auto& skin : world.Skins) {
            if (forNativeRHI && skin.SourceSkinnedMesh) {
                const auto sourceMesh = std::static_pointer_cast<const SkeletalMesh>(skin.SourceSkinnedMesh);
                if (!skin.NativeMesh || !skin.NativeMesh->IsValid() || !skin.NativeView || !skin.NativeView->IsValid()) {
                    return true;
                }
                if (!skin.LockSelectedLOD && sourceMesh && sourceMesh->GetLODCount() > 1u &&
                    skin.LODEntries.size() != sourceMesh->GetLODCount()) {
                    return true;
                }
                for (const auto& mat : skin.SubmeshMaterials) {
                    if (!mat.MaterialPath.empty() && !mat.RHIMaterialAsset) {
                        return true;
                    }
                }
            }
        }
        for (const auto& batch : world.VFX.Batches) {
            if (batch.ParticleCount == 0) continue;
            if (!batch.MaterialResolved) return true;
        }
        return false;
    }

    void ExtractRenderWorldInto(Scene& scene, RenderWorld& outWorld, const SceneExtractionOptions& options) {
        if (!scene.CanMutate()) { outWorld.ResetForReuse(); outWorld.ErrorMessage = "Extraction requires the scene owner boundary"; return; }
        if (options.UpdateTransforms) scene.UpdateWorldTransforms();
        ExtractInternalInto(scene, outWorld, options);
    }

    void ExtractRenderWorldInto(const Scene& scene, RenderWorld& outWorld, const SceneExtractionOptions& options) {
        ExtractInternalInto(scene, outWorld, options);
    }

    RenderWorld ExtractRenderWorld(Scene& scene, const SceneExtractionOptions& options) {
        RenderWorld world;
        ExtractRenderWorldInto(scene, world, options);
        return world;
    }

    RenderWorld ExtractRenderWorld(const Scene& scene, const SceneExtractionOptions& options) {
        RenderWorld world;
        ExtractRenderWorldInto(scene, world, options);
        return world;
    }

}
