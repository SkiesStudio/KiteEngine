#include "AnimationStudioInternal.hpp"

namespace Kite {
namespace AnimationStudioInternal {
    bool ConfigureHeadlessPreviewTargets(
        std::shared_ptr<RHI::RHIViewTargets>& targets,
        uint32_t width,
        uint32_t height,
        const SceneRenderSettings& settings,
        const RenderVolumetricFog* authoredFog,
        const RenderDDGIProbeGrid* authoredDDGI) {
        const auto resolved = RenderBackendPolicy::FromDevice(RHI::RHIDevice::Get().GetCapabilities())
            .ResolveSettings(settings);
        const RenderVolumetricFog* activeFog = (resolved.EnableVolumetricFog && authoredFog && authoredFog->Enabled)
            ? authoredFog : nullptr;
        const auto effective = ViewTargetContract::ResolveEffectiveSettings(resolved, false, true, activeFog);
        ViewTargetContract::ViewTargetPolicyInput targetInput;
        targetInput.Width = width;
        targetInput.Height = height;
        targetInput.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        targetInput.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        targetInput.EnableDepth = true;
        targetInput.OwnPrimary = true;
        targetInput.IsSubCapture = false;
        targetInput.WantsSubsurface = false;
        targetInput.VolumetricFog = activeFog;
        targetInput.DDGIProbeGrid = (effective.EnableDDGI && authoredDDGI && authoredDDGI->Enabled)
            ? authoredDDGI : nullptr;
        const RHI::RHIViewTargetDesc targetDesc = ViewTargetContract::BuildViewTargetDesc(effective, targetInput);
        if (!targets || !targets->IsValid() || targets->GetDesc() != targetDesc) {
            auto candidate = std::make_shared<RHI::RHIViewTargets>();
            if (!candidate->Configure(targetDesc)) {
                return false;
            }
            targets = std::move(candidate);
        }
        return true;
    }

    SceneRenderSettings BuildStudioPreviewSettings(const SceneRenderSettings& hostSettings,
                                                   bool hasHostSettings,
                                                   bool matchHost,
                                                   bool wireframe) {
        SceneRenderSettings s;
        if (matchHost && hasHostSettings) {
            s = hostSettings;
        }
        s.Wireframe = wireframe;
        s.EnableShadows = false;
        s.EnableSkybox = false;
        s.EnableSSR = false;
        s.EnablePlanarReflections = false;
        s.EnableGTAO = false;
        s.EnableContactShadows = false;
        s.EnableBloom = false;
        s.EnableVolumetricFog = false;
        s.EnableDDGI = false;
        s.EnableTAA = false;
        s.EnableFXAA = true;
        s.EnableAutoExposure = false;
        s.EnableVirtualShadowMaps = false;
        s.EnableSubsurfaceScattering = false;
        s.MSAASamples = 1;
        s.ClearColor = glm::vec4(0.08f, 0.10f, 0.13f, 1.0f);
        return s;
    }

    std::filesystem::path ResolveRefToAbsolute(const std::string& ref, const std::string& ownerPath) {
        if (ref.empty()) return {};
        const std::string resolved = ResolveAnimationReference(ref, ownerPath);
        if (!resolved.empty()) return PathFromUtf8(resolved);
        return FileSystem::ResolveAssetPath(PathFromUtf8(ref));
    }

    std::shared_ptr<AnimationClip> BuildRuntimeClipFromDef(const AnimationClipDefinition& def,
                                                           const std::shared_ptr<const Skeleton>& skeleton) {
        auto clip = std::make_shared<AnimationClip>(
            def.Name.empty() ? "PreviewClip" : def.Name,
            std::max(0.001f, def.Duration),
            def.FrameRate > 0.0f ? def.FrameRate : 30.0f);
        for (const auto& ch : def.Channels) {
            clip->AddChannel(ch);
        }
        clip->SetEvents(def.Events);
        clip->SetSyncMarkers(def.SyncMarkers);
        clip->SetRootMotion(def.RootMotion);
        clip->SetCurves(def.Curves);
        std::vector<std::string> errs;
        clip->RebuildDerivedData(skeleton.get(), &errs);
        return clip;
    }

