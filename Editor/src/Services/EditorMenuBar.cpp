#include "EditorServicePreamble.hpp"

void EditorLayer::RenderToolbar(float yPos) {
    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
    const float toolbarHeight = 38.0f;

    ImGui::SetNextWindowPos(ImVec2(mainViewport->WorkPos.x, yPos));
    ImGui::SetNextWindowSize(ImVec2(mainViewport->WorkSize.x, toolbarHeight));
    ImGui::SetNextWindowViewport(mainViewport->ID);

    ImGuiWindowFlags toolbarFlags = ImGuiWindowFlags_NoDocking
                                  | ImGuiWindowFlags_NoTitleBar
                                  | ImGuiWindowFlags_NoResize
                                  | ImGuiWindowFlags_NoMove
                                  | ImGuiWindowFlags_NoScrollbar
                                  | ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 5.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, Kite::EditorTheme::BgElevated);

    if (ImGui::Begin("##FixedTopToolbar", nullptr, toolbarFlags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 winMin = ImGui::GetWindowPos();
        const ImVec2 winMax(winMin.x + ImGui::GetWindowWidth(), winMin.y + toolbarHeight);
        dl->AddLine(ImVec2(winMin.x, winMax.y - 1.0f), ImVec2(winMax.x, winMax.y - 1.0f),
                    Kite::EditorTheme::ToU32(Kite::EditorTheme::BorderSubtle));

        const float btnH = 26.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

        auto DrawToolbarBtn = [&](const char* id,
                                  Kite::EditorIconId iconId,
                                  const ImVec4& iconTint,
                                  const char* label,
                                  float width,
                                  bool active = false,
                                  const ImVec4* activeFill = nullptr,
                                  bool hasDropdownChevron = false) -> bool {
            const ImVec2 pMin = ImGui::GetCursorScreenPos();
            const ImVec2 pMax(pMin.x + width, pMin.y + btnH);
            const bool clicked = ImGui::InvisibleButton(id, ImVec2(width, btnH));
            const bool hovered = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive();

            ImVec4 bg = Kite::EditorTheme::BgElevated;
            ImVec4 border = Kite::EditorTheme::BorderSubtle;
            if (active && activeFill) {
                bg = *activeFill;
                border = Kite::EditorTheme::WithAlpha(*activeFill, 0.90f);
            } else if (held) {
                bg = Kite::EditorTheme::BgActive;
                border = Kite::EditorTheme::BorderStrong;
            } else if (hovered) {
                bg = Kite::EditorTheme::BgHover;
                border = Kite::EditorTheme::BorderStrong;
            }
            Kite::EditorWidgets::DrawElevatedSurface(dl, pMin, pMax, bg, 4.0f, false, true, &border);

            const float iconSize = 14.0f;
            const float padL = 8.0f;
            const ImVec2 textSz = label ? ImGui::CalcTextSize(label) : ImVec2(0.0f, 0.0f);
            const float chevW = hasDropdownChevron ? ImGui::CalcTextSize(KITE_ICON_CHEVRON_DOWN).x + 4.0f : 0.0f;
            const float contentW = iconSize + (label ? 5.0f + textSz.x : 0.0f) + chevW;
            const float startX = pMin.x + (std::max)(padL, (width - contentW) * 0.5f);
            const float midY = (pMin.y + pMax.y) * 0.5f;

            const ImU32 finalIconTint = Kite::EditorTheme::ToU32(
                hovered && !active ? Kite::EditorTheme::TextPrimary : iconTint);
            Kite::EditorIconAtlas::Get().Draw(dl, ImVec2(startX, midY - iconSize * 0.5f), iconSize, iconId, finalIconTint);

            if (label) {
                const ImU32 textCol = Kite::EditorTheme::ToU32(
                    active ? Kite::EditorTheme::TextPrimary
                           : (hovered ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::TextSecondary));
                dl->AddText(ImVec2(startX + iconSize + 5.0f, midY - textSz.y * 0.5f), textCol, label);
            }
            if (hasDropdownChevron) {
                const ImVec2 chevSz = ImGui::CalcTextSize(KITE_ICON_CHEVRON_DOWN);
                dl->AddText(ImVec2(pMax.x - chevSz.x - 6.0f, midY - chevSz.y * 0.5f),
                            Kite::EditorTheme::ToU32(Kite::EditorTheme::TextMuted), KITE_ICON_CHEVRON_DOWN);
            }
            return clicked;
        };

        // --- 1. LEFT CLUSTER: File / Create / Compile ---
        if (DrawToolbarBtn("##ToolbarSaveBtn", Kite::EditorIconId::Save, Kite::EditorTheme::IconNeutral, "Save", 68.0f)) {
            SaveScene();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Save active scene (Ctrl+S)");
        }

        ImGui::SameLine(0.0f, 5.0f);
        if (DrawToolbarBtn("##ToolbarAddBtn", Kite::EditorIconId::Plus, Kite::EditorTheme::IconNeutral, "Add", 72.0f, false, nullptr, true)) {
            ImGui::OpenPopup("ToolbarAddEntityPopup");
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Quickly add Entity, Light, Camera, Mesh, or VFX to Scene");
        }
        if (ImGui::BeginPopup("ToolbarAddEntityPopup")) {
            m_SceneHierarchyPanel.DrawCreateMenu();
            ImGui::EndPopup();
        }

        ImGui::SameLine(0.0f, 5.0f);
        auto& scriptCompiler = Kite::ScriptCompiler::Get();
        const bool isCompilingScripts = scriptCompiler.IsCompiling();
        if (isCompilingScripts) {
            const float time = static_cast<float>(ImGui::GetTime());
            const float pulse = 0.70f + 0.30f * sinf(time * 6.0f);
            const ImVec4 compBg(0.75f * pulse, 0.52f * pulse, 0.14f, 0.90f);
            const int dotCount = (static_cast<int>(time * 3.0f)) % 4;
            const std::string compText = std::string("Compiling") + std::string(dotCount, '.');
            DrawToolbarBtn("##ToolbarCompileBtn", Kite::EditorIconId::Compile, Kite::EditorTheme::TextPrimary,
                           compText.c_str(), 106.0f, true, &compBg);
        } else if (m_ScriptCompileStatusTimer > 0.0f) {
            DrawToolbarBtn("##ToolbarCompileBtn", Kite::EditorIconId::Compile, Kite::EditorTheme::TextPrimary,
                           m_ScriptCompileStatusText.c_str(), 106.0f, true, &m_ScriptCompileStatusColor);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                TriggerScriptCompilationAndReload();
            }
        } else {
            if (DrawToolbarBtn("##ToolbarCompileBtn", Kite::EditorIconId::Compile, Kite::EditorTheme::IconLight, "Compile", 88.0f)) {
                TriggerScriptCompilationAndReload();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("Compile C++ Scripts & Hot-Reload DLL (F9 / Ctrl+B)");
            }
        }

        // --- 2. CENTER CLUSTER: Matte Segmented Transport Capsule + SimSpeed ---
        const float transportPillWidth = 96.0f;
        const float centerClusterWidth = transportPillWidth + 64.0f;
        const float centerTargetX = (mainViewport->WorkSize.x - centerClusterWidth) * 0.5f;
        if (ImGui::GetCursorPosX() + 10.0f < centerTargetX) {
            ImGui::SameLine(centerTargetX);
        } else {
            ImGui::SameLine(0.0f, 12.0f);
        }

        const bool playing = (m_SceneState == SceneState::Play);
        const bool paused = (m_SceneState == SceneState::Pause);

        ImDrawListSplitter transportSplitter;
        Kite::EditorWidgets::BeginSegmentedGroup(transportSplitter, ImVec2(3.0f, 2.0f));
        {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 0.0f));
            const ImVec4 playTint = playing ? Kite::EditorTheme::StopRed : Kite::EditorTheme::PlayGreen;
            if (Kite::EditorWidgets::SegmentedIconButton(
                    "##PlayStop",
                    playing ? Kite::EditorIconId::Stop : Kite::EditorIconId::Play,
                    playing,
                    playing ? "Stop Simulation (F5 / F7)" : "Play Simulation (F5)",
                    ImVec2(28.0f, 22.0f),
                    &playTint)) {
                if (playing) OnSceneStop();
                else OnScenePlay();
            }

            ImGui::SameLine();
            const bool pauseEnabled = (playing || paused);
            const ImVec4 pauseTint = pauseEnabled
                ? (paused ? Kite::EditorTheme::AccentPrimaryHover : Kite::EditorTheme::PauseAmber)
                : Kite::EditorTheme::WithAlpha(Kite::EditorTheme::TextMuted, 0.40f);
            ImGui::BeginDisabled(!pauseEnabled);
            if (Kite::EditorWidgets::SegmentedIconButton(
                    "##PauseResume",
                    Kite::EditorIconId::Pause,
                    paused,
                    paused ? "Resume Simulation (F6)" : "Pause Simulation (F6)",
                    ImVec2(28.0f, 22.0f),
                    &pauseTint)) {
                if (paused) OnScenePlay();
                else OnScenePause();
            }
            ImGui::EndDisabled();

            ImGui::SameLine();
            const ImVec4 stepTint = paused
                ? Kite::EditorTheme::IconNeutral
                : Kite::EditorTheme::WithAlpha(Kite::EditorTheme::TextMuted, 0.40f);
            ImGui::BeginDisabled(!paused);
            if (Kite::EditorWidgets::SegmentedIconButton(
                    "##StepFrame",
                    Kite::EditorIconId::StepForward,
                    false,
                    "Step 1 Frame (O) - pause the simulation first",
                    ImVec2(28.0f, 22.0f),
                    &stepTint)) {
                m_StepSingleFrame = true;
            }
            ImGui::EndDisabled();
            ImGui::PopStyleVar();
        }
        Kite::EditorWidgets::EndSegmentedGroup(transportSplitter, ImVec2(3.0f, 2.0f), 5.0f);

        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetNextItemWidth(52.0f);
        ImGui::DragFloat("##SimSpeed", &m_SimulationSpeed, 0.05f, 0.1f, 2.0f, "%.1fx");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Simulation Speed Multiplier (0.1x - 2.0x)");
        }

        // --- 3. RIGHT CLUSTER: Plugins & Project Settings (Never clipped) ---
        const float pluginsW = 80.0f;
        const float settingsW = 84.0f;
        const float rightClusterWidth = pluginsW + 6.0f + settingsW + 10.0f;
        const float rightTargetX = mainViewport->WorkSize.x - rightClusterWidth;
        if (ImGui::GetCursorPosX() + 8.0f < rightTargetX) {
            ImGui::SameLine(rightTargetX);
        } else {
            ImGui::SameLine(0.0f, 8.0f);
        }

        if (DrawToolbarBtn("##ToolbarPluginsBtn", Kite::EditorIconId::Plugins, Kite::EditorTheme::IconNeutral, "Plugins", pluginsW, m_ShowPluginsPanel)) {
            m_ShowPluginsPanel = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Open Engine & Project Plugins Manager");
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (DrawToolbarBtn("##ToolbarSettingsBtn", Kite::EditorIconId::Settings, Kite::EditorTheme::IconNeutral, "Settings", settingsW, m_ShowProjectSettingsModal)) {
            m_ShowProjectSettingsModal = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Open Project Settings & Graphics RHI Configuration (Ctrl+Shift+P)");
        }

        ImGui::PopStyleVar(); // FrameRounding
    }
    ImGui::End();
    ImGui::PopStyleColor(); // WindowBg
    ImGui::PopStyleVar(2);
}


