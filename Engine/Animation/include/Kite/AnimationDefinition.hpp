#pragma once
#include <Kite/Export.hpp>

#include <Kite/Skeleton.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <glm/glm.hpp>
#include <string>
#include <string_view>
#include <vector>
#include <variant>
#include <unordered_map>
#include <memory>
#include <cstdint>
#include <optional>

namespace Kite {

    KITE_API AnimationId GenerateAnimationId();

    enum class AnimatorParameterType : uint32_t {
        Float = 0,
        Int = 1,
        Bool = 2,
        Trigger = 3
    };

    using ParameterDefault = std::variant<float, int32_t, bool>;

    struct ParameterDefinition {
        AnimationId Id;
        std::string Name;
        AnimatorParameterType Type = AnimatorParameterType::Float;
        ParameterDefault Default = 0.0f;
        float DampingSeconds = 0.0f;

        KITE_API bool Validate(std::vector<std::string>* outErrors = nullptr) const;
    };

    enum class ConditionOperator : uint32_t {
        AlwaysTrue = 0,
        Greater,
        Less,
        GreaterOrEqual,
        LessOrEqual,
        Equal,
        NotEqual,
        IsTrue,
        IsFalse,
        Triggered
    };

    struct ConditionDefinition {
        AnimationId Parameter;
        ConditionOperator Operator = ConditionOperator::AlwaysTrue;
        ParameterDefault Operand = 0.0f;

        bool Validate(const ParameterDefinition* paramDef = nullptr, std::vector<std::string>* outErrors = nullptr) const;
    };

    struct ConditionGroupDefinition {
        std::vector<ConditionDefinition> Conditions;

        bool Validate(const std::unordered_map<AnimationId, ParameterDefinition>& params,
                      std::vector<std::string>* outErrors = nullptr) const;
    };

    enum class TransitionBlendMode : uint32_t {
        Crossfade = 0,
        Inertialize = 1
    };

    struct TransitionDefinition {
        AnimationId Id;
        AnimationId FromState;
        AnimationId ToState;
        std::vector<ConditionDefinition> AllConditions;
        float CrossfadeSeconds = 0.2f;
        TransitionBlendMode BlendMode = TransitionBlendMode::Crossfade;
        bool HasExitTime = false;
        float ExitPhase = 1.0f;
        int32_t Priority = 0;
        bool IsAnyState = false;
        bool CanTransitionToSelf = false;
        bool AllowInterruption = false;
        std::vector<ConditionGroupDefinition> ConditionGroups;

        bool Validate(const std::unordered_map<AnimationId, struct StateDefinition>& states,
                      const std::unordered_map<AnimationId, ParameterDefinition>& params,
                      std::vector<std::string>* outErrors = nullptr) const;
    };

    enum class AnimationNodeType : uint32_t {
        Clip = 0,
        BlendSpace1D = 1,
        BlendSpace2D = 2,
        MotionMatching = 3
    };

    struct BlendClipDefinition {
        float Value = 0.0f;
        std::string ClipRef;
        AnimationId Id;
        glm::vec2 Position{ 0.0f, 0.0f };
    };

    struct StateDefinition {
        AnimationId Id;
        std::string Name;
        AnimationNodeType NodeType = AnimationNodeType::Clip;
        std::string MotionAssetRef;
        float SpeedMultiplier = 1.0f;
        bool Loop = true;
        std::string BlendParameterX;
        std::string BlendParameterY;
        glm::vec2 GraphPosition = glm::vec2(0.0f);
        std::vector<BlendClipDefinition> BlendPoints;

        KITE_API bool Validate(std::vector<std::string>* outErrors = nullptr) const;
    };

    struct AnimationRetargetProvenance {
        std::string SourceClipRef;
        AnimationId SourceClipId;
        std::string SourceSkeletonRef;
        std::string SourceRigSignature;
        std::string RetargetProfileRef;
        AnimationId RetargetProfileId;
        uint32_t BakeSampleRate = 30;
        uint32_t Revision = 1;
        std::string BakedSignature;
    };

    enum class RetargetTransformStrictness : uint32_t {
        StrictRotationOnly = 0,
        PreserveTargetOffsets = 1
    };

    enum class RetargetRootTranslationPolicy : uint32_t {
        InPlace = 0,
        TransferScaled = 1,
        TransferProportional = 2
    };

    enum class RetargetChainRole : uint32_t {
        None = 0,
        Root = 1,
        Spine = 2,
        Head = 3,
        ArmLeft = 4,
        ArmRight = 5,
        LegLeft = 6,
        LegRight = 7,
        Auxiliary = 8
    };

    struct RetargetJointMapping {
        AnimationId MappingId;
        std::string SourceBoneName;
        AnimationId SourceBoneId;
        std::string TargetBoneName;
        AnimationId TargetBoneId;
        RetargetChainRole ChainRole = RetargetChainRole::None;
        bool Required = true;
    };

    struct RetargetReferencePoseEntry {
        std::string BoneName;
        BoneTransform LocalTransform;
    };

    struct AnimationRetargetProfileDefinition {
        uint32_t SchemaVersion = 1;
        AnimationId Id;
        std::string Name = "RetargetProfile";
        std::string SourceSkeletonRef;
        std::string SourceRigSignature;
        std::string TargetSkeletonRef;
        std::string TargetRigSignature;
        std::string SourceRootBoneName;
        std::string TargetRootBoneName;
        glm::quat SourceToTargetBasisRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        RetargetTransformStrictness TransformStrictness = RetargetTransformStrictness::PreserveTargetOffsets;
        RetargetRootTranslationPolicy RootTranslationPolicy = RetargetRootTranslationPolicy::TransferProportional;
        float RootTranslationScale = 1.0f;
        bool UseExplicitReferencePoses = false;
        std::vector<RetargetReferencePoseEntry> SourceReferencePose;
        std::vector<RetargetReferencePoseEntry> TargetReferencePose;
        std::vector<RetargetJointMapping> JointMappings;
        uint32_t SampleRate = 30;
        bool AllowRuntimeRetarget = false;

