#include <Kite/AnimationDefinition.hpp>
#include <Kite/UUID.hpp>
#include <cmath>
#include <sstream>
#include <iomanip>
#include <unordered_set>
#include <algorithm>

namespace Kite {

    AnimationId GenerateAnimationId() { return "anim-" + std::to_string(uint64_t(UUID())); }

    static bool IsFinite(float v) {
        return !std::isnan(v) && !std::isinf(v);
    }

    static bool IsFinite(const glm::vec2& v) {
        return IsFinite(v.x) && IsFinite(v.y);
    }

    static bool IsFinite(const glm::vec3& v) {
        return IsFinite(v.x) && IsFinite(v.y) && IsFinite(v.z);
    }

    static bool IsFinite(const glm::quat& q) {
        return IsFinite(q.x) && IsFinite(q.y) && IsFinite(q.z) && IsFinite(q.w);
    }

    // --- ParameterDefinition ---

    bool ParameterDefinition::Validate(std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("Parameter '" + Name + "' (" + Id + "): " + err);
        };

        if (Id.empty()) {
            ReportError("Parameter ID cannot be empty");
        }
        if (Name.empty()) {
            ReportError("Parameter Name cannot be empty");
        }

        switch (Type) {
            case AnimatorParameterType::Float: {
                if (Default.index() != 0) {
                    ReportError("Float parameter default value must hold float variant");
                } else if (!IsFinite(std::get<float>(Default))) {
                    ReportError("Float parameter default value must be finite");
                }
                break;
            }
            case AnimatorParameterType::Int: {
                if (Default.index() != 1) {
                    ReportError("Int parameter default value must hold int32_t variant");
                }
                break;
            }
            case AnimatorParameterType::Bool: {
                if (Default.index() != 2) {
                    ReportError("Bool parameter default value must hold bool variant");
                }
                break;
            }
            case AnimatorParameterType::Trigger: {
                if (!std::holds_alternative<bool>(Default) || std::get<bool>(Default))
                    ReportError("Trigger defaults must be false; pending triggers are runtime-only");
                break;
            }
            default:
                ReportError("Unknown parameter type");
                break;
        }

        if (!IsFinite(DampingSeconds) || DampingSeconds < 0.0f) {
            ReportError("DampingSeconds must be non-negative and finite");
        }

