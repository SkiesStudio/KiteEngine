#include "CompiledControllerProgramInternal.hpp"
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace Kite {
    using namespace Kite::Detail;

    void AnimatorInstanceState::Initialize(std::shared_ptr<const CompiledControllerProgram> program) {
        m_Program = std::move(program);
        m_Generation = 1;
        m_NextPlaybackId = 1;

        m_FloatValues.clear();
        m_SmoothedFloatValues.clear();
        m_IntValues.clear();
        m_BoolValues.clear();
        m_TriggerFlags.clear();
        m_LayerStates.clear();
        m_RuntimeRetargetStates.clear();
        m_CommittedEvents.clear();
        m_EventsOverflowed = false;
        m_RootMotionDelta = {};
        m_AdditiveScaleClampWarning = false;

        if (!m_Program || !m_Program->Rig) {
            m_CurrentStateIndex = -1;
            m_FinalCurves.clear();
            m_PrevEvaluatedCurves.clear();
            m_InterruptedBaseCurves.clear();
            m_GlobalMatrices.clear();
            m_SkinningMatrices.clear();
            return;
        }

        m_FloatValues.assign(m_Program->FloatCount, 0.0f);
        m_SmoothedFloatValues.assign(m_Program->FloatCount, 0.0f);
        m_IntValues.assign(m_Program->IntCount, 0);
        m_BoolValues.assign(m_Program->BoolCount, 0);
        m_TriggerFlags.assign(m_Program->TriggerCount, 0);

        const size_t boneCount = m_Program->Rig->GetBoneCount();
        const size_t curveCount = m_Program->CurveNames.size();
        const size_t maxCh = m_Program->MaxClipChannels;
        const size_t maxCu = m_Program->MaxClipCurves;

        m_InterruptedBasePose.Resize(boneCount);
        m_InterruptedBaseCurves.assign(curveCount, 0.0f);
        m_FinalLocalPose.Resize(boneCount);
        m_FinalCurves.assign(curveCount, 0.0f);
        m_PrevEvaluatedPose.Resize(boneCount);
        m_PrevEvaluatedPose.InitFromSkeletonBindPose(*m_Program->Rig);
        m_PrevEvaluatedCurves.assign(curveCount, 0.0f);
        m_LastEvalDt = 0.0f;

        m_GlobalMatrices.assign(boneCount, glm::mat4(1.0f));
        m_SkinningMatrices.assign(boneCount, glm::mat4(1.0f));
        m_CommittedEvents.reserve(MaxQueuedEventsPerTick);

        auto initInertializer = [&](InertializerState& in) {
            in.Active = false;
            in.Elapsed = 0.0f;
            in.Duration = 0.2f;
            in.TransX0.assign(boneCount, glm::vec3(0.0f));
            in.TransV0.assign(boneCount, glm::vec3(0.0f));
            in.RotX0.assign(boneCount, glm::vec3(0.0f));
            in.RotV0.assign(boneCount, glm::vec3(0.0f));
            in.ScaleX0.assign(boneCount, glm::vec3(0.0f));
            in.ScaleV0.assign(boneCount, glm::vec3(0.0f));
            in.CurveX0.assign(curveCount, 0.0f);
            in.CurveV0.assign(curveCount, 0.0f);
        };
        initInertializer(m_Inertializer);

        auto initCursorBank = [&](StateCursorBank& bank) {
            for (size_t s = 0; s < bank.ChannelCursors.size(); ++s) {
                bank.ChannelCursors[s].assign(maxCh, ChannelKeyCursor{});
                bank.CurveCursors[s].assign(maxCu, CurveKeyCursor{});
            }
        };
        initCursorBank(m_BaseSourceCursors);
        initCursorBank(m_BaseTargetCursors);

        const size_t slotCount = m_Program->Layers.size() + (m_Program->HasImplicitActionSlot ? 1 : 0);
        m_LayerStates.resize(slotCount);
        for (auto& slot : m_LayerStates) {
            slot.ContinuousChannelCursors.assign(maxCh, ChannelKeyCursor{});
            slot.ContinuousCurveCursors.assign(maxCu, CurveKeyCursor{});
            slot.ActionChannelCursors.assign(maxCh, ChannelKeyCursor{});
            slot.ActionCurveCursors.assign(maxCu, CurveKeyCursor{});
            slot.Action.InterruptedPose.Resize(boneCount);
            initInertializer(slot.Action.ActionInertializer);
        }

        m_RuntimeRetargetStates.resize(m_Program->RuntimeRetargetNodes.size());
        for (size_t rtIdx = 0; rtIdx < m_RuntimeRetargetStates.size(); ++rtIdx) {
            const auto& rtNode = m_Program->RuntimeRetargetNodes[rtIdx];
            auto& rtState = m_RuntimeRetargetStates[rtIdx];
            rtState.ClipTime = 0.0;
            rtState.HasExternalSourcePose = false;
            if (rtNode.Table && rtNode.Table->GetSourceRig()) {
                const size_t srcBones = rtNode.Table->GetSourceRig()->GetBoneCount();
                rtState.SourceCursors.assign(srcBones, ChannelKeyCursor{});
                rtState.ExternalSourcePose.Resize(srcBones);
            }
        }

        for (const auto& param : m_Program->Parameters) {
            switch (param.Type) {
                case AnimatorParameterType::Float: {
                    const float defVal = (param.Default.index() == 0) ? std::get<float>(param.Default) : 0.0f;
                    m_FloatValues[param.TypedSlotIndex] = defVal;
                    m_SmoothedFloatValues[param.TypedSlotIndex] = defVal;
                    break;
                }
                case AnimatorParameterType::Int:
                    m_IntValues[param.TypedSlotIndex] = (param.Default.index() == 1) ? std::get<int32_t>(param.Default) : 0;
                    break;
                case AnimatorParameterType::Bool:
                    m_BoolValues[param.TypedSlotIndex] = (param.Default.index() == 2 && std::get<bool>(param.Default)) ? 1 : 0;
                    break;
                case AnimatorParameterType::Trigger:
                    m_TriggerFlags[param.TypedSlotIndex] = 0;
                    break;
            }
        }

        Reset(false);
        EvaluateCurrentPose();
    }

    void AnimatorInstanceState::Reset(bool bumpGeneration) {
        if (bumpGeneration) {
            ++m_Generation;
        }
        if (!m_Program) return;

        // Reset clears transient playback state (clocks, triggers, transitions, actions, queues)
        // while preserving authored/scene parameter values and snapping smoothed floats to match.
        m_SmoothedFloatValues = m_FloatValues;
        std::fill(m_TriggerFlags.begin(), m_TriggerFlags.end(), uint8_t(0));

        m_CurrentStateIndex = m_Program->EntryStateIndex;
        m_CurrentPhase = 0.0;
        m_CurrentTime = 0.0;
        m_BasePlaybackId = ++m_NextPlaybackId;
        m_BaseEmitZeroPending = true;

        m_IsTransitioning = false;
        m_TargetStateIndex = -1;
        m_TargetPhase = 0.0;
        m_TargetTime = 0.0;
        m_TargetEmitZeroPending = false;
        m_TransitionDuration = 0.0f;
        m_TransitionElapsed = 0.0f;
        m_ActiveTransitionPriority = -2147483647;
        m_InterruptedFadeActive = false;
        m_Inertializer.Active = false;
        m_Inertializer.Elapsed = 0.0f;
        std::fill(m_InterruptedBaseCurves.begin(), m_InterruptedBaseCurves.end(), 0.0f);
        std::fill(m_FinalCurves.begin(), m_FinalCurves.end(), 0.0f);
        std::fill(m_PrevEvaluatedCurves.begin(), m_PrevEvaluatedCurves.end(), 0.0f);
        if (m_Program->Rig) {
            m_PrevEvaluatedPose.InitFromSkeletonBindPose(*m_Program->Rig);
        }
        m_LastEvalDt = 0.0f;
        m_LastActiveOpCount = 0;
        m_LastPrunedOpCount = 0;

        auto resetCursorBank = [](StateCursorBank& bank) {
            for (auto& ch : bank.ChannelCursors) std::fill(ch.begin(), ch.end(), ChannelKeyCursor{});
            for (auto& cu : bank.CurveCursors) std::fill(cu.begin(), cu.end(), CurveKeyCursor{});
        };
        resetCursorBank(m_BaseSourceCursors);
        resetCursorBank(m_BaseTargetCursors);

        for (auto& slot : m_LayerStates) {
            slot.ContinuousTime = 0.0;
            slot.ContinuousPlaybackId = ++m_NextPlaybackId;
            slot.ContinuousEmitZeroPending = true;
            std::fill(slot.ContinuousChannelCursors.begin(), slot.ContinuousChannelCursors.end(), ChannelKeyCursor{});
            std::fill(slot.ContinuousCurveCursors.begin(), slot.ContinuousCurveCursors.end(), CurveKeyCursor{});
            slot.Action.Active = false;
            slot.Action.FadingOut = false;
            slot.Action.ActionIndex = -1;
            slot.Action.Handle = 0;
            slot.Action.HasInterruptedPose = false;
            slot.Action.ActionInertializer.Active = false;
            slot.Action.ActionInertializer.Elapsed = 0.0f;
            std::fill(slot.ActionChannelCursors.begin(), slot.ActionChannelCursors.end(), ChannelKeyCursor{});
            std::fill(slot.ActionCurveCursors.begin(), slot.ActionCurveCursors.end(), CurveKeyCursor{});
        }

        for (auto& rtState : m_RuntimeRetargetStates) {
            rtState.ClipTime = 0.0;
            rtState.HasExternalSourcePose = false;
            std::fill(rtState.SourceCursors.begin(), rtState.SourceCursors.end(), ChannelKeyCursor{});
        }

        m_MotionMatchQuery = PoseSearchQuery{};
        m_HasMotionMatchQuery = false;
        m_MotionMatchActiveDbClip = -1;
        m_MotionMatchActiveTime = 0.0;
        m_MotionMatchSearchAccum = 0.0f;
        m_LastMotionMatchResult = PoseSearchResult{};
        m_MotionMatchJumpCount = 0;
        m_MotionMatchSearchCount = 0;

        m_CommittedEvents.clear();
        m_EventsOverflowed = false;
        m_RootMotionDelta = {};
        m_AdditiveScaleClampWarning = false;
    }

    AnimatorInstanceState AnimatorInstanceState::CloneLightweight() const {
        AnimatorInstanceState copy;
        copy.Initialize(m_Program);
        if (!m_Program) return copy;

        // Share compiled program; copy only runtime values & cursors (never pending triggers/events).
        copy.m_FloatValues = m_FloatValues;
        copy.m_SmoothedFloatValues = m_SmoothedFloatValues;
        copy.m_IntValues = m_IntValues;
        copy.m_BoolValues = m_BoolValues;
        std::fill(copy.m_TriggerFlags.begin(), copy.m_TriggerFlags.end(), uint8_t(0));

        copy.m_CurrentStateIndex = m_CurrentStateIndex;
        copy.m_CurrentPhase = m_CurrentPhase;
        copy.m_CurrentTime = m_CurrentTime;
        copy.m_BaseEmitZeroPending = m_BaseEmitZeroPending;
        copy.m_IsTransitioning = m_IsTransitioning;
        copy.m_TargetStateIndex = m_TargetStateIndex;
        copy.m_TargetPhase = m_TargetPhase;
        copy.m_TargetTime = m_TargetTime;
        copy.m_TargetEmitZeroPending = m_TargetEmitZeroPending;
        copy.m_TransitionDuration = m_TransitionDuration;
        copy.m_TransitionElapsed = m_TransitionElapsed;
        copy.m_ActiveTransitionPriority = m_ActiveTransitionPriority;
        copy.m_InterruptedFadeActive = m_InterruptedFadeActive;
        if (m_InterruptedFadeActive) {
            copy.m_InterruptedBasePose = m_InterruptedBasePose;
            copy.m_InterruptedBaseCurves = m_InterruptedBaseCurves;
        }
        copy.m_Inertializer = m_Inertializer;

        for (size_t i = 0; i < copy.m_LayerStates.size() && i < m_LayerStates.size(); ++i) {
            copy.m_LayerStates[i].ContinuousTime = m_LayerStates[i].ContinuousTime;
            copy.m_LayerStates[i].ContinuousEmitZeroPending = m_LayerStates[i].ContinuousEmitZeroPending;
        }
        copy.EvaluateCurrentPose();
        return copy;
    }

    void AnimatorInstanceState::SetFloat(const std::string& nameOrId, float value) {
        if (!m_Program || !std::isfinite(value)) return;
        const int32_t idx = m_Program->FindParameterIndex(nameOrId);
        if (idx < 0) return;
        const auto& param = m_Program->Parameters[static_cast<size_t>(idx)];
        if (param.Type != AnimatorParameterType::Float) return;
        m_FloatValues[param.TypedSlotIndex] = value;
        if (param.DampingSeconds <= 0.0f) {
            m_SmoothedFloatValues[param.TypedSlotIndex] = value;
        }
    }

    float AnimatorInstanceState::GetFloat(const std::string& nameOrId, float defaultVal) const {
        if (!m_Program) return defaultVal;
        const int32_t idx = m_Program->FindParameterIndex(nameOrId);
        if (idx < 0) return defaultVal;
        const auto& param = m_Program->Parameters[static_cast<size_t>(idx)];
        if (param.Type != AnimatorParameterType::Float) return defaultVal;
        return m_FloatValues[param.TypedSlotIndex];
    }

    float AnimatorInstanceState::GetSmoothedFloat(int32_t paramIndex, float defaultVal) const {
        if (!m_Program || paramIndex < 0 || static_cast<size_t>(paramIndex) >= m_Program->Parameters.size()) {
            return defaultVal;
        }
        const auto& param = m_Program->Parameters[static_cast<size_t>(paramIndex)];
        if (param.Type != AnimatorParameterType::Float) return defaultVal;
        return m_SmoothedFloatValues[param.TypedSlotIndex];
    }

    void AnimatorInstanceState::SetInt(const std::string& nameOrId, int32_t value) {
        if (!m_Program) return;
        const int32_t idx = m_Program->FindParameterIndex(nameOrId);
        if (idx < 0) return;
        const auto& param = m_Program->Parameters[static_cast<size_t>(idx)];
        if (param.Type != AnimatorParameterType::Int) return;
        m_IntValues[param.TypedSlotIndex] = value;
    }

    int32_t AnimatorInstanceState::GetInt(const std::string& nameOrId, int32_t defaultVal) const {
        if (!m_Program) return defaultVal;
        const int32_t idx = m_Program->FindParameterIndex(nameOrId);
        if (idx < 0) return defaultVal;
        const auto& param = m_Program->Parameters[static_cast<size_t>(idx)];
        if (param.Type != AnimatorParameterType::Int) return defaultVal;
        return m_IntValues[param.TypedSlotIndex];
    }

    void AnimatorInstanceState::SetBool(const std::string& nameOrId, bool value) {
        if (!m_Program) return;
        const int32_t idx = m_Program->FindParameterIndex(nameOrId);
        if (idx < 0) return;
        const auto& param = m_Program->Parameters[static_cast<size_t>(idx)];
        if (param.Type != AnimatorParameterType::Bool) return;
        m_BoolValues[param.TypedSlotIndex] = value ? 1 : 0;
    }

    bool AnimatorInstanceState::GetBool(const std::string& nameOrId, bool defaultVal) const {
        if (!m_Program) return defaultVal;
        const int32_t idx = m_Program->FindParameterIndex(nameOrId);
        if (idx < 0) return defaultVal;
        const auto& param = m_Program->Parameters[static_cast<size_t>(idx)];
        if (param.Type != AnimatorParameterType::Bool) return defaultVal;
        return m_BoolValues[param.TypedSlotIndex] != 0;
    }

    void AnimatorInstanceState::SetTrigger(const std::string& nameOrId) {
        if (!m_Program) return;
        const int32_t idx = m_Program->FindParameterIndex(nameOrId);
        if (idx < 0) return;
        const auto& param = m_Program->Parameters[static_cast<size_t>(idx)];
        if (param.Type != AnimatorParameterType::Trigger) return;
        m_TriggerFlags[param.TypedSlotIndex] = 1;
    }

    bool AnimatorInstanceState::PeekTrigger(const std::string& nameOrId) const {
        if (!m_Program) return false;
        const int32_t idx = m_Program->FindParameterIndex(nameOrId);
        if (idx < 0) return false;
        const auto& param = m_Program->Parameters[static_cast<size_t>(idx)];
        if (param.Type != AnimatorParameterType::Trigger) return false;
        return m_TriggerFlags[param.TypedSlotIndex] != 0;
    }

    bool AnimatorInstanceState::CheckAndConsumeTrigger(const std::string& nameOrId) {
        if (!m_Program) return false;
        const int32_t idx = m_Program->FindParameterIndex(nameOrId);
        if (idx < 0) return false;
        const auto& param = m_Program->Parameters[static_cast<size_t>(idx)];
        if (param.Type != AnimatorParameterType::Trigger) return false;
        if (m_TriggerFlags[param.TypedSlotIndex] == 0) return false;
        m_TriggerFlags[param.TypedSlotIndex] = 0;
        return true;
    }

    const std::string& AnimatorInstanceState::GetCurrentStateName() const {
        static const std::string s_Empty;
        if (!m_Program || m_CurrentStateIndex < 0 || static_cast<size_t>(m_CurrentStateIndex) >= m_Program->States.size()) {
            return s_Empty;
        }
        return m_Program->States[static_cast<size_t>(m_CurrentStateIndex)].Name;
    }

    float AnimatorInstanceState::GetTransitionProgress() const {
        if (!m_IsTransitioning || m_TransitionDuration <= 0.0f) return 1.0f;
        return std::clamp(m_TransitionElapsed / m_TransitionDuration, 0.0f, 1.0f);
    }

    bool AnimatorInstanceState::SetCurrentState(const std::string& stateName, float transitionDuration) {
        if (!m_Program || !std::isfinite(transitionDuration) || transitionDuration < 0.0f) return false;
        const int32_t targetIdx = m_Program->FindStateIndex(stateName);
        if (targetIdx < 0) return false;

        if (transitionDuration <= 0.0f || m_CurrentStateIndex < 0) {
            m_CurrentStateIndex = targetIdx;
            m_CurrentPhase = 0.0;
            m_CurrentTime = 0.0;
            m_BasePlaybackId = ++m_NextPlaybackId;
            m_BaseEmitZeroPending = true;
            m_IsTransitioning = false;
            m_TargetStateIndex = -1;
            m_TargetPhase = 0.0;
            m_TargetTime = 0.0;
            m_TransitionDuration = 0.0f;
            m_TransitionElapsed = 0.0f;
            m_InterruptedFadeActive = false;
            m_Inertializer.Active = false;
            m_Inertializer.Elapsed = 0.0f;
            m_ActiveTransitionPriority = -2147483647;
        } else {
            m_IsTransitioning = true;
            m_TargetStateIndex = targetIdx;
            m_TargetPhase = 0.0;
            m_TargetTime = 0.0;
            m_TargetPlaybackId = ++m_NextPlaybackId;
            m_TargetEmitZeroPending = true;
            m_TransitionDuration = transitionDuration;
            m_TransitionElapsed = 0.0f;
            m_InterruptedFadeActive = false;
            m_Inertializer.Active = false;
            m_Inertializer.Elapsed = 0.0f;
        }
        return true;
    }

    ActionCommandResult AnimatorInstanceState::TriggerAction(const std::string& nameOrId) {
        ActionCommandResult result;
        if (!m_Program) {
            result.Status = ActionCommandStatus::RejectedInvalidState;
            result.Diagnostic = "Animator instance is not initialized";
            return result;
        }
        const int32_t actionIdx = m_Program->FindActionIndex(nameOrId);
        if (actionIdx < 0) {
            result.Status = ActionCommandStatus::RejectedNotFound;
            result.Diagnostic = "Unknown one-shot action: " + nameOrId;
            return result;
        }
        const auto& action = m_Program->Actions[static_cast<size_t>(actionIdx)];
        if (action.LayerSlot < 0 || static_cast<size_t>(action.LayerSlot) >= m_LayerStates.size()) {
            result.Status = ActionCommandStatus::RejectedInvalidState;
            result.Diagnostic = "Invalid layer slot for action: " + action.Name;
            return result;
        }

        auto& layerState = m_LayerStates[static_cast<size_t>(action.LayerSlot)];
        auto& slot = layerState.Action;
        if (slot.Active && !slot.FadingOut && action.Priority <= slot.Priority) {
            result.Status = ActionCommandStatus::RejectedLowerOrEqualPriority;
            result.InstanceGeneration = m_Generation;
            result.LayerSlot = action.LayerSlot;
            result.Diagnostic = "Active higher-or-equal priority action rejects '" + action.Name + "'";
            return result;
        }

        bool interruptedOld = false;
        if (slot.Active) {
            interruptedOld = true;
            const auto& oldAction = m_Program->Actions[static_cast<size_t>(slot.ActionIndex)];
            const auto& oldClipEntry = m_Program->Clips[static_cast<size_t>(oldAction.ClipIndex)];
            const uint32_t boneCount = static_cast<uint32_t>(m_Program->Rig ? m_Program->Rig->GetBoneCount() : 0);
            const uint32_t curveCount = static_cast<uint32_t>(m_Program->CurveNames.size());

            if (action.FadeMode == TransitionBlendMode::Inertialize && action.FadeInSeconds > 1e-5f && boneCount > 0) {
                static thread_local PoseEvalScratch t_ActionScratch;
                t_ActionScratch.EnsureCapacity(4u, boneCount, curveCount, std::max<size_t>(1u, m_Program->Ops.size()));
                constexpr float kEps = 1e-3f;
                const float oldTime = static_cast<float>(slot.ClipTime);
                const float oldPrevTime = std::max(0.0f, oldTime - kEps);
                const float actualOldDt = oldTime - oldPrevTime;

                auto& regOld0 = t_ActionScratch.Registers[0];
                auto& regOldPrev = t_ActionScratch.Registers[1];
                auto& regNew0 = t_ActionScratch.Registers[2];
                auto& regNewEps = t_ActionScratch.Registers[3];

                SampleClipAndCurves(oldAction.ClipIndex, oldTime, false, nullptr, nullptr,
                                    &regOld0.Pose, regOld0.Curves.empty() ? nullptr : regOld0.Curves.data());
                SampleClipAndCurves(oldAction.ClipIndex, oldPrevTime, false, nullptr, nullptr,
                                    &regOldPrev.Pose, regOldPrev.Curves.empty() ? nullptr : regOldPrev.Curves.data());
                if (slot.ActionInertializer.Active) {
                    const float prevInertTime = std::max(0.0f, slot.ActionInertializer.Elapsed - kEps);
                    float h0 = 0.0f, h1 = 0.0f;
                    EvaluateQuinticKernel(slot.ActionInertializer.Elapsed, slot.ActionInertializer.Duration, h0, h1);
                    float ph0 = 0.0f, ph1 = 0.0f;
                    EvaluateQuinticKernel(prevInertTime, slot.ActionInertializer.Duration, ph0, ph1);
                    for (uint32_t b = 0; b < boneCount; ++b) {
                        regOld0.Pose.Transforms[b].Translation += slot.ActionInertializer.TransX0[b] * h0 + slot.ActionInertializer.TransV0[b] * h1;
                        regOld0.Pose.Transforms[b].Rotation = glm::normalize(QuatExpOffset(slot.ActionInertializer.RotX0[b] * h0 + slot.ActionInertializer.RotV0[b] * h1) * glm::normalize(regOld0.Pose.Transforms[b].Rotation));
                        regOld0.Pose.Transforms[b].Scale = glm::max(regOld0.Pose.Transforms[b].Scale + slot.ActionInertializer.ScaleX0[b] * h0 + slot.ActionInertializer.ScaleV0[b] * h1, glm::vec3(1e-4f));
                        regOldPrev.Pose.Transforms[b].Translation += slot.ActionInertializer.TransX0[b] * ph0 + slot.ActionInertializer.TransV0[b] * ph1;
                        regOldPrev.Pose.Transforms[b].Rotation = glm::normalize(QuatExpOffset(slot.ActionInertializer.RotX0[b] * ph0 + slot.ActionInertializer.RotV0[b] * ph1) * glm::normalize(regOldPrev.Pose.Transforms[b].Rotation));
                        regOldPrev.Pose.Transforms[b].Scale = glm::max(regOldPrev.Pose.Transforms[b].Scale + slot.ActionInertializer.ScaleX0[b] * ph0 + slot.ActionInertializer.ScaleV0[b] * ph1, glm::vec3(1e-4f));
                    }
                    for (uint32_t c = 0; c < curveCount; ++c) {
                        regOld0.Curves[c] += slot.ActionInertializer.CurveX0[c] * h0 + slot.ActionInertializer.CurveV0[c] * h1;
                        regOldPrev.Curves[c] += slot.ActionInertializer.CurveX0[c] * ph0 + slot.ActionInertializer.CurveV0[c] * ph1;
                    }
                }

                SampleClipAndCurves(action.ClipIndex, 0.0f, false, nullptr, nullptr,
                                    &regNew0.Pose, regNew0.Curves.empty() ? nullptr : regNew0.Curves.data());
                SampleClipAndCurves(action.ClipIndex, kEps, false, nullptr, nullptr,
                                    &regNewEps.Pose, regNewEps.Curves.empty() ? nullptr : regNewEps.Curves.data());

                slot.ActionInertializer.Active = true;
                slot.ActionInertializer.Elapsed = 0.0f;
                slot.ActionInertializer.Duration = action.FadeInSeconds;
                const float invOldDt = (actualOldDt > 1e-6f) ? (1.0f / actualOldDt) : 0.0f;
                const float invNewDt = 1.0f / kEps;
                for (uint32_t b = 0; b < boneCount; ++b) {
                    const auto& s0 = regOld0.Pose.Transforms[b];
                    const auto& sp = regOldPrev.Pose.Transforms[b];
                    const auto& d0 = regNew0.Pose.Transforms[b];
                    const auto& de = regNewEps.Pose.Transforms[b];
                    slot.ActionInertializer.TransX0[b] = s0.Translation - d0.Translation;
                    slot.ActionInertializer.TransV0[b] = (s0.Translation - sp.Translation) * invOldDt - (de.Translation - d0.Translation) * invNewDt;
                    slot.ActionInertializer.RotX0[b] = QuatLogDiff(s0.Rotation, d0.Rotation);
                    slot.ActionInertializer.RotV0[b] = QuatLogDiff(s0.Rotation, sp.Rotation) * invOldDt - QuatLogDiff(de.Rotation, d0.Rotation) * invNewDt;
                    slot.ActionInertializer.ScaleX0[b] = s0.Scale - d0.Scale;
                    slot.ActionInertializer.ScaleV0[b] = (s0.Scale - sp.Scale) * invOldDt - (de.Scale - d0.Scale) * invNewDt;
                }
                for (uint32_t c = 0; c < curveCount; ++c) {
                    slot.ActionInertializer.CurveX0[c] = regOld0.Curves[c] - regNew0.Curves[c];
                    slot.ActionInertializer.CurveV0[c] = (regOld0.Curves[c] - regOldPrev.Curves[c]) * invOldDt - (regNewEps.Curves[c] - regNew0.Curves[c]) * invNewDt;
                }
                slot.HasInterruptedPose = false;
                slot.InterruptedFadeElapsed = 0.0f;
                slot.InterruptedFadeDuration = 0.0f;
            } else {
                oldClipEntry.Clip->SamplePosePrebound(static_cast<float>(slot.ClipTime), *m_Program->Rig,
                                                      oldClipEntry.BoneToChannel, m_Program->BindPoseTransforms,
                                                      slot.InterruptedPose, false);
                slot.ActionInertializer.Active = false;
                slot.ActionInertializer.Elapsed = 0.0f;
                slot.HasInterruptedPose = (action.FadeInSeconds > 1e-5f);
                slot.InterruptedFadeElapsed = 0.0f;
                slot.InterruptedFadeDuration = action.FadeInSeconds;
            }
        } else {
            slot.HasInterruptedPose = false;
            slot.InterruptedFadeElapsed = 0.0f;
            slot.InterruptedFadeDuration = 0.0f;
            slot.ActionInertializer.Active = false;
            slot.ActionInertializer.Elapsed = 0.0f;
        }

        std::fill(layerState.ActionChannelCursors.begin(), layerState.ActionChannelCursors.end(), ChannelKeyCursor{});
        std::fill(layerState.ActionCurveCursors.begin(), layerState.ActionCurveCursors.end(), CurveKeyCursor{});

        slot.Active = true;
        slot.FadingOut = false;
        slot.ActionIndex = actionIdx;
        slot.Handle = ++m_NextPlaybackId;
        slot.Generation = m_Generation;
        slot.Priority = action.Priority;
        slot.Elapsed = 0.0f;
        slot.FadeOutElapsed = 0.0f;
        slot.BlendStartWeight = interruptedOld ? 1.0f : 0.0f;
        slot.ClipTime = 0.0;
        slot.PlaybackId = slot.Handle;
        slot.EmitZeroPending = action.EmitGameplayEvents;

        result.Status = ActionCommandStatus::Accepted;
        result.PlaybackHandle = slot.Handle;
        result.InstanceGeneration = m_Generation;
        result.LayerSlot = action.LayerSlot;
        return result;
    }

    ActionCommandResult AnimatorInstanceState::CancelAction(uint64_t handle) {
        ActionCommandResult result;
        result.InstanceGeneration = m_Generation;
        if (!m_Program || handle == 0) {
            result.Status = ActionCommandStatus::RejectedInvalidState;
            result.Diagnostic = "Invalid action handle";
            return result;
        }

        for (size_t i = 0; i < m_LayerStates.size(); ++i) {
            auto& slot = m_LayerStates[i].Action;
            if (slot.Active && slot.Handle == handle && slot.Generation == m_Generation) {
                const auto& action = m_Program->Actions[static_cast<size_t>(slot.ActionIndex)];
                // Stop emitting any future gameplay events immediately upon cancellation.
                slot.EmitZeroPending = false;
                if (action.FadeOutSeconds <= 1e-5f) {
                    slot.Active = false;
                    slot.FadingOut = false;
                    slot.ActionInertializer.Active = false;
                } else {
                    float curWeight = 1.0f;
                    if (action.FadeInSeconds > 1e-5f && slot.Elapsed < action.FadeInSeconds) {
                        const float raw = std::clamp(slot.Elapsed / action.FadeInSeconds, 0.0f, 1.0f);
                        curWeight = slot.ActionInertializer.Active
                            ? std::lerp(slot.BlendStartWeight, 1.0f, raw)
                            : raw;
                    }
                    slot.FadingOut = true;
                    slot.FadeOutElapsed = 0.0f;
                    slot.BlendStartWeight = curWeight;
                }
                result.Status = ActionCommandStatus::Cancelled;
                result.PlaybackHandle = handle;
                result.LayerSlot = static_cast<int32_t>(i);
                return result;
            }
        }

        result.Status = ActionCommandStatus::RejectedNotFound;
        result.Diagnostic = "Action handle not active or belongs to stale generation";
        return result;
    }

    bool AnimatorInstanceState::IsActionActive(uint64_t handle) const {
        for (const auto& l : m_LayerStates) {
            if (!l.Action.Active) continue;
            if (handle == 0 || (l.Action.Handle == handle && l.Action.Generation == m_Generation)) {
                return true;
            }
        }
        return false;
    }

    float AnimatorInstanceState::GetStateEffectiveDuration(int32_t stateIndex, bool useSmoothed) const {
        if (!m_Program || stateIndex < 0 || static_cast<size_t>(stateIndex) >= m_Program->States.size()) return 1.0f;
        const auto& s = m_Program->States[static_cast<size_t>(stateIndex)];
        auto getFloat = [&](int32_t idx) -> float {
            if (idx < 0) return 0.0f;
            const auto slot = m_Program->Parameters[static_cast<size_t>(idx)].TypedSlotIndex;
            return useSmoothed ? m_SmoothedFloatValues[slot] : m_FloatValues[slot];
        };

        if (s.NodeType == AnimationNodeType::Clip && s.ClipIndex >= 0) {
            return std::max(0.0f, m_Program->Clips[static_cast<size_t>(s.ClipIndex)].Clip->GetDuration());
        }
        if (s.NodeType == AnimationNodeType::BlendSpace1D && s.Blend1D) {
            return std::max(0.0f, s.Blend1D->GetBlendedDuration(getFloat(s.BlendParamXIndex)));
        }
        if (s.NodeType == AnimationNodeType::BlendSpace2D && s.Blend2D) {
            return std::max(0.0f, s.Blend2D->GetBlendedDuration(glm::vec2(getFloat(s.BlendParamXIndex), getFloat(s.BlendParamYIndex))));
        }
        if (s.NodeType == AnimationNodeType::MotionMatching) {
            int32_t activeClip = s.FallbackClipIndex;
            if (m_MotionMatchActiveDbClip >= 0 &&
                static_cast<size_t>(m_MotionMatchActiveDbClip) < s.PoseDbClipToProgramClip.size()) {
                const int32_t mapped = s.PoseDbClipToProgramClip[static_cast<size_t>(m_MotionMatchActiveDbClip)];
                if (mapped >= 0) activeClip = mapped;
            }
            if (activeClip >= 0 && static_cast<size_t>(activeClip) < m_Program->Clips.size()) {
                return std::max(0.0f, m_Program->Clips[static_cast<size_t>(activeClip)].Clip->GetDuration());
            }
        }
        return 1.0f;
    }

    int32_t AnimatorInstanceState::GetStateDominantClipIndex(int32_t stateIndex, bool useSmoothed) const {
        if (!m_Program || stateIndex < 0 || static_cast<size_t>(stateIndex) >= m_Program->States.size()) return -1;
        const auto& s = m_Program->States[static_cast<size_t>(stateIndex)];
        if (s.NodeType == AnimationNodeType::Clip) return s.ClipIndex;
        if (s.NodeType == AnimationNodeType::MotionMatching) {
            if (m_MotionMatchActiveDbClip >= 0 &&
                static_cast<size_t>(m_MotionMatchActiveDbClip) < s.PoseDbClipToProgramClip.size()) {
                const int32_t mapped = s.PoseDbClipToProgramClip[static_cast<size_t>(m_MotionMatchActiveDbClip)];
                if (mapped >= 0) return mapped;
            }
            return s.FallbackClipIndex;
        }

        auto getFloat = [&](int32_t idx) -> float {
            if (idx < 0) return 0.0f;
            const auto slot = m_Program->Parameters[static_cast<size_t>(idx)].TypedSlotIndex;
            return useSmoothed ? m_SmoothedFloatValues[slot] : m_FloatValues[slot];
        };

        std::array<BlendSampleWeight, BlendSpace2D::MaxActiveSamples> weights{};
        size_t n = 0;
        if (s.NodeType == AnimationNodeType::BlendSpace1D && s.Blend1D) {
            n = s.Blend1D->EvaluateWeights(getFloat(s.BlendParamXIndex), weights.data(), weights.size());
        } else if (s.NodeType == AnimationNodeType::BlendSpace2D && s.Blend2D) {
            n = s.Blend2D->EvaluateWeights(glm::vec2(getFloat(s.BlendParamXIndex), getFloat(s.BlendParamYIndex)),
                                           weights.data(), weights.size());
        }
        if (n == 0) return -1;

        size_t domIdx = weights[0].PointIndex;
        float domWeight = weights[0].Weight;
        for (size_t i = 1; i < n; ++i) {
            if (weights[i].Weight > domWeight + 1e-6f ||
                (std::abs(weights[i].Weight - domWeight) <= 1e-6f && weights[i].PointIndex < domIdx)) {
                domWeight = weights[i].Weight;
                domIdx = weights[i].PointIndex;
            }
        }
        if (domIdx < s.PointClipIndices.size()) {
            return s.PointClipIndices[domIdx];
        }
        return -1;
    }

    bool AnimatorInstanceState::EvaluateCondition(const CompiledCondition& cond) const {
        if (cond.Operator == ConditionOperator::AlwaysTrue) return true;
        if (cond.ParameterIndex < 0 || static_cast<size_t>(cond.ParameterIndex) >= m_Program->Parameters.size()) {
            return false;
        }
        const auto& param = m_Program->Parameters[static_cast<size_t>(cond.ParameterIndex)];
        const uint32_t slot = param.TypedSlotIndex;

        switch (param.Type) {
            case AnimatorParameterType::Float: {
                const float val = m_FloatValues[slot];
                const float op = (cond.Operand.index() == 0) ? std::get<float>(cond.Operand) : 0.0f;
                switch (cond.Operator) {
                    case ConditionOperator::Greater: return val > op;
                    case ConditionOperator::Less: return val < op;
                    case ConditionOperator::GreaterOrEqual: return val >= op;
                    case ConditionOperator::LessOrEqual: return val <= op;
                    case ConditionOperator::Equal: return std::abs(val - op) < 1e-4f;
                    case ConditionOperator::NotEqual: return std::abs(val - op) >= 1e-4f;
                    default: return false;
                }
            }
            case AnimatorParameterType::Int: {
                const int32_t val = m_IntValues[slot];
                const int32_t op = (cond.Operand.index() == 1) ? std::get<int32_t>(cond.Operand) : 0;
                switch (cond.Operator) {
                    case ConditionOperator::Greater: return val > op;
                    case ConditionOperator::Less: return val < op;
                    case ConditionOperator::GreaterOrEqual: return val >= op;
                    case ConditionOperator::LessOrEqual: return val <= op;
                    case ConditionOperator::Equal: return val == op;
                    case ConditionOperator::NotEqual: return val != op;
                    default: return false;
                }
            }
            case AnimatorParameterType::Bool: {
                const bool val = m_BoolValues[slot] != 0;
                const bool op = (cond.Operand.index() == 2) ? std::get<bool>(cond.Operand) : true;
                switch (cond.Operator) {
                    case ConditionOperator::IsTrue: return val;
                    case ConditionOperator::IsFalse: return !val;
                    case ConditionOperator::Equal: return val == op;
                    case ConditionOperator::NotEqual: return val != op;
                    default: return false;
                }
            }
            case AnimatorParameterType::Trigger:
                return cond.Operator == ConditionOperator::Triggered && m_TriggerFlags[slot] != 0;
        }
        return false;
    }

    bool AnimatorInstanceState::EvaluateTransition(int32_t transitionIndex, int32_t& outWinningGroup) const {
        outWinningGroup = -1;
        const auto& t = m_Program->Transitions[static_cast<size_t>(transitionIndex)];
        if (t.ConditionGroups.empty()) return true;

        for (size_t g = 0; g < t.ConditionGroups.size(); ++g) {
            bool groupOk = true;
            for (const auto& cond : t.ConditionGroups[g]) {
                if (!EvaluateCondition(cond)) {
                    groupOk = false;
                    break;
                }
            }
            if (groupOk) {
                outWinningGroup = static_cast<int32_t>(g);
                return true;
            }
        }
        return false;
    }

    void AnimatorInstanceState::ComputeLayerSlotWeights(size_t slotIdx, uint8_t currentLOD,
                                                        float& outContWeight, float& outActionWeight,
                                                        int32_t& outMaskIndex) const {
        outContWeight = 0.0f;
        outActionWeight = 0.0f;
        outMaskIndex = -1;
        if (!m_Program || slotIdx >= m_LayerStates.size()) return;

        const size_t compiledLayerCount = m_Program->Layers.size();
        const bool isCompiledLayer = (slotIdx < compiledLayerCount);
        const auto& runtimeSlot = m_LayerStates[slotIdx];

        if (isCompiledLayer) {
            const auto& layerDef = m_Program->Layers[slotIdx];
            outMaskIndex = layerDef.MaskIndex;
            if (currentLOD <= layerDef.MaxLOD && layerDef.ClipIndex >= 0) {
                outContWeight = (layerDef.WeightParamIndex >= 0)
                    ? std::clamp(GetSmoothedFloat(layerDef.WeightParamIndex, layerDef.DefaultWeight), 0.0f, 1.0f)
                    : layerDef.DefaultWeight;
            }
        }

        if (runtimeSlot.Action.Active && runtimeSlot.Action.ActionIndex >= 0) {
            const auto& actionDef = m_Program->Actions[static_cast<size_t>(runtimeSlot.Action.ActionIndex)];
            if (actionDef.MaskIndex >= 0) {
                outMaskIndex = actionDef.MaskIndex;
            } else if (!isCompiledLayer) {
                outMaskIndex = -1;
            }

            if (isCompiledLayer && currentLOD > m_Program->Layers[slotIdx].MaxLOD) {
                outActionWeight = 0.0f;
                return;
            }

            if (runtimeSlot.Action.FadingOut) {
                const float fadeFrac = (actionDef.FadeOutSeconds > 1e-5f)
                    ? std::clamp(runtimeSlot.Action.FadeOutElapsed / actionDef.FadeOutSeconds, 0.0f, 1.0f)
                    : 1.0f;
                outActionWeight = runtimeSlot.Action.BlendStartWeight * (1.0f - fadeFrac);
            } else {
                float fadeInW = 1.0f;
                if (actionDef.FadeInSeconds > 1e-5f && runtimeSlot.Action.Elapsed < actionDef.FadeInSeconds) {
                    const float rawIn = std::clamp(runtimeSlot.Action.Elapsed / actionDef.FadeInSeconds, 0.0f, 1.0f);
                    fadeInW = runtimeSlot.Action.ActionInertializer.Active
                        ? std::lerp(runtimeSlot.Action.BlendStartWeight, 1.0f, rawIn)
                        : rawIn;
                }
                const auto& actionClipEntry = m_Program->Clips[static_cast<size_t>(actionDef.ClipIndex)];
                const float dur = std::max(0.0f, actionClipEntry.Clip->GetDuration());
                float fadeOutW = 1.0f;
                if (actionDef.FadeOutSeconds > 1e-5f && dur > 1e-5f) {
                    const float outStart = std::max(0.0f, dur - actionDef.FadeOutSeconds);
                    if (runtimeSlot.Action.ClipTime >= static_cast<double>(outStart)) {
                        const float tOut = static_cast<float>((runtimeSlot.Action.ClipTime - outStart) /
                            std::max(1e-5f, dur - outStart));
                        fadeOutW = std::clamp(1.0f - tOut, 0.0f, 1.0f);
                    }
                }
                outActionWeight = std::min(fadeInW, fadeOutW);
            }
        }
    }

} // namespace Kite
