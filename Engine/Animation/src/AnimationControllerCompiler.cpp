#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/FileSystem.hpp>
#include <algorithm>
#include <limits>
#include <cmath>
#include <unordered_map>

namespace Kite {
std::shared_ptr<AnimationStateMachine> AnimationAssetCodec::CompileStateMachineFromDefinition(
    const AnimatorControllerDefinition& definition, std::shared_ptr<const Skeleton> rig,
    const std::string& ownerPath, std::string* diagnostic,
    const std::unordered_map<std::string, std::shared_ptr<const AnimationClip>>* inMemoryClips) {
    auto fail = [&](const std::string& text) { if (diagnostic) *diagnostic = text; return std::shared_ptr<AnimationStateMachine>{}; };
    if (diagnostic) diagnostic->clear();
    std::vector<std::string> errors;
    if (!definition.Validate(&errors)) return fail(errors.empty() ? "Invalid controller" : errors.front());
    auto source = definition;
    if (!rig && !definition.SkeletonRef.empty()) {
        rig = LoadAnimationSkeleton(definition.SkeletonRef, ownerPath, diagnostic);
        if (!rig) return nullptr;
    }
    if (!rig || !rig->IsValid() || rig->GetBoneCount() > CompiledControllerProgram::MaxSupportedJoints) {
        return fail("A compatible validated rig is required to compile a controller");
    }
    const auto signature = SkeletonDefinition::ComputeSignature(rig->GetBones());
    if (!definition.CompatibilitySignature.empty() && definition.CompatibilitySignature != signature) {
        return fail("Controller/rig compatibility mismatch");
    }
    source.CompatibilitySignature = signature;

    std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> resolvedClips;
    const auto resolveClip = [&](const std::string& reference) -> std::shared_ptr<const AnimationClip> {
        if (reference.empty()) return nullptr;
        if (auto it = resolvedClips.find(reference); it != resolvedClips.end()) return it->second;

        std::shared_ptr<const AnimationClip> clip;
        if (inMemoryClips) {
            if (auto memIt = inMemoryClips->find(reference); memIt != inMemoryClips->end()) {
                clip = memIt->second;
            }
        }
        if (!clip) {
            clip = LoadAnimationClipResource(reference, rig, ownerPath, diagnostic);
        }
        if (!clip) return nullptr;
        resolvedClips.emplace(reference, clip);
        return clip;
    };

    const uint64_t semanticHash = definition.ComputeSemanticHash();
    std::shared_ptr<const CompiledControllerProgram> program;
    if (!ownerPath.empty()) {
        program = AnimationResourceCache::Get().FindProgram(ownerPath, semanticHash, signature);
    }

    if (program && program->SourceDefinition) {
        source = *program->SourceDefinition;
    } else if (!program) {
        ControllerCompileExtras extras;
        for (const auto& state : definition.States) {
            if (state.NodeType == AnimationNodeType::Clip) {
                if (!resolveClip(state.MotionAssetRef)) return nullptr;
            } else if (state.NodeType == AnimationNodeType::MotionMatching) {
                if (!state.MotionAssetRef.empty()) {
                    auto db = LoadPoseSearchDatabaseResource(state.MotionAssetRef, rig, ownerPath, diagnostic);
                    if (db) {
                        extras.PoseSearchDatabases[state.MotionAssetRef] = db;
                        for (const auto& cRef : db->GetClipRefs()) {
                            resolveClip(cRef);
                        }
                    }
                }
                for (const auto& point : state.BlendPoints) {
                    if (!point.ClipRef.empty()) {
                        resolveClip(point.ClipRef);
                    }
                }
            } else {
                if (state.BlendPoints.empty()) return fail("BlendSpace state requires clip samples");
                for (const auto& point : state.BlendPoints) {
                    if (!resolveClip(point.ClipRef)) return nullptr;
                }
            }
        }
        for (const auto& node : definition.PoseGraphNodes) {
            if (node.NodeType == "RuntimeRetarget" && !node.TargetRef.empty()) {
                const std::string resolvedProf = ResolveAnimationReference(node.TargetRef, ownerPath);
                if (!resolvedProf.empty() && FileSystem::Exists(resolvedProf)) {
                    AnimationRetargetProfileDefinition prof;
                    if (AnimationAssetCodec::LoadRetargetProfile(resolvedProf, prof, diagnostic) && prof.AllowRuntimeRetarget) {
                        auto srcRig = LoadAnimationSkeleton(prof.SourceSkeletonRef, resolvedProf, diagnostic);
                        if (srcRig) {
                            auto table = RuntimeRetargetTable::Compile(prof, srcRig, rig, diagnostic);
                            if (table) {
                                extras.RuntimeRetargetTables[node.TargetRef] = table;
                            }
                        }
                    }
                }
            }
        }
        for (const auto& layer : definition.Layers) {
            if (!layer.ClipRef.empty() && !resolveClip(layer.ClipRef)) return nullptr;
            if (!layer.ReferencePoseClipRef.empty() && !resolveClip(layer.ReferencePoseClipRef)) return nullptr;
        }
        for (const auto& action : definition.Actions) {
            if (!resolveClip(action.ClipRef)) return nullptr;
        }

        program = CompiledControllerProgram::Compile(source, rig, resolvedClips, diagnostic, &extras);
        if (!program) return nullptr;
        if (!ownerPath.empty()) {
            AnimationResourceCache::Get().StoreProgram(ownerPath, semanticHash, signature, program);
        }
    }

    // Build wrapper state machine preserving API mirror + binding compiled immutable program.
    auto result = std::make_shared<AnimationStateMachine>(definition.Name);
    for (const auto& parameter : definition.Parameters) result->DeclareParameter(parameter);

    std::unordered_map<std::string, std::string> names;
    for (size_t sIdx = 0; sIdx < program->States.size(); ++sIdx) {
        const auto& cs = program->States[sIdx];
        const auto& defState = definition.States[sIdx];
        AnimationState runtime;
        runtime.Id = cs.Id;
        runtime.Name = cs.Name;
        runtime.Type = cs.NodeType;
        runtime.MotionAssetRef = cs.MotionAssetRef;
        runtime.SpeedMultiplier = cs.SpeedMultiplier;
        runtime.Loop = cs.Loop;
        runtime.BlendParameterName = defState.BlendParameterX;
        runtime.BlendParameterY = defState.BlendParameterY;
        runtime.GraphPosition = cs.GraphPosition;
        if (cs.NodeType == AnimationNodeType::Clip && cs.ClipIndex >= 0) {
            runtime.Clip = std::const_pointer_cast<AnimationClip>(program->Clips[static_cast<size_t>(cs.ClipIndex)].Clip);
        } else if (cs.NodeType == AnimationNodeType::BlendSpace1D && cs.Blend1D) {
            runtime.BlendSpace = std::const_pointer_cast<BlendSpace1D>(cs.Blend1D);
            auto sortedPts = defState.BlendPoints;
            std::sort(sortedPts.begin(), sortedPts.end(), [](const BlendClipDefinition& a, const BlendClipDefinition& b) {
                return a.Value < b.Value;
            });
            for (const auto& pt : sortedPts) runtime.BlendMotionRefs.push_back(pt.ClipRef);
        } else if (cs.NodeType == AnimationNodeType::BlendSpace2D && cs.Blend2D) {
            runtime.Blend2D = std::const_pointer_cast<BlendSpace2D>(cs.Blend2D);
            for (const auto& pt : defState.BlendPoints) runtime.BlendMotionRefs.push_back(pt.ClipRef);
        }
        names[cs.Id] = cs.Name;
        result->AddState(runtime);
    }

    if (!definition.States.empty()) {
        if (const auto it = names.find(definition.EntryStateId); it != names.end()) {
            result->SetEntryState(it->second);
        }
    }

    for (const auto& transition : definition.Transitions) {
        AnimationTransition runtime;
        runtime.Id = transition.Id;
        runtime.IsAnyState = transition.IsAnyState;
        runtime.CanTransitionToSelf = transition.CanTransitionToSelf;
        runtime.AllowInterruption = transition.AllowInterruption;
        runtime.FromState = transition.IsAnyState ? std::string{} : names.at(transition.FromState);
        runtime.ToState = names.at(transition.ToState);
        runtime.Duration = transition.CrossfadeSeconds;
        runtime.BlendMode = transition.BlendMode;
        runtime.HasExitTime = transition.HasExitTime;
        runtime.ExitTime = runtime.ExitPhase = transition.ExitPhase;
        runtime.Priority = transition.Priority;
        runtime.PureConditions = transition.AllConditions;
        runtime.ConditionGroups = transition.ConditionGroups;
        result->AddTransition(runtime);
    }

    result->SetSourceDefinition(std::move(source));
    result->BindCompiledProgram(program);
    return result;
}

AnimatorControllerDefinition AnimationAssetCodec::ExtractDefinitionFromStateMachine(
    const AnimationStateMachine& machine, const Skeleton* rig, std::string* diagnostic) {
    if (diagnostic) diagnostic->clear();
    AnimatorControllerDefinition result;
    if (machine.GetSourceDefinition()) result = *machine.GetSourceDefinition();
    if (result.Id.empty()) result.Id = machine.GetDefinitionId();
    result.Name = machine.GetName().empty() ? "AnimatorController" : machine.GetName();
    result.States.clear(); result.Transitions.clear(); result.Parameters.clear();
    if (!rig) rig = machine.GetCurrentPose().GetSkeletonBinding();
    if (rig) {
        result.CompatibilitySignature = SkeletonDefinition::ComputeSignature(rig->GetBones());
    }
    for (const auto& [id, parameter] : machine.GetDeclaredParameters()) result.Parameters.push_back(parameter);
    std::unordered_map<std::string,std::string> ids;
    for (const auto& [name, state] : machine.GetStates()) {
        StateDefinition data; data.Id = state.Id; data.Name = name; data.NodeType = state.Type;
        data.SpeedMultiplier = state.SpeedMultiplier; data.Loop = state.Loop; data.GraphPosition = state.GraphPosition;
        data.BlendParameterX = state.BlendParameterName; data.BlendParameterY = state.BlendParameterY;
        if (state.Type == AnimationNodeType::Clip) {
            data.MotionAssetRef = state.MotionAssetRef;
        } else if (state.Type == AnimationNodeType::BlendSpace2D && state.Blend2D) {
            for (size_t i = 0; i < state.Blend2D->GetPoints().size(); ++i) {
                const auto& pt = state.Blend2D->GetPoints()[i];
                BlendClipDefinition bc;
                bc.Value = pt.Position.x;
                bc.ClipRef = i < state.BlendMotionRefs.size() ? state.BlendMotionRefs[i] : "";
                bc.Id = pt.Id;
                bc.Position = pt.Position;
                data.BlendPoints.push_back(std::move(bc));
            }
        } else if (state.BlendSpace) {
            for (size_t i = 0; i < state.BlendSpace->GetPoints().size(); ++i) {
                const auto& point = state.BlendSpace->GetPoints()[i];
                data.BlendPoints.push_back({point.Value, i < state.BlendMotionRefs.size() ? state.BlendMotionRefs[i] : ""});
            }
        }
        ids[name] = data.Id; result.States.push_back(std::move(data));
    }
    std::sort(result.States.begin(), result.States.end(), [](const auto& a, const auto& b) { return a.Id < b.Id; });
    if (const auto it = ids.find(machine.GetInitialStateName()); it != ids.end()) result.EntryStateId = it->second;
    for (const auto& transition : machine.GetTransitions()) {
        TransitionDefinition data; data.Id = transition.Id;
        data.IsAnyState = transition.IsAnyState;
        data.CanTransitionToSelf = transition.CanTransitionToSelf;
        data.AllowInterruption = transition.AllowInterruption;
        data.FromState = transition.IsAnyState ? std::string{} : ids[transition.FromState];
        data.ToState = ids[transition.ToState];
        data.CrossfadeSeconds = transition.Duration; data.BlendMode = transition.BlendMode; data.Priority = transition.Priority;
        data.HasExitTime = transition.HasExitTime; data.ExitPhase = transition.ExitPhase < 0.9999f ? transition.ExitPhase : transition.ExitTime;
        data.AllConditions = transition.PureConditions;
        data.ConditionGroups = transition.ConditionGroups;
        for (const auto& rule : transition.Rules) {
            ConditionDefinition condition; condition.Parameter = rule.Parameter; condition.Operator = rule.Operator;
            const auto* parameter = machine.GetParameterDeclaration(rule.Parameter);
            if (!parameter && condition.Operator != ConditionOperator::AlwaysTrue) {
                parameter = result.FindParameterByName(rule.Parameter);
            }
            if (parameter) {
                condition.Parameter = parameter->Id;
                if (parameter->Type == AnimatorParameterType::Int) condition.Operand = rule.IntOperand;
                else if (parameter->Type == AnimatorParameterType::Bool) condition.Operand = rule.BoolOperand;
                else condition.Operand = rule.FloatOperand;
            }
            data.AllConditions.push_back(std::move(condition));
        }
        result.Transitions.push_back(std::move(data));
    }
    std::sort(result.Parameters.begin(), result.Parameters.end(), [](const auto& a, const auto& b) { return a.Id < b.Id; });
    return result;
}
}
