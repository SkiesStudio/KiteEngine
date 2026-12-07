#include "AnimationStudioInternal.hpp"
#include <Kite/SkeletalMorphTargets.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace Kite {
using namespace Kite::AnimationStudioInternal;

    void AnimationStudioPanel::SetPreviewMorphWeight(const std::string& targetName, float weight) {
        if (targetName.empty() || !std::isfinite(weight)) return;
        m_PreviewMorphWeights[targetName] = weight;
        ApplyPreviewMorphWeightsToActor();
    }

    void AnimationStudioPanel::ClearPreviewMorphWeights() {
        m_PreviewMorphWeights.clear();
        ApplyPreviewMorphWeightsToActor();
    }

    void AnimationStudioPanel::ApplyPreviewMorphWeightsToActor() {
        if (!m_PreviewScene || !m_PreviewActor || !m_PreviewActor.HasComponent<SkeletalMeshComponent>()) return;
        auto& skm = m_PreviewActor.GetComponent<SkeletalMeshComponent>();
        skm.MorphWeightOverrides.clear();
        for (const auto& [name, w] : m_PreviewMorphWeights) {
            if (std::isfinite(w) && std::abs(w) > 1e-5f) {
                skm.MorphWeightOverrides[name] = w;
            }
        }
    }

    void AnimationStudioPanel::RenderRigMorphPreviewSection() {
        if (!ImGui::CollapsingHeader("Morph Targets (M38)##RigMorphs", ImGuiTreeNodeFlags_DefaultOpen)) {
            return;
        }
        if (!m_PreviewScene || !m_PreviewActor || !m_PreviewActor.HasComponent<SkeletalMeshComponent>()) {
            ImGui::TextDisabled("No preview SkeletalMesh loaded.");
            return;
        }
        const auto& skm = m_PreviewActor.GetComponent<SkeletalMeshComponent>();
        const SkeletalMorphTargetData* morphData = skm.Mesh ? skm.Mesh->GetMorphData() : nullptr;
        if (!morphData || morphData->Targets.empty()) {
            ImGui::TextDisabled("Mesh has no MRPH morph targets.");
            return;
        }

        size_t activeCount = 0;
        for (const auto& [name, w] : m_PreviewMorphWeights) {
            (void)name;
            if (std::isfinite(w) && std::abs(w) > 1e-5f) ++activeCount;
        }
        const ImVec4 badgeCol = (activeCount > kMaxActiveMorphTargetsPerDraw) ? EditorTheme::WarningAmber : EditorTheme::PlayGreen;
        ImGui::TextColored(badgeCol, "Targets: %zu  |  Active: %zu / %u",
                           morphData->Targets.size(), activeCount, kMaxActiveMorphTargetsPerDraw);
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset All##RigMorphReset")) {
            ClearPreviewMorphWeights();
        }

        for (size_t i = 0; i < morphData->Targets.size(); ++i) {
            const auto& meta = morphData->Targets[i];
            float weight = meta.DefaultWeight;
            if (const auto it = m_PreviewMorphWeights.find(meta.Name); it != m_PreviewMorphWeights.end()) {
                weight = it->second;
            }
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::SliderFloat(meta.Name.c_str(), &weight, -1.0f, 2.0f, "%.2f")) {
                SetPreviewMorphWeight(meta.Name, weight);
            }
            ImGui::PopID();
        }
    }

    void AnimationStudioPanel::AppendPreviewIKAndSpringGizmos(std::vector<RenderDebugLine>& outLines) const {
        if (!m_ShowIKAndSpringGizmos || !m_PreviewScene || !m_PreviewActor || !m_Skeleton) return;

        const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
        const glm::mat4 worldMat = m_PreviewScene->GetWorldTransform(m_PreviewActor);
        const auto& bones = m_Skeleton->GetBones();
        const float r = std::clamp(m_PreviewFocusRadius * 0.045f, 0.025f, 0.09f);

        auto jointWorldPos = [&](const std::string& boneName, glm::vec3& outPos) -> bool {
            const int idx = m_Skeleton->FindBoneIndex(boneName);
            if (idx < 0 || static_cast<size_t>(idx) >= globals.size()) return false;
            outPos = glm::vec3(worldMat * globals[static_cast<size_t>(idx)][3]);
            return true;
        };

        if (m_PreviewActor.HasComponent<LookAtIKComponent>()) {
            const auto& look = m_PreviewActor.GetComponent<LookAtIKComponent>();
            if (look.Enabled && look.TargetActive && !look.Config.Bones.empty()) {
                const glm::vec3 targetPos(look.TargetWorldPositionD);
                const glm::vec4 cyan(0.2f, 0.95f, 0.95f, 1.0f);
                AppendWireCross(outLines, targetPos, r * 1.4f, cyan);
                glm::vec3 headPos(0.0f);
                if (jointWorldPos(look.Config.Bones.back().BoneName, headPos)) {
                    outLines.push_back({ nullptr, headPos, targetPos, cyan });
                }
            }
        }

        if (m_PreviewActor.HasComponent<HandIKComponent>()) {
            const auto& hand = m_PreviewActor.GetComponent<HandIKComponent>();
            const glm::vec4 magenta(0.95f, 0.35f, 0.90f, 1.0f);
            for (size_t i = 0; i < hand.Chains.size(); ++i) {
                glm::vec3 hPos(0.0f);
                if (jointWorldPos(hand.Chains[i].HandBoneName, hPos)) {
                    AppendWireCross(outLines, hPos, r, magenta);
                    if (i < hand.TargetActives.size() && hand.TargetActives[i] && i < hand.TargetWorldPositionsD.size()) {
                        const glm::vec3 tgt(hand.TargetWorldPositionsD[i]);
                        AppendWireCross(outLines, tgt, r * 1.25f, magenta);
                        outLines.push_back({ nullptr, hPos, tgt, magenta });
                    }
                }
            }
        }

        if (m_PreviewActor.HasComponent<ChainIKComponent>()) {
            const auto& chain = m_PreviewActor.GetComponent<ChainIKComponent>();
            const glm::vec4 lime(0.55f, 0.95f, 0.30f, 1.0f);
            for (size_t i = 0; i < chain.Chains.size(); ++i) {
                glm::vec3 tipPos(0.0f);
                if (jointWorldPos(chain.Chains[i].TipBoneName, tipPos) &&
                    i < chain.TargetActives.size() && chain.TargetActives[i] && i < chain.TargetWorldPositionsD.size()) {
                    const glm::vec3 tgt(chain.TargetWorldPositionsD[i]);
                    AppendWireCross(outLines, tgt, r * 1.25f, lime);
                    outLines.push_back({ nullptr, tipPos, tgt, lime });
                }
            }
        }

        if (m_PreviewActor.HasComponent<SpringBoneComponent>()) {
            const auto& spring = m_PreviewActor.GetComponent<SpringBoneComponent>();
            const glm::vec4 amber(1.0f, 0.72f, 0.18f, 1.0f);
            const glm::vec4 colRed(1.0f, 0.35f, 0.25f, 0.9f);
            for (const auto& j : spring.Config.Joints) {
                glm::vec3 jPos(0.0f);
                if (jointWorldPos(j.BoneName, jPos)) {
                    AppendWireCross(outLines, jPos, std::max(r * 0.6f, j.ColliderRadius), amber);
                    if (!j.ChildTipBoneName.empty()) {
                        glm::vec3 tipPos(0.0f);
                        if (jointWorldPos(j.ChildTipBoneName, tipPos)) {
                            outLines.push_back({ nullptr, jPos, tipPos, amber });
                        }
                    } else {
                        const int idx = m_Skeleton->FindBoneIndex(j.BoneName);
                        if (idx >= 0 && static_cast<size_t>(idx) < bones.size() && !bones[static_cast<size_t>(idx)].Children.empty()) {
                            const int chIdx = bones[static_cast<size_t>(idx)].Children.front();
                            if (chIdx >= 0 && static_cast<size_t>(chIdx) < globals.size()) {
                                const glm::vec3 chPos = glm::vec3(worldMat * globals[static_cast<size_t>(chIdx)][3]);
                                outLines.push_back({ nullptr, jPos, chPos, amber });
                            }
                        }
                    }
                }
            }
            for (const auto& col : spring.Config.Colliders) {
                const int idx = m_Skeleton->FindBoneIndex(col.BoneName);
                if (idx >= 0 && static_cast<size_t>(idx) < globals.size()) {
                    const glm::mat4 m = worldMat * globals[static_cast<size_t>(idx)];
                    const glm::vec3 pA = glm::vec3(m * glm::vec4(col.OffsetA, 1.0f));
                    const glm::vec3 pB = glm::vec3(m * glm::vec4(col.OffsetB, 1.0f));
                    AppendWireCross(outLines, pA, std::max(0.02f, col.Radius), colRed);
                    AppendWireCross(outLines, pB, std::max(0.02f, col.Radius), colRed);
                    outLines.push_back({ nullptr, pA, pB, colRed });
                }
            }
        }
    }

    bool AnimationStudioPanel::EvaluateLiveRuntimeRetargetPreview(std::string* outError) {
        if (outError) outError->clear();
        if (!m_SourceSkeleton || !m_Skeleton) {
            if (outError) *outError = "Source and target skeletons are required for live runtime retargeting";
            return false;
        }
        std::string diag;
        std::vector<std::string> warns;
        auto table = RuntimeRetargetTable::Compile(m_RetargetDoc.GetDefinition(), m_SourceSkeleton, m_Skeleton, &diag, &warns);
        if (!table) {
            if (outError) *outError = diag;
            return false;
        }
        m_RuntimeRetargetTable = std::move(table);
        m_RuntimeRetargetRev = m_RetargetDoc.GetCurrentRevision();

        AnimatorControllerDefinition ctrlDef;
        ctrlDef.SchemaVersion = 1u;
        ctrlDef.Id = GenerateAnimationId();
        ctrlDef.Name = "LiveRuntimeRetargetPreview";
        ctrlDef.CompatibilitySignature = m_RigSignature;

        PoseGraphNodeDefinition rtNodeDef;
        rtNodeDef.Id = GenerateAnimationId();
        rtNodeDef.Name = "RuntimeRetarget";
        rtNodeDef.NodeType = "RuntimeRetarget";
        rtNodeDef.TargetRef = "preview://runtime_retarget";
        ctrlDef.PoseGraphNodes.push_back(rtNodeDef);

        ControllerCompileExtras extras;
        extras.RuntimeRetargetTables["preview://runtime_retarget"] = m_RuntimeRetargetTable;
        if (m_SourceClipRuntime) {
            extras.RetargetSourceClips["preview://runtime_retarget"] = m_SourceClipRuntime;
        }

        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> emptyClips;
        m_RetargetTargetProgram = CompiledControllerProgram::Compile(ctrlDef, m_Skeleton, emptyClips, &diag, &extras);
        if (!m_RetargetTargetProgram) {
            if (outError) *outError = diag;
            return false;
        }
        auto sm = std::make_shared<AnimationStateMachine>("LiveRuntimeRetargetSM");
        sm->SetResourceRig(m_Skeleton);
        sm->BindCompiledProgram(m_RetargetTargetProgram);
        m_RetargetTargetAnimator = std::make_shared<Animator>(m_Skeleton);
        m_RetargetTargetAnimator->SetStateMachine(std::move(sm));
        m_RetargetTargetAnimator->Update(0.0f);
        return true;
    }

    void AnimationStudioPanel::SetPreviewMotionMatchDirection(float yawDegrees, float speed) {
        m_PoseSearchDebugYawDeg = yawDegrees;
        m_PoseSearchDebugSpeed = std::max(0.0f, speed);
        if (!m_PreviewControllerAnimator || !m_PreviewControllerAnimator->GetStateMachine()) return;
        const float rad = glm::radians(m_PoseSearchDebugYawDeg);
        const glm::vec2 fwd(std::sin(rad), std::cos(rad));
        PoseSearchQuery q{};
        for (size_t h = 0; h < 3; ++h) {
            q.TrajectoryPosXZ[h] = fwd * (m_PoseSearchDebugSpeed * kPoseTrajectoryHorizons[h]);
            q.TrajectoryFacingXZ[h] = fwd;
        }
        q.PelvisVel = glm::vec3(fwd.x, 0.0f, fwd.y) * m_PoseSearchDebugSpeed;
        q.UsePoseFeatures = false;
        m_PreviewControllerAnimator->GetStateMachine()->GetMutableInstanceState().SetMotionMatchQuery(q);
    }

    void AnimationStudioPanel::RenderPoseSearchDebuggerSection() {
        if (!m_LastValidProgram) return;
        bool hasMM = false;
        const CompiledState* mmState = nullptr;
        for (const auto& s : m_LastValidProgram->States) {
            if (s.NodeType == AnimationNodeType::MotionMatching) {
                hasMM = true;
                mmState = &s;
                break;
            }
        }
        if (!hasMM) return;
        if (!ImGui::CollapsingHeader("Pose Search Debugger (M38)##PoseSearchDbg", ImGuiTreeNodeFlags_DefaultOpen)) {
            return;
        }
        if (mmState && mmState->PoseDatabase) {
            ImGui::Text("Database: %s  (%zu poses, %zu clips)",
                        mmState->PoseDatabase->GetName().c_str(),
                        mmState->PoseDatabase->GetEntryCount(),
                        mmState->PoseDatabase->GetClipCount());
        } else {
            ImGui::TextColored(EditorTheme::WarningAmber, "PoseSearchDatabase not resolved (fallback active)");
        }
        if (m_PreviewControllerAnimator && m_PreviewControllerAnimator->GetStateMachine()) {
            const auto& inst = m_PreviewControllerAnimator->GetStateMachine()->GetInstanceState();
            const PoseSearchResult& res = inst.GetLastMotionMatchResult();
            ImGui::Text("Matched Clip: %d @ %.3fs  |  Cost: %.3f  |  Jumps: %u",
                        inst.GetMotionMatchActiveClipIndex(), inst.GetMotionMatchActiveTime(),
                        res.Valid ? res.Cost : 0.0f, inst.GetMotionMatchJumpCount());
        }
        bool changed = ImGui::SliderFloat("Traj Yaw (deg)##PSD", &m_PoseSearchDebugYawDeg, -180.0f, 180.0f, "%.0f");
        changed |= ImGui::SliderFloat("Traj Speed (m/s)##PSD", &m_PoseSearchDebugSpeed, 0.0f, 6.0f, "%.2f");
        if (changed) {
            SetPreviewMotionMatchDirection(m_PoseSearchDebugYawDeg, m_PoseSearchDebugSpeed);
        }
    }

} // namespace Kite
