#include "CompiledControllerProgramInternal.hpp"
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace Kite {
    using namespace Kite::Detail;

    void AnimatorInstanceState::ApplyInertializerToRegister(PoseRegister& reg, bool curvesOnly,
                                                            const BoneLODPlan* lodPlan) const {
        if (!m_Inertializer.Active || m_Inertializer.Elapsed >= m_Inertializer.Duration) return;
        float h0 = 0.0f, h1 = 0.0f;
        EvaluateQuinticKernel(m_Inertializer.Elapsed, m_Inertializer.Duration, h0, h1);
        if (!curvesOnly) {
            const size_t boneCount = std::min(reg.Pose.Transforms.size(), m_Inertializer.TransX0.size());
            auto applyBone = [&](size_t b) {
                auto& xf = reg.Pose.Transforms[b];
                xf.Translation += m_Inertializer.TransX0[b] * h0 + m_Inertializer.TransV0[b] * h1;
                const glm::vec3 pRot = m_Inertializer.RotX0[b] * h0 + m_Inertializer.RotV0[b] * h1;
                xf.Rotation = glm::normalize(QuatExpOffset(pRot) * glm::normalize(xf.Rotation));
                xf.Scale = glm::max(xf.Scale + m_Inertializer.ScaleX0[b] * h0 + m_Inertializer.ScaleV0[b] * h1, glm::vec3(1e-4f));
            };
            if (lodPlan && lodPlan->IsValidFor(boneCount) && !lodPlan->IsFullSkeleton()) {
                for (uint32_t b : lodPlan->RetainedOrder) {
                    applyBone(static_cast<size_t>(b));
                }
            } else {
                for (size_t b = 0; b < boneCount; ++b) {
                    applyBone(b);
                }
            }
        }
        const size_t curveCount = std::min(reg.Curves.size(), m_Inertializer.CurveX0.size());
        for (size_t c = 0; c < curveCount; ++c) {
            reg.Curves[c] += m_Inertializer.CurveX0[c] * h0 + m_Inertializer.CurveV0[c] * h1;
        }
    }

    void AnimatorInstanceState::CaptureInertializationOnTransition(const AnimationPose& srcPose, const float* srcCurves,
                                                                   const AnimationPose& prevSrcPose, const float* prevSrcCurves,
                                                                   float srcDt, int32_t targetStateIndex, float blendDuration,
                                                                   PoseEvalScratch& scratch) {
        if (!m_Program || !m_Program->Rig || blendDuration <= 1e-5f) {
            m_Inertializer.Active = false;
            return;
        }
        const size_t boneCount = m_Program->Rig->GetBoneCount();
        const size_t curveCount = m_Program->CurveNames.size();
        scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                               static_cast<uint32_t>(boneCount),
                               static_cast<uint32_t>(curveCount),
                               std::max<size_t>(1u, m_Program->Ops.size()));

        constexpr float kEps = 1e-3f;
        const float targetSpeed = (targetStateIndex >= 0 && static_cast<size_t>(targetStateIndex) < m_Program->States.size())
            ? std::max(0.0f, m_Program->States[static_cast<size_t>(targetStateIndex)].SpeedMultiplier)
            : 1.0f;
        const float dstDur = std::max(1e-5f, GetStateEffectiveDuration(targetStateIndex, true));
        const double dstAdvanceEps = static_cast<double>(kEps) * static_cast<double>(targetSpeed);
        const double dstPhaseEps = dstAdvanceEps / static_cast<double>(dstDur);

        auto& regDst0 = scratch.Registers[2];
        auto& regDstEps = scratch.Registers[3];
        SampleStatePoseAndCurves(targetStateIndex, 0.0, 0.0, nullptr, scratch,
                                 &regDst0.Pose, curveCount ? regDst0.Curves.data() : nullptr);
        SampleStatePoseAndCurves(targetStateIndex, dstPhaseEps, dstAdvanceEps, nullptr, scratch,
                                 &regDstEps.Pose, curveCount ? regDstEps.Curves.data() : nullptr);

        m_Inertializer.Active = true;
        m_Inertializer.Elapsed = 0.0f;
        m_Inertializer.Duration = blendDuration;

        const float invSrcDt = (srcDt > 1e-6f) ? (1.0f / srcDt) : 0.0f;
        const float invDstDt = 1.0f / kEps;
        const bool havePrev = (invSrcDt > 0.0f) && (prevSrcPose.Transforms.size() == boneCount);

        for (size_t b = 0; b < boneCount; ++b) {
            const auto& s0 = srcPose.Transforms[b];
            const auto& d0 = regDst0.Pose.Transforms[b];
            const auto& de = regDstEps.Pose.Transforms[b];

            m_Inertializer.TransX0[b] = s0.Translation - d0.Translation;
            const glm::vec3 vSrcT = havePrev ? (s0.Translation - prevSrcPose.Transforms[b].Translation) * invSrcDt : glm::vec3(0.0f);
            const glm::vec3 vDstT = (de.Translation - d0.Translation) * invDstDt;
            m_Inertializer.TransV0[b] = vSrcT - vDstT;

            m_Inertializer.RotX0[b] = QuatLogDiff(s0.Rotation, d0.Rotation);
            const glm::vec3 vSrcR = havePrev ? QuatLogDiff(s0.Rotation, prevSrcPose.Transforms[b].Rotation) * invSrcDt : glm::vec3(0.0f);
            const glm::vec3 vDstR = QuatLogDiff(de.Rotation, d0.Rotation) * invDstDt;
            m_Inertializer.RotV0[b] = vSrcR - vDstR;

            m_Inertializer.ScaleX0[b] = s0.Scale - d0.Scale;
            const glm::vec3 vSrcS = havePrev ? (s0.Scale - prevSrcPose.Transforms[b].Scale) * invSrcDt : glm::vec3(0.0f);
            const glm::vec3 vDstS = (de.Scale - d0.Scale) * invDstDt;
            m_Inertializer.ScaleV0[b] = vSrcS - vDstS;
        }
        for (size_t c = 0; c < curveCount; ++c) {
            const float s0c = srcCurves ? srcCurves[c] : 0.0f;
            const float d0c = regDst0.Curves[c];
            const float dec = regDstEps.Curves[c];
            m_Inertializer.CurveX0[c] = s0c - d0c;
            const float vSrcC = (havePrev && prevSrcCurves) ? (s0c - prevSrcCurves[c]) * invSrcDt : 0.0f;
            const float vDstC = (dec - d0c) * invDstDt;
            m_Inertializer.CurveV0[c] = vSrcC - vDstC;
        }
    }

    void AnimatorInstanceState::CaptureInertializationForClipJump(
        const AnimationPose& srcPose, const float* srcCurves,
        const AnimationPose& prevSrcPose, const float* prevSrcCurves,
        float srcDt, int32_t targetClipIndex, float targetTimeSeconds,
        bool loop, float blendDuration, PoseEvalScratch& scratch) {
        if (!m_Program || !m_Program->Rig || blendDuration <= 1e-5f ||
            targetClipIndex < 0 || static_cast<size_t>(targetClipIndex) >= m_Program->Clips.size()) {
            return;
        }
        const size_t boneCount = m_Program->Rig->GetBoneCount();
        const size_t curveCount = m_Program->CurveNames.size();
        scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                               static_cast<uint32_t>(boneCount),
                               static_cast<uint32_t>(curveCount),
                               std::max<size_t>(1u, m_Program->Ops.size()));

        constexpr float kEps = 1e-3f;
        auto& regDst0 = scratch.Registers[2];
        auto& regDstEps = scratch.Registers[3];
        SampleClipAndCurves(targetClipIndex, targetTimeSeconds, loop, nullptr, nullptr,
                            &regDst0.Pose, curveCount ? regDst0.Curves.data() : nullptr);
        SampleClipAndCurves(targetClipIndex, targetTimeSeconds + kEps, loop, nullptr, nullptr,
                            &regDstEps.Pose, curveCount ? regDstEps.Curves.data() : nullptr);

        m_Inertializer.Active = true;
        m_Inertializer.Elapsed = 0.0f;
        m_Inertializer.Duration = blendDuration;

        const float invSrcDt = (srcDt > 1e-6f) ? (1.0f / srcDt) : 0.0f;
        const float invDstDt = 1.0f / kEps;
        const bool havePrev = (invSrcDt > 0.0f) && (prevSrcPose.Transforms.size() == boneCount);

        for (size_t b = 0; b < boneCount; ++b) {
            const auto& s0 = srcPose.Transforms[b];
            const auto& d0 = regDst0.Pose.Transforms[b];
            const auto& de = regDstEps.Pose.Transforms[b];

            m_Inertializer.TransX0[b] = s0.Translation - d0.Translation;
            const glm::vec3 vSrcT = havePrev ? (s0.Translation - prevSrcPose.Transforms[b].Translation) * invSrcDt : glm::vec3(0.0f);
            const glm::vec3 vDstT = (de.Translation - d0.Translation) * invDstDt;
            m_Inertializer.TransV0[b] = vSrcT - vDstT;

            m_Inertializer.RotX0[b] = QuatLogDiff(s0.Rotation, d0.Rotation);
            const glm::vec3 vSrcR = havePrev ? QuatLogDiff(s0.Rotation, prevSrcPose.Transforms[b].Rotation) * invSrcDt : glm::vec3(0.0f);
            const glm::vec3 vDstR = QuatLogDiff(de.Rotation, d0.Rotation) * invDstDt;
            m_Inertializer.RotV0[b] = vSrcR - vDstR;

            m_Inertializer.ScaleX0[b] = s0.Scale - d0.Scale;
            const glm::vec3 vSrcS = havePrev ? (s0.Scale - prevSrcPose.Transforms[b].Scale) * invSrcDt : glm::vec3(0.0f);
            const glm::vec3 vDstS = (de.Scale - d0.Scale) * invDstDt;
            m_Inertializer.ScaleV0[b] = vSrcS - vDstS;
        }
        for (size_t c = 0; c < curveCount; ++c) {
            const float s0c = srcCurves ? srcCurves[c] : 0.0f;
            const float d0c = regDst0.Curves[c];
            const float dec = regDstEps.Curves[c];
            m_Inertializer.CurveX0[c] = s0c - d0c;
            const float vSrcC = (havePrev && prevSrcCurves) ? (s0c - prevSrcCurves[c]) * invSrcDt : 0.0f;
            const float vDstC = (dec - d0c) * invDstDt;
            m_Inertializer.CurveV0[c] = vSrcC - vDstC;
        }
    }

    bool AnimatorInstanceState::CheckAndStartTransition(bool allowInterruption, PoseEvalScratch& scratch) {
        if (!m_Program || m_CurrentStateIndex < 0) return false;
        if (m_IsTransitioning && !allowInterruption) return false;

        const int32_t activeCheckState = m_IsTransitioning ? m_TargetStateIndex : m_CurrentStateIndex;
        if (activeCheckState < 0 || static_cast<size_t>(activeCheckState) >= m_Program->States.size()) return false;
        const auto& curState = m_Program->States[static_cast<size_t>(activeCheckState)];
        const double activePhase = m_IsTransitioning ? m_TargetPhase : m_CurrentPhase;

        for (size_t tIdx : m_Program->SortedTransitionOrder) {
            const auto& t = m_Program->Transitions[tIdx];

            if (m_IsTransitioning) {
                if (!t.AllowInterruption || t.Priority <= m_ActiveTransitionPriority) continue;
            }

            if (t.IsAnyState) {
                if (!t.CanTransitionToSelf && t.ToStateIndex == activeCheckState) continue;
            } else {
                if (t.FromStateIndex != activeCheckState) continue;
            }

            if (t.HasExitTime) {
                const double threshold = std::clamp(static_cast<double>(t.ExitPhase), 0.0, 1.0);
                if (curState.Loop) {
                    const double nearestCycle = std::round(activePhase - threshold);
                    if (nearestCycle < 0.0 || std::abs(activePhase - (nearestCycle + threshold)) > 1e-5) continue;
                } else if (activePhase + 1e-5 < threshold) {
                    continue;
                }
            }

            int32_t winningGroup = -1;
            if (!EvaluateTransition(static_cast<int32_t>(tIdx), winningGroup)) continue;

            // Consume triggers ONLY from the winning condition group on commit!
            if (winningGroup >= 0 && static_cast<size_t>(winningGroup) < t.ConditionGroups.size()) {
                for (const auto& cond : t.ConditionGroups[static_cast<size_t>(winningGroup)]) {
                    if (cond.Operator == ConditionOperator::Triggered && cond.ParameterIndex >= 0) {
                        const uint32_t slot = m_Program->Parameters[static_cast<size_t>(cond.ParameterIndex)].TypedSlotIndex;
                        m_TriggerFlags[slot] = 0;
                    }
                }
            }

            const size_t boneCount = m_Program->Rig ? m_Program->Rig->GetBoneCount() : 0;
            const size_t curveCount = m_Program->CurveNames.size();
            scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                                   static_cast<uint32_t>(boneCount),
                                   static_cast<uint32_t>(curveCount),
                                   std::max<size_t>(1u, m_Program->Ops.size()));

            auto resetTargetCursors = [&]() {
                for (auto& ch : m_BaseTargetCursors.ChannelCursors) std::fill(ch.begin(), ch.end(), ChannelKeyCursor{});
                for (auto& cu : m_BaseTargetCursors.CurveCursors) std::fill(cu.begin(), cu.end(), CurveKeyCursor{});
            };
            auto resetSourceCursors = [&]() {
                for (auto& ch : m_BaseSourceCursors.ChannelCursors) std::fill(ch.begin(), ch.end(), ChannelKeyCursor{});
                for (auto& cu : m_BaseSourceCursors.CurveCursors) std::fill(cu.begin(), cu.end(), CurveKeyCursor{});
            };

            if (t.CrossfadeSeconds <= 0.0f) {
                m_CurrentStateIndex = t.ToStateIndex;
                m_CurrentPhase = 0.0;
                m_CurrentTime = 0.0;
                m_BasePlaybackId = ++m_NextPlaybackId;
                m_BaseEmitZeroPending = true;
                resetSourceCursors();
                m_IsTransitioning = false;
                m_TargetStateIndex = -1;
                m_TargetPhase = 0.0;
                m_TargetTime = 0.0;
                m_TransitionDuration = 0.0f;
                m_TransitionElapsed = 0.0f;
                m_ActiveTransitionPriority = -2147483647;
                m_InterruptedFadeActive = false;
                m_Inertializer.Active = false;
                m_Inertializer.Elapsed = 0.0f;
            } else if (t.BlendMode == TransitionBlendMode::Inertialize) {
                constexpr float kEps = 1e-3f;
                auto& regSrc0 = scratch.Registers[0];
                auto& regSrcPrev = scratch.Registers[1];
                float* curves0 = curveCount ? regSrc0.Curves.data() : nullptr;
                float* curvesPrev = curveCount ? regSrcPrev.Curves.data() : nullptr;

                auto computePrevStateSample = [&](int32_t stIdx, double phase, double time, AnimationPose& outP, float* outC) {
                    const auto& st = m_Program->States[static_cast<size_t>(stIdx)];
                    const float stSpd = std::max(0.0f, st.SpeedMultiplier);
                    const double stDur = std::max(1e-5f, GetStateEffectiveDuration(stIdx, true));
                    const double dtClip = static_cast<double>(kEps) * static_cast<double>(stSpd);
                    const double prevTime = st.Loop ? (time - dtClip) : std::max(0.0, time - dtClip);
                    const double prevPhase = st.Loop ? (phase - dtClip / stDur) : std::max(0.0, prevTime / stDur);
                    SampleStatePoseAndCurves(stIdx, prevPhase, prevTime, nullptr, scratch, &outP, outC);
                };

                if (m_IsTransitioning && m_TargetStateIndex >= 0) {
                    const float alpha = GetTransitionProgress();
                    const float alphaPrev = (m_TransitionDuration > 1e-6f)
                        ? std::clamp((m_TransitionElapsed - kEps) / m_TransitionDuration, 0.0f, 1.0f)
                        : alpha;
                    auto& regTgt = scratch.Registers[2];
                    auto& regTgtPrev = scratch.Registers[3];
                    float* tCurves0 = curveCount ? regTgt.Curves.data() : nullptr;
                    float* tCurvesPrev = curveCount ? regTgtPrev.Curves.data() : nullptr;
                    SampleStatePoseAndCurves(m_TargetStateIndex, m_TargetPhase, m_TargetTime, nullptr, scratch, &regTgt.Pose, tCurves0);
                    computePrevStateSample(m_TargetStateIndex, m_TargetPhase, m_TargetTime, regTgtPrev.Pose, tCurvesPrev);

                    if (m_InterruptedFadeActive) {
                        AnimationPose::BlendInPlace(m_InterruptedBasePose, regTgt.Pose, alpha, regSrc0.Pose);
                        AnimationPose::BlendInPlace(m_InterruptedBasePose, regTgtPrev.Pose, alphaPrev, regSrcPrev.Pose);
                        for (size_t c = 0; c < curveCount; ++c) {
                            regSrc0.Curves[c] = std::lerp(m_InterruptedBaseCurves[c], regTgt.Curves[c], alpha);
                            regSrcPrev.Curves[c] = std::lerp(m_InterruptedBaseCurves[c], regTgtPrev.Curves[c], alphaPrev);
                        }
                    } else {
                        auto& regSrcTmp = scratch.Registers[1];
                        SampleStatePoseAndCurves(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, nullptr, scratch,
                                                 &regSrcTmp.Pose, curveCount ? regSrcTmp.Curves.data() : nullptr);
                        AnimationPose::BlendInPlace(regSrcTmp.Pose, regTgt.Pose, alpha, regSrc0.Pose);
                        for (size_t c = 0; c < curveCount; ++c) {
                            regSrc0.Curves[c] = std::lerp(regSrcTmp.Curves[c], regTgt.Curves[c], alpha);
                        }
                        computePrevStateSample(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, regSrcTmp.Pose,
                                               curveCount ? regSrcTmp.Curves.data() : nullptr);
                        AnimationPose::BlendInPlace(regSrcTmp.Pose, regTgtPrev.Pose, alphaPrev, regSrcPrev.Pose);
                        for (size_t c = 0; c < curveCount; ++c) {
                            regSrcPrev.Curves[c] = std::lerp(regSrcTmp.Curves[c], regTgtPrev.Curves[c], alphaPrev);
                        }
                    }
                } else {
                    SampleStatePoseAndCurves(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, nullptr, scratch, &regSrc0.Pose, curves0);
                    computePrevStateSample(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, regSrcPrev.Pose, curvesPrev);
                }

                // Fold currently active base inertializer into outgoing state sample + derivative if active.
                if (m_Inertializer.Active && m_Inertializer.Elapsed < m_Inertializer.Duration) {
                    const float t0 = m_Inertializer.Elapsed;
                    const float tPrev = t0 - kEps;
                    float h0 = 0.0f, h1 = 0.0f;
                    EvaluateQuinticKernel(t0, m_Inertializer.Duration, h0, h1);
                    float ph0 = 1.0f, ph1 = tPrev;
                    if (tPrev >= 0.0f) {
                        EvaluateQuinticKernel(tPrev, m_Inertializer.Duration, ph0, ph1);
                    }
                    for (size_t b = 0; b < boneCount; ++b) {
                        regSrc0.Pose.Transforms[b].Translation += m_Inertializer.TransX0[b] * h0 + m_Inertializer.TransV0[b] * h1;
                        regSrc0.Pose.Transforms[b].Rotation = glm::normalize(QuatExpOffset(m_Inertializer.RotX0[b] * h0 + m_Inertializer.RotV0[b] * h1) * glm::normalize(regSrc0.Pose.Transforms[b].Rotation));
                        regSrc0.Pose.Transforms[b].Scale = glm::max(regSrc0.Pose.Transforms[b].Scale + m_Inertializer.ScaleX0[b] * h0 + m_Inertializer.ScaleV0[b] * h1, glm::vec3(1e-4f));
                        regSrcPrev.Pose.Transforms[b].Translation += m_Inertializer.TransX0[b] * ph0 + m_Inertializer.TransV0[b] * ph1;
                        regSrcPrev.Pose.Transforms[b].Rotation = glm::normalize(QuatExpOffset(m_Inertializer.RotX0[b] * ph0 + m_Inertializer.RotV0[b] * ph1) * glm::normalize(regSrcPrev.Pose.Transforms[b].Rotation));
                        regSrcPrev.Pose.Transforms[b].Scale = glm::max(regSrcPrev.Pose.Transforms[b].Scale + m_Inertializer.ScaleX0[b] * ph0 + m_Inertializer.ScaleV0[b] * ph1, glm::vec3(1e-4f));
                    }
                    for (size_t c = 0; c < curveCount; ++c) {
                        regSrc0.Curves[c] += m_Inertializer.CurveX0[c] * h0 + m_Inertializer.CurveV0[c] * h1;
                        regSrcPrev.Curves[c] += m_Inertializer.CurveX0[c] * ph0 + m_Inertializer.CurveV0[c] * ph1;
                    }
                }

                CaptureInertializationOnTransition(regSrc0.Pose, curves0, regSrcPrev.Pose, curvesPrev,
                                                   kEps, t.ToStateIndex, t.CrossfadeSeconds, scratch);

                m_CurrentStateIndex = t.ToStateIndex;
                m_CurrentPhase = 0.0;
                m_CurrentTime = 0.0;
                m_BasePlaybackId = ++m_NextPlaybackId;
                m_BaseEmitZeroPending = true;
                resetSourceCursors();
                m_IsTransitioning = false;
                m_TargetStateIndex = -1;
                m_TargetPhase = 0.0;
                m_TargetTime = 0.0;
                m_TargetEmitZeroPending = false;
                m_TransitionDuration = 0.0f;
                m_TransitionElapsed = 0.0f;
                m_ActiveTransitionPriority = -2147483647;
                m_InterruptedFadeActive = false;
            } else {
                if (m_IsTransitioning) {
                    auto& regSrc = scratch.Registers[0];
                    auto& regTgt = scratch.Registers[1];
                    const float alpha = GetTransitionProgress();
                    SampleStatePoseAndCurves(m_TargetStateIndex, m_TargetPhase, m_TargetTime, nullptr, scratch,
                                             &regTgt.Pose, curveCount ? regTgt.Curves.data() : nullptr);
                    if (m_InterruptedFadeActive) {
                        AnimationPose::BlendInPlace(m_InterruptedBasePose, regTgt.Pose, alpha, m_InterruptedBasePose);
                        for (size_t c = 0; c < curveCount; ++c) {
                            m_InterruptedBaseCurves[c] = std::lerp(m_InterruptedBaseCurves[c], regTgt.Curves[c], alpha);
                        }
                    } else {
                        SampleStatePoseAndCurves(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, nullptr, scratch,
                                                 &regSrc.Pose, curveCount ? regSrc.Curves.data() : nullptr);
                        AnimationPose::BlendInPlace(regSrc.Pose, regTgt.Pose, alpha, m_InterruptedBasePose);
                        for (size_t c = 0; c < curveCount; ++c) {
                            m_InterruptedBaseCurves[c] = std::lerp(regSrc.Curves[c], regTgt.Curves[c], alpha);
                        }
                    }
                    m_InterruptedFadeActive = true;
                    m_CurrentStateIndex = m_TargetStateIndex;
                    m_CurrentPhase = m_TargetPhase;
                    m_CurrentTime = m_TargetTime;
                    m_BasePlaybackId = m_TargetPlaybackId;
                    m_BaseEmitZeroPending = false;
                    m_BaseSourceCursors = m_BaseTargetCursors;
                } else {
                    m_InterruptedFadeActive = false;
                }
                m_IsTransitioning = true;
                m_TargetStateIndex = t.ToStateIndex;
                m_TargetPhase = 0.0;
                m_TargetTime = 0.0;
                m_TargetPlaybackId = ++m_NextPlaybackId;
                m_TargetEmitZeroPending = true;
                resetTargetCursors();
                m_TransitionDuration = t.CrossfadeSeconds;
                m_TransitionElapsed = 0.0f;
                m_ActiveTransitionPriority = t.Priority;
                m_Inertializer.Active = false;
                m_Inertializer.Elapsed = 0.0f;
            }
            return true;
        }
        return false;
    }

    float AnimatorInstanceState::FindNextExitGateDt(float maxDt) const {
        if (!m_Program || m_CurrentStateIndex < 0) return maxDt;
        const auto& curState = m_Program->States[static_cast<size_t>(m_CurrentStateIndex)];
        const float effDur = GetStateEffectiveDuration(m_CurrentStateIndex, true);
        const float effSpeed = std::max(0.0f, curState.SpeedMultiplier);
        if (effDur <= 1e-5f || effSpeed <= 1e-6f) return maxDt;

        float minDt = maxDt;
        const double phaseRate = static_cast<double>(effSpeed) / static_cast<double>(effDur);

        for (size_t tIdx : m_Program->SortedTransitionOrder) {
            const auto& t = m_Program->Transitions[tIdx];
            if (t.IsAnyState) {
                if (!t.CanTransitionToSelf && t.ToStateIndex == m_CurrentStateIndex) continue;
            } else {
                if (t.FromStateIndex != m_CurrentStateIndex) continue;
            }
            if (!t.HasExitTime) continue;

            int32_t winningGroup = -1;
            if (!EvaluateTransition(static_cast<int32_t>(tIdx), winningGroup)) continue;

            const double threshold = std::clamp(static_cast<double>(t.ExitPhase), 0.0, 1.0);
            double dtGate = std::numeric_limits<double>::infinity();
            if (curState.Loop) {
                const double frac = WrapPhase01(m_CurrentPhase);
                if (frac < threshold - 1e-5) {
                    dtGate = (threshold - frac) / phaseRate;
                } else if (threshold > 1e-4) {
                    dtGate = (1.0 - frac + threshold) / phaseRate;
                }
            } else if (m_CurrentPhase < threshold - 1e-5) {
                dtGate = (threshold - m_CurrentPhase) / phaseRate;
            }

            if (dtGate > 1e-6 && dtGate < static_cast<double>(minDt)) {
                minDt = static_cast<float>(dtGate);
            }
        }
        return minDt;
    }

    void AnimatorInstanceState::EmitClipEventsForSpan(int32_t clipIndex, double startTime, double advanceTime, bool loop,
                                                      bool includeZeroBoundary, uint64_t playbackId, uint32_t layerIndex,
                                                      float traversalOffset, bool fromAction) {
        if (!m_Program || clipIndex < 0 || static_cast<size_t>(clipIndex) >= m_Program->Clips.size()) return;
        const auto& entry = m_Program->Clips[static_cast<size_t>(clipIndex)];
        const auto& events = entry.Clip->GetEvents();
        if (events.empty() || advanceTime < 0.0) return;

        const double dur = std::max(0.0, static_cast<double>(entry.Clip->GetDuration()));
        auto pushEvent = [&](const AnimationEventDefinition& ev, uint32_t loopIdx) {
            if (m_CommittedEvents.size() >= MaxQueuedEventsPerTick) {
                m_EventsOverflowed = true;
                return;
            }
            m_CommittedEvents.push_back({
                ev.Id,
                ev.Name,
                ev.StringParam,
                ev.FloatParam,
                ev.IntParam,
                std::clamp(traversalOffset, 0.0f, 1.0f),
                layerIndex,
                loopIdx,
                playbackId,
                m_Generation,
                fromAction
            });
        };

        if (dur <= 1e-6) {
            if (includeZeroBoundary) {
                for (size_t idx : entry.SortedEventIndices) {
                    pushEvent(events[idx], 0u);
                }
            }
            return;
        }

        if (!loop) {
            const uint32_t loopIdx = 0;
            const double clampedStart = std::clamp(startTime, 0.0, dur);
            const double clampedEnd = std::clamp(startTime + advanceTime, 0.0, dur);
            for (size_t idx : entry.SortedEventIndices) {
                const double t = static_cast<double>(events[idx].Time);
                if (includeZeroBoundary && t <= 1e-6 && clampedStart <= 1e-6 && advanceTime > 0.0) {
                    pushEvent(events[idx], loopIdx);
                } else if (t > clampedStart && t <= clampedEnd && clampedEnd > clampedStart) {
                    pushEvent(events[idx], loopIdx);
                }
            }
            return;
        }

        const double oldT = std::max(0.0, startTime);
        const double newT = oldT + advanceTime;
        const uint32_t firstCycle = static_cast<uint32_t>(std::floor(oldT / dur));
        const uint32_t lastCycle = std::min(firstCycle + 15u, static_cast<uint32_t>(std::floor(newT / dur)));

        if (includeZeroBoundary && oldT == 0.0 && advanceTime > 0.0) {
            for (size_t idx : entry.SortedEventIndices) {
                if (events[idx].Time <= 1e-6f) {
                    pushEvent(events[idx], firstCycle);
                }
            }
        }

        // Exact continuous half-open traversal (oldT, newT]: outgoing terminal events on cycle c
        // always fire strictly before incoming time-zero events of cycle c + 1.
        for (uint32_t cycle = firstCycle; cycle <= lastCycle; ++cycle) {
            const double cycleStart = static_cast<double>(cycle) * dur;
            const double cycleEnd = cycleStart + dur;
            const double segA = std::max(0.0, oldT - cycleStart);
            const double segB = std::min(dur, newT - cycleStart);

            if (segB > segA) {
                for (size_t idx : entry.SortedEventIndices) {
                    const double t = static_cast<double>(events[idx].Time);
                    if (t > 1e-6 && t > segA && t <= segB) {
                        pushEvent(events[idx], cycle);
                    }
                }
            }

            if (oldT < cycleEnd && newT >= cycleEnd) {
                for (size_t idx : entry.SortedEventIndices) {
                    if (events[idx].Time <= 1e-6f) {
                        pushEvent(events[idx], cycle + 1u);
                    }
                }
            }
        }
    }

    void AnimatorInstanceState::AccumulateRootMotion(int32_t clipIndex, double startTime, double advanceTime, bool loop, float weight) {
        if (!m_Program || clipIndex < 0 || static_cast<size_t>(clipIndex) >= m_Program->Clips.size() || advanceTime <= 1e-6 || weight <= 1e-5f) {
            return;
        }
        const auto& entry = m_Program->Clips[static_cast<size_t>(clipIndex)];
        const auto& rm = entry.Clip->GetRootMotion();
        if (rm.Mode == RootMotionMode::None || entry.LocomotionBoneIndex < 0) return;

        const int chIdx = (static_cast<size_t>(entry.LocomotionBoneIndex) < entry.BoneToChannel.size())
            ? entry.BoneToChannel[static_cast<size_t>(entry.LocomotionBoneIndex)]
            : -1;
        if (chIdx < 0 || static_cast<size_t>(chIdx) >= entry.Clip->GetChannelCount()) return;

        const double dur = std::max(0.0, static_cast<double>(entry.Clip->GetDuration()));
        if (dur <= 1e-6) return;

        auto sampleDeltaSegment = [&](double t0, double t1) {
            if (t1 <= t0 + 1e-6) return;
            const BoneTransform b0 = entry.Clip->EvaluateChannelTransform(static_cast<size_t>(chIdx), static_cast<float>(t0), entry.LocomotionBindTransform);
            const BoneTransform b1 = entry.Clip->EvaluateChannelTransform(static_cast<size_t>(chIdx), static_cast<float>(t1), entry.LocomotionBindTransform);
            if (rm.ExtractTranslationX) m_RootMotionDelta.LocalTranslation.x += (b1.Translation.x - b0.Translation.x) * weight;
            if (rm.ExtractTranslationZ) m_RootMotionDelta.LocalTranslation.z += (b1.Translation.z - b0.Translation.z) * weight;
            if (rm.ExtractYaw) {
                m_RootMotionDelta.YawRadians += WrapAnglePi(ExtractYawY(b1.Rotation) - ExtractYawY(b0.Rotation)) * weight;
            }
            m_RootMotionDelta.HasMotion = true;
        };

        if (!loop) {
            sampleDeltaSegment(std::clamp(startTime, 0.0, dur), std::clamp(startTime + advanceTime, 0.0, dur));
            return;
        }

        double rem = advanceTime;
        double localStart = std::fmod(std::max(0.0, startTime), dur);
        uint32_t guardLoops = 0;
        while (rem > 1e-6 && guardLoops < 16) {
            ++guardLoops;
            const double toEnd = dur - localStart;
            if (rem >= toEnd) {
                sampleDeltaSegment(localStart, dur);
                rem -= toEnd;
                localStart = 0.0;
            } else {
                sampleDeltaSegment(localStart, localStart + rem);
                rem = 0.0;
            }
        }
    }

    RootMotionDelta AnimatorInstanceState::ConsumeRootMotionDelta() {
        RootMotionDelta delta = m_RootMotionDelta;
        m_RootMotionDelta = {};
        return delta;
    }

} // namespace Kite
