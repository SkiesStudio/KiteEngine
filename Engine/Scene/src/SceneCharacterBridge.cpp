#include <Kite/SceneCharacterBridge.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/PhysicsScene.hpp>
#include <algorithm>
#include <cmath>

namespace Kite {
namespace {

    bool IsFiniteVec3(const glm::vec3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

} // namespace

    void SceneCharacterBridge::OnRuntimeStart(SceneData& scene, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();

        // 1. Kinematic Character Controller Initialization
        if (physicsScene) {
            auto ccView = registry.view<CharacterControllerComponent, TransformComponent>();
            std::vector<entt::entity> ccEntities;
            ccEntities.reserve(ccView.size_hint());
            for (auto entityID : ccView) ccEntities.push_back(entityID);
            std::sort(ccEntities.begin(), ccEntities.end(), [&](entt::entity a, entt::entity b) {
                const u64 ua = registry.all_of<IDComponent>(a) ? static_cast<u64>(registry.get<IDComponent>(a).ID) : 0ull;
                const u64 ub = registry.all_of<IDComponent>(b) ? static_cast<u64>(registry.get<IDComponent>(b).ID) : 0ull;
                if (ua != ub) return ua < ub;
                return entt::to_entity(a) < entt::to_entity(b);
            });
            for (auto entityID : ccEntities) {
                auto& ccc = ccView.get<CharacterControllerComponent>(entityID);
                const auto& tc = ccView.get<TransformComponent>(entityID);
                ccc.Settings.LayerIndex = GetEntityLayerIndex(registry, entityID);
                ccc.Settings.StartEnabled = IsEntityActive(registry, entityID, true);
                ccc.Settings.UserData = registry.all_of<IDComponent>(entityID)
                    ? static_cast<u64>(registry.get<IDComponent>(entityID).ID)
                    : 0;
                ccc.InitRuntime(*physicsScene, tc.Translation, tc.Rotation);
            }
        }

        // 2 & 3. Character VFX & Scene VFX Initialization
        if (auto* rtScene = scene.GetRuntimeScene()) {
            rtScene->GetVFXSystem().OnRuntimeStart(scene, physicsScene);
        }

        // 4. Clear any transient continuity state from prior runs
        for (auto entityID : registry.view<FootIKComponent>()) {
            auto& ik = registry.get<FootIKComponent>(entityID);
            ik.RuntimeState.Reset();
            ik.Diagnostic.clear();
        }
        for (auto entityID : registry.view<AnimationEventBufferComponent>()) {
            registry.get<AnimationEventBufferComponent>(entityID).Clear();
        }
    }

