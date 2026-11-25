#include <Axle/CompiledControllerProgram.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>

namespace Axle {

    namespace {
        constexpr double kEps = 1e-6;
        constexpr float kPi = 3.14159265358979323846f;

        double WrapPhase01(double phase) {
            double r = std::fmod(phase, 1.0);
            if (r < 0.0) r += 1.0;
            return r;
        }

        float ExtractYawY(const glm::quat& qIn) {
            const glm::quat q = glm::normalize(qIn);
            // Project local +Z forward vector onto XZ plane (Axle +Y up, +Z forward convention).
            const glm::vec3 fwd = q * glm::vec3(0.0f, 0.0f, 1.0f);
            if (std::abs(fwd.x) + std::abs(fwd.z) < 1e-5f) return 0.0f;
            return std::atan2(fwd.x, fwd.z);
        }

        float WrapAnglePi(float angle) {
            while (angle > kPi) angle -= 2.0f * kPi;
            while (angle < -kPi) angle += 2.0f * kPi;
            return angle;
        }

        glm::quat RemoveYawFromQuat(const glm::quat& qIn, const glm::quat& bindRot) {
            const float yaw = ExtractYawY(qIn) - ExtractYawY(bindRot);
            const glm::quat invYaw = glm::angleAxis(-yaw, glm::vec3(0.0f, 1.0f, 0.0f));
            return glm::normalize(invYaw * glm::normalize(qIn));
        }

        bool IsUnconditionalZeroCycleSelfOrLoop(const CompiledTransition& t) {
            if (t.CrossfadeSeconds > 1e-5f || t.HasExitTime) return false;
            if (!t.IsAnyState && t.FromStateIndex != t.ToStateIndex) return false;
            if (t.IsAnyState && !t.CanTransitionToSelf) return false;
            if (t.ConditionGroups.empty()) return true;
            for (const auto& group : t.ConditionGroups) {
                if (group.empty()) return true;
                bool allAlwaysTrue = true;
                for (const auto& c : group) {
                    if (c.Operator != ConditionOperator::AlwaysTrue) {
                        allAlwaysTrue = false;
                        break;
                    }
                }
                if (allAlwaysTrue) return true;
            }
            return false;
        }

        struct ProgramCacheKey {
            std::string AssetKey;
            uint64_t SemanticRevision = 0;
            std::string RigSignature;

            bool operator==(const ProgramCacheKey& other) const {
                return SemanticRevision == other.SemanticRevision &&
                       AssetKey == other.AssetKey &&
                       RigSignature == other.RigSignature;
            }
        };

        struct ProgramCacheKeyHash {
            size_t operator()(const ProgramCacheKey& k) const {
                const size_t h1 = std::hash<std::string>{}(k.AssetKey);
                const size_t h2 = std::hash<uint64_t>{}(k.SemanticRevision);
                const size_t h3 = std::hash<std::string>{}(k.RigSignature);
                return h1 ^ (h2 * 1099511628211ULL) ^ (h3 * 14695981039346656037ULL);
            }
        };

        struct CacheStorage {
            std::mutex Mutex;
            std::unordered_map<ProgramCacheKey, std::weak_ptr<const CompiledControllerProgram>, ProgramCacheKeyHash> Entries;
        };

        CacheStorage& GetProgramCacheStorage() {
            static CacheStorage s_Storage;
            return s_Storage;
        }
    } // namespace

    // =========================================================================
    // CompiledControllerProgram
    // =========================================================================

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

    std::shared_ptr<const CompiledControllerProgram> CompiledControllerProgram::Compile(
        const AnimatorControllerDefinition& definition,
        std::shared_ptr<const Skeleton> rig,
        const std::unordered_map<std::string, std::shared_ptr<const AnimationClip>>& resolvedClips,
        std::string* diagnostic) {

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
            return fail("A valid compatible rig (1..128 joints) is required to compile controller");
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

        return prog;
    }

    // =========================================================================
    // AnimatorInstanceState
    // =========================================================================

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
        m_CommittedEvents.clear();
        m_EventsOverflowed = false;
        m_RootMotionDelta = {};
        m_AdditiveScaleClampWarning = false;

