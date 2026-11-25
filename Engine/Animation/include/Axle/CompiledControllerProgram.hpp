#pragma once

#include <Axle/AnimationClip.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationPose.hpp>
#include <Axle/BlendSpace1D.hpp>
#include <Axle/BlendSpace2D.hpp>
#include <Axle/Skeleton.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Axle {

    struct AnimationEventOccurrence {
        AnimationId EventId;
        std::string EventName;
        std::string StringParam;
        float FloatParam = 0.0f;
        int32_t IntParam = 0;
        float TraversalOffset = 0.0f;
        uint32_t LayerIndex = 0;
        uint32_t LoopIndex = 0;
        uint64_t PlaybackId = 0;
        uint32_t InstanceGeneration = 1;
        bool FromAction = false;
    };

    struct RootMotionDelta {
        glm::vec3 LocalTranslation{ 0.0f };
        float YawRadians = 0.0f;
        bool HasMotion = false;
    };

    enum class ActionCommandStatus : uint32_t {
        Accepted = 0,
        RejectedNotFound = 1,
        RejectedLowerOrEqualPriority = 2,
        RejectedInvalidState = 3,
        Cancelled = 4,
        Interrupted = 5,
        Completed = 6
    };

    struct ActionCommandResult {
        ActionCommandStatus Status = ActionCommandStatus::RejectedInvalidState;
        uint64_t PlaybackHandle = 0;
        uint32_t InstanceGeneration = 0;
        int32_t LayerSlot = -1;
        std::string Diagnostic;
    };

    struct CompiledClipEntry {
        std::string Reference;
        std::shared_ptr<const AnimationClip> Clip;
        std::vector<int> BoneToChannel;
        std::vector<size_t> SortedEventIndices;
        int LocomotionBoneIndex = -1;
        BoneTransform LocomotionBindTransform;
    };

    struct CompiledParameter {
        AnimationId Id;
        std::string Name;
        AnimatorParameterType Type = AnimatorParameterType::Float;
        ParameterDefault Default = 0.0f;
        float DampingSeconds = 0.0f;
        uint32_t TypedSlotIndex = 0;
    };

    struct CompiledState {
        AnimationId Id;
        std::string Name;
        AnimationNodeType NodeType = AnimationNodeType::Clip;
        std::string MotionAssetRef;
        float SpeedMultiplier = 1.0f;
        bool Loop = true;
        int32_t BlendParamXIndex = -1;
        int32_t BlendParamYIndex = -1;
        glm::vec2 GraphPosition{ 0.0f };
        int32_t ClipIndex = -1;
        std::shared_ptr<const BlendSpace1D> Blend1D;
        std::shared_ptr<const BlendSpace2D> Blend2D;
        std::vector<int32_t> PointClipIndices;
        std::vector<const std::vector<int>*> PointChannelMaps;
    };

    struct CompiledCondition {
        int32_t ParameterIndex = -1;
        AnimatorParameterType ParameterType = AnimatorParameterType::Float;
        ConditionOperator Operator = ConditionOperator::AlwaysTrue;
        ParameterDefault Operand = 0.0f;
    };

    struct CompiledTransition {
        AnimationId Id;
        int32_t FromStateIndex = -1; // -1 when IsAnyState == true
        int32_t ToStateIndex = -1;
        bool IsAnyState = false;
        bool CanTransitionToSelf = false;
        bool AllowInterruption = false;
        float CrossfadeSeconds = 0.2f;
        bool HasExitTime = false;
        float ExitPhase = 1.0f;
        int32_t Priority = 0;
        std::vector<std::vector<CompiledCondition>> ConditionGroups;
    };

    struct CompiledAvatarMask {
        AnimationId Id;
        std::string Name;
        std::vector<float> JointWeights; // Size == Rig->GetBoneCount()
    };

    struct CompiledLayer {
        AnimationId Id;
        std::string Name;
        AnimationLayerMode Mode = AnimationLayerMode::Override;
        float DefaultWeight = 1.0f;
        int32_t WeightParamIndex = -1;
        int32_t MaskIndex = -1;
        int32_t ClipIndex = -1;
        int32_t ReferencePoseClipIndex = -1;
        AnimationPose ReferencePose;
        float SpeedMultiplier = 1.0f;
        bool Loop = true;
        bool EmitGameplayEvents = false;
    };

    struct CompiledAction {
        AnimationId Id;
        std::string Name;
        int32_t ClipIndex = -1;
        int32_t LayerSlot = 0; // 0..Layers.size()-1, or Layers.size() if implicit top slot
        int32_t MaskIndex = -1;
        int32_t Priority = 0;
        float FadeInSeconds = 0.1f;
        float FadeOutSeconds = 0.15f;
        float SpeedMultiplier = 1.0f;
        bool EmitGameplayEvents = true;
    };

    /// Immutable compiled controller table shared across Scene actors, Preview and Runtime.
    class CompiledControllerProgram {
    public:
        static constexpr size_t MaxSupportedJoints = 128;

        AnimationId Id;
        std::string Name;
        uint64_t SemanticRevision = 0;
        std::string RigSignature;
        std::shared_ptr<const Skeleton> Rig;
        std::shared_ptr<const AnimatorControllerDefinition> SourceDefinition;

        std::vector<size_t> EvalOrder;
        std::vector<BoneTransform> BindPoseTransforms;
        std::vector<CompiledClipEntry> Clips;
        std::vector<CompiledParameter> Parameters;
        std::unordered_map<std::string, uint32_t> ParameterLookup;
        uint32_t FloatCount = 0;
        uint32_t IntCount = 0;
        uint32_t BoolCount = 0;
        uint32_t TriggerCount = 0;

        std::vector<CompiledState> States;
        std::unordered_map<std::string, uint32_t> StateLookup;
        int32_t EntryStateIndex = -1;

        std::vector<CompiledTransition> Transitions;
        std::vector<size_t> SortedTransitionOrder; // Descending priority, preserving authored order

        std::vector<CompiledAvatarMask> Masks;
        std::unordered_map<std::string, uint32_t> MaskLookup;

        std::vector<CompiledLayer> Layers;
        std::unordered_map<std::string, uint32_t> LayerLookup;
        bool HasImplicitActionSlot = false;

        std::vector<CompiledAction> Actions;
        std::unordered_map<std::string, uint32_t> ActionLookup;

        int32_t FindParameterIndex(const std::string& nameOrId) const;
        int32_t FindStateIndex(const std::string& nameOrId) const;
        int32_t FindActionIndex(const std::string& nameOrId) const;

        /// Compile an immutable program from validated controller definition and resolved clips.
        static std::shared_ptr<const CompiledControllerProgram> Compile(
            const AnimatorControllerDefinition& definition,
            std::shared_ptr<const Skeleton> rig,
            const std::unordered_map<std::string, std::shared_ptr<const AnimationClip>>& resolvedClips,
            std::string* diagnostic = nullptr);
    };

    /// Lightweight per-actor runtime state referencing an immutable CompiledControllerProgram.
    /// Pre-allocates all pose/matrix/event scratch buffers on Initialize() for zero steady-state heap allocations.
    class AnimatorInstanceState {
    public:
        static constexpr size_t MaxQueuedEventsPerTick = 64;

        void Initialize(std::shared_ptr<const CompiledControllerProgram> program);
        void Reset(bool bumpGeneration = false);

        /// Clone lightweight instance state while sharing the immutable compiled program (clears transient triggers/queues).
        AnimatorInstanceState CloneLightweight() const;

        const std::shared_ptr<const CompiledControllerProgram>& GetProgram() const { return m_Program; }
        bool IsInitialized() const { return m_Program != nullptr; }
        uint32_t GetGeneration() const { return m_Generation; }

        // Typed Parameter Access
        void SetFloat(const std::string& nameOrId, float value);
        float GetFloat(const std::string& nameOrId, float defaultVal = 0.0f) const;
        float GetSmoothedFloat(int32_t paramIndex, float defaultVal = 0.0f) const;
        void SetInt(const std::string& nameOrId, int32_t value);
        int32_t GetInt(const std::string& nameOrId, int32_t defaultVal = 0) const;
        void SetBool(const std::string& nameOrId, bool value);
        bool GetBool(const std::string& nameOrId, bool defaultVal = false) const;
        void SetTrigger(const std::string& nameOrId);
        bool PeekTrigger(const std::string& nameOrId) const;
        bool CheckAndConsumeTrigger(const std::string& nameOrId);

        // State Queries / Manual Controls
        const std::string& GetCurrentStateName() const;
        float GetCurrentStateTime() const { return static_cast<float>(m_CurrentTime); }
        double GetCurrentNormalizedPhase() const { return m_CurrentPhase; }
        bool IsTransitioning() const { return m_IsTransitioning; }
        float GetTransitionProgress() const;
        bool SetCurrentState(const std::string& stateName, float transitionDuration = 0.0f);

        // One-shot Action Command Boundary (M17-05.5)
        ActionCommandResult TriggerAction(const std::string& nameOrId);
        ActionCommandResult CancelAction(uint64_t handle);
        bool IsActionActive(uint64_t handle = 0) const;

        /// Pure side-effect-free pose evaluation at the current cursors (does NOT step time or emit events).
        void EvaluateCurrentPose();

        /// Pure time-scrub sample for a specified state & time (does NOT mutate clocks, triggers or event queues).
        bool SampleStateAtTime(const std::string& stateName, float timeSeconds, AnimationPose& outPose) const;

        /// Advance simulation by fixedDt, evaluate transitions/events/layers/actions, and commit pose/matrices.
        void StepFixed(float fixedDt);

        /// Applies a bounded post-evaluation local-pose modifier (e.g. Two-Bone Foot IK) and recomputes global + skinning matrices.
        bool ApplyPostEvaluationModifier(const std::function<bool(AnimationPose&, const Skeleton&, const std::vector<size_t>&)>& modifier);

        const AnimationPose& GetCurrentPose() const { return m_FinalLocalPose; }
        const std::vector<glm::mat4>& GetGlobalMatrices() const { return m_GlobalMatrices; }
        const std::vector<glm::mat4>& GetSkinningMatrices() const { return m_SkinningMatrices; }
        const std::vector<AnimationEventOccurrence>& GetCommittedEvents() const { return m_CommittedEvents; }
        void ClearCommittedEvents() { m_CommittedEvents.clear(); m_EventsOverflowed = false; }
        bool DidEventsOverflow() const { return m_EventsOverflowed; }
        const RootMotionDelta& GetLastRootMotionDelta() const { return m_RootMotionDelta; }
        RootMotionDelta ConsumeRootMotionDelta();
        bool HadAdditiveScaleClampWarning() const { return m_AdditiveScaleClampWarning; }

        // Direct numeric snapshots for serializer/inspection backward compat
        const std::vector<float>& GetFloatStorage() const { return m_FloatValues; }
        const std::vector<int32_t>& GetIntStorage() const { return m_IntValues; }
        const std::vector<uint8_t>& GetBoolStorage() const { return m_BoolValues; }

    private:
        struct ActiveOneShotSlot {
            bool Active = false;
            bool FadingOut = false;
            int32_t ActionIndex = -1;
            uint64_t Handle = 0;
            uint32_t Generation = 0;
            int32_t Priority = 0;
            float Elapsed = 0.0f;
            float FadeOutElapsed = 0.0f;
            float BlendStartWeight = 0.0f;
            double ClipTime = 0.0;
            uint64_t PlaybackId = 0;
            bool EmitZeroPending = false;
            bool HasInterruptedPose = false;
            float InterruptedFadeElapsed = 0.0f;
            float InterruptedFadeDuration = 0.0f;
            AnimationPose InterruptedPose;
        };

        struct LayerRuntimeState {
            double ContinuousTime = 0.0;
            uint64_t ContinuousPlaybackId = 0;
            bool ContinuousEmitZeroPending = true;
            ActiveOneShotSlot Action;
        };

        float GetStateEffectiveDuration(int32_t stateIndex, bool useSmoothed = true) const;
        int32_t GetStateDominantClipIndex(int32_t stateIndex, bool useSmoothed = true) const;
        bool EvaluateCondition(const CompiledCondition& cond) const;
        bool EvaluateTransition(int32_t transitionIndex, int32_t& outWinningGroup) const;
        bool CheckAndStartTransition(bool allowInterruption);
        float FindNextExitGateDt(float maxDt) const;

        void SampleStatePoseZeroAlloc(int32_t stateIndex, double normalizedPhase, double elapsedTime, AnimationPose& outPose) const;
        void ComposeBaseAndLayersZeroAlloc();
        void EmitClipEventsForSpan(int32_t clipIndex, double startTime, double advanceTime, bool loop,
                                   bool includeZeroBoundary, uint64_t playbackId, uint32_t layerIndex,
                                   float traversalOffset, bool fromAction);
        void AccumulateRootMotion(int32_t clipIndex, double startTime, double advanceTime, bool loop, float weight);

        std::shared_ptr<const CompiledControllerProgram> m_Program;
        uint32_t m_Generation = 1;
        uint64_t m_NextPlaybackId = 1;

        std::vector<float> m_FloatValues;
        std::vector<float> m_SmoothedFloatValues;
        std::vector<int32_t> m_IntValues;
        std::vector<uint8_t> m_BoolValues;
        std::vector<uint8_t> m_TriggerFlags;

        int32_t m_CurrentStateIndex = -1;
        double m_CurrentPhase = 0.0;
        double m_CurrentTime = 0.0;
        uint64_t m_BasePlaybackId = 1;
        bool m_BaseEmitZeroPending = true;

        bool m_IsTransitioning = false;
        int32_t m_TargetStateIndex = -1;
        double m_TargetPhase = 0.0;
        double m_TargetTime = 0.0;
        uint64_t m_TargetPlaybackId = 2;
        bool m_TargetEmitZeroPending = false;
        float m_TransitionDuration = 0.0f;
        float m_TransitionElapsed = 0.0f;
        int32_t m_ActiveTransitionPriority = -2147483647;
        bool m_InterruptedFadeActive = false;

        std::vector<LayerRuntimeState> m_LayerStates;

        // Pre-allocated scratch buffers (never heap allocated after Initialize()).
        AnimationPose m_FinalLocalPose;
        AnimationPose m_ScratchSourcePose;
        AnimationPose m_ScratchTargetPose;
        AnimationPose m_ScratchInterruptedBasePose;
        AnimationPose m_ScratchLayerPose;
        AnimationPose m_ScratchActionPose;
        std::array<AnimationPose, BlendSpace2D::MaxActiveSamples> m_ScratchBlendPoses;
        std::vector<glm::mat4> m_ScratchGlobalTemp;
        std::vector<glm::mat4> m_GlobalMatrices;
        std::vector<glm::mat4> m_SkinningMatrices;

        std::vector<AnimationEventOccurrence> m_CommittedEvents;
        bool m_EventsOverflowed = false;
        RootMotionDelta m_RootMotionDelta;
        bool m_AdditiveScaleClampWarning = false;
    };

    /// Flyweight cache for compiled controller programs keyed by (assetKey, semanticRevision, rigSignature).
    class AnimationProgramCache {
    public:
        static AnimationProgramCache& Get();

        std::shared_ptr<const CompiledControllerProgram> Find(const std::string& assetKey,
                                                              uint64_t semanticRevision,
                                                              const std::string& rigSignature) const;

        void Store(const std::string& assetKey,
                   uint64_t semanticRevision,
                   const std::string& rigSignature,
                   const std::shared_ptr<const CompiledControllerProgram>& program);

        void Clear();
        size_t GetCachedCount() const;
    };

}
