#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace Kite {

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
            // Project local +Z forward vector onto XZ plane (Kite +Y up, +Z forward convention).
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

        glm::vec3 QuatLogDiff(const glm::quat& src, const glm::quat& dst) {
            const glm::quat qSrc = glm::normalize(src);
            const glm::quat qDst = glm::normalize(dst);
            glm::quat qDiff = qSrc * glm::inverse(qDst);
            if (qDiff.w < 0.0f) {
                qDiff = -qDiff;
            }
            qDiff = glm::normalize(qDiff);
            const glm::vec3 v(qDiff.x, qDiff.y, qDiff.z);
            const float vLen = glm::length(v);
            if (vLen < 1e-6f) {
                return 2.0f * v;
            }
            const float halfAngle = std::atan2(vLen, std::clamp(qDiff.w, -1.0f, 1.0f));
            return (2.0f * halfAngle / vLen) * v;
        }

        glm::quat QuatExpOffset(const glm::vec3& rotVec) {
            const float angle = glm::length(rotVec);
            if (angle < 1e-6f) {
                return glm::normalize(glm::quat(1.0f, 0.5f * rotVec.x, 0.5f * rotVec.y, 0.5f * rotVec.z));
            }
            const float half = 0.5f * angle;
            const glm::vec3 axis = rotVec / angle;
            const float s = std::sin(half);
            return glm::quat(std::cos(half), axis.x * s, axis.y * s, axis.z * s);
        }

        void EvaluateQuinticKernel(float elapsed, float duration, float& outH0, float& outH1) {
            if (duration <= 1e-6f || elapsed >= duration) {
                outH0 = 0.0f;
                outH1 = 0.0f;
                return;
            }
            const float u = std::clamp(elapsed / duration, 0.0f, 1.0f);
            const float r = 1.0f - u;
            const float r3 = r * r * r;
            outH0 = r3 * (1.0f + 3.0f * u + 6.0f * u * u);
            outH1 = r3 * u * (1.0f + 3.0f * u) * duration;
        }

        uint32_t AllocatePoseRegistersLinearScan(std::vector<CompiledPoseOp>& ops, uint32_t vRegCount) {
            if (ops.empty() || vRegCount == 0) return 1;
            constexpr uint16_t kInvalidReg = 0xFFFFu;

            std::vector<uint32_t> firstDef(vRegCount, UINT32_MAX);
            std::vector<uint32_t> lastUse(vRegCount, 0u);
            for (uint32_t opIdx = 0; opIdx < static_cast<uint32_t>(ops.size()); ++opIdx) {
                const auto& op = ops[opIdx];
                auto record = [&](uint16_t r) {
                    if (r != kInvalidReg && r < vRegCount) {
                        firstDef[r] = std::min(firstDef[r], opIdx);
                        lastUse[r] = std::max(lastUse[r], opIdx);
                    }
                };
                record(op.DstReg);
                record(op.SrcRegA);
                record(op.SrcRegB);
            }

            struct Interval {
                uint32_t VReg;
                uint32_t Start;
                uint32_t End;
            };
            std::vector<Interval> intervals;
            intervals.reserve(vRegCount);
            for (uint32_t r = 0; r < vRegCount; ++r) {
                if (firstDef[r] != UINT32_MAX) {
                    intervals.push_back({ r, firstDef[r], std::max(firstDef[r], lastUse[r]) });
                }
            }
            std::sort(intervals.begin(), intervals.end(), [](const Interval& a, const Interval& b) {
                if (a.Start != b.Start) return a.Start < b.Start;
                return a.VReg < b.VReg;
            });

            std::vector<uint16_t> physOfVReg(vRegCount, 0u);
            struct ActivePhys { uint16_t Phys; uint32_t End; };
            std::vector<ActivePhys> active;
            std::vector<uint16_t> freeList;
            uint32_t nextPhys = 0;

            for (const auto& iv : intervals) {
                for (size_t i = 0; i < active.size();) {
                    if (active[i].End < iv.Start) {
                        freeList.push_back(active[i].Phys);
                        active[i] = active.back();
                        active.pop_back();
                    } else {
                        ++i;
                    }
                }
                uint16_t assigned = 0;
                if (!freeList.empty()) {
                    auto minIt = std::min_element(freeList.begin(), freeList.end());
                    assigned = *minIt;
                    freeList.erase(minIt);
                } else {
                    assigned = static_cast<uint16_t>(nextPhys++);
                }
                physOfVReg[iv.VReg] = assigned;
                active.push_back({ assigned, iv.End });
            }

            for (auto& op : ops) {
                if (op.DstReg != kInvalidReg && op.DstReg < vRegCount) op.DstReg = physOfVReg[op.DstReg];
                if (op.SrcRegA != kInvalidReg && op.SrcRegA < vRegCount) op.SrcRegA = physOfVReg[op.SrcRegA];
                if (op.SrcRegB != kInvalidReg && op.SrcRegB < vRegCount) op.SrcRegB = physOfVReg[op.SrcRegB];
            }
            return std::max<uint32_t>(1u, nextPhys);
        }
    } // namespace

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
            prog->MaxClipChannels = std::max(prog->MaxClipChannels, clipEntry.Clip->GetChannels().size());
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
            m_FinalCurves.clear();
            m_PrevEvaluatedCurves.clear();
            m_InterruptedBaseCurves.clear();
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
        const size_t curveCount = m_Program->CurveNames.size();
        const size_t maxCh = m_Program->MaxClipChannels;
        const size_t maxCu = m_Program->MaxClipCurves;

        m_InterruptedBasePose.Resize(boneCount);
        m_InterruptedBaseCurves.assign(curveCount, 0.0f);
        m_FinalLocalPose.Resize(boneCount);
        m_FinalCurves.assign(curveCount, 0.0f);
        m_PrevEvaluatedPose.Resize(boneCount);
        m_PrevEvaluatedPose.InitFromSkeletonBindPose(*m_Program->Rig);
        m_PrevEvaluatedCurves.assign(curveCount, 0.0f);
        m_LastEvalDt = 0.0f;

        m_GlobalMatrices.assign(boneCount, glm::mat4(1.0f));
        m_SkinningMatrices.assign(boneCount, glm::mat4(1.0f));
        m_CommittedEvents.reserve(MaxQueuedEventsPerTick);

        auto initInertializer = [&](InertializerState& in) {
            in.Active = false;
            in.Elapsed = 0.0f;
            in.Duration = 0.2f;
            in.TransX0.assign(boneCount, glm::vec3(0.0f));
            in.TransV0.assign(boneCount, glm::vec3(0.0f));
            in.RotX0.assign(boneCount, glm::vec3(0.0f));
            in.RotV0.assign(boneCount, glm::vec3(0.0f));
            in.ScaleX0.assign(boneCount, glm::vec3(0.0f));
            in.ScaleV0.assign(boneCount, glm::vec3(0.0f));
            in.CurveX0.assign(curveCount, 0.0f);
            in.CurveV0.assign(curveCount, 0.0f);
        };
        initInertializer(m_Inertializer);

        auto initCursorBank = [&](StateCursorBank& bank) {
            for (size_t s = 0; s < bank.ChannelCursors.size(); ++s) {
                bank.ChannelCursors[s].assign(maxCh, ChannelKeyCursor{});
                bank.CurveCursors[s].assign(maxCu, CurveKeyCursor{});
            }
        };
        initCursorBank(m_BaseSourceCursors);
        initCursorBank(m_BaseTargetCursors);

        const size_t slotCount = m_Program->Layers.size() + (m_Program->HasImplicitActionSlot ? 1 : 0);
        m_LayerStates.resize(slotCount);
        for (auto& slot : m_LayerStates) {
            slot.ContinuousChannelCursors.assign(maxCh, ChannelKeyCursor{});
            slot.ContinuousCurveCursors.assign(maxCu, CurveKeyCursor{});
            slot.ActionChannelCursors.assign(maxCh, ChannelKeyCursor{});
            slot.ActionCurveCursors.assign(maxCu, CurveKeyCursor{});
            slot.Action.InterruptedPose.Resize(boneCount);
            initInertializer(slot.Action.ActionInertializer);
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
        m_Inertializer.Active = false;
        m_Inertializer.Elapsed = 0.0f;
        std::fill(m_InterruptedBaseCurves.begin(), m_InterruptedBaseCurves.end(), 0.0f);
        std::fill(m_FinalCurves.begin(), m_FinalCurves.end(), 0.0f);
        std::fill(m_PrevEvaluatedCurves.begin(), m_PrevEvaluatedCurves.end(), 0.0f);
        if (m_Program->Rig) {
            m_PrevEvaluatedPose.InitFromSkeletonBindPose(*m_Program->Rig);
        }
        m_LastEvalDt = 0.0f;
        m_LastActiveOpCount = 0;
        m_LastPrunedOpCount = 0;

        auto resetCursorBank = [](StateCursorBank& bank) {
            for (auto& ch : bank.ChannelCursors) std::fill(ch.begin(), ch.end(), ChannelKeyCursor{});
            for (auto& cu : bank.CurveCursors) std::fill(cu.begin(), cu.end(), CurveKeyCursor{});
        };
        resetCursorBank(m_BaseSourceCursors);
        resetCursorBank(m_BaseTargetCursors);

        for (auto& slot : m_LayerStates) {
            slot.ContinuousTime = 0.0;
            slot.ContinuousPlaybackId = ++m_NextPlaybackId;
            slot.ContinuousEmitZeroPending = true;
            std::fill(slot.ContinuousChannelCursors.begin(), slot.ContinuousChannelCursors.end(), ChannelKeyCursor{});
            std::fill(slot.ContinuousCurveCursors.begin(), slot.ContinuousCurveCursors.end(), CurveKeyCursor{});
            slot.Action.Active = false;
            slot.Action.FadingOut = false;
            slot.Action.ActionIndex = -1;
            slot.Action.Handle = 0;
            slot.Action.HasInterruptedPose = false;
            slot.Action.ActionInertializer.Active = false;
            slot.Action.ActionInertializer.Elapsed = 0.0f;
            std::fill(slot.ActionChannelCursors.begin(), slot.ActionChannelCursors.end(), ChannelKeyCursor{});
            std::fill(slot.ActionCurveCursors.begin(), slot.ActionCurveCursors.end(), CurveKeyCursor{});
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
            copy.m_InterruptedBasePose = m_InterruptedBasePose;
            copy.m_InterruptedBaseCurves = m_InterruptedBaseCurves;
        }
        copy.m_Inertializer = m_Inertializer;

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
            m_Inertializer.Active = false;
            m_Inertializer.Elapsed = 0.0f;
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
            m_Inertializer.Active = false;
            m_Inertializer.Elapsed = 0.0f;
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

        auto& layerState = m_LayerStates[static_cast<size_t>(action.LayerSlot)];
        auto& slot = layerState.Action;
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
            const auto& oldAction = m_Program->Actions[static_cast<size_t>(slot.ActionIndex)];
            const auto& oldClipEntry = m_Program->Clips[static_cast<size_t>(oldAction.ClipIndex)];
            const uint32_t boneCount = static_cast<uint32_t>(m_Program->Rig ? m_Program->Rig->GetBoneCount() : 0);
            const uint32_t curveCount = static_cast<uint32_t>(m_Program->CurveNames.size());

            if (action.FadeMode == TransitionBlendMode::Inertialize && action.FadeInSeconds > 1e-5f && boneCount > 0) {
                static thread_local PoseEvalScratch t_ActionScratch;
                t_ActionScratch.EnsureCapacity(4u, boneCount, curveCount, std::max<size_t>(1u, m_Program->Ops.size()));
                constexpr float kEps = 1e-3f;
                const float oldTime = static_cast<float>(slot.ClipTime);
                const float oldPrevTime = std::max(0.0f, oldTime - kEps);
                const float actualOldDt = oldTime - oldPrevTime;

                auto& regOld0 = t_ActionScratch.Registers[0];
                auto& regOldPrev = t_ActionScratch.Registers[1];
                auto& regNew0 = t_ActionScratch.Registers[2];
                auto& regNewEps = t_ActionScratch.Registers[3];

                SampleClipAndCurves(oldAction.ClipIndex, oldTime, false, nullptr, nullptr,
                                    &regOld0.Pose, regOld0.Curves.empty() ? nullptr : regOld0.Curves.data());
                SampleClipAndCurves(oldAction.ClipIndex, oldPrevTime, false, nullptr, nullptr,
                                    &regOldPrev.Pose, regOldPrev.Curves.empty() ? nullptr : regOldPrev.Curves.data());
                if (slot.ActionInertializer.Active) {
                    const float prevInertTime = std::max(0.0f, slot.ActionInertializer.Elapsed - kEps);
                    float h0 = 0.0f, h1 = 0.0f;
                    EvaluateQuinticKernel(slot.ActionInertializer.Elapsed, slot.ActionInertializer.Duration, h0, h1);
                    float ph0 = 0.0f, ph1 = 0.0f;
                    EvaluateQuinticKernel(prevInertTime, slot.ActionInertializer.Duration, ph0, ph1);
                    for (uint32_t b = 0; b < boneCount; ++b) {
                        regOld0.Pose.Transforms[b].Translation += slot.ActionInertializer.TransX0[b] * h0 + slot.ActionInertializer.TransV0[b] * h1;
                        regOld0.Pose.Transforms[b].Rotation = glm::normalize(QuatExpOffset(slot.ActionInertializer.RotX0[b] * h0 + slot.ActionInertializer.RotV0[b] * h1) * glm::normalize(regOld0.Pose.Transforms[b].Rotation));
                        regOld0.Pose.Transforms[b].Scale = glm::max(regOld0.Pose.Transforms[b].Scale + slot.ActionInertializer.ScaleX0[b] * h0 + slot.ActionInertializer.ScaleV0[b] * h1, glm::vec3(1e-4f));
                        regOldPrev.Pose.Transforms[b].Translation += slot.ActionInertializer.TransX0[b] * ph0 + slot.ActionInertializer.TransV0[b] * ph1;
                        regOldPrev.Pose.Transforms[b].Rotation = glm::normalize(QuatExpOffset(slot.ActionInertializer.RotX0[b] * ph0 + slot.ActionInertializer.RotV0[b] * ph1) * glm::normalize(regOldPrev.Pose.Transforms[b].Rotation));
                        regOldPrev.Pose.Transforms[b].Scale = glm::max(regOldPrev.Pose.Transforms[b].Scale + slot.ActionInertializer.ScaleX0[b] * ph0 + slot.ActionInertializer.ScaleV0[b] * ph1, glm::vec3(1e-4f));
                    }
                    for (uint32_t c = 0; c < curveCount; ++c) {
                        regOld0.Curves[c] += slot.ActionInertializer.CurveX0[c] * h0 + slot.ActionInertializer.CurveV0[c] * h1;
                        regOldPrev.Curves[c] += slot.ActionInertializer.CurveX0[c] * ph0 + slot.ActionInertializer.CurveV0[c] * ph1;
                    }
                }

                SampleClipAndCurves(action.ClipIndex, 0.0f, false, nullptr, nullptr,
                                    &regNew0.Pose, regNew0.Curves.empty() ? nullptr : regNew0.Curves.data());
                SampleClipAndCurves(action.ClipIndex, kEps, false, nullptr, nullptr,
                                    &regNewEps.Pose, regNewEps.Curves.empty() ? nullptr : regNewEps.Curves.data());

                slot.ActionInertializer.Active = true;
                slot.ActionInertializer.Elapsed = 0.0f;
                slot.ActionInertializer.Duration = action.FadeInSeconds;
                const float invOldDt = (actualOldDt > 1e-6f) ? (1.0f / actualOldDt) : 0.0f;
                const float invNewDt = 1.0f / kEps;
                for (uint32_t b = 0; b < boneCount; ++b) {
                    const auto& s0 = regOld0.Pose.Transforms[b];
                    const auto& sp = regOldPrev.Pose.Transforms[b];
                    const auto& d0 = regNew0.Pose.Transforms[b];
                    const auto& de = regNewEps.Pose.Transforms[b];
                    slot.ActionInertializer.TransX0[b] = s0.Translation - d0.Translation;
                    slot.ActionInertializer.TransV0[b] = (s0.Translation - sp.Translation) * invOldDt - (de.Translation - d0.Translation) * invNewDt;
                    slot.ActionInertializer.RotX0[b] = QuatLogDiff(s0.Rotation, d0.Rotation);
                    slot.ActionInertializer.RotV0[b] = QuatLogDiff(s0.Rotation, sp.Rotation) * invOldDt - QuatLogDiff(de.Rotation, d0.Rotation) * invNewDt;
                    slot.ActionInertializer.ScaleX0[b] = s0.Scale - d0.Scale;
                    slot.ActionInertializer.ScaleV0[b] = (s0.Scale - sp.Scale) * invOldDt - (de.Scale - d0.Scale) * invNewDt;
                }
                for (uint32_t c = 0; c < curveCount; ++c) {
                    slot.ActionInertializer.CurveX0[c] = regOld0.Curves[c] - regNew0.Curves[c];
                    slot.ActionInertializer.CurveV0[c] = (regOld0.Curves[c] - regOldPrev.Curves[c]) * invOldDt - (regNewEps.Curves[c] - regNew0.Curves[c]) * invNewDt;
                }
                slot.HasInterruptedPose = false;
                slot.InterruptedFadeElapsed = 0.0f;
                slot.InterruptedFadeDuration = 0.0f;
            } else {
                oldClipEntry.Clip->SamplePosePrebound(static_cast<float>(slot.ClipTime), *m_Program->Rig,
                                                      oldClipEntry.BoneToChannel, m_Program->BindPoseTransforms,
                                                      slot.InterruptedPose, false);
                slot.ActionInertializer.Active = false;
                slot.ActionInertializer.Elapsed = 0.0f;
                slot.HasInterruptedPose = (action.FadeInSeconds > 1e-5f);
                slot.InterruptedFadeElapsed = 0.0f;
                slot.InterruptedFadeDuration = action.FadeInSeconds;
            }
        } else {
            slot.HasInterruptedPose = false;
            slot.InterruptedFadeElapsed = 0.0f;
            slot.InterruptedFadeDuration = 0.0f;
            slot.ActionInertializer.Active = false;
            slot.ActionInertializer.Elapsed = 0.0f;
        }

        std::fill(layerState.ActionChannelCursors.begin(), layerState.ActionChannelCursors.end(), ChannelKeyCursor{});
        std::fill(layerState.ActionCurveCursors.begin(), layerState.ActionCurveCursors.end(), CurveKeyCursor{});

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
                    slot.ActionInertializer.Active = false;
                } else {
                    float curWeight = 1.0f;
                    if (action.FadeInSeconds > 1e-5f && slot.Elapsed < action.FadeInSeconds) {
                        const float raw = std::clamp(slot.Elapsed / action.FadeInSeconds, 0.0f, 1.0f);
                        curWeight = slot.ActionInertializer.Active
                            ? std::lerp(slot.BlendStartWeight, 1.0f, raw)
                            : raw;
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

    void AnimatorInstanceState::SampleClipAndCurves(int32_t clipIndex, float timeSeconds, bool loop,
                                                    ChannelKeyCursor* channelCursors, CurveKeyCursor* curveCursors,
                                                    AnimationPose* outPose, float* outCurves,
                                                    const BoneLODPlan* lodPlan) const {
        if (!m_Program || !m_Program->Rig) return;
        const auto& rig = *m_Program->Rig;
        const size_t curveCount = m_Program->CurveNames.size();
        if (outCurves && curveCount > 0) {
            std::fill_n(outCurves, curveCount, 0.0f);
        }
        if (clipIndex < 0 || static_cast<size_t>(clipIndex) >= m_Program->Clips.size()) {
            if (outPose) outPose->InitFromSkeletonBindPose(rig);
            return;
        }
        const auto& entry = m_Program->Clips[static_cast<size_t>(clipIndex)];
        if (outPose) {
            if (lodPlan && lodPlan->IsValidFor(rig.GetBoneCount()) && !lodPlan->IsFullSkeleton()) {
                entry.Clip->SamplePosePreboundMasked(timeSeconds, rig, entry.BoneToChannel,
                                                     m_Program->BindPoseTransforms, *lodPlan,
                                                     *outPose, loop, channelCursors);
            } else {
                entry.Clip->SamplePosePrebound(timeSeconds, rig, entry.BoneToChannel,
                                               m_Program->BindPoseTransforms, *outPose, loop, channelCursors);
            }
        }
        if (outCurves && curveCount > 0 && !entry.CurveToProgramCurve.empty()) {
            entry.Clip->SampleCurves(timeSeconds, loop, entry.CurveToProgramCurve,
                                     curveCursors, outCurves, curveCount);
        }
    }

    void AnimatorInstanceState::SampleStatePoseAndCurves(int32_t stateIndex, double normalizedPhase, double elapsedTime,
                                                         StateCursorBank* cursors, PoseEvalScratch& scratch,
                                                         AnimationPose* outPose, float* outCurves,
                                                         const BoneLODPlan* lodPlan) const {
        if (!m_Program || !m_Program->Rig) return;
        const auto& rig = *m_Program->Rig;
        const size_t boneCount = rig.GetBoneCount();
        const bool maskedLOD = lodPlan && lodPlan->IsValidFor(boneCount) && !lodPlan->IsFullSkeleton();
        const size_t curveCount = m_Program->CurveNames.size();
        if (outCurves && curveCount > 0) {
            std::fill_n(outCurves, curveCount, 0.0f);
        }
        if (stateIndex < 0 || static_cast<size_t>(stateIndex) >= m_Program->States.size()) {
            if (outPose) outPose->InitFromSkeletonBindPose(rig);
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
            ChannelKeyCursor* chCur = (cursors && !cursors->ChannelCursors[0].empty()) ? cursors->ChannelCursors[0].data() : nullptr;
            CurveKeyCursor* cuCur = (cursors && !cursors->CurveCursors[0].empty()) ? cursors->CurveCursors[0].data() : nullptr;
            SampleClipAndCurves(s.ClipIndex, static_cast<float>(tSample), s.Loop, chCur, cuCur, outPose, outCurves, lodPlan);
            return;
        }

        if ((s.NodeType == AnimationNodeType::BlendSpace1D && s.Blend1D) ||
            (s.NodeType == AnimationNodeType::BlendSpace2D && s.Blend2D)) {
            std::array<BlendSampleWeight, BlendSpace2D::MaxActiveSamples> weights{};
            size_t count = 0;
            if (s.NodeType == AnimationNodeType::BlendSpace1D) {
                count = s.Blend1D->EvaluateWeights(getSmoothed(s.BlendParamXIndex), weights.data(), 2);
            } else {
                count = s.Blend2D->EvaluateWeights(glm::vec2(getSmoothed(s.BlendParamXIndex), getSmoothed(s.BlendParamYIndex)),
                                                   weights.data(), BlendSpace2D::MaxActiveSamples);
            }
            if (count == 0) {
                if (outPose) outPose->InitFromSkeletonBindPose(rig);
                return;
            }

            std::array<const AnimationClip*, BlendSpace2D::MaxActiveSamples> clips{};
            std::array<float, BlendSpace2D::MaxActiveSamples> wArr{};
            std::array<float, BlendSpace2D::MaxActiveSamples> times{};
            std::array<int32_t, BlendSpace2D::MaxActiveSamples> clipIndices{};
            for (size_t i = 0; i < count; ++i) {
                const uint32_t pIdx = weights[i].PointIndex;
                const int32_t cIdx = (pIdx < s.PointClipIndices.size()) ? s.PointClipIndices[pIdx] : -1;
                clipIndices[i] = cIdx;
                clips[i] = (cIdx >= 0) ? m_Program->Clips[static_cast<size_t>(cIdx)].Clip.get() : nullptr;
                wArr[i] = weights[i].Weight;
            }

            float blendedDur = 1.0f;
            const double sampleArg = s.Loop ? normalizedPhase : elapsedTime;
            BlendSpace2D::ComputeSyncAlignedTimes(clips.data(), wArr.data(), count, sampleArg, s.Loop, s.Loop,
                                                  times.data(), blendedDur);

            if (count == 1) {
                ChannelKeyCursor* chCur = (cursors && !cursors->ChannelCursors[0].empty()) ? cursors->ChannelCursors[0].data() : nullptr;
                CurveKeyCursor* cuCur = (cursors && !cursors->CurveCursors[0].empty()) ? cursors->CurveCursors[0].data() : nullptr;
                SampleClipAndCurves(clipIndices[0], times[0], s.Loop, chCur, cuCur, outPose, outCurves, lodPlan);
                return;
            }

            std::array<const AnimationPose*, BlendSpace2D::MaxActiveSamples> posePtrs{};
            for (size_t i = 0; i < count; ++i) {
                ChannelKeyCursor* chCur = (cursors && !cursors->ChannelCursors[i].empty()) ? cursors->ChannelCursors[i].data() : nullptr;
                CurveKeyCursor* cuCur = (cursors && !cursors->CurveCursors[i].empty()) ? cursors->CurveCursors[i].data() : nullptr;
                float* curveBuf = (outCurves && curveCount > 0) ? scratch.BlendCurves[i].data() : nullptr;
                SampleClipAndCurves(clipIndices[i], times[i], s.Loop, chCur, cuCur, outPose ? &scratch.BlendPoses[i] : nullptr, curveBuf, lodPlan);
                posePtrs[i] = &scratch.BlendPoses[i];
            }

            if (outPose) {
                if (s.NodeType == AnimationNodeType::BlendSpace1D) {
                    const bool ok = maskedLOD
                        ? AnimationPose::BlendInPlaceMasked(scratch.BlendPoses[0], scratch.BlendPoses[1], wArr[1], *lodPlan, *outPose)
                        : AnimationPose::BlendInPlace(scratch.BlendPoses[0], scratch.BlendPoses[1], wArr[1], *outPose);
                    if (!ok) {
                        outPose->InitFromSkeletonBindPose(rig);
                    }
                } else if (maskedLOD) {
                    if (outPose->Transforms.size() != boneCount) {
                        outPose->Transforms = m_Program->BindPoseTransforms;
                    }
                    double wSum = 0.0;
                    for (size_t i = 0; i < count; ++i) {
                        if (wArr[i] > 1e-6f) wSum += static_cast<double>(wArr[i]);
                    }
                    const float invSum = (wSum > 1e-8) ? static_cast<float>(1.0 / wSum) : 1.0f;
                    for (uint32_t idx : lodPlan->RetainedOrder) {
                        const size_t b = static_cast<size_t>(idx);
                        glm::vec3 tAcc(0.0f);
                        glm::vec3 sAcc(0.0f);
                        glm::vec4 qAcc(0.0f);
                        glm::quat qRef(1.0f, 0.0f, 0.0f, 0.0f);
                        bool hasRef = false;
                        for (size_t i = 0; i < count; ++i) {
                            const float w = wArr[i] * invSum;
                            if (w <= 1e-6f) continue;
                            const BoneTransform& bt = scratch.BlendPoses[i].Transforms[b];
                            tAcc += bt.Translation * w;
                            sAcc += bt.Scale * w;
                            glm::quat q = glm::normalize(bt.Rotation);
                            if (!hasRef) {
                                qRef = q;
                                hasRef = true;
                            } else if (glm::dot(q, qRef) < 0.0f) {
                                q = -q;
                            }
                            qAcc += glm::vec4(q.x, q.y, q.z, q.w) * w;
                        }
                        glm::quat qFinal(qAcc.w, qAcc.x, qAcc.y, qAcc.z);
                        const float len2 = glm::dot(qFinal, qFinal);
                        outPose->Transforms[b] = BoneTransform(tAcc, len2 > 1e-8f ? glm::normalize(qFinal) : qRef, sAcc);
                    }
                    outPose->BindSkeleton(rig);
                } else {
                    if (!BlendSpace2D::BlendPosesWeighted(posePtrs.data(), wArr.data(), count, *outPose)) {
                        outPose->InitFromSkeletonBindPose(rig);
                    }
                }
            }

            if (outCurves && curveCount > 0) {
                double wSum = 0.0;
                for (size_t i = 0; i < count; ++i) {
                    if (wArr[i] > 1e-6f) wSum += static_cast<double>(wArr[i]);
                }
                const float invSum = (wSum > 1e-8) ? static_cast<float>(1.0 / wSum) : 1.0f;
                for (size_t i = 0; i < count; ++i) {
                    const float w = wArr[i] * invSum;
                    if (w <= 1e-6f) continue;
                    const float* srcC = scratch.BlendCurves[i].data();
                    for (size_t c = 0; c < curveCount; ++c) {
                        outCurves[c] += srcC[c] * w;
                    }
                }
            }
            return;
        }

        if (outPose) outPose->InitFromSkeletonBindPose(rig);
    }

    void AnimatorInstanceState::ComputeLayerSlotWeights(size_t slotIdx, uint8_t currentLOD,
                                                        float& outContWeight, float& outActionWeight,
                                                        int32_t& outMaskIndex) const {
        outContWeight = 0.0f;
        outActionWeight = 0.0f;
        outMaskIndex = -1;
        if (!m_Program || slotIdx >= m_LayerStates.size()) return;

        const size_t compiledLayerCount = m_Program->Layers.size();
        const bool isCompiledLayer = (slotIdx < compiledLayerCount);
        const auto& runtimeSlot = m_LayerStates[slotIdx];

        if (isCompiledLayer) {
            const auto& layerDef = m_Program->Layers[slotIdx];
            outMaskIndex = layerDef.MaskIndex;
            if (currentLOD <= layerDef.MaxLOD && layerDef.ClipIndex >= 0) {
                outContWeight = (layerDef.WeightParamIndex >= 0)
                    ? std::clamp(GetSmoothedFloat(layerDef.WeightParamIndex, layerDef.DefaultWeight), 0.0f, 1.0f)
                    : layerDef.DefaultWeight;
            }
        }

        if (runtimeSlot.Action.Active && runtimeSlot.Action.ActionIndex >= 0) {
            const auto& actionDef = m_Program->Actions[static_cast<size_t>(runtimeSlot.Action.ActionIndex)];
            if (actionDef.MaskIndex >= 0) {
                outMaskIndex = actionDef.MaskIndex;
            } else if (!isCompiledLayer) {
                outMaskIndex = -1;
            }

            if (isCompiledLayer && currentLOD > m_Program->Layers[slotIdx].MaxLOD) {
                outActionWeight = 0.0f;
                return;
            }

            if (runtimeSlot.Action.FadingOut) {
                const float fadeFrac = (actionDef.FadeOutSeconds > 1e-5f)
                    ? std::clamp(runtimeSlot.Action.FadeOutElapsed / actionDef.FadeOutSeconds, 0.0f, 1.0f)
                    : 1.0f;
                outActionWeight = runtimeSlot.Action.BlendStartWeight * (1.0f - fadeFrac);
            } else {
                float fadeInW = 1.0f;
                if (actionDef.FadeInSeconds > 1e-5f && runtimeSlot.Action.Elapsed < actionDef.FadeInSeconds) {
                    const float rawIn = std::clamp(runtimeSlot.Action.Elapsed / actionDef.FadeInSeconds, 0.0f, 1.0f);
                    fadeInW = runtimeSlot.Action.ActionInertializer.Active
                        ? std::lerp(runtimeSlot.Action.BlendStartWeight, 1.0f, rawIn)
                        : rawIn;
                }
                const auto& actionClipEntry = m_Program->Clips[static_cast<size_t>(actionDef.ClipIndex)];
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
                outActionWeight = std::min(fadeInW, fadeOutW);
            }
        }
    }

    void AnimatorInstanceState::BuildActiveOpMask(PoseEvalScratch& scratch, uint8_t currentLOD) const {
        if (!m_Program) return;
        const size_t opCount = m_Program->Ops.size();
        if (scratch.ActiveOps.size() < opCount) {
            scratch.ActiveOps.resize(opCount, 0);
        }
        std::fill_n(scratch.ActiveOps.data(), opCount, uint8_t(0));

        uint32_t activeCount = 0;
        uint32_t prunedCount = 0;
        for (size_t i = 0; i < opCount; ++i) {
            const auto& op = m_Program->Ops[i];
            bool active = false;

            if (currentLOD > op.MaxLOD) {
                active = false;
            } else {
                switch (op.Kind) {
                    case CompiledPoseOpKind::SampleClip:
                    case CompiledPoseOpKind::SampleBlendSpace1D:
                    case CompiledPoseOpKind::SampleBlendSpace2D: {
                        if (op.Flags & PoseOpFlag_BaseSource) {
                            active = (m_CurrentStateIndex >= 0 && op.DataIndex == m_CurrentStateIndex &&
                                      !(m_IsTransitioning && m_InterruptedFadeActive));
                        } else if (op.Flags & PoseOpFlag_BaseTarget) {
                            active = (m_IsTransitioning && m_TargetStateIndex >= 0 && op.DataIndex == m_TargetStateIndex);
                        } else if (op.Flags & PoseOpFlag_LayerContinuous) {
                            float cw = 0.0f, aw = 0.0f;
                            int32_t mask = -1;
                            ComputeLayerSlotWeights(static_cast<size_t>(op.DataIndex), currentLOD, cw, aw, mask);
                            active = (cw > 1e-6f);
                        } else if (op.Flags & PoseOpFlag_LayerAction) {
                            float cw = 0.0f, aw = 0.0f;
                            int32_t mask = -1;
                            ComputeLayerSlotWeights(static_cast<size_t>(op.DataIndex), currentLOD, cw, aw, mask);
                            active = (aw > 1e-6f);
                        }
                        break;
                    }
                    case CompiledPoseOpKind::BlendTwoPoses: {
                        if (op.Flags & PoseOpFlag_ComposeSlotAction) {
                            float cw = 0.0f, aw = 0.0f;
                            int32_t mask = -1;
                            ComputeLayerSlotWeights(static_cast<size_t>(op.DataIndex), currentLOD, cw, aw, mask);
                            active = (aw > 1e-6f);
                        } else {
                            active = (m_IsTransitioning && m_TargetStateIndex >= 0);
                        }
                        break;
                    }
                    case CompiledPoseOpKind::ApplyInertialization:
                        active = (m_Inertializer.Active && m_Inertializer.Elapsed < m_Inertializer.Duration);
                        break;
                    case CompiledPoseOpKind::BlendLayerOverride:
                    case CompiledPoseOpKind::BlendLayerAdditive: {
                        float cw = 0.0f, aw = 0.0f;
                        int32_t mask = -1;
                        ComputeLayerSlotWeights(static_cast<size_t>(op.DataIndex), currentLOD, cw, aw, mask);
                        active = (cw > 1e-6f || aw > 1e-6f);
                        break;
                    }
                    case CompiledPoseOpKind::ApplyLocalBoneOverride:
                    case CompiledPoseOpKind::OutputPose:
                        active = true;
                        break;
                }
            }

            scratch.ActiveOps[i] = active ? 1u : 0u;
            if (active) ++activeCount;
            else ++prunedCount;
        }

        scratch.LastActiveOpCount = activeCount;
        scratch.LastPrunedOpCount = prunedCount;
    }

    void AnimatorInstanceState::ApplyInertializerToRegister(PoseRegister& reg, bool curvesOnly,
                                                            const BoneLODPlan* lodPlan) const {
        if (!m_Inertializer.Active || m_Inertializer.Elapsed >= m_Inertializer.Duration) return;
        float h0 = 0.0f, h1 = 0.0f;
        EvaluateQuinticKernel(m_Inertializer.Elapsed, m_Inertializer.Duration, h0, h1);
        if (!curvesOnly) {
            const size_t boneCount = std::min(reg.Pose.Transforms.size(), m_Inertializer.TransX0.size());
            auto applyBone = [&](size_t b) {
                auto& xf = reg.Pose.Transforms[b];
                xf.Translation += m_Inertializer.TransX0[b] * h0 + m_Inertializer.TransV0[b] * h1;
                const glm::vec3 pRot = m_Inertializer.RotX0[b] * h0 + m_Inertializer.RotV0[b] * h1;
                xf.Rotation = glm::normalize(QuatExpOffset(pRot) * glm::normalize(xf.Rotation));
                xf.Scale = glm::max(xf.Scale + m_Inertializer.ScaleX0[b] * h0 + m_Inertializer.ScaleV0[b] * h1, glm::vec3(1e-4f));
            };
            if (lodPlan && lodPlan->IsValidFor(boneCount) && !lodPlan->IsFullSkeleton()) {
                for (uint32_t b : lodPlan->RetainedOrder) {
                    applyBone(static_cast<size_t>(b));
                }
            } else {
                for (size_t b = 0; b < boneCount; ++b) {
                    applyBone(b);
                }
            }
        }
        const size_t curveCount = std::min(reg.Curves.size(), m_Inertializer.CurveX0.size());
        for (size_t c = 0; c < curveCount; ++c) {
            reg.Curves[c] += m_Inertializer.CurveX0[c] * h0 + m_Inertializer.CurveV0[c] * h1;
        }
    }

    void AnimatorInstanceState::CaptureInertializationOnTransition(const AnimationPose& srcPose, const float* srcCurves,
                                                                   const AnimationPose& prevSrcPose, const float* prevSrcCurves,
                                                                   float srcDt, int32_t targetStateIndex, float blendDuration,
                                                                   PoseEvalScratch& scratch) {
        if (!m_Program || !m_Program->Rig || blendDuration <= 1e-5f) {
            m_Inertializer.Active = false;
            return;
        }
        const size_t boneCount = m_Program->Rig->GetBoneCount();
        const size_t curveCount = m_Program->CurveNames.size();
        scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                               static_cast<uint32_t>(boneCount),
                               static_cast<uint32_t>(curveCount),
                               std::max<size_t>(1u, m_Program->Ops.size()));

        constexpr float kEps = 1e-3f;
        const float targetSpeed = (targetStateIndex >= 0 && static_cast<size_t>(targetStateIndex) < m_Program->States.size())
            ? std::max(0.0f, m_Program->States[static_cast<size_t>(targetStateIndex)].SpeedMultiplier)
            : 1.0f;
        const float dstDur = std::max(1e-5f, GetStateEffectiveDuration(targetStateIndex, true));
        const double dstAdvanceEps = static_cast<double>(kEps) * static_cast<double>(targetSpeed);
        const double dstPhaseEps = dstAdvanceEps / static_cast<double>(dstDur);

        auto& regDst0 = scratch.Registers[2];
        auto& regDstEps = scratch.Registers[3];
        SampleStatePoseAndCurves(targetStateIndex, 0.0, 0.0, nullptr, scratch,
                                 &regDst0.Pose, curveCount ? regDst0.Curves.data() : nullptr);
        SampleStatePoseAndCurves(targetStateIndex, dstPhaseEps, dstAdvanceEps, nullptr, scratch,
                                 &regDstEps.Pose, curveCount ? regDstEps.Curves.data() : nullptr);

        m_Inertializer.Active = true;
        m_Inertializer.Elapsed = 0.0f;
        m_Inertializer.Duration = blendDuration;

        const float invSrcDt = (srcDt > 1e-6f) ? (1.0f / srcDt) : 0.0f;
        const float invDstDt = 1.0f / kEps;
        const bool havePrev = (invSrcDt > 0.0f) && (prevSrcPose.Transforms.size() == boneCount);

        for (size_t b = 0; b < boneCount; ++b) {
            const auto& s0 = srcPose.Transforms[b];
            const auto& d0 = regDst0.Pose.Transforms[b];
            const auto& de = regDstEps.Pose.Transforms[b];

            m_Inertializer.TransX0[b] = s0.Translation - d0.Translation;
            const glm::vec3 vSrcT = havePrev ? (s0.Translation - prevSrcPose.Transforms[b].Translation) * invSrcDt : glm::vec3(0.0f);
            const glm::vec3 vDstT = (de.Translation - d0.Translation) * invDstDt;
            m_Inertializer.TransV0[b] = vSrcT - vDstT;

            m_Inertializer.RotX0[b] = QuatLogDiff(s0.Rotation, d0.Rotation);
            const glm::vec3 vSrcR = havePrev ? QuatLogDiff(s0.Rotation, prevSrcPose.Transforms[b].Rotation) * invSrcDt : glm::vec3(0.0f);
            const glm::vec3 vDstR = QuatLogDiff(de.Rotation, d0.Rotation) * invDstDt;
            m_Inertializer.RotV0[b] = vSrcR - vDstR;

            m_Inertializer.ScaleX0[b] = s0.Scale - d0.Scale;
            const glm::vec3 vSrcS = havePrev ? (s0.Scale - prevSrcPose.Transforms[b].Scale) * invSrcDt : glm::vec3(0.0f);
            const glm::vec3 vDstS = (de.Scale - d0.Scale) * invDstDt;
            m_Inertializer.ScaleV0[b] = vSrcS - vDstS;
        }
        for (size_t c = 0; c < curveCount; ++c) {
            const float s0c = srcCurves ? srcCurves[c] : 0.0f;
            const float d0c = regDst0.Curves[c];
            const float dec = regDstEps.Curves[c];
            m_Inertializer.CurveX0[c] = s0c - d0c;
            const float vSrcC = (havePrev && prevSrcCurves) ? (s0c - prevSrcCurves[c]) * invSrcDt : 0.0f;
            const float vDstC = (dec - d0c) * invDstDt;
            m_Inertializer.CurveV0[c] = vSrcC - vDstC;
        }
    }

    bool AnimatorInstanceState::CheckAndStartTransition(bool allowInterruption, PoseEvalScratch& scratch) {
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

            const size_t boneCount = m_Program->Rig ? m_Program->Rig->GetBoneCount() : 0;
            const size_t curveCount = m_Program->CurveNames.size();
            scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                                   static_cast<uint32_t>(boneCount),
                                   static_cast<uint32_t>(curveCount),
                                   std::max<size_t>(1u, m_Program->Ops.size()));

            auto resetTargetCursors = [&]() {
                for (auto& ch : m_BaseTargetCursors.ChannelCursors) std::fill(ch.begin(), ch.end(), ChannelKeyCursor{});
                for (auto& cu : m_BaseTargetCursors.CurveCursors) std::fill(cu.begin(), cu.end(), CurveKeyCursor{});
            };
            auto resetSourceCursors = [&]() {
                for (auto& ch : m_BaseSourceCursors.ChannelCursors) std::fill(ch.begin(), ch.end(), ChannelKeyCursor{});
                for (auto& cu : m_BaseSourceCursors.CurveCursors) std::fill(cu.begin(), cu.end(), CurveKeyCursor{});
            };

            if (t.CrossfadeSeconds <= 0.0f) {
                m_CurrentStateIndex = t.ToStateIndex;
                m_CurrentPhase = 0.0;
                m_CurrentTime = 0.0;
                m_BasePlaybackId = ++m_NextPlaybackId;
                m_BaseEmitZeroPending = true;
                resetSourceCursors();
                m_IsTransitioning = false;
                m_TargetStateIndex = -1;
                m_TargetPhase = 0.0;
                m_TargetTime = 0.0;
                m_TransitionDuration = 0.0f;
                m_TransitionElapsed = 0.0f;
                m_ActiveTransitionPriority = -2147483647;
                m_InterruptedFadeActive = false;
                m_Inertializer.Active = false;
                m_Inertializer.Elapsed = 0.0f;
            } else if (t.BlendMode == TransitionBlendMode::Inertialize) {
                constexpr float kEps = 1e-3f;
                auto& regSrc0 = scratch.Registers[0];
                auto& regSrcPrev = scratch.Registers[1];
                float* curves0 = curveCount ? regSrc0.Curves.data() : nullptr;
                float* curvesPrev = curveCount ? regSrcPrev.Curves.data() : nullptr;

                auto computePrevStateSample = [&](int32_t stIdx, double phase, double time, AnimationPose& outP, float* outC) {
                    const auto& st = m_Program->States[static_cast<size_t>(stIdx)];
                    const float stSpd = std::max(0.0f, st.SpeedMultiplier);
                    const double stDur = std::max(1e-5f, GetStateEffectiveDuration(stIdx, true));
                    const double dtClip = static_cast<double>(kEps) * static_cast<double>(stSpd);
                    const double prevTime = st.Loop ? (time - dtClip) : std::max(0.0, time - dtClip);
                    const double prevPhase = st.Loop ? (phase - dtClip / stDur) : std::max(0.0, prevTime / stDur);
                    SampleStatePoseAndCurves(stIdx, prevPhase, prevTime, nullptr, scratch, &outP, outC);
                };

                if (m_IsTransitioning && m_TargetStateIndex >= 0) {
                    const float alpha = GetTransitionProgress();
                    const float alphaPrev = (m_TransitionDuration > 1e-6f)
                        ? std::clamp((m_TransitionElapsed - kEps) / m_TransitionDuration, 0.0f, 1.0f)
                        : alpha;
                    auto& regTgt = scratch.Registers[2];
                    auto& regTgtPrev = scratch.Registers[3];
                    float* tCurves0 = curveCount ? regTgt.Curves.data() : nullptr;
                    float* tCurvesPrev = curveCount ? regTgtPrev.Curves.data() : nullptr;
                    SampleStatePoseAndCurves(m_TargetStateIndex, m_TargetPhase, m_TargetTime, nullptr, scratch, &regTgt.Pose, tCurves0);
                    computePrevStateSample(m_TargetStateIndex, m_TargetPhase, m_TargetTime, regTgtPrev.Pose, tCurvesPrev);

                    if (m_InterruptedFadeActive) {
                        AnimationPose::BlendInPlace(m_InterruptedBasePose, regTgt.Pose, alpha, regSrc0.Pose);
                        AnimationPose::BlendInPlace(m_InterruptedBasePose, regTgtPrev.Pose, alphaPrev, regSrcPrev.Pose);
                        for (size_t c = 0; c < curveCount; ++c) {
                            regSrc0.Curves[c] = std::lerp(m_InterruptedBaseCurves[c], regTgt.Curves[c], alpha);
                            regSrcPrev.Curves[c] = std::lerp(m_InterruptedBaseCurves[c], regTgtPrev.Curves[c], alphaPrev);
                        }
                    } else {
                        auto& regSrcTmp = scratch.Registers[1];
                        SampleStatePoseAndCurves(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, nullptr, scratch,
                                                 &regSrcTmp.Pose, curveCount ? regSrcTmp.Curves.data() : nullptr);
                        AnimationPose::BlendInPlace(regSrcTmp.Pose, regTgt.Pose, alpha, regSrc0.Pose);
                        for (size_t c = 0; c < curveCount; ++c) {
                            regSrc0.Curves[c] = std::lerp(regSrcTmp.Curves[c], regTgt.Curves[c], alpha);
                        }
                        computePrevStateSample(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, regSrcTmp.Pose,
                                               curveCount ? regSrcTmp.Curves.data() : nullptr);
                        AnimationPose::BlendInPlace(regSrcTmp.Pose, regTgtPrev.Pose, alphaPrev, regSrcPrev.Pose);
                        for (size_t c = 0; c < curveCount; ++c) {
                            regSrcPrev.Curves[c] = std::lerp(regSrcTmp.Curves[c], regTgtPrev.Curves[c], alphaPrev);
                        }
                    }
                } else {
                    SampleStatePoseAndCurves(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, nullptr, scratch, &regSrc0.Pose, curves0);
                    computePrevStateSample(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, regSrcPrev.Pose, curvesPrev);
                }

                // Fold currently active base inertializer into outgoing state sample + derivative if active.
                if (m_Inertializer.Active && m_Inertializer.Elapsed < m_Inertializer.Duration) {
                    const float t0 = m_Inertializer.Elapsed;
                    const float tPrev = t0 - kEps;
                    float h0 = 0.0f, h1 = 0.0f;
                    EvaluateQuinticKernel(t0, m_Inertializer.Duration, h0, h1);
                    float ph0 = 1.0f, ph1 = tPrev;
                    if (tPrev >= 0.0f) {
                        EvaluateQuinticKernel(tPrev, m_Inertializer.Duration, ph0, ph1);
                    }
                    for (size_t b = 0; b < boneCount; ++b) {
                        regSrc0.Pose.Transforms[b].Translation += m_Inertializer.TransX0[b] * h0 + m_Inertializer.TransV0[b] * h1;
                        regSrc0.Pose.Transforms[b].Rotation = glm::normalize(QuatExpOffset(m_Inertializer.RotX0[b] * h0 + m_Inertializer.RotV0[b] * h1) * glm::normalize(regSrc0.Pose.Transforms[b].Rotation));
                        regSrc0.Pose.Transforms[b].Scale = glm::max(regSrc0.Pose.Transforms[b].Scale + m_Inertializer.ScaleX0[b] * h0 + m_Inertializer.ScaleV0[b] * h1, glm::vec3(1e-4f));
                        regSrcPrev.Pose.Transforms[b].Translation += m_Inertializer.TransX0[b] * ph0 + m_Inertializer.TransV0[b] * ph1;
                        regSrcPrev.Pose.Transforms[b].Rotation = glm::normalize(QuatExpOffset(m_Inertializer.RotX0[b] * ph0 + m_Inertializer.RotV0[b] * ph1) * glm::normalize(regSrcPrev.Pose.Transforms[b].Rotation));
                        regSrcPrev.Pose.Transforms[b].Scale = glm::max(regSrcPrev.Pose.Transforms[b].Scale + m_Inertializer.ScaleX0[b] * ph0 + m_Inertializer.ScaleV0[b] * ph1, glm::vec3(1e-4f));
                    }
                    for (size_t c = 0; c < curveCount; ++c) {
                        regSrc0.Curves[c] += m_Inertializer.CurveX0[c] * h0 + m_Inertializer.CurveV0[c] * h1;
                        regSrcPrev.Curves[c] += m_Inertializer.CurveX0[c] * ph0 + m_Inertializer.CurveV0[c] * ph1;
                    }
                }

                CaptureInertializationOnTransition(regSrc0.Pose, curves0, regSrcPrev.Pose, curvesPrev,
                                                   kEps, t.ToStateIndex, t.CrossfadeSeconds, scratch);

                m_CurrentStateIndex = t.ToStateIndex;
                m_CurrentPhase = 0.0;
                m_CurrentTime = 0.0;
                m_BasePlaybackId = ++m_NextPlaybackId;
                m_BaseEmitZeroPending = true;
                resetSourceCursors();
                m_IsTransitioning = false;
                m_TargetStateIndex = -1;
                m_TargetPhase = 0.0;
                m_TargetTime = 0.0;
                m_TargetEmitZeroPending = false;
                m_TransitionDuration = 0.0f;
                m_TransitionElapsed = 0.0f;
                m_ActiveTransitionPriority = -2147483647;
                m_InterruptedFadeActive = false;
            } else {
                if (m_IsTransitioning) {
                    auto& regSrc = scratch.Registers[0];
                    auto& regTgt = scratch.Registers[1];
                    const float alpha = GetTransitionProgress();
                    SampleStatePoseAndCurves(m_TargetStateIndex, m_TargetPhase, m_TargetTime, nullptr, scratch,
                                             &regTgt.Pose, curveCount ? regTgt.Curves.data() : nullptr);
                    if (m_InterruptedFadeActive) {
                        AnimationPose::BlendInPlace(m_InterruptedBasePose, regTgt.Pose, alpha, m_InterruptedBasePose);
                        for (size_t c = 0; c < curveCount; ++c) {
                            m_InterruptedBaseCurves[c] = std::lerp(m_InterruptedBaseCurves[c], regTgt.Curves[c], alpha);
                        }
                    } else {
                        SampleStatePoseAndCurves(m_CurrentStateIndex, m_CurrentPhase, m_CurrentTime, nullptr, scratch,
                                                 &regSrc.Pose, curveCount ? regSrc.Curves.data() : nullptr);
                        AnimationPose::BlendInPlace(regSrc.Pose, regTgt.Pose, alpha, m_InterruptedBasePose);
                        for (size_t c = 0; c < curveCount; ++c) {
                            m_InterruptedBaseCurves[c] = std::lerp(regSrc.Curves[c], regTgt.Curves[c], alpha);
                        }
                    }
                    m_InterruptedFadeActive = true;
                    m_CurrentStateIndex = m_TargetStateIndex;
                    m_CurrentPhase = m_TargetPhase;
                    m_CurrentTime = m_TargetTime;
                    m_BasePlaybackId = m_TargetPlaybackId;
                    m_BaseEmitZeroPending = false;
                    m_BaseSourceCursors = m_BaseTargetCursors;
                } else {
                    m_InterruptedFadeActive = false;
                }
                m_IsTransitioning = true;
                m_TargetStateIndex = t.ToStateIndex;
                m_TargetPhase = 0.0;
                m_TargetTime = 0.0;
                m_TargetPlaybackId = ++m_NextPlaybackId;
                m_TargetEmitZeroPending = true;
                resetTargetCursors();
                m_TransitionDuration = t.CrossfadeSeconds;
                m_TransitionElapsed = 0.0f;
                m_ActiveTransitionPriority = t.Priority;
                m_Inertializer.Active = false;
                m_Inertializer.Elapsed = 0.0f;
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

    void AnimatorInstanceState::ExecuteActiveOps(PoseEvalScratch& scratch, uint32_t activeBoneCount,
                                                 const BoneLODPlan* lodPlan) {
        ExecuteActiveOpsInternal(scratch, activeBoneCount, false, lodPlan);
    }

    void AnimatorInstanceState::SampleActiveCurvesOnly(PoseEvalScratch& scratch) {
        if (!m_Program || m_Program->CurveNames.empty()) return;
        ExecuteActiveOpsInternal(scratch, 0, true, nullptr);
    }

    void AnimatorInstanceState::ExecuteActiveOpsInternal(PoseEvalScratch& scratch, uint32_t activeBoneCount,
                                                         bool curvesOnly, const BoneLODPlan* lodPlan) {
        if (!m_Program || !m_Program->Rig) return;
        const auto& rig = *m_Program->Rig;
        const size_t boneCount = rig.GetBoneCount();
        const bool hasLODPlan = !curvesOnly && lodPlan && lodPlan->IsValidFor(boneCount);
        const bool maskedLOD = hasLODPlan && !lodPlan->IsFullSkeleton();
        const size_t curveCount = m_Program->CurveNames.size();
        const size_t opCount = m_Program->Ops.size();

        auto copyPoseBones = [&](const AnimationPose& src, AnimationPose& dst) {
            if (maskedLOD) {
                if (dst.Transforms.size() != boneCount) dst.Transforms = m_Program->BindPoseTransforms;
                for (uint32_t b : lodPlan->RetainedOrder) {
                    dst.Transforms[b] = src.Transforms[b];
                }
            } else {
                for (size_t b = 0; b < boneCount; ++b) {
                    dst.Transforms[b] = src.Transforms[b];
                }
            }
            dst.BindSkeleton(rig);
        };
        auto blendPosesLOD = [&](const AnimationPose& a, const AnimationPose& b, float w, AnimationPose& dst) {
            if (maskedLOD) {
                AnimationPose::BlendInPlaceMasked(a, b, w, *lodPlan, dst);
            } else {
                AnimationPose::BlendInPlace(a, b, w, dst);
            }
        };

        scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                               static_cast<uint32_t>(boneCount),
                               static_cast<uint32_t>(curveCount),
                               opCount);
        if (scratch.ActiveOps.size() < opCount) {
            BuildActiveOpMask(scratch, 0);
        }

        const uint16_t accReg = !m_Program->Ops.empty() ? m_Program->Ops.back().SrcRegA : 0u;
        if (m_CurrentStateIndex < 0 && accReg < scratch.Registers.size()) {
            if (!curvesOnly) scratch.Registers[accReg].Pose.InitFromSkeletonBindPose(rig);
            std::fill(scratch.Registers[accReg].Curves.begin(), scratch.Registers[accReg].Curves.end(), 0.0f);
        }

        bool rootMotionCompensated = curvesOnly;
        auto compensateBaseRootMotion = [&](PoseRegister& baseReg) {
            if (rootMotionCompensated) return;
            rootMotionCompensated = true;
            const int32_t dominantState = (m_IsTransitioning && GetTransitionProgress() >= 0.5f && m_TargetStateIndex >= 0)
                ? m_TargetStateIndex : m_CurrentStateIndex;
            const int32_t domClipIdx = GetStateDominantClipIndex(dominantState, true);
            if (domClipIdx >= 0) {
                const auto& entry = m_Program->Clips[static_cast<size_t>(domClipIdx)];
                const auto& rm = entry.Clip->GetRootMotion();
                if (rm.Mode != RootMotionMode::None && entry.LocomotionBoneIndex >= 0 &&
                    static_cast<size_t>(entry.LocomotionBoneIndex) < boneCount) {
                    auto& xf = baseReg.Pose.Transforms[static_cast<size_t>(entry.LocomotionBoneIndex)];
                    if (rm.ExtractTranslationX) xf.Translation.x = entry.LocomotionBindTransform.Translation.x;
                    if (rm.ExtractTranslationZ) xf.Translation.z = entry.LocomotionBindTransform.Translation.z;
                    if (rm.ExtractYaw) xf.Rotation = RemoveYawFromQuat(xf.Rotation, entry.LocomotionBindTransform.Rotation);
                }
            }
        };

        for (size_t opIdx = 0; opIdx < opCount; ++opIdx) {
            if (!scratch.ActiveOps[opIdx]) continue;
            const auto& op = m_Program->Ops[opIdx];

            if (!rootMotionCompensated &&
                (op.Kind == CompiledPoseOpKind::BlendLayerOverride ||
                 op.Kind == CompiledPoseOpKind::BlendLayerAdditive ||
                 op.Kind == CompiledPoseOpKind::ApplyLocalBoneOverride ||
                 op.Kind == CompiledPoseOpKind::OutputPose)) {
                compensateBaseRootMotion(scratch.Registers[op.SrcRegA]);
            }

            switch (op.Kind) {
                case CompiledPoseOpKind::SampleClip:
                case CompiledPoseOpKind::SampleBlendSpace1D:
                case CompiledPoseOpKind::SampleBlendSpace2D: {
                    auto& dst = scratch.Registers[op.DstReg];
                    AnimationPose* dstPose = curvesOnly ? nullptr : &dst.Pose;
                    float* dstC = curveCount ? dst.Curves.data() : nullptr;
                    const BoneLODPlan* samplePlan = maskedLOD ? lodPlan : nullptr;
                    if (op.Flags & PoseOpFlag_BaseSource) {
                        SampleStatePoseAndCurves(op.DataIndex, m_CurrentPhase, m_CurrentTime, &m_BaseSourceCursors,
                                                 scratch, dstPose, dstC, samplePlan);
                    } else if (op.Flags & PoseOpFlag_BaseTarget) {
                        SampleStatePoseAndCurves(op.DataIndex, m_TargetPhase, m_TargetTime, &m_BaseTargetCursors,
                                                 scratch, dstPose, dstC, samplePlan);
                    } else if (op.Flags & PoseOpFlag_LayerContinuous) {
                        const auto& layerDef = m_Program->Layers[static_cast<size_t>(op.DataIndex)];
                        auto& rt = m_LayerStates[static_cast<size_t>(op.DataIndex)];
                        SampleClipAndCurves(layerDef.ClipIndex, static_cast<float>(rt.ContinuousTime), layerDef.Loop,
                                            rt.ContinuousChannelCursors.empty() ? nullptr : rt.ContinuousChannelCursors.data(),
                                            rt.ContinuousCurveCursors.empty() ? nullptr : rt.ContinuousCurveCursors.data(),
                                            dstPose, dstC, samplePlan);
                    } else if (op.Flags & PoseOpFlag_LayerAction) {
                        auto& rt = m_LayerStates[static_cast<size_t>(op.DataIndex)];
                        const auto& actionDef = m_Program->Actions[static_cast<size_t>(rt.Action.ActionIndex)];
                        SampleClipAndCurves(actionDef.ClipIndex, static_cast<float>(rt.Action.ClipTime), false,
                                            rt.ActionChannelCursors.empty() ? nullptr : rt.ActionChannelCursors.data(),
                                            rt.ActionCurveCursors.empty() ? nullptr : rt.ActionCurveCursors.data(),
                                            dstPose, dstC, samplePlan);
                        if (rt.Action.ActionInertializer.Active &&
                            rt.Action.ActionInertializer.Elapsed < rt.Action.ActionInertializer.Duration) {
                            float h0 = 0.0f, h1 = 0.0f;
                            EvaluateQuinticKernel(rt.Action.ActionInertializer.Elapsed,
                                                  rt.Action.ActionInertializer.Duration, h0, h1);
                            if (!curvesOnly) {
                                auto applyActionBone = [&](size_t b) {
                                    auto& xf = dst.Pose.Transforms[b];
                                    xf.Translation += rt.Action.ActionInertializer.TransX0[b] * h0 + rt.Action.ActionInertializer.TransV0[b] * h1;
                                    const glm::vec3 pRot = rt.Action.ActionInertializer.RotX0[b] * h0 + rt.Action.ActionInertializer.RotV0[b] * h1;
                                    xf.Rotation = glm::normalize(QuatExpOffset(pRot) * glm::normalize(xf.Rotation));
                                    xf.Scale = glm::max(xf.Scale + rt.Action.ActionInertializer.ScaleX0[b] * h0 + rt.Action.ActionInertializer.ScaleV0[b] * h1, glm::vec3(1e-4f));
                                };
                                if (maskedLOD) {
                                    for (uint32_t b : lodPlan->RetainedOrder) applyActionBone(static_cast<size_t>(b));
                                } else {
                                    for (size_t b = 0; b < boneCount; ++b) applyActionBone(b);
                                }
                            }
                            for (size_t c = 0; c < curveCount; ++c) {
                                dst.Curves[c] += rt.Action.ActionInertializer.CurveX0[c] * h0 + rt.Action.ActionInertializer.CurveV0[c] * h1;
                            }
                        } else if (!curvesOnly && rt.Action.HasInterruptedPose && rt.Action.InterruptedFadeDuration > 1e-5f) {
                            const float blendT = std::clamp(rt.Action.InterruptedFadeElapsed /
                                rt.Action.InterruptedFadeDuration, 0.0f, 1.0f);
                            if (blendT < 1.0f - 1e-5f) {
                                blendPosesLOD(rt.Action.InterruptedPose, dst.Pose, blendT, dst.Pose);
                            }
                        }
                    }
                    break;
                }
                case CompiledPoseOpKind::BlendTwoPoses: {
                    auto& dst = scratch.Registers[op.DstReg];
                    auto& regB = scratch.Registers[op.SrcRegB];
                    if (op.Flags & PoseOpFlag_ComposeSlotAction) {
                        float cw = 0.0f, aw = 0.0f;
                        int32_t mask = -1;
                        ComputeLayerSlotWeights(static_cast<size_t>(op.DataIndex), 0, cw, aw, mask);
                        if (cw > 1e-6f) {
                            auto& regA = scratch.Registers[op.SrcRegA];
                            if (!curvesOnly) blendPosesLOD(regA.Pose, regB.Pose, aw, dst.Pose);
                            for (size_t c = 0; c < curveCount; ++c) {
                                dst.Curves[c] = std::lerp(regA.Curves[c], regB.Curves[c], aw);
                            }
                        } else {
                            if (!curvesOnly) {
                                copyPoseBones(regB.Pose, dst.Pose);
                            }
                            for (size_t c = 0; c < curveCount; ++c) {
                                dst.Curves[c] = regB.Curves[c];
                            }
                        }
                    } else {
                        const float alpha = GetTransitionProgress();
                        if (m_InterruptedFadeActive) {
                            if (!curvesOnly) blendPosesLOD(m_InterruptedBasePose, regB.Pose, alpha, dst.Pose);
                            for (size_t c = 0; c < curveCount; ++c) {
                                dst.Curves[c] = std::lerp(m_InterruptedBaseCurves[c], regB.Curves[c], alpha);
                            }
                        } else {
                            auto& regA = scratch.Registers[op.SrcRegA];
                            if (!curvesOnly) blendPosesLOD(regA.Pose, regB.Pose, alpha, dst.Pose);
                            for (size_t c = 0; c < curveCount; ++c) {
                                dst.Curves[c] = std::lerp(regA.Curves[c], regB.Curves[c], alpha);
                            }
                        }
                    }
                    break;
                }
                case CompiledPoseOpKind::ApplyInertialization: {
                    ApplyInertializerToRegister(scratch.Registers[op.DstReg], curvesOnly, maskedLOD ? lodPlan : nullptr);
                    break;
                }
                case CompiledPoseOpKind::BlendLayerOverride:
                case CompiledPoseOpKind::BlendLayerAdditive: {
                    const size_t slotIdx = static_cast<size_t>(op.DataIndex);
                    float cw = 0.0f, aw = 0.0f;
                    int32_t maskIndex = -1;
                    ComputeLayerSlotWeights(slotIdx, 0, cw, aw, maskIndex);

                    float layerWeight = 0.0f;
                    AnimationLayerMode layerMode = AnimationLayerMode::Override;
                    const AnimationPose* additiveRefPose = nullptr;
                    const bool isCompiledLayer = (slotIdx < m_Program->Layers.size());
                    if (isCompiledLayer && cw > 1e-6f) {
                        const auto& layerDef = m_Program->Layers[slotIdx];
                        layerMode = layerDef.Mode;
                        layerWeight = (aw > 1e-6f) ? std::max(cw, aw) : cw;
                        if (layerDef.Mode == AnimationLayerMode::Additive) {
                            additiveRefPose = &layerDef.ReferencePose;
                        }
                    } else if (aw > 1e-6f) {
                        layerWeight = aw;
                        layerMode = AnimationLayerMode::Override;
                    }

                    if (layerWeight <= 1e-6f) break;

                    auto& dst = scratch.Registers[op.DstReg];
                    const auto& regA = scratch.Registers[op.SrcRegA];
                    const auto& regB = scratch.Registers[op.SrcRegB];
                    if (op.DstReg != op.SrcRegA) {
                        if (!curvesOnly) {
                            copyPoseBones(regA.Pose, dst.Pose);
                        }
                        for (size_t c = 0; c < curveCount; ++c) {
                            dst.Curves[c] = regA.Curves[c];
                        }
                    }

                    if (!curvesOnly) {
                        const std::vector<float>* maskWeights =
                            (maskIndex >= 0 && static_cast<size_t>(maskIndex) < m_Program->Masks.size())
                                ? &m_Program->Masks[static_cast<size_t>(maskIndex)].JointWeights
                                : nullptr;

                        auto composeLayerBone = [&](size_t b) {
                            const float maskW = maskWeights ? (*maskWeights)[b] : 1.0f;
                            const float effW = std::clamp(layerWeight * maskW, 0.0f, 1.0f);
                            if (effW <= 1e-6f) return;

                            const BoneTransform& layerXf = regB.Pose.Transforms[b];
                            BoneTransform& dstXf = dst.Pose.Transforms[b];

                            if (layerMode == AnimationLayerMode::Override || !additiveRefPose) {
                                dstXf = BoneTransform::Blend(dstXf, layerXf, effW);
                            } else {
                                const BoneTransform& refXf = additiveRefPose->Transforms[b];
                                dstXf.Translation += (layerXf.Translation - refXf.Translation) * effW;

                                const glm::quat refQ = glm::normalize(refXf.Rotation);
                                const glm::quat layerQ = glm::normalize(layerXf.Rotation);
                                glm::quat deltaQ = layerQ * glm::inverse(refQ);
                                if (deltaQ.w < 0.0f) deltaQ = -deltaQ;
                                const glm::quat scaledDelta = glm::normalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), deltaQ, effW));
                                dstXf.Rotation = glm::normalize(scaledDelta * glm::normalize(dstXf.Rotation));

                                for (int axis = 0; axis < 3; ++axis) {
                                    const float refS = refXf.Scale[axis];
                                    const float layerS = layerXf.Scale[axis];
                                    if (std::abs(refS) < 1e-5f || (layerS * refS) <= 0.0f) {
                                        m_AdditiveScaleClampWarning = true;
                                        continue;
                                    }
                                    const float ratio = layerS / refS;
                                    dstXf.Scale[axis] *= std::lerp(1.0f, ratio, effW);
                                }
                            }
                        };
                        if (maskedLOD) {
                            for (uint32_t b : lodPlan->RetainedOrder) composeLayerBone(static_cast<size_t>(b));
                        } else {
                            for (size_t b = 0; b < boneCount; ++b) composeLayerBone(b);
                        }
                    }

                    for (size_t c = 0; c < curveCount; ++c) {
                        if (layerMode == AnimationLayerMode::Override || !additiveRefPose) {
                            dst.Curves[c] = std::lerp(dst.Curves[c], regB.Curves[c], layerWeight);
                        } else {
                            dst.Curves[c] += regB.Curves[c] * layerWeight;
                        }
                    }
                    break;
                }
                case CompiledPoseOpKind::ApplyLocalBoneOverride: {
                    if (op.DstReg != op.SrcRegA) {
                        auto& dst = scratch.Registers[op.DstReg];
                        const auto& regA = scratch.Registers[op.SrcRegA];
                        if (!curvesOnly) {
                            copyPoseBones(regA.Pose, dst.Pose);
                        }
                        for (size_t c = 0; c < curveCount; ++c) {
                            dst.Curves[c] = regA.Curves[c];
                        }
                    }
                    break;
                }
                case CompiledPoseOpKind::OutputPose: {
                    const auto& srcReg = scratch.Registers[op.SrcRegA];
                    for (size_t c = 0; c < curveCount; ++c) {
                        m_FinalCurves[c] = srcReg.Curves[c];
                    }
                    if (!curvesOnly) {
                        if (hasLODPlan) {
                            if (m_FinalLocalPose.Transforms.size() != boneCount) {
                                m_FinalLocalPose.Transforms = m_Program->BindPoseTransforms;
                            }
                            if (maskedLOD) {
                                for (uint32_t b : lodPlan->RetainedOrder) {
                                    m_FinalLocalPose.Transforms[b] = srcReg.Pose.Transforms[b];
                                }
                                for (uint32_t j : lodPlan->PrunedOrder) {
                                    m_FinalLocalPose.Transforms[j] = m_Program->BindPoseTransforms[j];
                                }
                            } else {
                                for (size_t b = 0; b < boneCount; ++b) {
                                    m_FinalLocalPose.Transforms[b] = srcReg.Pose.Transforms[b];
                                }
                            }
                            m_FinalLocalPose.BindSkeleton(rig);
                            m_FinalLocalPose.ComputeSkinningMatricesWithLOD(rig, *lodPlan, scratch.ScratchGlobals, m_SkinningMatrices);
                            for (size_t b = 0; b < boneCount; ++b) {
                                m_GlobalMatrices[b] = b < scratch.ScratchGlobals.size() ? scratch.ScratchGlobals[b] : glm::mat4(1.0f);
                            }
                        } else {
                            for (size_t b = 0; b < boneCount; ++b) {
                                m_FinalLocalPose.Transforms[b] = srcReg.Pose.Transforms[b];
                            }
                            m_FinalLocalPose.BindSkeleton(rig);

                            if (rig.IsTopologicallyOrdered()) {
                                m_FinalLocalPose.ComputeLinearGlobalMatrices(rig, activeBoneCount, scratch.ScratchGlobals);
                            } else {
                                m_FinalLocalPose.ComputeGlobalMatricesWithOrder(rig, m_Program->EvalOrder, scratch.ScratchGlobals);
                            }
                            const auto& bones = rig.GetBones();
                            for (size_t b = 0; b < boneCount; ++b) {
                                m_GlobalMatrices[b] = scratch.ScratchGlobals[b];
                                m_SkinningMatrices[b] = scratch.ScratchGlobals[b] * bones[b].InverseBindMatrix;
                            }
                        }
                    }
                    break;
                }
            }
        }
    }

    void AnimatorInstanceState::UpdateAndPrune(float fixedDt, PoseEvalScratch& scratch, uint8_t currentLOD) {
        if (!m_Program || !m_Program->Rig) return;
        if (!std::isfinite(fixedDt) || fixedDt < 0.0f) return;

        const size_t boneCount = m_Program->Rig->GetBoneCount();
        const size_t curveCount = m_Program->CurveNames.size();
        scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                               static_cast<uint32_t>(boneCount),
                               static_cast<uint32_t>(curveCount),
                               m_Program->Ops.size());

        m_CommittedEvents.clear();
        m_EventsOverflowed = false;
        m_RootMotionDelta = {};
        m_AdditiveScaleClampWarning = false;

        if (fixedDt == 0.0f) {
            BuildActiveOpMask(scratch, currentLOD);
            m_LastActiveOpCount = scratch.LastActiveOpCount;
            m_LastPrunedOpCount = scratch.LastPrunedOpCount;
            return;
        }

        // Snapshot previous tick pose/curves before stepping.
        for (size_t b = 0; b < boneCount && b < m_FinalLocalPose.Transforms.size() && b < m_PrevEvaluatedPose.Transforms.size(); ++b) {
            m_PrevEvaluatedPose.Transforms[b] = m_FinalLocalPose.Transforms[b];
        }
        for (size_t c = 0; c < curveCount && c < m_FinalCurves.size() && c < m_PrevEvaluatedCurves.size(); ++c) {
            m_PrevEvaluatedCurves[c] = m_FinalCurves[c];
        }
        m_LastEvalDt = fixedDt;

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
                const bool triggered = CheckAndStartTransition(true, scratch);
                if (triggered && !m_IsTransitioning && m_CurrentTime == 0.0 && m_Inertializer.Active == false &&
                    remainingDt > 1e-6f && hops < MaxHops) {
                    // Instant zero-duration transition; allow chained instant transitions on remainingDt.
                    continue;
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
                        m_BaseSourceCursors = m_BaseTargetCursors;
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
                    if (m_Inertializer.Active) {
                        m_Inertializer.Elapsed += stepDt;
                        if (m_Inertializer.Elapsed >= m_Inertializer.Duration) {
                            m_Inertializer.Active = false;
                        }
                    }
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
                if (runtimeSlot.Action.ActionInertializer.Active) {
                    runtimeSlot.Action.ActionInertializer.Elapsed += fixedDt;
                    if (runtimeSlot.Action.ActionInertializer.Elapsed >= runtimeSlot.Action.ActionInertializer.Duration) {
                        runtimeSlot.Action.ActionInertializer.Active = false;
                    }
                }
                runtimeSlot.Action.ClipTime += adv;

                if (runtimeSlot.Action.FadingOut) {
                    runtimeSlot.Action.FadeOutElapsed += fixedDt;
                    if (runtimeSlot.Action.FadeOutElapsed >= actionDef.FadeOutSeconds) {
                        runtimeSlot.Action.Active = false;
                        runtimeSlot.Action.FadingOut = false;
                        runtimeSlot.Action.ActionInertializer.Active = false;
                    }
                } else if (runtimeSlot.Action.ClipTime >= static_cast<double>(clipDur) - 1e-5) {
                    runtimeSlot.Action.Active = false;
                    runtimeSlot.Action.ActionInertializer.Active = false;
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

        BuildActiveOpMask(scratch, currentLOD);
        m_LastActiveOpCount = scratch.LastActiveOpCount;
        m_LastPrunedOpCount = scratch.LastPrunedOpCount;
    }

    void AnimatorInstanceState::EvaluateCurrentPose() {
        if (!m_Program || !m_Program->Rig) return;
        static thread_local PoseEvalScratch t_Scratch;
        t_Scratch.EnsureCapacity(std::max<uint32_t>(4u, m_Program->RequiredPoseRegisters),
                                 static_cast<uint32_t>(m_Program->Rig->GetBoneCount()),
                                 static_cast<uint32_t>(m_Program->CurveNames.size()),
                                 m_Program->Ops.size());
        BuildActiveOpMask(t_Scratch, 0);
        m_LastActiveOpCount = t_Scratch.LastActiveOpCount;
        m_LastPrunedOpCount = t_Scratch.LastPrunedOpCount;
        ExecuteActiveOps(t_Scratch, 0);
    }

    bool AnimatorInstanceState::ApplyPostEvaluationModifier(
        const std::function<bool(AnimationPose&, const Skeleton&, const std::vector<size_t>&)>& modifier) {
        if (!modifier || !m_Program || !m_Program->Rig) return false;
        const auto& rig = *m_Program->Rig;
        if (!modifier(m_FinalLocalPose, rig, m_Program->EvalOrder)) return false;
        static thread_local PoseEvalScratch t_ModScratch;
        const size_t boneCount = rig.GetBoneCount();
        if (t_ModScratch.ScratchGlobals.size() < boneCount) {
            t_ModScratch.ScratchGlobals.resize(boneCount, glm::mat4(1.0f));
        }
        if (!m_FinalLocalPose.ComputeSkinningMatricesScratch(rig, m_Program->EvalOrder, t_ModScratch.ScratchGlobals, m_SkinningMatrices)) {
            return false;
        }
        for (size_t i = 0; i < boneCount; ++i) {
            m_GlobalMatrices[i] = t_ModScratch.ScratchGlobals[i];
        }
        return true;
    }

    bool AnimatorInstanceState::SampleStateAtTime(const std::string& stateName, float timeSeconds, AnimationPose& outPose) const {
        if (!m_Program || !m_Program->Rig || !std::isfinite(timeSeconds)) return false;
        const int32_t idx = m_Program->FindStateIndex(stateName);
        if (idx < 0) return false;
        const float effDur = std::max(1e-5f, GetStateEffectiveDuration(idx, false));
        const double phase = static_cast<double>(timeSeconds) / static_cast<double>(effDur);
        static thread_local PoseEvalScratch t_SampleScratch;
        t_SampleScratch.EnsureCapacity(2u, static_cast<uint32_t>(m_Program->Rig->GetBoneCount()),
                                       static_cast<uint32_t>(m_Program->CurveNames.size()),
                                       std::max<size_t>(1u, m_Program->Ops.size()));
        SampleStatePoseAndCurves(idx, phase, static_cast<double>(timeSeconds), nullptr, t_SampleScratch, &outPose, nullptr);
        return true;
    }

    void AnimatorInstanceState::StepFixed(float fixedDt) {
        if (!m_Program || !m_Program->Rig) return;
        if (!std::isfinite(fixedDt) || fixedDt < 0.0f) return;
        static thread_local PoseEvalScratch t_Scratch;
        UpdateAndPrune(fixedDt, t_Scratch, 0);
        ExecuteActiveOps(t_Scratch, 0);
    }

    float AnimatorInstanceState::GetCurveValue(const std::string& name, float defaultVal) const {
        if (!m_Program) return defaultVal;
        const int32_t idx = m_Program->FindCurveIndex(name);
        if (idx < 0 || static_cast<size_t>(idx) >= m_FinalCurves.size()) return defaultVal;
        return m_FinalCurves[static_cast<size_t>(idx)];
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

}