    void SceneCharacterBridge::OnFixedUpdate(SceneData& scene, Timestep fixedDt, PhysicsScene* /*physicsScene*/) {
        const auto* runtimeScene = scene.GetRuntimeScene();
        const auto* activeTick = runtimeScene ? runtimeScene->GetActiveFixedTickContext() : nullptr;
        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const float dt = fixedDt.GetSeconds();

        auto ccView = registry.view<CharacterControllerComponent, TransformComponent>();
        std::vector<entt::entity> ccEntities;
        ccEntities.reserve(ccView.size_hint());
        for (auto entityID : ccView) ccEntities.push_back(entityID);
        std::sort(ccEntities.begin(), ccEntities.end(), [&](entt::entity a, entt::entity b) {
            const u64 ua = registry.all_of<IDComponent>(a) ? static_cast<u64>(registry.get<IDComponent>(a).ID) : 0ull;
            const u64 ub = registry.all_of<IDComponent>(b) ? static_cast<u64>(registry.get<IDComponent>(b).ID) : 0ull;
            if (ua != ub) return ua < ub;
            return entt::to_entity(a) < entt::to_entity(b);
        });
        for (auto entityID : ccEntities) {
            auto& ccc = ccView.get<CharacterControllerComponent>(entityID);
            auto& tc = ccView.get<TransformComponent>(entityID);

            if (!IsEntityActive(registry, entityID, isRuntime) ||
                (runtimeScene && runtimeScene->IsSimulationDormant(entityID))) {
                ccc.PurgePendingRootMotion();
                continue;
            }

            if (auto* pawnInput = registry.try_get<PawnControlInputComponent>(entityID)) {
                const bool pawnActive = (glm::length(pawnInput->MoveAxis) > 1e-3f) || pawnInput->JumpRequested;
                const auto* navAgent = registry.try_get<NavAgentComponent>(entityID);
                const bool navPrioritySteering = navAgent && navAgent->HasDestination &&
                    navAgent->DriveMode == static_cast<uint32_t>(NavAgentDriveMode::CharacterControllerInput) &&
                    (!navAgent->YieldToPawnInput || !pawnActive);
                if (!navPrioritySteering) {
                    const float yawRad = glm::radians(pawnInput->ControlEulerDeg.y);
                    const glm::vec3 forward(std::sin(yawRad), 0.0f, std::cos(yawRad));
                    const glm::vec3 right(std::cos(yawRad), 0.0f, -std::sin(yawRad));
                    glm::vec3 wish = right * pawnInput->MoveAxis.x + forward * pawnInput->MoveAxis.y;
                    if (glm::length(wish) > 1.0f) wish = glm::normalize(wish);
                    ccc.MoveDirection = wish;
                    ccc.IsRunning = pawnInput->SprintHeld;
                    ccc.DesiredSpeedOverride = -1.0f;
                    ccc.BypassLocomotionRamp = false;
                    if (pawnInput->JumpRequested) {
                        ccc.JumpRequested = true;
                        pawnInput->JumpRequested = false;
                    }
                }
            }

            const PendingRootMotionRequest pendingRM = ccc.PendingRootMotion;
            ccc.PurgePendingRootMotion();

            bool appliedRootMotion = false;
            glm::vec3 rootMotionHorizVel(0.0f);
            float rootMotionYawDelta = 0.0f;

            if (pendingRM.Valid) {
                auto* ac = registry.try_get<AnimatorComponent>(entityID);
                const bool animatorMatches = ac && ac->Playing && ac->ApplyRootMotion &&
                    ac->AnimatorInstance &&
                    ac->AnimatorInstance->GetInstanceGeneration() == pendingRM.AnimatorGeneration;
                const bool sourceMatches = activeTick && activeTick->TickIndex > 1 &&
                    pendingRM.SourceTick == activeTick->TickIndex - 1;
                if (dt <= 1e-6f || !ccc.ConsumeRootMotion || !animatorMatches || !sourceMatches) {
                    if (pendingRM.Valid && !ccc.RuntimeController) {
                        ccc.RootMotionDiagnostic = "Root motion discarded: CharacterController RuntimeController is null.";
                    }
                } else if (!ccc.RuntimeController) {
                    ccc.RootMotionDiagnostic = "Root motion discarded: CharacterController RuntimeController is unavailable.";
                } else {
                    const bool hasExplicitInput = glm::length(ccc.MoveDirection) > 1e-4f;
                    if (!hasExplicitInput && IsFiniteVec3(pendingRM.LocalTranslation)) {
                        const float sourceDt = pendingRM.SourceDt > 1e-6f ? pendingRM.SourceDt : dt;
                        const glm::vec3 worldDelta = tc.Rotation * pendingRM.LocalTranslation;
                        rootMotionHorizVel = glm::vec3(worldDelta.x, 0.0f, worldDelta.z) / sourceDt;
                        rootMotionYawDelta = std::isfinite(pendingRM.YawDeltaRadians) ? pendingRM.YawDeltaRadians : 0.0f;
                        appliedRootMotion = true;
                        ccc.RootMotionDiagnostic.clear();
                    }
                }
            }

            if (dt <= 1e-6f) {
                continue;
            }

            ccc.Update(dt, appliedRootMotion ? &rootMotionHorizVel : nullptr);

            if (ccc.RuntimeController) {
                glm::quat rotation = tc.Rotation;

                if (appliedRootMotion && std::abs(rootMotionYawDelta) > 1e-6f) {
                    const glm::quat yawQ = glm::angleAxis(rootMotionYawDelta, glm::vec3(0.0f, 1.0f, 0.0f));
                    rotation = glm::normalize(yawQ * rotation);
                    ccc.RuntimeController->SetRotation(rotation);
                } else if (ccc.OrientRotationToMovement && glm::length(ccc.MoveDirection) > 0.001f) {
                    const glm::quat targetRot = glm::angleAxis(std::atan2(ccc.MoveDirection.x, ccc.MoveDirection.z), glm::vec3(0.0f, 1.0f, 0.0f));
                    rotation = glm::slerp(rotation, targetRot, std::min(1.0f, dt * ccc.TurnSmoothing));
                    ccc.RuntimeController->SetRotation(rotation);
                }
                scene.SetLocalTransform(entityID, ccc.RuntimeController->GetPosition(), rotation, tc.Scale);
            }
        }
    }

