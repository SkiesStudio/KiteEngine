#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSignificance.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsJoltInterop.hpp>
#include <Kite/ScenePhysicsQueries.hpp>
#include <Kite/SceneRagdollBridge.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/AnimationIK.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite {
namespace {

    std::atomic<bool> s_ForceSerialFootIKForTests{ false };

    struct FootIKWorkItem {
        FootIKComponent* IK = nullptr;
        AnimatorComponent* AC = nullptr;
        glm::mat4 EntityWorld{ 1.0f };
        std::vector<PhysicsBodyHandle> IgnoredBodies;
        bool Applied = false;
        std::string Diag;
    };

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

    int ResolveCachedBoneIndexConst(const Skeleton& skeleton,
                                    entt::entity targetEntity,
                                    const std::string& boneName,
                                    const BoneSocketComponent* socketCache) {
        if (boneName.empty()) return -1;
        const std::uintptr_t skelPtr = reinterpret_cast<std::uintptr_t>(&skeleton);
        const uint64_t skelHash = skeleton.GetStructureHash();
        const uint64_t targetKey = static_cast<uint64_t>(static_cast<uint32_t>(targetEntity)) + 1ull;
        const auto& bones = skeleton.GetBones();
        if (socketCache &&
            socketCache->CachedBoneIndex >= 0 &&
            static_cast<size_t>(socketCache->CachedBoneIndex) < bones.size() &&
            socketCache->CachedSkeletonPtr == skelPtr &&
            socketCache->CachedRigStructureHash == skelHash &&
            socketCache->CachedTargetEntityKey == targetKey &&
            socketCache->CachedBoneName == boneName &&
            bones[static_cast<size_t>(socketCache->CachedBoneIndex)].Name == boneName) {
            return socketCache->CachedBoneIndex;
        }
        return skeleton.FindBoneIndex(boneName);
    }

    int ResolveAndCacheBoneIndex(const Skeleton& skeleton,
                                 entt::entity targetEntity,
                                 const std::string& boneName,
                                 BoneSocketComponent* socketCache) {
        if (boneName.empty()) {
            if (socketCache) socketCache->InvalidateBoneCache();
            return -1;
        }
        const std::uintptr_t skelPtr = reinterpret_cast<std::uintptr_t>(&skeleton);
        const uint64_t skelHash = skeleton.GetStructureHash();
        const uint64_t targetKey = static_cast<uint64_t>(static_cast<uint32_t>(targetEntity)) + 1ull;
        const auto& bones = skeleton.GetBones();
        if (socketCache &&
            socketCache->CachedBoneIndex >= 0 &&
            static_cast<size_t>(socketCache->CachedBoneIndex) < bones.size() &&
            socketCache->CachedSkeletonPtr == skelPtr &&
            socketCache->CachedRigStructureHash == skelHash &&
            socketCache->CachedTargetEntityKey == targetKey &&
            socketCache->CachedBoneName == boneName &&
            bones[static_cast<size_t>(socketCache->CachedBoneIndex)].Name == boneName) {
            return socketCache->CachedBoneIndex;
        }

        const int resolved = skeleton.FindBoneIndex(boneName);
        if (socketCache) {
            if (resolved >= 0) {
                socketCache->CachedBoneIndex = resolved;
                socketCache->CachedRigStructureHash = skelHash;
                socketCache->CachedSkeletonPtr = skelPtr;
                socketCache->CachedTargetEntityKey = targetKey;
                socketCache->CachedBoneName = boneName;
                socketCache->HasCachedBindPose = false;
            } else {
                socketCache->InvalidateBoneCache();
            }
        }
        return resolved;
    }

