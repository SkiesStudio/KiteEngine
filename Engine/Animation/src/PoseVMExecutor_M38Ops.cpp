#include "CompiledControllerProgramInternal.hpp"
#include <algorithm>
#include <cmath>

namespace Kite {

    void AnimatorInstanceState::ExecuteRuntimeRetargetOp(const CompiledPoseOp& op, PoseEvalScratch& scratch) {
        if (!m_Program || op.DataIndex < 0 ||
            static_cast<size_t>(op.DataIndex) >= m_Program->RuntimeRetargetNodes.size()) {
            return;
        }
        const auto& rtNode = m_Program->RuntimeRetargetNodes[static_cast<size_t>(op.DataIndex)];
        if (!rtNode.Table) return;

        auto& dst = scratch.Registers[op.DstReg];
        const size_t rtIdx = static_cast<size_t>(op.DataIndex);
        if (rtIdx < m_RuntimeRetargetStates.size() && m_RuntimeRetargetStates[rtIdx].HasExternalSourcePose) {
            rtNode.Table->Evaluate(m_RuntimeRetargetStates[rtIdx].ExternalSourcePose,
                                   dst.Pose, scratch.RetargetScratch);
        } else if (rtNode.SourceClip) {
            const float clipT = (rtIdx < m_RuntimeRetargetStates.size())
                ? static_cast<float>(m_RuntimeRetargetStates[rtIdx].ClipTime)
                : 0.0f;
            ChannelKeyCursor* cursors = (rtIdx < m_RuntimeRetargetStates.size() &&
                                         !m_RuntimeRetargetStates[rtIdx].SourceCursors.empty())
                ? m_RuntimeRetargetStates[rtIdx].SourceCursors.data()
                : nullptr;
            rtNode.Table->EvaluateFromClip(*rtNode.SourceClip, clipT, rtNode.Loop,
                                           dst.Pose, scratch.RetargetScratch,
                                           rtNode.SourceBoneToChannel.empty() ? nullptr : &rtNode.SourceBoneToChannel,
                                           cursors);
        }
    }

    void AnimatorInstanceState::StepMotionMatchingAndRetarget(float fixedDt, PoseEvalScratch& scratch) {
        if (!m_Program) return;

        if (m_CurrentStateIndex >= 0 && static_cast<size_t>(m_CurrentStateIndex) < m_Program->States.size()) {
            const auto& curState = m_Program->States[static_cast<size_t>(m_CurrentStateIndex)];
            if (curState.NodeType == AnimationNodeType::MotionMatching) {
                const float curSpeed = std::max(0.0f, curState.SpeedMultiplier);
                m_MotionMatchActiveTime += static_cast<double>(fixedDt) * static_cast<double>(curSpeed);
                m_MotionMatchSearchAccum += fixedDt;
                if (m_MotionMatchActiveDbClip < 0 || m_MotionMatchSearchAccum >= curState.MotionMatchSearchInterval) {
                    m_MotionMatchSearchAccum = 0.0f;
                    ++m_MotionMatchSearchCount;
                    PoseSearchResult matchRes{};
                    if (curState.PoseDatabase && !curState.PoseDatabase->IsEmpty()) {
                        const uint32_t curDbClip = (m_MotionMatchActiveDbClip >= 0)
                            ? static_cast<uint32_t>(m_MotionMatchActiveDbClip)
                            : UINT32_MAX;
                        matchRes = curState.PoseDatabase->Query(m_MotionMatchQuery, curDbClip,
                                                                static_cast<float>(m_MotionMatchActiveTime));
                    }
                    m_LastMotionMatchResult = matchRes;
                    if (matchRes.Valid && matchRes.ClipIndex < curState.PoseDbClipToProgramClip.size()) {
                        const int32_t targetProgClip = curState.PoseDbClipToProgramClip[matchRes.ClipIndex];
                        const bool clipChanged = (static_cast<int32_t>(matchRes.ClipIndex) != m_MotionMatchActiveDbClip);
                        const bool largeTimeJump = (std::abs(static_cast<double>(matchRes.SampleTime) - m_MotionMatchActiveTime) > 0.15);
                        if (targetProgClip >= 0 && (clipChanged || largeTimeJump)) {
                            if (m_MotionMatchActiveDbClip >= 0) {
                                CaptureInertializationForClipJump(
                                    m_FinalLocalPose,
                                    m_FinalCurves.empty() ? nullptr : m_FinalCurves.data(),
                                    m_PrevEvaluatedPose,
                                    m_PrevEvaluatedCurves.empty() ? nullptr : m_PrevEvaluatedCurves.data(),
                                    m_LastEvalDt > 1e-6f ? m_LastEvalDt : fixedDt,
                                    targetProgClip,
                                    matchRes.SampleTime,
                                    curState.Loop,
                                    curState.MotionMatchInertializeSeconds,
                                    scratch);
                                ++m_MotionMatchJumpCount;
                            }
                            m_MotionMatchActiveDbClip = static_cast<int32_t>(matchRes.ClipIndex);
                            m_MotionMatchActiveTime = static_cast<double>(matchRes.SampleTime);
                            for (auto& ch : m_BaseSourceCursors.ChannelCursors) {
                                std::fill(ch.begin(), ch.end(), ChannelKeyCursor{});
                            }
                            for (auto& cu : m_BaseSourceCursors.CurveCursors) {
                                std::fill(cu.begin(), cu.end(), CurveKeyCursor{});
                            }
                        }
                    } else if (!matchRes.Valid) {
                        m_MotionMatchActiveDbClip = -1;
                    }
                }
            }
        }

        for (size_t rtIdx = 0; rtIdx < m_RuntimeRetargetStates.size() && rtIdx < m_Program->RuntimeRetargetNodes.size(); ++rtIdx) {
            const auto& rtNode = m_Program->RuntimeRetargetNodes[rtIdx];
            if (rtNode.SourceClip && !m_RuntimeRetargetStates[rtIdx].HasExternalSourcePose) {
                m_RuntimeRetargetStates[rtIdx].ClipTime += static_cast<double>(fixedDt) * static_cast<double>(rtNode.SpeedMultiplier);
            }
        }
    }

    void AnimatorInstanceState::SetRuntimeRetargetSourcePose(uint32_t nodeIndex, const AnimationPose& sourcePose) {
        if (nodeIndex >= m_RuntimeRetargetStates.size()) return;
        auto& rtState = m_RuntimeRetargetStates[nodeIndex];
        rtState.ExternalSourcePose = sourcePose;
        rtState.HasExternalSourcePose = true;
    }

    void AnimatorInstanceState::ClearRuntimeRetargetSourcePose(uint32_t nodeIndex) {
        if (nodeIndex >= m_RuntimeRetargetStates.size()) return;
        m_RuntimeRetargetStates[nodeIndex].HasExternalSourcePose = false;
    }

    void AnimatorInstanceState::SetMotionMatchQuery(const PoseSearchQuery& query) {
        m_MotionMatchQuery = query;
        m_HasMotionMatchQuery = true;
    }

} // namespace Kite