        bool Validate(std::vector<std::string>* outErrors = nullptr) const;
    };

    struct AnimationClipDefinition {
        uint32_t SchemaVersion = 1;
        AnimationId Id;
        std::string Name;
        std::string SkeletonRef;
        std::string CompatibilitySignature;
        float Duration = 0.0f;
        float FrameRate = 30.0f;
        std::vector<AnimationChannel> Channels;
        std::vector<AnimationEventDefinition> Events;
        std::vector<SyncMarkerDefinition> SyncMarkers;
        RootMotionConfig RootMotion;
        std::vector<AnimationFloatCurve> Curves;
        std::optional<AnimationRetargetProvenance> RetargetProvenance;

        bool Validate(std::vector<std::string>* outErrors = nullptr) const;
    };

    struct SkeletonDefinition {
        uint32_t SchemaVersion = 1;
        AnimationId Id;
        std::string Name;
        std::string CompatibilitySignature;
        std::vector<Bone> Bones;

        KITE_API bool Validate(std::vector<std::string>* outErrors = nullptr) const;
        KITE_API static std::string ComputeSignature(const std::vector<Bone>& bones);
    };

    struct SkeletalMeshDefinition {
        uint32_t SchemaVersion = 1;
        AnimationId Id;
        std::string Name;
        std::string SkeletonRef;
        std::string GeometryRef;
        std::string SourceImportPath;
        std::vector<SkeletalMaterialSlot> MaterialSlots;

        bool Validate(std::vector<std::string>* outErrors = nullptr) const;
    };

    struct AvatarMaskWeight {
        std::string BoneName;
        float Weight = 1.0f;
    };

    struct AvatarMaskDefinition {
        AnimationId Id;
        std::string Name;
        bool DefaultIncluded = false;
        std::vector<AvatarMaskWeight> BoneWeights;

        KITE_API bool Validate(std::vector<std::string>* outErrors = nullptr) const;
    };

    enum class AnimationLayerMode : uint32_t {
        Override = 0,
        Additive = 1
    };

    struct AnimationLayerDefinition {
        AnimationId Id;
        std::string Name;
        AnimationLayerMode Mode = AnimationLayerMode::Override;
        float DefaultWeight = 1.0f;
        std::string WeightParameter;
        std::string MaskId;
        std::string ClipRef;
        std::string ReferencePoseClipRef;
        float SpeedMultiplier = 1.0f;
        bool Loop = true;
        bool EmitGameplayEvents = false;
        uint8_t MaxLOD = 255;

        bool Validate(const struct AnimatorControllerDefinition& owner,
                      std::vector<std::string>* outErrors = nullptr) const;
    };

    struct PoseGraphNodeDefinition {
        AnimationId Id;
        std::string Name;
        std::string NodeType;
        std::string TargetRef;
        glm::vec2 GraphPosition{ 0.0f };
        uint8_t MaxLOD = 255;
    };

    struct PoseGraphLinkDefinition {
        AnimationId Id;
        AnimationId FromNodeId;
        AnimationId ToNodeId;
        std::string InputPin;
    };

    struct OneShotActionDefinition {
        AnimationId Id;
        std::string Name;
        std::string ClipRef;
        std::string LayerId;
        std::string MaskId;
        int32_t Priority = 0;
        float FadeInSeconds = 0.1f;
        float FadeOutSeconds = 0.15f;
        float SpeedMultiplier = 1.0f;
        bool EmitGameplayEvents = true;
        TransitionBlendMode FadeMode = TransitionBlendMode::Crossfade;

        bool Validate(const struct AnimatorControllerDefinition& owner,
                      std::vector<std::string>* outErrors = nullptr) const;
    };

    struct AnimatorControllerDefinition {
        uint32_t SchemaVersion = 1;
        AnimationId Id;
        std::string Name;
        std::string SkeletonRef;
        std::string CompatibilitySignature;
        AnimationId EntryStateId;

        std::vector<ParameterDefinition> Parameters;
        std::vector<StateDefinition> States;
        std::vector<TransitionDefinition> Transitions;
        std::vector<AvatarMaskDefinition> Masks;
        std::vector<AnimationLayerDefinition> Layers;
        std::vector<OneShotActionDefinition> Actions;
        std::vector<PoseGraphNodeDefinition> PoseGraphNodes;
        std::vector<PoseGraphLinkDefinition> PoseGraphLinks;
        uint64_t LayoutRevision = 1;

        KITE_API const ParameterDefinition* FindParameter(const AnimationId& id) const;
        KITE_API const ParameterDefinition* FindParameterByName(const std::string& name) const;
        KITE_API const StateDefinition* FindState(const AnimationId& id) const;
        KITE_API const StateDefinition* FindStateByName(const std::string& name) const;
        KITE_API const AvatarMaskDefinition* FindMask(const AnimationId& id) const;
        KITE_API const AnimationLayerDefinition* FindLayer(const AnimationId& id) const;
        KITE_API const OneShotActionDefinition* FindAction(const std::string& idOrName) const;

        KITE_API uint64_t ComputeSemanticHash() const;
        KITE_API bool Validate(std::vector<std::string>* outErrors = nullptr) const;
    };


}

