#pragma once
#include <Kite/Export.hpp>

#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationPose.hpp>
#include <Kite/BlendSpace1D.hpp>
#include <Kite/BlendSpace2D.hpp>
#include <Kite/PoseSearchDatabase.hpp>
#include <Kite/RuntimeRetargetTable.hpp>
#include <Kite/Skeleton.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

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
        std::vector<int32_t> CurveToProgramCurve;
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

        std::shared_ptr<const PoseSearchDatabase> PoseDatabase;
        std::vector<int32_t> PoseDbClipToProgramClip;
        int32_t FallbackClipIndex = -1;
        float MotionMatchSearchInterval = 0.05f;
        float MotionMatchInertializeSeconds = 0.2f;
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
        TransitionBlendMode BlendMode = TransitionBlendMode::Crossfade;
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
        uint8_t MaxLOD = 255;
    };

    enum class CompiledPoseOpKind : uint8_t {
        SampleClip = 0,
        SampleBlendSpace1D = 1,
        SampleBlendSpace2D = 2,
        BlendTwoPoses = 3,
        BlendLayerOverride = 4,
        BlendLayerAdditive = 5,
        ApplyInertialization = 6,
        ApplyLocalBoneOverride = 7,
        OutputPose = 8,
        RuntimeRetarget = 9,
        MotionMatch = 10
    };

    enum CompiledPoseOpFlags : uint8_t {
        PoseOpFlag_None = 0,
        PoseOpFlag_BaseSource = 1 << 0,
        PoseOpFlag_BaseTarget = 1 << 1,
        PoseOpFlag_LayerContinuous = 1 << 2,
        PoseOpFlag_LayerAction = 1 << 3,
        PoseOpFlag_ComposeSlotAction = 1 << 4,
        PoseOpFlag_RootMotionComp = 1 << 5
    };

    struct CompiledPoseOp {
        CompiledPoseOpKind Kind = CompiledPoseOpKind::SampleClip;
        uint16_t DstReg = 0;
        uint16_t SrcRegA = 0xFFFFu;
        uint16_t SrcRegB = 0xFFFFu;
        int32_t DataIndex = -1;
        int32_t MaskIndex = -1;
        uint8_t MaxLOD = 255;
        uint8_t Flags = 0;
    };

    struct PoseRegister {
        AnimationPose Pose;
        std::vector<float> Curves;
    };

    struct PoseEvalScratch {
        std::vector<PoseRegister> Registers;
        std::array<AnimationPose, BlendSpace2D::MaxActiveSamples> BlendPoses;
        std::array<std::vector<float>, BlendSpace2D::MaxActiveSamples> BlendCurves;
        std::vector<glm::mat4> ScratchGlobals;
        std::vector<uint8_t> ActiveOps;
        RuntimeRetargetScratch RetargetScratch;
        uint32_t LastActiveOpCount = 0;
        uint32_t LastPrunedOpCount = 0;
        uint64_t TrackedMemoryBytes = 0;

        PoseEvalScratch() = default;
        KITE_API ~PoseEvalScratch();
        KITE_API PoseEvalScratch(const PoseEvalScratch& other);
        KITE_API PoseEvalScratch& operator=(const PoseEvalScratch& other);
        KITE_API PoseEvalScratch(PoseEvalScratch&& other) noexcept;
        KITE_API PoseEvalScratch& operator=(PoseEvalScratch&& other) noexcept;

        KITE_API uint64_t GetMemoryUsageBytes() const noexcept;
        KITE_API void EnsureCapacity(uint32_t regCount, uint32_t boneCount, uint32_t curveCount, size_t opCount);
    };

    struct AnimatorStateSnapshot {
        struct ActiveActionSnapshot {
            int32_t LayerSlot = -1;
            int32_t ActionIndex = -1;
            float Elapsed = 0.0f;
            float FadeOutElapsed = 0.0f;
            float BlendStartWeight = 0.0f;
            double ClipTime = 0.0;
            bool FadingOut = false;
            int32_t Priority = 0;
        };

        std::string CurrentStateName;
        std::string TargetStateName;
        float NormalizedPhase = 0.0f;
        float StateTimeSeconds = 0.0f;
        bool IsTransitioning = false;
        float TransitionProgress = 0.0f;
        TransitionBlendMode BlendMode = TransitionBlendMode::Crossfade;
        bool Inertializing = false;
        uint32_t ActiveOpCount = 0;
        uint32_t PrunedOpCount = 0;
        uint32_t RequiredPoseRegisters = 0;
        uint32_t Generation = 1;
        std::vector<std::pair<std::string, float>> ActiveCurves;
        std::vector<std::string> ActiveActions;

        uint64_t ProgramSemanticRevision = 0;
        int32_t CurrentStateIndex = -1;
        double CurrentPhase = 0.0;
        double CurrentTime = 0.0;
        int32_t TargetStateIndex = -1;
        double TargetPhase = 0.0;
        double TargetTime = 0.0;
        float TransitionDuration = 0.0f;
        float TransitionElapsed = 0.0f;
        int32_t ActiveTransitionPriority = -2147483647;
        std::vector<float> FloatValues;
        std::vector<float> SmoothedFloatValues;
        std::vector<int32_t> IntValues;
        std::vector<uint8_t> BoolValues;
        std::vector<double> LayerContinuousTimes;
        std::vector<ActiveActionSnapshot> ActiveActionStates;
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
        TransitionBlendMode FadeMode = TransitionBlendMode::Crossfade;
        float SpeedMultiplier = 1.0f;
        bool EmitGameplayEvents = true;
    };

    struct CompiledRuntimeRetargetNode {
        std::string Name;
        std::string TargetRef;
        std::shared_ptr<const RuntimeRetargetTable> Table;
        std::shared_ptr<const AnimationClip> SourceClip;
        std::vector<int> SourceBoneToChannel;
        bool Loop = true;
        float SpeedMultiplier = 1.0f;
        uint8_t MaxLOD = 255;
    };

    struct ControllerCompileExtras {
        std::unordered_map<std::string, std::shared_ptr<const RuntimeRetargetTable>> RuntimeRetargetTables;
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> RetargetSourceClips;
        std::unordered_map<std::string, std::shared_ptr<const PoseSearchDatabase>> PoseSearchDatabases;
    };

    /// Immutable compiled controller table shared across Scene actors, Preview and Runtime.
    class CompiledControllerProgram {
    public:
        static constexpr size_t MaxSupportedJoints = Skeleton::MaxSupportedJoints;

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

        std::vector<std::string> CurveNames;
        std::unordered_map<std::string, uint32_t> CurveLookup;

        std::vector<CompiledRuntimeRetargetNode> RuntimeRetargetNodes;

        std::vector<CompiledPoseOp> Ops;
        uint32_t RequiredPoseRegisters = 1;
        uint32_t VirtualRegisterCount = 1;
        size_t MaxClipChannels = 0;
        size_t MaxClipCurves = 0;

        KITE_API int32_t FindParameterIndex(const std::string& nameOrId) const;
        KITE_API int32_t FindStateIndex(const std::string& nameOrId) const;
        KITE_API int32_t FindActionIndex(const std::string& nameOrId) const;
        KITE_API int32_t FindCurveIndex(const std::string& name) const;

        /// Compile an immutable program from validated controller definition and resolved clips.
        KITE_API static std::shared_ptr<const CompiledControllerProgram> Compile(
            const AnimatorControllerDefinition& definition,
            std::shared_ptr<const Skeleton> rig,
            const std::unordered_map<std::string, std::shared_ptr<const AnimationClip>>& resolvedClips,
            std::string* diagnostic = nullptr,
            const ControllerCompileExtras* extras = nullptr);
    };

    using CompiledPoseProgram = CompiledControllerProgram;

    /// Lightweight per-actor runtime state referencing an immutable CompiledControllerProgram.
    /// Pre-allocates all pose/matrix/event scratch buffers on Initialize() for zero steady-state heap allocations.
    class AnimatorInstanceState {
    public:
        static constexpr size_t MaxQueuedEventsPerTick = 64;

        KITE_API void Initialize(std::shared_ptr<const CompiledControllerProgram> program);
        KITE_API void Reset(bool bumpGeneration = false);

        /// Clone lightweight instance state while sharing the immutable compiled program (clears transient triggers/queues).
        KITE_API AnimatorInstanceState CloneLightweight() const;

        const std::shared_ptr<const CompiledControllerProgram>& GetProgram() const { return m_Program; }
        bool IsInitialized() const { return m_Program != nullptr; }
        uint32_t GetGeneration() const { return m_Generation; }

        // Typed Parameter Access
        KITE_API void SetFloat(const std::string& nameOrId, float value);
        KITE_API float GetFloat(const std::string& nameOrId, float defaultVal = 0.0f) const;
        KITE_API float GetSmoothedFloat(int32_t paramIndex, float defaultVal = 0.0f) const;
        KITE_API void SetInt(const std::string& nameOrId, int32_t value);
        KITE_API int32_t GetInt(const std::string& nameOrId, int32_t defaultVal = 0) const;
        KITE_API void SetBool(const std::string& nameOrId, bool value);
        KITE_API bool GetBool(const std::string& nameOrId, bool defaultVal = false) const;
        KITE_API void SetTrigger(const std::string& nameOrId);
        KITE_API bool PeekTrigger(const std::string& nameOrId) const;
        KITE_API bool CheckAndConsumeTrigger(const std::string& nameOrId);

        // State Queries / Manual Controls
        KITE_API const std::string& GetCurrentStateName() const;
        float GetCurrentStateTime() const { return static_cast<float>(m_CurrentTime); }
        double GetCurrentNormalizedPhase() const { return m_CurrentPhase; }
        bool IsTransitioning() const { return m_IsTransitioning; }
        KITE_API float GetTransitionProgress() const;
        KITE_API bool SetCurrentState(const std::string& stateName, float transitionDuration = 0.0f);

        // One-shot Action Command Boundary (M17-05.5)
        KITE_API ActionCommandResult TriggerAction(const std::string& nameOrId);
        KITE_API ActionCommandResult CancelAction(uint64_t handle);
        KITE_API bool IsActionActive(uint64_t handle = 0) const;

        /// Pure side-effect-free pose evaluation at the current cursors (does NOT step time or emit events).
        KITE_API void EvaluateCurrentPose();

        /// 2-Pass Bytecode VM execution for worker-thread evaluation using caller-owned scratch.
        KITE_API void UpdateAndPrune(float fixedDt, PoseEvalScratch& scratch, uint8_t currentLOD = 0);
        KITE_API void ExecuteActiveOps(PoseEvalScratch& scratch, uint32_t activeBoneCount = 0,
                              const BoneLODPlan* lodPlan = nullptr);
        /// Evaluate active curve channels without sampling bone keyframes or running FK (for URO-skipped ticks).
        KITE_API void SampleActiveCurvesOnly(PoseEvalScratch& scratch);

        /// Pure time-scrub sample for a specified state & time (does NOT mutate clocks, triggers or event queues).
        KITE_API bool SampleStateAtTime(const std::string& stateName, float timeSeconds, AnimationPose& outPose) const;

        /// Advance simulation by fixedDt, evaluate transitions/events/layers/actions, and commit pose/matrices.
        KITE_API void StepFixed(float fixedDt);

        /// Applies a bounded post-evaluation local-pose modifier (e.g. Two-Bone Foot IK) and recomputes global + skinning matrices.
        KITE_API bool ApplyPostEvaluationModifier(const std::function<bool(AnimationPose&, const Skeleton&, const std::vector<size_t>&)>& modifier);

        KITE_API void SetRuntimeRetargetSourcePose(uint32_t nodeIndex, const AnimationPose& sourcePose);
        KITE_API void ClearRuntimeRetargetSourcePose(uint32_t nodeIndex);

        KITE_API void SetMotionMatchQuery(const PoseSearchQuery& query);
        const PoseSearchQuery& GetMotionMatchQuery() const noexcept { return m_MotionMatchQuery; }
        const PoseSearchResult& GetLastMotionMatchResult() const noexcept { return m_LastMotionMatchResult; }
        uint32_t GetMotionMatchJumpCount() const noexcept { return m_MotionMatchJumpCount; }
        uint32_t GetMotionMatchSearchCount() const noexcept { return m_MotionMatchSearchCount; }
        int32_t GetMotionMatchActiveClipIndex() const noexcept { return m_MotionMatchActiveDbClip; }
        float GetMotionMatchActiveTime() const noexcept { return static_cast<float>(m_MotionMatchActiveTime); }

        const AnimationPose& GetCurrentPose() const { return m_FinalLocalPose; }
        const std::vector<glm::mat4>& GetGlobalMatrices() const { return m_GlobalMatrices; }
        const std::vector<glm::mat4>& GetSkinningMatrices() const { return m_SkinningMatrices; }
        KITE_API float GetCurveValue(const std::string& name, float defaultVal = 0.0f) const;
        const std::vector<float>& GetCurveValues() const { return m_FinalCurves; }
        KITE_API void CaptureSnapshot(AnimatorStateSnapshot& outSnapshot) const;
        KITE_API bool RestoreSnapshot(const AnimatorStateSnapshot& snapshot, bool inertializeSnap = false, float inertializeDuration = 0.2f);
        KITE_API AnimatorStateSnapshot CaptureDebugSnapshot() const;
        const std::vector<AnimationEventOccurrence>& GetCommittedEvents() const { return m_CommittedEvents; }
        void ClearCommittedEvents() { m_CommittedEvents.clear(); m_EventsOverflowed = false; }
        bool DidEventsOverflow() const { return m_EventsOverflowed; }
        const RootMotionDelta& GetLastRootMotionDelta() const { return m_RootMotionDelta; }
        KITE_API RootMotionDelta ConsumeRootMotionDelta();
        bool HadAdditiveScaleClampWarning() const { return m_AdditiveScaleClampWarning; }
        uint32_t GetLastActiveOpCount() const noexcept { return m_LastActiveOpCount; }
        uint32_t GetLastPrunedOpCount() const noexcept { return m_LastPrunedOpCount; }
        int32_t GetCurrentStateIndex() const noexcept { return m_CurrentStateIndex; }
        int32_t GetTargetStateIndex() const noexcept { return m_TargetStateIndex; }
        bool IsInertializing() const noexcept { return m_Inertializer.Active; }
        float GetInertializeProgress() const noexcept {
            return (m_Inertializer.Active && m_Inertializer.Duration > 1e-6f)
                ? std::clamp(m_Inertializer.Elapsed / m_Inertializer.Duration, 0.0f, 1.0f)
                : 0.0f;
        }

        // Direct numeric snapshots for serializer/inspection backward compat
        const std::vector<float>& GetFloatStorage() const { return m_FloatValues; }
        const std::vector<int32_t>& GetIntStorage() const { return m_IntValues; }
        const std::vector<uint8_t>& GetBoolStorage() const { return m_BoolValues; }

    private:
        struct InertializerState {
            bool Active = false;
            float Elapsed = 0.0f;
            float Duration = 0.2f;
            std::vector<glm::vec3> TransX0;
            std::vector<glm::vec3> TransV0;
            std::vector<glm::vec3> RotX0;
            std::vector<glm::vec3> RotV0;
            std::vector<glm::vec3> ScaleX0;
            std::vector<glm::vec3> ScaleV0;
            std::vector<float> CurveX0;
            std::vector<float> CurveV0;
        };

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
            InertializerState ActionInertializer;
        };

        struct LayerRuntimeState {
            double ContinuousTime = 0.0;
            uint64_t ContinuousPlaybackId = 0;
            bool ContinuousEmitZeroPending = true;
            std::vector<ChannelKeyCursor> ContinuousChannelCursors;
            std::vector<CurveKeyCursor> ContinuousCurveCursors;
            ActiveOneShotSlot Action;
            std::vector<ChannelKeyCursor> ActionChannelCursors;
            std::vector<CurveKeyCursor> ActionCurveCursors;
        };

        struct StateCursorBank {
            std::array<std::vector<ChannelKeyCursor>, BlendSpace2D::MaxActiveSamples> ChannelCursors;
            std::array<std::vector<CurveKeyCursor>, BlendSpace2D::MaxActiveSamples> CurveCursors;
        };

        KITE_API float GetStateEffectiveDuration(int32_t stateIndex, bool useSmoothed = true) const;
        KITE_API int32_t GetStateDominantClipIndex(int32_t stateIndex, bool useSmoothed = true) const;
        KITE_API bool EvaluateCondition(const CompiledCondition& cond) const;
        KITE_API bool EvaluateTransition(int32_t transitionIndex, int32_t& outWinningGroup) const;
        KITE_API bool CheckAndStartTransition(bool allowInterruption, PoseEvalScratch& scratch);
        KITE_API float FindNextExitGateDt(float maxDt) const;

        KITE_API void SampleStatePoseAndCurves(int32_t stateIndex, double normalizedPhase, double elapsedTime,
                                      StateCursorBank* cursors, PoseEvalScratch& scratch,
                                      AnimationPose* outPose, float* outCurves,
                                      const BoneLODPlan* lodPlan = nullptr) const;
        KITE_API void SampleClipAndCurves(int32_t clipIndex, float timeSeconds, bool loop,
                                 ChannelKeyCursor* channelCursors, CurveKeyCursor* curveCursors,
                                 AnimationPose* outPose, float* outCurves,
                                 const BoneLODPlan* lodPlan = nullptr) const;
        KITE_API void BuildActiveOpMask(PoseEvalScratch& scratch, uint8_t currentLOD) const;
        KITE_API void ComputeLayerSlotWeights(size_t slotIdx, uint8_t currentLOD,
                                     float& outContWeight, float& outActionWeight,
                                     int32_t& outMaskIndex) const;
        KITE_API void ApplyInertializerToRegister(PoseRegister& reg, bool curvesOnly = false,
                                         const BoneLODPlan* lodPlan = nullptr) const;
        KITE_API void ExecuteActiveOpsInternal(PoseEvalScratch& scratch, uint32_t activeBoneCount,
                                      bool curvesOnly, const BoneLODPlan* lodPlan = nullptr);
        KITE_API void CaptureInertializationOnTransition(const AnimationPose& srcPose, const float* srcCurves,
                                                const AnimationPose& prevSrcPose, const float* prevSrcCurves,
                                                float srcDt, int32_t targetStateIndex, float blendDuration,
                                                PoseEvalScratch& scratch);
        KITE_API void CaptureInertializationForClipJump(const AnimationPose& srcPose, const float* srcCurves,
                                                        const AnimationPose& prevSrcPose, const float* prevSrcCurves,
                                                        float srcDt, int32_t targetClipIndex, float targetTimeSeconds,
                                                        bool loop, float blendDuration, PoseEvalScratch& scratch);
        void StepMotionMatchingAndRetarget(float fixedDt, PoseEvalScratch& scratch);
        void ExecuteRuntimeRetargetOp(const CompiledPoseOp& op, PoseEvalScratch& scratch);
        KITE_API void EmitClipEventsForSpan(int32_t clipIndex, double startTime, double advanceTime, bool loop,
                                   bool includeZeroBoundary, uint64_t playbackId, uint32_t layerIndex,
                                   float traversalOffset, bool fromAction);
        KITE_API void AccumulateRootMotion(int32_t clipIndex, double startTime, double advanceTime, bool loop, float weight);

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
        StateCursorBank m_BaseSourceCursors;

        bool m_IsTransitioning = false;
        int32_t m_TargetStateIndex = -1;
        double m_TargetPhase = 0.0;
        double m_TargetTime = 0.0;
        uint64_t m_TargetPlaybackId = 2;
        bool m_TargetEmitZeroPending = false;
        StateCursorBank m_BaseTargetCursors;
        float m_TransitionDuration = 0.0f;
        float m_TransitionElapsed = 0.0f;
        int32_t m_ActiveTransitionPriority = -2147483647;
        bool m_InterruptedFadeActive = false;

        std::vector<LayerRuntimeState> m_LayerStates;
        InertializerState m_Inertializer;

        // Persistent runtime pose outputs & previous-tick buffer for inertialization velocity calculation.
        AnimationPose m_InterruptedBasePose;
        std::vector<float> m_InterruptedBaseCurves;
        AnimationPose m_FinalLocalPose;
        std::vector<float> m_FinalCurves;
        AnimationPose m_PrevEvaluatedPose;
        std::vector<float> m_PrevEvaluatedCurves;
        float m_LastEvalDt = 0.0f;
        std::vector<glm::mat4> m_GlobalMatrices;
        std::vector<glm::mat4> m_SkinningMatrices;

        struct RuntimeRetargetNodeState {
            double ClipTime = 0.0;
            std::vector<ChannelKeyCursor> SourceCursors;
            bool HasExternalSourcePose = false;
            AnimationPose ExternalSourcePose;
        };
        std::vector<RuntimeRetargetNodeState> m_RuntimeRetargetStates;

        PoseSearchQuery m_MotionMatchQuery{};
        bool m_HasMotionMatchQuery = false;
        int32_t m_MotionMatchActiveDbClip = -1;
        double m_MotionMatchActiveTime = 0.0;
        float m_MotionMatchSearchAccum = 0.0f;
        PoseSearchResult m_LastMotionMatchResult{};
        uint32_t m_MotionMatchJumpCount = 0;
        uint32_t m_MotionMatchSearchCount = 0;

        uint32_t m_LastActiveOpCount = 0;
        uint32_t m_LastPrunedOpCount = 0;

        std::vector<AnimationEventOccurrence> m_CommittedEvents;
        bool m_EventsOverflowed = false;
        RootMotionDelta m_RootMotionDelta;
        bool m_AdditiveScaleClampWarning = false;
    };

}
