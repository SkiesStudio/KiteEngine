#include "CompiledControllerProgramInternal.hpp"
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace Kite {
    using namespace Kite::Detail;

    // =========================================================================
    // PoseEvalScratch & CompiledControllerProgram
    // =========================================================================

    PoseEvalScratch::~PoseEvalScratch() {
        if (TrackedMemoryBytes > 0) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::AnimationScratch, TrackedMemoryBytes);
            TrackedMemoryBytes = 0;
        }
    }

    PoseEvalScratch::PoseEvalScratch(const PoseEvalScratch& other)
        : Registers(other.Registers),
          BlendPoses(other.BlendPoses),
          BlendCurves(other.BlendCurves),
          ScratchGlobals(other.ScratchGlobals),
          ActiveOps(other.ActiveOps),
          LastActiveOpCount(other.LastActiveOpCount),
          LastPrunedOpCount(other.LastPrunedOpCount),
          TrackedMemoryBytes(0) {
        TrackedMemoryBytes = GetMemoryUsageBytes();
        if (TrackedMemoryBytes > 0) {
            MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::AnimationScratch, TrackedMemoryBytes);
        }
    }

    PoseEvalScratch& PoseEvalScratch::operator=(const PoseEvalScratch& other) {
        if (this == &other) return *this;
        if (TrackedMemoryBytes > 0) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::AnimationScratch, TrackedMemoryBytes);
            TrackedMemoryBytes = 0;
        }
        Registers = other.Registers;
        BlendPoses = other.BlendPoses;
        BlendCurves = other.BlendCurves;
        ScratchGlobals = other.ScratchGlobals;
        ActiveOps = other.ActiveOps;
        LastActiveOpCount = other.LastActiveOpCount;
        LastPrunedOpCount = other.LastPrunedOpCount;
        TrackedMemoryBytes = GetMemoryUsageBytes();
        if (TrackedMemoryBytes > 0) {
            MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::AnimationScratch, TrackedMemoryBytes);
        }
        return *this;
    }

    PoseEvalScratch::PoseEvalScratch(PoseEvalScratch&& other) noexcept
        : Registers(std::move(other.Registers)),
          BlendPoses(std::move(other.BlendPoses)),
          BlendCurves(std::move(other.BlendCurves)),
          ScratchGlobals(std::move(other.ScratchGlobals)),
          ActiveOps(std::move(other.ActiveOps)),
          LastActiveOpCount(other.LastActiveOpCount),
          LastPrunedOpCount(other.LastPrunedOpCount),
          TrackedMemoryBytes(other.TrackedMemoryBytes) {
        other.TrackedMemoryBytes = 0;
    }

    PoseEvalScratch& PoseEvalScratch::operator=(PoseEvalScratch&& other) noexcept {
        if (this == &other) return *this;
        if (TrackedMemoryBytes > 0) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::AnimationScratch, TrackedMemoryBytes);
        }
        Registers = std::move(other.Registers);
        BlendPoses = std::move(other.BlendPoses);
        BlendCurves = std::move(other.BlendCurves);
        ScratchGlobals = std::move(other.ScratchGlobals);
        ActiveOps = std::move(other.ActiveOps);
        LastActiveOpCount = other.LastActiveOpCount;
        LastPrunedOpCount = other.LastPrunedOpCount;
        TrackedMemoryBytes = other.TrackedMemoryBytes;
        other.TrackedMemoryBytes = 0;
        return *this;
    }

    uint64_t PoseEvalScratch::GetMemoryUsageBytes() const noexcept {
        uint64_t bytes = static_cast<uint64_t>(Registers.capacity()) * sizeof(PoseRegister);
        for (const auto& reg : Registers) {
            bytes += static_cast<uint64_t>(reg.Pose.GetBoneCount()) * 48ull;
            bytes += static_cast<uint64_t>(reg.Curves.capacity()) * sizeof(float);
        }
        for (const auto& pose : BlendPoses) {
            bytes += static_cast<uint64_t>(pose.GetBoneCount()) * 48ull;
        }
        for (const auto& curves : BlendCurves) {
            bytes += static_cast<uint64_t>(curves.capacity()) * sizeof(float);
        }
        bytes += static_cast<uint64_t>(ScratchGlobals.capacity()) * sizeof(glm::mat4);
        bytes += static_cast<uint64_t>(ActiveOps.capacity()) * sizeof(uint8_t);
        return bytes;
    }

    void PoseEvalScratch::EnsureCapacity(uint32_t regCount, uint32_t boneCount, uint32_t curveCount, size_t opCount) {
        const uint32_t neededRegs = std::max<uint32_t>(1u, regCount);
        if (Registers.size() < neededRegs) {
            Registers.resize(neededRegs);
        }
        for (size_t i = 0; i < neededRegs; ++i) {
            if (Registers[i].Pose.GetBoneCount() != boneCount) {
                Registers[i].Pose.Resize(boneCount);
            }
            Registers[i].Curves.resize(curveCount, 0.0f);
        }
        for (size_t i = 0; i < BlendPoses.size(); ++i) {
            if (BlendPoses[i].GetBoneCount() != boneCount) {
                BlendPoses[i].Resize(boneCount);
            }
            BlendCurves[i].resize(curveCount, 0.0f);
        }
        ScratchGlobals.resize(boneCount, glm::mat4(1.0f));
        ActiveOps.resize(opCount, 0);

        const uint64_t updatedBytes = GetMemoryUsageBytes();
        if (updatedBytes != TrackedMemoryBytes) {
            auto& memReg = MemoryTelemetryRegistry::Get();
            if (TrackedMemoryBytes > 0) {
                memReg.RecordFree(MemoryDomain::AnimationScratch, TrackedMemoryBytes);
            }
            if (updatedBytes > 0) {
                memReg.RecordAlloc(MemoryDomain::AnimationScratch, updatedBytes);
            }
            TrackedMemoryBytes = updatedBytes;
        }
    }

    int32_t CompiledControllerProgram::FindParameterIndex(const std::string& nameOrId) const {
        auto it = ParameterLookup.find(nameOrId);
        return it == ParameterLookup.end() ? -1 : static_cast<int32_t>(it->second);
    }

    int32_t CompiledControllerProgram::FindStateIndex(const std::string& nameOrId) const {
        auto it = StateLookup.find(nameOrId);
        return it == StateLookup.end() ? -1 : static_cast<int32_t>(it->second);
    }

    int32_t CompiledControllerProgram::FindActionIndex(const std::string& nameOrId) const {
        auto it = ActionLookup.find(nameOrId);
        return it == ActionLookup.end() ? -1 : static_cast<int32_t>(it->second);
    }

    int32_t CompiledControllerProgram::FindCurveIndex(const std::string& name) const {
        auto it = CurveLookup.find(name);
        return it == CurveLookup.end() ? -1 : static_cast<int32_t>(it->second);
    }

    std::shared_ptr<const CompiledControllerProgram> CompiledControllerProgram::Compile(
        const AnimatorControllerDefinition& definition,
        std::shared_ptr<const Skeleton> rig,
        const std::unordered_map<std::string, std::shared_ptr<const AnimationClip>>& resolvedClips,
        std::string* diagnostic,
        const ControllerCompileExtras* extras) {

        auto fail = [&](const std::string& msg) -> std::shared_ptr<const CompiledControllerProgram> {
            if (diagnostic) *diagnostic = msg;
            return nullptr;
        };
        if (diagnostic) diagnostic->clear();

        std::vector<std::string> errors;
        if (!definition.Validate(&errors)) {
            return fail(errors.empty() ? "Controller definition validation failed" : errors.front());
        }
        if (!rig || !rig->IsValid() || rig->GetBoneCount() == 0 || rig->GetBoneCount() > MaxSupportedJoints) {
            return fail("A valid compatible rig (1..1024 joints) is required to compile controller");
        }

        const std::string sig = SkeletonDefinition::ComputeSignature(rig->GetBones());
        if (!definition.CompatibilitySignature.empty() && definition.CompatibilitySignature != sig) {
            return fail("Controller/rig compatibility signature mismatch");
        }

        auto prog = std::make_shared<CompiledControllerProgram>();
        prog->Id = definition.Id;
        prog->Name = definition.Name;
        prog->SemanticRevision = definition.ComputeSemanticHash();
        prog->RigSignature = sig;
        prog->Rig = rig;
        prog->SourceDefinition = std::make_shared<const AnimatorControllerDefinition>(definition);

        if (!rig->BuildEvaluationOrder(prog->EvalOrder, &errors)) {
            return fail(errors.empty() ? "Skeleton evaluation topology error" : errors.front());
        }

        const size_t boneCount = rig->GetBoneCount();
        prog->BindPoseTransforms.resize(boneCount);
        for (size_t i = 0; i < boneCount; ++i) {
            const Bone& b = rig->GetBones()[i];
            if (!b.GetBindTransform(prog->BindPoseTransforms[i])) {
                prog->BindPoseTransforms[i] = BoneTransform::FromMatrix(b.LocalTransform);
            }
        }

        // Helper to pool and pre-bind unique clips.
        std::unordered_map<std::string, int32_t> clipRefToIndex;
        auto addClipEntry = [&](const std::string& ref, int32_t& outIdx, const char* context) -> bool {
            outIdx = -1;
            if (ref.empty()) return true;
            if (auto it = clipRefToIndex.find(ref); it != clipRefToIndex.end()) {
                outIdx = it->second;
                return true;
            }
            auto resolvedIt = resolvedClips.find(ref);
            if (resolvedIt == resolvedClips.end() || !resolvedIt->second) {
                if (diagnostic) *diagnostic = std::string(context) + ": missing resolved clip '" + ref + "'";
                return false;
            }
            const auto& clip = resolvedIt->second;
            std::vector<std::string> clipErrs;
            if (!clip->Validate(rig.get(), &clipErrs)) {
                if (diagnostic) *diagnostic = std::string(context) + ": " + (clipErrs.empty() ? "invalid clip" : clipErrs.front());
                return false;
            }

            CompiledClipEntry entry;
            entry.Reference = ref;
            entry.Clip = clip;
            clip->BuildBoneChannelMap(*rig, entry.BoneToChannel);

            const auto& events = clip->GetEvents();
            entry.SortedEventIndices.resize(events.size());
            for (size_t i = 0; i < events.size(); ++i) entry.SortedEventIndices[i] = i;
            std::stable_sort(entry.SortedEventIndices.begin(), entry.SortedEventIndices.end(),
                [&](size_t a, size_t b) { return events[a].Time < events[b].Time; });

            const auto& rm = clip->GetRootMotion();
            if (rm.Mode == RootMotionMode::RootBone) {
                entry.LocomotionBoneIndex = 0;
            } else if (rm.Mode == RootMotionMode::LocomotionBone && !rm.LocomotionBone.empty()) {
                entry.LocomotionBoneIndex = rig->FindBoneIndex(rm.LocomotionBone);
            }
            if (entry.LocomotionBoneIndex >= 0 && static_cast<size_t>(entry.LocomotionBoneIndex) < boneCount) {
                entry.LocomotionBindTransform = prog->BindPoseTransforms[static_cast<size_t>(entry.LocomotionBoneIndex)];
            }

            outIdx = static_cast<int32_t>(prog->Clips.size());
            clipRefToIndex.emplace(ref, outIdx);
            prog->Clips.push_back(std::move(entry));
            return true;
        };

        // Compile typed parameters.
        for (const auto& param : definition.Parameters) {
            CompiledParameter cp;
            cp.Id = param.Id;
            cp.Name = param.Name;
            cp.Type = param.Type;
            cp.Default = param.Default;
            cp.DampingSeconds = param.DampingSeconds;
            switch (param.Type) {
                case AnimatorParameterType::Float: cp.TypedSlotIndex = prog->FloatCount++; break;
                case AnimatorParameterType::Int: cp.TypedSlotIndex = prog->IntCount++; break;
                case AnimatorParameterType::Bool: cp.TypedSlotIndex = prog->BoolCount++; break;
                case AnimatorParameterType::Trigger: cp.TypedSlotIndex = prog->TriggerCount++; break;
            }
            const uint32_t pIdx = static_cast<uint32_t>(prog->Parameters.size());
            prog->ParameterLookup[cp.Id] = pIdx;
            prog->ParameterLookup[cp.Name] = pIdx;
            prog->Parameters.push_back(std::move(cp));
        }

        // Compile states & blend nodes.
        for (const auto& s : definition.States) {
            CompiledState cs;
            cs.Id = s.Id;
            cs.Name = s.Name;
            cs.NodeType = s.NodeType;
            cs.MotionAssetRef = s.MotionAssetRef;
            cs.SpeedMultiplier = s.SpeedMultiplier;
            cs.Loop = s.Loop;
            cs.GraphPosition = s.GraphPosition;
            if (!s.BlendParameterX.empty()) cs.BlendParamXIndex = prog->FindParameterIndex(s.BlendParameterX);
            if (!s.BlendParameterY.empty()) cs.BlendParamYIndex = prog->FindParameterIndex(s.BlendParameterY);

            if (s.NodeType == AnimationNodeType::Clip) {
                if (!addClipEntry(s.MotionAssetRef, cs.ClipIndex, ("State '" + s.Name + "'").c_str()) || cs.ClipIndex < 0) {
                    if (diagnostic && diagnostic->empty()) *diagnostic = "State '" + s.Name + "' requires a motion clip";
                    return nullptr;
                }
            } else if (s.NodeType == AnimationNodeType::BlendSpace1D) {
                if (s.BlendPoints.empty()) return fail("BlendSpace1D state '" + s.Name + "' requires clip samples");
                auto b1d = std::make_shared<BlendSpace1D>(s.Name);
                auto sortedPoints = s.BlendPoints;
                std::sort(sortedPoints.begin(), sortedPoints.end(), [](const BlendClipDefinition& a, const BlendClipDefinition& b) {
                    return a.Value < b.Value;
                });
                float prev = -std::numeric_limits<float>::infinity();
                for (const auto& pt : sortedPoints) {
                    if (!std::isfinite(pt.Value) || pt.Value <= prev) {
                        return fail("Invalid or duplicate 1D sample coordinate in state '" + s.Name + "'");
                    }
                    prev = pt.Value;
                    int32_t clipIdx = -1;
                    if (!addClipEntry(pt.ClipRef, clipIdx, ("State '" + s.Name + "' 1D point").c_str()) || clipIdx < 0) {
                        return nullptr;
                    }
                    // Safe immutable runtime view into shared clip for BlendSpace1D API compatibility.
                    b1d->AddPoint(pt.Value, std::const_pointer_cast<AnimationClip>(prog->Clips[static_cast<size_t>(clipIdx)].Clip));
                    cs.PointClipIndices.push_back(clipIdx);
                }
                cs.Blend1D = std::move(b1d);
            } else if (s.NodeType == AnimationNodeType::BlendSpace2D) {
                if (s.BlendPoints.empty()) return fail("BlendSpace2D state '" + s.Name + "' requires clip samples");
                auto b2d = std::make_shared<BlendSpace2D>(s.Name);
                for (const auto& pt : s.BlendPoints) {
                    int32_t clipIdx = -1;
                    if (!addClipEntry(pt.ClipRef, clipIdx, ("State '" + s.Name + "' 2D point").c_str()) || clipIdx < 0) {
                        return nullptr;
                    }
                    std::string b2Err;
                    if (!b2d->AddPoint(pt.Position, prog->Clips[static_cast<size_t>(clipIdx)].Clip, pt.Id, &b2Err)) {
                        return fail("BlendSpace2D '" + s.Name + "': " + b2Err);
                    }
                    cs.PointClipIndices.push_back(clipIdx);
                }
                cs.Blend2D = std::move(b2d);
            } else if (s.NodeType == AnimationNodeType::MotionMatching) {
                if (extras) {
                    if (auto dbIt = extras->PoseSearchDatabases.find(s.MotionAssetRef);
                        dbIt != extras->PoseSearchDatabases.end()) {
                        cs.PoseDatabase = dbIt->second;
                    } else if (auto dbItName = extras->PoseSearchDatabases.find(s.Name);
                               dbItName != extras->PoseSearchDatabases.end()) {
                        cs.PoseDatabase = dbItName->second;
                    }
                }
                if (cs.PoseDatabase) {
                    cs.MotionMatchInertializeSeconds = cs.PoseDatabase->GetInertializeDuration();
                    const auto& dbClips = cs.PoseDatabase->GetClipRefs();
                    cs.PoseDbClipToProgramClip.reserve(dbClips.size());
                    for (const auto& cRef : dbClips) {
                        int32_t cIdx = -1;
                        if (!addClipEntry(cRef, cIdx, ("State '" + s.Name + "' PoseDB").c_str())) {
                            cIdx = -1;
                        }
                        cs.PoseDbClipToProgramClip.push_back(cIdx);
                        if (cs.FallbackClipIndex < 0 && cIdx >= 0) {
                            cs.FallbackClipIndex = cIdx;
                        }
                    }
                }
                if (!s.BlendPoints.empty()) {
                    int32_t fbIdx = -1;
                    if (addClipEntry(s.BlendPoints.front().ClipRef, fbIdx, ("State '" + s.Name + "' fallback").c_str()) && fbIdx >= 0) {
                        cs.FallbackClipIndex = fbIdx;
                    }
                }
            }

            const uint32_t sIdx = static_cast<uint32_t>(prog->States.size());
            prog->StateLookup[cs.Id] = sIdx;
            prog->StateLookup[cs.Name] = sIdx;
            prog->States.push_back(std::move(cs));
        }

        // Bind channel maps pointer vector once Clips vector has stopped reallocating? Wait: Clips can still grow for Layers/Actions!
        // Populate PointChannelMaps AFTER compiling Layers and Actions so Clips pointers never invalidate.

        if (!definition.EntryStateId.empty()) {
            prog->EntryStateIndex = prog->FindStateIndex(definition.EntryStateId);
            if (prog->EntryStateIndex < 0) return fail("Entry state not found in controller");
        } else if (!prog->States.empty()) {
            prog->EntryStateIndex = 0;
        }

        // Compile transitions.
        auto compileCondition = [&](const ConditionDefinition& cond, CompiledCondition& outCond) -> bool {
            outCond.Operator = cond.Operator;
            outCond.Operand = cond.Operand;
            if (cond.Operator == ConditionOperator::AlwaysTrue) {
                outCond.ParameterIndex = -1;
                return true;
            }
            const int32_t pIdx = prog->FindParameterIndex(cond.Parameter);
            if (pIdx < 0) {
                if (diagnostic) *diagnostic = "Transition condition references unknown parameter '" + cond.Parameter + "'";
                return false;
            }
            outCond.ParameterIndex = pIdx;
            outCond.ParameterType = prog->Parameters[static_cast<size_t>(pIdx)].Type;
            return true;
        };

        for (const auto& t : definition.Transitions) {
            CompiledTransition ct;
            ct.Id = t.Id;
            ct.IsAnyState = t.IsAnyState;
            ct.CanTransitionToSelf = t.CanTransitionToSelf;
            ct.AllowInterruption = t.AllowInterruption;
            ct.CrossfadeSeconds = t.CrossfadeSeconds;
            ct.BlendMode = t.BlendMode;
            ct.HasExitTime = t.HasExitTime;
            ct.ExitPhase = t.ExitPhase;
            ct.Priority = t.Priority;

            if (!t.IsAnyState) {
                ct.FromStateIndex = prog->FindStateIndex(t.FromState);
                if (ct.FromStateIndex < 0) return fail("Transition FromState not found: " + t.FromState);
            }
            ct.ToStateIndex = prog->FindStateIndex(t.ToState);
            if (ct.ToStateIndex < 0) return fail("Transition ToState not found: " + t.ToState);

            if (!t.ConditionGroups.empty()) {
                for (const auto& grp : t.ConditionGroups) {
                    std::vector<CompiledCondition> compiledGrp;
                    compiledGrp.reserve(grp.Conditions.size());
                    for (const auto& c : grp.Conditions) {
                        CompiledCondition cc;
                        if (!compileCondition(c, cc)) return nullptr;
                        compiledGrp.push_back(std::move(cc));
                    }
                    ct.ConditionGroups.push_back(std::move(compiledGrp));
                }
            }
            if (!t.AllConditions.empty()) {
                std::vector<CompiledCondition> legacyGrp;
                legacyGrp.reserve(t.AllConditions.size());
                for (const auto& c : t.AllConditions) {
                    CompiledCondition cc;
                    if (!compileCondition(c, cc)) return nullptr;
                    legacyGrp.push_back(std::move(cc));
                }
                ct.ConditionGroups.push_back(std::move(legacyGrp));
            }

            if (IsUnconditionalZeroCycleSelfOrLoop(ct)) {
                return fail("Transition '" + t.Id + "' creates an instant unprogressable self cycle");
            }

            prog->Transitions.push_back(std::move(ct));
        }

        prog->SortedTransitionOrder.resize(prog->Transitions.size());
        for (size_t i = 0; i < prog->Transitions.size(); ++i) prog->SortedTransitionOrder[i] = i;
        std::stable_sort(prog->SortedTransitionOrder.begin(), prog->SortedTransitionOrder.end(),
            [&](size_t a, size_t b) {
                return prog->Transitions[a].Priority > prog->Transitions[b].Priority;
            });

        // Compile AvatarMasks.
        for (const auto& mask : definition.Masks) {
            CompiledAvatarMask cm;
            cm.Id = mask.Id;
            cm.Name = mask.Name;
            cm.JointWeights.assign(boneCount, mask.DefaultIncluded ? 1.0f : 0.0f);
            for (const auto& bw : mask.BoneWeights) {
                const int bIdx = rig->FindBoneIndex(bw.BoneName);
                if (bIdx < 0) {
                    return fail("AvatarMask '" + mask.Name + "' references missing bone '" + bw.BoneName + "'");
                }
                cm.JointWeights[static_cast<size_t>(bIdx)] = std::clamp(bw.Weight, 0.0f, 1.0f);
            }
            const uint32_t mIdx = static_cast<uint32_t>(prog->Masks.size());
            prog->MaskLookup[cm.Id] = mIdx;
            prog->MaskLookup[cm.Name] = mIdx;
            prog->Masks.push_back(std::move(cm));
        }

        // Compile Layers.
        for (const auto& layer : definition.Layers) {
            CompiledLayer cl;
            cl.Id = layer.Id;
            cl.Name = layer.Name;
            cl.Mode = layer.Mode;
            cl.DefaultWeight = std::clamp(layer.DefaultWeight, 0.0f, 1.0f);
            cl.SpeedMultiplier = std::max(0.0f, layer.SpeedMultiplier);
            cl.Loop = layer.Loop;
            cl.EmitGameplayEvents = layer.EmitGameplayEvents;
            cl.MaxLOD = layer.MaxLOD;

            if (!layer.WeightParameter.empty()) {
                cl.WeightParamIndex = prog->FindParameterIndex(layer.WeightParameter);
                if (cl.WeightParamIndex < 0 ||
                    prog->Parameters[static_cast<size_t>(cl.WeightParamIndex)].Type != AnimatorParameterType::Float) {
                    return fail("Layer '" + layer.Name + "' WeightParameter must reference a Float parameter");
                }
            }
            if (!layer.MaskId.empty()) {
                auto mit = prog->MaskLookup.find(layer.MaskId);
                if (mit == prog->MaskLookup.end()) return fail("Layer '" + layer.Name + "' MaskId not found");
                cl.MaskIndex = static_cast<int32_t>(mit->second);
            }
            if (!layer.ClipRef.empty()) {
                if (!addClipEntry(layer.ClipRef, cl.ClipIndex, ("Layer '" + layer.Name + "' clip").c_str())) {
                    return nullptr;
                }
            }
            if (!layer.ReferencePoseClipRef.empty()) {
                if (!addClipEntry(layer.ReferencePoseClipRef, cl.ReferencePoseClipIndex, ("Layer '" + layer.Name + "' referencePose").c_str())) {
                    return nullptr;
                }
            }
            if (cl.Mode == AnimationLayerMode::Additive) {
                cl.ReferencePose.Resize(boneCount);
                if (cl.ReferencePoseClipIndex >= 0) {
                    const auto& refEntry = prog->Clips[static_cast<size_t>(cl.ReferencePoseClipIndex)];
                    if (!refEntry.Clip->SamplePosePrebound(0.0f, *rig, refEntry.BoneToChannel, prog->BindPoseTransforms, cl.ReferencePose, false)) {
                        return fail("Layer '" + layer.Name + "' failed sampling additive ReferencePose");
                    }
                } else {
                    cl.ReferencePose.InitFromSkeletonBindPose(*rig);
                }
                for (size_t b = 0; b < boneCount; ++b) {
                    const auto& s = cl.ReferencePose.Transforms[b].Scale;
                    if (!std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.z) ||
                        std::abs(s.x) < 1e-5f || std::abs(s.y) < 1e-5f || std::abs(s.z) < 1e-5f) {
                        return fail("Layer '" + layer.Name + "' additive ReferencePose has near-zero scale on bone '" + rig->GetBones()[b].Name + "'");
                    }
                }
            }

            const uint32_t lIdx = static_cast<uint32_t>(prog->Layers.size());
            prog->LayerLookup[cl.Id] = lIdx;
            prog->LayerLookup[cl.Name] = lIdx;
            prog->Layers.push_back(std::move(cl));
        }

        // Compile One-Shot Actions.
        for (const auto& action : definition.Actions) {
            CompiledAction ca;
            ca.Id = action.Id;
            ca.Name = action.Name;
            ca.Priority = action.Priority;
            ca.FadeInSeconds = std::max(0.0f, action.FadeInSeconds);
            ca.FadeOutSeconds = std::max(0.0f, action.FadeOutSeconds);
            ca.FadeMode = action.FadeMode;
            ca.SpeedMultiplier = std::max(0.0f, action.SpeedMultiplier);
            ca.EmitGameplayEvents = action.EmitGameplayEvents;

            if (!addClipEntry(action.ClipRef, ca.ClipIndex, ("Action '" + action.Name + "'").c_str()) || ca.ClipIndex < 0) {
                return nullptr;
            }
            if (!action.LayerId.empty()) {
                auto lit = prog->LayerLookup.find(action.LayerId);
                if (lit == prog->LayerLookup.end()) return fail("Action '" + action.Name + "' LayerId not found");
                ca.LayerSlot = static_cast<int32_t>(lit->second);
                ca.MaskIndex = prog->Layers[lit->second].MaskIndex;
            } else {
                prog->HasImplicitActionSlot = true;
                ca.LayerSlot = static_cast<int32_t>(prog->Layers.size());
            }
            if (!action.MaskId.empty()) {
                auto mit = prog->MaskLookup.find(action.MaskId);
                if (mit == prog->MaskLookup.end()) return fail("Action '" + action.Name + "' MaskId not found");
                ca.MaskIndex = static_cast<int32_t>(mit->second);
            }

            const uint32_t aIdx = static_cast<uint32_t>(prog->Actions.size());
            prog->ActionLookup[ca.Id] = aIdx;
            prog->ActionLookup[ca.Name] = aIdx;
            prog->Actions.push_back(std::move(ca));
        }

        // Now Clips vector cannot relocate anymore: populate stable pointers into Clips[i].BoneToChannel.
        for (auto& state : prog->States) {
            state.PointChannelMaps.clear();
            state.PointChannelMaps.reserve(state.PointClipIndices.size());
            for (int32_t clipIdx : state.PointClipIndices) {
                state.PointChannelMaps.push_back(&prog->Clips[static_cast<size_t>(clipIdx)].BoneToChannel);
            }
        }

        // Build unified program-wide custom float curve table & cursor capacity metadata.
        for (auto& clipEntry : prog->Clips) {
            if (!clipEntry.Clip) continue;
            prog->MaxClipChannels = std::max(prog->MaxClipChannels, clipEntry.Clip->GetChannelCount());
            const auto& curves = clipEntry.Clip->GetCurves();
            prog->MaxClipCurves = std::max(prog->MaxClipCurves, curves.size());
            clipEntry.CurveToProgramCurve.resize(curves.size(), -1);
            for (size_t c = 0; c < curves.size(); ++c) {
                const std::string& curveName = curves[c].Name;
                if (curveName.empty()) continue;
                auto it = prog->CurveLookup.find(curveName);
                if (it == prog->CurveLookup.end()) {
                    const uint32_t newIdx = static_cast<uint32_t>(prog->CurveNames.size());
                    prog->CurveLookup.emplace(curveName, newIdx);
                    prog->CurveNames.push_back(curveName);
                    clipEntry.CurveToProgramCurve[c] = static_cast<int32_t>(newIdx);
                } else {
                    clipEntry.CurveToProgramCurve[c] = static_cast<int32_t>(it->second);
                }
            }
        }

        // Lower FSM + BlendSpaces + Inertializer + Ordered Layers/Actions into Pose Graph Bytecode (Ops[]).
        constexpr uint16_t kInvalidReg = 0xFFFFu;
        uint16_t nextVReg = 0;
        const uint16_t vAcc = nextVReg++;
        const uint16_t vBaseTarget = nextVReg++;

        auto stateOpKind = [](AnimationNodeType nt) {
            switch (nt) {
                case AnimationNodeType::BlendSpace1D: return CompiledPoseOpKind::SampleBlendSpace1D;
                case AnimationNodeType::BlendSpace2D: return CompiledPoseOpKind::SampleBlendSpace2D;
                case AnimationNodeType::MotionMatching: return CompiledPoseOpKind::MotionMatch;
                case AnimationNodeType::Clip:
                default: return CompiledPoseOpKind::SampleClip;
            }
        };

        for (size_t sIdx = 0; sIdx < prog->States.size(); ++sIdx) {
            CompiledPoseOp op;
            op.Kind = stateOpKind(prog->States[sIdx].NodeType);
            op.DstReg = vAcc;
            op.SrcRegA = kInvalidReg;
            op.SrcRegB = kInvalidReg;
            op.DataIndex = static_cast<int32_t>(sIdx);
            op.MaxLOD = 255;
            op.Flags = PoseOpFlag_BaseSource | PoseOpFlag_RootMotionComp;
            prog->Ops.push_back(op);
        }

        for (size_t sIdx = 0; sIdx < prog->States.size(); ++sIdx) {
            CompiledPoseOp op;
            op.Kind = stateOpKind(prog->States[sIdx].NodeType);
            op.DstReg = vBaseTarget;
            op.SrcRegA = kInvalidReg;
            op.SrcRegB = kInvalidReg;
            op.DataIndex = static_cast<int32_t>(sIdx);
            op.MaxLOD = 255;
            op.Flags = PoseOpFlag_BaseTarget | PoseOpFlag_RootMotionComp;
            prog->Ops.push_back(op);
        }

        {
            CompiledPoseOp blendBase;
            blendBase.Kind = CompiledPoseOpKind::BlendTwoPoses;
            blendBase.DstReg = vAcc;
            blendBase.SrcRegA = vAcc;
            blendBase.SrcRegB = vBaseTarget;
            blendBase.DataIndex = -1;
            blendBase.MaxLOD = 255;
            blendBase.Flags = PoseOpFlag_BaseSource | PoseOpFlag_BaseTarget;
            prog->Ops.push_back(blendBase);
        }

        {
            CompiledPoseOp inertOp;
            inertOp.Kind = CompiledPoseOpKind::ApplyInertialization;
            inertOp.DstReg = vAcc;
            inertOp.SrcRegA = vAcc;
            inertOp.SrcRegB = kInvalidReg;
            inertOp.DataIndex = -1;
            inertOp.MaxLOD = 255;
            prog->Ops.push_back(inertOp);
        }

        const size_t slotCount = prog->Layers.size() + (prog->HasImplicitActionSlot ? 1 : 0);
        for (size_t slotIdx = 0; slotIdx < slotCount; ++slotIdx) {
            const bool isCompiledLayer = (slotIdx < prog->Layers.size());
            const bool hasCont = isCompiledLayer && (prog->Layers[slotIdx].ClipIndex >= 0);
            bool hasActions = false;
            for (const auto& action : prog->Actions) {
                if (action.LayerSlot == static_cast<int32_t>(slotIdx)) {
                    hasActions = true;
                    break;
                }
            }
            if (!hasCont && !hasActions) continue;

            const uint8_t layerMaxLOD = isCompiledLayer ? prog->Layers[slotIdx].MaxLOD : 255;
            const int32_t layerMaskIndex = isCompiledLayer ? prog->Layers[slotIdx].MaskIndex : -1;
            const CompiledPoseOpKind blendKind = (isCompiledLayer && prog->Layers[slotIdx].Mode == AnimationLayerMode::Additive)
                ? CompiledPoseOpKind::BlendLayerAdditive
                : CompiledPoseOpKind::BlendLayerOverride;

            const uint16_t vLayerPose = nextVReg++;
            if (hasCont) {
                CompiledPoseOp sampleCont;
                sampleCont.Kind = CompiledPoseOpKind::SampleClip;
                sampleCont.DstReg = vLayerPose;
                sampleCont.SrcRegA = kInvalidReg;
                sampleCont.SrcRegB = kInvalidReg;
                sampleCont.DataIndex = static_cast<int32_t>(slotIdx);
                sampleCont.MaskIndex = layerMaskIndex;
                sampleCont.MaxLOD = layerMaxLOD;
                sampleCont.Flags = PoseOpFlag_LayerContinuous;
                prog->Ops.push_back(sampleCont);
            }

            if (hasActions) {
                if (hasCont) {
                    const uint16_t vActionTmp = nextVReg++;
                    CompiledPoseOp sampleAct;
                    sampleAct.Kind = CompiledPoseOpKind::SampleClip;
                    sampleAct.DstReg = vActionTmp;
                    sampleAct.SrcRegA = kInvalidReg;
                    sampleAct.SrcRegB = kInvalidReg;
                    sampleAct.DataIndex = static_cast<int32_t>(slotIdx);
                    sampleAct.MaskIndex = layerMaskIndex;
                    sampleAct.MaxLOD = layerMaxLOD;
                    sampleAct.Flags = PoseOpFlag_LayerAction;
                    prog->Ops.push_back(sampleAct);

                    CompiledPoseOp composeAct;
                    composeAct.Kind = CompiledPoseOpKind::BlendTwoPoses;
                    composeAct.DstReg = vLayerPose;
                    composeAct.SrcRegA = vLayerPose;
                    composeAct.SrcRegB = vActionTmp;
                    composeAct.DataIndex = static_cast<int32_t>(slotIdx);
                    composeAct.MaskIndex = layerMaskIndex;
                    composeAct.MaxLOD = layerMaxLOD;
                    composeAct.Flags = PoseOpFlag_ComposeSlotAction;
                    prog->Ops.push_back(composeAct);
                } else {
                    CompiledPoseOp sampleAct;
                    sampleAct.Kind = CompiledPoseOpKind::SampleClip;
                    sampleAct.DstReg = vLayerPose;
                    sampleAct.SrcRegA = kInvalidReg;
                    sampleAct.SrcRegB = kInvalidReg;
                    sampleAct.DataIndex = static_cast<int32_t>(slotIdx);
                    sampleAct.MaskIndex = layerMaskIndex;
                    sampleAct.MaxLOD = isCompiledLayer ? layerMaxLOD : 255;
                    sampleAct.Flags = PoseOpFlag_LayerAction;
                    prog->Ops.push_back(sampleAct);
                }
            }

            CompiledPoseOp blendLayer;
            blendLayer.Kind = blendKind;
            blendLayer.DstReg = vAcc;
            blendLayer.SrcRegA = vAcc;
            blendLayer.SrcRegB = vLayerPose;
            blendLayer.DataIndex = static_cast<int32_t>(slotIdx);
            blendLayer.MaskIndex = layerMaskIndex;
            blendLayer.MaxLOD = layerMaxLOD;
            prog->Ops.push_back(blendLayer);
        }

        for (size_t nIdx = 0; nIdx < definition.PoseGraphNodes.size(); ++nIdx) {
            const auto& node = definition.PoseGraphNodes[nIdx];
            if (node.NodeType == "ApplyLocalBoneOverride" || node.NodeType == "LocalBoneOverride") {
                CompiledPoseOp overrideOp;
                overrideOp.Kind = CompiledPoseOpKind::ApplyLocalBoneOverride;
                overrideOp.DstReg = vAcc;
                overrideOp.SrcRegA = vAcc;
                overrideOp.SrcRegB = kInvalidReg;
                overrideOp.DataIndex = static_cast<int32_t>(nIdx);
                overrideOp.MaxLOD = node.MaxLOD;
                prog->Ops.push_back(overrideOp);
            } else if (node.NodeType == "RuntimeRetarget") {
                CompiledRuntimeRetargetNode rtNode;
                rtNode.Name = node.Name;
                rtNode.TargetRef = node.TargetRef;
                rtNode.MaxLOD = node.MaxLOD;
                if (extras) {
                    if (auto it = extras->RuntimeRetargetTables.find(node.TargetRef);
                        it != extras->RuntimeRetargetTables.end()) {
                        rtNode.Table = it->second;
                    } else if (auto itN = extras->RuntimeRetargetTables.find(node.Name);
                               itN != extras->RuntimeRetargetTables.end()) {
                        rtNode.Table = itN->second;
                    }
                    if (auto clipIt = extras->RetargetSourceClips.find(node.TargetRef);
                        clipIt != extras->RetargetSourceClips.end()) {
                        rtNode.SourceClip = clipIt->second;
                    } else if (auto clipItN = extras->RetargetSourceClips.find(node.Name);
                               clipItN != extras->RetargetSourceClips.end()) {
                        rtNode.SourceClip = clipItN->second;
                    }
                    if (rtNode.Table && rtNode.Table->GetSourceRig() && rtNode.SourceClip) {
                        rtNode.SourceClip->BuildBoneChannelMap(*rtNode.Table->GetSourceRig(), rtNode.SourceBoneToChannel);
                    }
                }
                const int32_t rtIdx = static_cast<int32_t>(prog->RuntimeRetargetNodes.size());
                prog->RuntimeRetargetNodes.push_back(std::move(rtNode));

                CompiledPoseOp rtOp;
                rtOp.Kind = CompiledPoseOpKind::RuntimeRetarget;
                rtOp.DstReg = vAcc;
                rtOp.SrcRegA = vAcc;
                rtOp.SrcRegB = kInvalidReg;
                rtOp.DataIndex = rtIdx;
                rtOp.MaxLOD = node.MaxLOD;
                prog->Ops.push_back(rtOp);
            }
        }

        {
            CompiledPoseOp outOp;
            outOp.Kind = CompiledPoseOpKind::OutputPose;
            outOp.DstReg = vAcc;
            outOp.SrcRegA = vAcc;
            outOp.SrcRegB = kInvalidReg;
            outOp.DataIndex = -1;
            outOp.MaxLOD = 255;
            prog->Ops.push_back(outOp);
        }

        prog->VirtualRegisterCount = nextVReg;
        prog->RequiredPoseRegisters = std::max<uint32_t>(2u, AllocatePoseRegistersLinearScan(prog->Ops, nextVReg));

        return prog;
    }

    void AnimatorInstanceState::CaptureSnapshot(AnimatorStateSnapshot& outSnapshot) const {
        outSnapshot = AnimatorStateSnapshot{};
        if (!m_Program) return;

        outSnapshot.ProgramSemanticRevision = m_Program->SemanticRevision;
        outSnapshot.CurrentStateName = GetCurrentStateName();
        if (m_IsTransitioning && m_TargetStateIndex >= 0 && static_cast<size_t>(m_TargetStateIndex) < m_Program->States.size()) {
            outSnapshot.TargetStateName = m_Program->States[static_cast<size_t>(m_TargetStateIndex)].Name;
        }
        outSnapshot.NormalizedPhase = static_cast<float>(WrapPhase01(m_CurrentPhase));
        outSnapshot.StateTimeSeconds = static_cast<float>(m_CurrentTime);
        outSnapshot.IsTransitioning = m_IsTransitioning;
        outSnapshot.TransitionProgress = GetTransitionProgress();
        outSnapshot.BlendMode = m_Inertializer.Active ? TransitionBlendMode::Inertialize : TransitionBlendMode::Crossfade;
        outSnapshot.Inertializing = m_Inertializer.Active && (m_Inertializer.Elapsed < m_Inertializer.Duration);
        outSnapshot.ActiveOpCount = m_LastActiveOpCount;
        outSnapshot.PrunedOpCount = m_LastPrunedOpCount;
        outSnapshot.RequiredPoseRegisters = m_Program->RequiredPoseRegisters;
        outSnapshot.Generation = m_Generation;

        const size_t curveCount = std::min(m_Program->CurveNames.size(), m_FinalCurves.size());
        outSnapshot.ActiveCurves.reserve(curveCount);
        for (size_t c = 0; c < curveCount; ++c) {
            outSnapshot.ActiveCurves.emplace_back(m_Program->CurveNames[c], m_FinalCurves[c]);
        }

        outSnapshot.CurrentStateIndex = m_CurrentStateIndex;
        outSnapshot.CurrentPhase = m_CurrentPhase;
        outSnapshot.CurrentTime = m_CurrentTime;
        outSnapshot.TargetStateIndex = m_TargetStateIndex;
        outSnapshot.TargetPhase = m_TargetPhase;
        outSnapshot.TargetTime = m_TargetTime;
        outSnapshot.TransitionDuration = m_TransitionDuration;
        outSnapshot.TransitionElapsed = m_TransitionElapsed;
        outSnapshot.ActiveTransitionPriority = m_ActiveTransitionPriority;
        outSnapshot.FloatValues = m_FloatValues;
        outSnapshot.SmoothedFloatValues = m_SmoothedFloatValues;
        outSnapshot.IntValues = m_IntValues;
        outSnapshot.BoolValues = m_BoolValues;

        outSnapshot.LayerContinuousTimes.resize(m_LayerStates.size(), 0.0);
        for (size_t i = 0; i < m_LayerStates.size(); ++i) {
            const auto& slot = m_LayerStates[i];
            outSnapshot.LayerContinuousTimes[i] = slot.ContinuousTime;
            if (slot.Action.Active && slot.Action.ActionIndex >= 0 &&
                static_cast<size_t>(slot.Action.ActionIndex) < m_Program->Actions.size()) {
                outSnapshot.ActiveActions.push_back(m_Program->Actions[static_cast<size_t>(slot.Action.ActionIndex)].Name);
                AnimatorStateSnapshot::ActiveActionSnapshot aSnap;
                aSnap.LayerSlot = static_cast<int32_t>(i);
                aSnap.ActionIndex = slot.Action.ActionIndex;
                aSnap.Elapsed = slot.Action.Elapsed;
                aSnap.FadeOutElapsed = slot.Action.FadeOutElapsed;
                aSnap.BlendStartWeight = slot.Action.BlendStartWeight;
                aSnap.ClipTime = slot.Action.ClipTime;
                aSnap.FadingOut = slot.Action.FadingOut;
                aSnap.Priority = slot.Action.Priority;
                outSnapshot.ActiveActionStates.push_back(aSnap);
            }
        }
    }

    bool AnimatorInstanceState::RestoreSnapshot(const AnimatorStateSnapshot& snapshot,
                                                bool inertializeSnap,
                                                float inertializeDuration) {
        if (!m_Program || !m_Program->Rig) return false;
        if (snapshot.ProgramSemanticRevision != 0 && snapshot.ProgramSemanticRevision != m_Program->SemanticRevision) {
            return false;
        }
        if (snapshot.FloatValues.size() != m_FloatValues.size() ||
            snapshot.SmoothedFloatValues.size() != m_SmoothedFloatValues.size() ||
            snapshot.IntValues.size() != m_IntValues.size() ||
            snapshot.BoolValues.size() != m_BoolValues.size() ||
            snapshot.LayerContinuousTimes.size() != m_LayerStates.size()) {
            return false;
        }

        const size_t boneCount = m_Program->Rig->GetBoneCount();
        const size_t curveCount = m_Program->CurveNames.size();
        static thread_local PoseEvalScratch t_RestoreScratch;
        t_RestoreScratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                                        static_cast<uint32_t>(boneCount),
                                        static_cast<uint32_t>(curveCount),
                                        std::max<size_t>(1u, m_Program->Ops.size()));

        const bool captureInertial = inertializeSnap && std::isfinite(inertializeDuration) && inertializeDuration > 1e-5f;
        if (captureInertial) {
            for (size_t b = 0; b < boneCount; ++b) {
                t_RestoreScratch.Registers[0].Pose.Transforms[b] = m_FinalLocalPose.Transforms[b];
            }
            for (size_t c = 0; c < curveCount; ++c) {
                t_RestoreScratch.Registers[0].Curves[c] = m_FinalCurves[c];
            }
        }

        m_FloatValues = snapshot.FloatValues;
        m_SmoothedFloatValues = snapshot.SmoothedFloatValues;
        m_IntValues = snapshot.IntValues;
        m_BoolValues = snapshot.BoolValues;
        std::fill(m_TriggerFlags.begin(), m_TriggerFlags.end(), uint8_t(0));

        m_CurrentStateIndex = snapshot.CurrentStateIndex;
        m_CurrentPhase = snapshot.CurrentPhase;
        m_CurrentTime = snapshot.CurrentTime;
        m_BasePlaybackId = ++m_NextPlaybackId;
        m_BaseEmitZeroPending = false;
        m_IsTransitioning = snapshot.IsTransitioning;
        m_TargetStateIndex = snapshot.TargetStateIndex;
        m_TargetPhase = snapshot.TargetPhase;
        m_TargetTime = snapshot.TargetTime;
        m_TargetPlaybackId = ++m_NextPlaybackId;
        m_TargetEmitZeroPending = false;
        m_TransitionDuration = snapshot.TransitionDuration;
        m_TransitionElapsed = snapshot.TransitionElapsed;
        m_ActiveTransitionPriority = snapshot.ActiveTransitionPriority;
        m_InterruptedFadeActive = false;
        m_Inertializer.Active = false;
        m_Inertializer.Elapsed = 0.0f;

        for (size_t i = 0; i < m_LayerStates.size(); ++i) {
            auto& slot = m_LayerStates[i];
            slot.ContinuousTime = snapshot.LayerContinuousTimes[i];
            slot.ContinuousEmitZeroPending = false;
            slot.Action.Active = false;
            slot.Action.FadingOut = false;
            slot.Action.ActionIndex = -1;
            slot.Action.Handle = 0;
            slot.Action.HasInterruptedPose = false;
            slot.Action.ActionInertializer.Active = false;
            std::fill(slot.ContinuousChannelCursors.begin(), slot.ContinuousChannelCursors.end(), ChannelKeyCursor{});
            std::fill(slot.ContinuousCurveCursors.begin(), slot.ContinuousCurveCursors.end(), CurveKeyCursor{});
            std::fill(slot.ActionChannelCursors.begin(), slot.ActionChannelCursors.end(), ChannelKeyCursor{});
            std::fill(slot.ActionCurveCursors.begin(), slot.ActionCurveCursors.end(), CurveKeyCursor{});
        }
        for (const auto& aSnap : snapshot.ActiveActionStates) {
            if (aSnap.LayerSlot < 0 || static_cast<size_t>(aSnap.LayerSlot) >= m_LayerStates.size()) continue;
            if (aSnap.ActionIndex < 0 || static_cast<size_t>(aSnap.ActionIndex) >= m_Program->Actions.size()) continue;
            auto& actionSlot = m_LayerStates[static_cast<size_t>(aSnap.LayerSlot)].Action;
            actionSlot.Active = true;
            actionSlot.ActionIndex = aSnap.ActionIndex;
            actionSlot.Handle = ++m_NextPlaybackId;
            actionSlot.Generation = m_Generation + 1;
            actionSlot.Priority = aSnap.Priority;
            actionSlot.Elapsed = aSnap.Elapsed;
            actionSlot.FadeOutElapsed = aSnap.FadeOutElapsed;
            actionSlot.BlendStartWeight = aSnap.BlendStartWeight;
            actionSlot.ClipTime = aSnap.ClipTime;
            actionSlot.PlaybackId = actionSlot.Handle;
            actionSlot.EmitZeroPending = false;
            actionSlot.FadingOut = aSnap.FadingOut;
        }

        for (auto& ch : m_BaseSourceCursors.ChannelCursors) std::fill(ch.begin(), ch.end(), ChannelKeyCursor{});
        for (auto& cu : m_BaseSourceCursors.CurveCursors) std::fill(cu.begin(), cu.end(), CurveKeyCursor{});
        for (auto& ch : m_BaseTargetCursors.ChannelCursors) std::fill(ch.begin(), ch.end(), ChannelKeyCursor{});
        for (auto& cu : m_BaseTargetCursors.CurveCursors) std::fill(cu.begin(), cu.end(), CurveKeyCursor{});

        m_CommittedEvents.clear();
        m_EventsOverflowed = false;
        m_RootMotionDelta = {};
        ++m_Generation;

        if (captureInertial && m_CurrentStateIndex >= 0) {
            EvaluateCurrentPose();
            m_Inertializer.Active = true;
            m_Inertializer.Elapsed = 0.0f;
            m_Inertializer.Duration = inertializeDuration;
            const auto& oldPose = t_RestoreScratch.Registers[0].Pose;
            const auto& oldCurves = t_RestoreScratch.Registers[0].Curves;
            for (size_t b = 0; b < boneCount; ++b) {
                m_Inertializer.TransX0[b] = oldPose.Transforms[b].Translation - m_FinalLocalPose.Transforms[b].Translation;
                m_Inertializer.TransV0[b] = glm::vec3(0.0f);
                m_Inertializer.RotX0[b] = QuatLogDiff(oldPose.Transforms[b].Rotation, m_FinalLocalPose.Transforms[b].Rotation);
                m_Inertializer.RotV0[b] = glm::vec3(0.0f);
                m_Inertializer.ScaleX0[b] = oldPose.Transforms[b].Scale - m_FinalLocalPose.Transforms[b].Scale;
                m_Inertializer.ScaleV0[b] = glm::vec3(0.0f);
            }
            for (size_t c = 0; c < curveCount; ++c) {
                m_Inertializer.CurveX0[c] = oldCurves[c] - m_FinalCurves[c];
                m_Inertializer.CurveV0[c] = 0.0f;
            }
        }

        EvaluateCurrentPose();
        return true;
    }

    AnimatorStateSnapshot AnimatorInstanceState::CaptureDebugSnapshot() const {
        AnimatorStateSnapshot snapshot;
        CaptureSnapshot(snapshot);
        return snapshot;
    }


} // namespace Kite
