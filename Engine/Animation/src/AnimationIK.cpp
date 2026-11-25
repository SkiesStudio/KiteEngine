#include <Axle/AnimationIK.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace Axle {

    namespace {
        bool IsFiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        glm::quat SafeFromToRotation(const glm::vec3& fromDir, const glm::vec3& toDir) {
            const float lenFrom = glm::length(fromDir);
            const float lenTo = glm::length(toDir);
            if (lenFrom < 1e-6f || lenTo < 1e-6f) {
                return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            const glm::vec3 u = fromDir / lenFrom;
            const glm::vec3 v = toDir / lenTo;
            const float cosTheta = std::clamp(glm::dot(u, v), -1.0f, 1.0f);
            if (cosTheta > 1.0f - 1e-6f) {
                return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            if (cosTheta < -1.0f + 1e-6f) {
                glm::vec3 ortho = glm::cross(glm::vec3(1.0f, 0.0f, 0.0f), u);
                if (glm::dot(ortho, ortho) < 1e-6f) {
                    ortho = glm::cross(glm::vec3(0.0f, 0.0f, 1.0f), u);
                }
                return glm::angleAxis(3.14159265358979323846f, glm::normalize(ortho));
            }
            const glm::vec3 axis = glm::cross(u, v);
            glm::quat q(1.0f + cosTheta, axis.x, axis.y, axis.z);
            return glm::normalize(q);
        }

        glm::quat ExtractMatrixRotationOrFallback(const glm::mat4& m, const glm::quat& fallback) {
            glm::mat3 basis(m);
            for (int c = 0; c < 3; ++c) {
                const float l = glm::length(basis[c]);
                if (!std::isfinite(l) || l < 1e-6f) return fallback;
                basis[c] /= l;
            }
            // Handle reflection consistently with BoneTransform::TryFromMatrix.
            if (glm::dot(basis[0], glm::cross(basis[1], basis[2])) < 0.0f) {
                basis[0] = -basis[0];
            }
            const glm::quat q = glm::normalize(glm::quat_cast(basis));
            return (std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w)) ? q : fallback;
        }
    } // namespace

    bool AnimationIKSolver::IsBoneAncestorOf(const Skeleton& skeleton, int potentialAncestor, int boneIndex) {
        if (potentialAncestor < 0 || boneIndex < 0 ||
            potentialAncestor >= static_cast<int>(skeleton.GetBoneCount()) ||
            boneIndex >= static_cast<int>(skeleton.GetBoneCount())) {
            return false;
        }
        int cur = boneIndex;
        size_t steps = 0;
        const size_t maxSteps = skeleton.GetBoneCount();
        while (cur >= 0 && steps <= maxSteps) {
            if (cur == potentialAncestor) return true;
            cur = skeleton.GetBones()[static_cast<size_t>(cur)].ParentID;
            ++steps;
        }
        return false;
    }

    bool AnimationIKSolver::SolveFootIK(AnimationPose& ioPose,
                                        const Skeleton& skeleton,
                                        const std::vector<size_t>& evalOrder,
                                        const glm::mat4& entityWorldMatrix,
                                        const ContactTraceFn& traceFn,
                                        const FootIKConfig& config,
                                        float fixedDt,
                                        FootIKRuntimeState& ioState,
                                        std::string* outDiagnostic) {
        if (outDiagnostic) outDiagnostic->clear();

        const size_t boneCount = skeleton.GetBoneCount();
        if (!config.Enabled || boneCount == 0 || ioPose.Transforms.size() != boneCount || evalOrder.size() != boneCount) {
            return false;
        }
        if (config.Feet.empty()) {
            return true;
        }

        const float detWorld = glm::determinant(glm::mat3(entityWorldMatrix));
        if (!std::isfinite(detWorld) || std::abs(detWorld) < 1e-8f) {
            if (outDiagnostic) *outDiagnostic = "Non-invertible entity world matrix for Foot IK";
            ioState.Reset();
            return false;
        }
        const glm::mat4 invEntityWorld = glm::inverse(entityWorldMatrix);

        auto& globals = ioState.ScratchGlobals;
        if (!ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals)) {
            if (outDiagnostic) *outDiagnostic = "Failed computing skeletal global matrices before Foot IK";
            ioState.Reset();
            return false;
        }

        const size_t footCount = config.Feet.size();
        if (ioState.SmoothedFootOffsetY.size() != footCount) {
            ioState.SmoothedFootOffsetY.assign(footCount, 0.0f);
        }
        if (ioState.LastContacts.size() != footCount) {
            ioState.LastContacts.resize(footCount);
        }
        std::fill(ioState.LastContacts.begin(), ioState.LastContacts.end(), FootContactSample{});

        auto& resolved = ioState.ScratchChains;
        if (resolved.size() != footCount) {
            resolved.resize(footCount);
        }
        std::fill(resolved.begin(), resolved.end(), FootIKResolvedChain{});

        float minWalkableDeltaY = std::numeric_limits<float>::max();
        bool anyWalkableHit = false;
        size_t validChainCount = 0;
        size_t invalidChainCount = 0;

        // 1. Validate chains & query post-step ground contacts.
        for (size_t i = 0; i < footCount; ++i) {
            const auto& chain = config.Feet[i];
            if (chain.Weight <= 1e-5f || !std::isfinite(chain.Weight)) continue;

            const int hipIdx = skeleton.FindBoneIndex(chain.HipBoneName);
            const int kneeIdx = skeleton.FindBoneIndex(chain.KneeBoneName);
            const int ankleIdx = skeleton.FindBoneIndex(chain.AnkleBoneName);

            if (hipIdx < 0 || kneeIdx < 0 || ankleIdx < 0 ||
                hipIdx == kneeIdx || kneeIdx == ankleIdx ||
                !IsBoneAncestorOf(skeleton, hipIdx, kneeIdx) ||
                !IsBoneAncestorOf(skeleton, kneeIdx, ankleIdx)) {
                ++invalidChainCount;
                if (outDiagnostic && outDiagnostic->empty()) {
                    *outDiagnostic = "Invalid two-bone IK chain hierarchy for '" + chain.Label + "'";
                }
                continue;
            }

            ++validChainCount;

            resolved[i].Valid = true;
            resolved[i].HipIdx = hipIdx;
            resolved[i].KneeIdx = kneeIdx;
            resolved[i].AnkleIdx = ankleIdx;
            resolved[i].BaseAnkleObjPos = glm::vec3(globals[static_cast<size_t>(ankleIdx)][3]);
            resolved[i].TargetAnkleObjPos = resolved[i].BaseAnkleObjPos;

            if (!traceFn) continue;

            const glm::vec3 ankleWorld = glm::vec3(entityWorldMatrix * glm::vec4(resolved[i].BaseAnkleObjPos, 1.0f));
            const glm::vec3 traceOrigin = ankleWorld + glm::vec3(0.0f, std::max(0.0f, chain.TraceStartAboveAnkle), 0.0f);
            FootContactSample sample;
            if (traceFn(chain, traceOrigin, glm::vec3(0.0f, -1.0f, 0.0f), std::max(0.01f, chain.TraceMaxDistance), sample) &&
                sample.HasHit && IsFiniteVec3(sample.ContactWorldPoint) && IsFiniteVec3(sample.ContactWorldNormal)) {

                const float nLen = glm::length(sample.ContactWorldNormal);
                const glm::vec3 unitNormal = (nLen > 1e-5f) ? (sample.ContactWorldNormal / nLen) : glm::vec3(0.0f, 1.0f, 0.0f);
                const float cosSlope = std::clamp(glm::dot(unitNormal, glm::vec3(0.0f, 1.0f, 0.0f)), -1.0f, 1.0f);
                const float slopeAngle = std::acos(cosSlope);
                sample.Walkable = (slopeAngle <= chain.MaxSlopeRadians);
                sample.FootTargetWorldY = sample.ContactWorldPoint.y + chain.FootSoleHeight;
                sample.RequiredVerticalShift = sample.FootTargetWorldY - ankleWorld.y;

                if (sample.Walkable) {
                    const glm::vec3 desiredWorldPos(ankleWorld.x, sample.FootTargetWorldY, ankleWorld.z);
                    const glm::vec3 desiredObjPos = glm::vec3(invEntityWorld * glm::vec4(desiredWorldPos, 1.0f));
                    resolved[i].TargetAnkleObjPos = desiredObjPos;
                    resolved[i].DesiredFootDeltaObjY = desiredObjPos.y - resolved[i].BaseAnkleObjPos.y;
                    minWalkableDeltaY = std::min(minWalkableDeltaY, resolved[i].DesiredFootDeltaObjY);
                    anyWalkableHit = true;
                }
            }
            ioState.LastContacts[i] = sample;
        }

        if (validChainCount == 0 && invalidChainCount > 0) {
            ioState.Reset();
            return false;
        }

        // 2. Bounded Pelvis vertical adjustment.
        float desiredPelvisShift = 0.0f;
        if (anyWalkableHit) {
            const float stepDown = std::max(0.0f, config.MaxPelvisStepDown);
            const float stepUp = std::max(0.0f, config.MaxPelvisStepUp);
            desiredPelvisShift = std::clamp(minWalkableDeltaY, -stepDown, stepUp);
        }

        if (ioState.ContinuityValid && config.PelvisSmoothSpeed > 0.0f && fixedDt > 0.0f) {
            const float alpha = 1.0f - std::exp(-config.PelvisSmoothSpeed * fixedDt);
            ioState.SmoothedPelvisOffsetY += (desiredPelvisShift - ioState.SmoothedPelvisOffsetY) * alpha;
        } else {
            ioState.SmoothedPelvisOffsetY = desiredPelvisShift;
        }

        const int pelvisIdx = !config.PelvisBoneName.empty() ? skeleton.FindBoneIndex(config.PelvisBoneName) : -1;
        if (pelvisIdx >= 0 && std::abs(ioState.SmoothedPelvisOffsetY) > 1e-6f) {
            const int pelvisParent = skeleton.GetBones()[static_cast<size_t>(pelvisIdx)].ParentID;
            const glm::mat4 parentGlobal = (pelvisParent >= 0 && static_cast<size_t>(pelvisParent) < boneCount)
                ? globals[static_cast<size_t>(pelvisParent)] : glm::mat4(1.0f);
            const glm::vec3 localDelta = glm::mat3(glm::inverse(parentGlobal)) * glm::vec3(0.0f, ioState.SmoothedPelvisOffsetY, 0.0f);
            if (IsFiniteVec3(localDelta)) {
                ioPose.Transforms[static_cast<size_t>(pelvisIdx)].Translation += localDelta;
            }
            ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals);
        }

        // 3. Solve analytical Two-Bone IK per foot cleanly.
        const float maxReachRatio = std::clamp(config.MaxReachRatio, 0.5f, 0.9999f);
        for (size_t i = 0; i < footCount; ++i) {
            const auto& chain = config.Feet[i];
            const auto& rc = resolved[i];
            if (!rc.Valid) continue;

            const bool targetActive = ioState.LastContacts[i].HasHit && ioState.LastContacts[i].Walkable;
            const float desiredFootShift = targetActive ? rc.DesiredFootDeltaObjY : ioState.SmoothedPelvisOffsetY;

            if (ioState.ContinuityValid && config.FootSmoothSpeed > 0.0f && fixedDt > 0.0f) {
                const float alpha = 1.0f - std::exp(-config.FootSmoothSpeed * fixedDt);
                ioState.SmoothedFootOffsetY[i] += (desiredFootShift - ioState.SmoothedFootOffsetY[i]) * alpha;
            } else {
                ioState.SmoothedFootOffsetY[i] = desiredFootShift;
            }

            if (std::abs(ioState.SmoothedFootOffsetY[i] - ioState.SmoothedPelvisOffsetY) <= 1e-6f && !targetActive) {
                continue;
            }

            const glm::vec3 targetObjPos(rc.TargetAnkleObjPos.x,
                                         rc.BaseAnkleObjPos.y + ioState.SmoothedFootOffsetY[i],
                                         rc.TargetAnkleObjPos.z);

            const glm::vec3 hipPos = glm::vec3(globals[static_cast<size_t>(rc.HipIdx)][3]);
            const glm::vec3 kneePos = glm::vec3(globals[static_cast<size_t>(rc.KneeIdx)][3]);
            const glm::vec3 anklePos = glm::vec3(globals[static_cast<size_t>(rc.AnkleIdx)][3]);

            if (glm::length(targetObjPos - anklePos) <= 1e-4f) {
                continue;
            }

            const glm::vec3 v1 = kneePos - hipPos;
            const glm::vec3 v2 = anklePos - kneePos;
            const float l1 = glm::length(v1);
            const float l2 = glm::length(v2);
            if (l1 < 1e-4f || l2 < 1e-4f) {
                if (outDiagnostic && outDiagnostic->empty()) {
                    *outDiagnostic = "Near-zero limb bone length in '" + chain.Label + "'";
                }
                continue;
            }

            const glm::vec3 toTarget = targetObjPos - hipPos;
            const float rawDist = glm::length(toTarget);
            const float minReach = std::abs(l1 - l2) + 1e-4f;
            const float maxReach = (l1 + l2) * maxReachRatio;
            const float clampedDist = std::clamp(rawDist, minReach, std::max(minReach + 1e-4f, maxReach));

            glm::vec3 targetDir = (rawDist > 1e-6f) ? (toTarget / rawDist) : glm::normalize(v1 + v2);
            if (!IsFiniteVec3(targetDir) || glm::length(targetDir) < 0.5f) {
                targetDir = glm::vec3(0.0f, -1.0f, 0.0f);
            }
            const glm::vec3 clampedTarget = hipPos + targetDir * clampedDist;

            // Choose stable bend direction: preserve natural animation bend plane when flexed,
            // fall back cleanly to pole hint near straight-leg singularities.
            glm::vec3 bendNormal = glm::cross(v1, v2);
            const float bendArea = glm::length(bendNormal);
            glm::vec3 kneeSideDir(0.0f);
            if (bendArea > 1e-4f * l1 * l2) {
                kneeSideDir = glm::cross(targetDir, bendNormal / bendArea);
            }
            if (glm::length(kneeSideDir) < 1e-4f) {
                glm::vec3 poleObj = glm::mat3(globals[static_cast<size_t>(rc.HipIdx)]) * chain.PoleOffsetLocal;
                if (glm::length(poleObj) < 1e-4f) poleObj = glm::vec3(0.0f, 0.0f, 1.0f);
                glm::vec3 ortho = poleObj - glm::dot(poleObj, targetDir) * targetDir;
                if (glm::length(ortho) < 1e-4f) {
                    ortho = glm::cross(targetDir, glm::vec3(1.0f, 0.0f, 0.0f));
                    if (glm::length(ortho) < 1e-4f) ortho = glm::cross(targetDir, glm::vec3(0.0f, 0.0f, 1.0f));
                }
                kneeSideDir = glm::normalize(ortho);
            } else {
                kneeSideDir = glm::normalize(kneeSideDir);
            }

            const float cosAlpha = std::clamp(
                (l1 * l1 + clampedDist * clampedDist - l2 * l2) / (2.0f * l1 * clampedDist), -1.0f, 1.0f);
            const float sinAlpha = std::sqrt(std::max(0.0f, 1.0f - cosAlpha * cosAlpha));
            const glm::vec3 desiredKneePos = hipPos + targetDir * (l1 * cosAlpha) + kneeSideDir * (l1 * sinAlpha);

            const float w = std::clamp(chain.Weight, 0.0f, 1.0f);

            // Rotate Hip joint into alignment with desiredKneePos using pure orthonormal basis quaternions.
            const glm::quat hipDeltaObj = SafeFromToRotation(v1, desiredKneePos - hipPos);
            const int hipParent = skeleton.GetBones()[static_cast<size_t>(rc.HipIdx)].ParentID;
            const glm::quat hipParentRot = (hipParent >= 0 && static_cast<size_t>(hipParent) < boneCount)
                ? ExtractMatrixRotationOrFallback(globals[static_cast<size_t>(hipParent)], glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            const glm::quat baseHipRot = glm::normalize(ioPose.Transforms[static_cast<size_t>(rc.HipIdx)].Rotation);
            const glm::quat curHipGlobalRot = ExtractMatrixRotationOrFallback(globals[static_cast<size_t>(rc.HipIdx)], hipParentRot * baseHipRot);
            glm::quat targetHipRot = glm::normalize(glm::inverse(hipParentRot) * hipDeltaObj * curHipGlobalRot);
            if (glm::dot(baseHipRot, targetHipRot) < 0.0f) targetHipRot = -targetHipRot;
            ioPose.Transforms[static_cast<size_t>(rc.HipIdx)].Rotation = glm::normalize(glm::slerp(baseHipRot, targetHipRot, w));

            // Recompute globals to rotate Knee cleanly relative to updated Hip.
            ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals);

            const glm::vec3 curKneePos = glm::vec3(globals[static_cast<size_t>(rc.KneeIdx)][3]);
            const glm::vec3 curAnklePos = glm::vec3(globals[static_cast<size_t>(rc.AnkleIdx)][3]);
            const glm::quat kneeDeltaObj = SafeFromToRotation(curAnklePos - curKneePos, clampedTarget - curKneePos);
            const int kneeParent = skeleton.GetBones()[static_cast<size_t>(rc.KneeIdx)].ParentID;
            const glm::quat kneeParentRot = (kneeParent >= 0 && static_cast<size_t>(kneeParent) < boneCount)
                ? ExtractMatrixRotationOrFallback(globals[static_cast<size_t>(kneeParent)], glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            const glm::quat baseKneeRot = glm::normalize(ioPose.Transforms[static_cast<size_t>(rc.KneeIdx)].Rotation);
            const glm::quat curKneeGlobalRot = ExtractMatrixRotationOrFallback(globals[static_cast<size_t>(rc.KneeIdx)], kneeParentRot * baseKneeRot);
            glm::quat targetKneeRot = glm::normalize(glm::inverse(kneeParentRot) * kneeDeltaObj * curKneeGlobalRot);
            if (glm::dot(baseKneeRot, targetKneeRot) < 0.0f) targetKneeRot = -targetKneeRot;
            ioPose.Transforms[static_cast<size_t>(rc.KneeIdx)].Rotation = glm::normalize(glm::slerp(baseKneeRot, targetKneeRot, w));

            ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals);
        }

        ioState.ContinuityValid = true;
        return true;
    }

}
