#include <Kite/SceneAudioBridge.hpp>

#include <Kite/AnimationComponents.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AudioListener.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/CharacterController.hpp>
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/ScenePhysicsQueries.hpp>
#include <Kite/WindField.hpp>
#include <Kite/WorldQueryRegistry.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace Kite {
    namespace {

        struct SceneAudioBridgeState {
            SceneAudioOcclusionSettings Settings{};
            size_t RoundRobinCursor = 0;
            u32 LastTickQueryCount = 0;
            float ListenerWindSpeed = 0.0f;
            float ListenerUnderwaterDepth = 0.0f;
            float ListenerWaterFlowSpeed = 0.0f;
        };

        SceneAudioBridgeState& GetOrCreateState(SceneData& scene) {
            auto& reg = scene.GetRegistry();
            if (auto* s = reg.ctx().find<SceneAudioBridgeState>()) {
                return *s;
            }
            return reg.ctx().emplace<SceneAudioBridgeState>();
        }

        const SceneAudioBridgeState* FindState(const SceneData& scene) {
            return scene.GetRegistry().ctx().find<SceneAudioBridgeState>();
        }

        glm::vec3 ResolveEntityVelocityInHierarchy(const SceneData& scene,
                                                   entt::entity startEntity,
                                                   const PhysicsScene* physicsScene) {
            const auto& registry = scene.GetRegistry();
            entt::entity cur = startEntity;
            for (int depth = 0; depth < 32 && cur != entt::null && registry.valid(cur); ++depth) {
                if (physicsScene && registry.all_of<RigidBody3D>(cur)) {
                    const auto& rb = registry.get<RigidBody3D>(cur);
                    if (!rb.RuntimeBodyID.IsInvalid() && physicsScene->IsBodyValid(rb.RuntimeBodyID)) {
                        return physicsScene->GetLinearVelocity(rb.RuntimeBodyID);
                    }
                }
                if (registry.all_of<CharacterControllerComponent>(cur)) {
                    const auto& ccc = registry.get<CharacterControllerComponent>(cur);
                    if (ccc.RuntimeController) {
                        return ccc.RuntimeController->GetLinearVelocity();
                    }
                    if (glm::dot(ccc.Velocity, ccc.Velocity) > 1e-8f) {
                        return ccc.Velocity;
                    }
                }
                const auto* hc = registry.try_get<HierarchyComponent>(cur);
                if (!hc) break;
                cur = hc->Parent;
            }
            return glm::vec3(0.0f);
        }

    } // namespace

    void SceneAudioBridge::OnRuntimeStart(SceneData& scene) {
        auto& state = GetOrCreateState(scene);
        state.RoundRobinCursor = 0;
        state.LastTickQueryCount = 0;
        state.ListenerWindSpeed = 0.0f;
        state.ListenerUnderwaterDepth = 0.0f;
        state.ListenerWaterFlowSpeed = 0.0f;

        auto& registry = scene.GetRegistry();
        for (auto entityID : registry.view<AudioSourceComponent>()) {
            auto& asc = registry.get<AudioSourceComponent>(entityID);
            asc.IsOccluded = false;
            asc.CurrentOcclusionFactor = 1.0f;
            asc.CurrentWindVolumeFactor = 1.0f;
            asc.CurrentWindPitchFactor = 1.0f;
            if (!IsEntityActive(registry, entityID, true)) continue;
            if (!asc.AssetPath.empty() && asc.PlayOnAwake) {
                asc.Play();
            }
        }
        for (auto entityID : registry.view<PhysicsImpactAudioComponent>()) {
            auto& imp = registry.get<PhysicsImpactAudioComponent>(entityID);
            imp.RuntimeTimeSeconds = 0.0f;
            imp.TotalTriggeredCount = 0;
            imp.TotalSuppressedByCooldown = 0;
            imp.LastTriggeredSurfaceTagId = 0;
            imp.LastTriggeredVolume = 0.0f;
            imp.PairCooldownUntil.clear();
            imp.ActiveVoices.clear();
        }
    }

    void SceneAudioBridge::OnUpdate(SceneData& scene, Timestep ts, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const float dt = std::max(0.0f, ts.GetSeconds());
        auto& state = GetOrCreateState(scene);
        state.LastTickQueryCount = 0;

        // 1. Locate primary audio listener
        Entity listenerEntity{};
        for (auto entityID : registry.view<AudioListenerComponent>()) {
            if (!IsEntityActive(registry, entityID, isRuntime)) continue;
            const auto& alc = registry.get<AudioListenerComponent>(entityID);
            if (alc.Active) {
                listenerEntity = Entity{ entityID, &scene };
                break;
            }
        }

        glm::vec3 activeListenerPos(0.0f);
        bool hasListenerPos = false;
        entt::entity activeListenerHandle = static_cast<entt::entity>(listenerEntity);

        // Prefer explicit active AudioListenerComponent; else CameraDirector blended pose; else raw primary CameraComponent
        Scene* runtimeScene = scene.GetRuntimeScene();
        if (!listenerEntity && runtimeScene && runtimeScene->GetCameraDirector().HasActiveCamera()) {
            const auto& pose = runtimeScene->GetCameraDirector().GetActivePose();
            AudioListener::SetPosition(pose.Position);
            AudioListener::SetOrientation(pose.Forward, pose.Up);
            AudioListener::SetVelocity(pose.Velocity);
            activeListenerPos = pose.Position;
            hasListenerPos = true;
            if (static_cast<uint64_t>(pose.SourceCameraUUID) != 0) {
                activeListenerHandle = scene.FindEntityHandleByUUID(pose.SourceCameraUUID);
            }
        } else {
            if (!listenerEntity) {
                auto camView = registry.view<CameraComponent>();
                for (auto entityID : camView) {
                    if (!IsEntityActive(registry, entityID, isRuntime)) continue;
                    if (camView.get<CameraComponent>(entityID).Primary) {
                        listenerEntity = Entity{ entityID, &scene };
                        break;
                    }
                }
                if (!listenerEntity) {
                    for (auto entityID : camView) {
                        if (!IsEntityActive(registry, entityID, isRuntime)) continue;
                        listenerEntity = Entity{ entityID, &scene };
                        break;
                    }
                }
                activeListenerHandle = static_cast<entt::entity>(listenerEntity);
            }

            if (listenerEntity && listenerEntity.HasComponent<TransformComponent>()) {
                const glm::mat4 listenerMat = scene.GetWorldTransform(listenerEntity);
                const glm::vec3 listenerPos = glm::vec3(listenerMat[3]);
                const glm::vec3 listenerForward = -glm::normalize(glm::vec3(listenerMat[2]));
                const glm::vec3 listenerUp = glm::normalize(glm::vec3(listenerMat[1]));
                const glm::vec3 listenerVel = ResolveEntityVelocityInHierarchy(
                    scene, static_cast<entt::entity>(listenerEntity), physicsScene);

                AudioListener::SetPosition(listenerPos);
                AudioListener::SetOrientation(listenerForward, listenerUp);
                AudioListener::SetVelocity(listenerVel);
                activeListenerPos = listenerPos;
                hasListenerPos = true;
            }
        }

        state.ListenerWindSpeed = runtimeScene
            ? runtimeScene->GetWindField().Sample(hasListenerPos ? activeListenerPos : glm::vec3(0.0f),
                                                  runtimeScene->GetDeterministicSimTimeSeconds()).Speed
            : 0.0f;

        state.ListenerUnderwaterDepth = 0.0f;
        state.ListenerWaterFlowSpeed = 0.0f;
        if (hasListenerPos) {
            const auto& origin = scene.GetWorldOriginFrame().OriginD;
            const WaterSurfaceSample ws = WorldQueryRegistry::SampleWaterSurfaceD(
                scene.GetInstanceId(),
                origin.x + static_cast<double>(activeListenerPos.x),
                origin.z + static_cast<double>(activeListenerPos.z));
            if (ws.Valid) {
                state.ListenerWaterFlowSpeed = glm::length(ws.FlowVelocity);
                const double absListenerY = origin.y + static_cast<double>(activeListenerPos.y);
                if (absListenerY < ws.SurfaceHeightD) {
                    state.ListenerUnderwaterDepth = static_cast<float>(ws.SurfaceHeightD - absListenerY);
                }
            }
        }
        const float underwaterGain = (state.ListenerUnderwaterDepth > 0.0f)
            ? std::clamp(std::exp(-state.ListenerUnderwaterDepth * 0.45f), 0.25f, 0.72f)
            : 1.0f;
        const float underwaterPitchScale = (state.ListenerUnderwaterDepth > 0.0f) ? 0.85f : 1.0f;

        // 2. Advance PhysicsImpactAudioComponent timers & voice pruning
        for (auto entityID : registry.view<PhysicsImpactAudioComponent>()) {
            auto& imp = registry.get<PhysicsImpactAudioComponent>(entityID);
            if (!IsEntityActive(registry, entityID, isRuntime)) continue;
            imp.RuntimeTimeSeconds += dt;
            imp.ActiveVoices.erase(
                std::remove_if(imp.ActiveVoices.begin(), imp.ActiveVoices.end(),
                               [](const std::shared_ptr<AudioSource>& s) { return !s || !s->IsPlaying(); }),
                imp.ActiveVoices.end());
        }

        // 3. Synchronize 3D spatial audio sources & collect occlusion candidates
        std::vector<entt::entity> occlusionCandidates;
        std::vector<glm::vec3> candidatePositions;

        auto audioSyncView = registry.view<AudioSourceComponent, TransformComponent>();
        for (auto entityID : audioSyncView) {
            if (!IsEntityActive(registry, entityID, isRuntime)) continue;
            auto& asc = audioSyncView.get<AudioSourceComponent>(entityID);
            if (!asc.Spatialized) continue;

            const glm::mat4 worldMat = scene.GetWorldTransform(entityID);
            const glm::vec3 pos = glm::vec3(worldMat[3]);
            const glm::vec3 forward = -glm::normalize(glm::vec3(worldMat[2]));
            if (asc.Source) {
                asc.Source->SetPosition(pos);
                asc.Source->SetDirection(forward);
                asc.Source->SetVelocity(ResolveEntityVelocityInHierarchy(scene, entityID, physicsScene));
            }
            if (asc.OcclusionEnabled) {
                occlusionCandidates.push_back(entityID);
                candidatePositions.push_back(pos);
            }
        }

        // 4. Budgeted Audio Occlusion (CastRayAny capped at MaxOcclusionQueriesPerTick)
        if (physicsScene && hasListenerPos && !occlusionCandidates.empty() && state.Settings.MaxOcclusionQueriesPerTick > 0) {
            const size_t total = occlusionCandidates.size();
            const size_t queryCount = std::min(total, static_cast<size_t>(state.Settings.MaxOcclusionQueriesPerTick));

            std::vector<PhysicsBodyHandle> ignoredBodies;
            if (activeListenerHandle != entt::null) {
                ScenePhysicsQueries::CollectHierarchyBodies(scene, activeListenerHandle, ignoredBodies, true, true);
            }
            const size_t baseIgnoredCount = ignoredBodies.size();

            for (size_t k = 0; k < queryCount; ++k) {
                const size_t idx = (state.RoundRobinCursor + k) % total;
                const entt::entity srcEntity = occlusionCandidates[idx];
                auto& asc = registry.get<AudioSourceComponent>(srcEntity);
                const glm::vec3 srcPos = candidatePositions[idx];
                const glm::vec3 delta = srcPos - activeListenerPos;
                const float dist = glm::length(delta);

                if (dist <= 0.05f || dist > asc.MaxDistance) {
                    asc.IsOccluded = false;
                    continue;
                }

                ignoredBodies.resize(baseIgnoredCount);
                ScenePhysicsQueries::CollectHierarchyBodies(scene, srcEntity, ignoredBodies, true, true);

                SceneQueryFilter occFilter;
                occFilter.LayerMask = asc.OcclusionLayerMask;
                occFilter.TriggerMode = SceneQueryTriggerMode::Ignore;
                occFilter.IgnoreBodies = ignoredBodies;

                const glm::vec3 dir = delta * (1.0f / dist);
                asc.IsOccluded = ScenePhysicsQueries::RaycastAny(
                    scene, physicsScene, activeListenerPos, dir, std::max(0.01f, dist - 0.03f), occFilter);
                ++state.LastTickQueryCount;
            }
            state.RoundRobinCursor = (state.RoundRobinCursor + queryCount) % total;
        }

        for (entt::entity srcEntity : occlusionCandidates) {
            auto& asc = registry.get<AudioSourceComponent>(srcEntity);
            const float targetGain = asc.IsOccluded ? std::clamp(asc.OcclusionGain, 0.0f, 1.0f) : 1.0f;
            if (dt > 0.0f && asc.OcclusionSmoothing > 0.0f) {
                const float alpha = 1.0f - std::exp(-asc.OcclusionSmoothing * dt);
                asc.CurrentOcclusionFactor = asc.CurrentOcclusionFactor + (targetGain - asc.CurrentOcclusionFactor) * alpha;
            } else {
                asc.CurrentOcclusionFactor = targetGain;
            }
            if (asc.Source) {
                asc.Source->SetVolume(asc.Volume * asc.CurrentOcclusionFactor * asc.CurrentWindVolumeFactor);
            }
        }

        // 5. Scene wind modulation on opted-in AudioSourceComponents (spatial + non-spatial)
        for (auto entityID : registry.view<AudioSourceComponent>()) {
            if (!IsEntityActive(registry, entityID, isRuntime)) continue;
            auto& asc = registry.get<AudioSourceComponent>(entityID);
            const bool usesWind = (asc.WindVolumeScale > 0.0f) || (asc.WindPitchScale != 0.0f);
            if (!usesWind && state.ListenerUnderwaterDepth <= 0.0f) {
                asc.CurrentWindVolumeFactor = 1.0f;
                asc.CurrentWindPitchFactor = 1.0f;
                continue;
            }
            float localWindSpeed = state.ListenerWindSpeed;
            if (usesWind && asc.Spatialized && runtimeScene && registry.all_of<TransformComponent>(entityID)) {
                const glm::mat4 worldMat = scene.GetWorldTransform(entityID);
                localWindSpeed = runtimeScene->GetWindField().Sample(
                    glm::vec3(worldMat[3]), runtimeScene->GetDeterministicSimTimeSeconds()).Speed;
            }
            asc.CurrentWindVolumeFactor = (usesWind && asc.WindVolumeScale > 0.0f)
                ? std::clamp(localWindSpeed * asc.WindVolumeScale, 0.0f, 1.0f)
                : 1.0f;
            asc.CurrentWindPitchFactor = (usesWind && asc.WindPitchScale != 0.0f)
                ? std::clamp(1.0f + localWindSpeed * asc.WindPitchScale, 0.25f, 4.0f)
                : 1.0f;
            if (asc.Source) {
                asc.Source->SetVolume(asc.Volume * asc.CurrentOcclusionFactor * asc.CurrentWindVolumeFactor * underwaterGain);
                if (asc.WindPitchScale != 0.0f || underwaterPitchScale < 0.99f) {
                    asc.Source->SetPitch(asc.Pitch * asc.CurrentWindPitchFactor * underwaterPitchScale);
                }
            }
        }
    }

    void SceneAudioBridge::OnRuntimeStop(SceneData& scene) {
        auto& registry = scene.GetRegistry();
        for (auto entityID : registry.view<AudioSourceComponent>()) {
            auto& asc = registry.get<AudioSourceComponent>(entityID);
            asc.Stop();
            asc.Source = nullptr;
            asc.IsOccluded = false;
            asc.CurrentOcclusionFactor = 1.0f;
            asc.CurrentWindVolumeFactor = 1.0f;
            asc.CurrentWindPitchFactor = 1.0f;
        }
        for (auto entityID : registry.view<PhysicsImpactAudioComponent>()) {
            auto& imp = registry.get<PhysicsImpactAudioComponent>(entityID);
            for (auto& voice : imp.ActiveVoices) {
                if (voice) voice->Stop();
            }
            imp.ActiveVoices.clear();
            imp.PairCooldownUntil.clear();
        }
        if (auto* state = registry.ctx().find<SceneAudioBridgeState>()) {
            state->LastTickQueryCount = 0;
            state->RoundRobinCursor = 0;
            state->ListenerWindSpeed = 0.0f;
            state->ListenerUnderwaterDepth = 0.0f;
            state->ListenerWaterFlowSpeed = 0.0f;
        }
    }

    float SceneAudioBridge::GetListenerWindSpeed(const SceneData& scene) {
        if (const auto* s = FindState(scene)) {
            return s->ListenerWindSpeed;
        }
        return 0.0f;
    }

    float SceneAudioBridge::GetListenerUnderwaterDepth(const SceneData& scene) {
        if (const auto* s = FindState(scene)) {
            return s->ListenerUnderwaterDepth;
        }
        return 0.0f;
    }

    float SceneAudioBridge::GetListenerWaterFlowSpeed(const SceneData& scene) {
        if (const auto* s = FindState(scene)) {
            return s->ListenerWaterFlowSpeed;
        }
        return 0.0f;
    }

    void SceneAudioBridge::TeardownEntityAudio(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;

        if (registry.all_of<AudioSourceComponent>(entityID)) {
            auto& asc = registry.get<AudioSourceComponent>(entityID);
            asc.Stop();
            asc.Source = nullptr;
        }
        if (registry.all_of<PhysicsImpactAudioComponent>(entityID)) {
            auto& imp = registry.get<PhysicsImpactAudioComponent>(entityID);
            for (auto& voice : imp.ActiveVoices) {
                if (voice) voice->Stop();
            }
            imp.ActiveVoices.clear();
            imp.PairCooldownUntil.clear();
        }
    }

    void SceneAudioBridge::SyncEntityState(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<AudioSourceComponent>(entityID)) return;
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        if (!IsEntityActive(registry, entityID, isRuntime)) {
            auto& asc = registry.get<AudioSourceComponent>(entityID);
            if (asc.IsPlaying()) {
                asc.Pause();
            }
        }
    }

    bool SceneAudioBridge::OnPhysicsContact(SceneData& scene,
                                            entt::entity selfEntity,
                                            u64 otherPairKey,
                                            float relativeImpactSpeed,
                                            float normalImpulse,
                                            u32 otherSurfaceTagId,
                                            const glm::vec3& contactPoint,
                                            bool isTrigger) {
        if (isTrigger) return false;
        auto& registry = scene.GetRegistry();
        if (selfEntity == entt::null || !registry.valid(selfEntity) ||
            !registry.all_of<PhysicsImpactAudioComponent>(selfEntity)) {
            return false;
        }

        auto& imp = registry.get<PhysicsImpactAudioComponent>(selfEntity);
        if (!imp.Enabled) return false;
        if (!std::isfinite(relativeImpactSpeed) || !std::isfinite(normalImpulse)) return false;
        if (relativeImpactSpeed < imp.MinImpactSpeed || normalImpulse < imp.MinNormalImpulse) {
            return false;
        }

        const auto cdIt = imp.PairCooldownUntil.find(otherPairKey);
        if (cdIt != imp.PairCooldownUntil.end() && imp.RuntimeTimeSeconds < cdIt->second) {
            ++imp.TotalSuppressedByCooldown;
            return false;
        }

        std::string clipPath = imp.DefaultAudioAssetPath;
        float volumeScale = 1.0f;
        float pitch = 1.0f;
        const std::string resolvedTag = SurfaceTagRegistry::Get().Resolve(otherSurfaceTagId);
        for (const auto& rule : imp.SurfaceRules) {
            const uint32_t ruleTagId = SurfaceTagRegistry::Get().ComputeTagId(rule.SurfaceTag);
            if (ruleTagId == otherSurfaceTagId || (!resolvedTag.empty() && rule.SurfaceTag == resolvedTag)) {
                if (!rule.AudioAssetPath.empty()) clipPath = rule.AudioAssetPath;
                volumeScale = std::max(0.0f, rule.VolumeScale);
                const float lo = std::min(rule.MinPitch, rule.MaxPitch);
                const float hi = std::max(rule.MinPitch, rule.MaxPitch);
                pitch = 0.5f * (lo + hi);
                break;
            }
        }

        const float refImp = std::max(0.01f, imp.ReferenceImpulse);
        const float normGain = std::clamp(normalImpulse / refImp, 0.0f, 1.0f);
        const float vol = std::clamp(imp.MinVolume + (imp.MaxVolume - imp.MinVolume) * normGain, 0.0f, 1.0f) * volumeScale;

        imp.PairCooldownUntil[otherPairKey] = imp.RuntimeTimeSeconds + std::max(0.0f, imp.CooldownSeconds);
        ++imp.TotalTriggeredCount;
        imp.LastTriggeredSurfaceTagId = otherSurfaceTagId;
        imp.LastTriggeredVolume = vol;

        if (!clipPath.empty() && imp.MaxVoices > 0 && imp.ActiveVoices.size() < imp.MaxVoices) {
            if (auto src = AudioSource::Create(clipPath)) {
                src->SetSpatial(true);
                src->SetPosition(contactPoint);
                src->SetVolume(vol);
                src->SetPitch(pitch);
                src->Play();
                imp.ActiveVoices.push_back(std::move(src));
            }
        }
        return true;
    }

    void SceneAudioBridge::SetOcclusionSettings(SceneData& scene, const SceneAudioOcclusionSettings& settings) {
        GetOrCreateState(scene).Settings = settings;
    }

    SceneAudioOcclusionSettings SceneAudioBridge::GetOcclusionSettings(const SceneData& scene) {
        if (const auto* s = FindState(scene)) {
            return s->Settings;
        }
        return {};
    }

    u32 SceneAudioBridge::GetLastTickOcclusionQueryCount(const SceneData& scene) {
        if (const auto* s = FindState(scene)) {
            return s->LastTickQueryCount;
        }
        return 0;
    }

}
