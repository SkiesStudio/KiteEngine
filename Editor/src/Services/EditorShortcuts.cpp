#include "EditorServicePreamble.hpp"

void EditorLayer::HandleEditorShortcuts(Kite::Timestep ts) {
    const bool isHoldingRMB = Kite::Input::IsMouseButtonPressed(Kite::MouseCode::ButtonRight);
    const bool isHoldingLMB = Kite::Input::IsMouseButtonPressed(Kite::MouseCode::ButtonLeft);
    const bool isCtrlDown = Kite::Input::IsKeyPressed(Kite::KeyCode::LeftControl) || Kite::Input::IsKeyPressed(Kite::KeyCode::RightControl);
    const bool isShiftDown = Kite::Input::IsKeyPressed(Kite::KeyCode::LeftShift) || Kite::Input::IsKeyPressed(Kite::KeyCode::RightShift);

    // Editor Camera RMB Fly Navigation (Active in Edit Mode / Eject Free-Fly Mode)
    if (m_SceneState != SceneState::Play || m_UseEditorCameraInPlay) {
        if (m_ViewportHovered && isHoldingRMB && !m_CursorCaptured) {
            m_PreCaptureMousePos = glm::vec2(Kite::Input::GetMouseX(), Kite::Input::GetMouseY());
            Kite::Input::SetCursorMode(Kite::CursorMode::Locked);
            m_CursorCaptured = true;
        } else if (!isHoldingRMB && m_CursorCaptured) {
            UnlockCursor();
        }
    }

    // Safety: Emergency Escape or Shift+F1 Unlock (Unreal Engine PIE standard)
    const bool isShiftDownEscape = Kite::Input::IsKeyPressed(Kite::KeyCode::LeftShift) || Kite::Input::IsKeyPressed(Kite::KeyCode::RightShift);
    const bool isF1Down = Kite::Input::IsKeyPressed(Kite::KeyCode::F1);
    const bool isEscapeDown = Kite::Input::IsKeyPressed(Kite::KeyCode::Escape);
    bool escapeConsumed = false;
    if ((isEscapeDown || (isShiftDownEscape && isF1Down)) && IsCursorLocked()) {
        UnlockCursor();
        if (isEscapeDown) {
            escapeConsumed = true;
            m_EscKeyWasPressed = true;
        }
    }

    // Synchronize ImGui mouse processing with Engine CursorMode (Unreal / Godot style)
    if (IsCursorLocked()) {
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouse;
    } else {
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    }

    // Hotkey Controls (debounced)
    if (Kite::Input::IsKeyPressed(Kite::KeyCode::F5)) {
        if (!m_F5KeyWasPressed) {
            if (m_SceneState != SceneState::Play) {
                OnScenePlay();
            }
            m_F5KeyWasPressed = true;
        }
    } else {
        m_F5KeyWasPressed = false;
    }

    if (Kite::Input::IsKeyPressed(Kite::KeyCode::F6)) {
        if (!m_F6KeyWasPressed) {
            if (m_SceneState == SceneState::Play) {
                OnScenePause();
            } else if (m_SceneState == SceneState::Pause) {
                OnScenePlay();
            }
            m_F6KeyWasPressed = true;
        }
    } else {
        m_F6KeyWasPressed = false;
    }

    const bool isF7Down = Kite::Input::IsKeyPressed(Kite::KeyCode::F7);
    if (isF7Down || (isEscapeDown && !escapeConsumed)) {
        if ((isF7Down && !m_F7KeyWasPressed) || (isEscapeDown && !m_EscKeyWasPressed)) {
            if (m_SceneState != SceneState::Edit) {
                OnSceneStop();
            }
            if (isF7Down) m_F7KeyWasPressed = true;
            if (isEscapeDown) m_EscKeyWasPressed = true;
        }
    }
    if (!isF7Down) {
        m_F7KeyWasPressed = false;
    }
    if (!isEscapeDown) {
        m_EscKeyWasPressed = false;
    }

    if (!isCtrlDown && Kite::Input::IsKeyPressed(Kite::KeyCode::O)) {
        if (!m_OKeyWasPressed) {
            if (m_SceneState == SceneState::Pause) {
                m_StepSingleFrame = true;
            }
            m_OKeyWasPressed = true;
        }
    } else if (!isCtrlDown) {
        m_OKeyWasPressed = false;
    }

    if (m_CompileNotificationTimer > 0.0f) {
        m_CompileNotificationTimer -= ts.GetSeconds();
    }
    if (m_ScriptCompileStatusTimer > 0.0f) {
        m_ScriptCompileStatusTimer -= ts.GetSeconds();
    }

    if (Kite::Input::IsKeyPressed(Kite::KeyCode::F9)) {
        if (!m_F9KeyWasPressed) {
            TriggerScriptCompilationAndReload();
            m_F9KeyWasPressed = true;
        }
    } else {
        m_F9KeyWasPressed = false;
    }

    // File Shortcut Hotkeys (Ctrl+S, Ctrl+Shift+S, Ctrl+O, Ctrl+N, Ctrl+B)
    const bool materialWorkspaceActive = IsStudioWorkspaceActive();
    if (isCtrlDown && !ImGui::GetIO().WantTextInput) {
        if (Kite::Input::IsKeyPressed(Kite::KeyCode::B)) {
            if (!m_BKeyWasPressed) {
                TriggerScriptCompilationAndReload();
                m_BKeyWasPressed = true;
            }
        } else {
            m_BKeyWasPressed = false;
        }

        if (!materialWorkspaceActive) {
            if (Kite::Input::IsKeyPressed(Kite::KeyCode::S)) {
                if (!m_SKeyWasPressed) {
                    if (isShiftDown) {
                        SaveSceneAs();
                    } else {
                        SaveScene();
                    }
                    m_SKeyWasPressed = true;
                }
            } else {
                m_SKeyWasPressed = false;
            }

            if (Kite::Input::IsKeyPressed(Kite::KeyCode::N)) {
                if (!m_NKeyWasPressed) {
                    NewScene();
                    m_NKeyWasPressed = true;
                }
            } else {
                m_NKeyWasPressed = false;
            }

            if (Kite::Input::IsKeyPressed(Kite::KeyCode::O)) {
                if (!m_CtrlOKeyWasPressed) {
                    if (isShiftDown) {
                        OpenProject();
                    } else {
                        OpenScene();
                    }
                    m_CtrlOKeyWasPressed = true;
                }
            } else {
                m_CtrlOKeyWasPressed = false;
            }

            if (m_SceneState == SceneState::Edit && !WorkFrozen()) {
                if (Kite::Input::IsKeyPressed(Kite::KeyCode::Z)) {
                    if (!m_ZKeyWasPressed) {
                        if (isShiftDown) {
                            RedoSceneEdit();
                        } else {
                            UndoSceneEdit();
                        }
                        m_ZKeyWasPressed = true;
                    }
                } else {
                    m_ZKeyWasPressed = false;
                }

                if (Kite::Input::IsKeyPressed(Kite::KeyCode::Y)) {
                    if (!m_YKeyWasPressed) {
                        RedoSceneEdit();
                        m_YKeyWasPressed = true;
                    }
                } else {
                    m_YKeyWasPressed = false;
                }
            } else {
                m_ZKeyWasPressed = false;
                m_YKeyWasPressed = false;
            }
        } else {
            m_SKeyWasPressed = false;
            m_NKeyWasPressed = false;
            m_CtrlOKeyWasPressed = false;
            m_ZKeyWasPressed = false;
            m_YKeyWasPressed = false;
        }
    } else {
        m_ZKeyWasPressed = false;
        m_YKeyWasPressed = false;
    }

    if (Kite::Input::IsKeyPressed(Kite::KeyCode::R)) {
        if (!m_RKeyWasPressed) {
            if (isCtrlDown || m_SceneState == SceneState::Play) {
                ResetSimulation();
            } else if (!materialWorkspaceActive && !isHoldingRMB && !ImGui::GetIO().WantTextInput) {
                m_GizmoType = ImGuizmo::OPERATION::SCALE;
            }
            m_RKeyWasPressed = true;
        }
    } else {
        m_RKeyWasPressed = false;
    }

    // Gizmo Hotkeys (Q: Select, W: Move, E: Rotate, F: Frame Selected) when in Scene workspace
    if (!materialWorkspaceActive && !isHoldingRMB && !ImGui::GetIO().WantTextInput && m_SceneState != SceneState::Play) {
        if (Kite::Input::IsKeyPressed(Kite::KeyCode::Q)) {
            m_GizmoType = -1;
        } else if (Kite::Input::IsKeyPressed(Kite::KeyCode::W)) {
            m_GizmoType = ImGuizmo::OPERATION::TRANSLATE;
        } else if (Kite::Input::IsKeyPressed(Kite::KeyCode::E)) {
            m_GizmoType = ImGuizmo::OPERATION::ROTATE;
        }
    }

    if (!materialWorkspaceActive && (m_ViewportHovered || m_ViewportFocused) &&
        !ImGui::GetIO().WantTextInput && !ImGuizmo::IsUsing() && m_SceneState != SceneState::Play &&
        !isCtrlDown && Kite::Input::IsKeyPressed(Kite::KeyCode::F)) {
        if (!m_FKeyWasPressed) {
            if (m_Scene && m_CameraController) {
                if (auto selected = m_SceneHierarchyPanel.GetSelectedEntity(); selected && !IsPilotingEntity(selected)) {
                    glm::vec3 center(0.0f);
                    float radius = 1.0f;
                    if (ComputeEntitySelectionBounds(selected, center, radius)) {
                        m_CameraController->FrameTarget(center, radius);
                    }
                }
            }
            m_FKeyWasPressed = true;
        }
    } else {
        m_FKeyWasPressed = false;
    }

    if (Kite::Input::IsKeyPressed(Kite::KeyCode::F2)) {
        if (!m_F2KeyWasPressed) {
            m_UseEditorCameraInPlay = !m_UseEditorCameraInPlay;
            if (m_UseEditorCameraInPlay) {
                SnapEditorCameraToGameplayView();
            }
            m_F2KeyWasPressed = true;
        }
    } else {
        m_F2KeyWasPressed = false;
    }

    if (Kite::Input::IsKeyPressed(Kite::KeyCode::F1) && !isShiftDownEscape) {
        if (!m_F1KeyWasPressed) {
            m_ShowPhysicsDebug = !m_ShowPhysicsDebug;
            m_F1KeyWasPressed = true;
        }
    } else if (!Kite::Input::IsKeyPressed(Kite::KeyCode::F1)) {
        m_F1KeyWasPressed = false;
    }

    if (Kite::Input::IsKeyPressed(Kite::KeyCode::F11)) {
        if (!m_F11KeyWasPressed) {
            auto& window = Kite::Application::Get().GetWindow();
            if (window.IsMaximized()) {
                window.Restore();
            } else {
                window.Maximize();
            }
            m_F11KeyWasPressed = true;
        }
    } else {
        m_F11KeyWasPressed = false;
    }

}
