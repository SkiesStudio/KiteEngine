#pragma once

#include <Kite/AnimationDefinition.hpp>
#include <string>
#include <vector>
#include <cstdint>
#include <filesystem>
#include <system_error>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Kite {

    enum class AnimationChannelType : uint32_t {
        Translation = 0,
        Rotation = 1,
        Scale = 2
    };

    enum class ClipSelectionKind : uint32_t {
        None = 0,
        Channel = 1,
        Event = 2
    };

    struct AnimationClipSelection {
        ClipSelectionKind Kind = ClipSelectionKind::None;
        std::string BoneName;
        AnimationChannelType ChannelType = AnimationChannelType::Translation;
        AnimationId EventId;

        bool operator==(const AnimationClipSelection& other) const = default;
    };

    enum class ControllerSelectionKind : uint32_t {
        None = 0,
        State = 1,
        Transition = 2,
        Parameter = 3
    };

    struct AnimatorControllerSelection {
        ControllerSelectionKind Kind = ControllerSelectionKind::None;
        AnimationId SelectedId;

        bool operator==(const AnimatorControllerSelection& other) const = default;
    };

    enum class DocumentPendingAction : uint32_t {
        None = 0,
        New = 1,
        Open = 2,
        Close = 3,
        Reload = 4
    };

    enum class LifecycleResult : uint32_t {
        Executed = 0,
        PendingConfirmation = 1,
        StaleResponseRejected = 2,
        SaveFailed = 3,
        LoadFailed = 4,
        ValidationFailed = 5,
        NoPendingAction = 6,
        Cancelled = 7,
        AlreadyInTransaction = 8,
        HistoryRejectedOversized = 9
    };

    struct AnimationDocumentStats {
        size_t UndoCount = 0;
        size_t RedoCount = 0;
        size_t HistoryMemoryBytes = 0;
        uint64_t CurrentRevision = 0;
        uint64_t SavedRevision = 0;
        bool IsDirty = false;
        DocumentPendingAction PendingAction = DocumentPendingAction::None;
    };

    // --- Lossless Value Comparison Helpers ---
    inline bool AreEqual(const glm::vec2& a, const glm::vec2& b) {
        return a.x == b.x && a.y == b.y;
    }

    inline bool AreEqual(const glm::vec3& a, const glm::vec3& b) {
        return a.x == b.x && a.y == b.y && a.z == b.z;
    }

    inline bool AreEqual(const glm::vec4& a, const glm::vec4& b) {
        return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
    }

    inline bool AreEqual(const glm::quat& a, const glm::quat& b) {
        return a.w == b.w && a.x == b.x && a.y == b.y && a.z == b.z;
    }

    inline bool AreEqual(const glm::mat4& a, const glm::mat4& b) {
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                if (a[c][r] != b[c][r]) return false;
            }
        }
        return true;
    }

    inline bool operator==(const Keyframe<glm::vec3>& a, const Keyframe<glm::vec3>& b) {
        return a.TimeStamp == b.TimeStamp &&
               AreEqual(a.Value, b.Value) &&
               AreEqual(a.InTangent, b.InTangent) &&
               AreEqual(a.OutTangent, b.OutTangent);
    }

    inline bool operator==(const Keyframe<glm::quat>& a, const Keyframe<glm::quat>& b) {
        return a.TimeStamp == b.TimeStamp &&
               AreEqual(a.Value, b.Value) &&
               AreEqual(a.InTangent, b.InTangent) &&
               AreEqual(a.OutTangent, b.OutTangent);
    }

    inline bool operator==(const AnimationChannel& a, const AnimationChannel& b) {
        return a.BoneName == b.BoneName &&
               a.PositionsInterpolation == b.PositionsInterpolation &&
               a.RotationsInterpolation == b.RotationsInterpolation &&
               a.ScalesInterpolation == b.ScalesInterpolation &&
               a.Positions == b.Positions &&
               a.Rotations == b.Rotations &&
               a.Scales == b.Scales;
    }

    inline bool operator==(const AnimationEventDefinition& a, const AnimationEventDefinition& b) {
        return a.Id == b.Id &&
               a.Name == b.Name &&
               a.Time == b.Time &&
               a.StringParam == b.StringParam &&
               a.FloatParam == b.FloatParam &&
               a.IntParam == b.IntParam &&
               a.JointRef == b.JointRef;
    }

    inline bool operator==(const SyncMarkerDefinition& a, const SyncMarkerDefinition& b) {
        return a.Id == b.Id &&
               a.Name == b.Name &&
               a.Time == b.Time;
    }

    inline bool operator==(const RootMotionConfig& a, const RootMotionConfig& b) {
        return a.Mode == b.Mode &&
               a.LocomotionBone == b.LocomotionBone &&
               a.ExtractTranslationX == b.ExtractTranslationX &&
               a.ExtractTranslationZ == b.ExtractTranslationZ &&
               a.ExtractYaw == b.ExtractYaw;
    }

    inline bool operator==(const AnimationRetargetProvenance& a, const AnimationRetargetProvenance& b) {
        return a.SourceClipRef == b.SourceClipRef &&
               a.SourceClipId == b.SourceClipId &&
               a.SourceSkeletonRef == b.SourceSkeletonRef &&
               a.SourceRigSignature == b.SourceRigSignature &&
               a.RetargetProfileRef == b.RetargetProfileRef &&
               a.RetargetProfileId == b.RetargetProfileId &&
               a.BakeSampleRate == b.BakeSampleRate &&
               a.Revision == b.Revision &&
               a.BakedSignature == b.BakedSignature;
    }

    inline bool operator==(const RetargetJointMapping& a, const RetargetJointMapping& b) {
        return a.MappingId == b.MappingId &&
               a.SourceBoneName == b.SourceBoneName &&
               a.SourceBoneId == b.SourceBoneId &&
               a.TargetBoneName == b.TargetBoneName &&
               a.TargetBoneId == b.TargetBoneId &&
               a.ChainRole == b.ChainRole &&
               a.Required == b.Required;
    }

    inline bool operator==(const RetargetReferencePoseEntry& a, const RetargetReferencePoseEntry& b) {
        return a.BoneName == b.BoneName &&
               AreEqual(a.LocalTransform.Translation, b.LocalTransform.Translation) &&
               AreEqual(a.LocalTransform.Rotation, b.LocalTransform.Rotation) &&
               AreEqual(a.LocalTransform.Scale, b.LocalTransform.Scale);
    }

    inline bool operator==(const AnimationRetargetProfileDefinition& a, const AnimationRetargetProfileDefinition& b) {
        return a.SchemaVersion == b.SchemaVersion &&
               a.Id == b.Id &&
               a.Name == b.Name &&
               a.SourceSkeletonRef == b.SourceSkeletonRef &&
               a.SourceRigSignature == b.SourceRigSignature &&
               a.TargetSkeletonRef == b.TargetSkeletonRef &&
               a.TargetRigSignature == b.TargetRigSignature &&
               a.SourceRootBoneName == b.SourceRootBoneName &&
               a.TargetRootBoneName == b.TargetRootBoneName &&
               AreEqual(a.SourceToTargetBasisRotation, b.SourceToTargetBasisRotation) &&
               a.TransformStrictness == b.TransformStrictness &&
               a.RootTranslationPolicy == b.RootTranslationPolicy &&
               AreEqual(a.RootTranslationScale, b.RootTranslationScale) &&
               a.UseExplicitReferencePoses == b.UseExplicitReferencePoses &&
               a.SourceReferencePose == b.SourceReferencePose &&
               a.TargetReferencePose == b.TargetReferencePose &&
               a.JointMappings == b.JointMappings &&
               a.SampleRate == b.SampleRate &&
               a.AllowRuntimeRetarget == b.AllowRuntimeRetarget;
    }

    inline bool operator==(const Keyframe<float>& a, const Keyframe<float>& b) {
        return AreEqual(a.TimeStamp, b.TimeStamp) &&
               AreEqual(a.Value, b.Value) &&
               AreEqual(a.InTangent, b.InTangent) &&
               AreEqual(a.OutTangent, b.OutTangent);
    }

    inline bool operator==(const AnimationFloatCurve& a, const AnimationFloatCurve& b) {
        return a.Id == b.Id &&
               a.Name == b.Name &&
               a.Interpolation == b.Interpolation &&
               a.Keys == b.Keys;
    }

    inline bool operator==(const AnimationClipDefinition& a, const AnimationClipDefinition& b) {
        return a.SchemaVersion == b.SchemaVersion &&
               a.Id == b.Id &&
               a.Name == b.Name &&
               a.SkeletonRef == b.SkeletonRef &&
               a.CompatibilitySignature == b.CompatibilitySignature &&
               a.Duration == b.Duration &&
               a.FrameRate == b.FrameRate &&
               a.Channels == b.Channels &&
               a.Events == b.Events &&
               a.SyncMarkers == b.SyncMarkers &&
               a.RootMotion == b.RootMotion &&
               a.Curves == b.Curves &&
               a.RetargetProvenance == b.RetargetProvenance;
    }

    inline bool operator==(const ParameterDefinition& a, const ParameterDefinition& b) {
        return a.Id == b.Id &&
               a.Name == b.Name &&
               a.Type == b.Type &&
               a.Default == b.Default &&
               AreEqual(a.DampingSeconds, b.DampingSeconds);
    }

    inline bool operator==(const ConditionDefinition& a, const ConditionDefinition& b) {
        return a.Parameter == b.Parameter &&
               a.Operator == b.Operator &&
               a.Operand == b.Operand;
    }

    inline bool operator==(const ConditionGroupDefinition& a, const ConditionGroupDefinition& b) {
        return a.Conditions == b.Conditions;
    }

    inline bool operator==(const BlendClipDefinition& a, const BlendClipDefinition& b) {
        return AreEqual(a.Value, b.Value) &&
               a.ClipRef == b.ClipRef &&
               a.Id == b.Id &&
               AreEqual(a.Position, b.Position);
    }

    inline bool operator==(const StateDefinition& a, const StateDefinition& b) {
        return a.Id == b.Id &&
               a.Name == b.Name &&
               a.NodeType == b.NodeType &&
               a.MotionAssetRef == b.MotionAssetRef &&
               a.SpeedMultiplier == b.SpeedMultiplier &&
               a.Loop == b.Loop &&
               a.BlendParameterX == b.BlendParameterX &&
               a.BlendParameterY == b.BlendParameterY &&
               AreEqual(a.GraphPosition, b.GraphPosition) &&
               a.BlendPoints == b.BlendPoints;
    }

    inline bool operator==(const TransitionDefinition& a, const TransitionDefinition& b) {
        return a.Id == b.Id &&
               a.FromState == b.FromState &&
               a.ToState == b.ToState &&
               a.AllConditions == b.AllConditions &&
               AreEqual(a.CrossfadeSeconds, b.CrossfadeSeconds) &&
               a.BlendMode == b.BlendMode &&
               a.HasExitTime == b.HasExitTime &&
               AreEqual(a.ExitPhase, b.ExitPhase) &&
               a.Priority == b.Priority &&
               a.IsAnyState == b.IsAnyState &&
               a.CanTransitionToSelf == b.CanTransitionToSelf &&
               a.AllowInterruption == b.AllowInterruption &&
               a.ConditionGroups == b.ConditionGroups;
    }

    inline bool operator==(const PoseGraphNodeDefinition& a, const PoseGraphNodeDefinition& b) {
        return a.Id == b.Id && a.Name == b.Name && a.NodeType == b.NodeType &&
               a.TargetRef == b.TargetRef && AreEqual(a.GraphPosition, b.GraphPosition) &&
               a.MaxLOD == b.MaxLOD;
    }

    inline bool operator==(const PoseGraphLinkDefinition& a, const PoseGraphLinkDefinition& b) {
        return a.Id == b.Id && a.FromNodeId == b.FromNodeId &&
               a.ToNodeId == b.ToNodeId && a.InputPin == b.InputPin;
    }

    inline bool operator==(const AvatarMaskWeight& a, const AvatarMaskWeight& b) {
        return a.BoneName == b.BoneName && AreEqual(a.Weight, b.Weight);
    }

    inline bool operator==(const AvatarMaskDefinition& a, const AvatarMaskDefinition& b) {
        return a.Id == b.Id && a.Name == b.Name &&
               a.DefaultIncluded == b.DefaultIncluded &&
               a.BoneWeights == b.BoneWeights;
    }

    inline bool operator==(const AnimationLayerDefinition& a, const AnimationLayerDefinition& b) {
        return a.Id == b.Id && a.Name == b.Name && a.Mode == b.Mode &&
               AreEqual(a.DefaultWeight, b.DefaultWeight) &&
               a.WeightParameter == b.WeightParameter &&
               a.MaskId == b.MaskId &&
               a.ClipRef == b.ClipRef &&
               a.ReferencePoseClipRef == b.ReferencePoseClipRef &&
               AreEqual(a.SpeedMultiplier, b.SpeedMultiplier) &&
               a.Loop == b.Loop &&
               a.EmitGameplayEvents == b.EmitGameplayEvents &&
               a.MaxLOD == b.MaxLOD;
    }

    inline bool operator==(const OneShotActionDefinition& a, const OneShotActionDefinition& b) {
        return a.Id == b.Id && a.Name == b.Name && a.ClipRef == b.ClipRef &&
               a.LayerId == b.LayerId && a.MaskId == b.MaskId &&
               a.Priority == b.Priority &&
               AreEqual(a.FadeInSeconds, b.FadeInSeconds) &&
               AreEqual(a.FadeOutSeconds, b.FadeOutSeconds) &&
               a.FadeMode == b.FadeMode &&
               AreEqual(a.SpeedMultiplier, b.SpeedMultiplier) &&
               a.EmitGameplayEvents == b.EmitGameplayEvents;
    }

    inline bool operator==(const Bone& a, const Bone& b) {
        return a.Name == b.Name &&
               a.ParentID == b.ParentID &&
               AreEqual(a.LocalTransform, b.LocalTransform) &&
               AreEqual(a.InverseBindMatrix, b.InverseBindMatrix);
    }

    inline bool operator==(const SkeletonDefinition& a, const SkeletonDefinition& b) {
        return a.SchemaVersion == b.SchemaVersion &&
               a.Id == b.Id &&
               a.Name == b.Name &&
               a.CompatibilitySignature == b.CompatibilitySignature &&
               a.Bones == b.Bones;
    }

    inline bool operator==(const AnimatorControllerDefinition& a, const AnimatorControllerDefinition& b) {
        return a.SchemaVersion == b.SchemaVersion &&
               a.Id == b.Id &&
               a.Name == b.Name &&
               a.SkeletonRef == b.SkeletonRef &&
               a.CompatibilitySignature == b.CompatibilitySignature &&
               a.EntryStateId == b.EntryStateId &&
               a.Parameters == b.Parameters &&
               a.States == b.States &&
               a.Transitions == b.Transitions &&
               a.Masks == b.Masks &&
               a.Layers == b.Layers &&
               a.Actions == b.Actions &&
               a.PoseGraphNodes == b.PoseGraphNodes &&
               a.PoseGraphLinks == b.PoseGraphLinks &&
               a.LayoutRevision == b.LayoutRevision;
    }

    // --- Path Relocation Helper ---
    inline std::string RelocateReferencePath(const std::string& ref, const std::string& oldDocPath, const std::string& newDocPath) {
        if (ref.empty() || oldDocPath.empty() || newDocPath.empty()) {
            return ref;
        }
        if (ref.find("://") != std::string::npos) {
            return ref;
        }
        if (ref.find('/') == std::string::npos && ref.find('\\') == std::string::npos) {
            return ref;
        }
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path oldDoc(oldDocPath);
        fs::path newDoc(newDocPath);
        fs::path oldDir = oldDoc.parent_path();
        fs::path newDir = newDoc.parent_path();
        if (oldDir.empty() || newDir.empty() || oldDir == newDir) {
            return ref;
        }
        fs::path refPath(ref);
        if (refPath.is_absolute()) {
            return ref;
        }
        fs::path absTarget = (oldDir / refPath).lexically_normal();
        fs::path relTarget = fs::relative(absTarget, newDir, ec);
        if (!ec && !relTarget.empty()) {
            return relTarget.generic_string();
        }
        return ref;
    }

    inline bool IsPackageOrReadOnlyPath(const std::string& path) {
        if (path.rfind("package://", 0) == 0) return true;
        return false;
    }

    // --- Memory Estimation Helpers ---
    inline size_t EstimateClipDefinitionMemory(const AnimationClipDefinition& def) {
        size_t bytes = sizeof(AnimationClipDefinition);
        bytes += def.Id.capacity() + def.Name.capacity() + def.SkeletonRef.capacity() + def.CompatibilitySignature.capacity();
        bytes += def.Channels.capacity() * sizeof(AnimationChannel);
        for (const auto& ch : def.Channels) {
            bytes += ch.BoneName.capacity();
            bytes += ch.Positions.capacity() * sizeof(Keyframe<glm::vec3>);
            bytes += ch.Rotations.capacity() * sizeof(Keyframe<glm::quat>);
            bytes += ch.Scales.capacity() * sizeof(Keyframe<glm::vec3>);
        }
        bytes += def.Events.capacity() * sizeof(AnimationEventDefinition);
        for (const auto& ev : def.Events) {
            bytes += ev.Id.capacity() + ev.Name.capacity() + ev.StringParam.capacity() + ev.JointRef.capacity();
        }
        bytes += def.SyncMarkers.capacity() * sizeof(SyncMarkerDefinition);
        for (const auto& marker : def.SyncMarkers) {
            bytes += marker.Id.capacity() + marker.Name.capacity();
        }
        bytes += def.RootMotion.LocomotionBone.capacity();
        bytes += def.Curves.capacity() * sizeof(AnimationFloatCurve);
        for (const auto& curve : def.Curves) {
            bytes += curve.Id.capacity() + curve.Name.capacity() + curve.Keys.capacity() * sizeof(Keyframe<float>);
        }
        if (def.RetargetProvenance.has_value()) {
            const auto& prov = *def.RetargetProvenance;
            bytes += sizeof(AnimationRetargetProvenance) + prov.SourceClipRef.capacity() + prov.SourceClipId.capacity() +
                     prov.SourceSkeletonRef.capacity() + prov.SourceRigSignature.capacity() +
                     prov.RetargetProfileRef.capacity() + prov.RetargetProfileId.capacity() + prov.BakedSignature.capacity();
        }
        return bytes;
    }

    inline size_t EstimateRetargetProfileMemory(const AnimationRetargetProfileDefinition& def) {
        size_t bytes = sizeof(AnimationRetargetProfileDefinition);
        bytes += def.Id.capacity() + def.Name.capacity() + def.SourceSkeletonRef.capacity() +
                 def.SourceRigSignature.capacity() + def.TargetSkeletonRef.capacity() + def.TargetRigSignature.capacity() +
                 def.SourceRootBoneName.capacity() + def.TargetRootBoneName.capacity();
        bytes += def.SourceReferencePose.capacity() * sizeof(RetargetReferencePoseEntry);
        for (const auto& entry : def.SourceReferencePose) bytes += entry.BoneName.capacity();
        bytes += def.TargetReferencePose.capacity() * sizeof(RetargetReferencePoseEntry);
        for (const auto& entry : def.TargetReferencePose) bytes += entry.BoneName.capacity();
        bytes += def.JointMappings.capacity() * sizeof(RetargetJointMapping);
        for (const auto& m : def.JointMappings) {
            bytes += m.MappingId.capacity() + m.SourceBoneName.capacity() + m.SourceBoneId.capacity() +
                     m.TargetBoneName.capacity() + m.TargetBoneId.capacity();
        }
        return bytes;
    }

    inline size_t EstimateControllerDefinitionMemory(const AnimatorControllerDefinition& def) {
        size_t bytes = sizeof(AnimatorControllerDefinition);
        bytes += def.Id.capacity() + def.Name.capacity() + def.SkeletonRef.capacity() + def.CompatibilitySignature.capacity() + def.EntryStateId.capacity();
        bytes += def.Parameters.capacity() * sizeof(ParameterDefinition);
        for (const auto& p : def.Parameters) {
            bytes += p.Id.capacity() + p.Name.capacity();
        }
        bytes += def.States.capacity() * sizeof(StateDefinition);
        for (const auto& s : def.States) {
            bytes += s.Id.capacity() + s.Name.capacity() + s.MotionAssetRef.capacity() + s.BlendParameterX.capacity() + s.BlendParameterY.capacity();
            bytes += s.BlendPoints.capacity() * sizeof(BlendClipDefinition);
            for (const auto& bp : s.BlendPoints) {
                bytes += bp.ClipRef.capacity() + bp.Id.capacity();
            }
        }
        bytes += def.Transitions.capacity() * sizeof(TransitionDefinition);
        for (const auto& t : def.Transitions) {
            bytes += t.Id.capacity() + t.FromState.capacity() + t.ToState.capacity();
            bytes += t.AllConditions.capacity() * sizeof(ConditionDefinition);
            for (const auto& c : t.AllConditions) {
                bytes += c.Parameter.capacity();
            }
            bytes += t.ConditionGroups.capacity() * sizeof(ConditionGroupDefinition);
            for (const auto& g : t.ConditionGroups) {
                bytes += g.Conditions.capacity() * sizeof(ConditionDefinition);
                for (const auto& c : g.Conditions) {
                    bytes += c.Parameter.capacity();
                }
            }
        }
        bytes += def.Masks.capacity() * sizeof(AvatarMaskDefinition);
        for (const auto& m : def.Masks) {
            bytes += m.Id.capacity() + m.Name.capacity() + m.BoneWeights.capacity() * sizeof(AvatarMaskWeight);
            for (const auto& bw : m.BoneWeights) bytes += bw.BoneName.capacity();
        }
        bytes += def.Layers.capacity() * sizeof(AnimationLayerDefinition);
        for (const auto& l : def.Layers) {
            bytes += l.Id.capacity() + l.Name.capacity() + l.WeightParameter.capacity() +
                     l.MaskId.capacity() + l.ClipRef.capacity() + l.ReferencePoseClipRef.capacity();
        }
        bytes += def.Actions.capacity() * sizeof(OneShotActionDefinition);
        for (const auto& a : def.Actions) {
            bytes += a.Id.capacity() + a.Name.capacity() + a.ClipRef.capacity() + a.LayerId.capacity() + a.MaskId.capacity();
        }
        bytes += def.PoseGraphNodes.capacity() * sizeof(PoseGraphNodeDefinition);
        for (const auto& n : def.PoseGraphNodes) {
            bytes += n.Id.capacity() + n.Name.capacity() + n.NodeType.capacity() + n.TargetRef.capacity();
        }
        bytes += def.PoseGraphLinks.capacity() * sizeof(PoseGraphLinkDefinition);
        for (const auto& l : def.PoseGraphLinks) {
            bytes += l.Id.capacity() + l.FromNodeId.capacity() + l.ToNodeId.capacity() + l.InputPin.capacity();
        }
        return bytes;
    }

}

