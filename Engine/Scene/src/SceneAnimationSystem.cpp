#include <Axle/SceneAnimationSystem.hpp>
#include <Axle/SceneData.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/CompiledControllerProgram.hpp>
#include <Axle/AnimationIK.hpp>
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

    glm::mat4 InterpolateMatrixTRS(const glm::mat4& prevMat, const glm::mat4& currMat, float alpha) {
        if (alpha <= 1e-5f) return prevMat;
        if (alpha >= 1.0f - 1e-5f) return currMat;
        glm::vec3 t0(0.0f), t1(0.0f), s0(1.0f), s1(1.0f);
        glm::quat r0(1.0f, 0.0f, 0.0f, 0.0f), r1(1.0f, 0.0f, 0.0f, 0.0f);
        if (!DecomposeTRS(prevMat, t0, r0, s0) || !DecomposeTRS(currMat, t1, r1, s1)) {
            return currMat;
        }
        if (glm::dot(r0, r1) < 0.0f) {
            r1 = -r1;
        }
        const glm::vec3 t = glm::mix(t0, t1, alpha);
        const glm::quat r = glm::normalize(glm::slerp(r0, r1, alpha));
        const glm::vec3 s = glm::mix(s0, s1, alpha);
        return glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(r) * glm::scale(glm::mat4(1.0f), s);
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

    entt::entity ResolveSocketTargetEntityConst(const SceneData& scene,
                                                entt::entity socketEntity,
                                                const BoneSocketComponent& socket,
                                                std::string* outDiag = nullptr) {
        const auto& registry = scene.GetRegistry();
        if (socket.TargetSceneInstanceId != 0 && socket.TargetSceneInstanceId != scene.GetInstanceId()) {
            if (outDiag) *outDiag = "BoneSocket rejected cross-scene target entity.";
            return entt::null;
        }
        if (socket.TargetEntityUUID != 0) {
            Entity target = const_cast<SceneData&>(scene).GetEntityByUUID(socket.TargetEntityUUID);
            if (!target || target.GetSceneData() != &scene) {
                if (outDiag) *outDiag = "BoneSocket target entity UUID not found in owning scene.";
                return entt::null;
            }
            if (static_cast<entt::entity>(target) == socketEntity) {
                if (outDiag) *outDiag = "BoneSocket rejected self-targeting cycle.";
                return entt::null;
            }
            return static_cast<entt::entity>(target);
        }
        if (const auto* hc = registry.try_get<HierarchyComponent>(socketEntity)) {
            if (hc->Parent != entt::null && registry.valid(hc->Parent)) {
                if (hc->Parent == socketEntity) {
                    if (outDiag) *outDiag = "BoneSocket rejected parent self-cycle.";
                    return entt::null;
                }
                return hc->Parent;
            }
        }
        if (outDiag) *outDiag = "BoneSocket has no TargetEntityUUID and no valid parent entity.";
        return entt::null;
    }

    entt::entity ResolveSocketTargetEntity(SceneData& scene,
                                           entt::entity socketEntity,
                                           BoneSocketComponent& socket) {
        std::string diag;
        const entt::entity target = ResolveSocketTargetEntityConst(scene, socketEntity, socket, &diag);
        if (target == entt::null) {
            socket.BindingDiagnostic = std::move(diag);
            socket.HasValidWorldTransform = false;
        }
        return target;
    }

    bool ExtractObjectFromJointMatrix(const entt::registry& registry,
                                      entt::entity targetEntity,
                                      const std::string& boneName,
                                      glm::mat4& outObjectFromJoint,
                                      std::string& outDiagnostic) {
        if (boneName.empty()) {
            outDiagnostic = "BoneSocket BoneName is empty.";
            return false;
        }
        if (const auto* ac = registry.try_get<AnimatorComponent>(targetEntity);
            ac && ac->AnimatorInstance && ac->AnimatorInstance->GetSkeleton()) {
            const auto& skeleton = *ac->AnimatorInstance->GetSkeleton();
            const int boneIdx = skeleton.FindBoneIndex(boneName);
            const auto& globalMats = ac->AnimatorInstance->GetGlobalMatrices();
            if (boneIdx >= 0 && static_cast<size_t>(boneIdx) < globalMats.size()) {
                outObjectFromJoint = globalMats[static_cast<size_t>(boneIdx)];
                return true;
            }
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
        if (const auto* smc = registry.try_get<SkeletalMeshComponent>(targetEntity);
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

    std::vector<PoseEvalScratch>& WorkerScratchStorage() {
        static std::vector<PoseEvalScratch> s_WorkerScratches;
        return s_WorkerScratches;
    }

    std::vector<PoseEvalScratch>& AcquireWorkerScratches(uint32_t& outThreadCount) {
        auto& scratches = WorkerScratchStorage();
        const uint32_t totalThreads = JobSystem::IsInitialized()
            ? std::max<uint32_t>(1u, JobSystem::GetTotalThreadCount())
            : 1u;
        if (scratches.size() < totalThreads) {
            scratches.resize(totalThreads);
        }
        outThreadCount = totalThreads;
        return scratches;
    }

    template<typename Func>
    void RunParallelOrSerialActors(uint32_t count, Func&& func) {
        if (count == 0) return;
        uint32_t threadCount = 1;
        auto& scratches = AcquireWorkerScratches(threadCount);
        if (count > 1 && JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext() && threadCount > 1) {
            JobSystem::ParallelFor(count, [&](uint32_t index, uint32_t threadNum) {
                const uint32_t slot = (threadNum < scratches.size()) ? threadNum : 0u;
                func(index, scratches[slot]);
            }, 1);
        } else {
            for (uint32_t i = 0; i < count; ++i) {
                func(i, scratches[0]);
            }
        }
    }

    bool ResolveSocketTransformRecursive(const SceneData& scene,
                                         entt::entity entity,
                                         float alpha,
                                         std::unordered_set<entt::entity>& visiting,
                                         glm::mat4& outWorldTransform);

    bool ResolveEntityWorldPresentation(const SceneData& scene,
                                        entt::entity entity,
                                        float alpha,
                                        std::unordered_set<entt::entity>& visiting,
                                        glm::mat4& outWorld) {
        const auto& registry = scene.GetRegistry();
        if (!registry.valid(entity)) return false;

        if (const auto* bsc = registry.try_get<BoneSocketComponent>(entity); bsc && bsc->Enabled) {
            return ResolveSocketTransformRecursive(scene, entity, alpha, visiting, outWorld);
        }

        if (const auto* ac = registry.try_get<AnimatorComponent>(entity);
            ac && ac->AnimatorInstance && ac->AnimatorInstance->GetSkeleton()) {
            AnimationPose unusedPose;
            std::vector<glm::mat4> unusedGlobals, unusedSkin;
            return SceneAnimationSystem::SamplePresentationPose(scene, entity, alpha, unusedPose,
                                                                unusedGlobals, unusedSkin, &outWorld);
        }

        if (const auto* hc = registry.try_get<HierarchyComponent>(entity);
            hc && hc->Parent != entt::null && registry.valid(hc->Parent) && registry.all_of<TransformComponent>(entity)) {
            glm::mat4 parentWorld(1.0f);
            if (visiting.find(hc->Parent) == visiting.end() &&
                ResolveEntityWorldPresentation(scene, hc->Parent, alpha, visiting, parentWorld)) {
                outWorld = InheritedParentTransform(parentWorld, *hc) * registry.get<TransformComponent>(entity).GetTransform();
                return true;
            }
        }

        outWorld = scene.GetWorldTransform(entity);
        return true;
    }

    bool ResolveSocketTransformRecursive(const SceneData& scene,
                                         entt::entity socketEntity,
                                         float alpha,
                                         std::unordered_set<entt::entity>& visiting,
                                         glm::mat4& outWorldTransform) {
        const auto& registry = scene.GetRegistry();
        if (!registry.valid(socketEntity)) return false;
        const auto* bsc = registry.try_get<BoneSocketComponent>(socketEntity);
        if (!bsc || !bsc->Enabled || bsc->BoneName.empty()) return false;
        if (!visiting.insert(socketEntity).second) return false;

        const entt::entity targetEntity = ResolveSocketTargetEntityConst(scene, socketEntity, *bsc);
        if (targetEntity == entt::null || !registry.valid(targetEntity)) {
            visiting.erase(socketEntity);
            return false;
        }

        glm::mat4 worldFromEntity(1.0f);
        if (!ResolveEntityWorldPresentation(scene, targetEntity, alpha, visiting, worldFromEntity)) {
            visiting.erase(socketEntity);
            return false;
        }

        glm::mat4 objectFromJoint(1.0f);
        bool gotJoint = false;
        if (const auto* ac = registry.try_get<AnimatorComponent>(targetEntity);
            ac && ac->AnimatorInstance && ac->AnimatorInstance->GetSkeleton()) {
            const auto& skel = *ac->AnimatorInstance->GetSkeleton();
            const int boneIdx = skel.FindBoneIndex(bsc->BoneName);
            if (boneIdx >= 0) {
                AnimationPose presPose;
                std::vector<glm::mat4> presGlobals, presSkins;
                if (SceneAnimationSystem::SamplePresentationPose(scene, targetEntity, alpha, presPose, presGlobals, presSkins) &&
                    static_cast<size_t>(boneIdx) < presGlobals.size()) {
                    objectFromJoint = presGlobals[static_cast<size_t>(boneIdx)];
                    gotJoint = true;
                }
            }
        }
        if (!gotJoint) {
            std::string diag;
            gotJoint = ExtractObjectFromJointMatrix(registry, targetEntity, bsc->BoneName, objectFromJoint, diag);
        }

        visiting.erase(socketEntity);
        if (!gotJoint) return false;

        glm::mat4 worldFromJoint = worldFromEntity * objectFromJoint;
        if (!bsc->InheritScale) {
            worldFromJoint = StripMatrixScale(worldFromJoint);
        }
        outWorldTransform = worldFromJoint * bsc->GetJointFromSocket() * bsc->GetSocketFromAttachment();
        return IsFiniteMatrix(outWorldTransform);
    }

} // namespace

    void SceneAnimationSystem::PreparePrePhysicsTargetPoses(SceneData& scene, Timestep fixedDt) {
        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const float dt = fixedDt.GetSeconds();

        thread_local std::vector<entt::entity> optedIn;
        optedIn.clear();
        for (auto entityID : registry.view<AnimatorComponent>()) {
            auto& ac = registry.get<AnimatorComponent>(entityID);
            ac.PrePhysicsPoseEvaluated = false;
            if (!ac.RequiresPrePhysicsPose) continue;
            if (!IsEntityActive(registry, entityID, isRuntime)) continue;
            if (dt <= 1e-6f || !ac.Playing || !ac.AnimatorInstance) continue;
            optedIn.push_back(entityID);
        }
        if (optedIn.empty()) return;

        std::sort(optedIn.begin(), optedIn.end(), [](entt::entity a, entt::entity b) {
            return static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
        });

        const Scene* runtimeScene = scene.GetRuntimeScene();
        const uint64_t tickIndex = runtimeScene ? runtimeScene->GetFixedTickIndex() : 0;

        const entt::entity* optedInData = optedIn.data();
        RunParallelOrSerialActors(static_cast<uint32_t>(optedIn.size()), [&, optedInData](uint32_t idx, PoseEvalScratch& scratch) {
            const entt::entity e = optedInData[idx];
            auto& ac = registry.get<AnimatorComponent>(e);
            if (ac.AnimatorInstance->GetCompiledProgram() != nullptr) {
                ac.AnimatorInstance->UpdateAndPrune(0.0f, scratch, ac.CurrentLOD);
                ac.AnimatorInstance->ExecuteActiveOps(scratch, ac.ActiveBoneCount);
            } else {
                ac.AnimatorInstance->Update(0.0f);
            }
            ac.PrePhysicsPoseEvaluated = true;
            ac.PrePhysicsTickIndex = tickIndex;
        });
    }

    void SceneAnimationSystem::ResolveBoneSockets(SceneData& scene) {
        auto& registry = scene.GetRegistry();
        auto socketView = registry.view<BoneSocketComponent>();
        if (socketView.size() == 0) return;
        thread_local std::vector<entt::entity> socketEntities;
        socketEntities.clear();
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

        std::unordered_map<entt::entity, int> visitState;
        std::unordered_map<entt::entity, bool> cycleRejected;
        std::vector<entt::entity> evalOrder;
        evalOrder.reserve(socketEntities.size());

        auto dfs = [&](auto& self, entt::entity u) -> bool {
            const auto stateIt = visitState.find(u);
            if (stateIt != visitState.end()) {
                if (stateIt->second == 1) return false;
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
            if (targetEntity == entt::null || !registry.valid(targetEntity)) continue;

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

    void SceneAnimationSystem::ExecuteAnimationVFXPhase(SceneData& scene, Timestep fixedDt, PhysicsScene* physicsScene) {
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

        // Gather all animator entities sorted deterministically by entity ID.
        thread_local std::vector<entt::entity> allAnimators;
        allAnimators.clear();
        for (auto entityID : registry.view<AnimatorComponent>()) {
            allAnimators.push_back(entityID);
        }
        std::sort(allAnimators.begin(), allAnimators.end(), [](entt::entity a, entt::entity b) {
            return static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
        });

        thread_local std::vector<entt::entity> playableActors;
        playableActors.clear();
        playableActors.reserve(allAnimators.size());
        for (entt::entity entityID : allAnimators) {
            if (!IsEntityActive(registry, entityID, isRuntime)) {
                if (auto* ccc = registry.try_get<CharacterControllerComponent>(entityID)) {
                    ccc->PurgePendingRootMotion();
                }
                continue;
            }
            auto& ac = registry.get<AnimatorComponent>(entityID);
            if (!liveStep || !ac.Playing || !ac.AnimatorInstance) {
                if (auto* ccc = registry.try_get<CharacterControllerComponent>(entityID)) {
                    ccc->PurgePendingRootMotion();
                }
                continue;
            }

            // Preserve prior committed frame for presentation lerp before advancing to new tick.
            if (ac.HasPresentationHistory && ac.CurrTickPose.GetBoneCount() > 0) {
                ac.PrevTickPose = ac.CurrTickPose;
                ac.PrevTickCurves = ac.CurrTickCurves;
                ac.PrevTickWorldTransform = ac.CurrTickWorldTransform;
                ac.PrevTickIndex = ac.CurrTickIndex;
            }
            playableActors.push_back(entityID);
        }

        // 1A. Parallel worker-thread Pose Graph VM evaluation across active playable actors
        const entt::entity* playableData = playableActors.data();
        RunParallelOrSerialActors(static_cast<uint32_t>(playableActors.size()), [&, playableData](uint32_t idx, PoseEvalScratch& scratch) {
            const entt::entity entityID = playableData[idx];
            auto& ac = registry.get<AnimatorComponent>(entityID);
            if (ac.AnimatorInstance->GetCompiledProgram() != nullptr) {
                ac.AnimatorInstance->UpdateAndPrune(dt * ac.PlaybackSpeed, scratch, ac.CurrentLOD);
                ac.AnimatorInstance->ExecuteActiveOps(scratch, ac.ActiveBoneCount);
            } else {
                ac.AnimatorInstance->Update(dt * ac.PlaybackSpeed);
            }
            ac.LastTickIndex = tickIndex;
        });

        // 1B. Sequential root-motion queue handoff on Scene thread
        for (entt::entity entityID : playableActors) {
            auto& ac = registry.get<AnimatorComponent>(entityID);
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
        thread_local std::vector<entt::entity> ikEntities;
        ikEntities.clear();
        for (auto entityID : registry.view<FootIKComponent, AnimatorComponent>()) {
            ikEntities.push_back(entityID);
        }
        if (!ikEntities.empty()) {
            std::sort(ikEntities.begin(), ikEntities.end(), [](entt::entity a, entt::entity b) {
                return static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
            });
            scene.UpdateWorldTransformsParallel(64);
            std::vector<BodyID> ignoredBodies;
            for (entt::entity entityID : ikEntities) {
                auto& ik = registry.get<FootIKComponent>(entityID);
                auto& ac = registry.get<AnimatorComponent>(entityID);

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

        // 2B. Commit finalized CurrTickPose / Curves / WorldTransform double-buffer for presentation interpolation
        scene.UpdateWorldTransformsParallel(64);
        for (entt::entity entityID : playableActors) {
            auto& ac = registry.get<AnimatorComponent>(entityID);
            if (!ac.AnimatorInstance) continue;

            ac.CurrTickPose = ac.AnimatorInstance->GetCurrentPose();
            if (ac.AnimatorInstance->GetSkeleton()) {
                ac.CurrTickPose.BindSkeleton(*ac.AnimatorInstance->GetSkeleton());
            }
            ac.CurrTickCurves = ac.AnimatorInstance->GetCurveValues();
            ac.CurrTickWorldTransform = scene.GetWorldTransform(entityID);
            ac.CurrTickIndex = tickIndex;

            const uint32_t instGen = ac.AnimatorInstance->GetInstanceGeneration();
            const bool genChanged = (ac.PoseGeneration != instGen);
            const bool rigChanged = (ac.PrevTickPose.GetBoneCount() != ac.CurrTickPose.GetBoneCount()) ||
                                    (ac.PrevTickPose.GetSkeletonBinding() != ac.CurrTickPose.GetSkeletonBinding());
            if (!ac.HasPresentationHistory || genChanged || rigChanged) {
                if (genChanged || rigChanged) {
                    ++ac.ContinuityEpoch;
                }
                ac.PrevTickPose = ac.CurrTickPose;
                ac.PrevTickCurves = ac.CurrTickCurves;
                ac.PrevTickWorldTransform = ac.CurrTickWorldTransform;
                ac.PrevTickIndex = ac.CurrTickIndex;
                ac.PoseGeneration = instGen;
                ac.HasPresentationHistory = true;
            }
        }

        // 3. Post-pose topological BoneSocket resolution + child hierarchy propagation
        ResolveBoneSockets(scene);

        // 4. Populate AnimationEventBufferComponent & publish to SceneEventBus in ascending entity order
        if (liveStep) {
            for (entt::entity entityID : playableActors) {
                auto& ac = registry.get<AnimatorComponent>(entityID);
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

        // 5. Character VFX Updates (receives post-socket pose & true fixedDt)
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

    bool SceneAnimationSystem::SamplePresentationPose(const SceneData& scene,
                                                      entt::entity entity,
                                                      float alpha,
                                                      AnimationPose& outPose,
                                                      std::vector<glm::mat4>& outGlobalMatrices,
                                                      std::vector<glm::mat4>& outSkinningMatrices,
                                                      glm::mat4* outWorldTransform) {
        const auto& registry = scene.GetRegistry();
        if (!registry.valid(entity)) return false;
        const auto* ac = registry.try_get<AnimatorComponent>(entity);
        if (!ac || !ac->AnimatorInstance || !ac->AnimatorInstance->GetSkeleton()) return false;
        const auto& skel = *ac->AnimatorInstance->GetSkeleton();
        const size_t boneCount = skel.GetBoneCount();
        if (boneCount == 0) return false;

        const float clampedAlpha = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 1.0f;
        const bool canLerp = ac->HasPresentationHistory &&
            ac->CurrTickPose.GetBoneCount() == boneCount &&
            ac->PrevTickPose.GetBoneCount() == boneCount &&
            ac->CurrTickPose.GetSkeletonBinding() == &skel &&
            ac->PrevTickPose.GetSkeletonBinding() == &skel &&
            ac->PoseGeneration == ac->AnimatorInstance->GetInstanceGeneration();

        if (!canLerp) {
            outPose = ac->AnimatorInstance->GetCurrentPose();
            if (outPose.GetBoneCount() != boneCount) {
                outPose.InitFromSkeletonBindPose(skel);
            }
            outPose.BindSkeleton(skel);
            outGlobalMatrices = ac->AnimatorInstance->GetGlobalMatrices();
            outSkinningMatrices = ac->AnimatorInstance->GetSkinningMatrices();
            if (outGlobalMatrices.size() != boneCount) {
                outPose.ComputeGlobalMatrices(skel, outGlobalMatrices);
                outPose.ComputeSkinningMatrices(skel, outSkinningMatrices);
            }
            if (outWorldTransform) {
                *outWorldTransform = scene.GetWorldTransform(entity);
            }
            return true;
        }

        if (clampedAlpha <= 1e-5f) {
            outPose = ac->PrevTickPose;
            if (outWorldTransform) *outWorldTransform = ac->PrevTickWorldTransform;
        } else if (clampedAlpha >= 1.0f - 1e-5f) {
            outPose = ac->CurrTickPose;
            if (outWorldTransform) *outWorldTransform = ac->CurrTickWorldTransform;
        } else {
            if (!AnimationPose::Blend(ac->PrevTickPose, ac->CurrTickPose, clampedAlpha, outPose)) {
                outPose = ac->CurrTickPose;
            }
            if (outWorldTransform) {
                *outWorldTransform = InterpolateMatrixTRS(ac->PrevTickWorldTransform, ac->CurrTickWorldTransform, clampedAlpha);
            }
        }

        outPose.BindSkeleton(skel);
        if (skel.IsTopologicallyOrdered()) {
            outPose.ComputeLinearGlobalMatrices(skel, ac->ActiveBoneCount, outGlobalMatrices);
        } else {
            outPose.ComputeGlobalMatrices(skel, outGlobalMatrices);
        }
        const size_t evalCount = (ac->ActiveBoneCount == 0 || ac->ActiveBoneCount > boneCount)
            ? boneCount : static_cast<size_t>(ac->ActiveBoneCount);
        outSkinningMatrices.assign(boneCount, glm::mat4(1.0f));
        const auto& bones = skel.GetBones();
        for (size_t b = 0; b < evalCount; ++b) {
            outSkinningMatrices[b] = outGlobalMatrices[b] * bones[b].InverseBindMatrix;
        }
        return true;
    }

    bool SceneAnimationSystem::ResolvePresentationSocketTransform(const SceneData& scene,
                                                                  entt::entity socketEntity,
                                                                  float alpha,
                                                                  glm::mat4& outWorldTransform) {
        const float clampedAlpha = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 1.0f;
        std::unordered_set<entt::entity> visiting;
        return ResolveSocketTransformRecursive(scene, socketEntity, clampedAlpha, visiting, outWorldTransform);
    }

    WorkerPoseScratchStats SceneAnimationSystem::GetWorkerScratchStats() {
        WorkerPoseScratchStats stats{};
        const auto& scratches = WorkerScratchStorage();
        stats.ThreadSlotCount = static_cast<uint32_t>(scratches.size());
        for (const auto& scratch : scratches) {
            stats.TotalRegisterCount += scratch.Registers.size();
            for (const auto& reg : scratch.Registers) {
                const size_t regBones = reg.Pose.Transforms.capacity();
                stats.TotalBoneCapacity += regBones;
                stats.EstimatedBytes += regBones * sizeof(BoneTransform) + reg.Curves.capacity() * sizeof(float);
            }
            for (const auto& bp : scratch.BlendPoses) {
                const size_t bpBones = bp.Transforms.capacity();
                stats.TotalBoneCapacity += bpBones;
                stats.EstimatedBytes += bpBones * sizeof(BoneTransform);
            }
            for (const auto& bc : scratch.BlendCurves) {
                stats.EstimatedBytes += bc.capacity() * sizeof(float);
            }
            stats.EstimatedBytes += scratch.ScratchGlobals.capacity() * sizeof(glm::mat4);
            stats.EstimatedBytes += scratch.ActiveOps.capacity() * sizeof(uint8_t);
        }
        return stats;
    }

}