void EditorLayer::RenderMainMenuBar() {
    // 1. Global Main Menu Bar (At the absolute top of the application window)
    if (ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            // Project Management
            if (ImGui::MenuItem("New Project...")) {
                NewProject();
            }
            if (ImGui::MenuItem("Open Project...", "Ctrl+Shift+O")) {
                OpenProject();
            }
            if (ImGui::MenuItem("Save Project")) {
                SaveProject();
            }
            if (ImGui::MenuItem("Save Project As...")) {
                SaveProjectAs();
            }
            if (ImGui::MenuItem("Project Settings...", "Ctrl+Shift+P")) {
                m_ShowProjectSettingsModal = true;
            }
            ImGui::Separator();

            // Scene Operations
            if (ImGui::MenuItem("New Scene", "Ctrl+N")) {
                NewScene();
            }
            if (ImGui::MenuItem("Open Scene...", "Ctrl+O")) {
                OpenScene();
            }
            if (ImGui::MenuItem("Save Scene", "Ctrl+S")) {
                SaveScene();
            }
            if (ImGui::MenuItem("Save Scene As...", "Ctrl+Shift+S")) {
                SaveSceneAs();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Export Standalone Game...", "Ctrl+Shift+E")) {
                m_ShowExportGameModal = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Reset Simulation", "Ctrl+R")) {
                ResetSimulation();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Exit", "Alt+F4")) {
                RequestClose();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Edit")) {
            const bool canEditHistory = (m_SceneState == SceneState::Edit && !WorkFrozen());
            const std::string undoLabel = m_SceneHistory.CanUndo()
                ? ("Undo " + std::string(m_SceneHistory.GetUndoLabel()))
                : "Undo";
            const std::string redoLabel = m_SceneHistory.CanRedo()
                ? ("Redo " + std::string(m_SceneHistory.GetRedoLabel()))
                : "Redo";
            if (ImGui::MenuItem(undoLabel.c_str(), "Ctrl+Z", false, canEditHistory && m_SceneHistory.CanUndo())) {
                UndoSceneEdit();
            }
            if (ImGui::MenuItem(redoLabel.c_str(), "Ctrl+Y", false, canEditHistory && m_SceneHistory.CanRedo())) {
                RedoSceneEdit();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Editor Preferences...")) {
                m_EditorPreferences.Open();
            }
            if (ImGui::MenuItem("Plugins...")) {
                m_ShowPluginsPanel = true;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Asset")) {
            if (ImGui::MenuItem("Compile Modified Assets", "Ctrl+Shift+B")) {
                CompileAndHotReloadAssets(false);
            }
            if (ImGui::MenuItem("Rebuild All Binary Caches", "Shift+F9")) {
                CompileAndHotReloadAssets(true);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Build")) {
            bool canCompile = !Kite::ScriptCompiler::Get().IsCompiling();
            if (ImGui::MenuItem("Compile Scripts", "F9 / Ctrl+B", false, canCompile)) {
                TriggerScriptCompilationAndReload();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Export Standalone Game (Package .kitepak)...", "Ctrl+Shift+E")) {
                m_ShowExportGameModal = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Open in Visual Studio")) {
                OpenInVisualStudio();
            }
            if (ImGui::MenuItem("Open Scripts Directory")) {
                OpenScriptsDirectory();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Entity")) {
            if (ImGui::MenuItem("Create Empty Entity")) {
                if (m_SceneState == SceneState::Edit && m_Scene && !WorkFrozen()) {
                    m_SceneHistory.BeginTransaction(*m_Scene, "Create Entity", {}, m_PhysicsScene.get(), &m_SerializerContext);
                }
                auto entity = m_Scene->CreateEntity("Empty Entity");
                entity.AddComponent<Kite::TransformComponent>();
                m_SceneHierarchyPanel.SetSelectedEntity(entity);
                if (m_SceneState == SceneState::Edit && m_Scene) {
                    if (m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false)) {
                        UpdateWindowTitle();
                    }
                }
            }
            ImGui::Separator();
            if (ImGui::BeginMenu("3D Object")) {
                if (ImGui::MenuItem("Cube")) {
                    m_SceneHierarchyPanel.CreatePrimitive(0, glm::vec3(0.0f, 0.5f, 0.0f));
                }
                if (ImGui::MenuItem("Sphere")) {
                    m_SceneHierarchyPanel.CreatePrimitive(1, glm::vec3(0.0f, 1.0f, 0.0f));
                }
                if (ImGui::MenuItem("Cylinder")) {
                    m_SceneHierarchyPanel.CreatePrimitive(2, glm::vec3(0.0f, 0.5f, 0.0f));
                }
                if (ImGui::MenuItem("Cone")) {
                    m_SceneHierarchyPanel.CreatePrimitive(3, glm::vec3(0.0f, 0.5f, 0.0f));
                }
                if (ImGui::MenuItem("Plane")) {
                    m_SceneHierarchyPanel.CreatePrimitive(4, glm::vec3(0.0f, 0.0f, 0.0f));
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Physics Templates")) {
                if (ImGui::MenuItem("Dynamic Box (Falling)")) {
                    m_SceneHierarchyPanel.CreatePrimitive(0, glm::vec3(0.0f, 2.0f, 0.0f), true);
                }
                if (ImGui::MenuItem("Dynamic Sphere (Falling)")) {
                    m_SceneHierarchyPanel.CreatePrimitive(1, glm::vec3(0.0f, 2.0f, 0.0f), true);
                }
                ImGui::EndMenu();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Simulation")) {
            if (ImGui::MenuItem("Play", "F5", m_SceneState == SceneState::Play, m_SceneState != SceneState::Play)) {
                OnScenePlay();
            }
            if (ImGui::MenuItem("Pause", "F6", m_SceneState == SceneState::Pause, m_SceneState == SceneState::Play)) {
                OnScenePause();
            }
            if (ImGui::MenuItem("Stop", "F7", m_SceneState == SceneState::Edit, m_SceneState != SceneState::Edit)) {
                OnSceneStop();
            }
            if (ImGui::MenuItem("Step 1 Frame", "O", false, m_SceneState == SceneState::Pause)) {
                m_StepSingleFrame = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Reset Scene", "Ctrl+R")) {
                ResetSimulation();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Gizmo")) {
            if (ImGui::MenuItem("Select Tool", "Q", m_GizmoType == -1)) {
                m_GizmoType = -1;
            }
            if (ImGui::MenuItem("Translate", "W", m_GizmoType == ImGuizmo::OPERATION::TRANSLATE)) {
                m_GizmoType = ImGuizmo::OPERATION::TRANSLATE;
            }
            if (ImGui::MenuItem("Rotate", "E", m_GizmoType == ImGuizmo::OPERATION::ROTATE)) {
                m_GizmoType = ImGuizmo::OPERATION::ROTATE;
            }
            if (ImGui::MenuItem("Scale", "R", m_GizmoType == ImGuizmo::OPERATION::SCALE)) {
                m_GizmoType = ImGuizmo::OPERATION::SCALE;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Local Coordinates", nullptr, m_GizmoModeLocal)) {
                m_GizmoModeLocal = !m_GizmoModeLocal;
            }
            if (ImGui::MenuItem("Grid Snapping", nullptr, m_SnapEnabled)) {
                m_SnapEnabled = !m_SnapEnabled;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            ImGui::MenuItem("Hierarchy", nullptr, &m_ShowSceneHierarchy);
            ImGui::MenuItem("Inspector", nullptr, &m_ShowProperties);
            ImGui::MenuItem("Console", nullptr, &m_ShowConsole);
            ImGui::MenuItem("Project", nullptr, &m_ShowContentBrowser);
            ImGui::MenuItem("Prefab Studio", nullptr, &m_ShowPrefabStudio);
            ImGui::MenuItem("UI Library", nullptr, &m_ShowUIPalette);
            const WorkspaceTab* activeStudio = FindWorkspaceTab(m_ActiveWorkspaceTabID);
            const bool canvasWorkspaceActive = (activeStudio && activeStudio->Kind == WorkspaceTabKind::CanvasStudio);
            if (ImGui::MenuItem("UI Canvas Studio", nullptr, canvasWorkspaceActive)) {
                if (canvasWorkspaceActive) {
                    m_ActiveWorkspaceTabID = 0;
                } else {
                    ActivateOrCreateWorkspaceTab(WorkspaceTabKind::CanvasStudio);
                }
            }
            if (ImGui::MenuItem("New UI Canvas Tab")) {
                CreateCanvasStudioTab(true);
            }
            const bool matWorkspaceActive = (activeStudio && activeStudio->Kind == WorkspaceTabKind::MaterialGraph);
            if (ImGui::MenuItem("Material Graph Studio", nullptr, matWorkspaceActive)) {
                if (matWorkspaceActive) {
                    m_ActiveWorkspaceTabID = 0;
                } else {
                    ActivateOrCreateWorkspaceTab(WorkspaceTabKind::MaterialGraph);
                }
            }
            if (ImGui::MenuItem("New Material Graph Tab")) {
                CreateMaterialGraphTab(true);
            }
            const bool animWorkspaceActive = (activeStudio && activeStudio->Kind == WorkspaceTabKind::Animation);
            if (ImGui::MenuItem("Animation Studio", nullptr, animWorkspaceActive)) {
                if (animWorkspaceActive) {
                    m_ActiveWorkspaceTabID = 0;
                } else {
                    ActivateOrCreateWorkspaceTab(WorkspaceTabKind::Animation);
                }
            }
            if (ImGui::MenuItem("New Animation Studio Tab")) {
                CreateAnimationStudioTab(true);
            }
            const bool vfxWorkspaceActive = (activeStudio && activeStudio->Kind == WorkspaceTabKind::VFX);
            if (ImGui::MenuItem("VFX Studio", nullptr, vfxWorkspaceActive)) {
                if (vfxWorkspaceActive) {
                    m_ActiveWorkspaceTabID = 0;
                } else {
                    ActivateOrCreateWorkspaceTab(WorkspaceTabKind::VFX);
                }
            }
            if (ImGui::MenuItem("New VFX Studio Tab")) {
                CreateVFXStudioTab(true);
            }
            if (ImGui::BeginMenu("Developer / Advanced")) {
                ImGui::MenuItem("HLSL Shader Studio", nullptr, &m_ShowHLSLStudio);
                ImGui::EndMenu();
            }
            ImGui::MenuItem("Plugins", nullptr, &m_ShowPluginsPanel);
            ImGui::MenuItem("Profiler & Diagnostics", nullptr, &m_ShowTelemetry);
            ImGui::MenuItem("NavMesh Baker", nullptr, &m_ShowNavMeshBaker);
            ImGui::MenuItem("Physics Wireframe", "F1", &m_ShowPhysicsDebug);
            if (ImGui::BeginMenu("Nanite Visualization")) {
                for (uint32_t i = 0u; i < Kite::kNaniteVisualizeModeCount; ++i) {
                    const auto mode = static_cast<Kite::NaniteVisualizeMode>(i);
                    if (ImGui::MenuItem(Kite::NaniteVisualizeModeName(mode), nullptr, m_NaniteVisualizeMode == mode)) {
                        m_NaniteVisualizeMode = mode;
                    }
                }
                ImGui::EndMenu();
            }
            if (m_RHIViewport && m_RHIViewport->IsValid()) {
                bool isHDR = m_RHIViewport->IsHDR();
                if (ImGui::MenuItem("HDR Viewport (RGBA16_FLOAT)", nullptr, &isHDR)) {
                    m_RHIViewport->SetHDR(isHDR);
                    ClearRHIViewport();
                }
            }
            if (ImGui::BeginMenu("Rendering Features")) {
                bool fxChanged = false;
                fxChanged |= ImGui::MenuItem("Real-Time Shadows", nullptr, &m_EnableShadows);
                fxChanged |= ImGui::MenuItem("Skybox & IBL Environment", nullptr, &m_EnableSkybox);
                fxChanged |= ImGui::MenuItem("Screen-Space Reflections (SSR)", nullptr, &m_EnableSSR);
                fxChanged |= ImGui::MenuItem("Planar Reflections", nullptr, &m_EnablePlanarReflections);
                fxChanged |= ImGui::MenuItem("Ambient Occlusion (GTAO)", nullptr, &m_EnableGTAO);
                fxChanged |= ImGui::MenuItem("Contact Shadows", nullptr, &m_EnableContactShadows);
                fxChanged |= ImGui::MenuItem("Subsurface Scattering (SSS)", nullptr, &m_EnableSubsurfaceScattering);
                fxChanged |= ImGui::MenuItem("Physically Based Bloom", nullptr, &m_EnableBloom);
                bool fogEnabled = IsViewportFogEnabled();
                if (ImGui::MenuItem("Volumetric Fog", nullptr, &fogEnabled)) { m_ViewportFogOverride = fogEnabled; fxChanged = true; }
                if (m_ViewportFogOverride.has_value() && ImGui::MenuItem("Use Scene Fog Setting")) {
                    m_ViewportFogOverride.reset();
                    fxChanged = true;
                }
                fxChanged |= ImGui::MenuItem("Tone Mapping", nullptr, &m_EnableToneMapping);
                fxChanged |= ImGui::MenuItem("Auto-Exposure", nullptr, &m_EnableAutoExposure);
                bool ddgiEnabled = IsViewportDDGIEnabled();
                if (ImGui::MenuItem("Experimental DDGI", nullptr, &ddgiEnabled)) { m_ViewportDDGIOverride = ddgiEnabled; fxChanged = true; }
                if (m_ViewportDDGIOverride.has_value() && ImGui::MenuItem("Use Scene DDGI Setting")) {
                    m_ViewportDDGIOverride.reset();
                    fxChanged = true;
                }
                fxChanged |= ImGui::MenuItem("FXAA (Single-Sample)", nullptr, &m_EnableFXAA);
                fxChanged |= ImGui::MenuItem("Temporal Anti-Aliasing (TAA)", nullptr, &m_EnableTAA);
                if (ImGui::BeginMenu("MSAA Samples")) {
                    for (int count : { 1, 2, 4, 8 }) {
                        const std::string label = count == 1 ? "1x (Off)" : (std::to_string(count) + "x");
                        if (ImGui::MenuItem(label.c_str(), nullptr, m_MSAASamples == count)) { m_MSAASamples = count; fxChanged = true; }
                    }
                    ImGui::EndMenu();
                }
                if (fxChanged) SyncEditorRenderSettingsToProject();
                ImGui::EndMenu();
            }
            ImGui::Separator();
            bool isMaximized = Kite::Application::Get().GetWindow().IsMaximized();
            if (ImGui::MenuItem(isMaximized ? "Restore Window" : "Maximize Window", "F11")) {
                if (isMaximized) {
                    Kite::Application::Get().GetWindow().Restore();
                } else {
                    Kite::Application::Get().GetWindow().Maximize();
                }
            }
            if (ImGui::MenuItem("Reset Default Layout")) {
                m_ResetLayout = true;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Camera")) {
            bool isGameCam = (m_SceneState == SceneState::Play && !m_UseEditorCameraInPlay);
            if (ImGui::MenuItem("Game View (Primary Camera)", "F2", isGameCam)) {
                m_UseEditorCameraInPlay = false;
            }
            if (ImGui::MenuItem("Eject Free-Fly Camera", "F2", !isGameCam)) {
                m_UseEditorCameraInPlay = true;
                SnapEditorCameraToGameplayView();
            }
            ImGui::EndMenu();
        }

        // Right-aligned Project & Graphics API pill inside Menu Bar
        const char* rhiShort = "Direct3D 12";
        if (Kite::RHI::RHIDevice::Get().IsNativeReady() && Kite::RHI::RHIDevice::Get().GetBackend() == Kite::RHI::RHIType::Vulkan) {
            rhiShort = "Vulkan 1.3";
        }
        std::string projName = m_CurrentProjectPath.empty() ? "Sandbox" : Kite::PathToUtf8(m_CurrentProjectPath.stem());
        const float badgeEstimate = ImGui::CalcTextSize(projName.c_str()).x + ImGui::CalcTextSize(rhiShort).x + 42.0f;
        const float menuRightEdge = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - 10.0f;
        if (ImGui::GetCursorScreenPos().x + badgeEstimate < menuRightEdge) {
            ImGui::SameLine();
            ImGui::SetCursorPosX(ImGui::GetWindowWidth() - badgeEstimate - 10.0f);
            ImGui::TextColored(Kite::EditorTheme::TextMuted, "%s", projName.c_str());
            ImGui::SameLine(0.0f, 6.0f);
            Kite::EditorWidgets::CategoryBadge(rhiShort, Kite::EditorTheme::TextSecondary, false);
        }

        ImGui::EndMainMenuBar();
    }
}

void EditorLayer::RenderStatusBar() {
    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
    const float statusBarHeight = 24.0f;
    const ImVec2 statusBarPos = ImVec2(mainViewport->WorkPos.x, mainViewport->WorkPos.y + mainViewport->WorkSize.y - statusBarHeight);
    const ImVec2 statusBarSize = ImVec2(mainViewport->WorkSize.x, statusBarHeight);

    ImGui::SetNextWindowPos(statusBarPos);
    ImGui::SetNextWindowSize(statusBarSize);
    ImGui::SetNextWindowViewport(mainViewport->ID);

    ImGuiWindowFlags statusFlags = ImGuiWindowFlags_NoDocking
                                 | ImGuiWindowFlags_NoTitleBar
                                 | ImGuiWindowFlags_NoResize
                                 | ImGuiWindowFlags_NoMove
                                 | ImGuiWindowFlags_NoScrollbar
                                 | ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 3.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, Kite::EditorTheme::BgVoid);

    if (ImGui::Begin("##UnityStatusBar", nullptr, statusFlags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddLine(statusBarPos, ImVec2(statusBarPos.x + statusBarSize.x, statusBarPos.y),
                    Kite::EditorTheme::ToU32(Kite::EditorTheme::BorderSubtle));

        if (m_CompileNotificationTimer > 0.0f) {
            ImGui::TextColored(Kite::EditorTheme::PlayGreen, KITE_ICON_CIRCLE_CHECK " %s", m_CompileNotificationMessage.c_str());
        } else if (m_SceneState == SceneState::Play) {
            ImGui::TextColored(Kite::EditorTheme::PlayGreen, KITE_ICON_PLAY " Play Mode Active  ·  WASD/Arrows move, Space brake, C switch camera");
        } else if (m_SceneState == SceneState::Pause) {
            ImGui::TextColored(Kite::EditorTheme::PauseAmber, KITE_ICON_PAUSE " Simulation Paused  ·  Hold RMB+WASD or drag gizmos");
        } else {
            ImGui::TextColored(Kite::EditorTheme::TextSecondary, KITE_ICON_CIRCLE_CHECK " Ready");
        }

        const float fps = m_LastDeltaTime > 0.0f ? 1.0f / m_LastDeltaTime : 0.0f;
        const float ms = m_LastDeltaTime * 1000.0f;
        const char* rhiName = "Direct3D 12";
        if (Kite::RHI::RHIDevice::Get().IsNativeReady() && Kite::RHI::RHIDevice::Get().GetBackend() == Kite::RHI::RHIType::Vulkan) {
            rhiName = "Vulkan 1.3";
        }

        const std::string sceneName = m_CurrentScenePath.empty() ? "Untitled Scene" : Kite::PathToUtf8(m_CurrentScenePath.filename());
        const std::string rightText = std::string(rhiName) + "  |  " + std::to_string(static_cast<int>(fps)) + " FPS (" +
                                      std::to_string(static_cast<int>(ms)) + " ms)  |  " + sceneName;

        const float textWidth = ImGui::CalcTextSize(rightText.c_str()).x;
        const float rightX = statusBarSize.x - textWidth - 14.0f;
        if (rightX > ImGui::GetCursorPosX()) {
            ImGui::SameLine(rightX);
            ImGui::TextColored(Kite::EditorTheme::TextMuted, "%s", rightText.c_str());
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