        if (!m_Program || !m_Program->Rig) {
            m_CurrentStateIndex = -1;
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
        m_FinalLocalPose.Resize(boneCount);
        m_ScratchSourcePose.Resize(boneCount);
        m_ScratchTargetPose.Resize(boneCount);
        m_ScratchInterruptedBasePose.Resize(boneCount);
        m_ScratchLayerPose.Resize(boneCount);
        m_ScratchActionPose.Resize(boneCount);
        for (auto& p : m_ScratchBlendPoses) {
            p.Resize(boneCount);
        }
        m_ScratchGlobalTemp.assign(boneCount, glm::mat4(1.0f));
        m_GlobalMatrices.assign(boneCount, glm::mat4(1.0f));
        m_SkinningMatrices.assign(boneCount, glm::mat4(1.0f));
        m_CommittedEvents.reserve(MaxQueuedEventsPerTick);

        const size_t slotCount = m_Program->Layers.size() + (m_Program->HasImplicitActionSlot ? 1 : 0);
        m_LayerStates.resize(slotCount);
        for (auto& slot : m_LayerStates) {
            slot.Action.InterruptedPose.Resize(boneCount);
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

        for (auto& slot : m_LayerStates) {
            slot.ContinuousTime = 0.0;
            slot.ContinuousPlaybackId = ++m_NextPlaybackId;
            slot.ContinuousEmitZeroPending = true;
            slot.Action.Active = false;
            slot.Action.FadingOut = false;
            slot.Action.ActionIndex = -1;
            slot.Action.Handle = 0;
            slot.Action.HasInterruptedPose = false;
        }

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
            copy.m_ScratchInterruptedBasePose = m_ScratchInterruptedBasePose;
        }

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

        auto& slot = m_LayerStates[static_cast<size_t>(action.LayerSlot)].Action;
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
            // Snapshot current action pose into pre-allocated InterruptedPose buffer.
            const auto& oldAction = m_Program->Actions[static_cast<size_t>(slot.ActionIndex)];
            const auto& oldClipEntry = m_Program->Clips[static_cast<size_t>(oldAction.ClipIndex)];
            oldClipEntry.Clip->SamplePosePrebound(static_cast<float>(slot.ClipTime), *m_Program->Rig,
                                                  oldClipEntry.BoneToChannel, m_Program->BindPoseTransforms,
                                                  slot.InterruptedPose, false);
            slot.HasInterruptedPose = (action.FadeInSeconds > 1e-5f);
            slot.InterruptedFadeElapsed = 0.0f;
            slot.InterruptedFadeDuration = action.FadeInSeconds;
        } else {
            slot.HasInterruptedPose = false;
            slot.InterruptedFadeElapsed = 0.0f;
            slot.InterruptedFadeDuration = 0.0f;
        }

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
                } else {
                    float curWeight = 1.0f;
                    if (action.FadeInSeconds > 1e-5f && slot.Elapsed < action.FadeInSeconds) {
                        curWeight = std::clamp(slot.Elapsed / action.FadeInSeconds, 0.0f, 1.0f);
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
        return 1.0f;
    }

    int32_t AnimatorInstanceState::GetStateDominantClipIndex(int32_t stateIndex, bool useSmoothed) const {
        if (!m_Program || stateIndex < 0 || static_cast<size_t>(stateIndex) >= m_Program->States.size()) return -1;
        const auto& s = m_Program->States[static_cast<size_t>(stateIndex)];
        if (s.NodeType == AnimationNodeType::Clip) return s.ClipIndex;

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

    bool AnimatorInstanceState::CheckAndStartTransition(bool allowInterruption) {
        if (!m_Program || m_CurrentStateIndex < 0) return false;
        if (m_IsTransitioning && !allowInterruption) return false;

        const int32_t activeCheckState = m_IsTransitioning ? m_TargetStateIndex : m_CurrentStateIndex;
        if (activeCheckState < 0 || static_cast<size_t>(activeCheckState) >= m_Program->States.size()) return false;
        const auto& curState = m_Program->States[static_cast<size_t>(activeCheckState)];
        const double activePhase = m_IsTransitioning ? m_TargetPhase : m_CurrentPhase;

        for (size_t tIdx : m_Program->SortedTransitionOrder) {
            const auto& t = m_Program->Transitions[tIdx];

            if (m_IsTransitioning) {
                if (!t.AllowInterruption || t.Priority <= m_ActiveTransitionPriority) continue;
            }

            if (t.IsAnyState) {
                if (!t.CanTransitionToSelf && t.ToStateIndex == activeCheckState) continue;
            } else {
                if (t.FromStateIndex != activeCheckState) continue;
            }

            if (t.HasExitTime) {
                const double threshold = std::clamp(static_cast<double>(t.ExitPhase), 0.0, 1.0);
                if (curState.Loop) {
                    const double nearestCycle = std::round(activePhase - threshold);
                    if (nearestCycle < 0.0 || std::abs(activePhase - (nearestCycle + threshold)) > 1e-5) continue;
                } else if (activePhase + 1e-5 < threshold) {
                    continue;
                }
            }

            int32_t winningGroup = -1;
            if (!EvaluateTransition(static_cast<int32_t>(tIdx), winningGroup)) continue;

            // Consume triggers ONLY from the winning condition group on commit!
            if (winningGroup >= 0 && static_cast<size_t>(winningGroup) < t.ConditionGroups.size()) {
                for (const auto& cond : t.ConditionGroups[static_cast<size_t>(winningGroup)]) {
                    if (cond.Operator == ConditionOperator::Triggered && cond.ParameterIndex >= 0) {
                        const uint32_t slot = m_Program->Parameters[static_cast<size_t>(cond.ParameterIndex)].TypedSlotIndex;
                        m_TriggerFlags[slot] = 0;
                    }
                }
            }

            if (m_IsTransitioning) {
                // Capture current blended pose for smooth uninterrupted handoff.
                SampleStatePoseZeroAlloc(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, m_ScratchSourcePose);
                SampleStatePoseZeroAlloc(m_TargetStateIndex, m_TargetPhase, m_TargetTime, m_ScratchTargetPose);
                AnimationPose::BlendInPlace(m_ScratchSourcePose, m_ScratchTargetPose, GetTransitionProgress(), m_ScratchInterruptedBasePose);
                m_InterruptedFadeActive = (t.CrossfadeSeconds > 0.0f);
            } else {
                m_InterruptedFadeActive = false;
            }

            if (t.CrossfadeSeconds <= 0.0f) {
                m_CurrentStateIndex = t.ToStateIndex;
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
                m_ActiveTransitionPriority = -2147483647;
                m_InterruptedFadeActive = false;
            } else {
                if (m_IsTransitioning) {
                    // Preserve old target as outgoing fallback while m_InterruptedFadeActive holds blended snapshot.
                    m_CurrentStateIndex = m_TargetStateIndex;
                    m_CurrentPhase = m_TargetPhase;
                    m_CurrentTime = m_TargetTime;
                    m_BasePlaybackId = m_TargetPlaybackId;
                    m_BaseEmitZeroPending = false;
                }
                m_IsTransitioning = true;
                m_TargetStateIndex = t.ToStateIndex;
                m_TargetPhase = 0.0;
                m_TargetTime = 0.0;
                m_TargetPlaybackId = ++m_NextPlaybackId;
                m_TargetEmitZeroPending = true;
                m_TransitionDuration = t.CrossfadeSeconds;
                m_TransitionElapsed = 0.0f;
                m_ActiveTransitionPriority = t.Priority;
            }
            return true;
        }
        return false;
    }

    float AnimatorInstanceState::FindNextExitGateDt(float maxDt) const {
        if (!m_Program || m_CurrentStateIndex < 0) return maxDt;
        const auto& curState = m_Program->States[static_cast<size_t>(m_CurrentStateIndex)];
        const float effDur = GetStateEffectiveDuration(m_CurrentStateIndex, true);
        const float effSpeed = std::max(0.0f, curState.SpeedMultiplier);
        if (effDur <= 1e-5f || effSpeed <= 1e-6f) return maxDt;

        float minDt = maxDt;
        const double phaseRate = static_cast<double>(effSpeed) / static_cast<double>(effDur);

        for (size_t tIdx : m_Program->SortedTransitionOrder) {
            const auto& t = m_Program->Transitions[tIdx];
            if (t.IsAnyState) {
                if (!t.CanTransitionToSelf && t.ToStateIndex == m_CurrentStateIndex) continue;
            } else {
                if (t.FromStateIndex != m_CurrentStateIndex) continue;
            }
            if (!t.HasExitTime) continue;

            int32_t winningGroup = -1;
            if (!EvaluateTransition(static_cast<int32_t>(tIdx), winningGroup)) continue;

            const double threshold = std::clamp(static_cast<double>(t.ExitPhase), 0.0, 1.0);
            double dtGate = std::numeric_limits<double>::infinity();
            if (curState.Loop) {
                const double frac = WrapPhase01(m_CurrentPhase);
                if (frac < threshold - 1e-5) {
                    dtGate = (threshold - frac) / phaseRate;
                } else if (threshold > 1e-4) {
                    dtGate = (1.0 - frac + threshold) / phaseRate;
                }
            } else if (m_CurrentPhase < threshold - 1e-5) {
                dtGate = (threshold - m_CurrentPhase) / phaseRate;
            }

            if (dtGate > 1e-6 && dtGate < static_cast<double>(minDt)) {
                minDt = static_cast<float>(dtGate);
            }
        }
        return minDt;
    }

    void AnimatorInstanceState::SampleStatePoseZeroAlloc(int32_t stateIndex, double normalizedPhase, double elapsedTime, AnimationPose& outPose) const {
        if (!m_Program || !m_Program->Rig) return;
        const auto& rig = *m_Program->Rig;
        if (stateIndex < 0 || static_cast<size_t>(stateIndex) >= m_Program->States.size()) {
            outPose.InitFromSkeletonBindPose(rig);
            return;
        }
        const auto& s = m_Program->States[static_cast<size_t>(stateIndex)];
        auto getSmoothed = [&](int32_t idx) -> float {
            if (idx < 0) return 0.0f;
            return m_SmoothedFloatValues[m_Program->Parameters[static_cast<size_t>(idx)].TypedSlotIndex];
        };

        if (s.NodeType == AnimationNodeType::Clip && s.ClipIndex >= 0) {
            const auto& entry = m_Program->Clips[static_cast<size_t>(s.ClipIndex)];
            const float dur = std::max(0.0f, entry.Clip->GetDuration());
            const double tSample = s.Loop
                ? (WrapPhase01(normalizedPhase) * static_cast<double>(dur))
                : elapsedTime;
            entry.Clip->SamplePosePrebound(static_cast<float>(tSample), rig, entry.BoneToChannel,
                                           m_Program->BindPoseTransforms, outPose, s.Loop);
        } else if (s.NodeType == AnimationNodeType::BlendSpace1D && s.Blend1D) {
            // Note: SampleStatePoseZeroAlloc runs during runtime evaluation using member scratch array slots 0 and 1.
            auto& scratchArr = const_cast<std::array<AnimationPose, BlendSpace2D::MaxActiveSamples>&>(m_ScratchBlendPoses);
            const double sampleArg = s.Loop ? normalizedPhase : elapsedTime;
            s.Blend1D->SamplePoseScratch(getSmoothed(s.BlendParamXIndex), static_cast<float>(sampleArg), s.Loop,
                                         rig, s.PointChannelMaps, m_Program->BindPoseTransforms,
                                         scratchArr[0], scratchArr[1], outPose, s.Loop);
        } else if (s.NodeType == AnimationNodeType::BlendSpace2D && s.Blend2D) {
            auto& scratchArr = const_cast<std::array<AnimationPose, BlendSpace2D::MaxActiveSamples>&>(m_ScratchBlendPoses);
            const double sampleArg = s.Loop ? normalizedPhase : elapsedTime;
            s.Blend2D->SamplePoseScratch(glm::vec2(getSmoothed(s.BlendParamXIndex), getSmoothed(s.BlendParamYIndex)),
                                         static_cast<float>(sampleArg), s.Loop,
                                         rig, s.PointChannelMaps, m_Program->BindPoseTransforms,
                                         scratchArr.data(), scratchArr.size(), outPose, s.Loop);
        } else {
            outPose.InitFromSkeletonBindPose(rig);
        }
    }

    void AnimatorInstanceState::EmitClipEventsForSpan(int32_t clipIndex, double startTime, double advanceTime, bool loop,
                                                      bool includeZeroBoundary, uint64_t playbackId, uint32_t layerIndex,
                                                      float traversalOffset, bool fromAction) {
        if (!m_Program || clipIndex < 0 || static_cast<size_t>(clipIndex) >= m_Program->Clips.size()) return;
        const auto& entry = m_Program->Clips[static_cast<size_t>(clipIndex)];
        const auto& events = entry.Clip->GetEvents();
        if (events.empty() || advanceTime < 0.0) return;

        const double dur = std::max(0.0, static_cast<double>(entry.Clip->GetDuration()));
        auto pushEvent = [&](const AnimationEventDefinition& ev, uint32_t loopIdx) {
            if (m_CommittedEvents.size() >= MaxQueuedEventsPerTick) {
                m_EventsOverflowed = true;
                return;
            }
            m_CommittedEvents.push_back({
                ev.Id,
                ev.Name,
                ev.StringParam,
                ev.FloatParam,
                ev.IntParam,
                std::clamp(traversalOffset, 0.0f, 1.0f),
                layerIndex,
                loopIdx,
                playbackId,
                m_Generation,
                fromAction
            });
        };

        if (dur <= 1e-6) {
            if (includeZeroBoundary) {
                for (size_t idx : entry.SortedEventIndices) {
                    pushEvent(events[idx], 0u);
                }
            }
            return;
        }

        if (!loop) {
            const uint32_t loopIdx = 0;
            const double clampedStart = std::clamp(startTime, 0.0, dur);
            const double clampedEnd = std::clamp(startTime + advanceTime, 0.0, dur);
            for (size_t idx : entry.SortedEventIndices) {
                const double t = static_cast<double>(events[idx].Time);
                if (includeZeroBoundary && t <= 1e-6 && clampedStart <= 1e-6 && advanceTime > 0.0) {
                    pushEvent(events[idx], loopIdx);
                } else if (t > clampedStart && t <= clampedEnd && clampedEnd > clampedStart) {
                    pushEvent(events[idx], loopIdx);
                }
            }
            return;
        }

        const double oldT = std::max(0.0, startTime);
        const double newT = oldT + advanceTime;
        const uint32_t firstCycle = static_cast<uint32_t>(std::floor(oldT / dur));
        const uint32_t lastCycle = std::min(firstCycle + 15u, static_cast<uint32_t>(std::floor(newT / dur)));

        if (includeZeroBoundary && oldT == 0.0 && advanceTime > 0.0) {
            for (size_t idx : entry.SortedEventIndices) {
                if (events[idx].Time <= 1e-6f) {
                    pushEvent(events[idx], firstCycle);
                }
            }
        }

        // Exact continuous half-open traversal (oldT, newT]: outgoing terminal events on cycle c
        // always fire strictly before incoming time-zero events of cycle c + 1.
        for (uint32_t cycle = firstCycle; cycle <= lastCycle; ++cycle) {
            const double cycleStart = static_cast<double>(cycle) * dur;
            const double cycleEnd = cycleStart + dur;
            const double segA = std::max(0.0, oldT - cycleStart);
            const double segB = std::min(dur, newT - cycleStart);

            if (segB > segA) {
                for (size_t idx : entry.SortedEventIndices) {
                    const double t = static_cast<double>(events[idx].Time);
                    if (t > 1e-6 && t > segA && t <= segB) {
                        pushEvent(events[idx], cycle);
                    }
                }
            }

            if (oldT < cycleEnd && newT >= cycleEnd) {
                for (size_t idx : entry.SortedEventIndices) {
                    if (events[idx].Time <= 1e-6f) {
                        pushEvent(events[idx], cycle + 1u);
                    }
                }
            }
        }
    }

    void AnimatorInstanceState::AccumulateRootMotion(int32_t clipIndex, double startTime, double advanceTime, bool loop, float weight) {
        if (!m_Program || clipIndex < 0 || static_cast<size_t>(clipIndex) >= m_Program->Clips.size() || advanceTime <= 1e-6 || weight <= 1e-5f) {
            return;
        }
        const auto& entry = m_Program->Clips[static_cast<size_t>(clipIndex)];
        const auto& rm = entry.Clip->GetRootMotion();
        if (rm.Mode == RootMotionMode::None || entry.LocomotionBoneIndex < 0) return;

        const AnimationChannel* ch = nullptr;
        const int chIdx = (static_cast<size_t>(entry.LocomotionBoneIndex) < entry.BoneToChannel.size())
            ? entry.BoneToChannel[static_cast<size_t>(entry.LocomotionBoneIndex)]
            : -1;
        if (chIdx >= 0 && static_cast<size_t>(chIdx) < entry.Clip->GetChannels().size()) {
            ch = &entry.Clip->GetChannels()[static_cast<size_t>(chIdx)];
        }
        if (!ch) return;

        const double dur = std::max(0.0, static_cast<double>(entry.Clip->GetDuration()));
        if (dur <= 1e-6) return;

        auto sampleDeltaSegment = [&](double t0, double t1) {
            if (t1 <= t0 + 1e-6) return;
            const BoneTransform b0 = ch->EvaluateBoneTransform(static_cast<float>(t0), entry.LocomotionBindTransform);
            const BoneTransform b1 = ch->EvaluateBoneTransform(static_cast<float>(t1), entry.LocomotionBindTransform);
            if (rm.ExtractTranslationX) m_RootMotionDelta.LocalTranslation.x += (b1.Translation.x - b0.Translation.x) * weight;
            if (rm.ExtractTranslationZ) m_RootMotionDelta.LocalTranslation.z += (b1.Translation.z - b0.Translation.z) * weight;
            if (rm.ExtractYaw) {
                m_RootMotionDelta.YawRadians += WrapAnglePi(ExtractYawY(b1.Rotation) - ExtractYawY(b0.Rotation)) * weight;
            }
            m_RootMotionDelta.HasMotion = true;
        };

        if (!loop) {
            sampleDeltaSegment(std::clamp(startTime, 0.0, dur), std::clamp(startTime + advanceTime, 0.0, dur));
            return;
        }

        double rem = advanceTime;
        double localStart = std::fmod(std::max(0.0, startTime), dur);
        uint32_t guardLoops = 0;
        while (rem > 1e-6 && guardLoops < 16) {
            ++guardLoops;
            const double toEnd = dur - localStart;
            if (rem >= toEnd) {
                sampleDeltaSegment(localStart, dur);
                rem -= toEnd;
                localStart = 0.0;
            } else {
                sampleDeltaSegment(localStart, localStart + rem);
                rem = 0.0;
            }
        }
    }

    RootMotionDelta AnimatorInstanceState::ConsumeRootMotionDelta() {
        RootMotionDelta delta = m_RootMotionDelta;
        m_RootMotionDelta = {};
        return delta;
    }

    void AnimatorInstanceState::ComposeBaseAndLayersZeroAlloc() {
        if (!m_Program || !m_Program->Rig) return;
        const auto& rig = *m_Program->Rig;
        const size_t boneCount = rig.GetBoneCount();

        // 1. Base FSM Pose
        if (m_CurrentStateIndex < 0) {
            m_FinalLocalPose.InitFromSkeletonBindPose(rig);
        } else if (m_IsTransitioning && m_TargetStateIndex >= 0) {
            const float alpha = GetTransitionProgress();
            SampleStatePoseZeroAlloc(m_TargetStateIndex, m_TargetPhase, m_TargetTime, m_ScratchTargetPose);
            if (m_InterruptedFadeActive) {
                AnimationPose::BlendInPlace(m_ScratchInterruptedBasePose, m_ScratchTargetPose, alpha, m_FinalLocalPose);
            } else {
                SampleStatePoseZeroAlloc(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, m_ScratchSourcePose);
                AnimationPose::BlendInPlace(m_ScratchSourcePose, m_ScratchTargetPose, alpha, m_FinalLocalPose);
            }
        } else {
            SampleStatePoseZeroAlloc(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, m_FinalLocalPose);
        }

        // Compensate designated RootMotion axes in visual pose BEFORE applying additive/override layers.
        const int32_t dominantState = (m_IsTransitioning && GetTransitionProgress() >= 0.5f && m_TargetStateIndex >= 0)
            ? m_TargetStateIndex : m_CurrentStateIndex;
        const int32_t domClipIdx = GetStateDominantClipIndex(dominantState, true);
        if (domClipIdx >= 0) {
            const auto& entry = m_Program->Clips[static_cast<size_t>(domClipIdx)];
            const auto& rm = entry.Clip->GetRootMotion();
            if (rm.Mode != RootMotionMode::None && entry.LocomotionBoneIndex >= 0 &&
                static_cast<size_t>(entry.LocomotionBoneIndex) < boneCount) {
                auto& xf = m_FinalLocalPose.Transforms[static_cast<size_t>(entry.LocomotionBoneIndex)];
                if (rm.ExtractTranslationX) xf.Translation.x = entry.LocomotionBindTransform.Translation.x;
                if (rm.ExtractTranslationZ) xf.Translation.z = entry.LocomotionBindTransform.Translation.z;
                if (rm.ExtractYaw) xf.Rotation = RemoveYawFromQuat(xf.Rotation, entry.LocomotionBindTransform.Rotation);
            }
        }

        // 2. Ordered Layers & Active One-Shot Actions
        const size_t compiledLayerCount = m_Program->Layers.size();
        for (size_t slotIdx = 0; slotIdx < m_LayerStates.size(); ++slotIdx) {
            const bool isCompiledLayer = (slotIdx < compiledLayerCount);
            const auto& runtimeSlot = m_LayerStates[slotIdx];

            float layerWeight = 0.0f;
            AnimationLayerMode layerMode = AnimationLayerMode::Override;
            int32_t maskIndex = -1;
            const AnimationPose* additiveRefPose = nullptr;
            bool haveLayerPose = false;

            if (isCompiledLayer) {
                const auto& layerDef = m_Program->Layers[slotIdx];
                layerMode = layerDef.Mode;
                maskIndex = layerDef.MaskIndex;
                layerWeight = (layerDef.WeightParamIndex >= 0)
                    ? std::clamp(GetSmoothedFloat(layerDef.WeightParamIndex, layerDef.DefaultWeight), 0.0f, 1.0f)
                    : layerDef.DefaultWeight;
                if (layerDef.Mode == AnimationLayerMode::Additive) {
                    additiveRefPose = &layerDef.ReferencePose;
                }
                if (layerDef.ClipIndex >= 0 && layerWeight > 1e-6f) {
                    const auto& clipEntry = m_Program->Clips[static_cast<size_t>(layerDef.ClipIndex)];
                    clipEntry.Clip->SamplePosePrebound(static_cast<float>(runtimeSlot.ContinuousTime), rig,
                                                       clipEntry.BoneToChannel, m_Program->BindPoseTransforms,
                                                       m_ScratchLayerPose, layerDef.Loop);
                    haveLayerPose = true;
                }
            }

            float actionWeight = 0.0f;
            if (runtimeSlot.Action.Active && runtimeSlot.Action.ActionIndex >= 0) {
                const auto& actionDef = m_Program->Actions[static_cast<size_t>(runtimeSlot.Action.ActionIndex)];
                const auto& actionClipEntry = m_Program->Clips[static_cast<size_t>(actionDef.ClipIndex)];
                if (actionDef.MaskIndex >= 0) {
                    maskIndex = actionDef.MaskIndex;
                } else if (!isCompiledLayer) {
                    maskIndex = -1;
                }

                if (runtimeSlot.Action.FadingOut) {
                    const float fadeFrac = (actionDef.FadeOutSeconds > 1e-5f)
                        ? std::clamp(runtimeSlot.Action.FadeOutElapsed / actionDef.FadeOutSeconds, 0.0f, 1.0f)
                        : 1.0f;
                    actionWeight = runtimeSlot.Action.BlendStartWeight * (1.0f - fadeFrac);
                } else {
                    float fadeInW = 1.0f;
                    if (actionDef.FadeInSeconds > 1e-5f && runtimeSlot.Action.Elapsed < actionDef.FadeInSeconds) {
                        fadeInW = std::clamp(runtimeSlot.Action.Elapsed / actionDef.FadeInSeconds, 0.0f, 1.0f);
                    }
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
                    actionWeight = std::min(fadeInW, fadeOutW);
                }

                if (actionWeight > 1e-6f) {
                    actionClipEntry.Clip->SamplePosePrebound(static_cast<float>(runtimeSlot.Action.ClipTime), rig,
                                                             actionClipEntry.BoneToChannel, m_Program->BindPoseTransforms,
                                                             m_ScratchActionPose, false);
                    if (runtimeSlot.Action.HasInterruptedPose && runtimeSlot.Action.InterruptedFadeDuration > 1e-5f) {
                        const float blendT = std::clamp(runtimeSlot.Action.InterruptedFadeElapsed /
                            runtimeSlot.Action.InterruptedFadeDuration, 0.0f, 1.0f);
                        if (blendT < 1.0f - 1e-5f) {
                            AnimationPose::BlendInPlace(runtimeSlot.Action.InterruptedPose, m_ScratchActionPose,
                                                        blendT, m_ScratchActionPose);
                        }
                    }

                    if (haveLayerPose) {
                        AnimationPose::BlendInPlace(m_ScratchLayerPose, m_ScratchActionPose, actionWeight, m_ScratchLayerPose);
                        layerWeight = std::max(layerWeight, actionWeight);
                    } else {
                        for (size_t b = 0; b < boneCount; ++b) {
                            m_ScratchLayerPose.Transforms[b] = m_ScratchActionPose.Transforms[b];
                        }
                        m_ScratchLayerPose.BindSkeleton(rig);
                        layerWeight = actionWeight;
                        layerMode = AnimationLayerMode::Override;
                        haveLayerPose = true;
                    }
                }
            }

            if (!haveLayerPose || layerWeight <= 1e-6f) continue;

            const std::vector<float>* maskWeights =
                (maskIndex >= 0 && static_cast<size_t>(maskIndex) < m_Program->Masks.size())
                    ? &m_Program->Masks[static_cast<size_t>(maskIndex)].JointWeights
                    : nullptr;

            for (size_t b = 0; b < boneCount; ++b) {
                const float maskW = maskWeights ? (*maskWeights)[b] : 1.0f;
                const float effW = std::clamp(layerWeight * maskW, 0.0f, 1.0f);
                if (effW <= 1e-6f) continue;

                const BoneTransform& layerXf = m_ScratchLayerPose.Transforms[b];
                BoneTransform& dst = m_FinalLocalPose.Transforms[b];

                if (layerMode == AnimationLayerMode::Override || !additiveRefPose) {
                    dst = BoneTransform::Blend(dst, layerXf, effW);
                } else {
                    const BoneTransform& refXf = additiveRefPose->Transforms[b];
                    dst.Translation += (layerXf.Translation - refXf.Translation) * effW;

                    const glm::quat refQ = glm::normalize(refXf.Rotation);
                    const glm::quat layerQ = glm::normalize(layerXf.Rotation);
                    glm::quat deltaQ = layerQ * glm::inverse(refQ);
                    if (deltaQ.w < 0.0f) deltaQ = -deltaQ;
                    const glm::quat scaledDelta = glm::normalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), deltaQ, effW));
                    dst.Rotation = glm::normalize(scaledDelta * glm::normalize(dst.Rotation));

                    for (int axis = 0; axis < 3; ++axis) {
                        const float refS = refXf.Scale[axis];
                        const float layerS = layerXf.Scale[axis];
                        if (std::abs(refS) < 1e-5f || (layerS * refS) <= 0.0f) {
                            m_AdditiveScaleClampWarning = true;
                            continue;
                        }
                        const float ratio = layerS / refS;
                        dst.Scale[axis] *= std::lerp(1.0f, ratio, effW);
                    }
                }
            }
        }

        // 3. Hierarchical Global & Skinning Matrices (0 allocations)
        m_FinalLocalPose.ComputeSkinningMatricesScratch(rig, m_Program->EvalOrder,
                                                        m_ScratchGlobalTemp, m_SkinningMatrices);
        for (size_t i = 0; i < boneCount; ++i) {
            m_GlobalMatrices[i] = m_ScratchGlobalTemp[i];
        }
    }

    void AnimatorInstanceState::EvaluateCurrentPose() {
        ComposeBaseAndLayersZeroAlloc();
    }

    bool AnimatorInstanceState::ApplyPostEvaluationModifier(
        const std::function<bool(AnimationPose&, const Skeleton&, const std::vector<size_t>&)>& modifier) {
        if (!modifier || !m_Program || !m_Program->Rig) return false;
        const auto& rig = *m_Program->Rig;
        if (!modifier(m_FinalLocalPose, rig, m_Program->EvalOrder)) return false;
        if (!m_FinalLocalPose.ComputeSkinningMatricesScratch(rig, m_Program->EvalOrder, m_ScratchGlobalTemp, m_SkinningMatrices)) {
            return false;
        }
        const size_t boneCount = rig.GetBoneCount();
        for (size_t i = 0; i < boneCount; ++i) {
            m_GlobalMatrices[i] = m_ScratchGlobalTemp[i];
        }
        return true;
    }

    bool AnimatorInstanceState::SampleStateAtTime(const std::string& stateName, float timeSeconds, AnimationPose& outPose) const {
        if (!m_Program || !m_Program->Rig || !std::isfinite(timeSeconds)) return false;
        const int32_t idx = m_Program->FindStateIndex(stateName);
        if (idx < 0) return false;
        const float effDur = std::max(1e-5f, GetStateEffectiveDuration(idx, false));
        const double phase = static_cast<double>(timeSeconds) / static_cast<double>(effDur);
        SampleStatePoseZeroAlloc(idx, phase, static_cast<double>(timeSeconds), outPose);
        return true;
    }

    void AnimatorInstanceState::StepFixed(float fixedDt) {
        if (!m_Program || !m_Program->Rig) return;
        if (!std::isfinite(fixedDt) || fixedDt < 0.0f) return;

        m_CommittedEvents.clear();
        m_EventsOverflowed = false;
        m_RootMotionDelta = {};
        m_AdditiveScaleClampWarning = false;

        if (fixedDt == 0.0f) {
            EvaluateCurrentPose();
            return;
        }

        // Deterministic Float parameter smoothing on fixed tick.
        for (const auto& param : m_Program->Parameters) {
            if (param.Type == AnimatorParameterType::Float) {
                const uint32_t slot = param.TypedSlotIndex;
                if (param.DampingSeconds > 1e-5f) {
                    const float alpha = 1.0f - std::exp(-fixedDt / param.DampingSeconds);
                    m_SmoothedFloatValues[slot] += (m_FloatValues[slot] - m_SmoothedFloatValues[slot]) * alpha;
                } else {
                    m_SmoothedFloatValues[slot] = m_FloatValues[slot];
                }
            }
        }

        // Base FSM advancement + sub-stepped transition / marker evaluation.
        if (m_CurrentStateIndex >= 0) {
            float remainingDt = fixedDt;
            constexpr int MaxHops = 16;
            int hops = 0;

            while (hops < MaxHops) {
                ++hops;
                const bool triggered = CheckAndStartTransition(true);
                if (triggered && !m_IsTransitioning) {
                    continue; // Zero-duration instant transition; keep remainingDt.
                }
                if (remainingDt <= 1e-6f) break;

                const auto& curState = m_Program->States[static_cast<size_t>(m_CurrentStateIndex)];
                const float curSpeed = std::max(0.0f, curState.SpeedMultiplier);

                if (m_IsTransitioning && m_TargetStateIndex >= 0) {
                    const auto& targetState = m_Program->States[static_cast<size_t>(m_TargetStateIndex)];
                    const float targetSpeed = std::max(0.0f, targetState.SpeedMultiplier);
                    const float timeToFadeEnd = std::max(0.0f, m_TransitionDuration - m_TransitionElapsed);
                    const float stepDt = std::min(remainingDt, timeToFadeEnd);
                    const float offset = 1.0f - (remainingDt / fixedDt);
                    const float alphaMid = (m_TransitionDuration > 1e-6f)
                        ? std::clamp((m_TransitionElapsed + 0.5f * stepDt) / m_TransitionDuration, 0.0f, 1.0f)
                        : 1.0f;

                    const double srcAdvance = static_cast<double>(stepDt) * static_cast<double>(curSpeed);
                    const double dstAdvance = static_cast<double>(stepDt) * static_cast<double>(targetSpeed);
                    const double srcDur = std::max(1e-5f, GetStateEffectiveDuration(m_CurrentStateIndex, true));
                    const double dstDur = std::max(1e-5f, GetStateEffectiveDuration(m_TargetStateIndex, true));

                    // Dominant base clip player arbitration during crossfade.
                    const int32_t srcClipIdx = GetStateDominantClipIndex(m_CurrentStateIndex, true);
                    const int32_t dstClipIdx = GetStateDominantClipIndex(m_TargetStateIndex, true);
                    if (alphaMid < 0.5f) {
                        EmitClipEventsForSpan(srcClipIdx, m_CurrentTime, srcAdvance, curState.Loop,
                                              m_BaseEmitZeroPending, m_BasePlaybackId, 0u, offset, false);
                    } else {
                        EmitClipEventsForSpan(dstClipIdx, m_TargetTime, dstAdvance, targetState.Loop,
                                              m_TargetEmitZeroPending, m_TargetPlaybackId, 0u, offset, false);
                    }
                    m_BaseEmitZeroPending = false;
                    m_TargetEmitZeroPending = false;

                    AccumulateRootMotion(srcClipIdx, m_CurrentTime, srcAdvance, curState.Loop, 1.0f - alphaMid);
                    AccumulateRootMotion(dstClipIdx, m_TargetTime, dstAdvance, targetState.Loop, alphaMid);

                    m_CurrentTime += srcAdvance;
                    m_CurrentPhase += srcAdvance / srcDur;
                    m_TargetTime += dstAdvance;
                    m_TargetPhase += dstAdvance / dstDur;
                    m_TransitionElapsed += stepDt;
                    remainingDt -= stepDt;

                    if (m_TransitionElapsed >= m_TransitionDuration - 1e-6f) {
                        m_CurrentStateIndex = m_TargetStateIndex;
                        m_CurrentPhase = m_TargetPhase;
                        m_CurrentTime = m_TargetTime;
                        m_BasePlaybackId = m_TargetPlaybackId;
                        m_BaseEmitZeroPending = m_TargetEmitZeroPending;
                        m_IsTransitioning = false;
                        m_TargetStateIndex = -1;
                        m_TargetPhase = 0.0;
                        m_TargetTime = 0.0;
                        m_TransitionDuration = 0.0f;
                        m_TransitionElapsed = 0.0f;
                        m_ActiveTransitionPriority = -2147483647;
                        m_InterruptedFadeActive = false;
                    }
                } else {
                    const float stepDt = FindNextExitGateDt(remainingDt);
                    const float offset = 1.0f - (remainingDt / fixedDt);
                    const double advance = static_cast<double>(stepDt) * static_cast<double>(curSpeed);
                    const double curDur = std::max(1e-5f, GetStateEffectiveDuration(m_CurrentStateIndex, true));
                    const int32_t clipIdx = GetStateDominantClipIndex(m_CurrentStateIndex, true);

                    EmitClipEventsForSpan(clipIdx, m_CurrentTime, advance, curState.Loop,
                                          m_BaseEmitZeroPending, m_BasePlaybackId, 0u, offset, false);
                    m_BaseEmitZeroPending = false;
                    AccumulateRootMotion(clipIdx, m_CurrentTime, advance, curState.Loop, 1.0f);

                    m_CurrentTime += advance;
                    m_CurrentPhase += advance / curDur;
                    remainingDt -= stepDt;
                }
            }
        }

        // Advance continuous layers and one-shot actions independently of Base FSM.
        const size_t compiledLayerCount = m_Program->Layers.size();
        for (size_t slotIdx = 0; slotIdx < m_LayerStates.size(); ++slotIdx) {
            auto& runtimeSlot = m_LayerStates[slotIdx];
            if (slotIdx < compiledLayerCount) {
                const auto& layerDef = m_Program->Layers[slotIdx];
                if (layerDef.ClipIndex >= 0) {
                    const double adv = static_cast<double>(fixedDt) * static_cast<double>(layerDef.SpeedMultiplier);
                    if (layerDef.EmitGameplayEvents) {
                        EmitClipEventsForSpan(layerDef.ClipIndex, runtimeSlot.ContinuousTime, adv, layerDef.Loop,
                                              runtimeSlot.ContinuousEmitZeroPending, runtimeSlot.ContinuousPlaybackId,
                                              static_cast<uint32_t>(slotIdx + 1), 0.0f, false);
                    }
                    runtimeSlot.ContinuousEmitZeroPending = false;
                    runtimeSlot.ContinuousTime += adv;
                }
            }

            if (runtimeSlot.Action.Active && runtimeSlot.Action.ActionIndex >= 0) {
                const auto& actionDef = m_Program->Actions[static_cast<size_t>(runtimeSlot.Action.ActionIndex)];
                const double adv = static_cast<double>(fixedDt) * static_cast<double>(actionDef.SpeedMultiplier);
                const float clipDur = std::max(0.0f, m_Program->Clips[static_cast<size_t>(actionDef.ClipIndex)].Clip->GetDuration());

                if (actionDef.EmitGameplayEvents && !runtimeSlot.Action.FadingOut) {
                    EmitClipEventsForSpan(actionDef.ClipIndex, runtimeSlot.Action.ClipTime, adv, false,
                                          runtimeSlot.Action.EmitZeroPending, runtimeSlot.Action.PlaybackId,
                                          static_cast<uint32_t>(slotIdx + 1), 0.0f, true);
                }
                runtimeSlot.Action.EmitZeroPending = false;
                runtimeSlot.Action.Elapsed += fixedDt;
                runtimeSlot.Action.InterruptedFadeElapsed += fixedDt;
                runtimeSlot.Action.ClipTime += adv;

                if (runtimeSlot.Action.FadingOut) {
                    runtimeSlot.Action.FadeOutElapsed += fixedDt;
                    if (runtimeSlot.Action.FadeOutElapsed >= actionDef.FadeOutSeconds) {
                        runtimeSlot.Action.Active = false;
                        runtimeSlot.Action.FadingOut = false;
                    }
                } else if (runtimeSlot.Action.ClipTime >= static_cast<double>(clipDur) - 1e-5) {
                    runtimeSlot.Action.Active = false;
                }
            }
        }

        // Deterministic event order across layers by traversalOffset -> layerIndex.
        if (m_CommittedEvents.size() > 1) {
            std::stable_sort(m_CommittedEvents.begin(), m_CommittedEvents.end(),
                [](const AnimationEventOccurrence& a, const AnimationEventOccurrence& b) {
                    if (std::abs(a.TraversalOffset - b.TraversalOffset) > 1e-5f) {
                        return a.TraversalOffset < b.TraversalOffset;
                    }
                    return a.LayerIndex < b.LayerIndex;
                });
        }

        ComposeBaseAndLayersZeroAlloc();
    }

    // =========================================================================
    // AnimationProgramCache
    // =========================================================================

    AnimationProgramCache& AnimationProgramCache::Get() {
        static AnimationProgramCache s_Instance;
        return s_Instance;
    }

    std::shared_ptr<const CompiledControllerProgram> AnimationProgramCache::Find(const std::string& assetKey,
                                                                                 uint64_t semanticRevision,
                                                                                 const std::string& rigSignature) const {
        if (assetKey.empty()) return nullptr;
        auto& storage = GetProgramCacheStorage();
        std::lock_guard<std::mutex> lock(storage.Mutex);
        const ProgramCacheKey key{ assetKey, semanticRevision, rigSignature };
        auto it = storage.Entries.find(key);
        if (it == storage.Entries.end()) return nullptr;
        auto locked = it->second.lock();
        if (!locked) {
            storage.Entries.erase(it);
            return nullptr;
        }
        return locked;
    }

    void AnimationProgramCache::Store(const std::string& assetKey,
                                      uint64_t semanticRevision,
                                      const std::string& rigSignature,
                                      const std::shared_ptr<const CompiledControllerProgram>& program) {
        if (assetKey.empty() || !program) return;
        auto& storage = GetProgramCacheStorage();
        std::lock_guard<std::mutex> lock(storage.Mutex);
        storage.Entries[{ assetKey, semanticRevision, rigSignature }] = program;
    }

    void AnimationProgramCache::Clear() {
        auto& storage = GetProgramCacheStorage();
        std::lock_guard<std::mutex> lock(storage.Mutex);
        storage.Entries.clear();
    }

    size_t AnimationProgramCache::GetCachedCount() const {
        auto& storage = GetProgramCacheStorage();
        std::lock_guard<std::mutex> lock(storage.Mutex);
        size_t liveCount = 0;
        for (auto it = storage.Entries.begin(); it != storage.Entries.end();) {
            if (it->second.expired()) {
                it = storage.Entries.erase(it);
            } else {
                ++liveCount;
                ++it;
            }
        }
        return liveCount;
    }

}
