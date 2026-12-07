#include <Kite/SpringBoneSolver.hpp>
#include "AnimationIKInternal.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Kite {

    using namespace AnimationIKDetail;

    namespace {

        struct WorldCapsule {
            glm::dvec3 PosAD{ 0.0 };
            glm::dvec3 PosBD{ 0.0 };
            float Radius = 0.0f;
        };

        glm::vec3 ClosestPointOnSegment(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b) noexcept {
            const glm::vec3 ab = b - a;
            const float abLenSq = glm::dot(ab, ab);
            if (abLenSq < 1e-8f) {
                return a;
            }
            const float t = std::clamp(glm::dot(p - a, ab) / abLenSq, 0.0f, 1.0f);
            return a + ab * t;
        }

        glm::vec3 ClampDirectionToCone(const glm::vec3& dir,
                                       const glm::vec3& coneAxis,
                                       float maxConeAngleRad) noexcept {
            const float cosMax = std::cos(std::clamp(maxConeAngleRad, 0.0f, 3.14159265f));
            const float d = std::clamp(glm::dot(dir, coneAxis), -1.0f, 1.0f);
            if (d >= cosMax) {
                return dir;
            }
            const glm::quat q = SafeFromToRotation(coneAxis, dir);
            const float curAngle = std::acos(d);
            if (curAngle < 1e-6f) {
                return coneAxis;
            }
            const float ratio = std::clamp(maxConeAngleRad / curAngle, 0.0f, 1.0f);
            const glm::quat clampedQ = SafeNormalizeQuat(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), q, ratio));
            return glm::normalize(clampedQ * coneAxis);
        }

    } // namespace

    bool SpringBoneSolver::Solve(AnimationPose& ioPose,
                                 const Skeleton& skeleton,
                                 const std::vector<size_t>& evalOrder,
                                 const glm::dvec3& actorWorldPosD,
                                 const glm::mat4& actorWorldMatrix,
                                 const SpringBoneConfig& config,
                                 float fixedDt,
                                 const WindSampleFn& windSampleFn,
                                 SpringBoneRuntimeState& ioState,
                                 std::string* outDiagnostic) {
        if (outDiagnostic) outDiagnostic->clear();

        const size_t boneCount = skeleton.GetBoneCount();
        if (boneCount == 0 || ioPose.Transforms.size() != boneCount || evalOrder.size() != boneCount) {
            return false;
        }
        if (!config.Enabled || config.Joints.empty() || fixedDt <= 1e-6f) {
            return true;
        }

        const glm::mat3 linearF(actorWorldMatrix);
        const glm::dmat3 worldFromActorLinearD{ linearF };
        const double det = glm::determinant(worldFromActorLinearD);
        const glm::dmat3 invWorldLinearD = (std::isfinite(det) && std::abs(det) >= 1e-12)
            ? glm::inverse(worldFromActorLinearD)
            : glm::dmat3(1.0);

        auto actorLocalToWorldD = [&](const glm::vec3& actorLocalPos) -> glm::dvec3 {
            return actorWorldPosD + worldFromActorLinearD * glm::dvec3(actorLocalPos);
        };

        bool teleported = !ioState.ActorInitialized;
        if (ioState.ActorInitialized && config.TeleportResetDistance > 0.0f) {
            const glm::dvec3 deltaD = actorWorldPosD - ioState.PrevActorWorldPosD;
            const double moveSq = glm::dot(deltaD, deltaD);
            const double resetDist = static_cast<double>(config.TeleportResetDistance);
            if (!std::isfinite(moveSq) || moveSq > resetDist * resetDist) {
                teleported = true;
            }
        }
        ioState.PrevActorWorldPosD = actorWorldPosD;
        ioState.ActorInitialized = true;

        if (ioState.JointStates.size() != config.Joints.size()) {
            ioState.JointStates.assign(config.Joints.size(), SpringBoneJointState{});
            teleported = true;
        }
        if (teleported) {
            for (auto& js : ioState.JointStates) {
                js.Initialized = false;
                js.TipWorldVel = glm::vec3(0.0f);
            }
        }

        auto& globals = ioState.ScratchGlobals;
        if (!ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals)) {
            if (outDiagnostic) *outDiagnostic = "SpringBoneSolver failed computing skeletal global matrices";
            return false;
        }

        // Resolve capsule colliders into LWC double world space for this tick.
        std::vector<WorldCapsule> worldCapsules;
        worldCapsules.reserve(config.Colliders.size());
        for (const auto& cap : config.Colliders) {
            if (cap.Radius <= 0.0f) continue;
            glm::mat4 capMat(1.0f);
            if (!cap.BoneName.empty()) {
                const int capBone = skeleton.FindBoneIndex(cap.BoneName);
                if (capBone < 0 || static_cast<size_t>(capBone) >= boneCount) {
                    continue;
                }
                capMat = globals[static_cast<size_t>(capBone)];
            }
            const glm::vec3 localA(capMat * glm::vec4(cap.OffsetA, 1.0f));
            const glm::vec3 localB(capMat * glm::vec4(cap.OffsetB, 1.0f));
            WorldCapsule wc;
            wc.PosAD = actorLocalToWorldD(localA);
            wc.PosBD = actorLocalToWorldD(localB);
            wc.Radius = cap.Radius;
            worldCapsules.push_back(wc);
        }

        // Topologically sort joint indices by evalOrder so parent links precede children.
        struct ResolvedSpringJoint {
            size_t ConfigIndex = 0u;
            int BoneIdx = -1;
            int ChildBoneIdx = -1;
            size_t EvalPos = 0u;
        };
        std::vector<ResolvedSpringJoint> sortedJoints;
        sortedJoints.reserve(config.Joints.size());
        size_t missingCount = 0u;

        for (size_t j = 0u; j < config.Joints.size(); ++j) {
            const int bIdx = skeleton.FindBoneIndex(config.Joints[j].BoneName);
            if (bIdx < 0 || static_cast<size_t>(bIdx) >= boneCount) {
                ++missingCount;
                continue;
            }
            int childIdx = -1;
            if (!config.Joints[j].ChildTipBoneName.empty()) {
                childIdx = skeleton.FindBoneIndex(config.Joints[j].ChildTipBoneName);
            }
            size_t orderPos = boneCount;
            for (size_t ePos = 0u; ePos < evalOrder.size(); ++ePos) {
                if (evalOrder[ePos] == static_cast<size_t>(bIdx)) {
                    orderPos = ePos;
                    break;
                }
            }
            sortedJoints.push_back({ j, bIdx, childIdx, orderPos });
        }

        if (sortedJoints.empty()) {
            if (missingCount > 0u && outDiagnostic) {
                *outDiagnostic = "SpringBoneSolver could not find any configured bones in skeleton";
            }
            return missingCount == 0u;
        }

        std::sort(sortedJoints.begin(), sortedJoints.end(),
                  [](const ResolvedSpringJoint& a, const ResolvedSpringJoint& b) {
                      return a.EvalPos < b.EvalPos;
                  });

        const auto& bones = skeleton.GetBones();
        const int substeps = std::clamp(
            static_cast<int>(std::ceil(fixedDt / std::max(1e-4f, config.MaxSubstepDt))), 1, 8);
        const float subDt = fixedDt / static_cast<float>(substeps);
        const float maxSpeed = std::max(0.1f, config.MaxTipSpeed);

        for (const auto& entry : sortedJoints) {
            const auto& cfg = config.Joints[entry.ConfigIndex];
            auto& st = ioState.JointStates[entry.ConfigIndex];
            const size_t bIdx = static_cast<size_t>(entry.BoneIdx);
            const float weight = std::clamp(cfg.Weight, 0.0f, 1.0f);

            const glm::vec3 bonePosLocal(globals[bIdx][3]);
            const glm::dvec3 boneWorldPosD = actorLocalToWorldD(bonePosLocal);

            glm::vec3 restOffsetLocal(0.0f);
            if (entry.ChildBoneIdx >= 0 && static_cast<size_t>(entry.ChildBoneIdx) < boneCount) {
                restOffsetLocal = glm::vec3(globals[static_cast<size_t>(entry.ChildBoneIdx)][3]) - bonePosLocal;
            }
            if (glm::length(restOffsetLocal) < 1e-4f) {
                const glm::vec3 aimSeed = (glm::dot(cfg.LocalAimAxis, cfg.LocalAimAxis) > 1e-6f)
                    ? glm::normalize(cfg.LocalAimAxis)
                    : glm::vec3(0.0f, 1.0f, 0.0f);
                const glm::quat boneGlobalRot = ExtractMatrixRotationOrFallback(
                    globals[bIdx], glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
                restOffsetLocal = (boneGlobalRot * aimSeed) * std::max(1e-3f, cfg.TipBoneLength);
            }

            const glm::vec3 restDirLocal = glm::normalize(restOffsetLocal);
            const glm::vec3 restOffsetWorld = glm::vec3(worldFromActorLinearD * glm::dvec3(restOffsetLocal));
            const float worldBoneLen = glm::length(restOffsetWorld);
            if (!std::isfinite(worldBoneLen) || worldBoneLen < 1e-4f) {
                continue;
            }
            const glm::vec3 restDirWorld = restOffsetWorld / worldBoneLen;

            const glm::vec3 prevOffsetCheck = glm::vec3(st.TipWorldPosD - boneWorldPosD);
            if (!st.Initialized || !IsFiniteVec3(prevOffsetCheck) || !IsFiniteVec3(st.TipWorldVel)) {
                st.TipWorldPosD = boneWorldPosD + glm::dvec3(restOffsetWorld);
                st.TipWorldVel = glm::vec3(0.0f);
                st.Initialized = true;
            }

            const glm::vec3 windVel = (windSampleFn && cfg.WindDrag > 0.0f)
                ? windSampleFn(st.TipWorldPosD)
                : glm::vec3(0.0f);
            const glm::vec3 safeWindVel = IsFiniteVec3(windVel) ? windVel : glm::vec3(0.0f);
            const float dampFactor = std::exp(-std::max(0.0f, cfg.Damping) * subDt);
            const float stiffness = std::max(0.0f, cfg.Stiffness);

            glm::vec3 tipOffset = glm::vec3(st.TipWorldPosD - boneWorldPosD);

            for (int step = 0; step < substeps; ++step) {
                glm::vec3 accel = (restOffsetWorld - tipOffset) * stiffness;
                accel += config.Gravity * cfg.GravityFactor;
                if (cfg.WindDrag > 0.0f) {
                    accel += (safeWindVel - st.TipWorldVel) * cfg.WindDrag;
                }

                st.TipWorldVel += accel * subDt;
                st.TipWorldVel *= dampFactor;
                const float speed = glm::length(st.TipWorldVel);
                if (speed > maxSpeed) {
                    st.TipWorldVel *= (maxSpeed / speed);
                }

                tipOffset += st.TipWorldVel * subDt;

                // Iterative projection: cone limit + fixed length + capsule collider push-out
                glm::vec3 finalDir = restDirWorld;
                for (int proj = 0; proj < 4; ++proj) {
                    for (const auto& wc : worldCapsules) {
                        const glm::vec3 capA = glm::vec3(wc.PosAD - boneWorldPosD);
                        const glm::vec3 capB = glm::vec3(wc.PosBD - boneWorldPosD);
                        const glm::vec3 closest = ClosestPointOnSegment(tipOffset, capA, capB);
                        const glm::vec3 diff = tipOffset - closest;
                        const float minDist = wc.Radius + std::max(0.0f, cfg.ColliderRadius);
                        const float dLen = glm::length(diff);
                        if (dLen < minDist) {
                            const glm::vec3 pushDir = (dLen > 1e-5f) ? (diff / dLen) : restDirWorld;
                            tipOffset = closest + pushDir * minDist;
                            const float intoColVel = glm::dot(st.TipWorldVel, pushDir);
                            if (intoColVel < 0.0f) {
                                st.TipWorldVel -= pushDir * intoColVel;
                            }
                        }
                    }

                    const float offLen = glm::length(tipOffset);
                    finalDir = (offLen > 1e-5f) ? (tipOffset / offLen) : restDirWorld;
                    finalDir = ClampDirectionToCone(finalDir, restDirWorld, cfg.MaxConeAngleRadians);
                    tipOffset = finalDir * worldBoneLen;
                }

                // Remove radial velocity so inextensible constraint never induces jitter.
                st.TipWorldVel -= finalDir * glm::dot(st.TipWorldVel, finalDir);
            }

            st.TipWorldPosD = boneWorldPosD + glm::dvec3(tipOffset);

            if (weight <= 1e-5f) {
                continue;
            }

            const glm::vec3 solvedDirLocalRaw = glm::vec3(invWorldLinearD * glm::dvec3(tipOffset));
            const float solvedDirLen = glm::length(solvedDirLocalRaw);
            if (!std::isfinite(solvedDirLen) || solvedDirLen < 1e-5f) {
                continue;
            }
            const glm::vec3 solvedDirLocal = solvedDirLocalRaw / solvedDirLen;

            const glm::quat deltaActor = SafeFromToRotation(restDirLocal, solvedDirLocal);
            const int parent = bones[bIdx].ParentID;
            const glm::quat parentRot = (parent >= 0 && static_cast<size_t>(parent) < boneCount)
                ? ExtractMatrixRotationOrFallback(globals[static_cast<size_t>(parent)], glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            const glm::quat baseLocal = SafeNormalizeQuat(ioPose.Transforms[bIdx].Rotation);
            const glm::quat curGlobalRot = ExtractMatrixRotationOrFallback(globals[bIdx], parentRot * baseLocal);
            glm::quat targetLocal = SafeNormalizeQuat(glm::inverse(parentRot) * deltaActor * curGlobalRot);
            if (glm::dot(baseLocal, targetLocal) < 0.0f) {
                targetLocal = -targetLocal;
            }
            ioPose.Transforms[bIdx].Rotation = SafeNormalizeQuat(glm::slerp(baseLocal, targetLocal, weight));
            ioPose.ComputeGlobalMatricesWithOrder(skeleton, evalOrder, globals);
        }

        return true;
    }

} // namespace Kite