    void BuildSingleClipPreviewProgramAndAnimator(
        const AnimationClipDefinition& def,
        const std::shared_ptr<const Skeleton>& skel,
        const SkeletonDefinition& skelDef,
        const std::filesystem::path& skelPath,
        const std::shared_ptr<const AnimationClip>& runtimeClip,
        bool looping,
        std::shared_ptr<const CompiledControllerProgram>& outProgram,
        std::shared_ptr<Animator>& outAnimator) {
        outProgram.reset();
        outAnimator.reset();
        if (!skel || !runtimeClip) return;

        std::string skelRef = def.SkeletonRef;
        if (skelRef.empty() && !skelPath.empty()) {
            if (!FileSystem::MakeAssetReference(skelPath, skelRef)) {
                skelRef = PathToUtf8(skelPath);
            }
        }
        if (skelRef.empty()) skelRef = "studio_preview_skel";

        AnimatorControllerDefinition singleCtrl;
        singleCtrl.SchemaVersion = 1;
        singleCtrl.Id = "studio_clip_preview_ctrl";
        singleCtrl.Name = "StudioClipPreview";
        singleCtrl.SkeletonRef = skelRef;
        singleCtrl.CompatibilitySignature = !skelDef.CompatibilitySignature.empty()
            ? skelDef.CompatibilitySignature
            : SkeletonDefinition::ComputeSignature(skel->GetBones());

        StateDefinition st;
        st.Id = "studio_clip_state";
        st.Name = "PreviewClip";
        st.NodeType = AnimationNodeType::Clip;
        st.MotionAssetRef = "__studio_preview_clip__";
        st.SpeedMultiplier = 1.0f;
        st.Loop = looping;
        singleCtrl.EntryStateId = st.Id;
        singleCtrl.States.push_back(st);

        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips;
        clips["__studio_preview_clip__"] = runtimeClip;
        std::string diag;
        outProgram = CompiledControllerProgram::Compile(singleCtrl, skel, clips, &diag);
        if (!outProgram) return;

        auto sm = std::make_shared<AnimationStateMachine>("StudioClipSM");
        sm->BindCompiledProgram(outProgram);
        outAnimator = std::make_shared<Animator>(skel);
        outAnimator->SetStateMachine(sm);
    }

    std::string NormalizeRetargetJointName(std::string_view raw) {
        const size_t colon = raw.rfind(':');
        if (colon != std::string_view::npos) {
            raw.remove_prefix(colon + 1);
        }
        std::string low;
        low.reserve(raw.size());
        for (const char ch : raw) {
            const unsigned char uc = static_cast<unsigned char>(ch);
            if (std::isalnum(uc)) {
                low.push_back(static_cast<char>(std::tolower(uc)));
            }
        }
        if (low.size() > 3 && (low.rfind("src", 0) == 0 || low.rfind("tgt", 0) == 0)) {
            low.erase(0, 3);
        } else if (low.size() > 6 && (low.rfind("source", 0) == 0 || low.rfind("target", 0) == 0)) {
            low.erase(0, 6);
        }
        return low;
    }

