#pragma once
#include <Kite/Export.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/BlendSpace1D.hpp>
#include <Kite/BlendSpace2D.hpp>
#include <Kite/AnimationPose.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <string>
#include <vector>
#include <unordered_map>
#include <memory>
#include <functional>
#include <cstdint>

namespace Kite {

    struct AnimationState {
        std::string Name;
        AnimationNodeType Type = AnimationNodeType::Clip;
        std::shared_ptr<AnimationClip> Clip;
        std::shared_ptr<BlendSpace1D> BlendSpace;
        std::shared_ptr<BlendSpace2D> Blend2D;
        std::string BlendParameterName = "Speed"; // Used if Type == BlendSpace1D or X axis of 2D
        bool Loop = true;
        float SpeedMultiplier = 1.0f;
        AnimationId Id;
        std::string MotionAssetRef;
        std::string BlendParameterY;
        glm::vec2 GraphPosition{0};
        std::vector<std::string> BlendMotionRefs;

        void Sample(float time, float blendParam, const Skeleton& skeleton, AnimationPose& outPose) const;
        void Sample2D(float time, glm::vec2 blendParams, const Skeleton& skeleton, AnimationPose& outPose) const;
        float GetDuration(float blendParam = 0.0f) const;
        float GetDuration2D(glm::vec2 blendParams) const;
    };

    using TransitionConditionOperator = ConditionOperator;

    class AnimationStateMachine;

    struct TransitionRule {
        std::string Parameter;
        TransitionConditionOperator Operator = TransitionConditionOperator::AlwaysTrue;
        float FloatOperand = 0.0f;
        int32_t IntOperand = 0;
        bool BoolOperand = false;

        bool Evaluate(const AnimationStateMachine& sm) const;
    };

    struct AnimationTransition {
        std::string FromState;
        std::string ToState;
        float Duration = 0.2f;       // Crossfade duration in seconds
        TransitionBlendMode BlendMode = TransitionBlendMode::Crossfade;
        bool HasExitTime = false;     // Wait for state playback to finish
        float ExitTime = 1.0f;        // Normalized time [0..1]
        float ExitPhase = 1.0f;
        int32_t Priority = 0;        // Greater priority evaluated first
        std::vector<TransitionRule> Rules;
        std::vector<ConditionDefinition> PureConditions;
        AnimationId Id;
        bool IsAnyState = false;
        bool CanTransitionToSelf = false;
        bool AllowInterruption = false;
        std::vector<ConditionGroupDefinition> ConditionGroups;
    };

    class AnimationStateMachine {
    public:
        AnimationStateMachine() = default;
        explicit AnimationStateMachine(std::string name) : m_Name(std::move(name)) {}

        const std::string& GetName() const { return m_Name; }
        void SetName(const std::string& name) { m_Name = name; }

        void SetResourceRig(std::shared_ptr<const Skeleton> rig) { m_ResourceRig = std::move(rig); }
        const std::shared_ptr<const Skeleton>& GetResourceRig() const { return m_ResourceRig; }
        const AnimationId& GetDefinitionId() const { return m_SourceDefinition ? m_SourceDefinition->Id : m_DefinitionId; }
        const std::shared_ptr<const AnimatorControllerDefinition>& GetSourceDefinition() const { return m_SourceDefinition; }
        void SetSourceDefinition(AnimatorControllerDefinition definition) { m_SourceDefinition = std::make_shared<const AnimatorControllerDefinition>(std::move(definition)); }
        KITE_API void AddState(const AnimationState& state);
        KITE_API void AddTransition(const AnimationTransition& transition);

        KITE_API const AnimationState* FindState(const std::string& name) const;

        KITE_API bool SetEntryState(const std::string& stateName);
        float GetCurrentStateTime() const { return m_Program ? m_InstanceState.GetCurrentStateTime() : m_CurrentStateTime; }
        KITE_API void SetCurrentState(const std::string& stateName, float transitionDuration = 0.0f);
        const std::string& GetCurrentStateName() const { return m_Program ? m_InstanceState.GetCurrentStateName() : m_CurrentStateName; }
        const std::string& GetInitialStateName() const { return m_InitialStateName; }

        const std::unordered_map<std::string, AnimationState>& GetStates() const { return m_States; }
        const std::vector<AnimationTransition>& GetTransitions() const { return m_Transitions; }
        const std::unordered_map<AnimationId, ParameterDefinition>& GetDeclaredParameters() const { return m_DeclaredParameters; }
        const std::unordered_map<std::string, float>& GetFloatParameters() const { return m_FloatParams; }
        const std::unordered_map<std::string, int32_t>& GetIntParameters() const { return m_IntParams; }
        const std::unordered_map<std::string, bool>& GetBoolParameters() const { return m_BoolParams; }

        bool IsTransitioning() const { return m_Program ? m_InstanceState.IsTransitioning() : m_IsTransitioning; }
        KITE_API float GetTransitionProgress() const;

        // Parameters
        KITE_API void SetFloat(const std::string& name, float value);
        KITE_API float GetFloat(const std::string& name, float defaultVal = 0.0f) const;

        KITE_API void SetInt(const std::string& name, int32_t value);
        KITE_API int32_t GetInt(const std::string& name, int32_t defaultVal = 0) const;

        KITE_API void SetBool(const std::string& name, bool value);
        KITE_API bool GetBool(const std::string& name, bool defaultVal = false) const;

