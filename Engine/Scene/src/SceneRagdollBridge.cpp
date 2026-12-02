#include <Kite/SceneRagdollBridge.hpp>

#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationPose.hpp>
#include <Kite/Animator.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/CharacterController.hpp>
#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PhysicsRagdoll.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/RagdollComponent.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/Skeleton.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <unordered_map>

namespace Kite {
    namespace {

        bool IsFiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool IsFiniteMat4(const glm::mat4& m) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (!std::isfinite(m[c][r])) return false;
                }
            }
            return true;
        }

        glm::mat4 ExtractRigidMat(const glm::mat4& m) {
            if (!IsFiniteMat4(m)) return glm::mat4(1.0f);
            glm::mat3 axes{
                glm::vec3(m[0]),
                glm::vec3(m[1]),
                glm::vec3(m[2])
            };
            for (int a = 0; a < 3; ++a) {
                const float lenSq = glm::dot(axes[a], axes[a]);
                axes[a] = (lenSq > 1e-10f)
                    ? (axes[a] * (1.0f / std::sqrt(lenSq)))
                    : glm::vec3(a == 0 ? 1.0f : 0.0f, a == 1 ? 1.0f : 0.0f, a == 2 ? 1.0f : 0.0f);
            }
            if (glm::determinant(axes) < 0.0f) {
                axes[0] = -axes[0];
            }
            glm::mat4 out(axes);
            out[3] = m[3];
            return out;
        }

        std::shared_ptr<const Skeleton> ResolveEntitySkeleton(const entt::registry& registry, entt::entity entityID) {
            if (const auto* ac = registry.try_get<AnimatorComponent>(entityID)) {
                if (ac->AnimatorInstance && ac->AnimatorInstance->GetSkeleton()) {
                    return ac->AnimatorInstance->GetSkeleton();
                }
            }
            if (const auto* smc = registry.try_get<SkeletalMeshComponent>(entityID)) {
                if (smc->Mesh && smc->Mesh->GetData().SkeletonRef) {
                    return smc->Mesh->GetData().SkeletonRef;
                }
            }
            return nullptr;
        }

        std::filesystem::path ResolveAssetFilePath(const std::string& rawPath, UUID assetUUID) {
            if (assetUUID != UUID(0)) {
                const std::filesystem::path byId = AssetManager::GetAssetPath(assetUUID);
                if (!byId.empty() && FileSystem::Exists(byId)) {
                    return byId;
                }
            }
            if (!rawPath.empty()) {
                const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(rawPath));
                if (FileSystem::Exists(resolved)) {
                    return resolved;
                }
                const std::filesystem::path direct(rawPath);
                if (FileSystem::Exists(direct)) {
                    return direct;
                }
                if (direct.is_relative() && !AssetManager::GetAssetDirectory().empty()) {
                    const std::filesystem::path inAssets = AssetManager::GetAssetDirectory() / direct;
                    if (FileSystem::Exists(inAssets)) {
                        return inAssets;
                    }
                }
            }
            return {};
        }

        bool BuildAutoRagdollAssetFromSkeleton(const Skeleton& skeleton,
                                               const RagdollComponent& comp,
                                               KitePhysicsRagdollAsset& outAsset) {
            std::vector<size_t> evalOrder;
            if (!skeleton.BuildEvaluationOrder(evalOrder) || evalOrder.empty()) {
                return false;
            }
            std::vector<glm::mat4> bindGlobals;
            if (!skeleton.ComputeBindPoseGlobalTransforms(bindGlobals) || bindGlobals.size() != skeleton.GetBoneCount()) {
                return false;
            }

            outAsset = {};
            outAsset.Name = skeleton.GetName().empty() ? "AutoRagdoll" : (skeleton.GetName() + "_Ragdoll");

            const float boneRadius = std::max(0.02f, comp.DefaultBoneRadius);
            const float perBoneMass = std::max(0.25f, comp.DefaultTotalMass / static_cast<float>(evalOrder.size()));

            for (size_t orderIdx = 0; orderIdx < evalOrder.size(); ++orderIdx) {
                const size_t boneIdx = evalOrder[orderIdx];
                const Bone* bone = skeleton.GetBone(static_cast<int>(boneIdx));
                if (!bone) continue;

                KitePhysicsRagdollBoneAsset def{};
                def.BoneName = bone->Name;
                if (bone->ParentID >= 0) {
                    if (const Bone* p = skeleton.GetBone(bone->ParentID)) {
                        def.ParentBoneName = p->Name;
                    }
                }

                // Orient capsule from bone origin toward its primary child bone when possible.
                glm::vec3 childDirLocal(0.0f, 0.2f, 0.0f);
                float segLength = 0.2f;
                const glm::mat4 invBoneWorld = glm::inverse(ExtractRigidMat(bindGlobals[boneIdx]));
                for (size_t candIdx : evalOrder) {
                    const Bone* cand = skeleton.GetBone(static_cast<int>(candIdx));
                    if (!cand || cand->ParentID != static_cast<int>(boneIdx)) continue;
                    const glm::vec3 childWorldPos = glm::vec3(bindGlobals[candIdx][3]);
                    const glm::vec3 localPos = glm::vec3(invBoneWorld * glm::vec4(childWorldPos, 1.0f));
                    const float len = glm::length(localPos);
                    if (std::isfinite(len) && len > 0.03f) {
                        childDirLocal = localPos / len;
                        segLength = len;
                        break;
                    }
                }

                def.Shape = RagdollBoneShapeKind::Capsule;
                def.Radius = boneRadius;
                def.HalfHeight = std::max(0.02f, segLength * 0.4f);
                def.LocalOffset = childDirLocal * (segLength * 0.5f);
                const glm::vec3 dirUnit = glm::normalize(childDirLocal);
                if (dirUnit.y < -0.9995f) {
                    def.LocalRotation = glm::angleAxis(3.14159265359f, glm::vec3(0.0f, 0.0f, 1.0f));
                } else {
                    def.LocalRotation = glm::quat(glm::vec3(0.0f, 1.0f, 0.0f), dirUnit);
                }
                def.HalfExtents = glm::vec3(def.Radius, def.HalfHeight, def.Radius);
                def.Mass = perBoneMass;
                def.ConstraintTwistAxis = glm::normalize(childDirLocal);
                const glm::vec3 upRef = (std::abs(def.ConstraintTwistAxis.y) < 0.9f)
                    ? glm::vec3(0.0f, 1.0f, 0.0f)
                    : glm::vec3(1.0f, 0.0f, 0.0f);
                def.ConstraintPlaneAxis = glm::normalize(glm::cross(upRef, def.ConstraintTwistAxis));
                outAsset.Bones.push_back(std::move(def));
            }
            return !outAsset.Bones.empty();
        }

        RagdollDriveMode ToPhysicsDriveMode(RagdollMode mode) {
            switch (mode) {
                case RagdollMode::ActiveRagdoll:
                    return RagdollDriveMode::ActiveMotor;
                case RagdollMode::FullRagdoll:
                    return RagdollDriveMode::DynamicFree;
                case RagdollMode::KinematicHitboxes:
                case RagdollMode::Disabled:
                default:
                    return RagdollDriveMode::Kinematic;
            }
        }

        std::vector<glm::mat4> ExtractCurrentModelBoneMatrices(const entt::registry& registry,
                                                               entt::entity entityID,
                                                               const Skeleton& skeleton,
                                                               const RagdollComponent& ragdoll) {
            if (const auto* ac = registry.try_get<AnimatorComponent>(entityID); ac && ac->AnimatorInstance) {
                const auto& globals = ac->AnimatorInstance->GetGlobalMatrices();
                if (globals.size() == skeleton.GetBoneCount()) {
                    return globals;
                }
            }
            if (ragdoll.BindModelBoneMatrices.size() == skeleton.GetBoneCount()) {
                return ragdoll.BindModelBoneMatrices;
            }
            std::vector<glm::mat4> globals;
            skeleton.ComputeBindPoseGlobalTransforms(globals);
            return globals;
        }

        bool ApplyWorldBoneMatricesToAnimator(SceneData& scene,
                                              entt::entity entityID,
                                              RagdollComponent& ragdoll,
                                              bool updateEntityRootTransform) {
            if (!ragdoll.HasValidWorldPoseCache || ragdoll.CachedWorldBoneMatrices.empty() || !ragdoll.RuntimeRagdoll) {
                return false;
            }

            auto& registry = scene.GetRegistry();
            const auto skeleton = ResolveEntitySkeleton(registry, entityID);
            if (!skeleton || skeleton->GetBoneCount() == 0) {
                return false;
            }

            const size_t partCount = ragdoll.RuntimeBoneBindings.size();
            if (partCount != ragdoll.CachedWorldBoneMatrices.size()) {
                return false;
            }

            // Optionally keep the entity transform anchored under root ragdoll part 0 in FullRagdoll.
            if (updateEntityRootTransform && registry.all_of<TransformComponent>(entityID)) {
                const int32_t rootSkelBone = ragdoll.RuntimeBoneBindings[0].SkeletonBoneIndex;
                glm::mat4 bindRootModel(1.0f);
                if (rootSkelBone >= 0 && static_cast<size_t>(rootSkelBone) < ragdoll.BindModelBoneMatrices.size()) {
                    bindRootModel = ExtractRigidMat(ragdoll.BindModelBoneMatrices[static_cast<size_t>(rootSkelBone)]);
                }
                const glm::mat4 targetEntityWorld =
                    ExtractRigidMat(ragdoll.CachedWorldBoneMatrices[0]) * glm::inverse(bindRootModel);
                if (IsFiniteMat4(targetEntityWorld)) {
                    const glm::vec3 targetWorldPos(targetEntityWorld[3]);
                    const glm::quat targetWorldRot = glm::normalize(glm::quat_cast(glm::mat3(targetEntityWorld)));
                    glm::vec3 localPos = targetWorldPos;
                    glm::quat localRot = targetWorldRot;
                    const glm::vec3 localScale = registry.get<TransformComponent>(entityID).Scale;

                    if (const auto* hc = registry.try_get<HierarchyComponent>(entityID);
                        hc && hc->Parent != entt::null && registry.valid(hc->Parent) && hc->InheritTransform) {
                        const glm::mat4 parentWorld = ExtractRigidMat(scene.GetWorldTransform(hc->Parent));
                        const glm::mat4 localMat = glm::inverse(parentWorld) * targetEntityWorld;
                        localPos = glm::vec3(localMat[3]);
                        localRot = glm::normalize(glm::quat_cast(glm::mat3(localMat)));
                    }
                    if (IsFiniteVec3(localPos) && std::isfinite(localRot.w)) {
                        scene.SetLocalTransform(entityID, localPos, localRot, localScale);
                    }
                }
            }

            const glm::mat4 entityWorldRigid = ExtractRigidMat(scene.RecomputeWorldTransform(entityID));
            const glm::mat4 invEntityWorldRigid = glm::inverse(entityWorldRigid);
            if (!IsFiniteMat4(invEntityWorldRigid)) {
                return false;
            }

            std::unordered_map<int32_t, glm::mat4> skelBoneToModelRigid;
            skelBoneToModelRigid.reserve(partCount);
            for (size_t p = 0; p < partCount; ++p) {
                const int32_t sb = ragdoll.RuntimeBoneBindings[p].SkeletonBoneIndex;
                if (sb < 0) continue;
                const glm::mat4 modelMat = ExtractRigidMat(invEntityWorldRigid * ragdoll.CachedWorldBoneMatrices[p]);
                if (!IsFiniteMat4(modelMat)) return false;
                skelBoneToModelRigid[sb] = modelMat;
            }

            auto* ac = registry.try_get<AnimatorComponent>(entityID);
            if (!ac || !ac->AnimatorInstance) {
                return true;
            }

            return ac->AnimatorInstance->ApplyPostEvaluationModifier(
                [&](AnimationPose& ioPose, const Skeleton& skel, const std::vector<size_t>& evalOrder) -> bool {
                    const size_t boneCount = skel.GetBoneCount();
                    if (ioPose.GetBoneCount() != boneCount) {
                        ioPose.InitFromSkeletonBindPose(skel);
                    }
                    std::vector<glm::mat4> computedModelGlobals(boneCount, glm::mat4(1.0f));
                    for (size_t boneIdx : evalOrder) {
                        const Bone* b = skel.GetBone(static_cast<int>(boneIdx));
                        if (!b) continue;
                        const glm::mat4 parentModel = (b->ParentID >= 0 && static_cast<size_t>(b->ParentID) < boneCount)
                            ? computedModelGlobals[static_cast<size_t>(b->ParentID)]
                            : glm::mat4(1.0f);

                        auto overrideIt = skelBoneToModelRigid.find(static_cast<int32_t>(boneIdx));
                        if (overrideIt != skelBoneToModelRigid.end()) {
                            const glm::mat4& targetModel = overrideIt->second;
                            const glm::mat4 localMat = glm::inverse(parentModel) * targetModel;
                            BoneTransform localTf;
                            if (!BoneTransform::TryFromMatrix(localMat, localTf) || !localTf.IsValid()) {
                                return false;
                            }
                            localTf.Scale = ioPose.Transforms[boneIdx].Scale;
                            ioPose.Transforms[boneIdx] = localTf;
                            computedModelGlobals[boneIdx] = targetModel;
                        } else {
                            computedModelGlobals[boneIdx] = parentModel * ioPose.Transforms[boneIdx].ToMatrix();
                        }
                    }
                    return true;
                });
        }

        void SyncCharacterControllerSuppression(entt::registry& registry,
                                                entt::entity entityID,
                                                RagdollComponent& ragdoll) {
            auto* ccc = registry.try_get<CharacterControllerComponent>(entityID);
            const bool shouldSuppress =
                ragdoll.Mode == RagdollMode::FullRagdoll && ragdoll.DisableCharacterControllerInFullRagdoll;
            if (ccc && ccc->RuntimeController) {
                if (shouldSuppress && !ragdoll.CharacterWasDisabledByRagdoll) {
                    ccc->RuntimeController->SetEnabledInSimulation(false);
                    ccc->PurgePendingRootMotion();
                    ragdoll.CharacterWasDisabledByRagdoll = true;
                } else if (!shouldSuppress && ragdoll.CharacterWasDisabledByRagdoll) {
                    ccc->RuntimeController->SetEnabledInSimulation(true);
                    ragdoll.CharacterWasDisabledByRagdoll = false;
                }
            } else if (!shouldSuppress) {
                ragdoll.CharacterWasDisabledByRagdoll = false;
            }
        }

    } // namespace

    void SceneRagdollBridge::InitializeSceneRagdolls(SceneData& scene, PhysicsScene* physicsScene, bool resetRuntimeState) {
        auto& registry = scene.GetRegistry();
        std::vector<entt::entity> entities;
        for (auto entityID : registry.view<RagdollComponent>()) {
            entities.push_back(entityID);
        }
        std::sort(entities.begin(), entities.end(), [&](entt::entity a, entt::entity b) {
            const u64 ua = registry.all_of<IDComponent>(a) ? static_cast<u64>(registry.get<IDComponent>(a).ID) : static_cast<u64>(a);
            const u64 ub = registry.all_of<IDComponent>(b) ? static_cast<u64>(registry.get<IDComponent>(b).ID) : static_cast<u64>(b);
            return ua < ub;
        });
        for (entt::entity entityID : entities) {
            if (resetRuntimeState) {
                TeardownEntityRagdoll(scene, entityID);
            }
            SyncEntityRagdoll(scene, entityID, physicsScene);
        }
    }

    void SceneRagdollBridge::SyncEntityRagdoll(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<RagdollComponent>(entityID)) {
            return;
        }
        auto& comp = registry.get<RagdollComponent>(entityID);
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const auto* runtimeScene = scene.GetRuntimeScene();
        const bool active = IsEntityActive(registry, entityID, isRuntime) &&
            !(runtimeScene && runtimeScene->IsSimulationDormant(entityID));

        if (!physicsScene || !active || comp.Mode == RagdollMode::Disabled) {
            if (comp.RuntimeRagdoll) {
                comp.RuntimeRagdoll->SetInSimulation(false);
            }
            comp.AppliedMode = RagdollMode::Disabled;
            comp.HasValidWorldPoseCache = false;
            SyncCharacterControllerSuppression(registry, entityID, comp);
            return;
        }

        if (auto* ac = registry.try_get<AnimatorComponent>(entityID);
            comp.Mode == RagdollMode::KinematicHitboxes || comp.Mode == RagdollMode::ActiveRagdoll) {
            if (ac) {
                ac->RequiresPrePhysicsPose = true;
            }
        }

        const auto skeleton = ResolveEntitySkeleton(registry, entityID);
        if (!skeleton || skeleton->GetBoneCount() == 0) {
            comp.LastDiagnostic = "SceneRagdollBridge: Entity requires AnimatorComponent or SkeletalMeshComponent with a valid Skeleton.";
            return;
        }

        if (!comp.RuntimeRagdoll || !comp.RuntimeRagdoll->IsValid()) {
            KitePhysicsRagdollAsset assetDef;
            const std::filesystem::path assetPath = ResolveAssetFilePath(comp.AssetPath, comp.RagdollAsset);
            if (!assetPath.empty()) {
                std::string err;
                if (!AssetSerializer::LoadPhysicsRagdoll(assetPath, assetDef, &err)) {
                    comp.LastDiagnostic = "SceneRagdollBridge: Failed to load ragdoll asset: " + err;
                    return;
                }
            } else if (!comp.InlineDefinition.Bones.empty()) {
                assetDef = comp.InlineDefinition;
            } else if (comp.AutoGenerateFromSkeleton) {
                if (!BuildAutoRagdollAssetFromSkeleton(*skeleton, comp, assetDef)) {
                    comp.LastDiagnostic = "SceneRagdollBridge: Failed to auto-generate ragdoll from skeleton.";
                    return;
                }
            } else {
                comp.LastDiagnostic = "SceneRagdollBridge: No ragdoll definition configured.";
                return;
            }

            if (!skeleton->ComputeBindPoseGlobalTransforms(comp.BindModelBoneMatrices)) {
                comp.LastDiagnostic = "SceneRagdollBridge: Failed to evaluate skeleton bind pose.";
                return;
            }

            // Build topologically ordered list of ragdoll parts mapped to skeleton bones.
            std::unordered_map<std::string, size_t> nameToDefIdx;
            for (size_t i = 0; i < assetDef.Bones.size(); ++i) {
                if (!assetDef.Bones[i].BoneName.empty()) {
                    nameToDefIdx.emplace(assetDef.Bones[i].BoneName, i);
                }
            }

            std::vector<size_t> evalOrder;
            skeleton->BuildEvaluationOrder(evalOrder);
            std::vector<int32_t> skelToPart(skeleton->GetBoneCount(), -1);
            RagdollCreateDesc createDesc;
            createDesc.LayerIndex = comp.LayerIndex;
            createDesc.UserData = registry.all_of<IDComponent>(entityID)
                ? static_cast<uint64_t>(registry.get<IDComponent>(entityID).ID)
                : 0ull;
            createDesc.LinearDamping = assetDef.LinearDamping;
            createDesc.AngularDamping = assetDef.AngularDamping;
            createDesc.MotorStiffness = comp.MotorStiffness;
            createDesc.MotorDamping = comp.MotorDamping;
            createDesc.MaxMotorTorque = comp.MaxMotorTorque;
            createDesc.Stabilize = comp.Stabilize;
            createDesc.StartInSimulation = true;
            createDesc.InitialDriveMode = ToPhysicsDriveMode(comp.Mode);

            // Default fallback material if component specifies PhysicsMaterialPath
            PhysicsMaterial defaultMat;
            bool hasCompMat = false;
            if (const std::filesystem::path matPath = ResolveAssetFilePath(comp.PhysicsMaterialPath, comp.PhysicsMaterialAsset);
                !matPath.empty()) {
                hasCompMat = PhysicsMaterial::Load(matPath, defaultMat);
            }

            for (size_t skelBoneIdx : evalOrder) {
                const Bone* skelBone = skeleton->GetBone(static_cast<int>(skelBoneIdx));
                if (!skelBone) continue;
                const auto defIt = nameToDefIdx.find(skelBone->Name);
                if (defIt == nameToDefIdx.end()) continue;
                const auto& bDef = assetDef.Bones[defIt->second];

                // Walk skeletal ancestry (or explicit ParentBoneName) to find nearest parent part in createDesc.Parts
                int32_t parentPartIdx = -1;
                if (!bDef.ParentBoneName.empty()) {
                    const int pSkel = skeleton->FindBoneIndex(bDef.ParentBoneName);
                    if (pSkel >= 0 && static_cast<size_t>(pSkel) < skelToPart.size()) {
                        parentPartIdx = skelToPart[static_cast<size_t>(pSkel)];
                    }
                }
                int ancestorSkel = skelBone->ParentID;
                for (int guard = 0; parentPartIdx < 0 && guard < 128 && ancestorSkel >= 0; ++guard) {
                    if (static_cast<size_t>(ancestorSkel) < skelToPart.size() &&
                        skelToPart[static_cast<size_t>(ancestorSkel)] >= 0) {
                        parentPartIdx = skelToPart[static_cast<size_t>(ancestorSkel)];
                        break;
                    }
                    const Bone* anc = skeleton->GetBone(ancestorSkel);
                    ancestorSkel = anc ? anc->ParentID : -1;
                }

                RagdollPartDesc part;
                part.BoneName = skelBone->Name;
                part.ParentPartIndex = parentPartIdx;
                part.SkeletonBoneIndex = static_cast<int32_t>(skelBoneIdx);
                part.BindModelMatrix = comp.BindModelBoneMatrices[skelBoneIdx];
                part.Shape = static_cast<RagdollColliderShape>(bDef.Shape);
                part.HalfExtents = bDef.HalfExtents;
                part.Radius = bDef.Radius;
                part.HalfHeight = bDef.HalfHeight;
                part.LocalOffset = bDef.LocalOffset;
                part.LocalRotation = bDef.LocalRotation;
                part.Mass = bDef.Mass;
                part.Friction = hasCompMat ? defaultMat.Friction : bDef.Friction;
                part.Restitution = hasCompMat ? defaultMat.Restitution : bDef.Restitution;
                part.SurfaceTag = !bDef.SurfaceTag.empty() ? bDef.SurfaceTag : (hasCompMat ? defaultMat.SurfaceTag : "Default");
                if (!bDef.PhysicsMaterialPath.empty()) {
                    if (const std::filesystem::path boneMatPath = ResolveAssetFilePath(bDef.PhysicsMaterialPath, UUID(0));
                        !boneMatPath.empty()) {
                        PhysicsMaterial boneMat;
                        if (PhysicsMaterial::Load(boneMatPath, boneMat)) {
                            part.Friction = boneMat.Friction;
                            part.Restitution = boneMat.Restitution;
                            part.SurfaceTag = boneMat.SurfaceTag;
                        }
                    }
                }
                part.TwistMinDeg = bDef.TwistMinDeg;
                part.TwistMaxDeg = bDef.TwistMaxDeg;
                part.NormalHalfConeDeg = bDef.NormalHalfConeDeg;
                part.PlaneHalfConeDeg = bDef.PlaneHalfConeDeg;
                part.ConstraintTwistAxis = bDef.ConstraintTwistAxis;
                part.ConstraintPlaneAxis = bDef.ConstraintPlaneAxis;

                const int32_t assignedPartIdx = static_cast<int32_t>(createDesc.Parts.size());
                skelToPart[skelBoneIdx] = assignedPartIdx;
                createDesc.Parts.push_back(std::move(part));
            }

            const glm::mat4 entityWorld = ExtractRigidMat(scene.RecomputeWorldTransform(entityID));
            comp.RuntimeRagdoll = PhysicsRagdoll::Create(*physicsScene, createDesc, entityWorld);
            if (!comp.RuntimeRagdoll) {
                comp.LastDiagnostic = "SceneRagdollBridge: PhysicsRagdoll::Create failed.";
                return;
            }

            comp.RuntimeBoneBindings.clear();
            comp.RuntimeBoneBindings.reserve(createDesc.Parts.size());
            for (size_t p = 0; p < comp.RuntimeRagdoll->GetPartCount(); ++p) {
                comp.RuntimeBoneBindings.push_back(RagdollBoneBinding{
                    comp.RuntimeRagdoll->GetPartBoneName(p),
                    static_cast<int32_t>(p),
                    comp.RuntimeRagdoll->GetSkeletonBoneIndex(p),
                    comp.RuntimeRagdoll->GetPartBodyHandle(p)
                });
            }
            comp.AppliedMode = comp.Mode;
            comp.NeedsPoseSnap = true;
            comp.LastDiagnostic.clear();
        } else {
            if (!comp.RuntimeRagdoll->IsInSimulation()) {
                comp.RuntimeRagdoll->SetInSimulation(true, comp.Mode != RagdollMode::KinematicHitboxes);
                comp.NeedsPoseSnap = true;
            }
            if (comp.AppliedMode != comp.Mode) {
                const auto targetDrive = ToPhysicsDriveMode(comp.Mode);
                // When entering FullRagdoll/ActiveRagdoll from Disabled/KinematicHitboxes, sync poses once cleanly.
                if (comp.AppliedMode == RagdollMode::Disabled) {
                    comp.NeedsPoseSnap = true;
                }
                if (comp.Mode == RagdollMode::FullRagdoll && comp.AppliedMode == RagdollMode::KinematicHitboxes) {
                    const std::vector<glm::mat4> modelBones = ExtractCurrentModelBoneMatrices(registry, entityID, *skeleton, comp);
                    const glm::mat4 entityWorld = ExtractRigidMat(scene.RecomputeWorldTransform(entityID));
                    comp.RuntimeRagdoll->SetPoseFromModelBones(entityWorld, modelBones);
                    comp.NeedsPoseSnap = false;
                }
                comp.RuntimeRagdoll->SetDriveMode(targetDrive, targetDrive != RagdollDriveMode::Kinematic);
                comp.AppliedMode = comp.Mode;
            }
        }

        SyncCharacterControllerSuppression(registry, entityID, comp);
    }

    void SceneRagdollBridge::SyncEntityState(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene) {
        SyncEntityRagdoll(scene, entityID, physicsScene);
    }

    void SceneRagdollBridge::DrivePrePhysicsPoses(SceneData& scene, PhysicsScene* physicsScene, float dt) {
        if (!physicsScene) return;
        auto& registry = scene.GetRegistry();
        std::vector<entt::entity> entities;
        for (auto entityID : registry.view<RagdollComponent>()) {
            entities.push_back(entityID);
        }
        if (entities.empty()) return;

        std::sort(entities.begin(), entities.end(), [&](entt::entity a, entt::entity b) {
            const u64 ua = registry.all_of<IDComponent>(a) ? static_cast<u64>(registry.get<IDComponent>(a).ID) : static_cast<u64>(a);
            const u64 ub = registry.all_of<IDComponent>(b) ? static_cast<u64>(registry.get<IDComponent>(b).ID) : static_cast<u64>(b);
            return ua < ub;
        });

        for (entt::entity entityID : entities) {
            SyncEntityRagdoll(scene, entityID, physicsScene);
            auto& comp = registry.get<RagdollComponent>(entityID);
            if (!comp.RuntimeRagdoll || !comp.RuntimeRagdoll->IsInSimulation()) continue;
            if (comp.Mode != RagdollMode::KinematicHitboxes && comp.Mode != RagdollMode::ActiveRagdoll) {
                continue;
            }

            const auto skeleton = ResolveEntitySkeleton(registry, entityID);
            if (!skeleton) continue;

            if (auto* ac = registry.try_get<AnimatorComponent>(entityID);
                ac && ac->AnimatorInstance && !ac->PrePhysicsPoseEvaluated) {
                ac->AnimatorInstance->Update(0.0f);
                ac->PrePhysicsPoseEvaluated = true;
            }

            const std::vector<glm::mat4> modelBones = ExtractCurrentModelBoneMatrices(registry, entityID, *skeleton, comp);
            const glm::mat4 entityWorld = ExtractRigidMat(scene.RecomputeWorldTransform(entityID));

            if (comp.Mode == RagdollMode::KinematicHitboxes) {
                if (comp.NeedsPoseSnap || dt <= 1e-6f) {
                    comp.RuntimeRagdoll->SetPoseFromModelBones(entityWorld, modelBones);
                    comp.NeedsPoseSnap = false;
                } else {
                    comp.RuntimeRagdoll->DriveKinematicFromModelBones(entityWorld, modelBones, dt);
                }
            } else if (comp.Mode == RagdollMode::ActiveRagdoll) {
                if (comp.NeedsPoseSnap) {
                    comp.RuntimeRagdoll->SetPoseFromModelBones(entityWorld, modelBones);
                    comp.NeedsPoseSnap = false;
                }
                comp.RuntimeRagdoll->SetMotorParameters(comp.MotorStiffness, comp.MotorDamping, comp.MaxMotorTorque);
                comp.RuntimeRagdoll->DriveMotorsFromModelBones(modelBones);
            }
        }
    }

    void SceneRagdollBridge::WriteBackRagdollPoses(SceneData& scene, PhysicsScene* physicsScene) {
        if (!physicsScene) return;
        auto& registry = scene.GetRegistry();
        std::vector<entt::entity> entities;
        for (auto entityID : registry.view<RagdollComponent>()) {
            entities.push_back(entityID);
        }
        std::sort(entities.begin(), entities.end(), [&](entt::entity a, entt::entity b) {
            const u64 ua = registry.all_of<IDComponent>(a) ? static_cast<u64>(registry.get<IDComponent>(a).ID) : static_cast<u64>(a);
            const u64 ub = registry.all_of<IDComponent>(b) ? static_cast<u64>(registry.get<IDComponent>(b).ID) : static_cast<u64>(b);
            return ua < ub;
        });

        for (entt::entity entityID : entities) {
            auto& comp = registry.get<RagdollComponent>(entityID);
            if (!comp.RuntimeRagdoll || !comp.RuntimeRagdoll->IsInSimulation()) {
                comp.HasValidWorldPoseCache = false;
                continue;
            }
            if (comp.Mode != RagdollMode::FullRagdoll && comp.Mode != RagdollMode::ActiveRagdoll) {
                comp.HasValidWorldPoseCache = false;
                continue;
            }

            if (!comp.RuntimeRagdoll->ReadWorldBoneMatrices(comp.CachedWorldBoneMatrices)) {
                comp.HasValidWorldPoseCache = false;
                comp.LastDiagnostic = "SceneRagdollBridge: ReadWorldBoneMatrices produced non-finite transform; preserved previous pose.";
                continue;
            }
            comp.HasValidWorldPoseCache = true;
            ApplyWorldBoneMatricesToAnimator(
                scene, entityID, comp, comp.Mode == RagdollMode::FullRagdoll);
        }
    }

    void SceneRagdollBridge::ApplyPostAnimationOverrides(SceneData& scene) {
        auto& registry = scene.GetRegistry();
        for (auto entityID : registry.view<RagdollComponent>()) {
            auto& comp = registry.get<RagdollComponent>(entityID);
            if (!comp.RuntimeRagdoll || !comp.RuntimeRagdoll->IsInSimulation() || !comp.HasValidWorldPoseCache) {
                continue;
            }
            if (comp.Mode == RagdollMode::FullRagdoll || comp.Mode == RagdollMode::ActiveRagdoll) {
                ApplyWorldBoneMatricesToAnimator(scene, entityID, comp, false);
            }
        }
    }

    bool SceneRagdollBridge::IsEntityDrivenByFullRagdoll(const SceneData& scene, entt::entity entityID) {
        const auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<RagdollComponent>(entityID)) {
            return false;
        }
        const auto& comp = registry.get<RagdollComponent>(entityID);
        return comp.Mode == RagdollMode::FullRagdoll && comp.RuntimeRagdoll && comp.RuntimeRagdoll->IsInSimulation();
    }

    void SceneRagdollBridge::TeardownEntityRagdoll(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<RagdollComponent>(entityID)) {
            return;
        }
        auto& comp = registry.get<RagdollComponent>(entityID);
        if (comp.RuntimeRagdoll) {
            comp.RuntimeRagdoll->Destroy();
            comp.RuntimeRagdoll.reset();
        }
        comp.RuntimeBoneBindings.clear();
        comp.CachedWorldBoneMatrices.clear();
        comp.BindModelBoneMatrices.clear();
        comp.AppliedMode = RagdollMode::Disabled;
        comp.HasValidWorldPoseCache = false;
        comp.NeedsPoseSnap = true;
        if (comp.CharacterWasDisabledByRagdoll) {
            if (auto* ccc = registry.try_get<CharacterControllerComponent>(entityID); ccc && ccc->RuntimeController) {
                ccc->RuntimeController->SetEnabledInSimulation(true);
            }
            comp.CharacterWasDisabledByRagdoll = false;
        }
    }

    void SceneRagdollBridge::TeardownAllRagdolls(SceneData& scene, bool resetModeState) {
        auto& registry = scene.GetRegistry();
        for (auto entityID : registry.view<RagdollComponent>()) {
            const RagdollMode preservedMode = registry.get<RagdollComponent>(entityID).Mode;
            TeardownEntityRagdoll(scene, entityID);
            if (!resetModeState) {
                registry.get<RagdollComponent>(entityID).Mode = preservedMode;
            }
        }
    }

    entt::entity SceneRagdollBridge::FindEntityAndBoneByBody(const SceneData& scene,
                                                             PhysicsBodyHandle bodyHandle,
                                                             int32_t* outSkeletonBoneIndex,
                                                             std::string* outBoneName) {
        if (bodyHandle.IsInvalid()) return entt::null;
        const auto& registry = scene.GetRegistry();
        const auto view = registry.view<const RagdollComponent>();
        for (const entt::entity entityID : view) {
            const auto& comp = view.get<const RagdollComponent>(entityID);
            if (!comp.RuntimeRagdoll || !comp.RuntimeRagdoll->IsValid()) continue;
            const int32_t partIdx = comp.RuntimeRagdoll->FindPartIndexByBody(bodyHandle);
            if (partIdx >= 0) {
                if (outSkeletonBoneIndex) {
                    *outSkeletonBoneIndex = comp.RuntimeRagdoll->GetSkeletonBoneIndex(static_cast<size_t>(partIdx));
                }
                if (outBoneName) {
                    *outBoneName = comp.RuntimeRagdoll->GetPartBoneName(static_cast<size_t>(partIdx));
                }
                return entityID;
            }
        }
        return entt::null;
    }

}