    int DetectJointSide(std::string_view raw) {
        std::string low;
        low.reserve(raw.size());
        for (const char ch : raw) {
            low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
        if (low.find("left") != std::string::npos || low.ends_with("_l") || low.ends_with(".l") ||
            low.rfind("l_", 0) == 0 || (low.size() >= 2 && low.back() == 'l' && std::isupper(static_cast<unsigned char>(raw.back())))) {
            return -1;
        }
        if (low.find("right") != std::string::npos || low.ends_with("_r") || low.ends_with(".r") ||
            low.rfind("r_", 0) == 0 || (low.size() >= 2 && low.back() == 'r' && std::isupper(static_cast<unsigned char>(raw.back())))) {
            return 1;
        }
        return 0;
    }

    RetargetChainRole InferRetargetChainRole(std::string_view raw) {
        const std::string norm = NormalizeRetargetJointName(raw);
        const int side = DetectJointSide(raw);
        if (norm.find("root") != std::string::npos || norm.find("hips") != std::string::npos ||
            norm.find("pelvis") != std::string::npos) {
            return RetargetChainRole::Root;
        }
        if (norm.find("spine") != std::string::npos || norm.find("chest") != std::string::npos ||
            norm.find("torso") != std::string::npos) {
            return RetargetChainRole::Spine;
        }
        if (norm.find("head") != std::string::npos || norm.find("neck") != std::string::npos) {
            return RetargetChainRole::Head;
        }
        if (norm.find("arm") != std::string::npos || norm.find("shoulder") != std::string::npos ||
            norm.find("clavicle") != std::string::npos || norm.find("hand") != std::string::npos ||
            norm.find("wrist") != std::string::npos || norm.find("elbow") != std::string::npos) {
            if (side < 0) return RetargetChainRole::ArmLeft;
            if (side > 0) return RetargetChainRole::ArmRight;
            return RetargetChainRole::Auxiliary;
        }
        if (norm.find("leg") != std::string::npos || norm.find("thigh") != std::string::npos ||
            norm.find("calf") != std::string::npos || norm.find("shin") != std::string::npos ||
            norm.find("foot") != std::string::npos || norm.find("toe") != std::string::npos ||
            norm.find("knee") != std::string::npos || norm.find("ankle") != std::string::npos) {
            if (side < 0) return RetargetChainRole::LegLeft;
            if (side > 0) return RetargetChainRole::LegRight;
            return RetargetChainRole::Auxiliary;
        }
        return RetargetChainRole::Auxiliary;
    }

    const char* RetargetStrictnessLabel(RetargetTransformStrictness s) noexcept {
        return s == RetargetTransformStrictness::StrictRotationOnly
            ? "StrictRotationOnly"
            : "PreserveTargetOffsets";
    }

    const char* RetargetRootPolicyLabel(RetargetRootTranslationPolicy p) noexcept {
        switch (p) {
            case RetargetRootTranslationPolicy::InPlace:             return "InPlace";
            case RetargetRootTranslationPolicy::TransferScaled:      return "TransferScaled";
            case RetargetRootTranslationPolicy::TransferProportional:return "TransferProportional";
        }
        return "TransferProportional";
    }

    const char* RetargetChainRoleLabel(RetargetChainRole r) noexcept {
        switch (r) {
            case RetargetChainRole::None:      return "None";
            case RetargetChainRole::Root:      return "Root";
            case RetargetChainRole::Spine:     return "Spine";
            case RetargetChainRole::Head:      return "Head";
            case RetargetChainRole::ArmLeft:   return "ArmLeft";
            case RetargetChainRole::ArmRight:  return "ArmRight";
            case RetargetChainRole::LegLeft:   return "LegLeft";
            case RetargetChainRole::LegRight:  return "LegRight";
            case RetargetChainRole::Auxiliary: return "Auxiliary";
        }
        return "None";
    }

    void AppendWireAABB(std::vector<RenderDebugLine>& outLines,
                        const glm::mat4& xform,
                        const glm::vec3& bMin,
                        const glm::vec3& bMax,
                        const glm::vec4& color) {
        const glm::vec3 c[8] = {
            glm::vec3(bMin.x, bMin.y, bMin.z),
            glm::vec3(bMax.x, bMin.y, bMin.z),
            glm::vec3(bMax.x, bMax.y, bMin.z),
            glm::vec3(bMin.x, bMax.y, bMin.z),
            glm::vec3(bMin.x, bMin.y, bMax.z),
            glm::vec3(bMax.x, bMin.y, bMax.z),
            glm::vec3(bMax.x, bMax.y, bMax.z),
            glm::vec3(bMin.x, bMax.y, bMax.z)
        };
        glm::vec3 w[8];
        for (int i = 0; i < 8; ++i) {
            w[i] = glm::vec3(xform * glm::vec4(c[i], 1.0f));
        }
        static constexpr int kEdges[12][2] = {
            {0,1},{1,2},{2,3},{3,0},
            {4,5},{5,6},{6,7},{7,4},
            {0,4},{1,5},{2,6},{3,7}
        };
        for (const auto& e : kEdges) {
            outLines.push_back({ nullptr, w[e[0]], w[e[1]], color });
        }
    }

    void AppendWireCross(std::vector<RenderDebugLine>& outLines,
                         const glm::vec3& center,
                         float halfExtent,
                         const glm::vec4& color) {
        outLines.push_back({ nullptr, center - glm::vec3(halfExtent, 0, 0), center + glm::vec3(halfExtent, 0, 0), color });
        outLines.push_back({ nullptr, center - glm::vec3(0, halfExtent, 0), center + glm::vec3(0, halfExtent, 0), color });
        outLines.push_back({ nullptr, center - glm::vec3(0, 0, halfExtent), center + glm::vec3(0, 0, halfExtent), color });
    }

    void AppendWireTriad(std::vector<RenderDebugLine>& outLines,
                         const glm::mat4& xform,
                         float axisLen) {
        const glm::vec3 origin = glm::vec3(xform[3]);
        const glm::vec3 axX = glm::vec3(xform * glm::vec4(axisLen, 0, 0, 1));
        const glm::vec3 axY = glm::vec3(xform * glm::vec4(0, axisLen, 0, 1));
        const glm::vec3 axZ = glm::vec3(xform * glm::vec4(0, 0, axisLen, 1));
        outLines.push_back({ nullptr, origin, axX, glm::vec4(0.95f, 0.25f, 0.25f, 1.0f) });
        outLines.push_back({ nullptr, origin, axY, glm::vec4(0.25f, 0.95f, 0.25f, 1.0f) });
        outLines.push_back({ nullptr, origin, axZ, glm::vec4(0.25f, 0.55f, 0.95f, 1.0f) });
    }

    SegmentDist2D DistancePointToSegment2D(const glm::vec2& p, const glm::vec2& a, const glm::vec2& b) {
        const glm::vec2 ab = b - a;
        const float lenSq = glm::dot(ab, ab);
        if (!std::isfinite(lenSq) || lenSq <= 1e-8f) {
            return { glm::length(p - a), 0.0f };
        }
        const float t = std::clamp(glm::dot(p - a, ab) / lenSq, 0.0f, 1.0f);
        const glm::vec2 closest = a + ab * t;
        return { glm::length(p - closest), t };
    }

    bool IsFiniteVec3(const glm::vec3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    bool IsValidQuat(const glm::quat& q) {
        return std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) &&
               glm::dot(q, q) >= 1e-6f;
    }

    const char* InterpolationLabel(AnimationInterpolation mode) noexcept {
        switch (mode) {
            case AnimationInterpolation::Step:        return "Step";
            case AnimationInterpolation::Linear:      return "Linear";
            case AnimationInterpolation::CubicSpline: return "CubicSpline";
            case AnimationInterpolation::StepNext:    return "StepNext";
        }
        return "Linear";
    }

    std::vector<DopeSheetRow> BuildDopeSheetRows(const AnimationClipDefinition& def) {
        std::vector<DopeSheetRow> rows;
        rows.push_back({ ClipTrackKind::Event, "Events", "Events" });
        rows.push_back({ ClipTrackKind::SyncMarker, "SyncMarkers", "SyncMarkers" });
        for (const auto& curve : def.Curves) {
            rows.push_back({ ClipTrackKind::FloatCurve, curve.Name, "Curve: " + curve.Name });
        }
        for (const auto& ch : def.Channels) {
            rows.push_back({ ClipTrackKind::Position, ch.BoneName, ch.BoneName + " [Pos]" });
            rows.push_back({ ClipTrackKind::Rotation, ch.BoneName, ch.BoneName + " [Rot]" });
            rows.push_back({ ClipTrackKind::Scale,    ch.BoneName, ch.BoneName + " [Scale]" });
        }
        return rows;
    }

    AnimationChannel* FindMutableChannel(AnimationClipDefinition& def, const std::string& boneName) {
        for (auto& ch : def.Channels) {
            if (ch.BoneName == boneName) return &ch;
        }
        return nullptr;
    }

    const AnimationChannel* FindConstChannel(const AnimationClipDefinition& def, const std::string& boneName) {
        for (const auto& ch : def.Channels) {
            if (ch.BoneName == boneName) return &ch;
        }
        return nullptr;
    }

    AnimationFloatCurve* FindMutableCurve(AnimationClipDefinition& def, const std::string& curveName) {
        for (auto& c : def.Curves) {
            if (c.Name == curveName || c.Id == curveName) return &c;
        }
        return nullptr;
    }

    const AnimationFloatCurve* FindConstCurve(const AnimationClipDefinition& def, const std::string& curveName) {
        for (const auto& c : def.Curves) {
            if (c.Name == curveName || c.Id == curveName) return &c;
        }
        return nullptr;
    }

    bool TryGetClipKeyTime(const AnimationClipDefinition& def, const ClipKeyRef& ref, float& outTime) {
        switch (ref.TrackKind) {
            case ClipTrackKind::Event:
                if (ref.KeyIndex >= def.Events.size()) return false;
                outTime = def.Events[ref.KeyIndex].Time;
                return true;
            case ClipTrackKind::SyncMarker:
                if (ref.KeyIndex >= def.SyncMarkers.size()) return false;
                outTime = def.SyncMarkers[ref.KeyIndex].Time;
                return true;
            case ClipTrackKind::FloatCurve: {
                const auto* c = FindConstCurve(def, ref.TrackName);
                if (!c || ref.KeyIndex >= c->Keys.size()) return false;
                outTime = c->Keys[ref.KeyIndex].TimeStamp;
                return true;
            }
            case ClipTrackKind::Position: {
                const auto* ch = FindConstChannel(def, ref.TrackName);
                if (!ch || ref.KeyIndex >= ch->Positions.size()) return false;
                outTime = ch->Positions[ref.KeyIndex].TimeStamp;
                return true;
            }
            case ClipTrackKind::Rotation: {
                const auto* ch = FindConstChannel(def, ref.TrackName);
                if (!ch || ref.KeyIndex >= ch->Rotations.size()) return false;
                outTime = ch->Rotations[ref.KeyIndex].TimeStamp;
                return true;
            }
            case ClipTrackKind::Scale: {
                const auto* ch = FindConstChannel(def, ref.TrackName);
                if (!ch || ref.KeyIndex >= ch->Scales.size()) return false;
                outTime = ch->Scales[ref.KeyIndex].TimeStamp;
                return true;
            }
        }
        return false;
    }

    const char* ParamTypeLabel(AnimatorParameterType t) noexcept {
        switch (t) {
            case AnimatorParameterType::Float:   return "Float";
            case AnimatorParameterType::Int:     return "Int";
            case AnimatorParameterType::Bool:    return "Bool";
            case AnimatorParameterType::Trigger: return "Trigger";
        }
        return "Float";
    }

    const char* StateNodeTypeLabel(AnimationNodeType t) noexcept {
        switch (t) {
            case AnimationNodeType::Clip:         return "Clip";
            case AnimationNodeType::BlendSpace1D: return "BlendSpace1D";
            case AnimationNodeType::BlendSpace2D: return "BlendSpace2D";
        }
        return "Clip";
    }

    const char* BlendModeLabel(TransitionBlendMode m) noexcept {
        return (m == TransitionBlendMode::Inertialize) ? "Inertialize" : "Crossfade";
    }

    const char* ConditionOpLabel(ConditionOperator op) noexcept {
        switch (op) {
            case ConditionOperator::AlwaysTrue:     return "AlwaysTrue";
            case ConditionOperator::Greater:        return ">";
            case ConditionOperator::Less:           return "<";
            case ConditionOperator::GreaterOrEqual: return ">=";
            case ConditionOperator::LessOrEqual:    return "<=";
            case ConditionOperator::Equal:          return "==";
            case ConditionOperator::NotEqual:       return "!=";
            case ConditionOperator::IsTrue:         return "IsTrue";
            case ConditionOperator::IsFalse:        return "IsFalse";
            case ConditionOperator::Triggered:      return "Triggered";
        }
        return "AlwaysTrue";
    }

    const char* LayerModeLabel(AnimationLayerMode m) noexcept {
        return (m == AnimationLayerMode::Additive) ? "Additive" : "Override";
    }

    std::string ToPreferredAssetRef(const std::filesystem::path& p) {
        std::string ref;
        if (FileSystem::MakeAssetReference(p, ref) && !ref.empty()) {
            return ref;
        }
        return PathToUtf8(p);
    }
} // namespace AnimationStudioInternal

using namespace Kite::AnimationStudioInternal;

