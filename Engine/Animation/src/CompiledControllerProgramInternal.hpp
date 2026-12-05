#pragma once

#include <Kite/CompiledControllerProgram.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace Kite::Detail {

    inline constexpr float kControllerPi = 3.14159265358979323846f;

    inline double WrapPhase01(double phase) {
        double r = std::fmod(phase, 1.0);
        if (r < 0.0) r += 1.0;
        return r;
    }

    inline float ExtractYawY(const glm::quat& qIn) {
        const glm::quat q = glm::normalize(qIn);
        // Project local +Z forward vector onto XZ plane (Kite +Y up, +Z forward convention).
        const glm::vec3 fwd = q * glm::vec3(0.0f, 0.0f, 1.0f);
        if (std::abs(fwd.x) + std::abs(fwd.z) < 1e-5f) return 0.0f;
        return std::atan2(fwd.x, fwd.z);
    }

    inline float WrapAnglePi(float angle) {
        while (angle > kControllerPi) angle -= 2.0f * kControllerPi;
        while (angle < -kControllerPi) angle += 2.0f * kControllerPi;
        return angle;
    }

    inline glm::quat RemoveYawFromQuat(const glm::quat& qIn, const glm::quat& bindRot) {
        const float yaw = ExtractYawY(qIn) - ExtractYawY(bindRot);
        const glm::quat invYaw = glm::angleAxis(-yaw, glm::vec3(0.0f, 1.0f, 0.0f));
        return glm::normalize(invYaw * glm::normalize(qIn));
    }

    inline bool IsUnconditionalZeroCycleSelfOrLoop(const CompiledTransition& t) {
        if (t.CrossfadeSeconds > 1e-5f || t.HasExitTime) return false;
        if (!t.IsAnyState && t.FromStateIndex != t.ToStateIndex) return false;
        if (t.IsAnyState && !t.CanTransitionToSelf) return false;
        if (t.ConditionGroups.empty()) return true;
        for (const auto& group : t.ConditionGroups) {
            if (group.empty()) return true;
            bool allAlwaysTrue = true;
            for (const auto& c : group) {
                if (c.Operator != ConditionOperator::AlwaysTrue) {
                    allAlwaysTrue = false;
                    break;
                }
            }
            if (allAlwaysTrue) return true;
        }
        return false;
    }

    inline glm::vec3 QuatLogDiff(const glm::quat& src, const glm::quat& dst) {
        const glm::quat qSrc = glm::normalize(src);
        const glm::quat qDst = glm::normalize(dst);
        glm::quat qDiff = qSrc * glm::inverse(qDst);
        if (qDiff.w < 0.0f) {
            qDiff = -qDiff;
        }
        qDiff = glm::normalize(qDiff);
        const glm::vec3 v(qDiff.x, qDiff.y, qDiff.z);
        const float vLen = glm::length(v);
        if (vLen < 1e-6f) {
            return 2.0f * v;
        }
        const float halfAngle = std::atan2(vLen, std::clamp(qDiff.w, -1.0f, 1.0f));
        return (2.0f * halfAngle / vLen) * v;
    }

    inline glm::quat QuatExpOffset(const glm::vec3& rotVec) {
        const float angle = glm::length(rotVec);
        if (angle < 1e-6f) {
            return glm::normalize(glm::quat(1.0f, 0.5f * rotVec.x, 0.5f * rotVec.y, 0.5f * rotVec.z));
        }
        const float half = 0.5f * angle;
        const glm::vec3 axis = rotVec / angle;
        const float s = std::sin(half);
        return glm::quat(std::cos(half), axis.x * s, axis.y * s, axis.z * s);
    }

    inline void EvaluateQuinticKernel(float elapsed, float duration, float& outH0, float& outH1) {
        if (duration <= 1e-6f || elapsed >= duration) {
            outH0 = 0.0f;
            outH1 = 0.0f;
            return;
        }
        const float u = std::clamp(elapsed / duration, 0.0f, 1.0f);
        const float r = 1.0f - u;
        const float r3 = r * r * r;
        outH0 = r3 * (1.0f + 3.0f * u + 6.0f * u * u);
        outH1 = r3 * u * (1.0f + 3.0f * u) * duration;
    }

    inline uint32_t AllocatePoseRegistersLinearScan(std::vector<CompiledPoseOp>& ops, uint32_t vRegCount) {
        if (ops.empty() || vRegCount == 0) return 1;
        constexpr uint16_t kInvalidReg = 0xFFFFu;

        std::vector<uint32_t> firstDef(vRegCount, UINT32_MAX);
        std::vector<uint32_t> lastUse(vRegCount, 0u);
        for (uint32_t opIdx = 0; opIdx < static_cast<uint32_t>(ops.size()); ++opIdx) {
            const auto& op = ops[opIdx];
            auto record = [&](uint16_t r) {
                if (r != kInvalidReg && r < vRegCount) {
                    firstDef[r] = std::min(firstDef[r], opIdx);
                    lastUse[r] = std::max(lastUse[r], opIdx);
                }
            };
            record(op.DstReg);
            record(op.SrcRegA);
            record(op.SrcRegB);
        }

        struct Interval {
            uint32_t VReg;
            uint32_t Start;
            uint32_t End;
        };
        std::vector<Interval> intervals;
        intervals.reserve(vRegCount);
        for (uint32_t r = 0; r < vRegCount; ++r) {
            if (firstDef[r] != UINT32_MAX) {
                intervals.push_back({ r, firstDef[r], std::max(firstDef[r], lastUse[r]) });
            }
        }
        std::sort(intervals.begin(), intervals.end(), [](const Interval& a, const Interval& b) {
            if (a.Start != b.Start) return a.Start < b.Start;
            return a.VReg < b.VReg;
        });

        std::vector<uint16_t> physOfVReg(vRegCount, 0u);
        struct ActivePhys { uint16_t Phys; uint32_t End; };
        std::vector<ActivePhys> active;
        std::vector<uint16_t> freeList;
        uint32_t nextPhys = 0;

        for (const auto& iv : intervals) {
            for (size_t i = 0; i < active.size();) {
                if (active[i].End < iv.Start) {
                    freeList.push_back(active[i].Phys);
                    active[i] = active.back();
                    active.pop_back();
                } else {
                    ++i;
                }
            }
            uint16_t assigned = 0;
            if (!freeList.empty()) {
                auto minIt = std::min_element(freeList.begin(), freeList.end());
                assigned = *minIt;
                freeList.erase(minIt);
            } else {
                assigned = static_cast<uint16_t>(nextPhys++);
            }
            physOfVReg[iv.VReg] = assigned;
            active.push_back({ assigned, iv.End });
        }

        for (auto& op : ops) {
            if (op.DstReg != kInvalidReg && op.DstReg < vRegCount) op.DstReg = physOfVReg[op.DstReg];
            if (op.SrcRegA != kInvalidReg && op.SrcRegA < vRegCount) op.SrcRegA = physOfVReg[op.SrcRegA];
            if (op.SrcRegB != kInvalidReg && op.SrcRegB < vRegCount) op.SrcRegB = physOfVReg[op.SrcRegB];
        }
        return std::max<uint32_t>(1u, nextPhys);
    }

} // namespace Kite::Detail
