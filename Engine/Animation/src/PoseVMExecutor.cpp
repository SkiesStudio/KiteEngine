#include "CompiledControllerProgramInternal.hpp"
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace Kite {
    using namespace Kite::Detail;

    void AnimatorInstanceState::SampleClipAndCurves(int32_t clipIndex, float timeSeconds, bool loop,
                                                    ChannelKeyCursor* channelCursors, CurveKeyCursor* curveCursors,
                                                    AnimationPose* outPose, float* outCurves,
                                                    const BoneLODPlan* lodPlan) const {
        if (!m_Program || !m_Program->Rig) return;
        const auto& rig = *m_Program->Rig;
        const size_t curveCount = m_Program->CurveNames.size();
        if (outCurves && curveCount > 0) {
            std::fill_n(outCurves, curveCount, 0.0f);
        }
        if (clipIndex < 0 || static_cast<size_t>(clipIndex) >= m_Program->Clips.size()) {
            if (outPose) outPose->InitFromSkeletonBindPose(rig);
            return;
        }
        const auto& entry = m_Program->Clips[static_cast<size_t>(clipIndex)];
        if (outPose) {
            if (lodPlan && lodPlan->IsValidFor(rig.GetBoneCount()) && !lodPlan->IsFullSkeleton()) {
                entry.Clip->SamplePosePreboundMasked(timeSeconds, rig, entry.BoneToChannel,
                                                     m_Program->BindPoseTransforms, *lodPlan,
                                                     *outPose, loop, channelCursors);
            } else {
                entry.Clip->SamplePosePrebound(timeSeconds, rig, entry.BoneToChannel,
                                               m_Program->BindPoseTransforms, *outPose, loop, channelCursors);
            }
        }
        if (outCurves && curveCount > 0 && !entry.CurveToProgramCurve.empty()) {
            entry.Clip->SampleCurves(timeSeconds, loop, entry.CurveToProgramCurve,
                                     curveCursors, outCurves, curveCount);
        }
    }

    void AnimatorInstanceState::SampleStatePoseAndCurves(int32_t stateIndex, double normalizedPhase, double elapsedTime,
                                                         StateCursorBank* cursors, PoseEvalScratch& scratch,
                                                         AnimationPose* outPose, float* outCurves,
                                                         const BoneLODPlan* lodPlan) const {
        if (!m_Program || !m_Program->Rig) return;
        const auto& rig = *m_Program->Rig;
        const size_t boneCount = rig.GetBoneCount();
        const bool maskedLOD = lodPlan && lodPlan->IsValidFor(boneCount) && !lodPlan->IsFullSkeleton();
        const size_t curveCount = m_Program->CurveNames.size();
        if (outCurves && curveCount > 0) {
            std::fill_n(outCurves, curveCount, 0.0f);
        }
        if (stateIndex < 0 || static_cast<size_t>(stateIndex) >= m_Program->States.size()) {
            if (outPose) outPose->InitFromSkeletonBindPose(rig);
            return;
        }

        const auto& s = m_Program->States[static_cast<size_t>(stateIndex)];
        auto getSmoothed = [&](int32_t idx) -> float {
            if (idx < 0) return 0.0f;
            return m_SmoothedFloatValues[m_Program->Parameters[static_cast<size_t>(idx)].TypedSlotIndex];
        };

        if (s.NodeType == AnimationNodeType::Clip && s.ClipIndex >= 0) {
            const auto& entry = m_Program->Clips[static_cast<size_t>(s.ClipIndex)];
            const float dur = std::max(0.0f, entry.Clip->GetDuration());
            const double tSample = s.Loop
                ? (WrapPhase01(normalizedPhase) * static_cast<double>(dur))
                : elapsedTime;
            ChannelKeyCursor* chCur = (cursors && !cursors->ChannelCursors[0].empty()) ? cursors->ChannelCursors[0].data() : nullptr;
            CurveKeyCursor* cuCur = (cursors && !cursors->CurveCursors[0].empty()) ? cursors->CurveCursors[0].data() : nullptr;
            SampleClipAndCurves(s.ClipIndex, static_cast<float>(tSample), s.Loop, chCur, cuCur, outPose, outCurves, lodPlan);
            return;
        }

        if ((s.NodeType == AnimationNodeType::BlendSpace1D && s.Blend1D) ||
            (s.NodeType == AnimationNodeType::BlendSpace2D && s.Blend2D)) {
            std::array<BlendSampleWeight, BlendSpace2D::MaxActiveSamples> weights{};
            size_t count = 0;
            if (s.NodeType == AnimationNodeType::BlendSpace1D) {
                count = s.Blend1D->EvaluateWeights(getSmoothed(s.BlendParamXIndex), weights.data(), 2);
            } else {
                count = s.Blend2D->EvaluateWeights(glm::vec2(getSmoothed(s.BlendParamXIndex), getSmoothed(s.BlendParamYIndex)),
                                                   weights.data(), BlendSpace2D::MaxActiveSamples);
            }
            if (count == 0) {
                if (outPose) outPose->InitFromSkeletonBindPose(rig);
                return;
            }

            std::array<const AnimationClip*, BlendSpace2D::MaxActiveSamples> clips{};
            std::array<float, BlendSpace2D::MaxActiveSamples> wArr{};
            std::array<float, BlendSpace2D::MaxActiveSamples> times{};
            std::array<int32_t, BlendSpace2D::MaxActiveSamples> clipIndices{};
            for (size_t i = 0; i < count; ++i) {
                const uint32_t pIdx = weights[i].PointIndex;
                const int32_t cIdx = (pIdx < s.PointClipIndices.size()) ? s.PointClipIndices[pIdx] : -1;
                clipIndices[i] = cIdx;
                clips[i] = (cIdx >= 0) ? m_Program->Clips[static_cast<size_t>(cIdx)].Clip.get() : nullptr;
                wArr[i] = weights[i].Weight;
            }

            float blendedDur = 1.0f;
            const double sampleArg = s.Loop ? normalizedPhase : elapsedTime;
            BlendSpace2D::ComputeSyncAlignedTimes(clips.data(), wArr.data(), count, sampleArg, s.Loop, s.Loop,
                                                  times.data(), blendedDur);

            if (count == 1) {
                ChannelKeyCursor* chCur = (cursors && !cursors->ChannelCursors[0].empty()) ? cursors->ChannelCursors[0].data() : nullptr;
                CurveKeyCursor* cuCur = (cursors && !cursors->CurveCursors[0].empty()) ? cursors->CurveCursors[0].data() : nullptr;
                SampleClipAndCurves(clipIndices[0], times[0], s.Loop, chCur, cuCur, outPose, outCurves, lodPlan);
                return;
            }

            std::array<const AnimationPose*, BlendSpace2D::MaxActiveSamples> posePtrs{};
            for (size_t i = 0; i < count; ++i) {
                ChannelKeyCursor* chCur = (cursors && !cursors->ChannelCursors[i].empty()) ? cursors->ChannelCursors[i].data() : nullptr;
                CurveKeyCursor* cuCur = (cursors && !cursors->CurveCursors[i].empty()) ? cursors->CurveCursors[i].data() : nullptr;
                float* curveBuf = (outCurves && curveCount > 0) ? scratch.BlendCurves[i].data() : nullptr;
                SampleClipAndCurves(clipIndices[i], times[i], s.Loop, chCur, cuCur, outPose ? &scratch.BlendPoses[i] : nullptr, curveBuf, lodPlan);
                posePtrs[i] = &scratch.BlendPoses[i];
            }

            if (outPose) {
                if (s.NodeType == AnimationNodeType::BlendSpace1D) {
                    const bool ok = maskedLOD
                        ? AnimationPose::BlendInPlaceMasked(scratch.BlendPoses[0], scratch.BlendPoses[1], wArr[1], *lodPlan, *outPose)
                        : AnimationPose::BlendInPlace(scratch.BlendPoses[0], scratch.BlendPoses[1], wArr[1], *outPose);
                    if (!ok) {
                        outPose->InitFromSkeletonBindPose(rig);
                    }
                } else if (maskedLOD) {
                    if (outPose->Transforms.size() != boneCount) {
                        outPose->Transforms = m_Program->BindPoseTransforms;
                    }
                    double wSum = 0.0;
                    for (size_t i = 0; i < count; ++i) {
                        if (wArr[i] > 1e-6f) wSum += static_cast<double>(wArr[i]);
                    }
                    const float invSum = (wSum > 1e-8) ? static_cast<float>(1.0 / wSum) : 1.0f;
                    for (uint32_t idx : lodPlan->RetainedOrder) {
                        const size_t b = static_cast<size_t>(idx);
                        glm::vec3 tAcc(0.0f);
                        glm::vec3 sAcc(0.0f);
                        glm::vec4 qAcc(0.0f);
                        glm::quat qRef(1.0f, 0.0f, 0.0f, 0.0f);
                        bool hasRef = false;
                        for (size_t i = 0; i < count; ++i) {
                            const float w = wArr[i] * invSum;
                            if (w <= 1e-6f) continue;
                            const BoneTransform& bt = scratch.BlendPoses[i].Transforms[b];
                            tAcc += bt.Translation * w;
                            sAcc += bt.Scale * w;
                            glm::quat q = glm::normalize(bt.Rotation);
                            if (!hasRef) {
                                qRef = q;
                                hasRef = true;
                            } else if (glm::dot(q, qRef) < 0.0f) {
                                q = -q;
                            }
                            qAcc += glm::vec4(q.x, q.y, q.z, q.w) * w;
                        }
                        glm::quat qFinal(qAcc.w, qAcc.x, qAcc.y, qAcc.z);
                        const float len2 = glm::dot(qFinal, qFinal);
                        outPose->Transforms[b] = BoneTransform(tAcc, len2 > 1e-8f ? glm::normalize(qFinal) : qRef, sAcc);
                    }
                    outPose->BindSkeleton(rig);
                } else {
                    if (!BlendSpace2D::BlendPosesWeighted(posePtrs.data(), wArr.data(), count, *outPose)) {
                        outPose->InitFromSkeletonBindPose(rig);
                    }
                }
            }

            if (outCurves && curveCount > 0) {
                double wSum = 0.0;
                for (size_t i = 0; i < count; ++i) {
                    if (wArr[i] > 1e-6f) wSum += static_cast<double>(wArr[i]);
                }
                const float invSum = (wSum > 1e-8) ? static_cast<float>(1.0 / wSum) : 1.0f;
                for (size_t i = 0; i < count; ++i) {
                    const float w = wArr[i] * invSum;
                    if (w <= 1e-6f) continue;
                    const float* srcC = scratch.BlendCurves[i].data();
                    for (size_t c = 0; c < curveCount; ++c) {
                        outCurves[c] += srcC[c] * w;
                    }
                }
            }
            return;
        }

        if (outPose) outPose->InitFromSkeletonBindPose(rig);
    }

    void AnimatorInstanceState::BuildActiveOpMask(PoseEvalScratch& scratch, uint8_t currentLOD) const {
        if (!m_Program) return;
        const size_t opCount = m_Program->Ops.size();
        if (scratch.ActiveOps.size() < opCount) {
            scratch.ActiveOps.resize(opCount, 0);
        }
        std::fill_n(scratch.ActiveOps.data(), opCount, uint8_t(0));

        uint32_t activeCount = 0;
        uint32_t prunedCount = 0;
        for (size_t i = 0; i < opCount; ++i) {
            const auto& op = m_Program->Ops[i];
            bool active = false;

            if (currentLOD > op.MaxLOD) {
                active = false;
            } else {
                switch (op.Kind) {
                    case CompiledPoseOpKind::SampleClip:
                    case CompiledPoseOpKind::SampleBlendSpace1D:
                    case CompiledPoseOpKind::SampleBlendSpace2D: {
                        if (op.Flags & PoseOpFlag_BaseSource) {
                            active = (m_CurrentStateIndex >= 0 && op.DataIndex == m_CurrentStateIndex &&
                                      !(m_IsTransitioning && m_InterruptedFadeActive));
                        } else if (op.Flags & PoseOpFlag_BaseTarget) {
                            active = (m_IsTransitioning && m_TargetStateIndex >= 0 && op.DataIndex == m_TargetStateIndex);
                        } else if (op.Flags & PoseOpFlag_LayerContinuous) {
                            float cw = 0.0f, aw = 0.0f;
                            int32_t mask = -1;
                            ComputeLayerSlotWeights(static_cast<size_t>(op.DataIndex), currentLOD, cw, aw, mask);
                            active = (cw > 1e-6f);
                        } else if (op.Flags & PoseOpFlag_LayerAction) {
                            float cw = 0.0f, aw = 0.0f;
                            int32_t mask = -1;
                            ComputeLayerSlotWeights(static_cast<size_t>(op.DataIndex), currentLOD, cw, aw, mask);
                            active = (aw > 1e-6f);
                        }
                        break;
                    }
                    case CompiledPoseOpKind::BlendTwoPoses: {
                        if (op.Flags & PoseOpFlag_ComposeSlotAction) {
                            float cw = 0.0f, aw = 0.0f;
                            int32_t mask = -1;
                            ComputeLayerSlotWeights(static_cast<size_t>(op.DataIndex), currentLOD, cw, aw, mask);
                            active = (aw > 1e-6f);
                        } else {
                            active = (m_IsTransitioning && m_TargetStateIndex >= 0);
                        }
                        break;
                    }
                    case CompiledPoseOpKind::ApplyInertialization:
                        active = (m_Inertializer.Active && m_Inertializer.Elapsed < m_Inertializer.Duration);
                        break;
                    case CompiledPoseOpKind::BlendLayerOverride:
                    case CompiledPoseOpKind::BlendLayerAdditive: {
                        float cw = 0.0f, aw = 0.0f;
                        int32_t mask = -1;
                        ComputeLayerSlotWeights(static_cast<size_t>(op.DataIndex), currentLOD, cw, aw, mask);
                        active = (cw > 1e-6f || aw > 1e-6f);
                        break;
                    }
                    case CompiledPoseOpKind::ApplyLocalBoneOverride:
                    case CompiledPoseOpKind::OutputPose:
                        active = true;
                        break;
                    case CompiledPoseOpKind::RuntimeRetarget:
                        active = (op.DataIndex >= 0 &&
                                  static_cast<size_t>(op.DataIndex) < m_Program->RuntimeRetargetNodes.size() &&
                                  m_Program->RuntimeRetargetNodes[static_cast<size_t>(op.DataIndex)].Table != nullptr);
                        break;
                    case CompiledPoseOpKind::MotionMatch:
                        active = (m_CurrentStateIndex >= 0 && op.DataIndex == m_CurrentStateIndex &&
                                  !(m_IsTransitioning && m_InterruptedFadeActive));
                        break;
                }
            }

            scratch.ActiveOps[i] = active ? 1u : 0u;
            if (active) ++activeCount;
            else ++prunedCount;
        }

        scratch.LastActiveOpCount = activeCount;
        scratch.LastPrunedOpCount = prunedCount;
    }

    void AnimatorInstanceState::ExecuteActiveOps(PoseEvalScratch& scratch, uint32_t activeBoneCount,
                                                 const BoneLODPlan* lodPlan) {
        ExecuteActiveOpsInternal(scratch, activeBoneCount, false, lodPlan);
    }

    void AnimatorInstanceState::SampleActiveCurvesOnly(PoseEvalScratch& scratch) {
        if (!m_Program || m_Program->CurveNames.empty()) return;
        ExecuteActiveOpsInternal(scratch, 0, true, nullptr);
    }

    void AnimatorInstanceState::ExecuteActiveOpsInternal(PoseEvalScratch& scratch, uint32_t activeBoneCount,
                                                         bool curvesOnly, const BoneLODPlan* lodPlan) {
        if (!m_Program || !m_Program->Rig) return;
        const auto& rig = *m_Program->Rig;
        const size_t boneCount = rig.GetBoneCount();
        const bool hasLODPlan = !curvesOnly && lodPlan && lodPlan->IsValidFor(boneCount);
        const bool maskedLOD = hasLODPlan && !lodPlan->IsFullSkeleton();
        const size_t curveCount = m_Program->CurveNames.size();
        const size_t opCount = m_Program->Ops.size();

        auto copyPoseBones = [&](const AnimationPose& src, AnimationPose& dst) {
            if (maskedLOD) {
                if (dst.Transforms.size() != boneCount) dst.Transforms = m_Program->BindPoseTransforms;
                for (uint32_t b : lodPlan->RetainedOrder) {
                    dst.Transforms[b] = src.Transforms[b];
                }
            } else {
                for (size_t b = 0; b < boneCount; ++b) {
                    dst.Transforms[b] = src.Transforms[b];
                }
            }
            dst.BindSkeleton(rig);
        };
        auto blendPosesLOD = [&](const AnimationPose& a, const AnimationPose& b, float w, AnimationPose& dst) {
            if (maskedLOD) {
                AnimationPose::BlendInPlaceMasked(a, b, w, *lodPlan, dst);
            } else {
                AnimationPose::BlendInPlace(a, b, w, dst);
            }
        };

        scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                               static_cast<uint32_t>(boneCount),
                               static_cast<uint32_t>(curveCount),
                               opCount);
        if (scratch.ActiveOps.size() < opCount) {
            BuildActiveOpMask(scratch, 0);
        }

        const uint16_t accReg = !m_Program->Ops.empty() ? m_Program->Ops.back().SrcRegA : 0u;
        if (m_CurrentStateIndex < 0 && accReg < scratch.Registers.size()) {
            if (!curvesOnly) scratch.Registers[accReg].Pose.InitFromSkeletonBindPose(rig);
            std::fill(scratch.Registers[accReg].Curves.begin(), scratch.Registers[accReg].Curves.end(), 0.0f);
        }

        bool rootMotionCompensated = curvesOnly;
        auto compensateBaseRootMotion = [&](PoseRegister& baseReg) {
            if (rootMotionCompensated) return;
            rootMotionCompensated = true;
            const int32_t dominantState = (m_IsTransitioning && GetTransitionProgress() >= 0.5f && m_TargetStateIndex >= 0)
                ? m_TargetStateIndex : m_CurrentStateIndex;
            const int32_t domClipIdx = GetStateDominantClipIndex(dominantState, true);
            if (domClipIdx >= 0) {
                const auto& entry = m_Program->Clips[static_cast<size_t>(domClipIdx)];
                const auto& rm = entry.Clip->GetRootMotion();
                if (rm.Mode != RootMotionMode::None && entry.LocomotionBoneIndex >= 0 &&
                    static_cast<size_t>(entry.LocomotionBoneIndex) < boneCount) {
                    auto& xf = baseReg.Pose.Transforms[static_cast<size_t>(entry.LocomotionBoneIndex)];
                    if (rm.ExtractTranslationX) xf.Translation.x = entry.LocomotionBindTransform.Translation.x;
                    if (rm.ExtractTranslationZ) xf.Translation.z = entry.LocomotionBindTransform.Translation.z;
                    if (rm.ExtractYaw) xf.Rotation = RemoveYawFromQuat(xf.Rotation, entry.LocomotionBindTransform.Rotation);
                }
            }
        };

        for (size_t opIdx = 0; opIdx < opCount; ++opIdx) {
            if (!scratch.ActiveOps[opIdx]) continue;
            const auto& op = m_Program->Ops[opIdx];

            if (!rootMotionCompensated &&
                (op.Kind == CompiledPoseOpKind::BlendLayerOverride ||
                 op.Kind == CompiledPoseOpKind::BlendLayerAdditive ||
                 op.Kind == CompiledPoseOpKind::ApplyLocalBoneOverride ||
                 op.Kind == CompiledPoseOpKind::OutputPose)) {
                compensateBaseRootMotion(scratch.Registers[op.SrcRegA]);
            }

            switch (op.Kind) {
                case CompiledPoseOpKind::SampleClip:
                case CompiledPoseOpKind::SampleBlendSpace1D:
                case CompiledPoseOpKind::SampleBlendSpace2D: {
                    auto& dst = scratch.Registers[op.DstReg];
                    AnimationPose* dstPose = curvesOnly ? nullptr : &dst.Pose;
                    float* dstC = curveCount ? dst.Curves.data() : nullptr;
                    const BoneLODPlan* samplePlan = maskedLOD ? lodPlan : nullptr;
                    if (op.Flags & PoseOpFlag_BaseSource) {
                        SampleStatePoseAndCurves(op.DataIndex, m_CurrentPhase, m_CurrentTime, &m_BaseSourceCursors,
                                                 scratch, dstPose, dstC, samplePlan);
                    } else if (op.Flags & PoseOpFlag_BaseTarget) {
                        SampleStatePoseAndCurves(op.DataIndex, m_TargetPhase, m_TargetTime, &m_BaseTargetCursors,
                                                 scratch, dstPose, dstC, samplePlan);
                    } else if (op.Flags & PoseOpFlag_LayerContinuous) {
                        const auto& layerDef = m_Program->Layers[static_cast<size_t>(op.DataIndex)];
                        auto& rt = m_LayerStates[static_cast<size_t>(op.DataIndex)];
                        SampleClipAndCurves(layerDef.ClipIndex, static_cast<float>(rt.ContinuousTime), layerDef.Loop,
                                            rt.ContinuousChannelCursors.empty() ? nullptr : rt.ContinuousChannelCursors.data(),
                                            rt.ContinuousCurveCursors.empty() ? nullptr : rt.ContinuousCurveCursors.data(),
                                            dstPose, dstC, samplePlan);
                    } else if (op.Flags & PoseOpFlag_LayerAction) {
                        auto& rt = m_LayerStates[static_cast<size_t>(op.DataIndex)];
                        const auto& actionDef = m_Program->Actions[static_cast<size_t>(rt.Action.ActionIndex)];
                        SampleClipAndCurves(actionDef.ClipIndex, static_cast<float>(rt.Action.ClipTime), false,
                                            rt.ActionChannelCursors.empty() ? nullptr : rt.ActionChannelCursors.data(),
                                            rt.ActionCurveCursors.empty() ? nullptr : rt.ActionCurveCursors.data(),
                                            dstPose, dstC, samplePlan);
                        if (rt.Action.ActionInertializer.Active &&
                            rt.Action.ActionInertializer.Elapsed < rt.Action.ActionInertializer.Duration) {
                            float h0 = 0.0f, h1 = 0.0f;
                            EvaluateQuinticKernel(rt.Action.ActionInertializer.Elapsed,
                                                  rt.Action.ActionInertializer.Duration, h0, h1);
                            if (!curvesOnly) {
                                auto applyActionBone = [&](size_t b) {
                                    auto& xf = dst.Pose.Transforms[b];
                                    xf.Translation += rt.Action.ActionInertializer.TransX0[b] * h0 + rt.Action.ActionInertializer.TransV0[b] * h1;
                                    const glm::vec3 pRot = rt.Action.ActionInertializer.RotX0[b] * h0 + rt.Action.ActionInertializer.RotV0[b] * h1;
                                    xf.Rotation = glm::normalize(QuatExpOffset(pRot) * glm::normalize(xf.Rotation));
                                    xf.Scale = glm::max(xf.Scale + rt.Action.ActionInertializer.ScaleX0[b] * h0 + rt.Action.ActionInertializer.ScaleV0[b] * h1, glm::vec3(1e-4f));
                                };
                                if (maskedLOD) {
                                    for (uint32_t b : lodPlan->RetainedOrder) applyActionBone(static_cast<size_t>(b));
                                } else {
                                    for (size_t b = 0; b < boneCount; ++b) applyActionBone(b);
                                }
                            }
                            for (size_t c = 0; c < curveCount; ++c) {
                                dst.Curves[c] += rt.Action.ActionInertializer.CurveX0[c] * h0 + rt.Action.ActionInertializer.CurveV0[c] * h1;
                            }
                        } else if (!curvesOnly && rt.Action.HasInterruptedPose && rt.Action.InterruptedFadeDuration > 1e-5f) {
                            const float blendT = std::clamp(rt.Action.InterruptedFadeElapsed /
                                rt.Action.InterruptedFadeDuration, 0.0f, 1.0f);
                            if (blendT < 1.0f - 1e-5f) {
                                blendPosesLOD(rt.Action.InterruptedPose, dst.Pose, blendT, dst.Pose);
                            }
                        }
                    }
                    break;
                }
                case CompiledPoseOpKind::BlendTwoPoses: {
                    auto& dst = scratch.Registers[op.DstReg];
                    auto& regB = scratch.Registers[op.SrcRegB];
                    if (op.Flags & PoseOpFlag_ComposeSlotAction) {
                        float cw = 0.0f, aw = 0.0f;
                        int32_t mask = -1;
                        ComputeLayerSlotWeights(static_cast<size_t>(op.DataIndex), 0, cw, aw, mask);
                        if (cw > 1e-6f) {
                            auto& regA = scratch.Registers[op.SrcRegA];
                            if (!curvesOnly) blendPosesLOD(regA.Pose, regB.Pose, aw, dst.Pose);
                            for (size_t c = 0; c < curveCount; ++c) {
                                dst.Curves[c] = std::lerp(regA.Curves[c], regB.Curves[c], aw);
                            }
                        } else {
                            if (!curvesOnly) {
                                copyPoseBones(regB.Pose, dst.Pose);
                            }
                            for (size_t c = 0; c < curveCount; ++c) {
                                dst.Curves[c] = regB.Curves[c];
                            }
                        }
                    } else {
                        const float alpha = GetTransitionProgress();
                        if (m_InterruptedFadeActive) {
                            if (!curvesOnly) blendPosesLOD(m_InterruptedBasePose, regB.Pose, alpha, dst.Pose);
                            for (size_t c = 0; c < curveCount; ++c) {
                                dst.Curves[c] = std::lerp(m_InterruptedBaseCurves[c], regB.Curves[c], alpha);
                            }
                        } else {
                            auto& regA = scratch.Registers[op.SrcRegA];
                            if (!curvesOnly) blendPosesLOD(regA.Pose, regB.Pose, alpha, dst.Pose);
                            for (size_t c = 0; c < curveCount; ++c) {
                                dst.Curves[c] = std::lerp(regA.Curves[c], regB.Curves[c], alpha);
                            }
                        }
                    }
                    break;
                }
                case CompiledPoseOpKind::ApplyInertialization: {
                    ApplyInertializerToRegister(scratch.Registers[op.DstReg], curvesOnly, maskedLOD ? lodPlan : nullptr);
                    break;
                }
                case CompiledPoseOpKind::BlendLayerOverride:
                case CompiledPoseOpKind::BlendLayerAdditive: {
                    const size_t slotIdx = static_cast<size_t>(op.DataIndex);
                    float cw = 0.0f, aw = 0.0f;
                    int32_t maskIndex = -1;
                    ComputeLayerSlotWeights(slotIdx, 0, cw, aw, maskIndex);

                    float layerWeight = 0.0f;
                    AnimationLayerMode layerMode = AnimationLayerMode::Override;
                    const AnimationPose* additiveRefPose = nullptr;
                    const bool isCompiledLayer = (slotIdx < m_Program->Layers.size());
                    if (isCompiledLayer && cw > 1e-6f) {
                        const auto& layerDef = m_Program->Layers[slotIdx];
                        layerMode = layerDef.Mode;
                        layerWeight = (aw > 1e-6f) ? std::max(cw, aw) : cw;
                        if (layerDef.Mode == AnimationLayerMode::Additive) {
                            additiveRefPose = &layerDef.ReferencePose;
                        }
                    } else if (aw > 1e-6f) {
                        layerWeight = aw;
                        layerMode = AnimationLayerMode::Override;
                    }

                    if (layerWeight <= 1e-6f) break;

                    auto& dst = scratch.Registers[op.DstReg];
                    const auto& regA = scratch.Registers[op.SrcRegA];
                    const auto& regB = scratch.Registers[op.SrcRegB];
                    if (op.DstReg != op.SrcRegA) {
                        if (!curvesOnly) {
                            copyPoseBones(regA.Pose, dst.Pose);
                        }
                        for (size_t c = 0; c < curveCount; ++c) {
                            dst.Curves[c] = regA.Curves[c];
                        }
                    }

                    if (!curvesOnly) {
                        const std::vector<float>* maskWeights =
                            (maskIndex >= 0 && static_cast<size_t>(maskIndex) < m_Program->Masks.size())
                                ? &m_Program->Masks[static_cast<size_t>(maskIndex)].JointWeights
                                : nullptr;

                        auto composeLayerBone = [&](size_t b) {
                            const float maskW = maskWeights ? (*maskWeights)[b] : 1.0f;
                            const float effW = std::clamp(layerWeight * maskW, 0.0f, 1.0f);
                            if (effW <= 1e-6f) return;

                            const BoneTransform& layerXf = regB.Pose.Transforms[b];
                            BoneTransform& dstXf = dst.Pose.Transforms[b];

                            if (layerMode == AnimationLayerMode::Override || !additiveRefPose) {
                                dstXf = BoneTransform::Blend(dstXf, layerXf, effW);
                            } else {
                                const BoneTransform& refXf = additiveRefPose->Transforms[b];
                                dstXf.Translation += (layerXf.Translation - refXf.Translation) * effW;

                                const glm::quat refQ = glm::normalize(refXf.Rotation);
                                const glm::quat layerQ = glm::normalize(layerXf.Rotation);
                                glm::quat deltaQ = layerQ * glm::inverse(refQ);
                                if (deltaQ.w < 0.0f) deltaQ = -deltaQ;
                                const glm::quat scaledDelta = glm::normalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), deltaQ, effW));
                                dstXf.Rotation = glm::normalize(scaledDelta * glm::normalize(dstXf.Rotation));

                                for (int axis = 0; axis < 3; ++axis) {
                                    const float refS = refXf.Scale[axis];
                                    const float layerS = layerXf.Scale[axis];
                                    if (std::abs(refS) < 1e-5f || (layerS * refS) <= 0.0f) {
                                        m_AdditiveScaleClampWarning = true;
                                        continue;
                                    }
                                    const float ratio = layerS / refS;
                                    dstXf.Scale[axis] *= std::lerp(1.0f, ratio, effW);
                                }
                            }
                        };
                        if (maskedLOD) {
                            for (uint32_t b : lodPlan->RetainedOrder) composeLayerBone(static_cast<size_t>(b));
                        } else {
                            for (size_t b = 0; b < boneCount; ++b) composeLayerBone(b);
                        }
                    }

                    for (size_t c = 0; c < curveCount; ++c) {
                        if (layerMode == AnimationLayerMode::Override || !additiveRefPose) {
                            dst.Curves[c] = std::lerp(dst.Curves[c], regB.Curves[c], layerWeight);
                        } else {
                            dst.Curves[c] += regB.Curves[c] * layerWeight;
                        }
                    }
                    break;
                }
                case CompiledPoseOpKind::ApplyLocalBoneOverride: {
                    if (op.DstReg != op.SrcRegA) {
                        auto& dst = scratch.Registers[op.DstReg];
                        const auto& regA = scratch.Registers[op.SrcRegA];
                        if (!curvesOnly) {
                            copyPoseBones(regA.Pose, dst.Pose);
                        }
                        for (size_t c = 0; c < curveCount; ++c) {
                            dst.Curves[c] = regA.Curves[c];
                        }
                    }
                    break;
                }
                case CompiledPoseOpKind::RuntimeRetarget: {
                    if (!curvesOnly && op.DataIndex >= 0 &&
                        static_cast<size_t>(op.DataIndex) < m_Program->RuntimeRetargetNodes.size()) {
                        const auto& rtNode = m_Program->RuntimeRetargetNodes[static_cast<size_t>(op.DataIndex)];
                        if (rtNode.Table) {
                            auto& dst = scratch.Registers[op.DstReg];
                            const size_t rtIdx = static_cast<size_t>(op.DataIndex);
                            if (rtIdx < m_RuntimeRetargetStates.size() &&
                                m_RuntimeRetargetStates[rtIdx].HasExternalSourcePose) {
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
                    }
                    break;
                }
                case CompiledPoseOpKind::MotionMatch: {
                    break;
                }
                case CompiledPoseOpKind::OutputPose: {
                    const auto& srcReg = scratch.Registers[op.SrcRegA];
                    for (size_t c = 0; c < curveCount; ++c) {
                        m_FinalCurves[c] = srcReg.Curves[c];
                    }
                    if (!curvesOnly) {
                        if (hasLODPlan) {
                            if (m_FinalLocalPose.Transforms.size() != boneCount) {
                                m_FinalLocalPose.Transforms = m_Program->BindPoseTransforms;
                            }
                            if (maskedLOD) {
                                for (uint32_t b : lodPlan->RetainedOrder) {
                                    m_FinalLocalPose.Transforms[b] = srcReg.Pose.Transforms[b];
                                }
                                for (uint32_t j : lodPlan->PrunedOrder) {
                                    m_FinalLocalPose.Transforms[j] = m_Program->BindPoseTransforms[j];
                                }
                            } else {
                                for (size_t b = 0; b < boneCount; ++b) {
                                    m_FinalLocalPose.Transforms[b] = srcReg.Pose.Transforms[b];
                                }
                            }
                            m_FinalLocalPose.BindSkeleton(rig);
                            m_FinalLocalPose.ComputeSkinningMatricesWithLOD(rig, *lodPlan, scratch.ScratchGlobals, m_SkinningMatrices);
                            for (size_t b = 0; b < boneCount; ++b) {
                                m_GlobalMatrices[b] = b < scratch.ScratchGlobals.size() ? scratch.ScratchGlobals[b] : glm::mat4(1.0f);
                            }
                        } else {
                            for (size_t b = 0; b < boneCount; ++b) {
                                m_FinalLocalPose.Transforms[b] = srcReg.Pose.Transforms[b];
                            }
                            m_FinalLocalPose.BindSkeleton(rig);

                            if (rig.IsTopologicallyOrdered()) {
                                m_FinalLocalPose.ComputeLinearGlobalMatrices(rig, activeBoneCount, scratch.ScratchGlobals);
                            } else {
                                m_FinalLocalPose.ComputeGlobalMatricesWithOrder(rig, m_Program->EvalOrder, scratch.ScratchGlobals);
                            }
                            const auto& bones = rig.GetBones();
                            for (size_t b = 0; b < boneCount; ++b) {
                                m_GlobalMatrices[b] = scratch.ScratchGlobals[b];
                                m_SkinningMatrices[b] = scratch.ScratchGlobals[b] * bones[b].InverseBindMatrix;
                            }
                        }
                    }
                    break;
                }
            }
        }
    }

    void AnimatorInstanceState::UpdateAndPrune(float fixedDt, PoseEvalScratch& scratch, uint8_t currentLOD) {
        if (!m_Program || !m_Program->Rig) return;
        if (!std::isfinite(fixedDt) || fixedDt < 0.0f) return;

        const size_t boneCount = m_Program->Rig->GetBoneCount();
        const size_t curveCount = m_Program->CurveNames.size();
        scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                               static_cast<uint32_t>(boneCount),
                               static_cast<uint32_t>(curveCount),
                               m_Program->Ops.size());

        m_CommittedEvents.clear();
        m_EventsOverflowed = false;
        m_RootMotionDelta = {};
        m_AdditiveScaleClampWarning = false;

        if (fixedDt == 0.0f) {
            // Advance runtime retarget clip clocks.
        for (size_t rtIdx = 0; rtIdx < m_RuntimeRetargetStates.size() && rtIdx < m_Program->RuntimeRetargetNodes.size(); ++rtIdx) {
            const auto& rtNode = m_Program->RuntimeRetargetNodes[rtIdx];
            if (rtNode.SourceClip && !m_RuntimeRetargetStates[rtIdx].HasExternalSourcePose) {
                m_RuntimeRetargetStates[rtIdx].ClipTime += static_cast<double>(fixedDt) * static_cast<double>(rtNode.SpeedMultiplier);
            }
        }

        BuildActiveOpMask(scratch, currentLOD);
            m_LastActiveOpCount = scratch.LastActiveOpCount;
            m_LastPrunedOpCount = scratch.LastPrunedOpCount;
            return;
        }

        // Snapshot previous tick pose/curves before stepping.
        for (size_t b = 0; b < boneCount && b < m_FinalLocalPose.Transforms.size() && b < m_PrevEvaluatedPose.Transforms.size(); ++b) {
            m_PrevEvaluatedPose.Transforms[b] = m_FinalLocalPose.Transforms[b];
        }
        for (size_t c = 0; c < curveCount && c < m_FinalCurves.size() && c < m_PrevEvaluatedCurves.size(); ++c) {
            m_PrevEvaluatedCurves[c] = m_FinalCurves[c];
        }
        m_LastEvalDt = fixedDt;

        // Deterministic Float parameter smoothing on fixed tick.
        for (const auto& param : m_Program->Parameters) {
            if (param.Type == AnimatorParameterType::Float) {
                const uint32_t slot = param.TypedSlotIndex;
                if (param.DampingSeconds > 1e-5f) {
                    const float alpha = 1.0f - std::exp(-fixedDt / param.DampingSeconds);
                    m_SmoothedFloatValues[slot] += (m_FloatValues[slot] - m_SmoothedFloatValues[slot]) * alpha;
                } else {
                    m_SmoothedFloatValues[slot] = m_FloatValues[slot];
                }
            }
        }

        // Base FSM advancement + sub-stepped transition / marker evaluation.
        if (m_CurrentStateIndex >= 0) {
            float remainingDt = fixedDt;
            constexpr int MaxHops = 16;
            int hops = 0;

            while (hops < MaxHops) {
                ++hops;
                const bool triggered = CheckAndStartTransition(true, scratch);
                if (triggered && !m_IsTransitioning && m_CurrentTime == 0.0 && m_Inertializer.Active == false &&
                    remainingDt > 1e-6f && hops < MaxHops) {
                    // Instant zero-duration transition; allow chained instant transitions on remainingDt.
                    continue;
                }
                if (remainingDt <= 1e-6f) break;

                const auto& curState = m_Program->States[static_cast<size_t>(m_CurrentStateIndex)];
                const float curSpeed = std::max(0.0f, curState.SpeedMultiplier);

                if (m_IsTransitioning && m_TargetStateIndex >= 0) {
                    const auto& targetState = m_Program->States[static_cast<size_t>(m_TargetStateIndex)];
                    const float targetSpeed = std::max(0.0f, targetState.SpeedMultiplier);
                    const float timeToFadeEnd = std::max(0.0f, m_TransitionDuration - m_TransitionElapsed);
                    const float stepDt = std::min(remainingDt, timeToFadeEnd);
                    const float offset = 1.0f - (remainingDt / fixedDt);
                    const float alphaMid = (m_TransitionDuration > 1e-6f)
                        ? std::clamp((m_TransitionElapsed + 0.5f * stepDt) / m_TransitionDuration, 0.0f, 1.0f)
                        : 1.0f;

                    const double srcAdvance = static_cast<double>(stepDt) * static_cast<double>(curSpeed);
                    const double dstAdvance = static_cast<double>(stepDt) * static_cast<double>(targetSpeed);
                    const double srcDur = std::max(1e-5f, GetStateEffectiveDuration(m_CurrentStateIndex, true));
                    const double dstDur = std::max(1e-5f, GetStateEffectiveDuration(m_TargetStateIndex, true));

                    // Dominant base clip player arbitration during crossfade.
                    const int32_t srcClipIdx = GetStateDominantClipIndex(m_CurrentStateIndex, true);
                    const int32_t dstClipIdx = GetStateDominantClipIndex(m_TargetStateIndex, true);
                    if (alphaMid < 0.5f) {
                        EmitClipEventsForSpan(srcClipIdx, m_CurrentTime, srcAdvance, curState.Loop,
                                              m_BaseEmitZeroPending, m_BasePlaybackId, 0u, offset, false);
                    } else {
                        EmitClipEventsForSpan(dstClipIdx, m_TargetTime, dstAdvance, targetState.Loop,
                                              m_TargetEmitZeroPending, m_TargetPlaybackId, 0u, offset, false);
                    }
                    m_BaseEmitZeroPending = false;
                    m_TargetEmitZeroPending = false;

                    AccumulateRootMotion(srcClipIdx, m_CurrentTime, srcAdvance, curState.Loop, 1.0f - alphaMid);
                    AccumulateRootMotion(dstClipIdx, m_TargetTime, dstAdvance, targetState.Loop, alphaMid);

                    m_CurrentTime += srcAdvance;
                    m_CurrentPhase += srcAdvance / srcDur;
                    m_TargetTime += dstAdvance;
                    m_TargetPhase += dstAdvance / dstDur;
                    m_TransitionElapsed += stepDt;
                    remainingDt -= stepDt;

                    if (m_TransitionElapsed >= m_TransitionDuration - 1e-6f) {
                        m_CurrentStateIndex = m_TargetStateIndex;
                        m_CurrentPhase = m_TargetPhase;
                        m_CurrentTime = m_TargetTime;
                        m_BasePlaybackId = m_TargetPlaybackId;
                        m_BaseEmitZeroPending = m_TargetEmitZeroPending;
                        m_BaseSourceCursors = m_BaseTargetCursors;
                        m_IsTransitioning = false;
                        m_TargetStateIndex = -1;
                        m_TargetPhase = 0.0;
                        m_TargetTime = 0.0;
                        m_TransitionDuration = 0.0f;
                        m_TransitionElapsed = 0.0f;
                        m_ActiveTransitionPriority = -2147483647;
                        m_InterruptedFadeActive = false;
                    }
                } else {
                    const float stepDt = FindNextExitGateDt(remainingDt);
                    const float offset = 1.0f - (remainingDt / fixedDt);
                    const double advance = static_cast<double>(stepDt) * static_cast<double>(curSpeed);
                    const double curDur = std::max(1e-5f, GetStateEffectiveDuration(m_CurrentStateIndex, true));
                    const int32_t clipIdx = GetStateDominantClipIndex(m_CurrentStateIndex, true);

                    EmitClipEventsForSpan(clipIdx, m_CurrentTime, advance, curState.Loop,
                                          m_BaseEmitZeroPending, m_BasePlaybackId, 0u, offset, false);
                    m_BaseEmitZeroPending = false;
                    AccumulateRootMotion(clipIdx, m_CurrentTime, advance, curState.Loop, 1.0f);

                    m_CurrentTime += advance;
                    m_CurrentPhase += advance / curDur;
                    if (m_Inertializer.Active) {
                        m_Inertializer.Elapsed += stepDt;
                        if (m_Inertializer.Elapsed >= m_Inertializer.Duration) {
                            m_Inertializer.Active = false;
                        }
                    }
                    remainingDt -= stepDt;
                }
            }
        }

        // Advance continuous layers and one-shot actions independently of Base FSM.
        const size_t compiledLayerCount = m_Program->Layers.size();
        for (size_t slotIdx = 0; slotIdx < m_LayerStates.size(); ++slotIdx) {
            auto& runtimeSlot = m_LayerStates[slotIdx];
            if (slotIdx < compiledLayerCount) {
                const auto& layerDef = m_Program->Layers[slotIdx];
                if (layerDef.ClipIndex >= 0) {
                    const double adv = static_cast<double>(fixedDt) * static_cast<double>(layerDef.SpeedMultiplier);
                    if (layerDef.EmitGameplayEvents) {
                        EmitClipEventsForSpan(layerDef.ClipIndex, runtimeSlot.ContinuousTime, adv, layerDef.Loop,
                                              runtimeSlot.ContinuousEmitZeroPending, runtimeSlot.ContinuousPlaybackId,
                                              static_cast<uint32_t>(slotIdx + 1), 0.0f, false);
                    }
                    runtimeSlot.ContinuousEmitZeroPending = false;
                    runtimeSlot.ContinuousTime += adv;
                }
            }

            if (runtimeSlot.Action.Active && runtimeSlot.Action.ActionIndex >= 0) {
                const auto& actionDef = m_Program->Actions[static_cast<size_t>(runtimeSlot.Action.ActionIndex)];
                const double adv = static_cast<double>(fixedDt) * static_cast<double>(actionDef.SpeedMultiplier);
                const float clipDur = std::max(0.0f, m_Program->Clips[static_cast<size_t>(actionDef.ClipIndex)].Clip->GetDuration());

                if (actionDef.EmitGameplayEvents && !runtimeSlot.Action.FadingOut) {
                    EmitClipEventsForSpan(actionDef.ClipIndex, runtimeSlot.Action.ClipTime, adv, false,
                                          runtimeSlot.Action.EmitZeroPending, runtimeSlot.Action.PlaybackId,
                                          static_cast<uint32_t>(slotIdx + 1), 0.0f, true);
                }
                runtimeSlot.Action.EmitZeroPending = false;
                runtimeSlot.Action.Elapsed += fixedDt;
                runtimeSlot.Action.InterruptedFadeElapsed += fixedDt;
                if (runtimeSlot.Action.ActionInertializer.Active) {
                    runtimeSlot.Action.ActionInertializer.Elapsed += fixedDt;
                    if (runtimeSlot.Action.ActionInertializer.Elapsed >= runtimeSlot.Action.ActionInertializer.Duration) {
                        runtimeSlot.Action.ActionInertializer.Active = false;
                    }
                }
                runtimeSlot.Action.ClipTime += adv;

                if (runtimeSlot.Action.FadingOut) {
                    runtimeSlot.Action.FadeOutElapsed += fixedDt;
                    if (runtimeSlot.Action.FadeOutElapsed >= actionDef.FadeOutSeconds) {
                        runtimeSlot.Action.Active = false;
                        runtimeSlot.Action.FadingOut = false;
                        runtimeSlot.Action.ActionInertializer.Active = false;
                    }
                } else if (runtimeSlot.Action.ClipTime >= static_cast<double>(clipDur) - 1e-5) {
                    runtimeSlot.Action.Active = false;
                    runtimeSlot.Action.ActionInertializer.Active = false;
                }
            }
        }

        // Deterministic event order across layers by traversalOffset -> layerIndex.
        if (m_CommittedEvents.size() > 1) {
            std::stable_sort(m_CommittedEvents.begin(), m_CommittedEvents.end(),
                [](const AnimationEventOccurrence& a, const AnimationEventOccurrence& b) {
                    if (std::abs(a.TraversalOffset - b.TraversalOffset) > 1e-5f) {
                        return a.TraversalOffset < b.TraversalOffset;
                    }
                    return a.LayerIndex < b.LayerIndex;
                });
        }

        // Advance runtime retarget clip clocks.
        for (size_t rtIdx = 0; rtIdx < m_RuntimeRetargetStates.size() && rtIdx < m_Program->RuntimeRetargetNodes.size(); ++rtIdx) {
            const auto& rtNode = m_Program->RuntimeRetargetNodes[rtIdx];
            if (rtNode.SourceClip && !m_RuntimeRetargetStates[rtIdx].HasExternalSourcePose) {
                m_RuntimeRetargetStates[rtIdx].ClipTime += static_cast<double>(fixedDt) * static_cast<double>(rtNode.SpeedMultiplier);
            }
        }

        BuildActiveOpMask(scratch, currentLOD);
        m_LastActiveOpCount = scratch.LastActiveOpCount;
        m_LastPrunedOpCount = scratch.LastPrunedOpCount;
    }

    void AnimatorInstanceState::EvaluateCurrentPose() {
        if (!m_Program || !m_Program->Rig) return;
        static thread_local PoseEvalScratch t_Scratch;
        t_Scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                                 static_cast<uint32_t>(m_Program->Rig->GetBoneCount()),
                                 static_cast<uint32_t>(m_Program->CurveNames.size()),
                                 m_Program->Ops.size());
        BuildActiveOpMask(t_Scratch, 0);
        m_LastActiveOpCount = t_Scratch.LastActiveOpCount;
        m_LastPrunedOpCount = t_Scratch.LastPrunedOpCount;
        ExecuteActiveOps(t_Scratch, 0);
    }

    bool AnimatorInstanceState::ApplyPostEvaluationModifier(
        const std::function<bool(AnimationPose&, const Skeleton&, const std::vector<size_t>&)>& modifier) {
        if (!modifier || !m_Program || !m_Program->Rig) return false;
        const auto& rig = *m_Program->Rig;
        if (!modifier(m_FinalLocalPose, rig, m_Program->EvalOrder)) return false;
        static thread_local PoseEvalScratch t_ModScratch;
        const size_t boneCount = rig.GetBoneCount();
        if (t_ModScratch.ScratchGlobals.size() < boneCount) {
            t_ModScratch.ScratchGlobals.resize(boneCount, glm::mat4(1.0f));
        }
        if (!m_FinalLocalPose.ComputeSkinningMatricesScratch(rig, m_Program->EvalOrder, t_ModScratch.ScratchGlobals, m_SkinningMatrices)) {
            return false;
        }
        for (size_t i = 0; i < boneCount; ++i) {
            m_GlobalMatrices[i] = t_ModScratch.ScratchGlobals[i];
        }
        return true;
    }

    bool AnimatorInstanceState::SampleStateAtTime(const std::string& stateName, float timeSeconds, AnimationPose& outPose) const {
        if (!m_Program || !m_Program->Rig || !std::isfinite(timeSeconds)) return false;
        const int32_t idx = m_Program->FindStateIndex(stateName);
        if (idx < 0) return false;
        const float effDur = std::max(1e-5f, GetStateEffectiveDuration(idx, false));
        const double phase = static_cast<double>(timeSeconds) / static_cast<double>(effDur);
        static thread_local PoseEvalScratch t_SampleScratch;
        t_SampleScratch.EnsureCapacity(2u, static_cast<uint32_t>(m_Program->Rig->GetBoneCount()),
                                       static_cast<uint32_t>(m_Program->CurveNames.size()),
                                       std::max<size_t>(1u, m_Program->Ops.size()));
        SampleStatePoseAndCurves(idx, phase, static_cast<double>(timeSeconds), nullptr, t_SampleScratch, &outPose, nullptr);
        return true;
    }

    void AnimatorInstanceState::StepFixed(float fixedDt) {
        if (!m_Program || !m_Program->Rig) return;
        if (!std::isfinite(fixedDt) || fixedDt < 0.0f) return;
        static thread_local PoseEvalScratch t_Scratch;
        UpdateAndPrune(fixedDt, t_Scratch, 0);
        ExecuteActiveOps(t_Scratch, 0);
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

    float AnimatorInstanceState::GetCurveValue(const std::string& name, float defaultVal) const {
        if (!m_Program) return defaultVal;
        const int32_t idx = m_Program->FindCurveIndex(name);
        if (idx < 0 || static_cast<size_t>(idx) >= m_FinalCurves.size()) return defaultVal;
        return m_FinalCurves[static_cast<size_t>(idx)];
    }

} // namespace Kite
