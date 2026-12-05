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
#include <Kite/MemoryTelemetry.hpp>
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

    namespace Detail::SceneExtract {
        bool PassesCullingMask(const entt::registry& registry, entt::entity entity, uint32_t cullingMask) {
        if (cullingMask == 0xFFFFFFFFu) return true;
        const uint8_t layer = GetEntityLayerIndex(registry, entity);
        return (cullingMask & (1u << (layer & 31u))) != 0u;
    }
    }

    static RenderWorld ExtractInternal(const Scene& scene, const SceneExtractionOptions& options) {
        RenderWorld world;
        if (!scene.CanMutate()) { world.ErrorMessage = "Extraction requires the scene owner boundary"; return world; }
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

        auto hasInterpolatedRigAncestor = [&](entt::entity e) -> bool {
            entt::entity cur = e;
            for (int depth = 0; depth < 64 && registry.valid(cur); ++depth) {
                const auto* hc = registry.try_get<HierarchyComponent>(cur);
                if (!hc || hc->Parent == entt::null || !registry.valid(hc->Parent)) break;
                cur = hc->Parent;
                if (const auto* bsc = registry.try_get<BoneSocketComponent>(cur); bsc && bsc->Enabled) return true;
                if (const auto* ac = registry.try_get<AnimatorComponent>(cur); ac && ac->AnimatorInstance) return true;
            }
            return false;
        };
        auto resolvePresentationEntityWorldImpl = [&](auto& self, entt::entity e, int depth) -> glm::mat4 {
            if (!registry.valid(e) || depth > 64) return scene.GetWorldTransform(e);
            if (const auto* bsc = registry.try_get<BoneSocketComponent>(e); bsc && bsc->Enabled) {
                glm::mat4 socketWorld(1.0f);
                if (SceneAnimationSystem::ResolvePresentationSocketTransform(scene, e, presentationAlpha, socketWorld)) {
                    return socketWorld;
                }
            }
            if (const auto* ac = registry.try_get<AnimatorComponent>(e); ac && ac->AnimatorInstance) {
                if (const auto* cached = SceneAnimationSystem::GetOrSamplePresentationPose(scene, e, presentationAlpha)) {
                    return cached->WorldTransform;
                }
            }
            if (!hasInterpolatedRigAncestor(e)) {
                glm::mat4 sampledWorld(1.0f);
                if (scene.SamplePresentationWorldTransform(e, presentationAlpha, sampledWorld)) {
                    return sampledWorld;
                }
            }
            if (const auto* hc = registry.try_get<HierarchyComponent>(e);
                hc && hc->Parent != entt::null && registry.valid(hc->Parent) && registry.all_of<TransformComponent>(e)) {
                const glm::mat4 parentWorld = self(self, hc->Parent, depth + 1);
                return InheritedParentTransform(parentWorld, *hc) * registry.get<TransformComponent>(e).GetTransform();
            }
            return scene.GetWorldTransform(e);
        };
        auto resolvePresentationEntityWorld = [&](entt::entity e) -> glm::mat4 {
            return resolvePresentationEntityWorldImpl(resolvePresentationEntityWorldImpl, e, 0);
        };
        auto resolvePresentationEntityMotionImpl = [&](auto& self, entt::entity e, int depth,
                                                       glm::mat4& outCurr, glm::mat4& outPrev, bool& outHasPrev) -> void {
            if (!registry.valid(e) || depth > 64) {
                outCurr = scene.GetWorldTransform(e);
                outPrev = outCurr;
                outHasPrev = false;
                return;
            }
            if (const auto* bsc = registry.try_get<BoneSocketComponent>(e); bsc && bsc->Enabled) {
                glm::mat4 socketWorld(1.0f);
                if (SceneAnimationSystem::ResolvePresentationSocketTransform(scene, e, presentationAlpha, socketWorld)) {
                    outCurr = socketWorld;
                    outPrev = socketWorld;
                    outHasPrev = false;
                    return;
                }
            }
            if (const auto* ac = registry.try_get<AnimatorComponent>(e); ac && ac->AnimatorInstance) {
                if (const auto* cached = SceneAnimationSystem::GetOrSamplePresentationPose(scene, e, presentationAlpha)) {
                    outCurr = cached->WorldTransform;
                    outPrev = cached->PrevWorldTransform;
                    outHasPrev = true;
                    return;
                }
            }
            if (!hasInterpolatedRigAncestor(e)) {
                glm::mat4 sampledCurr(1.0f);
                glm::mat4 sampledPrev(1.0f);
                bool hasPair = false;
                if (scene.SamplePresentationWorldTransform(e, presentationAlpha, sampledCurr, &sampledPrev, &hasPair)) {
                    outCurr = sampledCurr;
                    outPrev = hasPair ? sampledPrev : sampledCurr;
                    outHasPrev = hasPair;
                    return;
                }
            }
            if (const auto* hc = registry.try_get<HierarchyComponent>(e);
                hc && hc->Parent != entt::null && registry.valid(hc->Parent) && registry.all_of<TransformComponent>(e)) {
                glm::mat4 parentCurr(1.0f), parentPrev(1.0f);
                bool parentHasPrev = false;
                self(self, hc->Parent, depth + 1, parentCurr, parentPrev, parentHasPrev);
                const glm::mat4 localMat = registry.get<TransformComponent>(e).GetTransform();
                outCurr = InheritedParentTransform(parentCurr, *hc) * localMat;
                outPrev = InheritedParentTransform(parentPrev, *hc) * localMat;
                outHasPrev = parentHasPrev;
                return;
            }
            outCurr = scene.GetWorldTransform(e);
            outPrev = outCurr;
            outHasPrev = false;
        };
        auto resolvePresentationEntityMotion = [&](entt::entity e, glm::mat4& outCurr, glm::mat4& outPrev, bool& outHasPrev) {
            resolvePresentationEntityMotionImpl(resolvePresentationEntityMotionImpl, e, 0, outCurr, outPrev, outHasPrev);
        };

        // 1. Camera extraction
        bool hasFrustumCullMatrix = false;
        glm::mat4 cameraFrustumVPZO(1.0f);
        if (options.CameraOverride) {
            world.Camera.Position = options.CameraOverride->GetPosition();
            world.Camera.ViewMatrix = options.CameraOverride->GetViewMatrix();
            world.Camera.ProjectionMatrix = options.CameraOverride->GetProjectionMatrix();
            world.Camera.ViewProjectionMatrix = options.CameraOverride->GetViewProjectionMatrix();
            world.Camera.NearClip = options.CameraOverride->GetNearClip();
            world.Camera.FarClip = options.CameraOverride->GetFarClip();
            world.Camera.FOV = options.CameraOverride->GetFOV();
            world.Camera.AspectRatio = options.CameraOverride->GetAspectRatio();
            cameraFrustumVPZO = options.CameraOverride->GetViewProjectionMatrixZO();
            hasFrustumCullMatrix = true;
        } else {
            // Find highest-priority active scene camera (tie-break Primary, then lowest UUID)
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
                if (bestEntity == entt::null) {
                    better = true;
                } else if (cam.Priority != bestPriority) {
                    better = (cam.Priority > bestPriority);
                } else if (cam.Primary != bestPrimary) {
                    better = cam.Primary;
                } else {
                    better = (uuid < bestUUID);
                }
                if (better) {
                    bestEntity = entity;
                    bestPriority = cam.Priority;
                    bestPrimary = cam.Primary;
                    bestUUID = uuid;
                }
            }
            if (bestEntity != entt::null) {
                const auto& cam = cameraView.get<CameraComponent>(bestEntity);
                PerspectiveCamera extractedCam;
                cam.ApplyToCamera(extractedCam, options.FallbackAspectRatio);
                extractedCam.SetWorldTransform(resolvePresentationEntityWorld(bestEntity));
                world.Camera.Position = extractedCam.GetPosition();
                world.Camera.ViewMatrix = extractedCam.GetViewMatrix();
                world.Camera.ProjectionMatrix = extractedCam.GetProjectionMatrix();
                world.Camera.ViewProjectionMatrix = extractedCam.GetViewProjectionMatrix();
                world.Camera.NearClip = extractedCam.GetNearClip();
                world.Camera.FarClip = extractedCam.GetFarClip();
                world.Camera.FOV = extractedCam.GetFOV();
                world.Camera.AspectRatio = extractedCam.GetAspectRatio();
                cameraFrustumVPZO = extractedCam.GetViewProjectionMatrixZO();
                hasFrustumCullMatrix = true;
            }
        }

        // 2. Directional Light extraction
        auto dirLightView = registry.view<DirectionalLightComponent>();
        bool primaryDirFound = false;
        for (auto entity : dirLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& dl = dirLightView.get<DirectionalLightComponent>(entity);
            RenderDirectionalLight rdl;
            rdl.Color = dl.Color;
            rdl.Intensity = dl.Intensity;
            rdl.AmbientIntensity = dl.AmbientIntensity;
            rdl.CastsShadows = dl.CastShadows;
            rdl.ShadowQuality = dl.ShadowQuality; rdl.ShadowBias = dl.ShadowBias;
            rdl.ShadowSlopeBias = dl.ShadowSlopeBias; rdl.ShadowNormalBias = dl.ShadowNormalBias;
            rdl.ShadowFilterRadius = dl.ShadowFilterRadius; rdl.MaxShadowDistance = dl.MaxShadowDistance;
            rdl.CascadeSplitLambda = dl.CascadeSplitLambda; rdl.Exposure = dl.Exposure;
            rdl.Gamma = dl.Gamma; rdl.ToneMappingMode = dl.ToneMappingMode;

            if (registry.all_of<TransformComponent>(entity)) {
                glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
                rdl.Direction = glm::normalize(glm::mat3(worldMat) * dl.GetDirection());
            } else {
                rdl.Direction = dl.GetDirection();
            }

            if (!primaryDirFound) {
                world.DirectionalLight = rdl;
                primaryDirFound = true;
            } else {
                world.AdditionalDirectionalLights.push_back(rdl);
            }
        }

        // 3. Point Lights extraction
        auto pointLightView = registry.view<TransformComponent, PointLightComponent>();
        for (auto entity : pointLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& pl = pointLightView.get<PointLightComponent>(entity);
            glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
            RenderPointLight rpl;
            rpl.Shadows = pl.Shadows;
            rpl.EntityID = static_cast<uint32_t>(entity);
            rpl.Position = glm::vec3(worldMat[3]);
            rpl.Color = pl.Color;
            rpl.Intensity = pl.Intensity;
            rpl.Radius = pl.Radius;
            rpl.Falloff = pl.Falloff;
            world.PointLights.push_back(rpl);
        }

        // 4. Spot Lights extraction
        auto spotLightView = registry.view<TransformComponent, SpotLightComponent>();
        for (auto entity : spotLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& sl = spotLightView.get<SpotLightComponent>(entity);
            if (!sl.Enabled) continue;
            glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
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
            world.SpotLights.push_back(rsl);
        }

        // 4.1. Reflection Probes extraction
        auto probeView = registry.view<TransformComponent, ReflectionProbeComponent>();
        for (auto entity : probeView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& probe = probeView.get<ReflectionProbeComponent>(entity);
            if (!probe.Enabled) continue;
            glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
            RenderReflectionProbe rprobe;
            rprobe.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                rprobe.StableUUID = registry.get<IDComponent>(entity).ID;
                world.EntityToStableUUID[static_cast<uint32_t>(entity)] = rprobe.StableUUID;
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
            glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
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
                world.EntityToStableUUID[static_cast<uint32_t>(entity)] = rpr.StableUUID;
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

            const glm::mat4 entityWorld = resolvePresentationEntityWorld(entity);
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
                world.EntityToStableUUID[rdecal.EntityID] = rdecal.StableUUID;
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
            glm::mat4 worldMat = resolvePresentationEntityWorld(entity);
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
            world.RectLights.push_back(rrl);
        }

        // 4.3. Volumetric Fog extraction
        world.VolumetricFog = ExtractVolumetricFog(scene);

        // 4.4. DDGI Probe Grid extraction
        world.DDGIProbeGrid = ExtractDDGIProbeGrid(scene);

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
            if (world.DirectionalLight.has_value()) {
                world.Skybox.SunDirection = glm::vec4(world.DirectionalLight->Direction, 0.0f);
                world.Skybox.SunColor=glm::vec4(world.DirectionalLight->Color*world.DirectionalLight->Intensity,1);
            } else world.Skybox.SunColor=glm::vec4(0);
            if(!sc.SyncWithSun) {
                const float azimuth=glm::radians(sc.CustomAzimuth), elevation=glm::radians(sc.CustomElevation);
                world.Skybox.SunDirection=glm::vec4(std::cos(elevation)*std::sin(azimuth),std::sin(elevation),std::cos(elevation)*std::cos(azimuth),0);
            }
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
        for (auto entity : meshView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            const auto& mc = meshView.get<MeshInstance3D>(entity);
            // An empty component has no geometry assignment. It must not abort
            // otherwise valid meshes; nonempty missing references still fail.
            if(mc.AssetPath.empty()&&!mc.RHIMeshAsset&&!mc.Source)continue;
            RenderMeshInstance rmi;
            rmi.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                rmi.StableUUID = registry.get<IDComponent>(entity).ID;
            }
            world.EntityToStableUUID[rmi.EntityID] = rmi.StableUUID;

            if (registry.all_of<TagComponent>(entity)) {
                rmi.Tag = registry.get<TagComponent>(entity).Tag;
            }

            rmi.MeshURI = mc.AssetPath;
            rmi.BuiltinId = ParseBuiltinMesh(mc.AssetPath);
            rmi.NativeMesh = mc.RHIMeshAsset;
            if(rmi.NativeMesh)rmi.NativeView=rmi.NativeMesh->CaptureView();
            rmi.Source = mc.Source;
            resolvePresentationEntityMotion(entity, rmi.WorldTransform, rmi.PrevWorldTransform, rmi.HasMotionHistory);
            rmi.Selected = options.SelectedEntities && (options.SelectedEntities->find(rmi.EntityID) != options.SelectedEntities->end());

            // Material properties (cached as immutable shared handles per content fingerprint)
            auto* matCache = getMatCache();

            if (registry.all_of<MaterialComponent>(entity)) {
                const auto& srcMat = registry.get<MaterialComponent>(entity);
                const MaterialHash128 hash = ComputeEffectiveMaterialHash(srcMat, mc);
                auto& entry = matCache->Entities[rmi.EntityID];
                if (entry.FromMaterialComponent && entry.Hash == hash &&
                    (entry.Data.UseMaterialGraph || entry.Data.MaterialAsset) && entry.Data.RHIMaterialAsset) {
                    rmi.Material = entry.Data;
                } else {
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
                    rmi.Material = entry.Data;
                }
            } else {
                if (mc.RHIMaterialAsset) {
                    const MaterialHash128 hash = ComputeMeshRHIMaterialHash(mc);
                    auto& entry = matCache->Entities[rmi.EntityID];
                    if (!entry.FromMaterialComponent && entry.Hash == hash && entry.Data.RHIMaterialAsset) {
                        rmi.Material = entry.Data;
                    } else {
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
                        entry.Data = data;
                        rmi.Material = entry.Data;
                    }
                } else {
                    rmi.Material.AlbedoColor = mc.Color1;
                    rmi.Material.SecondaryColor = mc.Color2;
                    rmi.Material.TileScale = glm::vec2(mc.TileScale);
                    rmi.Material.PatternMode = mc.PatternMode;
                }
            }

            const uint32_t entityLayerBit = 1u << (GetEntityLayerIndex(registry, entity) & 31u);
            rmi.DecalReceiverMask = mc.ReceiveDecals ? (mc.DecalReceiverMask & entityLayerBit) : 0u;
            rmi.MaxWPOExtent = std::max(0.0f, mc.MaxWPOExtent);
            world.Meshes.push_back(std::move(rmi));
        }

        ExtractProceduralAndFoliage(scene, options, isGameplayView, hasFrustumCullMatrix, cameraFrustumVPZO, resolvePresentationEntityMotion, world);
        ExtractSkeletalAndVFX(scene, options, isGameplayView, presentationAlpha, resolvePresentationEntityWorld, world);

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
                std::vector<RankedWindZone> ranked;
                ranked.reserve(allZones.size());
                for (size_t i = 0; i < allZones.size(); ++i) {
                    const auto& z = allZones[i];
                    const glm::vec3 diff = z.WorldPos - world.Camera.Position;
                    ranked.push_back(RankedWindZone{
                        i,
                        z.Priority,
                        glm::dot(diff, diff),
                        z.EntityUUID
                    });
                }
                const size_t keepCount = std::min<size_t>(ranked.size(), kMaxRenderWindZones);
                if (ranked.size() > keepCount) {
                    std::nth_element(ranked.begin(), ranked.begin() + keepCount, ranked.end(),
                        [](const RankedWindZone& a, const RankedWindZone& b) {
                            if (a.Priority != b.Priority) return a.Priority > b.Priority;
                            if (a.DistSqToCamera != b.DistSqToCamera) return a.DistSqToCamera < b.DistSqToCamera;
                            return a.UUID < b.UUID;
                        });
                    ranked.resize(keepCount);
                }
                // Re-sort the retained zones in ascending Priority (+ UUID tie-break) so GPU evaluation order matches CPU.
                std::sort(ranked.begin(), ranked.end(), [](const RankedWindZone& a, const RankedWindZone& b) {
                    if (a.Priority != b.Priority) return a.Priority < b.Priority;
                    return a.UUID < b.UUID;
                });

                world.Wind.ZoneCount = static_cast<uint32_t>(ranked.size());
                for (size_t i = 0; i < ranked.size(); ++i) {
                    const WindZoneSnapshot& src = allZones[ranked[i].Index];
                    RenderWindZoneGPU& dst = world.Wind.Zones[i];
                    dst.WorldPosAndRadius = glm::vec4(src.WorldPos, src.Radius);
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
        for (const auto& line : scene.ExtractExtensionDebug()) {
            if (!options.DebugDraw.IsChannelEnabled(line.Channel)) {
                continue;
            }
            world.DebugLines.push_back({
                line.CodeLease,
                {line.From[0], line.From[1], line.From[2]},
                {line.To[0], line.To[1], line.To[2]},
                {line.Color[0], line.Color[1], line.Color[2], line.Color[3]},
                line.DepthTest && options.DebugDraw.DepthTestEnabled});
        }
        if (options.DebugDraw.Enabled) {
            const bool baseDepthTest = options.DebugDraw.DepthTestEnabled;
            auto pushLine = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec4& color, bool depthTest) {
                world.DebugLines.push_back({ {}, a, b, color, depthTest && baseDepthTest });
            };
            auto emitWireBox = [&](const glm::vec3& bmin, const glm::vec3& bmax, const glm::vec4& color, bool depthTest) {
                const glm::vec3 c[8] = {
                    { bmin.x, bmin.y, bmin.z }, { bmax.x, bmin.y, bmin.z },
                    { bmax.x, bmax.y, bmin.z }, { bmin.x, bmax.y, bmin.z },
                    { bmin.x, bmin.y, bmax.z }, { bmax.x, bmin.y, bmax.z },
                    { bmax.x, bmax.y, bmax.z }, { bmin.x, bmax.y, bmax.z }
                };
                pushLine(c[0], c[1], color, depthTest); pushLine(c[1], c[2], color, depthTest);
                pushLine(c[2], c[3], color, depthTest); pushLine(c[3], c[0], color, depthTest);
                pushLine(c[4], c[5], color, depthTest); pushLine(c[5], c[6], color, depthTest);
                pushLine(c[6], c[7], color, depthTest); pushLine(c[7], c[4], color, depthTest);
                pushLine(c[0], c[4], color, depthTest); pushLine(c[1], c[5], color, depthTest);
                pushLine(c[2], c[6], color, depthTest); pushLine(c[3], c[7], color, depthTest);
            };
            auto emitWireCircle = [&](const glm::vec3& center, float radius, const glm::vec3& normal,
                                      const glm::vec4& color, int segments, bool depthTest) {
                if (radius <= 1e-4f || segments < 3) return;
                const glm::vec3 n = glm::normalize(normal);
                const glm::vec3 upRef = (std::abs(n.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                const glm::vec3 t = glm::normalize(glm::cross(n, upRef));
                const glm::vec3 b = glm::normalize(glm::cross(n, t));
                const float step = 6.283185307f / static_cast<float>(segments);
                glm::vec3 prev = center + t * radius;
                for (int s = 1; s <= segments; ++s) {
                    const float ang = static_cast<float>(s) * step;
                    const glm::vec3 cur = center + (t * std::cos(ang) + b * std::sin(ang)) * radius;
                    pushLine(prev, cur, color, depthTest);
                    prev = cur;
                }
            };

            if (options.DebugDraw.ShowEntityBounds) {
                for (const auto& mesh : world.Meshes) {
                    const auto bounds = scene.ComputeEntityWorldBounds(static_cast<entt::entity>(mesh.EntityID));
                    if (glm::any(glm::greaterThan(bounds.Max, bounds.Min))) {
                        const glm::vec4 col = mesh.Selected
                            ? glm::vec4(1.0f, 0.9f, 0.15f, 1.0f)
                            : glm::vec4(0.15f, 0.85f, 1.0f, 0.85f);
                        emitWireBox(bounds.Min, bounds.Max, col, !mesh.Selected);
                    }
                }
                for (const auto& skin : world.Skins) {
                    if (skin.HasValidBounds && glm::any(glm::greaterThan(skin.WorldBoundsMax, skin.WorldBoundsMin))) {
                        const glm::vec4 col = skin.Selected
                            ? glm::vec4(1.0f, 0.9f, 0.15f, 1.0f)
                            : glm::vec4(0.25f, 1.0f, 0.6f, 0.85f);
                        emitWireBox(skin.WorldBoundsMin, skin.WorldBoundsMax, col, !skin.Selected);
                    }
                }
            }

            if (options.DebugDraw.ShowLightVolumes) {
                const glm::vec4 pointCol(1.0f, 0.80f, 0.25f, 0.90f);
                for (const auto& pl : world.PointLights) {
                    emitWireCircle(pl.Position, pl.Radius, {1.0f, 0.0f, 0.0f}, pointCol, 16, true);
                    emitWireCircle(pl.Position, pl.Radius, {0.0f, 1.0f, 0.0f}, pointCol, 16, true);
                    emitWireCircle(pl.Position, pl.Radius, {0.0f, 0.0f, 1.0f}, pointCol, 16, true);
                }
                const glm::vec4 spotCol(1.0f, 0.55f, 0.15f, 0.90f);
                for (const auto& sl : world.SpotLights) {
                    const glm::vec3 dir = (glm::length(sl.Direction) > 1e-4f)
                        ? glm::normalize(sl.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
                    const glm::vec3 endCenter = sl.Position + dir * sl.Range;
                    const float baseRadius = std::tan(glm::radians(std::clamp(sl.OuterAngle, 1.0f, 89.0f))) * sl.Range;
                    const glm::vec3 upRef = (std::abs(dir.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                    const glm::vec3 right = glm::normalize(glm::cross(dir, upRef)) * baseRadius;
                    const glm::vec3 up = glm::normalize(glm::cross(right, dir)) * baseRadius;
                    pushLine(sl.Position, endCenter, spotCol, true);
                    pushLine(sl.Position, endCenter + right, spotCol, true);
                    pushLine(sl.Position, endCenter - right, spotCol, true);
                    pushLine(sl.Position, endCenter + up, spotCol, true);
                    pushLine(sl.Position, endCenter - up, spotCol, true);
                    emitWireCircle(endCenter, baseRadius, dir, spotCol, 16, true);
                }
                const glm::vec4 rectCol(1.0f, 0.92f, 0.40f, 0.90f);
                for (const auto& rl : world.RectLights) {
                    const glm::vec3 dir = (glm::length(rl.Direction) > 1e-4f)
                        ? glm::normalize(rl.Direction) : glm::vec3(0.0f, 0.0f, -1.0f);
                    const glm::vec3 up = (glm::length(rl.Up) > 1e-4f)
                        ? glm::normalize(rl.Up) : glm::vec3(0.0f, 1.0f, 0.0f);
                    const glm::vec3 right = glm::normalize(glm::cross(dir, up)) * (rl.Width * 0.5f);
                    const glm::vec3 halfUp = up * (rl.Height * 0.5f);
                    const glm::vec3 p0 = rl.Position - right - halfUp;
                    const glm::vec3 p1 = rl.Position + right - halfUp;
                    const glm::vec3 p2 = rl.Position + right + halfUp;
                    const glm::vec3 p3 = rl.Position - right + halfUp;
                    pushLine(p0, p1, rectCol, true); pushLine(p1, p2, rectCol, true);
                    pushLine(p2, p3, rectCol, true); pushLine(p3, p0, rectCol, true);
                    pushLine(rl.Position, rl.Position + dir * std::max(0.5f, rl.Range * 0.2f), rectCol, true);
                }
            }

            if (options.DebugDraw.ShowReflectionProbes) {
                const glm::vec4 probeCol(0.35f, 0.85f, 1.0f, 0.90f);
                const glm::vec4 probeXRay(0.55f, 0.95f, 1.0f, 1.0f);
                for (const auto& rp : world.ReflectionProbes) {
                    const glm::vec3 center = rp.Position + rp.BoxOffset;
                    if (rp.Shape == 0) {
                        const glm::vec3 halfExt = rp.BoxExtents * 0.5f;
                        emitWireBox(center - halfExt, center + halfExt, probeCol, true);
                    } else {
                        emitWireCircle(rp.Position, rp.Radius, {1.0f, 0.0f, 0.0f}, probeCol, 16, true);
                        emitWireCircle(rp.Position, rp.Radius, {0.0f, 1.0f, 0.0f}, probeCol, 16, true);
                        emitWireCircle(rp.Position, rp.Radius, {0.0f, 0.0f, 1.0f}, probeCol, 16, true);
                    }
                    constexpr float kCross = 0.25f;
                    pushLine(rp.Position - glm::vec3(kCross, 0.0f, 0.0f), rp.Position + glm::vec3(kCross, 0.0f, 0.0f), probeXRay, false);
                    pushLine(rp.Position - glm::vec3(0.0f, kCross, 0.0f), rp.Position + glm::vec3(0.0f, kCross, 0.0f), probeXRay, false);
                    pushLine(rp.Position - glm::vec3(0.0f, 0.0f, kCross), rp.Position + glm::vec3(0.0f, 0.0f, kCross), probeXRay, false);
                }
            }

            if (options.DebugDraw.ShowNavMesh) {
                if (const Navigation::NavigationWorld* navWorld = scene.GetNavigationWorld()) {
                    uint32_t drawMask = Navigation::NavDebugDraw_None;
                    if (options.DebugDraw.IsNavChannelEnabled("NavMeshPolys"))       drawMask |= Navigation::NavDebugDraw_Polys;
                    if (options.DebugDraw.IsNavChannelEnabled("NavMeshTileBorders")) drawMask |= Navigation::NavDebugDraw_TileBorders;
                    if (options.DebugDraw.IsNavChannelEnabled("NavMeshObstacles"))   drawMask |= Navigation::NavDebugDraw_Obstacles;
                    if (options.DebugDraw.IsNavChannelEnabled("NavOffMeshLinks"))    drawMask |= Navigation::NavDebugDraw_OffMeshLinks;
                    if (options.DebugDraw.IsNavChannelEnabled("NavAgentPaths"))      drawMask |= Navigation::NavDebugDraw_AgentPaths;
                    if (drawMask != Navigation::NavDebugDraw_None) {
                        std::vector<Navigation::NavDebugLine> navLines;
                        navWorld->ExtractDebugLines(drawMask, navLines);
                        for (const auto& line : navLines) {
                            const float r = static_cast<float>(line.ColorABGR & 0xFFu) / 255.0f;
                            const float g = static_cast<float>((line.ColorABGR >> 8u) & 0xFFu) / 255.0f;
                            const float b = static_cast<float>((line.ColorABGR >> 16u) & 0xFFu) / 255.0f;
                            const float a = static_cast<float>((line.ColorABGR >> 24u) & 0xFFu) / 255.0f;
                            pushLine(line.Start, line.End, glm::vec4(r, g, b, a), true);
                        }
                    }
                }
            }

            if (options.DebugDraw.IsWindChannelEnabled()) {
                if (const Scene* runtimeScene = scene.GetRuntimeScene()) {
                    const WindField& wf = runtimeScene->GetWindField();
                    const double windTime = runtimeScene->GetInterpolatedWindSimTimeSeconds();
                    constexpr float kGridSpacing = 4.0f;
                    const glm::vec3 gridOrigin = glm::floor(world.Camera.Position / kGridSpacing) * kGridSpacing;
                    for (int iy = -1; iy <= 1; ++iy) {
                        for (int iz = -3; iz <= 3; ++iz) {
                            for (int ix = -3; ix <= 3; ++ix) {
                                const glm::vec3 p = gridOrigin + glm::vec3(
                                    static_cast<float>(ix) * kGridSpacing,
                                    static_cast<float>(iy) * kGridSpacing,
                                    static_cast<float>(iz) * kGridSpacing);
                                const WindSample ws = wf.Sample(p, windTime);
                                if (!(ws.Speed > 1e-3f) || !std::isfinite(ws.Speed)) continue;
                                const glm::vec3 dir = ws.Velocity / ws.Speed;
                                const float arrowLen = std::clamp(ws.Speed * 0.25f, 0.35f, 3.0f);
                                const glm::vec3 tip = p + dir * arrowLen;
                                const float tCol = std::clamp(ws.Speed / 25.0f, 0.0f, 1.0f);
                                const glm::vec4 col = (tCol < 0.5f)
                                    ? glm::mix(glm::vec4(0.20f, 0.85f, 1.00f, 0.90f), glm::vec4(1.00f, 0.90f, 0.20f, 0.95f), tCol * 2.0f)
                                    : glm::mix(glm::vec4(1.00f, 0.90f, 0.20f, 0.95f), glm::vec4(1.00f, 0.25f, 0.20f, 1.00f), (tCol - 0.5f) * 2.0f);
                                pushLine(p, tip, col, true);
                                const glm::vec3 upRef = (std::abs(dir.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                                const glm::vec3 side = glm::normalize(glm::cross(dir, upRef));
                                const glm::vec3 headBase = tip - dir * (arrowLen * 0.25f);
                                const float headWidth = arrowLen * 0.14f;
                                pushLine(tip, headBase + side * headWidth, col, true);
                                pushLine(tip, headBase - side * headWidth, col, true);
                            }
                        }
                    }

                    const glm::vec4 zoneCol(0.25f, 0.90f, 0.95f, 0.70f);
                    for (const auto& z : wf.GetSortedZones()) {
                        if (z.Shape == static_cast<uint32_t>(WindZoneShape::Spherical)) {
                            emitWireCircle(z.WorldPos, z.Radius, {1.0f, 0.0f, 0.0f}, zoneCol, 20, true);
                            emitWireCircle(z.WorldPos, z.Radius, {0.0f, 1.0f, 0.0f}, zoneCol, 20, true);
                            emitWireCircle(z.WorldPos, z.Radius, {0.0f, 0.0f, 1.0f}, zoneCol, 20, true);
                        } else {
                            emitWireBox(z.WorldPos - z.HalfExtents, z.WorldPos + z.HalfExtents, zoneCol, true);
                        }
                    }
                }
            }
        }
        if (auto* matCache = matCacheHolder.get()) {
            if (matCache->Entities.size() > world.Meshes.size() * 2 + 64) {
                std::erase_if(matCache->Entities, [&](const auto& kv) {
                    return world.EntityToStableUUID.find(kv.first) == world.EntityToStableUUID.end();
                });
                if (matCache->SharedPool.size() > 4096) matCache->SharedPool.clear();
            }
        }
        world.TotalEntities = registry.storage<entt::entity>() ? static_cast<uint32_t>(registry.storage<entt::entity>()->size()) : 0;

        return world;
    }

    bool RenderWorldNeedsResourceResolution(const RenderWorld& world, bool forNativeRHI) {
        if (!world.ErrorMessage.empty()) return true;
        for (const auto& mesh : world.Meshes) {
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

    RenderWorld ExtractRenderWorld(Scene& scene, const SceneExtractionOptions& options) {
        if (!scene.CanMutate()) { RenderWorld rejected; rejected.ErrorMessage = "Extraction requires the scene owner boundary"; return rejected; }
        if (options.UpdateTransforms) scene.UpdateWorldTransforms();
        return ExtractInternal(scene, options);
    }

    RenderWorld ExtractRenderWorld(const Scene& scene, const SceneExtractionOptions& options) {
        return ExtractInternal(scene, options);
    }

}