    void AnimationStudioPanel::RenderWorkspaceContents() {
        const ImGuiIO& io = ImGui::GetIO();
        if (!io.WantTextInput && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
            if (io.KeyCtrl && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_S)) {
                SaveAllDocuments();
            } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) {
                SaveActiveDocument();
            } else if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)) {
                if (m_Mode == AnimationStudioMode::Clip && m_ClipDoc.Undo()) {
                    RepairClipKeySelection();
                    m_ClipPreviewRev = 0;
                    UpdateClipPreviewPose(m_PreviewTimeSeconds);
                } else if (m_Mode == AnimationStudioMode::Controller && m_ControllerDoc.Undo()) {
                    RefreshControllerAfterUndoRedo();
                } else if (m_Mode == AnimationStudioMode::Retarget && m_RetargetDoc.Undo()) {
                    RefreshRetargetAfterUndoRedo();
                }
            } else if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Y) || (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)))) {
                if (m_Mode == AnimationStudioMode::Clip && m_ClipDoc.Redo()) {
                    RepairClipKeySelection();
                    m_ClipPreviewRev = 0;
                    UpdateClipPreviewPose(m_PreviewTimeSeconds);
                } else if (m_Mode == AnimationStudioMode::Controller && m_ControllerDoc.Redo()) {
                    RefreshControllerAfterUndoRedo();
                } else if (m_Mode == AnimationStudioMode::Retarget && m_RetargetDoc.Redo()) {
                    RefreshRetargetAfterUndoRedo();
                }
            } else if (m_Mode == AnimationStudioMode::Clip) {
                if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C)) {
                    CopySelectedKeys();
                } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V) && m_Clipboard.HasData()) {
                    const std::string target = !m_SelectedBoneName.empty() ? m_SelectedBoneName : m_ActiveCurveName;
                    PasteKeys(m_Clipboard.Kind, target, SnapTimeIfEnabled(m_PreviewTimeSeconds));
                } else if (ImGui::IsKeyPressed(ImGuiKey_Delete) && !m_SelectedKeys.empty()) {
                    DeleteSelectedKeys();
                }
            }
        }

        RenderToolbar();
        ImGui::Separator();

        const float availW = ImGui::GetContentRegionAvail().x;
        const float availH = std::max(120.0f, ImGui::GetContentRegionAvail().y);
        const float previewW = std::clamp(availW * 0.56f, 260.0f, std::max(260.0f, availW - 220.0f));

        if (m_Mode == AnimationStudioMode::Clip && availH >= 320.0f) {
            const float bottomH = std::clamp(availH * 0.42f, 170.0f, 340.0f);
            const float topH = std::max(110.0f, availH - bottomH - 6.0f);

            RenderSharedPreviewPane(previewW, topH);
            ImGui::SameLine();
            RenderClipMode(topH);

            ImGui::BeginChild("##AnimClipTimelineContainer", ImVec2(0.0f, bottomH), true);
            {
                const int sub = static_cast<int>(m_ClipSubView);
                if (ImGui::SmallButton(sub == 0 ? "[Split]" : "Split")) m_ClipSubView = ClipEditorSubView::Split;
                ImGui::SameLine();
                if (ImGui::SmallButton(sub == 1 ? "[Dope Sheet]" : "Dope Sheet")) m_ClipSubView = ClipEditorSubView::DopeSheet;
                ImGui::SameLine();
                if (ImGui::SmallButton(sub == 2 ? "[Float Curves]" : "Float Curves")) m_ClipSubView = ClipEditorSubView::FloatCurves;
                ImGui::SameLine();
                ImGui::Checkbox("Snap##DopeSnap", &m_TimelineSnap);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(80.0f);
                ImGui::SliderFloat("Zoom##DopeZoom", &m_TimelineZoom, 0.5f, 6.0f, "%.1fx");
                ImGui::SameLine();
                if (ImGui::SmallButton("+ Event##Bar")) {
                    AnimationEventDefinition ev;
                    ev.Id = GenerateAnimationId();
                    ev.Name = m_NewEventNameBuf[0] ? m_NewEventNameBuf : "Event";
                    ev.Time = SnapTimeIfEnabled(m_PreviewTimeSeconds);
                    InsertEvent(ev);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("+ SyncMarker##Bar")) {
                    SyncMarkerDefinition mk;
                    mk.Id = GenerateAnimationId();
                    mk.Name = m_NewMarkerNameBuf[0] ? m_NewMarkerNameBuf : "Sync";
                    mk.Time = SnapTimeIfEnabled(m_PreviewTimeSeconds);
                    InsertSyncMarker(mk);
                }
                ImGui::SameLine();
                ImGui::BeginDisabled(m_SelectedKeys.empty());
                if (ImGui::SmallButton("Copy")) CopySelectedKeys();
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(!m_Clipboard.HasData());
                if (ImGui::SmallButton("Paste")) {
                    const std::string target = (m_Clipboard.Kind == ClipTrackKind::FloatCurve)
                        ? m_ActiveCurveName
                        : (!m_SelectedKeys.empty() ? m_SelectedKeys.front().TrackName : m_SelectedBoneName);
                    PasteKeys(m_Clipboard.Kind, target, SnapTimeIfEnabled(m_PreviewTimeSeconds));
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(m_SelectedKeys.empty());
                if (ImGui::SmallButton("Delete")) DeleteSelectedKeys();
                ImGui::EndDisabled();

                const float areaH = std::max(80.0f, ImGui::GetContentRegionAvail().y);
                const float areaW = ImGui::GetContentRegionAvail().x;
                if (m_ClipSubView == ClipEditorSubView::Split && areaW >= 420.0f) {
                    RenderClipDopeSheet(areaW * 0.57f, areaH);
                    ImGui::SameLine();
                    RenderClipFloatCurveEditor(areaH);
                } else if (m_ClipSubView == ClipEditorSubView::FloatCurves) {
                    RenderClipFloatCurveEditor(areaH);
                } else {
                    RenderClipDopeSheet(0.0f, areaH);
                }
            }
            ImGui::EndChild();
        } else if (m_Mode == AnimationStudioMode::Controller && availW >= 820.0f && availH >= 320.0f) {
            const float leftW = std::clamp(availW * 0.30f, 240.0f, 420.0f);
            const float rightW = std::clamp(availW * 0.32f, 260.0f, 420.0f);
            const float centerW = std::max(240.0f, availW - leftW - rightW - 12.0f);
            const float previewH = std::clamp(availH * 0.58f, 160.0f, availH - 120.0f);
            const float telH = std::max(80.0f, availH - previewH - 6.0f);

            ImGui::BeginGroup();
            RenderSharedPreviewPane(leftW, previewH);
            ImGui::BeginChild("##AnimControllerTelemetryLeft", ImVec2(leftW, telH), true);
            RenderControllerTelemetrySection();
            ImGui::EndChild();
            ImGui::EndGroup();

            ImGui::SameLine();
            RenderControllerFSMGraphPane(centerW, availH);
            ImGui::SameLine();
            RenderControllerAuthoringPane(availH);
        } else if (m_Mode == AnimationStudioMode::Retarget && availW >= 820.0f && availH >= 280.0f) {
            const float dualW = std::clamp(availW * 0.33f, 240.0f, 460.0f);
            RenderSourcePreviewPane(dualW, availH);
            ImGui::SameLine();
            RenderSharedPreviewPane(dualW, availH);
            ImGui::SameLine();
            RenderRetargetMode(availH);
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            const float topH = std::max(140.0f, availH * 0.50f);
            const float halfW = std::max(140.0f, (availW - 8.0f) * 0.5f);
            RenderSourcePreviewPane(halfW, topH);
            ImGui::SameLine();
            RenderSharedPreviewPane(halfW, topH);
            RenderRetargetMode(std::max(100.0f, availH - topH - 6.0f));
        } else {
            RenderSharedPreviewPane(previewW, availH);
            ImGui::SameLine();

            switch (m_Mode) {
                case AnimationStudioMode::Rig:        RenderRigMode(availH); break;
                case AnimationStudioMode::Clip:       RenderClipMode(availH); break;
                case AnimationStudioMode::Controller: RenderControllerMode(availH); break;
                case AnimationStudioMode::Retarget:   RenderRetargetMode(availH); break;
            }
        }
    }

    void AnimationStudioPanel::OnImGuiRender(bool* p_open) {
        if (p_open && !*p_open) {
            m_IsOpen = false;
            return;
        }
        m_IsOpen = true;

        std::string title = "Animation Studio - " + GetWorkspaceTitle();
        if (IsDirty()) title += "*";
        title += "###AnimationStudio";

        ImGui::SetNextWindowSize(ImVec2(1280.0f, 760.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(title.c_str(), p_open)) {
            RenderWorkspaceContents();
        }
        ImGui::End();
    }

    void AnimationStudioPanel::RenderWorkspaceView(const ImVec2& pos, const ImVec2& size, std::string_view windowID) {
        m_IsOpen = true;

        std::string title = "##AnimationStudioWorkspace";
        if (!windowID.empty()) {
            title.push_back('_');
            title.append(windowID);
        }

        ImGui::SetNextWindowPos(pos);
        ImGui::SetNextWindowSize(ImVec2(std::max(1.0f, size.x), std::max(1.0f, size.y)));
        if (const ImGuiViewport* mainVp = ImGui::GetMainViewport()) {
            ImGui::SetNextWindowViewport(mainVp->ID);
        }

        const ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDocking |
            ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoBringToFrontOnFocus |
            ImGuiWindowFlags_NoSavedSettings;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::BgVoid);
        if (ImGui::Begin(title.c_str(), nullptr, flags)) {
            RenderWorkspaceContents();
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(3);
    }

} // namespace Kite