        return valid;
    }

    // --- ConditionDefinition ---

    bool ConditionDefinition::Validate(const ParameterDefinition* paramDef, std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("Condition on param '" + Parameter + "': " + err);
        };

        if (Parameter.empty() && Operator != ConditionOperator::AlwaysTrue) {
            ReportError("Condition parameter ID cannot be empty when operator is not AlwaysTrue");
            return false;
        }

        if (Operator == ConditionOperator::AlwaysTrue) {
            return true;
        }

        if (!paramDef) {
            ReportError("Referenced parameter not found in controller parameters");
            return false;
        }

        switch (paramDef->Type) {
            case AnimatorParameterType::Float: {
                if (Operator != ConditionOperator::Greater &&
                    Operator != ConditionOperator::Less &&
                    Operator != ConditionOperator::GreaterOrEqual &&
                    Operator != ConditionOperator::LessOrEqual &&
                    Operator != ConditionOperator::Equal &&
                    Operator != ConditionOperator::NotEqual) {
                    ReportError("Incompatible operator for Float parameter");
                }
                if (Operand.index() != 0 || !IsFinite(std::get<float>(Operand))) {
                    ReportError("Operand for Float parameter must hold finite float");
                }
                break;
            }
            case AnimatorParameterType::Int: {
                if (Operator != ConditionOperator::Greater &&
                    Operator != ConditionOperator::Less &&
                    Operator != ConditionOperator::GreaterOrEqual &&
                    Operator != ConditionOperator::LessOrEqual &&
                    Operator != ConditionOperator::Equal &&
                    Operator != ConditionOperator::NotEqual) {
                    ReportError("Incompatible operator for Int parameter");
                }
                if (Operand.index() != 1) {
                    ReportError("Operand for Int parameter must hold int32_t");
                }
                break;
            }
            case AnimatorParameterType::Bool: {
                if ((Operator == ConditionOperator::Equal || Operator == ConditionOperator::NotEqual) && !std::holds_alternative<bool>(Operand))
                    ReportError("Boolean equality requires a bool operand");
                if (Operator != ConditionOperator::IsTrue &&
                    Operator != ConditionOperator::IsFalse &&
                    Operator != ConditionOperator::Equal &&
                    Operator != ConditionOperator::NotEqual) {
                    ReportError("Incompatible operator for Bool parameter");
                }
                break;
            }
            case AnimatorParameterType::Trigger: {
                if (Operator != ConditionOperator::Triggered) {
                    ReportError("Trigger parameter only supports Triggered operator");
                }
                break;
            }
            default:
                ReportError("Unsupported parameter type for condition");
                break;
        }

        return valid;
    }

    // --- ConditionGroupDefinition ---

    bool ConditionGroupDefinition::Validate(const std::unordered_map<AnimationId, ParameterDefinition>& params,
                                            std::vector<std::string>* outErrors) const {
        bool valid = true;
        for (const auto& cond : Conditions) {
            const ParameterDefinition* pDef = nullptr;
            auto it = params.find(cond.Parameter);
            if (it != params.end()) {
                pDef = &it->second;
            }
            if (!cond.Validate(pDef, outErrors)) {
                valid = false;
            }
        }
        return valid;
    }

    // --- TransitionDefinition ---

    bool TransitionDefinition::Validate(const std::unordered_map<AnimationId, StateDefinition>& states,
                                        const std::unordered_map<AnimationId, ParameterDefinition>& params,
                                        std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("Transition '" + Id + "' (" + FromState + " -> " + ToState + "): " + err);
        };

        if (Id.empty()) {
            ReportError("Transition ID cannot be empty");
        }
        if (!IsAnyState) {
            if (FromState.empty()) {
                ReportError("FromState ID cannot be empty");
            } else if (states.find(FromState) == states.end()) {
                ReportError("FromState '" + FromState + "' not found in controller states");
            }
        } else if (!FromState.empty() && states.find(FromState) == states.end()) {
            ReportError("AnyState optional FromState '" + FromState + "' not found in controller states");
        }

        if (ToState.empty()) {
            ReportError("ToState ID cannot be empty");
        } else if (states.find(ToState) == states.end()) {
            ReportError("ToState '" + ToState + "' not found in controller states");
        }

        if (!IsFinite(CrossfadeSeconds) || CrossfadeSeconds < 0.0f) {
            ReportError("CrossfadeSeconds must be non-negative and finite");
        }
        if (static_cast<uint32_t>(BlendMode) > static_cast<uint32_t>(TransitionBlendMode::Inertialize)) {
            ReportError("Unsupported transition BlendMode");
        }

        if (HasExitTime && (!IsFinite(ExitPhase) || ExitPhase < 0.0f || ExitPhase > 1.0f)) {
            ReportError("ExitPhase must be finite and within [0,1]");
        }

        for (const auto& cond : AllConditions) {
            const ParameterDefinition* pDef = nullptr;
            auto it = params.find(cond.Parameter);
            if (it != params.end()) {
                pDef = &it->second;
            }
            if (!cond.Validate(pDef, outErrors)) {
                valid = false;
            }
        }
        for (const auto& group : ConditionGroups) {
            if (!group.Validate(params, outErrors)) {
                valid = false;
            }
        }

        return valid;
    }

    // --- StateDefinition ---

    bool StateDefinition::Validate(std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("State '" + Name + "' (" + Id + "): " + err);
        };

        if (Id.empty()) {
            ReportError("State ID cannot be empty");
        }
        if (Name.empty()) {
            ReportError("State Name cannot be empty");
        }
        if (!IsFinite(SpeedMultiplier) || SpeedMultiplier < 0.0f) {
            ReportError("SpeedMultiplier must be finite and non-zero");
        }
        if (!IsFinite(GraphPosition)) {
            ReportError("GraphPosition coordinates must be finite");
        }

        if (NodeType != AnimationNodeType::Clip &&
            NodeType != AnimationNodeType::BlendSpace1D &&
            NodeType != AnimationNodeType::BlendSpace2D &&
            NodeType != AnimationNodeType::MotionMatching)
            ReportError("Unknown motion node type");

        std::unordered_set<std::string> pointIds;
        if (NodeType == AnimationNodeType::MotionMatching) {
            if (MotionAssetRef.empty() && BlendPoints.empty()) {
                ReportError("MotionMatching state requires a PoseSearchDatabase MotionAssetRef or fallback clip");
            }
        } else if (NodeType == AnimationNodeType::BlendSpace2D) {
            for (size_t i = 0; i < BlendPoints.size(); ++i) {
                const auto& point = BlendPoints[i];
                if (!IsFinite(point.Position) || point.ClipRef.empty()) {
                    ReportError("Invalid 2D blend sample");
                }
                if (!point.Id.empty() && !pointIds.insert(point.Id).second) {
                    ReportError("Duplicate 2D blend point ID '" + point.Id + "'");
                }
                for (size_t j = 0; j < i; ++j) {
                    const glm::vec2 diff = point.Position - BlendPoints[j].Position;
                    if (glm::dot(diff, diff) < 1e-10f) {
                        ReportError("Duplicate 2D blend point coordinate");
                        break;
                    }
                }
            }
        } else {
            std::unordered_set<float> sampleValues;
            for (const auto& point : BlendPoints) {
                if (!IsFinite(point.Value) || point.ClipRef.empty() || !sampleValues.insert(point.Value).second)
                    ReportError("Invalid or duplicate blend sample");
                if (!point.Id.empty() && !pointIds.insert(point.Id).second) {
                    ReportError("Duplicate blend point ID '" + point.Id + "'");
                }
            }
        }

        return valid;
    }

    // --- AvatarMaskDefinition ---

    bool AvatarMaskDefinition::Validate(std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("AvatarMask '" + Name + "' (" + Id + "): " + err);
        };
        if (Id.empty()) ReportError("Mask ID cannot be empty");
        if (Name.empty()) ReportError("Mask Name cannot be empty");
        std::unordered_set<std::string> bones;
        for (const auto& entry : BoneWeights) {
            if (entry.BoneName.empty()) ReportError("Mask bone entry cannot have empty name");
            else if (!bones.insert(entry.BoneName).second) ReportError("Duplicate bone weight entry '" + entry.BoneName + "'");
            if (!IsFinite(entry.Weight) || entry.Weight < 0.0f || entry.Weight > 1.0f) {
                ReportError("Mask bone weight must be finite and within [0,1]");
            }
        }
        return valid;
    }

    // --- AnimationLayerDefinition ---

    bool AnimationLayerDefinition::Validate(const AnimatorControllerDefinition& owner, std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("AnimationLayer '" + Name + "' (" + Id + "): " + err);
        };
        if (Id.empty()) ReportError("Layer ID cannot be empty");
        if (Name.empty()) ReportError("Layer Name cannot be empty");
        if (Mode != AnimationLayerMode::Override && Mode != AnimationLayerMode::Additive) {
            ReportError("Unsupported layer mode");
        }
        if (!IsFinite(DefaultWeight) || DefaultWeight < 0.0f || DefaultWeight > 1.0f) {
            ReportError("Layer DefaultWeight must be finite within [0,1]");
        }
        if (!IsFinite(SpeedMultiplier) || SpeedMultiplier < 0.0f) {
            ReportError("Layer SpeedMultiplier must be finite and non-negative");
        }
        if (!WeightParameter.empty()) {
            const auto* param = owner.FindParameter(WeightParameter);
            if (!param) param = owner.FindParameterByName(WeightParameter);
            if (!param) {
                ReportError("Layer WeightParameter '" + WeightParameter + "' not found in controller");
            } else if (param->Type != AnimatorParameterType::Float) {
                ReportError("Layer WeightParameter '" + WeightParameter + "' must be Float");
            }
        }
        if (!MaskId.empty() && !owner.FindMask(MaskId)) {
            ReportError("Layer MaskId '" + MaskId + "' not found in controller masks");
        }
        return valid;
    }

    // --- OneShotActionDefinition ---

    bool OneShotActionDefinition::Validate(const AnimatorControllerDefinition& owner, std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("OneShotAction '" + Name + "' (" + Id + "): " + err);
        };
        if (Id.empty()) ReportError("Action ID cannot be empty");
        if (Name.empty()) ReportError("Action Name cannot be empty");
        if (ClipRef.empty()) ReportError("Action ClipRef cannot be empty");
        if (!IsFinite(FadeInSeconds) || FadeInSeconds < 0.0f) ReportError("Action FadeInSeconds must be finite >= 0");
        if (!IsFinite(FadeOutSeconds) || FadeOutSeconds < 0.0f) ReportError("Action FadeOutSeconds must be finite >= 0");
        if (FadeMode != TransitionBlendMode::Crossfade && FadeMode != TransitionBlendMode::Inertialize) {
            ReportError("Action FadeMode must be Crossfade or Inertialize");
        }
        if (!IsFinite(SpeedMultiplier) || SpeedMultiplier < 0.0f) ReportError("Action SpeedMultiplier must be finite >= 0");
        if (!LayerId.empty() && !owner.FindLayer(LayerId)) {
            ReportError("Action LayerId '" + LayerId + "' not found in controller layers");
        }
        if (!MaskId.empty() && !owner.FindMask(MaskId)) {
            ReportError("Action MaskId '" + MaskId + "' not found in controller masks");
        }
        return valid;
    }

    // --- AnimatorControllerDefinition ---

    const AvatarMaskDefinition* AnimatorControllerDefinition::FindMask(const AnimationId& id) const {
        for (const auto& m : Masks) {
            if (m.Id == id) return &m;
        }
        return nullptr;
    }

    const AnimationLayerDefinition* AnimatorControllerDefinition::FindLayer(const AnimationId& id) const {
        for (const auto& l : Layers) {
            if (l.Id == id) return &l;
        }
        return nullptr;
    }

    const OneShotActionDefinition* AnimatorControllerDefinition::FindAction(const std::string& idOrName) const {
        for (const auto& a : Actions) {
            if (a.Id == idOrName || a.Name == idOrName) return &a;
        }
        return nullptr;
    }

    const ParameterDefinition* AnimatorControllerDefinition::FindParameter(const AnimationId& id) const {
        for (const auto& param : Parameters) {
            if (param.Id == id) return &param;
        }
        return nullptr;
    }

    const ParameterDefinition* AnimatorControllerDefinition::FindParameterByName(const std::string& name) const {
        for (const auto& param : Parameters) {
            if (param.Name == name) return &param;
        }
        return nullptr;
    }

    const StateDefinition* AnimatorControllerDefinition::FindState(const AnimationId& id) const {
        for (const auto& state : States) {
            if (state.Id == id) return &state;
        }
        return nullptr;
    }

    const StateDefinition* AnimatorControllerDefinition::FindStateByName(const std::string& name) const {
        for (const auto& state : States) {
            if (state.Name == name) return &state;
        }
        return nullptr;
    }

    bool AnimatorControllerDefinition::Validate(std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("Controller '" + Name + "' (" + Id + "): " + err);
        };

        if (Id.empty()) {
            ReportError("Controller ID cannot be empty");
        }
        if (Name.empty()) {
            ReportError("Controller Name cannot be empty");
        }
        if (SchemaVersion != 1) {
            ReportError("Unsupported controller schema version");
        }

        // Validate unique parameter IDs and unique names
        std::unordered_map<AnimationId, ParameterDefinition> paramMap;
        std::unordered_set<std::string> paramNames;
        for (const auto& param : Parameters) {
            if (paramMap.find(param.Id) != paramMap.end()) {
                ReportError("Duplicate parameter ID '" + param.Id + "'");
            } else {
                paramMap[param.Id] = param;
            }

            if (paramNames.find(param.Name) != paramNames.end()) {
                ReportError("Duplicate parameter Name '" + param.Name + "'");
            } else {
                paramNames.insert(param.Name);
            }

            if (!param.Validate(outErrors)) {
                valid = false;
            }
        }

        for (const auto& parameter : Parameters) {
            auto alias = paramMap.find(parameter.Name);
            if (alias != paramMap.end() && alias->first != parameter.Id)
                ReportError("Parameter name collides with another parameter ID: " + parameter.Name);
        }

        // Validate unique state IDs and unique names
        std::unordered_map<AnimationId, StateDefinition> stateMap;
        std::unordered_set<std::string> stateNames;
        for (const auto& state : States) {
            if (stateMap.find(state.Id) != stateMap.end()) {
                ReportError("Duplicate state ID '" + state.Id + "'");
            } else {
                stateMap[state.Id] = state;
            }

            if (stateNames.find(state.Name) != stateNames.end()) {
                ReportError("Duplicate state Name '" + state.Name + "'");
            } else {
                stateNames.insert(state.Name);
            }

            if (!state.Validate(outErrors)) {
                valid = false;
            }
        }

        // Validate entry state
        if (!States.empty()) {
            if (EntryStateId.empty()) {
                ReportError("EntryStateId must be specified when states are defined");
            } else if (stateMap.find(EntryStateId) == stateMap.end()) {
                ReportError("EntryStateId '" + EntryStateId + "' not found in controller states");
            }
        }

        // Validate transitions and unique transition IDs
        std::unordered_set<AnimationId> transIds;
        for (const auto& trans : Transitions) {
            if (transIds.find(trans.Id) != transIds.end()) {
                ReportError("Duplicate transition ID '" + trans.Id + "'");
            } else {
                transIds.insert(trans.Id);
            }

            if (!trans.Validate(stateMap, paramMap, outErrors)) {
                valid = false;
            }
        }

        // Validate masks
        std::unordered_set<AnimationId> maskIds;
        for (const auto& mask : Masks) {
            if (!maskIds.insert(mask.Id).second) {
                ReportError("Duplicate mask ID '" + mask.Id + "'");
            }
            if (!mask.Validate(outErrors)) {
                valid = false;
            }
        }

        // Validate layers
        std::unordered_set<AnimationId> layerIds;
        for (const auto& layer : Layers) {
            if (!layerIds.insert(layer.Id).second) {
                ReportError("Duplicate layer ID '" + layer.Id + "'");
            }
            if (!layer.Validate(*this, outErrors)) {
                valid = false;
            }
        }

        // Validate one-shot actions
        std::unordered_set<AnimationId> actionIds;
        std::unordered_set<std::string> actionNames;
        for (const auto& action : Actions) {
            if (!actionIds.insert(action.Id).second) {
                ReportError("Duplicate action ID '" + action.Id + "'");
            }
            if (!actionNames.insert(action.Name).second) {
                ReportError("Duplicate action Name '" + action.Name + "'");
            }
            if (!action.Validate(*this, outErrors)) {
                valid = false;
            }
        }

        // Validate optional declarative PoseGraph nodes & links
        std::unordered_set<AnimationId> graphNodeIds;
        for (const auto& n : PoseGraphNodes) {
            if (n.Id.empty() || !graphNodeIds.insert(n.Id).second) {
                ReportError("PoseGraphNode requires a unique non-empty ID: '" + n.Id + "'");
            }
            if (n.Name.empty() || n.NodeType.empty()) {
                ReportError("PoseGraphNode '" + n.Id + "' requires non-empty Name and NodeType");
            }
            if (!IsFinite(n.GraphPosition)) {
                ReportError("PoseGraphNode '" + n.Id + "' GraphPosition must be finite");
            }
        }
        std::unordered_set<AnimationId> graphLinkIds;
        for (const auto& l : PoseGraphLinks) {
            if (l.Id.empty() || !graphLinkIds.insert(l.Id).second) {
                ReportError("PoseGraphLink requires a unique non-empty ID: '" + l.Id + "'");
            }
            if (graphNodeIds.find(l.FromNodeId) == graphNodeIds.end() ||
                graphNodeIds.find(l.ToNodeId) == graphNodeIds.end() ||
                l.FromNodeId == l.ToNodeId) {
                ReportError("PoseGraphLink '" + l.Id + "' references invalid or self-looping endpoints");
            }
        }

        return valid;
    }

    // --- AnimationEventDefinition ---

    bool AnimationEventDefinition::Validate(float clipDuration, std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("AnimationEvent '" + Name + "' (" + Id + "): " + err);
        };

        if (Id.empty()) {
            ReportError("Event ID cannot be empty");
        }
        if (Name.empty()) {
            ReportError("Event Name cannot be empty");
        }
        if (!IsFinite(Time) || Time < 0.0f) {
            ReportError("Event Time must be non-negative and finite");
        }
        if (clipDuration > 0.0f && Time > clipDuration) {
            ReportError("Event Time exceeds clip duration");
        }
        if (!IsFinite(FloatParam)) {
            ReportError("Event FloatParam must be finite");
        }

        return valid;
    }

    // --- SyncMarkerDefinition ---

    bool SyncMarkerDefinition::Validate(float clipDuration, std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("SyncMarker '" + Name + "' (" + Id + "): " + err);
        };

        if (Id.empty()) {
            ReportError("SyncMarker ID cannot be empty");
        }
        if (Name.empty()) {
            ReportError("SyncMarker Name cannot be empty");
        }
        if (!IsFinite(Time) || Time < 0.0f) {
            ReportError("SyncMarker Time must be non-negative and finite");
        }
        if (clipDuration > 0.0f && Time > clipDuration) {
            ReportError("SyncMarker Time exceeds clip duration");
        }

        return valid;
    }

    // --- RootMotionConfig ---

    bool RootMotionConfig::Validate(std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("RootMotionConfig: " + err);
        };

        if (static_cast<uint32_t>(Mode) > static_cast<uint32_t>(RootMotionMode::LocomotionBone)) {
            ReportError("Unsupported RootMotionMode");
        }
        if (Mode == RootMotionMode::LocomotionBone && LocomotionBone.empty()) {
            ReportError("RootMotionMode::LocomotionBone requires non-empty LocomotionBone name");
        }

        return valid;
    }

    // --- AnimationClipDefinition ---

    bool AnimationClipDefinition::Validate(std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("Clip '" + Name + "' (" + Id + "): " + err);
        };

        if (SchemaVersion != 1) ReportError("Unsupported asset schema version");
        if (Id.empty()) {
            ReportError("Clip ID cannot be empty");
        }
        if (Name.empty()) {
            ReportError("Clip Name cannot be empty");
        }
        if (!IsFinite(Duration) || Duration < 0.0f) {
            ReportError("Clip Duration must be positive and finite");
        }
        if (!IsFinite(FrameRate) || FrameRate <= 0.0f) {
            ReportError("Clip FrameRate must be positive and finite");
        }

        AnimationClip clip(Name, Duration, FrameRate);
        for (const auto& channel : Channels) clip.AddChannel(channel);
        clip.SetEvents(Events);
        clip.SetSyncMarkers(SyncMarkers);
        clip.SetRootMotion(RootMotion);
        clip.SetCurves(Curves);
        std::vector<std::string> clipErrors;
        if (!clip.Validate(nullptr, &clipErrors)) {
            for (const auto& error : clipErrors) ReportError(error);
        }
        if (RetargetProvenance.has_value()) {
            const auto& prov = *RetargetProvenance;
            if (prov.BakeSampleRate == 0 || prov.Revision == 0) {
                ReportError("RetargetProvenance requires non-zero BakeSampleRate and Revision");
            }
        }

        return valid;
    }

    // --- AnimationRetargetProfileDefinition ---

    bool AnimationRetargetProfileDefinition::Validate(std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("RetargetProfile '" + Name + "' (" + Id + "): " + err);
        };

        if (SchemaVersion != 1) ReportError("Unsupported asset schema version");
        if (Id.empty()) ReportError("RetargetProfile ID cannot be empty");
        if (Name.empty()) ReportError("RetargetProfile Name cannot be empty");
        if (SourceSkeletonRef.empty()) ReportError("SourceSkeletonRef cannot be empty");
        if (TargetSkeletonRef.empty()) ReportError("TargetSkeletonRef cannot be empty");
        if (static_cast<uint32_t>(TransformStrictness) > static_cast<uint32_t>(RetargetTransformStrictness::PreserveTargetOffsets)) {
            ReportError("Unsupported TransformStrictness mode");
        }
        if (static_cast<uint32_t>(RootTranslationPolicy) > static_cast<uint32_t>(RetargetRootTranslationPolicy::TransferProportional)) {
            ReportError("Unsupported RootTranslationPolicy");
        }
        if (SampleRate == 0 || SampleRate > 240) ReportError("SampleRate must be within [1, 240]");
        if (!IsFinite(RootTranslationScale) || RootTranslationScale <= 0.0f) {
            ReportError("RootTranslationScale must be finite and positive");
        }
        if (!IsFinite(SourceToTargetBasisRotation) ||
            glm::dot(SourceToTargetBasisRotation, SourceToTargetBasisRotation) < 1e-6f) {
            ReportError("SourceToTargetBasisRotation must be a finite non-zero quaternion");
        }
        if (JointMappings.empty()) {
            ReportError("RetargetProfile must define at least one joint mapping");
        }

        std::unordered_set<AnimationId> mappingIds;
        std::unordered_set<std::string> sourceBones;
        std::unordered_set<std::string> targetBones;
        for (size_t i = 0; i < JointMappings.size(); ++i) {
            const auto& m = JointMappings[i];
            if (!m.MappingId.empty() && !mappingIds.insert(m.MappingId).second) {
                ReportError("Duplicate MappingId '" + m.MappingId + "'");
            }
            if (m.SourceBoneName.empty() || m.TargetBoneName.empty()) {
                ReportError("JointMapping at index " + std::to_string(i) + " requires SourceBoneName and TargetBoneName");
                continue;
            }
            if (!sourceBones.insert(m.SourceBoneName).second) {
                ReportError("Ambiguous duplicate SourceBoneName '" + m.SourceBoneName + "' in joint mappings");
            }
            if (!targetBones.insert(m.TargetBoneName).second) {
                ReportError("Duplicate TargetBoneName '" + m.TargetBoneName + "' in joint mappings");
            }
        }

        auto checkRefPoseList = [&](const std::vector<RetargetReferencePoseEntry>& entries, const char* label) {
            std::unordered_set<std::string> seen;
            for (const auto& entry : entries) {
                if (entry.BoneName.empty()) {
                    ReportError(std::string(label) + " entry cannot have empty BoneName");
                    continue;
                }
                if (!seen.insert(entry.BoneName).second) {
                    ReportError(std::string("Duplicate BoneName '") + entry.BoneName + "' in " + label);
                }
                if (!IsFinite(entry.LocalTransform.Translation) ||
                    !IsFinite(entry.LocalTransform.Rotation) ||
                    glm::dot(entry.LocalTransform.Rotation, entry.LocalTransform.Rotation) < 1e-8f ||
                    !IsFinite(entry.LocalTransform.Scale) ||
                    entry.LocalTransform.Scale.x <= 1e-5f ||
                    entry.LocalTransform.Scale.y <= 1e-5f ||
                    entry.LocalTransform.Scale.z <= 1e-5f) {
                    ReportError(std::string("Invalid TRS in ") + label + " for bone '" + entry.BoneName + "'");
                }
            }
        };
        checkRefPoseList(SourceReferencePose, "SourceReferencePose");
        checkRefPoseList(TargetReferencePose, "TargetReferencePose");

        return valid;
    }

    // --- SkeletonDefinition ---

    static uint64_t FNV1a64(const void* data, size_t size, uint64_t hash = 14695981039346656037ULL) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            hash ^= bytes[i];
            hash *= 1099511628211ULL;
        }
        return hash;
    }

    std::string SkeletonDefinition::ComputeSignature(const std::vector<Bone>& bones) {
        uint64_t hash = 14695981039346656037ULL;
        for (size_t i = 0; i < bones.size(); ++i) {
            const auto& b = bones[i];
            hash = FNV1a64(b.Name.data(), b.Name.size(), hash);
            int32_t pid = b.ParentID;
            hash = FNV1a64(&pid, sizeof(pid), hash);
            // Quantize matrices and effective bind TRS to the text codec precision.
            // Equivalent matrices can have different signed TRS fallback components.
            const auto append = [&](double value) {
                const int64_t quantized = std::isfinite(value) ? int64_t(std::llround(std::clamp(value,-1e12,1e12)*1000000)) : INT64_MIN;
                hash = FNV1a64(&quantized,sizeof(quantized),hash);
            };
            for (const auto* matrix : {&b.LocalTransform,&b.InverseBindMatrix})
                for (int column=0;column<4;++column) for (int row=0;row<4;++row) append((*matrix)[column][row]);
            append(b.HasExplicitBindTRS ? 1 : 0);
            if (b.HasExplicitBindTRS) {
                for (int axis=0;axis<3;++axis) append(b.BindTranslation[axis]);
                for (int axis=0;axis<3;++axis) append(b.BindScale[axis]);
                for (int axis=0;axis<4;++axis) append(b.BindRotation[axis]);
            }
        }
        std::stringstream ss;
        ss << std::hex << std::setw(16) << std::setfill('0') << hash;
        return ss.str();
    }

    uint64_t AnimatorControllerDefinition::ComputeSemanticHash() const {
        uint64_t hash = 14695981039346656037ULL;
        const auto hashStr = [&](const std::string& s) {
            const size_t len = s.size();
            hash = FNV1a64(&len, sizeof(len), hash);
            if (len > 0) hash = FNV1a64(s.data(), len, hash);
        };
        const auto hashDouble = [&](double v) {
            const int64_t q = std::isfinite(v) ? int64_t(std::llround(std::clamp(v, -1e12, 1e12) * 1000000.0)) : INT64_MIN;
            hash = FNV1a64(&q, sizeof(q), hash);
        };
        const auto hashPod = [&](const auto& pod) {
            hash = FNV1a64(&pod, sizeof(pod), hash);
        };

        hashPod(SchemaVersion);
        hashStr(Id);
        hashStr(Name);
        hashStr(SkeletonRef);
        hashStr(CompatibilitySignature);
        hashStr(EntryStateId);

        const size_t paramCount = Parameters.size();
        hashPod(paramCount);
        for (const auto& p : Parameters) {
            hashStr(p.Id);
            hashStr(p.Name);
            hashPod(p.Type);
            const size_t idx = p.Default.index();
            hashPod(idx);
            if (idx == 0) hashDouble(std::get<float>(p.Default));
            else if (idx == 1) hashPod(std::get<int32_t>(p.Default));
            else if (idx == 2) hashPod(std::get<bool>(p.Default));
            hashDouble(p.DampingSeconds);
        }

        // Deliberately skip State.GraphPosition and Controller.LayoutRevision so layout-only edits preserve semantic identity.
        const size_t stateCount = States.size();
        hashPod(stateCount);
        for (const auto& s : States) {
            hashStr(s.Id);
            hashStr(s.Name);
            hashPod(s.NodeType);
            hashStr(s.MotionAssetRef);
            hashDouble(s.SpeedMultiplier);
            hashPod(s.Loop);
            hashStr(s.BlendParameterX);
            hashStr(s.BlendParameterY);
            const size_t bpCount = s.BlendPoints.size();
            hashPod(bpCount);
            for (const auto& bp : s.BlendPoints) {
                hashDouble(bp.Value);
                hashStr(bp.ClipRef);
                hashStr(bp.Id);
                hashDouble(bp.Position.x);
                hashDouble(bp.Position.y);
            }
        }

        const auto hashCondition = [&](const ConditionDefinition& c) {
            hashStr(c.Parameter);
            hashPod(c.Operator);
            const size_t idx = c.Operand.index();
            hashPod(idx);
            if (idx == 0) hashDouble(std::get<float>(c.Operand));
            else if (idx == 1) hashPod(std::get<int32_t>(c.Operand));
            else if (idx == 2) hashPod(std::get<bool>(c.Operand));
        };

        const size_t transCount = Transitions.size();
        hashPod(transCount);
        for (const auto& t : Transitions) {
            hashStr(t.Id);
            hashStr(t.FromState);
            hashStr(t.ToState);
            hashDouble(t.CrossfadeSeconds);
            hashPod(t.BlendMode);
            hashPod(t.HasExitTime);
            hashDouble(t.ExitPhase);
            hashPod(t.Priority);
            hashPod(t.IsAnyState);
            hashPod(t.CanTransitionToSelf);
            hashPod(t.AllowInterruption);
            const size_t cCount = t.AllConditions.size();
            hashPod(cCount);
            for (const auto& c : t.AllConditions) hashCondition(c);
            const size_t gCount = t.ConditionGroups.size();
            hashPod(gCount);
            for (const auto& g : t.ConditionGroups) {
                const size_t gcCount = g.Conditions.size();
                hashPod(gcCount);
                for (const auto& c : g.Conditions) hashCondition(c);
            }
        }

        const size_t maskCount = Masks.size();
        hashPod(maskCount);
        for (const auto& m : Masks) {
            hashStr(m.Id);
            hashStr(m.Name);
            hashPod(m.DefaultIncluded);
            const size_t bwCount = m.BoneWeights.size();
            hashPod(bwCount);
            for (const auto& bw : m.BoneWeights) {
                hashStr(bw.BoneName);
                hashDouble(bw.Weight);
            }
        }

        const size_t layerCount = Layers.size();
        hashPod(layerCount);
        for (const auto& l : Layers) {
            hashStr(l.Id);
            hashStr(l.Name);
            hashPod(l.Mode);
            hashDouble(l.DefaultWeight);
            hashStr(l.WeightParameter);
            hashStr(l.MaskId);
            hashStr(l.ClipRef);
            hashStr(l.ReferencePoseClipRef);
            hashDouble(l.SpeedMultiplier);
            hashPod(l.Loop);
            hashPod(l.EmitGameplayEvents);
            hashPod(l.MaxLOD);
        }

        const size_t actionCount = Actions.size();
        hashPod(actionCount);
        for (const auto& a : Actions) {
            hashStr(a.Id);
            hashStr(a.Name);
            hashStr(a.ClipRef);
            hashStr(a.LayerId);
            hashStr(a.MaskId);
            hashPod(a.Priority);
            hashDouble(a.FadeInSeconds);
            hashDouble(a.FadeOutSeconds);
            hashPod(a.FadeMode);
            hashDouble(a.SpeedMultiplier);
            hashPod(a.EmitGameplayEvents);
        }

        const size_t graphNodeCount = PoseGraphNodes.size();
        hashPod(graphNodeCount);
        for (const auto& n : PoseGraphNodes) {
            hashStr(n.Id);
            hashStr(n.Name);
            hashStr(n.NodeType);
            hashStr(n.TargetRef);
            hashPod(n.MaxLOD);
        }
        const size_t graphLinkCount = PoseGraphLinks.size();
        hashPod(graphLinkCount);
        for (const auto& l : PoseGraphLinks) {
            hashStr(l.Id);
            hashStr(l.FromNodeId);
            hashStr(l.ToNodeId);
            hashStr(l.InputPin);
        }

        return hash;
    }

    bool SkeletonDefinition::Validate(std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("Skeleton '" + Name + "' (" + Id + "): " + err);
        };

        if (SchemaVersion != 1) ReportError("Unsupported asset schema version");
        if (Id.empty()) {
            ReportError("Skeleton ID cannot be empty");
        }
        if (Name.empty()) {
            ReportError("Skeleton Name cannot be empty");
        }

        if (!CompatibilitySignature.empty() && CompatibilitySignature != ComputeSignature(Bones))
            ReportError("Skeleton compatibility signature does not match its bind data");

        std::unordered_set<std::string> boneNames;
        for (size_t i = 0; i < Bones.size(); ++i) {
            const auto& b = Bones[i];
            if (b.Name.empty()) {
                ReportError("Bone at index " + std::to_string(i) + " has empty name");
            }
            if (boneNames.find(b.Name) != boneNames.end()) {
                ReportError("Duplicate bone name '" + b.Name + "'");
            } else {
                boneNames.insert(b.Name);
            }

            if (b.ParentID >= static_cast<int32_t>(Bones.size()) || b.ParentID == static_cast<int32_t>(i)) {
                ReportError("Invalid ParentID " + std::to_string(b.ParentID) + " for bone '" + b.Name + "'");
            }
        }

        // Topology cycle check
        Skeleton skel(Name);
        for (const auto& b : Bones) {
            skel.AddBone(b);
        }
        std::vector<size_t> evalOrder;
        std::vector<std::string> topoErrors;
        if (!skel.BuildEvaluationOrder(evalOrder, &topoErrors)) {
            for (const auto& e : topoErrors) {
                ReportError(e);
            }
        }

        return valid;
    }

    // --- SkeletalMeshDefinition ---

    bool SkeletalMeshDefinition::Validate(std::vector<std::string>* outErrors) const {
        bool valid = true;
        auto ReportError = [&](const std::string& err) {
            valid = false;
            if (outErrors) outErrors->push_back("SkeletalMesh '" + Name + "' (" + Id + "): " + err);
        };

        if (SchemaVersion != 1) ReportError("Unsupported asset schema version");
        if (Id.empty()) {
            ReportError("SkeletalMesh ID cannot be empty");
        }
        if (Name.empty()) {
            ReportError("SkeletalMesh Name cannot be empty");
        }
        if (SkeletonRef.empty()) {
            ReportError("SkeletonRef cannot be empty");
        }
        std::unordered_set<std::string> slotIds;
        for (const auto& slot : MaterialSlots) {
            if (slot.Id.empty() || slot.Name.empty()) {
                ReportError("MaterialSlot must define non-empty Id and Name");
            } else if (!slotIds.insert(slot.Id).second) {
                ReportError("Duplicate MaterialSlot Id '" + slot.Id + "'");
            }
        }

        return valid;
    }

}