    void SceneCharacterBridge::OnPostStepSync(SceneData& scene, PhysicsScene* /*physicsScene*/) {
        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();

        // Sync physics telemetry onto AnimatorComponent parameters; VFX runs post-pose/socket in UpdateAnimationAndVFX.
        auto ccView = registry.view<CharacterControllerComponent, TransformComponent>();
        std::vector<entt::entity> ccEntities;
        ccEntities.reserve(ccView.size_hint());
        for (auto entityID : ccView) ccEntities.push_back(entityID);
        std::sort(ccEntities.begin(), ccEntities.end(), [&](entt::entity a, entt::entity b) {
            const u64 ua = registry.all_of<IDComponent>(a) ? static_cast<u64>(registry.get<IDComponent>(a).ID) : 0ull;
            const u64 ub = registry.all_of<IDComponent>(b) ? static_cast<u64>(registry.get<IDComponent>(b).ID) : 0ull;
            if (ua != ub) return ua < ub;
            return entt::to_entity(a) < entt::to_entity(b);
        });
        for (auto entityID : ccEntities) {
            if (!IsEntityActive(registry, entityID, isRuntime)) continue;
            const auto& ccc = ccView.get<CharacterControllerComponent>(entityID);

            if (registry.all_of<AnimatorComponent>(entityID)) {
                auto& ac = registry.get<AnimatorComponent>(entityID);
                ac.SetFloat("Speed", ccc.CurrentSpeed);
                ac.SetBool("IsGrounded", ccc.IsGrounded);
                ac.SetFloat("VerticalVelocity", ccc.VerticalVelocity);
            }
        }
    }

    void SceneCharacterBridge::ResolveBoneSockets(SceneData& scene) {
        SceneAnimationSystem::ResolveBoneSockets(scene);
    }

    void SceneCharacterBridge::UpdateAnimationAndVFX(SceneData& scene, Timestep fixedDt, PhysicsScene* physicsScene) {
        SceneAnimationSystem::ExecuteAnimationVFXPhase(scene, fixedDt, physicsScene);
    }

    void SceneCharacterBridge::OnUpdate(SceneData& scene, Timestep ts, PhysicsScene* physicsScene) {
        OnFixedUpdate(scene, ts, physicsScene);
        OnPostStepSync(scene, physicsScene);
        UpdateAnimationAndVFX(scene, ts, physicsScene);
    }

    void SceneCharacterBridge::NotifyCharacterTeleported(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;
        if (auto* ccc = registry.try_get<CharacterControllerComponent>(entityID)) {
            ccc->PurgePendingRootMotion();
        }
        if (auto* ik = registry.try_get<FootIKComponent>(entityID)) {
            ik->RuntimeState.Reset();
        }
        if (auto* ac = registry.try_get<AnimatorComponent>(entityID)) {
            ac->NotifyTeleportDiscontinuity();
        }
    }

    void SceneCharacterBridge::NotifyControllerRebound(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;
        if (auto* ccc = registry.try_get<CharacterControllerComponent>(entityID)) {
            ccc->PurgePendingRootMotion();
            ccc->RootMotionDiagnostic.clear();
        }
        if (auto* ik = registry.try_get<FootIKComponent>(entityID)) {
            ik->RuntimeState.Reset();
        }
        if (auto* ac = registry.try_get<AnimatorComponent>(entityID)) {
            ac->NotifyTeleportDiscontinuity();
        }
    }

    void SceneCharacterBridge::NotifyAnimatorRemoved(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;
        if (auto* ccc = registry.try_get<CharacterControllerComponent>(entityID)) {
            ccc->PurgePendingRootMotion();
        }
        if (auto* ik = registry.try_get<FootIKComponent>(entityID)) {
            ik->RuntimeState.Reset();
        }
        if (auto* buf = registry.try_get<AnimationEventBufferComponent>(entityID)) {
            buf->Clear();
        }
    }

