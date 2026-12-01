#pragma once
#include <Kite/Skeleton.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationPose.hpp>
#include <Kite/AnimationStateMachine.hpp>
#include <memory>
#include <vector>
#include <functional>
#include <cstdint>

namespace Kite {

    class Animator {
    public:
        Animator() = default;
        explicit Animator(std::shared_ptr<const Skeleton> skeleton);

        void SetSkeleton(std::shared_ptr<const Skeleton> skeleton);
        const std::shared_ptr<const Skeleton>& GetSkeleton() const { return m_Skeleton; }

        void SetStateMachine(std::shared_ptr<AnimationStateMachine> stateMachine);
        const std::shared_ptr<AnimationStateMachine>& GetStateMachine() const { return m_StateMachine; }
        std::shared_ptr<AnimationStateMachine>& GetStateMachine() { return m_StateMachine; }
        const std::shared_ptr<const CompiledControllerProgram>& GetCompiledProgram() const;
        uint32_t GetInstanceGeneration() const;

        // Convenience parameter setters passing through to state machine
        void SetFloat(const std::string& name, float value);
        float GetFloat(const std::string& name, float defaultVal = 0.0f) const;

        void SetInt(const std::string& name, int32_t value);
        int32_t GetInt(const std::string& name, int32_t defaultVal = 0) const;

        void SetBool(const std::string& name, bool value);
        bool GetBool(const std::string& name, bool defaultVal = false) const;

        void SetTrigger(const std::string& name);
        bool PeekTrigger(const std::string& name) const;
        bool CheckAndConsumeTrigger(const std::string& name);

        void DeclareParameter(const ParameterDefinition& param);
        const ParameterDefinition* GetParameterDeclaration(const std::string& nameOrId) const;
        bool RenameParameter(const std::string& oldName, const std::string& newName);

        const std::string& GetCurrentStateName() const;
        bool IsTransitioning() const;

        // Reset state machine to initial state
        void Reset();

        // Create independent runtime clone
        std::shared_ptr<Animator> Clone(std::string* diagnostic = nullptr) const;

        // One-shot action commands & committed fixed-tick events / root motion
        ActionCommandResult TriggerAction(const std::string& nameOrId);
        ActionCommandResult CancelAction(uint64_t handle);
        bool IsActionActive(uint64_t handle = 0) const;
        bool SampleStateAtTime(const std::string& stateName, float timeSeconds, AnimationPose& outPose) const;
        const std::vector<AnimationEventOccurrence>& GetCommittedEvents() const;
        void ClearCommittedEvents();
        bool DidEventsOverflow() const;
        RootMotionDelta ConsumeRootMotionDelta();
        const RootMotionDelta& GetLastRootMotionDelta() const;
        bool ApplyPostEvaluationModifier(const std::function<bool(AnimationPose&, const Skeleton&, const std::vector<size_t>&)>& modifier);

        // Update animation logic, evaluate state transitions and bone palettes
        void Update(float dt);
        void UpdateAndPrune(float dt, PoseEvalScratch& scratch, uint8_t currentLOD = 0);
        void ExecuteActiveOps(PoseEvalScratch& scratch, uint32_t activeBoneCount = 0,
                              const BoneLODPlan* lodPlan = nullptr);
        void SampleActiveCurvesOnly(PoseEvalScratch& scratch);

        const AnimationPose& GetCurrentPose() const;
        const std::vector<glm::mat4>& GetGlobalMatrices() const;
        const std::vector<glm::mat4>& GetSkinningMatrices() const;
        float GetCurveValue(const std::string& name, float defaultVal = 0.0f) const;
        const std::vector<float>& GetCurveValues() const;
        void CaptureSnapshot(AnimatorStateSnapshot& outSnapshot) const;
        bool RestoreSnapshot(const AnimatorStateSnapshot& snapshot, bool inertializeSnap = false, float inertializeDuration = 0.2f);
        AnimatorStateSnapshot CaptureDebugSnapshot() const;

    private:
        std::shared_ptr<const Skeleton> m_Skeleton;
        std::shared_ptr<AnimationStateMachine> m_StateMachine;

        AnimationPose m_FallbackPose;
        std::vector<glm::mat4> m_FallbackGlobalMatrices;
        std::vector<glm::mat4> m_FallbackSkinningMatrices;
    };

}
