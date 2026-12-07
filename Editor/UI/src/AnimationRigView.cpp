#include "AnimationStudioInternal.hpp"

namespace Kite {
using namespace Kite::AnimationStudioInternal;

    void AnimationStudioPanel::RenderToolbar() {
        ImGui::BeginGroup();

        // Shared Rig Context Pill
        std::string rigLabel = m_Skeleton ? (m_SkeletonDef.Name + " (" + std::to_string(m_Skeleton->GetBoneCount()) + " joints)") : "No Rig Loaded";
        EditorWidgets::CategoryBadge(rigLabel.c_str(), EditorTheme::CatAnimation, false);
        ImGui::SameLine();

        // Active Document Undo / Redo / Save / Save All
        bool canUndo = false;
        bool canRedo = false;
        bool activeDirty = false;
        if (m_Mode == AnimationStudioMode::Clip) {
            canUndo = m_ClipDoc.CanUndo();
            canRedo = m_ClipDoc.CanRedo();
            activeDirty = m_ClipDoc.IsDirty();
        } else if (m_Mode == AnimationStudioMode::Controller) {
            canUndo = m_ControllerDoc.CanUndo();
            canRedo = m_ControllerDoc.CanRedo();
            activeDirty = m_ControllerDoc.IsDirty();
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            canUndo = m_RetargetDoc.CanUndo();
            canRedo = m_RetargetDoc.CanRedo();
            activeDirty = m_RetargetDoc.IsDirty();
        }

        ImGui::BeginDisabled(!canUndo);
        if (ImGui::Button(KITE_ICON_UNDO "##AnimUndo")) {
            if (m_Mode == AnimationStudioMode::Clip && m_ClipDoc.Undo()) {
                RepairClipKeySelection();
                m_ClipPreviewRev = 0;
                UpdateClipPreviewPose(m_PreviewTimeSeconds);
            } else if (m_Mode == AnimationStudioMode::Controller && m_ControllerDoc.Undo()) {
                RefreshControllerAfterUndoRedo();
            } else if (m_Mode == AnimationStudioMode::Retarget && m_RetargetDoc.Undo()) {
                RefreshRetargetAfterUndoRedo();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();

        ImGui::BeginDisabled(!canRedo);
        if (ImGui::Button(KITE_ICON_REDO "##AnimRedo")) {
            if (m_Mode == AnimationStudioMode::Clip && m_ClipDoc.Redo()) {
                RepairClipKeySelection();
                m_ClipPreviewRev = 0;
                UpdateClipPreviewPose(m_PreviewTimeSeconds);
            } else if (m_Mode == AnimationStudioMode::Controller && m_ControllerDoc.Redo()) {
                RefreshControllerAfterUndoRedo();
            } else if (m_Mode == AnimationStudioMode::Retarget && m_RetargetDoc.Redo()) {
                RefreshRetargetAfterUndoRedo();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();

        if (ImGui::Button(activeDirty ? KITE_ICON_SAVE " Save*" : KITE_ICON_SAVE " Save")) {
            const auto pathOpt = GetActiveDocumentPath();
            if (pathOpt.has_value() && !pathOpt->empty()) {
                SaveActiveDocument();
            } else {
                const std::filesystem::path root = FileSystem::GetAssetDirectory();
                const std::string picked = FileDialogs::SaveFile("Animation Asset (*.kiteasset)\0*.kiteasset\0", PathToUtf8(root).c_str(), "kiteasset");
                if (!picked.empty()) {
                    if (m_Mode == AnimationStudioMode::Clip) SaveClipDocumentAs(PathFromUtf8(picked));
                    else if (m_Mode == AnimationStudioMode::Controller) SaveControllerDocumentAs(PathFromUtf8(picked));
                    else if (m_Mode == AnimationStudioMode::Retarget) SaveRetargetDocumentAs(PathFromUtf8(picked));
                }
            }
        }
        ImGui::SameLine();

        if (ImGui::Button("Save As...")) {
            const std::filesystem::path root = FileSystem::GetAssetDirectory();
            const std::string picked = FileDialogs::SaveFile("Animation Asset (*.kiteasset)\0*.kiteasset\0", PathToUtf8(root).c_str(), "kiteasset");
            if (!picked.empty()) {
                if (m_Mode == AnimationStudioMode::Clip) SaveClipDocumentAs(PathFromUtf8(picked));
                else if (m_Mode == AnimationStudioMode::Controller) SaveControllerDocumentAs(PathFromUtf8(picked));
                else if (m_Mode == AnimationStudioMode::Retarget) SaveRetargetDocumentAs(PathFromUtf8(picked));
            }
        }
        if (IsDirty()) {
            ImGui::SameLine();
            if (ImGui::Button(KITE_ICON_SAVE_ALL " Save All")) {
                SaveAllDocuments();
            }
        }

        // Top-right Unified Persona-Style Mode Switcher: Rig | Clip | Controller | Retarget
        struct ModeBtn { AnimationStudioMode Mode; const char* Text; bool Dirty; };
        const std::array<ModeBtn, 4> modes = {{
            { AnimationStudioMode::Rig,        "Rig",        false },
            { AnimationStudioMode::Clip,       "Clip",       m_ClipDoc.IsDirty() },
            { AnimationStudioMode::Controller, "Controller", m_ControllerDoc.IsDirty() },
            { AnimationStudioMode::Retarget,   "Retarget",   m_RetargetDoc.IsDirty() }
        }};

        float switcherWidth = 280.0f;
        const float availW = ImGui::GetContentRegionAvail().x;
        if (availW > switcherWidth + 20.0f) {
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - switcherWidth);
        } else {
            ImGui::SameLine();
        }

        for (size_t i = 0; i < modes.size(); ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 3.0f);
            const bool active = (m_Mode == modes[i].Mode);
            std::string btnLabel = modes[i].Text;
            if (modes[i].Dirty) btnLabel += "*";
            btnLabel += "##AnimMode_" + std::to_string(static_cast<int>(modes[i].Mode));
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::CatAnimation);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.08f, 0.08f, 1.0f));
            }
            if (ImGui::Button(btnLabel.c_str(), ImVec2(66.0f, 0.0f))) {
                SetMode(modes[i].Mode);
            }
            if (active) ImGui::PopStyleColor(2);
        }

        ImGui::EndGroup();

        if (!m_StatusBanner.empty()) {
            ImGui::TextColored(m_StatusIsError ? EditorTheme::StopRed : EditorTheme::PlayGreen, "%s", m_StatusBanner.c_str());
        }
    }

    void AnimationStudioPanel::RenderTransportBar() {
        ImGui::BeginGroup();
        if (ImGui::Button(m_Playing ? KITE_ICON_PAUSE " Pause" : KITE_ICON_PLAY " Play")) {
            m_Playing = !m_Playing;
        }
        ImGui::SameLine();
        if (ImGui::Button(KITE_ICON_SKIP_FORWARD " ResetPose")) {
            ResetPreviewPose();
        }
        ImGui::SameLine();
        if (ImGui::Button("<Step")) {
            StepFrame(-1);
        }
        ImGui::SameLine();
        if (ImGui::Button("Step>")) {
            StepFrame(1);
        }
        ImGui::SameLine();
        ImGui::Checkbox("Loop", &m_Looping);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(70.0f);
        ImGui::SliderFloat("Speed", &m_PlaybackSpeed, 0.0f, 3.0f, "%.2fx");
        ImGui::SameLine();
        const float duration = (m_Mode == AnimationStudioMode::Retarget)
            ? std::max(0.001f, m_RetargetDoc.GetLastReadyBakedClip()
                                   ? m_RetargetDoc.GetLastReadyBakedClip()->Duration
                                   : (m_SourceClipRuntime ? m_SourceClipDef.Duration : 1.0f))
            : std::max(0.001f, m_ClipDoc.GetDefinition().Duration);
        ImGui::SetNextItemWidth(140.0f);
        float t = m_PreviewTimeSeconds;
        if (ImGui::SliderFloat("##AnimTimeScrub", &t, 0.0f, duration, "%.3fs")) {
            m_Playing = false;
            SetPreviewTimeSeconds(t);
        }
        ImGui::EndGroup();
    }

    void AnimationStudioPanel::RenderSharedPreviewPane(float width, float height) {
        ImGui::BeginChild("##AnimStudioPreviewPane", ImVec2(width, height), true);
        {
            // Preview Mesh & Debug Overlays Header
            ImGui::TextDisabled("Mesh:");
            ImGui::SameLine();
            std::string curMeshLabel = m_PreviewMeshPath.empty() ? "<None>" : PathToUtf8(m_PreviewMeshPath.filename());
            ImGui::SetNextItemWidth(180.0f);
            if (ImGui::BeginCombo("##AnimPreviewMeshCombo", curMeshLabel.c_str())) {
                for (const auto& candidate : m_CompatibleMeshPaths) {
                    const bool selected = PathsReferToSameFile(candidate, m_PreviewMeshPath);
                    const std::string itemName = PathToUtf8(candidate.filename());
                    if (ImGui::Selectable(itemName.c_str(), selected)) {
                        SetPreviewMeshPath(candidate);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::Checkbox("Bones", &m_ShowBones);
            ImGui::SameLine();
            ImGui::Checkbox("AABBs", &m_ShowInfluenceAABBs);
            ImGui::SameLine();
            ImGui::Checkbox("IK/Spring", &m_ShowIKAndSpringGizmos);
            ImGui::SameLine();
            if (ImGui::Checkbox("Pedestal", &m_ShowPedestal)) m_PreviewSceneDirty = true;
            ImGui::SameLine();
            if (ImGui::Button("Focus")) FocusPreviewBounds();

            ImVec2 viewSize = ImGui::GetContentRegionAvail();
            viewSize.y = std::max(64.0f, viewSize.y - 34.0f);
            if (viewSize.x >= 32.0f && viewSize.y >= 32.0f) {
                SetPreviewSize(static_cast<uint32_t>(viewSize.x), static_cast<uint32_t>(viewSize.y));
                RenderPreviewToTarget();

                if (RHI::RHIDevice::Get().IsNativeReady() && m_PreviewRHIViewport && m_PreviewRHIViewport->GetImTextureID()) {
                    ImGui::Image((ImTextureID)m_PreviewRHIViewport->GetImTextureID(), viewSize);
                } else {
                    ImGui::Dummy(viewSize);
                }

                const ImVec2 imgMin = ImGui::GetItemRectMin();
                const ImVec2 imgMax = ImGui::GetItemRectMax();
                const ImVec2 imgSize(imgMax.x - imgMin.x, imgMax.y - imgMin.y);
                const bool hovered = ImGui::IsItemHovered();
                const ImGuiIO& io = ImGui::GetIO();
                m_CameraNavigating = false;

                if (hovered) {
                    const bool altDrag = io.KeyAlt && ImGui::IsMouseDragging(ImGuiMouseButton_Left);
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || altDrag) {
                        const ImGuiMouseButton btn = altDrag ? ImGuiMouseButton_Left : ImGuiMouseButton_Right;
                        const ImVec2 delta = ImGui::GetMouseDragDelta(btn);
                        ImGui::ResetMouseDragDelta(btn);
                        m_CameraYaw += delta.x * 0.45f;
                        m_CameraPitch = std::clamp(m_CameraPitch + delta.y * 0.45f, -85.0f, 85.0f);
                        m_CameraNavigating = true;
                        m_ViewportClickDown = false;
                    }
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
                        const ImVec2 delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Middle);
                        ImGui::ResetMouseDragDelta(ImGuiMouseButton_Middle);
                        m_CameraPanOffset.y += delta.y * 0.005f;
                        m_CameraNavigating = true;
                        m_ViewportClickDown = false;
                    }
                    const float wheel = io.MouseWheel;
                    if (std::abs(wheel) > 1e-3f) {
                        m_CameraZoom = std::clamp(m_CameraZoom * (1.0f - wheel * 0.1f), 0.2f, 5.0f);
                    }
                }

                if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt &&
                    !ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
                    m_ViewportClickDown = true;
                    m_ViewportClickMoved = false;
                    m_ViewportClickStartPos = io.MousePos;
                }
                if (m_ViewportClickDown && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    const float dx = io.MousePos.x - m_ViewportClickStartPos.x;
                    const float dy = io.MousePos.y - m_ViewportClickStartPos.y;
                    if (io.KeyAlt || (dx * dx + dy * dy) >= 16.0f) {
                        m_ViewportClickMoved = true;
                    }
                }
                if (m_ViewportClickDown && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                    if (!m_ViewportClickMoved && !io.KeyAlt && !m_CameraNavigating && imgSize.x > 1.0f && imgSize.y > 1.0f) {
                        const float nx = (io.MousePos.x - imgMin.x) / imgSize.x;
                        const float ny = (io.MousePos.y - imgMin.y) / imgSize.y;
                        PickAndSelectPreviewBoneAtNormalized(nx, ny);
                    }
                    m_ViewportClickDown = false;
                    m_ViewportClickMoved = false;
                }

                if (hovered && !m_CameraNavigating && imgSize.x > 1.0f && imgSize.y > 1.0f) {
                    const float nx = (io.MousePos.x - imgMin.x) / imgSize.x;
                    const float ny = (io.MousePos.y - imgMin.y) / imgSize.y;
                    const BonePickResult hoverPick = PickPreviewBoneAtNormalized(nx, ny);
                    m_HoveredBoneName = hoverPick.Hit ? hoverPick.BoneName : std::string{};
                } else {
                    m_HoveredBoneName.clear();
                }
            }

            RenderTransportBar();
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderRigMode(float height) {
        ImGui::BeginChild("##AnimRigInspector", ImVec2(0.0f, height), true);
        ImGui::TextColored(EditorTheme::CatAnimation, "Rig & Skeleton Hierarchy");
        ImGui::Separator();
        if (!m_Skeleton) {
            ImGui::TextDisabled("Open a Skeleton or SkeletalMesh .kiteasset to inspect joints.");
            ImGui::EndChild();
            return;
        }

        const auto& bones = m_Skeleton->GetBones();
        ImGui::Text("Skeleton: %s  |  Joints: %zu / %zu",
                    m_SkeletonDef.Name.c_str(), bones.size(), Skeleton::MaxSupportedJoints);
        ImGui::TextDisabled("Signature: %s", m_RigSignature.c_str());

        ImGui::Checkbox("Show Bones##Rig", &m_ShowBones);
        ImGui::SameLine();
        ImGui::Checkbox("Influence AABBs##Rig", &m_ShowInfluenceAABBs);

        EditorWidgets::SearchInput("##RigBoneSearch", m_RigSearchBuf, sizeof(m_RigSearchBuf), "Search joints...");

        std::string searchLower = m_RigSearchBuf;
        std::transform(searchLower.begin(), searchLower.end(), searchLower.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        std::vector<std::vector<int>> children(bones.size());
        std::vector<int> roots;
        for (size_t i = 0; i < bones.size(); ++i) {
            const int p = bones[i].ParentID;
            if (p >= 0 && static_cast<size_t>(p) < bones.size()) {
                children[p].push_back(static_cast<int>(i));
            } else {
                roots.push_back(static_cast<int>(i));
            }
        }

        std::vector<uint8_t> subtreeMatches(bones.size(), 1);
        if (!searchLower.empty()) {
            std::fill(subtreeMatches.begin(), subtreeMatches.end(), 0);
            for (int i = static_cast<int>(bones.size()) - 1; i >= 0; --i) {
                std::string nameLower = bones[i].Name;
                std::transform(nameLower.begin(), nameLower.end(), nameLower.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                bool match = (nameLower.find(searchLower) != std::string::npos);
                if (!match) {
                    for (int ch : children[i]) {
                        if (subtreeMatches[ch]) { match = true; break; }
                    }
                }
                subtreeMatches[i] = match ? 1 : 0;
            }
        }

        const float treeH = std::clamp(height * 0.36f, 110.0f, 260.0f);
        ImGui::BeginChild("##RigJointTree", ImVec2(0.0f, treeH), true);
        auto drawNode = [&](auto&& self, int boneIdx) -> void {
            if (boneIdx < 0 || static_cast<size_t>(boneIdx) >= bones.size() || !subtreeMatches[boneIdx]) return;
            const auto& bone = bones[boneIdx];
            const bool selected = (!m_SelectedBoneName.empty() && m_SelectedBoneName == bone.Name);
            const bool hasVisibleChildren = std::any_of(children[boneIdx].begin(), children[boneIdx].end(),
                [&](int c) { return subtreeMatches[c] != 0; });
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
            if (!hasVisibleChildren) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
            if (selected) flags |= ImGuiTreeNodeFlags_Selected;
            if (!searchLower.empty()) flags |= ImGuiTreeNodeFlags_DefaultOpen;

            const std::string label = "[" + std::to_string(boneIdx) + "] " + bone.Name + "##BoneNode_" + std::to_string(boneIdx);
            const bool opened = ImGui::TreeNodeEx(label.c_str(), flags);
            if (ImGui::IsItemClicked()) {
                m_SelectedBoneName = bone.Name;
            }
            if (hasVisibleChildren && opened) {
                for (int ch : children[boneIdx]) self(self, ch);
                ImGui::TreePop();
            }
        };
        for (int r : roots) drawNode(drawNode, r);
        ImGui::EndChild();

        // Selected Joint Inspection & Influence AABB
        if (ImGui::CollapsingHeader("Selected Joint Details", ImGuiTreeNodeFlags_DefaultOpen)) {
            const int selIdx = m_SelectedBoneName.empty() ? 0 : m_Skeleton->FindBoneIndex(m_SelectedBoneName);
            if (selIdx >= 0 && static_cast<size_t>(selIdx) < bones.size()) {
                const auto& b = bones[selIdx];
                ImGui::Text("Bone: %s  (index=%d, parent=%d, children=%zu)",
                            b.Name.c_str(), selIdx, b.ParentID, b.Children.size());
                BoneTransform bind;
                b.GetBindTransform(bind);
                ImGui::TextDisabled("Bind Pos: (%.3f, %.3f, %.3f) | Scale: (%.3f, %.3f, %.3f)",
                                    bind.Translation.x, bind.Translation.y, bind.Translation.z,
                                    bind.Scale.x, bind.Scale.y, bind.Scale.z);
                const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
                if (static_cast<size_t>(selIdx) < globals.size()) {
                    const glm::vec3 gPos(globals[selIdx][3]);
                    ImGui::TextDisabled("Posed Model Pos: (%.3f, %.3f, %.3f)", gPos.x, gPos.y, gPos.z);
                }
                if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<SkeletalMeshComponent>()) {
                    const auto& skm = m_PreviewActor.GetComponent<SkeletalMeshComponent>();
                    if (skm.Mesh && static_cast<size_t>(selIdx) < skm.Mesh->GetJointBounds().size()) {
                        const auto& jb = skm.Mesh->GetJointBounds()[selIdx];
                        if (jb.Valid) {
                            ImGui::TextDisabled("Influence AABB: [%.3f,%.3f,%.3f]..[%.3f,%.3f,%.3f]",
                                                jb.Min.x, jb.Min.y, jb.Min.z, jb.Max.x, jb.Max.y, jb.Max.z);
                        } else {
                            ImGui::TextDisabled("Influence AABB: <no weighted vertices>");
                        }
                    }
                }
            }
        }

        // SkeletalMesh Slots
        if (ImGui::CollapsingHeader("SkeletalMesh & Material Slots", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (m_PreviewMeshPath.empty()) {
                ImGui::TextDisabled("No preview SkeletalMesh selected.");
            } else {
                ImGui::TextDisabled("Geometry: %s", m_PreviewMeshDef.GeometryRef.c_str());
                ImGui::Text("Material Slots: %zu", m_PreviewMeshDef.MaterialSlots.size());
                for (size_t s = 0; s < m_PreviewMeshDef.MaterialSlots.size(); ++s) {
                    const auto& slot = m_PreviewMeshDef.MaterialSlots[s];
                    ImGui::BulletText("[%zu] %s (id=%s) -> %s",
                                      s, slot.Name.c_str(), slot.Id.c_str(),
                                      slot.DefaultMaterialRef.empty() ? "<default>" : slot.DefaultMaterialRef.c_str());
                }
            }
        }

        // M38 Morph Target Preview (Rig Mode)
        RenderRigMorphPreviewSection();

        // Socket Preview Tester
        if (ImGui::CollapsingHeader("Socket Preview Attachment", ImGuiTreeNodeFlags_DefaultOpen)) {
            bool changed = ImGui::Checkbox("Enable Socket Prop##RigSock", &m_TestSocketEnabled);
            if (m_TestSocketBoneName.empty() && !bones.empty()) {
                m_TestSocketBoneName = !m_SelectedBoneName.empty() ? m_SelectedBoneName : bones.front().Name;
            }
            if (ImGui::BeginCombo("Target Bone##RigSock", m_TestSocketBoneName.c_str())) {
                for (const auto& b : bones) {
                    const bool sel = (b.Name == m_TestSocketBoneName);
                    if (ImGui::Selectable(b.Name.c_str(), sel)) {
                        m_TestSocketBoneName = b.Name;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            changed |= ImGui::DragFloat3("Local Pos##RigSock", glm::value_ptr(m_TestSocketOffset), 0.01f);
            changed |= ImGui::DragFloat3("Local Rot (deg)##RigSock", glm::value_ptr(m_TestSocketRotEuler), 0.5f);
            changed |= ImGui::DragFloat3("Local Scale##RigSock", glm::value_ptr(m_TestSocketScale), 0.005f, 0.01f, 2.0f);
            if (changed) {
                SyncPreviewSocketProp();
            }
        }

        ImGui::EndChild();
    }


} // namespace Kite