    void SceneCharacterBridge::OnEntityDormancyChanged(SceneData& scene, entt::entity entityID, bool dormant) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<CharacterControllerComponent>(entityID)) {
            return;
        }
        auto& ccc = registry.get<CharacterControllerComponent>(entityID);
        if (dormant) {
            ccc.MoveDirection = glm::vec3{ 0.0f };
            ccc.DesiredSpeedOverride = -1.0f;
            ccc.BypassLocomotionRamp = false;
            ccc.JumpRequested = false;
            ccc.PurgePendingRootMotion();
        }
        if (ccc.RuntimeController &&
            registry.all_of<SimulationPolicyComponent>(entityID) &&
            registry.get<SimulationPolicyComponent>(entityID).AllowPhysicsDetachment) {
            ccc.RuntimeController->SetEnabledInSimulation(!dormant);
        }
    }

    void SceneCharacterBridge::OnRuntimePause(SceneData& scene, bool paused) {
        if (!paused) return;
        auto& registry = scene.GetRegistry();
        for (auto entityID : registry.view<CharacterControllerComponent>()) {
            registry.get<CharacterControllerComponent>(entityID).PurgePendingRootMotion();
        }
        for (auto entityID : registry.view<AnimationEventBufferComponent>()) {
            registry.get<AnimationEventBufferComponent>(entityID).Clear();
        }
    }

    void SceneCharacterBridge::OnRuntimeStop(SceneData& scene) {
        auto& registry = scene.GetRegistry();

        // Stop all Character Controller instances & purge queued root motion
        auto ccStopView = registry.view<CharacterControllerComponent>();
        for (auto entityID : ccStopView) {
            auto& ccc = ccStopView.get<CharacterControllerComponent>(entityID);
            ccc.StopRuntime();
        }

        // Stop and tear down all VFX instances
        if (auto* rtScene = scene.GetRuntimeScene()) {
            rtScene->GetVFXSystem().OnRuntimeStop(scene);
        }

        // Reset Foot IK continuity and per-tick event buffers / tick tracking
        for (auto entityID : registry.view<FootIKComponent>()) {
            auto& ik = registry.get<FootIKComponent>(entityID);
            ik.RuntimeState.Reset();
            ik.Diagnostic.clear();
        }
        for (auto entityID : registry.view<AnimationEventBufferComponent>()) {
            registry.get<AnimationEventBufferComponent>(entityID).Clear();
        }
        for (auto entityID : registry.view<AnimatorComponent>()) {
            registry.get<AnimatorComponent>(entityID).LastTickIndex = 0;
        }
    }

    void SceneCharacterBridge::TeardownEntityCharacter(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;

        if (registry.all_of<CharacterControllerComponent>(entityID)) {
            auto& ccc = registry.get<CharacterControllerComponent>(entityID);
            ccc.StopRuntime();
        }

        if (auto* rtScene = scene.GetRuntimeScene()) {
            rtScene->GetVFXSystem().TeardownEntity(scene, entityID);
        }

        if (registry.all_of<FootIKComponent>(entityID)) {
            registry.get<FootIKComponent>(entityID).RuntimeState.Reset();
        }

        if (registry.all_of<AnimationEventBufferComponent>(entityID)) {
            registry.get<AnimationEventBufferComponent>(entityID).Clear();
        }
    }

    void SceneCharacterBridge::SyncEntityState(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const bool active = IsEntityActive(registry, entityID, isRuntime);
        if (registry.all_of<CharacterControllerComponent>(entityID)) {
            auto& ccc = registry.get<CharacterControllerComponent>(entityID);
            ccc.Settings.StartEnabled = active;
            if (ccc.RuntimeController) {
                ccc.RuntimeController->SetEnabledInSimulation(active);
            }
        }
    }

    void SceneCharacterBridge::SyncEntityLayer(SceneData& scene, entt::entity entityID, u8 newLayer) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<CharacterControllerComponent>(entityID)) return;
        auto& ccc = registry.get<CharacterControllerComponent>(entityID);
        ccc.Settings.LayerIndex = LayerComponent::ClampLayer(newLayer);
        if (ccc.RuntimeController) {
            ccc.RuntimeController->SetLayerIndex(ccc.Settings.LayerIndex);
        }
    }

}
