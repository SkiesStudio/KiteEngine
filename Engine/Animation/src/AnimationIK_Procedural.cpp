#include <Kite/AnimationIK.hpp>
#include "AnimationIKInternal.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Kite {

    using namespace AnimationIKDetail;

    bool AnimationIKSolver::SolveLookAtIK(AnimationPose& ioPose,
                                          const Skeleton& skeleton,
                                          const std::vector<size_t>& evalOrder,
                                          const glm::vec3& targetActorLocalPos,
                                          bool targetActive,
                                          const LookAtIKConfig& config,
                                          float fixedDt,
                                          LookAtIKRuntimeState& ioState,
                                          std::string* outDiagnostic) {
        if (outDiagnostic) outDiagnostic->clear();

        const size_t boneCount = skeleton.GetBoneCount();
        if (boneCount == 0 || ioPose.Transforms.size() != boneCount || evalOrder.size() != boneCount) {
            return false;
        }
        if (!config.Enabled || config.MasterWeight <= 1e-5f || !targetActive || config.Bones.empty()) {
            ioState.ContinuityValid = false;
            return true;
        }
        if (!IsFiniteVec3(targetActorLocalPos)) {
            if (outDiagnostic) *outDiagnostic = "LookAtIK target position is non-finite";
            ioState.ContinuityValid = false;
            return false;
        }

        if (ioState.ContinuityValid && config.SmoothSpeed > 0.0f && fixedDt > 0.0f) {
            const float alpha = 1.0f - std::exp(-config.SmoothSpeed * fixedDt);
            ioState.SmoothedTargetLocalPos = glm::mix(ioState.SmoothedTargetLocalPos, targetActorLocalPos, alpha);
        } else {
            ioState.SmoothedTargetLocalPos = targetActorLocalPos;
            ioState.ContinuityValid = true;
        }

        glm::vec3 fwdLocal = (glm::dot(config.LocalForwardAxis, config.LocalForwardAxis) > 1e-6f)
            ? glm::normalize(config.LocalForwardAxis)
            : glm::vec3(0.0f, 0.0f, 1.0f);
        glm::vec3 upSeed = (glm::dot(config.LocalUpAxis, config.LocalUpAxis) > 1e-6f)
            ? glm::normalize(config.LocalUpAxis)
            : glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 upLocal = ProjectOrthogonal(upSeed, fwdLocal, glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::vec3 rightLocal = glm::normalize(glm::cross(upLocal, fwdLocal));

        struct ResolvedEntry {
            int BoneIdx = -1;
            size_t EvalPos = 0u;
            const LookAtBoneEntry* Entry = nullptr;
        };
        std::vector<ResolvedEntry> sortedEntries;
        sortedEntries.reserve(config.Bones.size());
        size_t missingCount = 0u;
        for (const auto& entry : config.Bones) {
            const int bIdx = skeleton.FindBoneIndex(entry.BoneName);
            if (bIdx < 0 || static_cast<size_t>(bIdx) >= boneCount) {
                ++missingCount;
                continue;
            }
            size_t orderPos = boneCount;
            for (size_t ePos = 0u; ePos < evalOrder.size(); ++ePos) {
                if (evalOrder[ePos] == static_cast<size_t>(bIdx)) {
                    orderPos = ePos;
                    break;
                }
            }
            sortedEntries.push_back({ bIdx, orderPos, &entry });
        }

        if (sortedEntries.empty()) {
            if (missingCount > 0u && outDiagnostic) {
                *outDiagnostic = "LookAtIK could not find any configured bones in skeleton";
            }
            return missingCount == 0u;
        }

        std::sort(sortedEntries.begin(), sortedEntries.end(),
                  [](const ResolvedEntry& a, const ResolvedEntry& b) {
                      return a.EvalPos < b.EvalPos;
                  });

        auto& globals = ioState.ScratchGlobals;
        if (!ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals)) {
            if (outDiagnostic) *outDiagnostic = "LookAtIK failed computing skeletal global matrices";
            return false;
        }

        const float masterW = std::clamp(config.MasterWeight, 0.0f, 1.0f);
        for (const auto& resolved : sortedEntries) {
            const size_t bIdx = static_cast<size_t>(resolved.BoneIdx);
            const auto& entry = *resolved.Entry;
            const float effW = std::clamp(entry.Weight, 0.0f, 1.0f) * masterW;
            if (effW <= 1e-5f) continue;

            const glm::vec3 bonePos(globals[bIdx][3]);
            const glm::vec3 toTarget = ioState.SmoothedTargetLocalPos - bonePos;
            const float dist = glm::length(toTarget);
            if (!std::isfinite(dist) || dist < 1e-5f) continue;

            const glm::quat boneGlobalRot = ExtractMatrixRotationOrFallback(
                globals[bIdx], glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            const glm::vec3 targetDirBone = glm::inverse(boneGlobalRot) * (toTarget / dist);

            const float fwdComp = glm::dot(targetDirBone, fwdLocal);
            const float rightComp = glm::dot(targetDirBone, rightLocal);
            const float upComp = glm::dot(targetDirBone, upLocal);
            const float rawYaw = std::atan2(rightComp, fwdComp);
            const float horizLen = std::hypot(fwdComp, rightComp);
            const float rawPitch = std::atan2(upComp, std::max(horizLen, 1e-6f));

            const float maxYaw = std::max(0.0f, entry.MaxYawRadians);
            const float maxPitch = std::max(0.0f, entry.MaxPitchRadians);
            const float clampedYaw = std::clamp(rawYaw * effW, -maxYaw, maxYaw);
            const float clampedPitch = std::clamp(rawPitch * effW, -maxPitch, maxPitch);

            const float cosP = std::cos(clampedPitch);
            const glm::vec3 desiredDirLocal = glm::normalize(
                fwdLocal * (cosP * std::cos(clampedYaw)) +
                rightLocal * (cosP * std::sin(clampedYaw)) +
                upLocal * std::sin(clampedPitch));

            const glm::quat localDelta = SafeFromToRotation(fwdLocal, desiredDirLocal);
            const glm::quat baseLocal = SafeNormalizeQuat(ioPose.Transforms[bIdx].Rotation);
            ioPose.Transforms[bIdx].Rotation = SafeNormalizeQuat(baseLocal * localDelta);

            ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals);
        }
        return true;
    }

    bool AnimationIKSolver::SolveHandIK(AnimationPose& ioPose,
                                        const Skeleton& skeleton,
                                        const std::vector<size_t>& evalOrder,
                                        std::span<const HandIKChainConfig> chains,
                                        std::span<const HandIKTargetInput> targets,
                                        float fixedDt,
                                        HandIKRuntimeState& ioState,
                                        std::string* outDiagnostic) {
        if (outDiagnostic) outDiagnostic->clear();

        const size_t boneCount = skeleton.GetBoneCount();
        if (boneCount == 0 || ioPose.Transforms.size() != boneCount || evalOrder.size() != boneCount) {
            return false;
        }
        if (chains.empty()) {
            return true;
        }

        const size_t n = chains.size();
        if (ioState.SmoothedTargetPos.size() != n) {
            ioState.SmoothedTargetPos.resize(n, glm::vec3(0.0f));
        }
        if (ioState.ContinuityValid.size() != n) {
            ioState.ContinuityValid.resize(n, uint8_t{ 0 });
        }

        auto& globals = ioState.ScratchGlobals;
        if (!ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals)) {
            if (outDiagnostic) *outDiagnostic = "HandIK failed computing skeletal global matrices";
            return false;
        }

        const auto& bones = skeleton.GetBones();
        size_t validCount = 0u;
        size_t invalidHierarchyCount = 0u;

        for (size_t i = 0u; i < n; ++i) {
            const auto& chain = chains[i];
            const HandIKTargetInput target = (i < targets.size()) ? targets[i] : HandIKTargetInput{};
            const float posW = std::clamp(chain.PositionWeight, 0.0f, 1.0f);
            if (!target.Active || posW <= 1e-5f || !IsFiniteVec3(target.TargetActorLocalPos)) {
                ioState.ContinuityValid[i] = 0u;
                continue;
            }

            const int shoulderIdx = skeleton.FindBoneIndex(chain.UpperArmBoneName);
            const int elbowIdx = skeleton.FindBoneIndex(chain.ForearmBoneName);
            const int wristIdx = skeleton.FindBoneIndex(chain.HandBoneName);
            if (shoulderIdx < 0 || elbowIdx < 0 || wristIdx < 0 ||
                shoulderIdx == elbowIdx || elbowIdx == wristIdx ||
                !IsBoneAncestorOf(skeleton, shoulderIdx, elbowIdx) ||
                !IsBoneAncestorOf(skeleton, elbowIdx, wristIdx)) {
                ++invalidHierarchyCount;
                if (outDiagnostic && outDiagnostic->empty()) {
                    *outDiagnostic = "Invalid two-bone HandIK hierarchy for '" + chain.Label + "'";
                }
                ioState.ContinuityValid[i] = 0u;
                continue;
            }
            ++validCount;

            if (ioState.ContinuityValid[i] && chain.SmoothSpeed > 0.0f && fixedDt > 0.0f) {
                const float alpha = 1.0f - std::exp(-chain.SmoothSpeed * fixedDt);
                ioState.SmoothedTargetPos[i] = glm::mix(ioState.SmoothedTargetPos[i], target.TargetActorLocalPos, alpha);
            } else {
                ioState.SmoothedTargetPos[i] = target.TargetActorLocalPos;
                ioState.ContinuityValid[i] = 1u;
            }

            const glm::vec3 targetPos = ioState.SmoothedTargetPos[i];
            const glm::vec3 shoulderPos(globals[static_cast<size_t>(shoulderIdx)][3]);
            const glm::vec3 elbowPos(globals[static_cast<size_t>(elbowIdx)][3]);
            const glm::vec3 wristPos(globals[static_cast<size_t>(wristIdx)][3]);

            const glm::vec3 v1 = elbowPos - shoulderPos;
            const glm::vec3 v2 = wristPos - elbowPos;
            const float l1 = glm::length(v1);
            const float l2 = glm::length(v2);
            if (l1 < 1e-4f || l2 < 1e-4f) {
                if (outDiagnostic && outDiagnostic->empty()) {
                    *outDiagnostic = "Near-zero arm segment length for HandIK '" + chain.Label + "'";
                }
                continue;
            }

            const glm::vec3 toTarget = targetPos - shoulderPos;
            const float rawDist = glm::length(toTarget);
            const float minReach = std::abs(l1 - l2) + 1e-4f;
            const float maxReach = (l1 + l2) * std::clamp(chain.MaxReachRatio, 0.5f, 0.9999f);
            const float clampedDist = std::clamp(rawDist, minReach, std::max(minReach + 1e-4f, maxReach));
            glm::vec3 targetDir = (rawDist > 1e-6f) ? (toTarget / rawDist) : glm::normalize(v1 + v2);
            if (!IsFiniteVec3(targetDir) || glm::length(targetDir) < 0.5f) {
                targetDir = glm::vec3(0.0f, -1.0f, 0.0f);
            }
            const glm::vec3 clampedTarget = shoulderPos + targetDir * clampedDist;

            glm::vec3 elbowSideDir(0.0f);
            if (target.HasPoleTarget && IsFiniteVec3(target.PoleActorLocalPos)) {
                const glm::vec3 poleVec = target.PoleActorLocalPos - shoulderPos;
                elbowSideDir = ProjectOrthogonal(poleVec, targetDir, glm::vec3(0.0f, 0.0f, -1.0f));
            } else {
                const glm::vec3 bendNormal = glm::cross(v1, v2);
                const float bendArea = glm::length(bendNormal);
                if (bendArea > 1e-4f * l1 * l2) {
                    elbowSideDir = glm::normalize(glm::cross(targetDir, bendNormal / bendArea));
                } else {
                    const glm::vec3 poleObj = glm::mat3(globals[static_cast<size_t>(shoulderIdx)]) * chain.PoleOffsetLocal;
                    elbowSideDir = ProjectOrthogonal(poleObj, targetDir, glm::vec3(0.0f, 0.0f, -1.0f));
                }
            }

            const float cosAlpha = std::clamp(
                (l1 * l1 + clampedDist * clampedDist - l2 * l2) / (2.0f * l1 * clampedDist), -1.0f, 1.0f);
            const float sinAlpha = std::sqrt(std::max(0.0f, 1.0f - cosAlpha * cosAlpha));
            const glm::vec3 desiredElbowPos = shoulderPos + targetDir * (l1 * cosAlpha) + elbowSideDir * (l1 * sinAlpha);

            // Upper arm rotation
            const glm::quat shoulderDelta = SafeFromToRotation(v1, desiredElbowPos - shoulderPos);
            const int shoulderParent = bones[static_cast<size_t>(shoulderIdx)].ParentID;
            const glm::quat shoulderParentRot = (shoulderParent >= 0 && static_cast<size_t>(shoulderParent) < boneCount)
                ? ExtractMatrixRotationOrFallback(globals[static_cast<size_t>(shoulderParent)], glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            const glm::quat baseShoulderRot = SafeNormalizeQuat(ioPose.Transforms[static_cast<size_t>(shoulderIdx)].Rotation);
            const glm::quat curShoulderGlobalRot = ExtractMatrixRotationOrFallback(
                globals[static_cast<size_t>(shoulderIdx)], shoulderParentRot * baseShoulderRot);
            glm::quat targetShoulderRot = SafeNormalizeQuat(glm::inverse(shoulderParentRot) * shoulderDelta * curShoulderGlobalRot);
            if (glm::dot(baseShoulderRot, targetShoulderRot) < 0.0f) targetShoulderRot = -targetShoulderRot;
            ioPose.Transforms[static_cast<size_t>(shoulderIdx)].Rotation =
                SafeNormalizeQuat(glm::slerp(baseShoulderRot, targetShoulderRot, posW));

            ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals);

            // Forearm rotation
            const glm::vec3 curElbowPos(globals[static_cast<size_t>(elbowIdx)][3]);
            const glm::vec3 curWristPos(globals[static_cast<size_t>(wristIdx)][3]);
            const glm::quat elbowDelta = SafeFromToRotation(curWristPos - curElbowPos, clampedTarget - curElbowPos);
            const int elbowParent = bones[static_cast<size_t>(elbowIdx)].ParentID;
            const glm::quat elbowParentRot = (elbowParent >= 0 && static_cast<size_t>(elbowParent) < boneCount)
                ? ExtractMatrixRotationOrFallback(globals[static_cast<size_t>(elbowParent)], glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            const glm::quat baseElbowRot = SafeNormalizeQuat(ioPose.Transforms[static_cast<size_t>(elbowIdx)].Rotation);
            const glm::quat curElbowGlobalRot = ExtractMatrixRotationOrFallback(
                globals[static_cast<size_t>(elbowIdx)], elbowParentRot * baseElbowRot);
            glm::quat targetElbowRot = SafeNormalizeQuat(glm::inverse(elbowParentRot) * elbowDelta * curElbowGlobalRot);
            if (glm::dot(baseElbowRot, targetElbowRot) < 0.0f) targetElbowRot = -targetElbowRot;
            ioPose.Transforms[static_cast<size_t>(elbowIdx)].Rotation =
                SafeNormalizeQuat(glm::slerp(baseElbowRot, targetElbowRot, posW));

            ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals);

            // Optional wrist target orientation match
            const float rotW = std::clamp(chain.RotationWeight, 0.0f, 1.0f) * posW;
            if (rotW > 1e-5f && IsFiniteQuat(target.TargetActorLocalRot)) {
                const int wristParent = bones[static_cast<size_t>(wristIdx)].ParentID;
                const glm::quat wristParentRot = (wristParent >= 0 && static_cast<size_t>(wristParent) < boneCount)
                    ? ExtractMatrixRotationOrFallback(globals[static_cast<size_t>(wristParent)], glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
                    : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                const glm::quat baseWristRot = SafeNormalizeQuat(ioPose.Transforms[static_cast<size_t>(wristIdx)].Rotation);
                glm::quat targetWristLocal = SafeNormalizeQuat(
                    glm::inverse(wristParentRot) * SafeNormalizeQuat(target.TargetActorLocalRot));
                if (glm::dot(baseWristRot, targetWristLocal) < 0.0f) targetWristLocal = -targetWristLocal;
                ioPose.Transforms[static_cast<size_t>(wristIdx)].Rotation =
                    SafeNormalizeQuat(glm::slerp(baseWristRot, targetWristLocal, rotW));
                ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals);
            }
        }

        return !(validCount == 0u && invalidHierarchyCount > 0u);
    }

} // namespace Kite