        KITE_API void SetTrigger(const std::string& name);
        KITE_API bool PeekTrigger(const std::string& name) const;
        KITE_API bool CheckAndConsumeTrigger(const std::string& name);

        // Parameter declaration, stable ID lookup and renaming
        KITE_API void DeclareParameter(const ParameterDefinition& param);
        KITE_API const ParameterDefinition* GetParameterDeclaration(const std::string& nameOrId) const;
        KITE_API bool RenameParameter(const std::string& oldName, const std::string& newName);
        KITE_API bool ValidateParameterType(const std::string& nameOrId, AnimatorParameterType expectedType) const;

        KITE_API static bool EvaluateCondition(const ConditionDefinition& cond, const AnimationStateMachine& sm);

        // Reset state machine to initial state and clear transient triggers
        KITE_API void Reset();

        // Deep-clone definition with independent instance state (flyweight share when compiled program bound)
        KITE_API std::shared_ptr<AnimationStateMachine> Clone(std::string* diagnostic = nullptr) const;

        // Attach shared immutable compiled program (eliminates per-instance Skeleton/Clip deep cloning).
        KITE_API void BindCompiledProgram(std::shared_ptr<const CompiledControllerProgram> program);
        bool HasCompiledProgram() const { return m_Program != nullptr; }
        const std::shared_ptr<const CompiledControllerProgram>& GetCompiledProgram() const { return m_Program; }
        const AnimatorInstanceState& GetInstanceState() const { return m_InstanceState; }
        AnimatorInstanceState& GetMutableInstanceState() { return m_InstanceState; }

        KITE_API ActionCommandResult TriggerAction(const std::string& nameOrId);
        KITE_API ActionCommandResult CancelAction(uint64_t handle);
        KITE_API bool IsActionActive(uint64_t handle = 0) const;
        KITE_API bool SampleStateAtTime(const std::string& stateName, float timeSeconds, AnimationPose& outPose) const;
        KITE_API const std::vector<AnimationEventOccurrence>& GetCommittedEvents() const;
        KITE_API void ClearCommittedEvents();
        KITE_API bool DidEventsOverflow() const;
        KITE_API RootMotionDelta ConsumeRootMotionDelta();
        KITE_API const RootMotionDelta& GetLastRootMotionDelta() const;
        KITE_API bool ApplyPostEvaluationModifier(const std::function<bool(AnimationPose&, const Skeleton&, const std::vector<size_t>&)>& modifier);

        // Update animation clock, evaluate transitions and blend poses
        KITE_API void Update(float dt, const Skeleton& skeleton);
        KITE_API void UpdateAndPrune(float dt, PoseEvalScratch& scratch, uint8_t currentLOD = 0);
        KITE_API void ExecuteActiveOps(PoseEvalScratch& scratch, uint32_t activeBoneCount = 0,
                              const BoneLODPlan* lodPlan = nullptr);
        KITE_API void SampleActiveCurvesOnly(PoseEvalScratch& scratch);

        KITE_API const AnimationPose& GetCurrentPose() const;
        KITE_API const std::vector<glm::mat4>& GetGlobalMatrices() const;
        KITE_API const std::vector<glm::mat4>& GetSkinningMatrices() const;
        KITE_API float GetCurveValue(const std::string& name, float defaultVal = 0.0f) const;
        KITE_API const std::vector<float>& GetCurveValues() const;
        KITE_API void CaptureSnapshot(AnimatorStateSnapshot& outSnapshot) const;
        KITE_API bool RestoreSnapshot(const AnimatorStateSnapshot& snapshot, bool inertializeSnap = false, float inertializeDuration = 0.2f);
        KITE_API AnimatorStateSnapshot CaptureDebugSnapshot() const;

    private:
        KITE_API bool CheckTransitions();
        KITE_API std::string ResolveParamId(const std::string& nameOrId) const;

    private:
        std::shared_ptr<const Skeleton> m_ResourceRig;
        std::shared_ptr<const CompiledControllerProgram> m_Program;
        AnimatorInstanceState m_InstanceState;
        AnimationId m_DefinitionId = GenerateAnimationId();
        std::shared_ptr<const AnimatorControllerDefinition> m_SourceDefinition;
        std::string m_Name;
        std::string m_InitialStateName;
        std::unordered_map<std::string, AnimationState> m_States;
        std::vector<AnimationTransition> m_Transitions;

        std::unordered_map<AnimationId, ParameterDefinition> m_DeclaredParameters;
        std::unordered_map<std::string, AnimationId> m_NameToIdMap;

        std::unordered_map<std::string, float> m_FloatParams;
        std::unordered_map<std::string, int32_t> m_IntParams;
        std::unordered_map<std::string, bool> m_BoolParams;
        std::unordered_map<std::string, bool> m_TriggerParams;

        std::string m_CurrentStateName;
        float m_CurrentStateTime = 0.0f;

        bool m_IsTransitioning = false;
        std::string m_TransitionTargetName;
        float m_TargetStateTime = 0.0f;
        float m_TransitionDuration = 0.2f;
        float m_TransitionElapsed = 0.0f;

        AnimationPose m_CurrentPose;
        std::vector<glm::mat4> m_GlobalMatrices;
        std::vector<glm::mat4> m_SkinningMatrices;
    };

}