    bool ExtractObjectFromJointMatrix(const entt::registry& registry,
                                      entt::entity targetEntity,
                                      const std::string& boneName,
                                      glm::mat4& outObjectFromJoint,
                                      std::string& outDiagnostic,
                                      BoneSocketComponent* socketCache = nullptr) {
        if (boneName.empty()) {
            if (socketCache) socketCache->InvalidateBoneCache();
            outDiagnostic = "BoneSocket BoneName is empty.";
            return false;
        }
        if (const auto* ac = registry.try_get<AnimatorComponent>(targetEntity);
            ac && ac->AnimatorInstance && ac->AnimatorInstance->GetSkeleton()) {
            const auto& skeleton = *ac->AnimatorInstance->GetSkeleton();
            const int boneIdx = ResolveAndCacheBoneIndex(skeleton, targetEntity, boneName, socketCache);
            const auto& globalMats = ac->AnimatorInstance->GetGlobalMatrices();
            if (boneIdx >= 0 && static_cast<size_t>(boneIdx) < globalMats.size()) {
                outObjectFromJoint = globalMats[static_cast<size_t>(boneIdx)];
                return true;
            }
            if (boneIdx >= 0) {
                if (socketCache && socketCache->HasCachedBindPose) {
                    outObjectFromJoint = socketCache->CachedBindPoseObjectFromJoint;
                    return true;
                }
                std::vector<glm::mat4> bindMats;
                if (skeleton.ComputeBindPoseGlobalTransforms(bindMats) &&
                    static_cast<size_t>(boneIdx) < bindMats.size()) {
                    outObjectFromJoint = bindMats[static_cast<size_t>(boneIdx)];
                    if (socketCache) {
                        socketCache->CachedBindPoseObjectFromJoint = outObjectFromJoint;
                        socketCache->HasCachedBindPose = true;
                    }
                    return true;
                }
            }
            outDiagnostic = "BoneSocket target Animator skeleton does not contain bone '" + boneName + "'.";
            return false;
        }
        if (const auto* smc = registry.try_get<SkeletalMeshComponent>(targetEntity);
            smc && smc->Mesh && smc->Mesh->GetSkeleton()) {
            const auto& skeleton = *smc->Mesh->GetSkeleton();
            const int boneIdx = ResolveAndCacheBoneIndex(skeleton, targetEntity, boneName, socketCache);
            if (boneIdx >= 0) {
                if (socketCache && socketCache->HasCachedBindPose) {
                    outObjectFromJoint = socketCache->CachedBindPoseObjectFromJoint;
                    return true;
                }
                std::vector<glm::mat4> bindMats;
                if (skeleton.ComputeBindPoseGlobalTransforms(bindMats) &&
                    static_cast<size_t>(boneIdx) < bindMats.size()) {
                    outObjectFromJoint = bindMats[static_cast<size_t>(boneIdx)];
                    if (socketCache) {
                        socketCache->CachedBindPoseObjectFromJoint = outObjectFromJoint;
                        socketCache->HasCachedBindPose = true;
                    }
                    return true;
                }
            }
            outDiagnostic = "BoneSocket target SkeletalMesh skeleton does not contain bone '" + boneName + "'.";
            return false;
        }
        if (socketCache) socketCache->InvalidateBoneCache();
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
            if (const auto* cached = SceneAnimationSystem::GetOrSamplePresentationPose(scene, entity, alpha)) {
                outWorld = cached->WorldTransform;
                return true;
            }
            return false;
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
            const int boneIdx = ResolveCachedBoneIndexConst(skel, targetEntity, bsc->BoneName, bsc);
            if (boneIdx >= 0) {
                const auto* cached = SceneAnimationSystem::GetOrSamplePresentationPose(scene, targetEntity, alpha);
                if (cached && static_cast<size_t>(boneIdx) < cached->GlobalMatrices.size()) {
                    objectFromJoint = cached->GlobalMatrices[static_cast<size_t>(boneIdx)];
                    gotJoint = true;
                }
            }
        }
        if (!gotJoint) {
            if (bsc->HasCachedBindPose &&
                bsc->CachedBoneIndex >= 0 &&
                bsc->CachedTargetEntityKey == static_cast<uint64_t>(static_cast<uint32_t>(targetEntity)) + 1ull &&
                bsc->CachedBoneName == bsc->BoneName) {
                const Skeleton* activeSkel = nullptr;
                if (const auto* ac = registry.try_get<AnimatorComponent>(targetEntity);
                    ac && ac->AnimatorInstance && ac->AnimatorInstance->GetSkeleton()) {
                    activeSkel = ac->AnimatorInstance->GetSkeleton().get();
                } else if (const auto* smc = registry.try_get<SkeletalMeshComponent>(targetEntity);
                    smc && smc->Mesh && smc->Mesh->GetSkeleton()) {
                    activeSkel = smc->Mesh->GetSkeleton().get();
                }
                if (activeSkel &&
                    bsc->CachedSkeletonPtr == reinterpret_cast<std::uintptr_t>(activeSkel) &&
                    bsc->CachedRigStructureHash == activeSkel->GetStructureHash()) {
                    objectFromJoint = bsc->CachedBindPoseObjectFromJoint;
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
            if (!ExtractObjectFromJointMatrix(registry, targetEntity, bsc.BoneName, objectFromJoint, diag, &bsc)) {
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

            scene.SetLocalTransform(socketEntity, localT, localR, localS);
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
        const auto* activeTick = runtimeScene ? runtimeScene->GetActiveFixedTickContext() : nullptr;
        const uint64_t tickIndex = activeTick ? activeTick->TickIndex :
            (runtimeScene ? runtimeScene->GetLastCommittedTickId() : 0);

        // 0. Clear per-tick animation event buffers cleanly at the start of AnimationVFX phase
        for (auto entityID : registry.view<AnimationEventBufferComponent>()) {
            registry.get<AnimationEventBufferComponent>(entityID).Clear();
        }

        // Pre-collect active BoneSocketComponent targets and required socket bone names.
        thread_local std::unordered_set<entt::entity> protectedSocketTargets;
        thread_local std::unordered_map<entt::entity, std::vector<std::string>> socketBonesByTarget;
        protectedSocketTargets.clear();
        socketBonesByTarget.clear();
        for (auto socketEntity : registry.view<BoneSocketComponent>()) {
            const auto& socket = registry.get<BoneSocketComponent>(socketEntity);
            if (!socket.Enabled) continue;
            const entt::entity target = ResolveSocketTargetEntityConst(scene, socketEntity, socket);
            if (target != entt::null) {
                protectedSocketTargets.insert(target);
                if (!socket.BoneName.empty()) {
                    socketBonesByTarget[target].push_back(socket.BoneName);
                }
            }
        }

        // Gather eligible animator entities sorted deterministically by entity ID.
        thread_local std::vector<entt::entity> allAnimators;
        allAnimators.clear();
        for (auto entityID : registry.view<AnimatorComponent>()) {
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
            if (runtimeScene && runtimeScene->IsSimulationDormant(entityID) && ac.HasPresentationHistory) {
                const auto* footIK = registry.try_get<FootIKComponent>(entityID);
                const bool hasFootIK = footIK && footIK->Enabled && footIK->Config.Enabled;
                const bool protectedDormant = ac.ApplyRootMotion || ac.RequiresPrePhysicsPose ||
                    hasFootIK || protectedSocketTargets.contains(entityID);
                if (!protectedDormant) {
                    if (auto* ccc = registry.try_get<CharacterControllerComponent>(entityID)) {
                        ccc->PurgePendingRootMotion();
                    }
                    ++ac.SkippedPoseEvalCount;
                    continue;
                }
            }
            allAnimators.push_back(entityID);
        }
        std::sort(allAnimators.begin(), allAnimators.end(), [](entt::entity a, entt::entity b) {
            return static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
        });

        auto hashMix = [](uint64_t& h, uint64_t v) {
            h ^= v;
            h *= 1099511628211ull;
        };
        auto hashStr = [&](uint64_t& h, const std::string& s) {
            hashMix(h, static_cast<uint64_t>(s.size()));
            for (unsigned char c : s) hashMix(h, c);
        };

        const AnimationPresentationCameraHint camHint = runtimeScene
            ? runtimeScene->GetAnimationPresentationCameraHint()
            : AnimationPresentationCameraHint{};
        const AnimationPresentationQualitySettings camSettings = runtimeScene
            ? runtimeScene->GetAnimationPresentationQualitySettings()
            : AnimationPresentationQualitySettings{};

        thread_local std::vector<entt::entity> playableActors;
        thread_local std::vector<uint8_t> playableEvalPose;
        playableActors.clear();
        playableEvalPose.clear();
        playableActors.reserve(allAnimators.size());
        playableEvalPose.reserve(allAnimators.size());
        for (entt::entity entityID : allAnimators) {
            auto& ac = registry.get<AnimatorComponent>(entityID);
            const auto* policy = registry.try_get<SimulationPolicyComponent>(entityID);
            const auto skel = ac.AnimatorInstance->GetSkeleton();
            const bool camQualityEligible = camHint.Valid && (ac.UseCameraPresentationLOD ||
                (policy && policy->OptIn && policy->AllowThrottle && !policy->PinnedFullRate));

            uint32_t camInterval = 1u;
            float camBoneFrac = 1.0f;
            float projectedScreenFrac = 1.0f;
            if (camQualityEligible) {
                const glm::mat4 worldM = scene.GetWorldTransform(entityID);
                const glm::vec3 actorPos(worldM[3]);
                const float maxScale = std::max({
                    glm::length(glm::vec3(worldM[0])),
                    glm::length(glm::vec3(worldM[1])),
                    glm::length(glm::vec3(worldM[2])),
                    0.01f
                });
                float rigRadius = camSettings.DefaultRigRadiusMeters * maxScale;
                if (const auto* skm = registry.try_get<SkeletalMeshComponent>(entityID); skm && skm->Mesh) {
                    const float meshExtent = glm::length(skm->Mesh->GetBoundsMax() - skm->Mesh->GetBoundsMin());
                    if (std::isfinite(meshExtent) && meshExtent > 0.05f) {
                        rigRadius = 0.5f * meshExtent * maxScale;
                    }
                }
                const glm::vec3 toActor = actorPos - camHint.Position;
                const float dist = glm::length(toActor);
                const float forwardDist = glm::dot(toActor, camHint.Forward);
                const bool behindCamera = (dist > rigRadius * 1.5f) && (forwardDist < -rigRadius);
                const float halfFovRad = glm::radians(std::clamp(camHint.VerticalFovDegrees, 5.0f, 165.0f) * 0.5f);
                const float tanHalfFov = std::max(0.05f, std::tan(halfFovRad));
                projectedScreenFrac = behindCamera
                    ? 0.0f
                    : std::clamp(rigRadius / (std::max(dist, 0.25f) * tanHalfFov), 0.0f, 1.0f);

                if (behindCamera || projectedScreenFrac < camSettings.FarScreenFraction) {
                    camInterval = std::max(1u, camSettings.OffscreenPoseIntervalTicks);
                    camBoneFrac = camSettings.MinBoneFractionVeryFar;
                } else if (projectedScreenFrac < camSettings.MidScreenFraction) {
                    camInterval = 4u;
                    camBoneFrac = camSettings.MinBoneFractionFar;
                } else if (projectedScreenFrac < camSettings.NearScreenFraction) {
                    camInterval = 2u;
                    camBoneFrac = camSettings.MinBoneFractionMid;
                }
            }

            uint32_t effectiveActiveBoneCount = ac.ActiveBoneCount;
            if (effectiveActiveBoneCount == 0 && skel && skel->GetBoneCount() > 0) {
                if (const auto* skm = registry.try_get<SkeletalMeshComponent>(entityID); skm && skm->Mesh) {
                    const uint32_t reqLod = (skm->ForcedLOD >= 0)
                        ? static_cast<uint32_t>(skm->ForcedLOD)
                        : static_cast<uint32_t>(ac.CurrentLOD);
                    const auto resolvedLod = skm->Mesh->ResolveLODLevel(reqLod);
                    if (resolvedLod.CompactPrefixPalette &&
                        resolvedLod.ActiveBoneCount > 0 &&
                        resolvedLod.ActiveBoneCount < skel->GetBoneCount()) {
                        effectiveActiveBoneCount = resolvedLod.ActiveBoneCount;
                    }
                }
            }
            if (effectiveActiveBoneCount == 0 && camQualityEligible && skel && skel->GetBoneCount() > 0 && camBoneFrac < 0.999f) {
                const uint32_t target = std::max(
                    camSettings.MinActiveBones,
                    static_cast<uint32_t>(std::ceil(static_cast<float>(skel->GetBoneCount()) * camBoneFrac)));
                effectiveActiveBoneCount = (target < skel->GetBoneCount()) ? target : 0u;
            }
            ac.ResolvedActiveBoneCount = effectiveActiveBoneCount;
            ac.LastProjectedScreenFraction = projectedScreenFrac;

            if (skel && skel->GetBoneCount() > 0) {
                const auto* footIK = registry.try_get<FootIKComponent>(entityID);
                const bool hasFootIK = footIK && footIK->Enabled && footIK->Config.Enabled;
                const auto sockIt = socketBonesByTarget.find(entityID);

                uint64_t inputHash = 14695981039346656037ull;
                hashMix(inputHash, reinterpret_cast<uint64_t>(skel.get()));
                hashMix(inputHash, static_cast<uint64_t>(skel->GetBoneCount()));
                hashMix(inputHash, static_cast<uint64_t>(effectiveActiveBoneCount));
                hashMix(inputHash, ac.ApplyRootMotion ? 1ull : 0ull);
                hashMix(inputHash, hasFootIK ? 1ull : 0ull);
                if (hasFootIK) {
                    hashStr(inputHash, footIK->Config.PelvisBoneName);
                    for (const auto& chain : footIK->Config.Feet) {
                        hashStr(inputHash, chain.HipBoneName);
                        hashStr(inputHash, chain.KneeBoneName);
                        hashStr(inputHash, chain.AnkleBoneName);
                    }
                }
                if (sockIt != socketBonesByTarget.end()) {
                    for (const auto& bn : sockIt->second) hashStr(inputHash, bn);
                }
                for (const auto& bn : ac.RequiredBoneNames) hashStr(inputHash, bn);
                if (inputHash == 0) inputHash = 1ull;

                if (ac.CachedLODInputHash != inputHash || !ac.ActiveLODPlan.IsValidFor(skel->GetBoneCount())) {
                    std::vector<uint32_t> requiredBones;
                    auto addBoneName = [&](const std::string& name) {
                        if (name.empty()) return;
                        const int idx = skel->FindBoneIndex(name);
                        if (idx >= 0) requiredBones.push_back(static_cast<uint32_t>(idx));
                    };
                    if (hasFootIK) {
                        addBoneName(footIK->Config.PelvisBoneName);
                        for (const auto& chain : footIK->Config.Feet) {
                            addBoneName(chain.HipBoneName);
                            addBoneName(chain.KneeBoneName);
                            addBoneName(chain.AnkleBoneName);
                        }
                    }
                    if (sockIt != socketBonesByTarget.end()) {
                        for (const auto& bn : sockIt->second) addBoneName(bn);
                    }
                    for (const auto& bn : ac.RequiredBoneNames) addBoneName(bn);
                    if (ac.ApplyRootMotion && ac.AnimatorInstance->GetCompiledProgram()) {
                        for (const auto& clipEntry : ac.AnimatorInstance->GetCompiledProgram()->Clips) {
                            if (clipEntry.LocomotionBoneIndex >= 0) {
                                requiredBones.push_back(static_cast<uint32_t>(clipEntry.LocomotionBoneIndex));
                            }
                        }
                    }
                    skel->BuildPrefixBoneLODPlan(effectiveActiveBoneCount, requiredBones, ac.ActiveLODPlan);
                    ac.CachedLODInputHash = inputHash;
                }
            }

            uint32_t poseInterval = ac.PresentationPoseIntervalTicks;
            if (poseInterval == 0) {
                uint32_t policyInterval = 1u;
                if (runtimeScene && policy && policy->OptIn && policy->AllowThrottle && !policy->PinnedFullRate) {
                    policyInterval = std::max(1u, runtimeScene->GetSimulationDecision(entityID).IntervalTicks);
                }
                poseInterval = std::max(policyInterval, camInterval);
            }
            ac.ResolvedPoseIntervalTicks = std::max(1u, poseInterval);
            const bool hasFootIK = registry.all_of<FootIKComponent>(entityID) &&
                registry.get<FootIKComponent>(entityID).Enabled &&
                registry.get<FootIKComponent>(entityID).Config.Enabled;
            const bool protectedActor = !ac.AnimatorInstance->GetCompiledProgram() ||
                ac.RequiresPrePhysicsPose || hasFootIK ||
                protectedSocketTargets.contains(entityID) ||
                !ac.HasPresentationHistory || ac.LastPoseEvalTick == 0 ||
                ac.PoseGeneration != ac.AnimatorInstance->GetInstanceGeneration();
            const bool evalPose = protectedActor || poseInterval <= 1 || tickIndex <= ac.LastPoseEvalTick ||
                (tickIndex - ac.LastPoseEvalTick) >= static_cast<uint64_t>(poseInterval);

            // Preserve prior committed pose before advancing to new pose eval tick.
            if (evalPose && ac.HasPresentationHistory && ac.CurrTickPose.GetBoneCount() > 0) {
                ac.PrevTickPose = ac.CurrTickPose;
                ac.PrevTickCurves = ac.CurrTickCurves;
                ac.PrevTickWorldTransform = ac.CurrTickWorldTransform;
                ac.PrevTickIndex = ac.CurrTickIndex;
                ac.PrevLODLayoutHash = ac.CurrLODLayoutHash;
            }
            playableActors.push_back(entityID);
            playableEvalPose.push_back(evalPose ? 1u : 0u);
        }

        // 1A. Parallel worker-thread Pose Graph VM evaluation across active playable actors
        const entt::entity* playableData = playableActors.data();
        const uint8_t* evalPoseData = playableEvalPose.data();
        RunParallelOrSerialActors(static_cast<uint32_t>(playableActors.size()), [&, playableData, evalPoseData](uint32_t idx, PoseEvalScratch& scratch) {
            const entt::entity entityID = playableData[idx];
            auto& ac = registry.get<AnimatorComponent>(entityID);
            if (ac.AnimatorInstance->GetCompiledProgram() != nullptr) {
                ac.AnimatorInstance->UpdateAndPrune(dt * ac.PlaybackSpeed, scratch, ac.CurrentLOD);
                if (evalPoseData[idx]) {
                    const BoneLODPlan* plan = ac.ActiveLODPlan.TotalBoneCount > 0 ? &ac.ActiveLODPlan : nullptr;
                    ac.AnimatorInstance->ExecuteActiveOps(scratch, ac.ResolvedActiveBoneCount, plan);
                    ++ac.ExecutedPoseEvalCount;
                } else {
                    ac.AnimatorInstance->SampleActiveCurvesOnly(scratch);
                    ++ac.SkippedPoseEvalCount;
                }
            } else {
                ac.AnimatorInstance->Update(dt * ac.PlaybackSpeed);
                ++ac.ExecutedPoseEvalCount;
            }
            ac.LastTickIndex = tickIndex;
        });

        // 1B. Sequential root-motion queue handoff on Scene thread
        for (entt::entity entityID : playableActors) {
            auto& ac = registry.get<AnimatorComponent>(entityID);
            const RootMotionDelta rm = ac.AnimatorInstance->ConsumeRootMotionDelta();
            auto* ccc = registry.try_get<CharacterControllerComponent>(entityID);
            if (!ac.ApplyRootMotion || SceneRagdollBridge::IsEntityDrivenByFullRagdoll(scene, entityID)) {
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
            } else if (rm.HasMotion && activeTick) {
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

        // 2. Two-Bone Foot IK & Bounded Pelvis Offset using 3-phase parallel PhysicsScene queries
        thread_local std::vector<entt::entity> ikEntities;
        thread_local std::vector<FootIKWorkItem> ikWorkItems;
        ikEntities.clear();
        for (auto entityID : registry.view<FootIKComponent, AnimatorComponent>()) {
            ikEntities.push_back(entityID);
        }
        if (!ikEntities.empty()) {
            std::sort(ikEntities.begin(), ikEntities.end(), [](entt::entity a, entt::entity b) {
                return static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
            });
            scene.UpdateWorldTransformsParallel(64);
            ikWorkItems.clear();
            ikWorkItems.reserve(ikEntities.size());

            // Phase 1 (Main thread): validate eligibility and pre-collect hierarchy ignored bodies.
            for (entt::entity entityID : ikEntities) {
                auto& ik = registry.get<FootIKComponent>(entityID);
                auto& ac = registry.get<AnimatorComponent>(entityID);

                if (!IsEntityActive(registry, entityID, isRuntime) || !ik.Enabled || !ik.Config.Enabled ||
                    SceneRagdollBridge::IsEntityDrivenByFullRagdoll(scene, entityID)) {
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

                FootIKWorkItem item;
                item.IK = &ik;
                item.AC = &ac;
                item.EntityWorld = scene.GetWorldTransform(entityID);
                ScenePhysicsQueries::CollectHierarchyBodies(scene, entityID, item.IgnoredBodies, false, true);
                for (BodyID extra : ik.AdditionalIgnoredBodies) {
                    if (!extra.IsInvalid()) {
                        const PhysicsBodyHandle h = FromJoltBodyID(extra);
                        if (std::find(item.IgnoredBodies.begin(), item.IgnoredBodies.end(), h) == item.IgnoredBodies.end()) {
                            item.IgnoredBodies.push_back(h);
                        }
                    }
                }
                ikWorkItems.push_back(std::move(item));
            }

            // Phase 2 (Parallel via enkiTS when > 1 item): pure read-only PhysicsScene traces + SolveFootIK.
            if (!ikWorkItems.empty()) {
                auto runFootIKItem = [&](FootIKWorkItem& item) {
                    const auto traceFn = [&](const TwoBoneIKChainConfig& chain,
                                             const glm::vec3& rayOriginWorld,
                                             const glm::vec3& rayDirWorld,
                                             float maxDistance,
                                             FootContactSample& outSample) -> bool {
                        PhysicsQueryFilter footFilter;
                        footFilter.TriggerMode = QueryTriggerMode::Ignore;
                        footFilter.IgnoreBodies = item.IgnoredBodies;
                        RayCastHit hit{};
                        const bool hasHit = chain.SphereRadius > 1e-4f
                            ? physicsScene->SphereCast(rayOriginWorld, chain.SphereRadius, rayDirWorld, maxDistance, hit, footFilter)
                            : physicsScene->CastRay(rayOriginWorld, rayDirWorld, maxDistance, hit, footFilter);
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

                    item.Applied = item.AC->AnimatorInstance->ApplyPostEvaluationModifier(
                        [&](AnimationPose& ioPose, const Skeleton& skeleton, const std::vector<size_t>& evalOrder) -> bool {
                            return AnimationIKSolver::SolveFootIK(
                                ioPose,
                                skeleton,
                                evalOrder,
                                item.EntityWorld,
                                traceFn,
                                item.IK->Config,
                                dt,
                                item.IK->RuntimeState,
                                &item.Diag);
                        });
                };

                const bool runParallel = !s_ForceSerialFootIKForTests.load(std::memory_order_acquire) &&
                                         ikWorkItems.size() > 1 &&
                                         JobSystem::IsInitialized() &&
                                         JobSystem::IsValidSchedulerContext() &&
                                         JobSystem::GetTotalThreadCount() > 1;
                if (runParallel) {
                    FootIKWorkItem* itemsData = ikWorkItems.data();
                    JobSystem::ParallelFor(static_cast<uint32_t>(ikWorkItems.size()),
                        [&, itemsData](uint32_t index, uint32_t) {
                            runFootIKItem(itemsData[index]);
                        }, 1);
                } else {
                    for (auto& item : ikWorkItems) {
                        runFootIKItem(item);
                    }
                }

                // Phase 3 (Main thread): deterministic sorted diagnostic commit.
                for (auto& item : ikWorkItems) {
                    if (!item.Applied || !item.Diag.empty()) {
                        item.IK->Diagnostic = item.Diag.empty()
                            ? "FootIK post-evaluation modifier could not be applied."
                            : std::move(item.Diag);
                    } else {
                        item.IK->Diagnostic.clear();
                    }
                }
            }
        }

        // Apply FullRagdoll/ActiveRagdoll pose overrides before committing presentation double-buffers and bone sockets.
        SceneRagdollBridge::ApplyPostAnimationOverrides(scene);

        // 2B. Commit finalized CurrTickPose / Curves / WorldTransform double-buffer for presentation interpolation
        scene.UpdateWorldTransformsParallel(64);
        for (size_t i = 0; i < playableActors.size(); ++i) {
            const entt::entity entityID = playableActors[i];
            auto& ac = registry.get<AnimatorComponent>(entityID);
            if (!ac.AnimatorInstance) continue;

            ac.CurrTickCurves = ac.AnimatorInstance->GetCurveValues();
            ac.CurrTickWorldTransform = scene.GetWorldTransform(entityID);
            if (!playableEvalPose[i]) continue;

            ac.CurrTickPose = ac.AnimatorInstance->GetCurrentPose();
            if (ac.AnimatorInstance->GetSkeleton()) {
                ac.CurrTickPose.BindSkeleton(*ac.AnimatorInstance->GetSkeleton());
            }
            ac.CurrTickIndex = tickIndex;
            ac.LastPoseEvalTick = tickIndex;
            ac.CurrLODLayoutHash = ac.ActiveLODPlan.LayoutHash;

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
                ac.PrevLODLayoutHash = ac.CurrLODLayoutHash;
                ac.PoseGeneration = instGen;
                ac.HasPresentationHistory = true;
            }
        }

        // 3. Post-pose topological BoneSocket resolution + child hierarchy propagation
        ResolveBoneSockets(scene);
        InvalidatePresentationPoseCache(scene);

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
            if (runtimeScene && !runtimeScene->IsPreviewScene()) {
                runtimeScene->GetEventBus().Drain(4);
            }
        }

        // 5 & 6. Character VFX Drivers & VFXComponent Instances (observes resolved BoneSocket world transforms in same fixed tick)
        if (liveStep && runtimeScene) {
            runtimeScene->GetVFXSystem().TickFixed(scene, fixedDt, physicsScene);
        }
    }

    namespace {
        struct CachedPoseEntry {
            uint64_t SceneInstanceId = 0;
            uint32_t AnimatorGeneration = 0;
            const Skeleton* SkeletonPtr = nullptr;
            uint8_t CurrentLOD = 0;
            uint32_t ActiveBoneCount = 0;
            uint32_t CompactPrefixBoneCount = 0;
            uint64_t PrevLODLayoutHash = 0;
            uint64_t LODLayoutHash = 0;
            uint32_t ContinuityEpoch = 0;
            uint64_t PrevTickIndex = 0;
            uint64_t CurrTickIndex = 0;
            uint64_t LastCommittedTick = 0;
            uint32_t ExecutedPoseEvalCount = 0;
            glm::mat4 AuthWorldTransform{ 1.0f };
            CachedPresentationPose Data;
        };

        struct ScenePresentationPoseCache {
            PresentationPoseCacheStats Stats;
            std::unordered_map<uint64_t, CachedPoseEntry> Entries;
        };

        std::shared_ptr<ScenePresentationPoseCache> GetOrCreatePoseCache(const SceneData& scene) {
            auto* slot = scene.GetPresentationPoseCacheSlot();
            if (!slot) return nullptr;
            if (!*slot) {
                *slot = std::make_shared<ScenePresentationPoseCache>();
            }
            return std::static_pointer_cast<ScenePresentationPoseCache>(*slot);
        }

        void PackMat4ToPacked3x4(const std::vector<glm::mat4>& src, std::vector<PackedBoneMatrix3x4>& dst) {
            dst.resize(src.size());
            for (size_t i = 0; i < src.size(); ++i) {
                const glm::mat4& m = src[i];
                dst[i].Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
                dst[i].Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
                dst[i].Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
            }
        }
    }

    const CachedPresentationPose* SceneAnimationSystem::GetOrSamplePresentationPose(const SceneData& scene,
                                                                                    entt::entity entity,
                                                                                    float alpha,
                                                                                    uint32_t compactPrefixBoneCount) {
        const auto& registry = scene.GetRegistry();
        if (!registry.valid(entity)) return nullptr;
        const auto* ac = registry.try_get<AnimatorComponent>(entity);
        if (!ac || !ac->AnimatorInstance || !ac->AnimatorInstance->GetSkeleton()) return nullptr;
        const auto& skel = *ac->AnimatorInstance->GetSkeleton();
        const size_t boneCount = skel.GetBoneCount();
        if (boneCount == 0) return nullptr;

        const float clampedAlpha = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 1.0f;
        const uint32_t alphaQuantized = static_cast<uint32_t>(std::lround(clampedAlpha * 1000000.0f));
        const uint64_t cacheKey = (static_cast<uint64_t>(static_cast<uint32_t>(entity)) << 32) |
                                  static_cast<uint64_t>(alphaQuantized);

        const Scene* runtimeScene = scene.GetRuntimeScene();
        const uint64_t lastCommittedTick = runtimeScene ? runtimeScene->GetLastCommittedTickId() : 0;
        const uint32_t instGen = ac->AnimatorInstance->GetInstanceGeneration();
        const glm::mat4 authWorld = scene.GetWorldTransform(entity);

        auto cache = GetOrCreatePoseCache(scene);
        static thread_local ScenePresentationPoseCache s_FallbackCache;
        ScenePresentationPoseCache& targetCache = cache ? *cache : s_FallbackCache;
        if (!cache && targetCache.Entries.size() > 64) {
            targetCache.Entries.clear();
        }

        const auto it = targetCache.Entries.find(cacheKey);
        if (it != targetCache.Entries.end()) {
            const CachedPoseEntry& existing = it->second;
            if (existing.SceneInstanceId == scene.GetInstanceId() &&
                existing.AnimatorGeneration == instGen &&
                existing.SkeletonPtr == &skel &&
                existing.CurrentLOD == ac->CurrentLOD &&
                existing.ActiveBoneCount == ac->ResolvedActiveBoneCount &&
                existing.CompactPrefixBoneCount == compactPrefixBoneCount &&
                existing.PrevLODLayoutHash == ac->PrevLODLayoutHash &&
                existing.LODLayoutHash == ac->CurrLODLayoutHash &&
                existing.ContinuityEpoch == ac->ContinuityEpoch &&
                existing.PrevTickIndex == ac->PrevTickIndex &&
                existing.CurrTickIndex == ac->CurrTickIndex &&
                existing.LastCommittedTick == lastCommittedTick &&
                existing.ExecutedPoseEvalCount == ac->ExecutedPoseEvalCount &&
                existing.AuthWorldTransform == authWorld) {
                ++targetCache.Stats.Hits;
                return &existing.Data;
            }
        }

        ++targetCache.Stats.Misses;
        CachedPoseEntry entry;
        entry.SceneInstanceId = scene.GetInstanceId();
        entry.AnimatorGeneration = instGen;
        entry.SkeletonPtr = &skel;
        entry.CurrentLOD = ac->CurrentLOD;
        entry.ActiveBoneCount = ac->ResolvedActiveBoneCount;
        entry.CompactPrefixBoneCount = compactPrefixBoneCount;
        entry.PrevLODLayoutHash = ac->PrevLODLayoutHash;
        entry.LODLayoutHash = ac->CurrLODLayoutHash;
        entry.ContinuityEpoch = ac->ContinuityEpoch;
        entry.PrevTickIndex = ac->PrevTickIndex;
        entry.CurrTickIndex = ac->CurrTickIndex;
        entry.LastCommittedTick = lastCommittedTick;
        entry.ExecutedPoseEvalCount = ac->ExecutedPoseEvalCount;
        entry.AuthWorldTransform = authWorld;
        entry.Data.LODLayoutHash = ac->CurrLODLayoutHash;

        const bool canLerp = ac->HasPresentationHistory &&
            ac->CurrTickPose.GetBoneCount() == boneCount &&
            ac->PrevTickPose.GetBoneCount() == boneCount &&
            ac->CurrTickPose.GetSkeletonBinding() == &skel &&
            ac->PrevTickPose.GetSkeletonBinding() == &skel &&
            ac->PoseGeneration == instGen;

        if (!canLerp) {
            entry.Data.Pose = ac->AnimatorInstance->GetCurrentPose();
            if (entry.Data.Pose.GetBoneCount() != boneCount) {
                entry.Data.Pose.InitFromSkeletonBindPose(skel);
            }
            entry.Data.Pose.BindSkeleton(skel);
            entry.Data.GlobalMatrices = ac->AnimatorInstance->GetGlobalMatrices();
            entry.Data.SkinningMatrices = ac->AnimatorInstance->GetSkinningMatrices();
            if (entry.Data.GlobalMatrices.size() != boneCount) {
                entry.Data.Pose.ComputeGlobalMatrices(skel, entry.Data.GlobalMatrices);
                entry.Data.Pose.ComputeSkinningMatrices(skel, entry.Data.SkinningMatrices);
            }
            if (compactPrefixBoneCount > 0 && compactPrefixBoneCount < entry.Data.SkinningMatrices.size()) {
                entry.Data.SkinningMatrices.resize(compactPrefixBoneCount);
            }
            PackMat4ToPacked3x4(entry.Data.SkinningMatrices, entry.Data.CurrPackedPalette);
            entry.Data.PrevPackedPalette = entry.Data.CurrPackedPalette;
            entry.Data.CurrCurves = ac->AnimatorInstance->GetCurveValues();
            entry.Data.PrevCurves = entry.Data.CurrCurves;
            entry.Data.HasCurveHistory = false;
            entry.Data.WorldTransform = authWorld;
            entry.Data.PrevWorldTransform = authWorld;
            entry.Data.HasMotionHistory = false;
        } else {
            const uint64_t span = (ac->CurrTickIndex > ac->PrevTickIndex) ? (ac->CurrTickIndex - ac->PrevTickIndex) : 1;
            double frac = static_cast<double>(clampedAlpha);
            if (span > 1 && runtimeScene) {
                const double offset = (lastCommittedTick >= ac->CurrTickIndex)
                    ? static_cast<double>(lastCommittedTick - ac->CurrTickIndex)
                    : 0.0;
                frac = std::clamp((offset + static_cast<double>(clampedAlpha)) / static_cast<double>(span), 0.0, 1.0);
            }
            const float poseAlpha = static_cast<float>(frac);

            const bool useLODPlan = ac->ActiveLODPlan.IsValidFor(boneCount);
            const bool lodCompatible = (ac->PrevLODLayoutHash == ac->CurrLODLayoutHash);

            if (poseAlpha <= 1e-5f && lodCompatible) {
                entry.Data.Pose = ac->PrevTickPose;
            } else if (poseAlpha >= 1.0f - 1e-5f || !lodCompatible) {
                entry.Data.Pose = ac->CurrTickPose;
            } else {
                const bool blended = (useLODPlan && !ac->ActiveLODPlan.IsFullSkeleton())
                    ? AnimationPose::BlendInPlaceMasked(ac->PrevTickPose, ac->CurrTickPose, poseAlpha, ac->ActiveLODPlan, entry.Data.Pose)
                    : AnimationPose::Blend(ac->PrevTickPose, ac->CurrTickPose, poseAlpha, entry.Data.Pose);
                if (!blended) {
                    entry.Data.Pose = ac->CurrTickPose;
                }
            }

            glm::mat4 worldMat(1.0f);
            glm::mat4 prevWorldMat(1.0f);
            bool hasSparsePair = false;
            if (runtimeScene &&
                runtimeScene->SamplePresentationWorldTransform(entity, clampedAlpha, worldMat, &prevWorldMat, &hasSparsePair) &&
                hasSparsePair) {
                entry.Data.WorldTransform = worldMat;
                entry.Data.PrevWorldTransform = prevWorldMat;
            } else {
                if (poseAlpha <= 1e-5f) {
                    entry.Data.WorldTransform = ac->PrevTickWorldTransform;
                } else if (poseAlpha >= 1.0f - 1e-5f) {
                    entry.Data.WorldTransform = ac->CurrTickWorldTransform;
                } else {
                    entry.Data.WorldTransform = InterpolateMatrixTRS(ac->PrevTickWorldTransform, ac->CurrTickWorldTransform, poseAlpha);
                }
                entry.Data.PrevWorldTransform = ac->PrevTickWorldTransform;
            }

            entry.Data.Pose.BindSkeleton(skel);
            const bool truncatePrefix = (compactPrefixBoneCount > 0 && compactPrefixBoneCount < boneCount);
            const bool canUseCompactLODPrefix = truncatePrefix && useLODPlan &&
                ac->ActiveLODPlan.RetainedBoneCount == compactPrefixBoneCount &&
                SkeletalMeshLODBuilder::IsContiguousPrefixPlan(ac->ActiveLODPlan);
            if (useLODPlan) {
                if (canUseCompactLODPrefix) {
                    entry.Data.Pose.ComputePackedSkinningMatricesWithLOD(
                        skel, ac->ActiveLODPlan, entry.Data.GlobalMatrices, entry.Data.CurrPackedPalette, true);
                    entry.Data.SkinningMatrices.resize(compactPrefixBoneCount);
                    const auto& bones = skel.GetBones();
                    for (size_t b = 0; b < compactPrefixBoneCount && b < entry.Data.GlobalMatrices.size(); ++b) {
                        entry.Data.SkinningMatrices[b] = entry.Data.GlobalMatrices[b] * bones[b].InverseBindMatrix;
                    }
                } else {
                    // Full-length palette with nearest-retained-ancestor fallback keeps un-remapped meshes OOB-safe.
                    entry.Data.Pose.ComputeSkinningMatricesWithLOD(
                        skel, ac->ActiveLODPlan, entry.Data.GlobalMatrices, entry.Data.SkinningMatrices);
                    if (truncatePrefix && compactPrefixBoneCount < entry.Data.SkinningMatrices.size()) {
                        entry.Data.SkinningMatrices.resize(compactPrefixBoneCount);
                    }
                    PackMat4ToPacked3x4(entry.Data.SkinningMatrices, entry.Data.CurrPackedPalette);
                }
            } else {
                if (skel.IsTopologicallyOrdered()) {
                    entry.Data.Pose.ComputeLinearGlobalMatrices(skel, ac->ActiveBoneCount, entry.Data.GlobalMatrices);
                } else {
                    entry.Data.Pose.ComputeGlobalMatrices(skel, entry.Data.GlobalMatrices);
                }
                const size_t emitBones = truncatePrefix ? compactPrefixBoneCount : boneCount;
                entry.Data.SkinningMatrices.assign(emitBones, glm::mat4(1.0f));
                const auto& bones = skel.GetBones();
                for (size_t b = 0; b < emitBones && b < entry.Data.GlobalMatrices.size(); ++b) {
                    entry.Data.SkinningMatrices[b] = entry.Data.GlobalMatrices[b] * bones[b].InverseBindMatrix;
                }
                PackMat4ToPacked3x4(entry.Data.SkinningMatrices, entry.Data.CurrPackedPalette);
            }

            if (lodCompatible) {
                std::vector<glm::mat4> prevGlobals;
                std::vector<PackedBoneMatrix3x4> packedPrev;
                bool prevOk = false;
                if (useLODPlan) {
                    prevOk = ac->PrevTickPose.ComputePackedSkinningMatricesWithLOD(
                        skel, ac->ActiveLODPlan, prevGlobals, packedPrev, canUseCompactLODPrefix);
                    if (prevOk && truncatePrefix && packedPrev.size() > compactPrefixBoneCount) {
                        packedPrev.resize(compactPrefixBoneCount);
                    }
                } else {
                    prevOk = ac->PrevTickPose.ComputePackedSkinningMatrices(
                        skel, truncatePrefix ? compactPrefixBoneCount : 0u, prevGlobals, packedPrev);
                }
                if (prevOk && packedPrev.size() == entry.Data.CurrPackedPalette.size()) {
                    entry.Data.PrevPackedPalette = std::move(packedPrev);
                    entry.Data.HasMotionHistory = true;
                    ++targetCache.Stats.PrevPaletteComputes;
                } else {
                    entry.Data.PrevPackedPalette = entry.Data.CurrPackedPalette;
                    entry.Data.HasMotionHistory = false;
                }
            } else {
                entry.Data.PrevPackedPalette = entry.Data.CurrPackedPalette;
                entry.Data.HasMotionHistory = false;
            }

            if (poseAlpha <= 1e-5f && lodCompatible) {
                entry.Data.CurrCurves = ac->PrevTickCurves;
            } else if (poseAlpha >= 1.0f - 1e-5f || !lodCompatible ||
                       ac->PrevTickCurves.size() != ac->CurrTickCurves.size()) {
                entry.Data.CurrCurves = ac->CurrTickCurves;
            } else {
                entry.Data.CurrCurves.resize(ac->CurrTickCurves.size());
                for (size_t ci = 0; ci < ac->CurrTickCurves.size(); ++ci) {
                    const float p = ac->PrevTickCurves[ci];
                    const float c = ac->CurrTickCurves[ci];
                    entry.Data.CurrCurves[ci] = p + (c - p) * poseAlpha;
                }
            }
            if (lodCompatible && !ac->PrevTickCurves.empty() &&
                ac->PrevTickCurves.size() == entry.Data.CurrCurves.size()) {
                entry.Data.PrevCurves = ac->PrevTickCurves;
                entry.Data.HasCurveHistory = true;
            } else {
                entry.Data.PrevCurves = entry.Data.CurrCurves;
                entry.Data.HasCurveHistory = false;
            }
        }

        const auto [storedIt, inserted] = targetCache.Entries.insert_or_assign(cacheKey, std::move(entry));
        targetCache.Stats.EntryCount = targetCache.Entries.size();
        return &storedIt->second.Data;
    }

    PresentationPoseCacheStats SceneAnimationSystem::GetPresentationCacheStats(const SceneData& scene) {
        const auto cache = GetOrCreatePoseCache(scene);
        if (!cache) return {};
        auto stats = cache->Stats;
        stats.EntryCount = cache->Entries.size();
        return stats;
    }

    void SceneAnimationSystem::ResetPresentationCacheStats(const SceneData& scene) {
        if (const auto cache = GetOrCreatePoseCache(scene)) {
            cache->Stats = {};
            cache->Stats.EntryCount = cache->Entries.size();
        }
    }

    void SceneAnimationSystem::InvalidatePresentationPoseCache(const SceneData& scene) {
        if (const auto cache = GetOrCreatePoseCache(scene)) {
            cache->Entries.clear();
            cache->Stats.EntryCount = 0;
        }
    }

    bool SceneAnimationSystem::SamplePresentationPose(const SceneData& scene,
                                                      entt::entity entity,
                                                      float alpha,
                                                      AnimationPose& outPose,
                                                      std::vector<glm::mat4>& outGlobalMatrices,
                                                      std::vector<glm::mat4>& outSkinningMatrices,
                                                      glm::mat4* outWorldTransform) {
        const CachedPresentationPose* cached = GetOrSamplePresentationPose(scene, entity, alpha);
        if (!cached) return false;
        outPose = cached->Pose;
        outGlobalMatrices = cached->GlobalMatrices;
        outSkinningMatrices = cached->SkinningMatrices;
        if (outWorldTransform) {
            *outWorldTransform = cached->WorldTransform;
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

    void SceneAnimationSystem::SetForceSerialFootIKForTests(bool forceSerial) {
        s_ForceSerialFootIKForTests.store(forceSerial, std::memory_order_release);
    }

    bool SceneAnimationSystem::IsForceSerialFootIKForTests() {
        return s_ForceSerialFootIKForTests.load(std::memory_order_acquire);
    }

}
