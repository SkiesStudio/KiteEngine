#include "SceneAnimationInternal.hpp"

#include <Kite/AnimationIK.hpp>
#include <Kite/SpringBoneSolver.hpp>
#include <Kite/WindField.hpp>
#include <Kite/Components.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRagdollBridge.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace Kite::SceneAnimationDetail {

    namespace {

        glm::quat ExtractUnitRotationOrIdentity(const glm::mat4& mat) noexcept {
            glm::mat3 basis(mat);
            for (int c = 0; c < 3; ++c) {
                const float len = glm::length(basis[c]);
                if (!std::isfinite(len) || len < 1e-6f) {
                    return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                }
                basis[c] /= len;
            }
            if (glm::determinant(basis) < 0.0f) {
                basis[0] = -basis[0];
            }
            const glm::quat q = glm::normalize(glm::quat_cast(basis));
            if (!std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(q.w)) {
                return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            return q;
        }

        glm::dvec3 ReadSyncedEntityWorldTranslationD(SceneData& scene,
                                                     entt::entity entityID,
                                                     glm::mat4& outWorldMatrix) {
            outWorldMatrix = scene.RecomputeWorldTransform(entityID);
            const auto& registry = scene.GetRegistry();
            if (const auto* tc = registry.try_get<TransformComponent>(entityID)) {
                return tc->GetWorldTranslationD();
            }
            return glm::dvec3(outWorldMatrix[3]);
        }

        glm::dmat3 ComputeSafeInverseLinearD(const glm::mat4& entityWorld) noexcept {
            const glm::mat3 linearF(entityWorld);
            const glm::dmat3 linearD{ linearF };
            const double det = glm::determinant(linearD);
            if (!std::isfinite(det) || std::abs(det) < 1e-12) {
                return glm::dmat3(1.0);
            }
            return glm::inverse(linearD);
        }

        glm::vec3 WorldDoubleToActorLocal(const glm::dvec3& targetWorldD,
                                          const glm::dvec3& actorWorldPosD,
                                          const glm::dmat3& invActorLinearD) noexcept {
            const glm::dvec3 deltaWorldD = targetWorldD - actorWorldPosD;
            return glm::vec3(invActorLinearD * deltaWorldD);
        }

        struct ProceduralIKWorkItem {
            AnimatorComponent* AC = nullptr;
            LookAtIKComponent* LookAt = nullptr;
            glm::vec3 LookAtTargetLocal{ 0.0f };
            bool LookAtTargetActive = false;

            HandIKComponent* HandIK = nullptr;
            std::vector<HandIKTargetInput> HandTargets;

            ChainIKComponent* ChainIK = nullptr;
            std::vector<ChainIKTargetInput> ChainTargets;

            SpringBoneComponent* SpringBone = nullptr;
            glm::dvec3 ActorWorldPosD{ 0.0 };
            glm::mat4 ActorWorldMatrix{ 1.0f };
        };

        bool ResolveEntityTargetPose(SceneData& scene,
                                     UUID targetUUID,
                                     glm::dvec3& outWorldPosD,
                                     glm::quat& outWorldRot) {
            if (static_cast<uint64_t>(targetUUID) == 0u) {
                return false;
            }
            Entity targetEnt = scene.GetEntityByUUID(targetUUID);
            if (!targetEnt || targetEnt.GetSceneData() != &scene) {
                return false;
            }
            glm::mat4 targetWorld(1.0f);
            outWorldPosD = ReadSyncedEntityWorldTranslationD(scene, static_cast<entt::entity>(targetEnt), targetWorld);
            outWorldRot = ExtractUnitRotationOrIdentity(targetWorld);
            return true;
        }

        void ExecuteWorkItem(ProceduralIKWorkItem& item,
                             float dt,
                             const WindField* windField,
                             double windSimTime) {
            if (!item.AC || !item.AC->AnimatorInstance || !item.AC->AnimatorInstance->GetSkeleton()) {
                return;
            }

            item.AC->AnimatorInstance->ApplyPostEvaluationModifier(
                [&](AnimationPose& ioPose, const Skeleton& skeleton, const std::vector<size_t>& evalOrder) -> bool {
                    bool modified = false;

                    if (item.LookAt) {
                        std::string diag;
                        if (AnimationIKSolver::SolveLookAtIK(
                                ioPose, skeleton, evalOrder,
                                item.LookAtTargetLocal, item.LookAtTargetActive,
                                item.LookAt->Config, dt, item.LookAt->RuntimeState, &diag)) {
                            modified = true;
                        }
                        item.LookAt->Diagnostic = std::move(diag);
                    }

                    if (item.HandIK) {
                        std::string diag;
                        if (AnimationIKSolver::SolveHandIK(
                                ioPose, skeleton, evalOrder,
                                item.HandIK->Chains, item.HandTargets,
                                dt, item.HandIK->RuntimeState, &diag)) {
                            modified = true;
                        }
                        item.HandIK->Diagnostic = std::move(diag);
                    }

                    if (item.ChainIK) {
                        std::string diag;
                        if (AnimationIKSolver::SolveChainIK(
                                ioPose, skeleton, evalOrder,
                                item.ChainIK->Chains, item.ChainTargets,
                                dt, item.ChainIK->RuntimeState, &diag)) {
                            modified = true;
                        }
                        item.ChainIK->Diagnostic = std::move(diag);
                    }

                    if (item.SpringBone) {
                        std::string diag;
                        const uint32_t windMask = item.SpringBone->Config.WindLayerMask;
                        SpringBoneSolver::WindSampleFn windFn;
                        if (windField) {
                            windFn = [windField, windSimTime, windMask](const glm::dvec3& worldPosD) -> glm::vec3 {
                                return windField->Sample(glm::vec3(worldPosD), windSimTime, windMask).Velocity;
                            };
                        }
                        if (SpringBoneSolver::Solve(
                                ioPose, skeleton, evalOrder,
                                item.ActorWorldPosD, item.ActorWorldMatrix,
                                item.SpringBone->Config, dt, windFn,
                                item.SpringBone->RuntimeState, &diag)) {
                            modified = true;
                        }
                        item.SpringBone->Diagnostic = std::move(diag);
                    }

                    return modified;
                });
        }

    } // namespace

    void ExecuteWave1ProceduralIKAndSprings(SceneData& scene,
                                            float dt,
                                            bool isRuntime,
                                            bool forceSerial) {
        if (dt <= 1e-6f) {
            return;
        }

        auto& registry = scene.GetRegistry();

        thread_local std::vector<entt::entity> candidates;
        candidates.clear();
        for (auto entityID : registry.view<AnimatorComponent>()) {
            const bool hasLookAt = registry.all_of<LookAtIKComponent>(entityID);
            const bool hasHandIK = registry.all_of<HandIKComponent>(entityID);
            const bool hasChainIK = registry.all_of<ChainIKComponent>(entityID);
            const bool hasSpring = registry.all_of<SpringBoneComponent>(entityID);
            if (!hasLookAt && !hasHandIK && !hasChainIK && !hasSpring) {
                continue;
            }
            candidates.push_back(entityID);
        }
        if (candidates.empty()) {
            return;
        }

        std::sort(candidates.begin(), candidates.end(), [](entt::entity a, entt::entity b) {
            return static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
        });

        thread_local std::vector<ProceduralIKWorkItem> workItems;
        workItems.clear();
        workItems.reserve(candidates.size());

        for (entt::entity entityID : candidates) {
            auto& ac = registry.get<AnimatorComponent>(entityID);
            auto* lookAt = registry.try_get<LookAtIKComponent>(entityID);
            auto* handIK = registry.try_get<HandIKComponent>(entityID);
            auto* chainIK = registry.try_get<ChainIKComponent>(entityID);
            auto* springBone = registry.try_get<SpringBoneComponent>(entityID);

            const bool activeEntity = IsEntityActive(registry, entityID, isRuntime);
            const bool ragdollFull = SceneRagdollBridge::IsEntityDrivenByFullRagdoll(scene, entityID);
            const bool validAnimator = ac.Playing && ac.AnimatorInstance && ac.AnimatorInstance->GetSkeleton();

            if (!activeEntity || ragdollFull || !validAnimator) {
                if (lookAt) {
                    lookAt->RuntimeState.Reset();
                    if (!validAnimator && activeEntity) {
                        lookAt->Diagnostic = "LookAtIK requires AnimatorComponent with a valid Skeleton.";
                    } else {
                        lookAt->Diagnostic.clear();
                    }
                }
                if (handIK) {
                    handIK->RuntimeState.Reset();
                    if (!validAnimator && activeEntity) {
                        handIK->Diagnostic = "HandIK requires AnimatorComponent with a valid Skeleton.";
                    } else {
                        handIK->Diagnostic.clear();
                    }
                }
                if (chainIK) {
                    chainIK->RuntimeState.Reset();
                    if (!validAnimator && activeEntity) {
                        chainIK->Diagnostic = "ChainIK requires AnimatorComponent with a valid Skeleton.";
                    } else {
                        chainIK->Diagnostic.clear();
                    }
                }
                if (springBone) {
                    springBone->RuntimeState.Reset();
                    if (!validAnimator && activeEntity) {
                        springBone->Diagnostic = "SpringBone requires AnimatorComponent with a valid Skeleton.";
                    } else {
                        springBone->Diagnostic.clear();
                    }
                }
                continue;
            }

            const bool runLookAt = lookAt && lookAt->Enabled && lookAt->Config.Enabled;
            const bool runHandIK = handIK && handIK->Enabled && !handIK->Chains.empty();
            const bool runChainIK = chainIK && chainIK->Enabled && !chainIK->Chains.empty();
            const bool runSpring = springBone && springBone->Enabled &&
                                   springBone->Config.Enabled && !springBone->Config.Joints.empty();

            if (lookAt && !runLookAt) {
                lookAt->RuntimeState.Reset();
                lookAt->Diagnostic.clear();
            }
            if (handIK && !runHandIK) {
                handIK->RuntimeState.Reset();
                handIK->Diagnostic.clear();
            }
            if (chainIK && !runChainIK) {
                chainIK->RuntimeState.Reset();
                chainIK->Diagnostic.clear();
            }
            if (springBone && !runSpring) {
                springBone->RuntimeState.Reset();
                springBone->Diagnostic.clear();
            }

            if (!runLookAt && !runHandIK && !runChainIK && !runSpring) {
                continue;
            }

            glm::mat4 actorWorld(1.0f);
            const glm::dvec3 actorWorldPosD = ReadSyncedEntityWorldTranslationD(scene, entityID, actorWorld);
            const glm::dmat3 invActorLinearD = ComputeSafeInverseLinearD(actorWorld);
            const glm::quat actorWorldRot = ExtractUnitRotationOrIdentity(actorWorld);
            const glm::quat invActorWorldRot = glm::inverse(actorWorldRot);

            ProceduralIKWorkItem item;
            item.AC = &ac;

            if (runLookAt) {
                item.LookAt = lookAt;
                glm::dvec3 targetWorldD = lookAt->TargetWorldPositionD;
                glm::quat unusedRot(1.0f, 0.0f, 0.0f, 0.0f);
                const bool resolvedEntity = ResolveEntityTargetPose(scene, lookAt->TargetEntityUUID, targetWorldD, unusedRot);
                item.LookAtTargetActive = lookAt->TargetActive || resolvedEntity;
                item.LookAtTargetLocal = WorldDoubleToActorLocal(targetWorldD, actorWorldPosD, invActorLinearD);
            }

            if (runHandIK) {
                item.HandIK = handIK;
                const size_t chainCount = handIK->Chains.size();
                item.HandTargets.resize(chainCount);
                for (size_t i = 0u; i < chainCount; ++i) {
                    HandIKTargetInput& dst = item.HandTargets[i];
                    const bool explicitActive = (i < handIK->TargetActives.size()) ? (handIK->TargetActives[i] != 0u) : false;

                    glm::dvec3 targetWorldD = (i < handIK->TargetWorldPositionsD.size())
                        ? handIK->TargetWorldPositionsD[i]
                        : glm::dvec3(0.0);
                    glm::quat targetWorldRot = (i < handIK->TargetWorldRotations.size())
                        ? handIK->TargetWorldRotations[i]
                        : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

                    const UUID targetUUID = (i < handIK->TargetEntityUUIDs.size()) ? handIK->TargetEntityUUIDs[i] : UUID{ 0 };
                    const bool resolvedTarget = ResolveEntityTargetPose(scene, targetUUID, targetWorldD, targetWorldRot);

                    dst.Active = explicitActive || resolvedTarget;
                    dst.TargetActorLocalPos = WorldDoubleToActorLocal(targetWorldD, actorWorldPosD, invActorLinearD);
                    dst.TargetActorLocalRot = glm::normalize(invActorWorldRot * targetWorldRot);

                    const bool explicitPole = (i < handIK->HasPoleWorldPositions.size()) && (handIK->HasPoleWorldPositions[i] != 0u);
                    glm::dvec3 poleWorldD = (i < handIK->PoleWorldPositionsD.size())
                        ? handIK->PoleWorldPositionsD[i]
                        : glm::dvec3(0.0);
                    glm::quat unusedPoleRot(1.0f, 0.0f, 0.0f, 0.0f);
                    const UUID poleUUID = (i < handIK->PoleEntityUUIDs.size()) ? handIK->PoleEntityUUIDs[i] : UUID{ 0 };
                    const bool resolvedPole = ResolveEntityTargetPose(scene, poleUUID, poleWorldD, unusedPoleRot);
                    dst.HasPoleTarget = explicitPole || resolvedPole;
                    if (dst.HasPoleTarget) {
                        dst.PoleActorLocalPos = WorldDoubleToActorLocal(poleWorldD, actorWorldPosD, invActorLinearD);
                    }
                }
            }

            if (runChainIK) {
                item.ChainIK = chainIK;
                const size_t chainCount = chainIK->Chains.size();
                item.ChainTargets.resize(chainCount);
                for (size_t i = 0u; i < chainCount; ++i) {
                    ChainIKTargetInput& dst = item.ChainTargets[i];
                    const bool explicitActive = (i < chainIK->TargetActives.size()) ? (chainIK->TargetActives[i] != 0u) : false;

                    glm::dvec3 targetWorldD = (i < chainIK->TargetWorldPositionsD.size())
                        ? chainIK->TargetWorldPositionsD[i]
                        : glm::dvec3(0.0);
                    glm::quat unusedTargetRot(1.0f, 0.0f, 0.0f, 0.0f);
                    const UUID targetUUID = (i < chainIK->TargetEntityUUIDs.size()) ? chainIK->TargetEntityUUIDs[i] : UUID{ 0 };
                    const bool resolvedTarget = ResolveEntityTargetPose(scene, targetUUID, targetWorldD, unusedTargetRot);

                    dst.Active = explicitActive || resolvedTarget;
                    dst.TargetActorLocalPos = WorldDoubleToActorLocal(targetWorldD, actorWorldPosD, invActorLinearD);

                    const bool explicitPole = (i < chainIK->HasPoleWorldPositions.size()) && (chainIK->HasPoleWorldPositions[i] != 0u);
                    glm::dvec3 poleWorldD = (i < chainIK->PoleWorldPositionsD.size())
                        ? chainIK->PoleWorldPositionsD[i]
                        : glm::dvec3(0.0);
                    glm::quat unusedPoleRot(1.0f, 0.0f, 0.0f, 0.0f);
                    const UUID poleUUID = (i < chainIK->PoleEntityUUIDs.size()) ? chainIK->PoleEntityUUIDs[i] : UUID{ 0 };
                    const bool resolvedPole = ResolveEntityTargetPose(scene, poleUUID, poleWorldD, unusedPoleRot);
                    dst.HasPoleTarget = explicitPole || resolvedPole;
                    if (dst.HasPoleTarget) {
                        dst.PoleActorLocalPos = WorldDoubleToActorLocal(poleWorldD, actorWorldPosD, invActorLinearD);
                    }
                }
            }

            if (runSpring) {
                item.SpringBone = springBone;
                item.ActorWorldPosD = actorWorldPosD;
                item.ActorWorldMatrix = actorWorld;
            }

            workItems.push_back(std::move(item));
        }

        const uint32_t itemCount = static_cast<uint32_t>(workItems.size());
        if (itemCount == 0u) {
            return;
        }

        const Scene* runtimeScene = scene.GetRuntimeScene();
        const WindField* windField = runtimeScene ? &runtimeScene->GetWindField() : nullptr;
        const double windSimTime = runtimeScene ? runtimeScene->GetDeterministicSimTimeSeconds() : 0.0;

        if (!forceSerial && itemCount > 1u && JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
            ProceduralIKWorkItem* itemsData = workItems.data();
            JobSystem::ParallelFor(itemCount, [itemsData, dt, windField, windSimTime](uint32_t index, uint32_t /*threadNum*/) {
                ExecuteWorkItem(itemsData[index], dt, windField, windSimTime);
            }, 1u);
        } else {
            for (uint32_t i = 0u; i < itemCount; ++i) {
                ExecuteWorkItem(workItems[i], dt, windField, windSimTime);
            }
        }
    }

} // namespace Kite::SceneAnimationDetail
