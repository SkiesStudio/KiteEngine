#include <Axle/SceneCharacterBridge.hpp>
#include <Axle/SceneData.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/PhysicsScene.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Axle {
namespace {

    bool IsFiniteVec3(const glm::vec3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    bool IsFiniteMatrix(const glm::mat4& m) {
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                if (!std::isfinite(m[c][r])) return false;
            }
        }
        return true;
    }

    bool DecomposeTRS(const glm::mat4& mat, glm::vec3& outTranslation, glm::quat& outRotation, glm::vec3& outScale) {
        if (!IsFiniteMatrix(mat)) return false;
        outTranslation = glm::vec3(mat[3]);
        const glm::vec3 col0(mat[0]);
        const glm::vec3 col1(mat[1]);
        const glm::vec3 col2(mat[2]);
        outScale = glm::vec3(glm::length(col0), glm::length(col1), glm::length(col2));
        if (outScale.x < 1e-6f || outScale.y < 1e-6f || outScale.z < 1e-6f) {
            return false;
        }
        glm::mat3 rotMat(col0 / outScale.x, col1 / outScale.y, col2 / outScale.z);
        if (glm::determinant(rotMat) < 0.0f) {
            outScale.x = -outScale.x;
            rotMat[0] = -rotMat[0];
        }
        outRotation = glm::normalize(glm::quat_cast(rotMat));
        return true;
    }

    glm::mat4 StripMatrixScale(const glm::mat4& mat) {
        glm::mat4 rigid(1.0f);
        for (int axis = 0; axis < 3; ++axis) {
            const glm::vec3 col(mat[axis]);
            const float len = glm::length(col);
            const glm::vec3 unit = len > 1e-6f
                ? (col / len)
                : glm::vec3(axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f);
            rigid[axis] = glm::vec4(unit, 0.0f);
        }
        rigid[3] = mat[3];
        return rigid;
    }

    void AppendBodyIfValid(std::vector<BodyID>& outBodies, BodyID id) {
        if (id.IsInvalid()) return;
        if (std::find(outBodies.begin(), outBodies.end(), id) == outBodies.end()) {
            outBodies.push_back(id);
        }
    }

    void CollectActorIgnoredBodies(entt::registry& registry,
                                   entt::entity actorEntity,
                                   const FootIKComponent& footIK,
                                   std::vector<BodyID>& outBodies) {
        outBodies.clear();
        if (auto* ccc = registry.try_get<CharacterControllerComponent>(actorEntity); ccc && ccc->RuntimeController) {
            AppendBodyIfValid(outBodies, ccc->RuntimeController->GetInnerBodyID());
        }
        std::vector<entt::entity> stack{ actorEntity };
        std::unordered_set<entt::entity> visited;
        while (!stack.empty()) {
            const entt::entity curr = stack.back();
            stack.pop_back();
            if (!registry.valid(curr) || !visited.insert(curr).second) continue;
            if (auto* rb = registry.try_get<RigidBody3D>(curr)) {
                AppendBodyIfValid(outBodies, rb->RuntimeBodyID);
            }
            if (auto* hc = registry.try_get<HierarchyComponent>(curr)) {
                for (entt::entity child : hc->Children) {
                    if (registry.valid(child)) {
                        stack.push_back(child);
                    }
                }
            }
        }
        for (BodyID extra : footIK.AdditionalIgnoredBodies) {
            AppendBodyIfValid(outBodies, extra);
        }
    }

    entt::entity ResolveSocketTargetEntity(SceneData& scene,
                                           entt::entity socketEntity,
                                           BoneSocketComponent& socket) {
        auto& registry = scene.GetRegistry();
        if (socket.TargetSceneInstanceId != 0 && socket.TargetSceneInstanceId != scene.GetInstanceId()) {
            socket.BindingDiagnostic = "BoneSocket rejected cross-scene target entity.";
            socket.HasValidWorldTransform = false;
            return entt::null;
        }
        if (socket.TargetEntityUUID != 0) {
            Entity target = scene.GetEntityByUUID(socket.TargetEntityUUID);
            if (!target || target.GetSceneData() != &scene) {
                socket.BindingDiagnostic = "BoneSocket target entity UUID not found in owning scene.";
                socket.HasValidWorldTransform = false;
                return entt::null;
            }
            if (static_cast<entt::entity>(target) == socketEntity) {
                socket.BindingDiagnostic = "BoneSocket rejected self-targeting cycle.";
                socket.HasValidWorldTransform = false;
                return entt::null;
            }
            return static_cast<entt::entity>(target);
        }
        if (auto* hc = registry.try_get<HierarchyComponent>(socketEntity)) {
            if (hc->Parent != entt::null && registry.valid(hc->Parent)) {
                if (hc->Parent == socketEntity) {
                    socket.BindingDiagnostic = "BoneSocket rejected parent self-cycle.";
                    socket.HasValidWorldTransform = false;
                    return entt::null;
                }
                return hc->Parent;
            }
        }
        socket.BindingDiagnostic = "BoneSocket has no TargetEntityUUID and no valid parent entity.";
        socket.HasValidWorldTransform = false;
        return entt::null;
    }

    bool ExtractObjectFromJointMatrix(entt::registry& registry,
                                      entt::entity targetEntity,
                                      const std::string& boneName,
                                      glm::mat4& outObjectFromJoint,
                                      std::string& outDiagnostic) {
        if (boneName.empty()) {
            outDiagnostic = "BoneSocket BoneName is empty.";
            return false;
        }
        if (auto* ac = registry.try_get<AnimatorComponent>(targetEntity);
            ac && ac->AnimatorInstance && ac->AnimatorInstance->GetSkeleton()) {
            const auto& skeleton = *ac->AnimatorInstance->GetSkeleton();
            const int boneIdx = skeleton.FindBoneIndex(boneName);
            const auto& globalMats = ac->AnimatorInstance->GetGlobalMatrices();
            if (boneIdx >= 0 && static_cast<size_t>(boneIdx) < globalMats.size()) {
                outObjectFromJoint = globalMats[static_cast<size_t>(boneIdx)];
                return true;
            }
            // Fall back to bind pose if animator has not populated global matrices yet
            if (boneIdx >= 0) {
                std::vector<glm::mat4> bindMats;
                if (skeleton.ComputeBindPoseGlobalTransforms(bindMats) &&
                    static_cast<size_t>(boneIdx) < bindMats.size()) {
                    outObjectFromJoint = bindMats[static_cast<size_t>(boneIdx)];
                    return true;
                }
            }
            outDiagnostic = "BoneSocket target Animator skeleton does not contain bone '" + boneName + "'.";
            return false;
        }
        if (auto* smc = registry.try_get<SkeletalMeshComponent>(targetEntity);
            smc && smc->Mesh && smc->Mesh->GetSkeleton()) {
            const auto& skeleton = *smc->Mesh->GetSkeleton();
            const int boneIdx = skeleton.FindBoneIndex(boneName);
            std::vector<glm::mat4> bindMats;
            if (boneIdx >= 0 && skeleton.ComputeBindPoseGlobalTransforms(bindMats) &&
                static_cast<size_t>(boneIdx) < bindMats.size()) {
                outObjectFromJoint = bindMats[static_cast<size_t>(boneIdx)];
                return true;
            }
            outDiagnostic = "BoneSocket target SkeletalMesh skeleton does not contain bone '" + boneName + "'.";
            return false;
        }
        outDiagnostic = "BoneSocket target entity has neither AnimatorComponent nor SkeletalMeshComponent skeleton.";
        return false;
    }

} // namespace

    void SceneCharacterBridge::OnRuntimeStart(SceneData& scene, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();

        // 1. Kinematic Character Controller Initialization
        if (physicsScene) {
            auto ccView = registry.view<CharacterControllerComponent, TransformComponent>();
            for (auto entityID : ccView) {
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

        // 2. Character VFX Subsystem Initialization
        auto characterVFXView = registry.view<CharacterVFXComponent>();
        for (auto entityID : characterVFXView) {
            auto& cvfx = characterVFXView.get<CharacterVFXComponent>(entityID);
            cvfx.InitRuntime();
        }

        // 3. Particle Emitter AutoPlay Initialization
        auto particleView = registry.view<ParticleEmitterComponent>();
        for (auto entityID : particleView) {
            auto& pec = particleView.get<ParticleEmitterComponent>(entityID);
            pec.Initialize();
            pec.BindPhysicsScene(physicsScene);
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
        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const float dt = fixedDt.GetSeconds();

        auto ccView = registry.view<CharacterControllerComponent, TransformComponent>();
        for (auto entityID : ccView) {
            auto& ccc = ccView.get<CharacterControllerComponent>(entityID);
            auto& tc = ccView.get<TransformComponent>(entityID);

            if (!IsEntityActive(registry, entityID, isRuntime)) {
                ccc.PurgePendingRootMotion();
                continue;
            }

            if (auto* pawnInput = registry.try_get<PawnControlInputComponent>(entityID)) {
                const float yawRad = glm::radians(pawnInput->ControlEulerDeg.y);
                const glm::vec3 forward(std::sin(yawRad), 0.0f, std::cos(yawRad));
                const glm::vec3 right(std::cos(yawRad), 0.0f, -std::sin(yawRad));
                glm::vec3 wish = right * pawnInput->MoveAxis.x + forward * pawnInput->MoveAxis.y;
                if (glm::length(wish) > 1.0f) wish = glm::normalize(wish);
                ccc.MoveDirection = wish;
                ccc.IsRunning = pawnInput->SprintHeld;
                if (pawnInput->JumpRequested) {
                    ccc.JumpRequested = true;
                    pawnInput->JumpRequested = false;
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
                if (dt <= 1e-6f || !ccc.ConsumeRootMotion || !animatorMatches) {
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
                tc.Translation = ccc.RuntimeController->GetPosition();

                if (appliedRootMotion && std::abs(rootMotionYawDelta) > 1e-6f) {
                    const glm::quat yawQ = glm::angleAxis(rootMotionYawDelta, glm::vec3(0.0f, 1.0f, 0.0f));
                    tc.Rotation = glm::normalize(yawQ * tc.Rotation);
                    ccc.RuntimeController->SetRotation(tc.Rotation);
                } else if (ccc.OrientRotationToMovement && glm::length(ccc.MoveDirection) > 0.001f) {
                    const glm::quat targetRot = glm::angleAxis(std::atan2(ccc.MoveDirection.x, ccc.MoveDirection.z), glm::vec3(0.0f, 1.0f, 0.0f));
                    tc.Rotation = glm::slerp(tc.Rotation, targetRot, std::min(1.0f, dt * ccc.TurnSmoothing));
                    ccc.RuntimeController->SetRotation(tc.Rotation);
                }
            }
        }
    }

    void SceneCharacterBridge::OnPostStepSync(SceneData& scene, PhysicsScene* /*physicsScene*/) {
        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();

        // Sync physics telemetry onto AnimatorComponent parameters; VFX runs post-pose/socket in UpdateAnimationAndVFX.
        auto ccView = registry.view<CharacterControllerComponent, TransformComponent>();
        for (auto entityID : ccView) {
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
        auto& registry = scene.GetRegistry();
        auto socketView = registry.view<BoneSocketComponent>();
        std::vector<entt::entity> socketEntities;
        for (auto entityID : socketView) {
            socketEntities.push_back(entityID);
        }
        if (socketEntities.empty()) return;

        std::unordered_map<entt::entity, entt::entity> resolvedTargets;
        resolvedTargets.reserve(socketEntities.size());
        for (entt::entity e : socketEntities) {
            auto& bsc = registry.get<BoneSocketComponent>(e);
            if (!bsc.Enabled) continue;
            resolvedTargets.emplace(e, ResolveSocketTargetEntity(scene, e, bsc));
        }

        // Topological sort across socket dependencies and ancestor chains to detect cycles deterministically
        std::unordered_map<entt::entity, int> visitState; // 0 = unvisited, 1 = visiting, 2 = done
        std::unordered_map<entt::entity, bool> cycleRejected;
        std::vector<entt::entity> evalOrder;
        evalOrder.reserve(socketEntities.size());

        auto dfs = [&](auto& self, entt::entity u) -> bool {
            const auto stateIt = visitState.find(u);
            if (stateIt != visitState.end()) {
                if (stateIt->second == 1) {
                    return false; // cycle detected
                }
                return !cycleRejected[u];
            }
            visitState[u] = 1;

            bool ok = true;
            if (registry.all_of<BoneSocketComponent>(u) && registry.get<BoneSocketComponent>(u).Enabled) {
                const auto tgtIt = resolvedTargets.find(u);
                const entt::entity target = (tgtIt != resolvedTargets.end()) ? tgtIt->second : entt::null;
                if (target == entt::null) {
                    ok = false;
                } else {
                    entt::entity walk = target;
                    std::unordered_set<entt::entity> chainGuard;
                    while (walk != entt::null && registry.valid(walk) && chainGuard.insert(walk).second) {
                        if (registry.all_of<BoneSocketComponent>(walk) && registry.get<BoneSocketComponent>(walk).Enabled) {
                            if (!self(self, walk)) {
                                ok = false;
                                break;
                            }
                        }
                        walk = registry.all_of<HierarchyComponent>(walk)
                            ? registry.get<HierarchyComponent>(walk).Parent
                            : entt::null;
                    }
                }
            }
            if (ok && registry.all_of<HierarchyComponent>(u)) {
                entt::entity walk = registry.get<HierarchyComponent>(u).Parent;
                std::unordered_set<entt::entity> chainGuard;
                while (walk != entt::null && registry.valid(walk) && chainGuard.insert(walk).second) {
                    if (registry.all_of<BoneSocketComponent>(walk) && registry.get<BoneSocketComponent>(walk).Enabled) {
                        if (!self(self, walk)) {
                            ok = false;
                            break;
                        }
                    }
                    walk = registry.all_of<HierarchyComponent>(walk)
                        ? registry.get<HierarchyComponent>(walk).Parent
                        : entt::null;
                }
            }

            visitState[u] = 2;
            cycleRejected[u] = !ok;
            if (ok) {
                evalOrder.push_back(u);
            } else if (registry.all_of<BoneSocketComponent>(u)) {
                auto& bsc = registry.get<BoneSocketComponent>(u);
                if (bsc.BindingDiagnostic.empty()) {
                    bsc.BindingDiagnostic = "BoneSocket rejected cyclic target/hierarchy dependency.";
                }
                bsc.HasValidWorldTransform = false;
            }
            return ok;
        };

        for (entt::entity e : socketEntities) {
            if (registry.get<BoneSocketComponent>(e).Enabled) {
                dfs(dfs, e);
            }
        }

        bool anyUpdated = false;
        for (entt::entity socketEntity : evalOrder) {
            if (!registry.valid(socketEntity) || !registry.all_of<BoneSocketComponent, TransformComponent>(socketEntity)) {
                continue;
            }
            auto& bsc = registry.get<BoneSocketComponent>(socketEntity);
            if (!bsc.Enabled) continue;

            const auto tgtIt = resolvedTargets.find(socketEntity);
            const entt::entity targetEntity = (tgtIt != resolvedTargets.end()) ? tgtIt->second : entt::null;
            if (targetEntity == entt::null || !registry.valid(targetEntity)) {
                continue;
            }

            glm::mat4 objectFromJoint(1.0f);
            std::string diag;
            if (!ExtractObjectFromJointMatrix(registry, targetEntity, bsc.BoneName, objectFromJoint, diag)) {
                bsc.BindingDiagnostic = std::move(diag);
                bsc.HasValidWorldTransform = false;
                continue;
            }

            const glm::mat4 worldFromEntity = scene.RecomputeWorldTransform(targetEntity);
            glm::mat4 worldFromJoint = worldFromEntity * objectFromJoint;
            if (!bsc.InheritScale) {
                worldFromJoint = StripMatrixScale(worldFromJoint);
            }
            const glm::mat4 desiredWorld = worldFromJoint * bsc.GetJointFromSocket() * bsc.GetSocketFromAttachment();
            if (!IsFiniteMatrix(desiredWorld)) {
                bsc.BindingDiagnostic = "BoneSocket computed non-finite transform; keeping fallback transform.";
                bsc.HasValidWorldTransform = false;
                continue;
            }

            auto& tc = registry.get<TransformComponent>(socketEntity);
            glm::mat4 localMat = desiredWorld;
            if (auto* hc = registry.try_get<HierarchyComponent>(socketEntity);
                hc && hc->Parent != entt::null && registry.valid(hc->Parent) && registry.all_of<TransformComponent>(hc->Parent)) {
                const glm::mat4 parentWorld = InheritedParentTransform(scene.RecomputeWorldTransform(hc->Parent), *hc);
                if (std::abs(glm::determinant(parentWorld)) <= 1e-8f) {
                    bsc.BindingDiagnostic = "BoneSocket parent transform is singular; keeping fallback transform.";
                    bsc.HasValidWorldTransform = false;
                    continue;
                }
                localMat = glm::inverse(parentWorld) * desiredWorld;
            }

            glm::vec3 localT(0.0f), localS(1.0f);
            glm::quat localR(1.0f, 0.0f, 0.0f, 0.0f);
            if (!DecomposeTRS(localMat, localT, localR, localS)) {
                bsc.BindingDiagnostic = "BoneSocket local transform has degenerate scale; keeping fallback transform.";
                bsc.HasValidWorldTransform = false;
                continue;
            }

            tc.Translation = localT;
            tc.Rotation = localR;
            tc.Scale = localS;
            tc.LocalMatrix = localMat;
            tc.WorldMatrix = desiredWorld;
            bsc.LastValidWorldTransform = desiredWorld;
            bsc.HasValidWorldTransform = true;
            bsc.BindingDiagnostic.clear();
            anyUpdated = true;
        }

        if (anyUpdated) {
            scene.UpdateWorldTransformsParallel(64);
        }
    }

    void SceneCharacterBridge::UpdateAnimationAndVFX(SceneData& scene, Timestep fixedDt, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const float dt = fixedDt.GetSeconds();
        const bool liveStep = dt > 1e-6f;
        Scene* runtimeScene = scene.GetRuntimeScene();
        const uint64_t tickIndex = (liveStep && runtimeScene) ? runtimeScene->NextFixedTickIndex() : (runtimeScene ? runtimeScene->GetFixedTickIndex() : 0);

        // 0. Clear per-tick animation event buffers cleanly at the start of AnimationVFX phase
        for (auto entityID : registry.view<AnimationEventBufferComponent>()) {
            registry.get<AnimationEventBufferComponent>(entityID).Clear();
        }

        // 1. Evaluate AnimatorComponents and enqueue opt-in 1-tick deferred Root Motion
        auto animView = registry.view<AnimatorComponent>();
        for (auto entityID : animView) {
            if (!IsEntityActive(registry, entityID, isRuntime)) {
                if (auto* ccc = registry.try_get<CharacterControllerComponent>(entityID)) {
                    ccc->PurgePendingRootMotion();
                }
                continue;
            }
            auto& ac = animView.get<AnimatorComponent>(entityID);
            if (!liveStep || !ac.Playing || !ac.AnimatorInstance) {
                if (auto* ccc = registry.try_get<CharacterControllerComponent>(entityID)) {
                    ccc->PurgePendingRootMotion();
                }
                continue;
            }

            ac.Update(dt);
            ac.LastTickIndex = tickIndex;

            const RootMotionDelta rm = ac.AnimatorInstance->ConsumeRootMotionDelta();
            auto* ccc = registry.try_get<CharacterControllerComponent>(entityID);
            if (!ac.ApplyRootMotion) {
                if (ccc) ccc->PurgePendingRootMotion();
                continue;
            }

            if (!ccc) {
                if (ac.BindingDiagnostic.empty() || ac.BindingDiagnostic.rfind("ApplyRootMotion", 0) == 0) {
                    ac.BindingDiagnostic = "ApplyRootMotion enabled, but CharacterControllerComponent is missing on entity.";
                }
                continue;
            }

            if (ac.BindingDiagnostic.rfind("ApplyRootMotion", 0) == 0) {
                ac.BindingDiagnostic.clear();
            }

            if (!ccc->RuntimeController) {
                ccc->PurgePendingRootMotion();
                ccc->RootMotionDiagnostic = "ApplyRootMotion enabled, but CharacterController RuntimeController is unavailable.";
            } else if (!ccc->ConsumeRootMotion) {
                ccc->PurgePendingRootMotion();
                ccc->RootMotionDiagnostic = "ApplyRootMotion queued delta ignored because ConsumeRootMotion is disabled.";
            } else if (rm.HasMotion) {
                ccc->RootMotionDiagnostic.clear();
                ccc->PendingRootMotion.Valid = true;
                ccc->PendingRootMotion.LocalTranslation = rm.LocalTranslation;
                ccc->PendingRootMotion.YawDeltaRadians = rm.YawRadians;
                ccc->PendingRootMotion.SourceDt = dt;
                ccc->PendingRootMotion.SourceTick = tickIndex;
                ccc->PendingRootMotion.AnimatorGeneration = ac.AnimatorInstance->GetInstanceGeneration();
            } else {
                ccc->PurgePendingRootMotion();
                ccc->RootMotionDiagnostic.clear();
            }
        }

        // 2. Two-Bone Foot IK & Bounded Pelvis Offset using filtered PhysicsScene queries
        auto footIKView = registry.view<FootIKComponent, AnimatorComponent>();
        bool anyFootIK = false;
        for (auto entityID : footIKView) {
            (void)entityID;
            anyFootIK = true;
            break;
        }
        if (anyFootIK) {
            scene.UpdateWorldTransformsParallel(64);
            std::vector<BodyID> ignoredBodies;
            for (auto entityID : footIKView) {
                auto& ik = footIKView.get<FootIKComponent>(entityID);
                auto& ac = footIKView.get<AnimatorComponent>(entityID);

                if (!IsEntityActive(registry, entityID, isRuntime) || !ik.Enabled || !ik.Config.Enabled) {
                    ik.RuntimeState.Reset();
                    ik.Diagnostic.clear();
                    continue;
                }
                if (!ac.AnimatorInstance || !ac.AnimatorInstance->GetSkeleton()) {
                    ik.Diagnostic = "FootIK requires AnimatorComponent with a valid Skeleton.";
                    continue;
                }
                if (!physicsScene) {
                    ik.RuntimeState.Reset();
                    ik.Diagnostic = "FootIK fallback: PhysicsScene is unavailable; retaining animated pose.";
                    continue;
                }

                CollectActorIgnoredBodies(registry, entityID, ik, ignoredBodies);

                const glm::mat4 entityWorld = scene.GetWorldTransform(entityID);
                const auto traceFn = [&](const TwoBoneIKChainConfig& chain,
                                         const glm::vec3& rayOriginWorld,
                                         const glm::vec3& rayDirWorld,
                                         float maxDistance,
                                         FootContactSample& outSample) -> bool {
                    RayCastHit hit{};
                    const bool hasHit = chain.SphereRadius > 1e-4f
                        ? physicsScene->SphereCast(rayOriginWorld, chain.SphereRadius, rayDirWorld, maxDistance, hit, 0xFFFFFFFFu, true, BodyID(), ignoredBodies)
                        : physicsScene->CastRay(rayOriginWorld, rayDirWorld, maxDistance, hit, 0xFFFFFFFFu, true, BodyID(), ignoredBodies);
                    if (!hasHit) {
                        return false;
                    }
                    outSample.HasHit = true;
                    outSample.ContactWorldPoint = hit.Position;
                    outSample.ContactWorldNormal = glm::length(hit.Normal) > 1e-5f
                        ? glm::normalize(hit.Normal)
                        : glm::vec3(0.0f, 1.0f, 0.0f);
                    return true;
                };

                ik.Diagnostic.clear();
                std::string ikDiag;
                const bool applied = ac.AnimatorInstance->ApplyPostEvaluationModifier(
                    [&](AnimationPose& ioPose, const Skeleton& skeleton, const std::vector<size_t>& evalOrder) -> bool {
                        return AnimationIKSolver::SolveFootIK(
                            ioPose,
                            skeleton,
                            evalOrder,
                            entityWorld,
                            traceFn,
                            ik.Config,
                            dt,
                            ik.RuntimeState,
                            &ikDiag);
                    });
                if (!applied || !ikDiag.empty()) {
                    ik.Diagnostic = ikDiag.empty() ? "FootIK post-evaluation modifier could not be applied." : ikDiag;
                }
            }
        }

        // 3. Post-pose topological BoneSocket resolution + child hierarchy propagation
        ResolveBoneSockets(scene);

        // 4. Populate AnimationEventBufferComponent & publish to SceneEventBus (skipping preview scenes & paused steps)
        if (liveStep) {
            for (auto entityID : animView) {
                if (!IsEntityActive(registry, entityID, isRuntime)) continue;
                auto& ac = animView.get<AnimatorComponent>(entityID);
                if (!ac.Playing || !ac.AnimatorInstance) continue;

                const auto& events = ac.AnimatorInstance->GetCommittedEvents();
                if (events.empty()) continue;

                auto& buffer = registry.get_or_emplace<AnimationEventBufferComponent>(entityID);
                buffer.Events = events;
                buffer.TickIndex = tickIndex;
                buffer.Overflowed = ac.AnimatorInstance->DidEventsOverflow();

                if (ac.AllowSceneEventDispatch && runtimeScene && !runtimeScene->IsPreviewScene()) {
                    const UUID senderUUID = registry.all_of<IDComponent>(entityID)
                        ? registry.get<IDComponent>(entityID).ID
                        : UUID{ 0 };
                    for (const auto& evt : buffer.Events) {
                        if (evt.EventName.empty()) continue;
                        SceneEvent se;
                        se.Name = evt.EventName;
                        se.SenderUUID = senderUUID;
                        se.TargetUUID = senderUUID;
                        if (!evt.StringParam.empty()) {
                            se.Payload = evt.StringParam;
                        } else if (evt.IntParam != 0) {
                            se.Payload = static_cast<i64>(evt.IntParam);
                        } else if (evt.FloatParam != 0.0f) {
                            se.Payload = static_cast<double>(evt.FloatParam);
                        }
                        runtimeScene->GetEventBus().Publish(std::move(se));
                    }
                }
            }
        }

        // 5. Character VFX Updates (migrated out of OnPostStepSync to receive post-socket pose & true fixedDt)
        if (liveStep) {
            auto cvfxView = registry.view<CharacterVFXComponent, CharacterControllerComponent, TransformComponent>();
            for (auto entityID : cvfxView) {
                if (!IsEntityActive(registry, entityID, isRuntime)) continue;
                auto& cvfx = cvfxView.get<CharacterVFXComponent>(entityID);
                if (!cvfx.Enabled || !cvfx.RuntimeVFX) continue;
                const auto& ccc = cvfxView.get<CharacterControllerComponent>(entityID);
                const auto& tc = cvfxView.get<TransformComponent>(entityID);

                const glm::mat4 worldMat = scene.GetWorldTransform(entityID);
                glm::vec3 worldPos = tc.Translation;
                glm::quat worldRot = tc.Rotation;
                glm::vec3 worldScale(1.0f);
                if (!DecomposeTRS(worldMat, worldPos, worldRot, worldScale)) {
                    worldPos = glm::vec3(worldMat[3]);
                    worldRot = tc.Rotation;
                }
                cvfx.RuntimeVFX->Update(fixedDt, worldPos, worldRot, ccc.Velocity, ccc.IsGrounded, ccc.CurrentSpeed, ccc.GroundNormal);
            }
        }

        // 6. Particle Emitter System Updates (observes resolved BoneSocket world transforms in same fixed tick)
        auto particleUpdateView = registry.view<ParticleEmitterComponent, TransformComponent>();
        for (auto entityID : particleUpdateView) {
            if (!IsEntityActive(registry, entityID, isRuntime)) continue;
            auto& pec = particleUpdateView.get<ParticleEmitterComponent>(entityID);
            if (!pec.Active) continue;

            const glm::mat4 worldMat = scene.GetWorldTransform(entityID);
            const glm::vec3 worldPos = glm::vec3(worldMat[3]);
            glm::vec3 worldScale(glm::length(glm::vec3(worldMat[0])), glm::length(glm::vec3(worldMat[1])), glm::length(glm::vec3(worldMat[2])));
            auto axes = glm::mat3(worldMat);
            for (int a = 0; a < 3; ++a) {
                axes[a] /= std::max(worldScale[a], 0.0001f);
            }
            const glm::quat worldRot = glm::quat_cast(axes);
            pec.BindPhysicsScene(physicsScene);
            pec.Update(dt, worldPos, worldRot, worldScale);
        }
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

        // Stop all Character VFX instances
        auto cvfxStopView = registry.view<CharacterVFXComponent>();
        for (auto entityID : cvfxStopView) {
            auto& cvfx = cvfxStopView.get<CharacterVFXComponent>(entityID);
            cvfx.StopRuntime();
        }

        // Reset particle emitters
        auto pecStopView = registry.view<ParticleEmitterComponent>();
        for (auto entityID : pecStopView) {
            auto& pec = pecStopView.get<ParticleEmitterComponent>(entityID);
            pec.Reset();
            pec.BindPhysicsScene(nullptr);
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

        if (registry.all_of<CharacterVFXComponent>(entityID)) {
            auto& cvfx = registry.get<CharacterVFXComponent>(entityID);
            cvfx.StopRuntime();
        }

        if (registry.all_of<ParticleEmitterComponent>(entityID)) {
            auto& pec = registry.get<ParticleEmitterComponent>(entityID);
            pec.Reset();
            pec.BindPhysicsScene(nullptr);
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
