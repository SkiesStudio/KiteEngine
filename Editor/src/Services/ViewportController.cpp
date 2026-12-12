#include "EditorServicePreamble.hpp"

bool EditorLayer::IsCursorLocked() const {
    return Kite::Input::GetCursorMode() == Kite::CursorMode::Locked;
}

void EditorLayer::UnlockCursor() {
    if (Kite::Input::GetCursorMode() == Kite::CursorMode::Locked || m_CursorCaptured) {
        Kite::Input::SetCursorMode(Kite::CursorMode::Normal);
        Kite::Input::ResetMouseDeltaSuppression();
        if (m_CursorCaptured) {
            Kite::Application::Get().GetWindow().SetCursorPosition(m_PreCaptureMousePos.x, m_PreCaptureMousePos.y);
            m_CursorCaptured = false;
        }
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    }
}


void EditorLayer::Set2DViewMode(bool enabled) {
    if (!m_CameraController) return;
    m_CameraController->Set2DMode(enabled);

    // Synchronize 2D UI grid snapping settings onto instanced viewport & studio gizmos
    auto syncGizmoSnap = [&](Kite::RectTransformGizmo& gizmo) {
        auto& gizmoSettings = gizmo.GetSettings();
        gizmoSettings.SnapToGrid = m_UI2DSnapEnabled;
        gizmoSettings.SnapIsPercentage = m_UI2DSnapIsPercentage;
        gizmoSettings.SnapIncrement = m_UI2DSnapPixel;
        gizmoSettings.SnapPercent = m_UI2DSnapPercent;
    };
    syncGizmoSnap(m_Viewport2DGizmo);
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::CanvasStudio && tab.CanvasPanel) {
            syncGizmoSnap(tab.CanvasPanel->GetGizmo());
        }
    }

    if (enabled) {
        KITE_INFO("[Editor] Viewport 2D UI Edit Mode enabled (orthogonal projection locked facing canvas plane)");
    } else {
        KITE_INFO("[Editor] Viewport 3D Edit Mode restored");
    }
}

bool EditorLayer::Is2DViewMode() const {
    return m_CameraController ? m_CameraController->Is2DMode() : false;
}


void EditorLayer::UpdateSceneViewportRender(Kite::Timestep ts) {
    const bool materialWorkspaceActive = IsStudioWorkspaceActive();
    if (m_PendingViewportWidth > 0u && m_PendingViewportHeight > 0u &&
        (m_PendingViewportWidth != m_ViewportWidth || m_PendingViewportHeight != m_ViewportHeight)) {
        m_ViewportWidth = m_PendingViewportWidth;
        m_ViewportHeight = m_PendingViewportHeight;
        m_PendingViewportWidth = 0;
        m_PendingViewportHeight = 0;
        auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext());
        if (rc) rc->DrainAndWait(5000u, false);
        if (m_RHIViewport && m_RHIViewport->IsValid()) {
            m_RHIViewport->Resize(m_ViewportWidth, m_ViewportHeight);
            const bool willRenderMainScene = m_Scene && (!materialWorkspaceActive || m_SceneState == SceneState::Play);
            if (!willRenderMainScene) {
                ClearRHIViewport();
            }
        }
        if (m_CameraController) {
            m_CameraController->OnResize(m_ViewportWidth, m_ViewportHeight);
        }
        if (rc) {
            rc->ExecuteOnOwnerThread([w = m_ViewportWidth, h = m_ViewportHeight] {
                Kite::RenderService::Get().SetViewportSize(w, h);
            });
        } else {
            Kite::RenderService::Get().SetViewportSize(m_ViewportWidth, m_ViewportHeight);
        }
    }

    // Editor Free-Fly Camera (Active in Edit mode, Pause mode, or Eject Free-Fly mode during Play)
    if (!materialWorkspaceActive && (m_SceneState != SceneState::Play || m_UseEditorCameraInPlay)) {
        if ((m_ViewportHovered || m_ViewportFocused || m_CursorCaptured || IsCursorLocked()) && !ImGui::GetIO().WantTextInput) {
            const bool isManipulatingGizmo = (m_SceneState == SceneState::Edit) && ImGuizmo::IsUsing();
            if (!isManipulatingGizmo && !m_ActivePluginToolCapturedViewport && !m_SunOrbitActive) {
                m_CameraController->OnUpdate(ts);
                if (m_SceneState == SceneState::Edit && IsPilotingCamera()) {
                    SyncPilotedCameraFromController();
                }
            }
        }
    }


    // ----------------------------------------------------
    // Active Camera Selection & CameraDirector Synchronization (M17-D2)
    // ----------------------------------------------------
    const float viewportAspect = (m_ViewportHeight > 0)
        ? (static_cast<float>(m_ViewportWidth) / static_cast<float>(m_ViewportHeight))
        : (16.0f / 9.0f);
    if (m_Scene) {
        m_Scene->GetCameraDirector().SetDefaultViewportAspect(viewportAspect);
        if (m_SceneState != SceneState::Play) {
            m_Scene->UpdateWorldTransforms();
            m_Scene->GetCameraDirector().Evaluate(*m_Scene, 0.0f, viewportAspect);
        } else if (std::abs(m_Scene->GetCameraDirector().GetActivePose().AspectRatio - viewportAspect) > 1e-4f) {
            // Re-evaluate without advancing blend elapsed if viewport resized this frame
            m_Scene->GetCameraDirector().Evaluate(*m_Scene, 0.0f, viewportAspect);
        }
    }

    const bool hasDirectorCam = m_Scene && m_Scene->GetCameraDirector().HasActiveCamera();
    bool usingEditorCamera = (m_SceneState != SceneState::Play || m_UseEditorCameraInPlay || !hasDirectorCam);
    m_ActiveCameraIsSceneCamera = !usingEditorCamera && hasDirectorCam;

    // ----------------------------------------------------
    // Multi-Pass RHI Scene Rendering (Direct3D 12 / Vulkan)
    // ----------------------------------------------------
    Kite::SceneRenderSettings renderSettings;
    const auto authoredFog = Kite::ExtractVolumetricFog(*m_Scene);
    const auto authoredDDGI = Kite::ExtractDDGIProbeGrid(*m_Scene);
    Kite::RenderSettingsSync::ApplyToSceneSettings(
        BuildEditorProjectRenderSettings(),
        renderSettings,
        m_ViewportFogOverride,
        authoredFog.has_value(),
        m_ViewportDDGIOverride,
        authoredDDGI.has_value(),
        std::nullopt);
    renderSettings.HiZVisualizationLevel = m_HiZVisualizationLevel;
    renderSettings.NaniteVisualize = m_NaniteVisualizeMode;
    renderSettings.FreezeNaniteLODCut = m_FreezeNaniteLODCut;
    renderSettings.AtmoDebugView = m_AtmoDebugView;
    renderSettings.EnableWater = m_EnableWater;
    renderSettings.WaterQuality = static_cast<Kite::WaterQualityTier>(std::clamp(m_WaterQuality, 0, 3));
    renderSettings.WaterDebugView = m_WaterDebugView;
    renderSettings.TerrainQuality = static_cast<Kite::TerrainQualityTier>(std::clamp(m_TerrainQuality, 0, 3));
    renderSettings.TerrainDebugView = m_TerrainDebugView;
    renderSettings.RTDebugView = m_RTDebugView;
    renderSettings.ForceRayTracingRasterFallback = m_ForceRayTracingRasterFallback;
    renderSettings.EnableVirtualShadowMaps = m_EnableVirtualShadowMaps && renderSettings.EnableShadows;
    renderSettings.VSMFilter = static_cast<Kite::VSMFilterMode>(std::clamp(m_VSMFilterMode, 0, 3));
    renderSettings.EnableAsyncCompute = m_EnableAsyncCompute;
    renderSettings.ShowPhysicsDebug = m_ShowPhysicsDebug;
    renderSettings.PhysicsDrawSettings = m_PhysicsDrawSettings;
    m_ViewportDebugDraw.ShowPhysicsDebug = m_ShowPhysicsDebug;
    m_ViewportDebugDraw.Physics = m_PhysicsDrawSettings;
    m_ViewportDebugDraw.Enabled = m_ShowPhysicsDebug ||
                                  m_ViewportDebugDraw.ShowEntityBounds ||
                                  m_ViewportDebugDraw.ShowLightVolumes ||
                                  m_ViewportDebugDraw.ShowReflectionProbes ||
                                  m_ViewportDebugDraw.ShowNavMesh ||
                                  m_ViewportDebugDraw.ShowWindFieldGrid ||
                                  m_ViewportDebugDraw.IsNavChannelEnabled("DDGICascades") ||
                                  m_ViewportDebugDraw.IsNavChannelEnabled("DDGIProbeStates");
    renderSettings.DebugDraw = m_ViewportDebugDraw;
    m_LastRenderSettings = renderSettings;
    m_LastMainViewFallbacks.clear();
    m_SceneHierarchyPanel.SetActiveRenderSettings(renderSettings);
    m_AssetPreviewPanel.SetSceneRenderSettings(renderSettings);
    PropagateRenderSettingsToWorkspaceTabs(renderSettings);

    if (!materialWorkspaceActive || m_SceneState == SceneState::Play) {
    Kite::PerspectiveCamera pilotOverrideCamera;
    bool usingPilotOverride = false;
    if (m_SceneState == SceneState::Edit && IsPilotingCamera() && m_Scene &&
        m_Scene->GetRegistry().valid(m_PilotedCameraEntity) &&
        m_Scene->GetRegistry().all_of<Kite::TransformComponent>(m_PilotedCameraEntity)) {
        const auto& camCtrl = m_CameraController->GetCamera();
        if (m_Scene->GetRegistry().all_of<Kite::CameraComponent>(m_PilotedCameraEntity)) {
            const auto& pilotComp = m_Scene->GetRegistry().get<Kite::CameraComponent>(m_PilotedCameraEntity);
            pilotComp.ApplyToCamera(pilotOverrideCamera, viewportAspect);
        } else {
            pilotOverrideCamera = camCtrl;
        }
        pilotOverrideCamera.SetPosition(camCtrl.GetPosition());
        pilotOverrideCamera.SetOrientation(camCtrl.GetOrientation());
        usingPilotOverride = true;
    }

    Kite::ViewDispatchParams dispatch;
    dispatch.Width = m_ViewportWidth;
    dispatch.Height = m_ViewportHeight;
    dispatch.BaseSettings = renderSettings;
    dispatch.Physics = m_PhysicsScene.get();
    dispatch.IsGameplayView = (m_SceneState == SceneState::Play);
    dispatch.TransformsCurrent = true;
    dispatch.DeltaTime = ts.GetSeconds();
    dispatch.ProfilerFrameIndex = Kite::Application::Get().GetProfilerFrameIndex();
    dispatch.MainCameraOverride = usingPilotOverride
        ? &pilotOverrideCamera
        : (usingEditorCamera ? &m_CameraController->GetCamera() : nullptr);
    dispatch.ForceMainCameraCut = m_PendingViewCameraCut || (usingEditorCamera != m_LastViewUsedOverride);
    if (m_Scene && dispatch.MainCameraOverride) {
        Kite::AnimationPresentationCameraHint camHint;
        camHint.Position = dispatch.MainCameraOverride->GetPosition();
        camHint.Forward = glm::normalize(dispatch.MainCameraOverride->GetOrientation() * glm::vec3(0.0f, 0.0f, -1.0f));
        camHint.VerticalFovDegrees = dispatch.MainCameraOverride->GetFOV();
        camHint.Valid = true;
        m_Scene->SetAnimationPresentationCameraHint(camHint);
    }

    std::vector<Kite::RenderDebugLine> extraDebugLines;
    if (m_SceneState != SceneState::Play && m_Scene) {
        if (m_PluginSession) {
            std::vector<Kite::PluginViewportOverlayLine> toolOverlayLines;
            m_PluginSession->RuntimeServices().ExtractViewportToolOverlayLines(m_Scene->GetInstanceId(), toolOverlayLines);
            for (const auto& l : toolOverlayLines) {
                extraDebugLines.push_back(Kite::RenderDebugLine{
                    nullptr,
                    glm::vec3(l.From[0], l.From[1], l.From[2]),
                    glm::vec3(l.To[0], l.To[1], l.To[2]),
                    glm::vec4(l.Color[0], l.Color[1], l.Color[2], l.Color[3]),
                    l.DepthTest
                });
            }
        }
        AppendCameraAndRigGizmos(extraDebugLines, viewportAspect);
        AppendPhysicsColliderGizmos(extraDebugLines);
        AppendDirectionalLightGizmos(extraDebugLines);
        AppendDecalGizmos(extraDebugLines);
        if (auto selected = m_SceneHierarchyPanel.GetSelectedEntity();
            selected && m_Scene->GetRegistry().valid((entt::entity)selected) &&
            selected.HasComponent<Kite::ReflectionProbeComponent>()) {
            const auto& rpc = selected.GetComponent<Kite::ReflectionProbeComponent>();
            const glm::mat4 worldMat = m_Scene->GetWorldTransform((entt::entity)selected);
            auto safeAxis = [](const glm::vec3& col, const glm::vec3& fb) {
                const float len = glm::length(col);
                return (std::isfinite(len) && len > 1e-5f) ? (col / len) : fb;
            };
            const glm::vec3 ax = safeAxis(glm::vec3(worldMat[0]), {1, 0, 0});
            const glm::vec3 ay = safeAxis(glm::vec3(worldMat[1]), {0, 1, 0});
            const glm::vec3 az = safeAxis(glm::vec3(worldMat[2]), {0, 0, 1});
            const glm::vec3 center = glm::vec3(worldMat[3]) + ax * rpc.BoxOffset.x + ay * rpc.BoxOffset.y + az * rpc.BoxOffset.z;
            const glm::vec4 coreCol = rpc.Enabled ? glm::vec4(0.22f, 0.90f, 1.0f, 1.0f) : glm::vec4(0.55f, 0.55f, 0.58f, 0.8f);
            const glm::vec4 blendCol(0.95f, 0.72f, 0.25f, 0.75f);
            const glm::vec4 crossCol(1.0f, 0.95f, 0.4f, 1.0f);
            auto emitLine = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec4& c) {
                extraDebugLines.push_back(Kite::RenderDebugLine{nullptr, a, b, c});
            };
            emitLine(center - ax * 0.25f, center + ax * 0.25f, crossCol);
            emitLine(center - ay * 0.25f, center + ay * 0.25f, crossCol);
            emitLine(center - az * 0.25f, center + az * 0.25f, crossCol);
            auto emitBox = [&](const glm::vec3& half, const glm::vec4& col) {
                glm::vec3 c[8];
                for (int i = 0; i < 8; ++i) {
                    const float sx = (i & 1) ? 1.0f : -1.0f;
                    const float sy = (i & 2) ? 1.0f : -1.0f;
                    const float sz = (i & 4) ? 1.0f : -1.0f;
                    c[i] = center + ax * (sx * half.x) + ay * (sy * half.y) + az * (sz * half.z);
                }
                static constexpr int kEdges[12][2] = {
                    {0,1},{2,3},{4,5},{6,7},
                    {0,2},{1,3},{4,6},{5,7},
                    {0,4},{1,5},{2,6},{3,7}
                };
                for (const auto& e : kEdges) emitLine(c[e[0]], c[e[1]], col);
            };
            auto emitSphere = [&](float rad, const glm::vec4& col) {
                constexpr int kSegs = 24;
                for (int s = 0; s < kSegs; ++s) {
                    const float a0 = (6.283185307f * s) / kSegs;
                    const float a1 = (6.283185307f * (s + 1)) / kSegs;
                    const float c0 = std::cos(a0) * rad, s0 = std::sin(a0) * rad;
                    const float c1 = std::cos(a1) * rad, s1 = std::sin(a1) * rad;
                    emitLine(center + ax * c0 + ay * s0, center + ax * c1 + ay * s1, col);
                    emitLine(center + ax * c0 + az * s0, center + ax * c1 + az * s1, col);
                    emitLine(center + ay * c0 + az * s0, center + ay * c1 + az * s1, col);
                }
            };
            if (rpc.Shape == Kite::ProbeShape::Sphere) {
                const float r = std::max(std::abs(rpc.Radius), 0.05f);
                emitSphere(r, coreCol);
                if (rpc.BlendDistance > 0.01f) emitSphere(r + rpc.BlendDistance, blendCol);
            } else {
                const glm::vec3 half = glm::max(glm::abs(rpc.BoxExtents) * 0.5f, glm::vec3(0.05f));
                emitBox(half, coreCol);
                if (rpc.BlendDistance > 0.01f) emitBox(half + glm::vec3(rpc.BlendDistance), blendCol);
            }
        }
    }
    if (!extraDebugLines.empty()) {
        dispatch.MainExtraDebugLines = &extraDebugLines;
    }
    if (m_RHIViewport && m_RHIViewport->IsValid()) {
        const bool wantsSSS = m_Scene &&
            Kite::SceneRequiresSubsurfacePass(*m_Scene, renderSettings, renderSettings.MSAASamples);
        if (!m_RHIViewport->SetRenderOptions(renderSettings, authoredFog ? &*authoredFog : nullptr,
                                             authoredDDGI ? &*authoredDDGI : nullptr, wantsSSS)) {
            ++m_FailedViewCount;
            KITE_ERROR("Editor view failed: viewport target configuration failed");
            return;
        }
        dispatch.MainColorTarget = m_RHIViewport->GetColorTexture();
        dispatch.MainDepthTarget = m_RHIViewport->GetDepthTexture();
        dispatch.MainViewTargets = m_RHIViewport->GetTargets();
    } else {
        ++m_FailedViewCount;
        KITE_ERROR("Editor view failed: RHI viewport target unavailable");
        return;
    }

    if (auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext())) {
        Kite::RenderWorkerFrame frame;
        frame.AllowOwnerManagedTargets = true;
        rc->AcquireRecycledWorld(frame.World);

        auto& director = m_Scene->GetCameraDirector();
        Kite::ViewRequest mainReq;
        mainReq.Kind = Kite::RenderViewKind::Main;
        mainReq.Width = dispatch.Width;
        mainReq.Height = dispatch.Height;
        mainReq.Camera = dispatch.MainCameraOverride ? *dispatch.MainCameraOverride : director.GetBlendedCamera();
        mainReq.Settings = dispatch.BaseSettings;
        if (!dispatch.MainCameraOverride && director.HasMainPostProcessOverride()) {
            director.GetMainPostProcessOverrides().ApplyTo(mainReq.Settings);
        }
        mainReq.ViewportRect = dispatch.MainCameraOverride ? glm::vec4(0.0f, 0.0f, 1.0f, 1.0f) : director.GetMainViewportRect();
        mainReq.ClearMode = dispatch.MainCameraOverride ? Kite::ViewClearMode::ClearColorAndDepth : director.GetMainClearMode();
        mainReq.CullingMask = dispatch.MainCameraOverride ? 0xFFFFFFFFu : director.GetMainCullingMask();
        mainReq.IsGameplayView = dispatch.IsGameplayView;
        mainReq.ViewInstanceKey = 0;
        mainReq.ViewTargets = dispatch.MainViewTargets;
        mainReq.ColorTarget = dispatch.MainColorTarget;
        mainReq.DepthTarget = dispatch.MainDepthTarget;
        mainReq.PhysicsScene = nullptr;

        if (m_PhysicsScene && (mainReq.Settings.ShowPhysicsDebug || mainReq.Settings.DebugDraw.ShowPhysicsDebug)) {
            std::vector<Kite::PhysicsDebugLineSegment> physLines;
            m_PhysicsScene->CollectDebugLines(physLines, mainReq.Camera.GetPosition(), mainReq.Settings.PhysicsDrawSettings);
            extraDebugLines.reserve(extraDebugLines.size() + physLines.size());
            for (const auto& line : physLines) {
                extraDebugLines.push_back(Kite::RenderDebugLine{nullptr, line.From, line.To, line.Color});
            }
        }
        if (m_PhysicsScene) {
            m_PhysicsScene->TickDebugDraws(ts.GetSeconds());
        }
        if (!extraDebugLines.empty()) {
            mainReq.ExtraDebugLines = std::move(extraDebugLines);
        }
        mainReq.Name = "MainView";
        const bool directorCut = director.ConsumeCameraCut();
        mainReq.CameraCut = dispatch.ForceMainCameraCut || (!dispatch.MainCameraOverride && directorCut);
        mainReq.TransformsCurrent = dispatch.TransformsCurrent;
        mainReq.DeltaTime = dispatch.DeltaTime;
        mainReq.ProfilerFrameIndex = dispatch.ProfilerFrameIndex;

        const auto& targetTextureViews = director.GetTargetTextureViews();
        if (m_Scene->IsRuntimeSimulationActive() || !targetTextureViews.empty()) {
            for (const auto& rtView : targetTextureViews) {
                Kite::RenderWorkerAuxView aux;
                aux.TargetTextureId = rtView.TargetTextureId;
                aux.Request.Kind = Kite::RenderViewKind::SecondaryCamera;
                aux.Request.Width = rtView.TargetTextureWidth;
                aux.Request.Height = rtView.TargetTextureHeight;
                aux.Request.Camera = rtView.Camera;
                aux.Request.Settings = dispatch.BaseSettings;
                aux.Request.Settings.ShowPhysicsDebug = false;
                aux.Request.Settings.DebugDraw = Kite::ViewportDebugDrawSettings::Disabled();
                if (rtView.OverridePostProcess) {
                    rtView.PostProcess.ApplyTo(aux.Request.Settings);
                }
                aux.Request.ViewportRect = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
                aux.Request.ClearMode = rtView.ClearMode;
                aux.Request.CullingMask = rtView.CullingMask;
                aux.Request.IsGameplayView = dispatch.IsGameplayView;
                aux.Request.ViewInstanceKey = static_cast<uint64_t>(rtView.CameraUUID) ^ 0x525443414D000000ull;
                aux.Request.SkipTargetTextureId = rtView.TargetTextureId;
                aux.Request.PhysicsScene = nullptr;
                aux.Request.Name = "RenderTarget:" + rtView.TargetTextureId;
                aux.Request.CameraCut = dispatch.ForceMainCameraCut;
                aux.Request.TransformsCurrent = dispatch.TransformsCurrent;
                aux.Request.DeltaTime = dispatch.DeltaTime;
                frame.PreMainViews.push_back(std::move(aux));
            }
        }

        if (!dispatch.MainCameraOverride) {
            for (const auto& ov : director.GetViewportOverlayViews()) {
                Kite::RenderWorkerAuxView aux;
                aux.Request.Kind = Kite::RenderViewKind::SecondaryCamera;
                aux.Request.Width = dispatch.Width;
                aux.Request.Height = dispatch.Height;
                aux.Request.Camera = ov.Camera;
                aux.Request.Settings = dispatch.BaseSettings;
                aux.Request.Settings.ShowPhysicsDebug = false;
                aux.Request.Settings.DebugDraw = Kite::ViewportDebugDrawSettings::Disabled();
                if (ov.OverridePostProcess) {
                    ov.PostProcess.ApplyTo(aux.Request.Settings);
                }
                aux.Request.ViewportRect = ov.ViewportRect;
                aux.Request.ClearMode = ov.ClearMode;
                aux.Request.CullingMask = ov.CullingMask;
                aux.Request.IsGameplayView = dispatch.IsGameplayView;
                aux.Request.ViewInstanceKey = static_cast<uint64_t>(ov.CameraUUID) ^ 0x4F564C5900000000ull;
                aux.Request.ViewTargets = nullptr;
                aux.Request.ColorTarget = dispatch.MainColorTarget;
                aux.Request.DepthTarget = dispatch.MainDepthTarget;
                aux.Request.PhysicsScene = nullptr;
                aux.Request.Name = "OverlayCamera";
                aux.Request.CameraCut = dispatch.ForceMainCameraCut;
                aux.Request.TransformsCurrent = dispatch.TransformsCurrent;
                aux.Request.DeltaTime = dispatch.DeltaTime;
                frame.PostMainViews.push_back(std::move(aux));
            }
        }

        if (auto pipAux = BuildSelectedCameraPiPAuxView(
                renderSettings, authoredFog ? &*authoredFog : nullptr,
                authoredDDGI ? &*authoredDDGI : nullptr, ts.GetSeconds())) {
            frame.PostMainViews.push_back(std::move(*pipAux));
            m_CameraPiPRenderedThisFrame = true;
        }

        Kite::SceneExtractionOptions extOpts;
        extOpts.CameraOverride = &mainReq.Camera;
        extOpts.Settings = &mainReq.Settings;
        extOpts.SharedCameraSnapshot = !frame.PreMainViews.empty() || !frame.PostMainViews.empty();
        if (const auto selected = m_SceneHierarchyPanel.GetSelectedEntity())
            extOpts.EditorSelection = static_cast<uint32_t>(selected);
        extOpts.UpdateTransforms = !mainReq.TransformsCurrent;
        extOpts.FallbackAspectRatio = viewportAspect;
        extOpts.CullingMask = mainReq.CullingMask;
        extOpts.IsGameplayViewOverride = mainReq.IsGameplayView ? std::optional<bool>(true) : std::nullopt;
        extOpts.SkipTargetTextureId = mainReq.SkipTargetTextureId;
        extOpts.DebugDraw = mainReq.Settings.DebugDraw;
        if (mainReq.Settings.ShowPhysicsDebug) {
            extOpts.DebugDraw.Enabled = true;
            extOpts.DebugDraw.ShowPhysicsDebug = true;
        }
        extOpts.ResolveResources = false;
        Kite::ExtractRenderWorldInto(*m_Scene, frame.World, extOpts);

        frame.Request = std::move(mainReq);
        if (m_Scene && (m_SceneState == SceneState::Play || m_SceneState == SceneState::Pause)) {
            const int32_t measuredFps = static_cast<int32_t>(std::round(1.0f / std::max(ts.GetSeconds(), 1e-4f)));
            m_Scene->GetUIDataContext().Set("Engine.FPS", measuredFps);
        }

        const glm::vec2 targetSize(static_cast<float>(m_RHIViewport->GetWidth()), static_cast<float>(m_RHIViewport->GetHeight()));
        auto canvasPacket = BuildSceneCanvasPacket(targetSize);
        rc->StageFrame(std::move(frame), std::move(canvasPacket), m_RHIViewport->GetTargets());
        m_LastViewUsedOverride = usingEditorCamera;
        m_PendingViewCameraCut = false;
    } else {
        const auto result = Kite::SceneViewDispatcher::SubmitViews(*m_Scene, dispatch);
        if (m_PhysicsScene) {
            m_PhysicsScene->TickDebugDraws(ts.GetSeconds());
        }
        m_LastMainViewFallbacks = result.Fallbacks;
        if (!result.Success) {
            ++m_FailedViewCount;
            KITE_ERROR("Editor view failed: {0}", result.ErrorMessage);
        } else {
            ++m_SuccessfulViewCount;
            m_LastViewUsedOverride = usingEditorCamera;
            m_PendingViewCameraCut = false;

            if (m_Scene && (m_SceneState == SceneState::Play || m_SceneState == SceneState::Pause)) {
                const int32_t measuredFps = static_cast<int32_t>(std::round(1.0f / std::max(ts.GetSeconds(), 1e-4f)));
                m_Scene->GetUIDataContext().Set("Engine.FPS", measuredFps);
            }

            if (m_RHIViewport && m_RHIViewport->IsValid()) {
                const glm::vec2 targetSize(static_cast<float>(m_RHIViewport->GetWidth()), static_cast<float>(m_RHIViewport->GetHeight()));
                RenderSceneCanvasUI(targetSize, m_RHIViewport->GetColorTexture());
            }

            RenderSelectedCameraPiP(renderSettings, authoredFog ? &*authoredFog : nullptr,
                                    authoredDDGI ? &*authoredDDGI : nullptr, ts.GetSeconds());
        }
    }
    } // !materialWorkspaceActive || SceneState::Play

}

std::shared_ptr<const Kite::CanvasRenderPacket> EditorLayer::BuildSceneCanvasPacket(const glm::vec2& targetSize) {
    if (!m_Scene || targetSize.x <= 0.0f || targetSize.y <= 0.0f) return nullptr;

    bool isCanvasEntitySelected = false;
    auto selEnt = m_SceneHierarchyPanel.GetSelectedEntity();
    if (selEnt && selEnt.HasComponent<Kite::UICanvasComponent>()) {
        isCanvasEntitySelected = true;
    }

    const bool is2D = m_CameraController ? m_CameraController->Is2DMode() : false;
    const bool shouldRenderCanvasUI =
        (m_SceneState == SceneState::Play || m_SceneState == SceneState::Pause) ||
        (m_SceneState == SceneState::Edit && (m_ShowUIOverlay || isCanvasEntitySelected || is2D));
    if (!shouldRenderCanvasUI) return nullptr;

    const bool isRuntime = (m_SceneState == SceneState::Play || m_SceneState == SceneState::Pause);
    if (!Kite::SceneUISystem::EvaluateAndRender(*m_Scene, m_EditorCanvas, targetSize, 1.0f, isRuntime, !WorkFrozen() && !isRuntime)) {
        return nullptr;
    }
    return m_EditorCanvas.BuildPacket(false, glm::vec4(0.0f));
}

void EditorLayer::RenderSceneCanvasUI(const glm::vec2& targetSize, Kite::RHI::RHITexture* rhiTarget) {
    if (!rhiTarget) return;
    auto packet = BuildSceneCanvasPacket(targetSize);
    if (!packet || packet->Batches.empty()) return;
    Kite::CanvasRenderer renderer;
    const auto sub = renderer.Submit(*packet, rhiTarget);
    if (!sub.Success) {
        KITE_ERROR("Editor GPU Canvas2D submission failed");
    }
}

bool EditorLayer::IsViewportFogEnabled() const {
    if (m_ViewportFogOverride.has_value()) return *m_ViewportFogOverride;
    return m_EnableSceneFog && m_Scene && Kite::ExtractVolumetricFog(*m_Scene).has_value();
}

bool EditorLayer::IsViewportDDGIEnabled() const {
    if (m_ViewportDDGIOverride.has_value()) return *m_ViewportDDGIOverride;
    return m_EnableSceneDDGI && m_Scene && Kite::ExtractDDGIProbeGrid(*m_Scene).has_value();
}


void EditorLayer::RenderViewportHeaderBar() {
    const float availW = ImGui::GetContentRegionAvail().x;
    if (availW < 140.0f) {
        m_ViewportHudLeftRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        m_ViewportHudRightRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        m_ViewportHudPilotRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const bool is2DMode = m_CameraController ? m_CameraController->Is2DMode() : false;
    const float padX = 8.0f;
    const float padY = 4.0f;
    const float btnH = 22.0f;
    const float pillH = btnH + 4.0f;
    const float prevLeftW = (m_ViewportHudLeftRect.z > m_ViewportHudLeftRect.x)
        ? (m_ViewportHudLeftRect.z - m_ViewportHudLeftRect.x)
        : 240.0f;
    const bool wrapped = (availW - 2.0f * padX - m_ViewportHudRightWidth) < (prevLeftW + 10.0f);
    const float headerBarH = wrapped ? (padY * 2.0f + pillH * 2.0f + 4.0f) : (padY * 2.0f + pillH);

    bool openDebugPopup = false;
    bool openNanitePopup = false;
    bool openFXPopup = false;
    const bool debugOpen = ImGui::IsPopupOpen("ViewportDebugOverlayPopup");
    const bool naniteOpen = ImGui::IsPopupOpen("NaniteVisualizePopup");
    const bool fxOpen = ImGui::IsPopupOpen("RenderFXPopup");

    ImGui::PushStyleColor(ImGuiCol_ChildBg, Kite::EditorTheme::BgElevated);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const ImVec2 barStart = ImGui::GetCursorScreenPos();
    if (ImGui::BeginChild("##ViewportHeaderBar", ImVec2(availW, headerBarH), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();

        auto SegmentedTextBtn = [&](const char* id, const Kite::EditorIconId* optIcon, const char* label,
                                    bool active, const char* tooltip, float width, bool hasChevron = false) -> bool {
            const ImVec2 pMin = ImGui::GetCursorScreenPos();
            const ImVec2 pMax(pMin.x + width, pMin.y + btnH);
            const bool clicked = ImGui::InvisibleButton(id, ImVec2(width, btnH));
            const bool hovered = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive();

            if (active || hovered || held) {
                const ImVec4 bg = active
                    ? (held ? Kite::EditorTheme::WithAlpha(Kite::EditorTheme::AccentPrimary, 0.34f)
                            : (hovered ? Kite::EditorTheme::WithAlpha(Kite::EditorTheme::AccentPrimary, 0.28f)
                                       : Kite::EditorTheme::AccentPrimarySoft))
                    : (held ? Kite::EditorTheme::BgActive : Kite::EditorTheme::BgHover);
                const ImVec4 border = active
                    ? Kite::EditorTheme::WithAlpha(Kite::EditorTheme::AccentPrimary, 0.65f)
                    : Kite::EditorTheme::BorderStrong;
                Kite::EditorWidgets::DrawElevatedSurface(dl, pMin, pMax, bg, 3.5f, false, true, &border);
            }

            const float midY = (pMin.y + pMax.y) * 0.5f;
            const float iconSize = 13.0f;
            const ImVec2 textSz = (label && *label) ? ImGui::CalcTextSize(label) : ImVec2(0.0f, 0.0f);
            const float chevW = hasChevron ? (ImGui::CalcTextSize(KITE_ICON_CHEVRON_DOWN).x + 2.0f) : 0.0f;
            const float contentW = (optIcon ? (iconSize + (label && *label ? 4.0f : 0.0f)) : 0.0f) + textSz.x + chevW;
            float curX = pMin.x + (std::max)(5.0f, (width - contentW) * 0.5f);

            const ImVec4 fgCol = active
                ? Kite::EditorTheme::AccentPrimaryHover
                : (hovered ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::TextSecondary);
            if (optIcon) {
                const ImVec4 iconTint = active
                    ? Kite::EditorTheme::AccentPrimaryHover
                    : (hovered ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::IconNeutral);
                Kite::EditorIconAtlas::Get().Draw(dl, ImVec2(curX, midY - iconSize * 0.5f), iconSize,
                                                  *optIcon, Kite::EditorTheme::ToU32(iconTint));
                curX += iconSize + 4.0f;
            }
            if (label && *label) {
                dl->AddText(ImVec2(curX, midY - textSz.y * 0.5f), Kite::EditorTheme::ToU32(fgCol), label);
                curX += textSz.x + 2.0f;
            }
            if (hasChevron) {
                const ImVec2 chevSz = ImGui::CalcTextSize(KITE_ICON_CHEVRON_DOWN);
                dl->AddText(ImVec2(pMax.x - chevSz.x - 4.0f, midY - chevSz.y * 0.5f),
                            Kite::EditorTheme::ToU32(Kite::EditorTheme::TextMuted), KITE_ICON_CHEVRON_DOWN);
            }
            if (tooltip && *tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", tooltip);
            }
            return clicked;
        };

        // --- Left Header Cluster: Segmented Gizmo Tools + Coordinate Space & Snap Pill ---
        ImGui::SetCursorScreenPos(ImVec2(barStart.x + padX, barStart.y + padY));
        ImGui::BeginGroup();
        {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(1.0f, 0.0f));
            ImDrawListSplitter gizmoSplitter;
            Kite::EditorWidgets::BeginSegmentedGroup(gizmoSplitter, ImVec2(2.0f, 2.0f));
            {
                if (Kite::EditorWidgets::SegmentedIconButton("##HudToolSelect", Kite::EditorIconId::Select,
                        m_GizmoType == -1 && !is2DMode, "Select Tool (Q)", ImVec2(24.0f, btnH))) {
                    m_GizmoType = -1;
                }
                ImGui::SameLine();
                if (Kite::EditorWidgets::SegmentedIconButton("##HudToolMove", Kite::EditorIconId::Move,
                        m_GizmoType == ImGuizmo::OPERATION::TRANSLATE, "Move Tool (W)", ImVec2(24.0f, btnH))) {
                    m_GizmoType = ImGuizmo::OPERATION::TRANSLATE;
                }
                ImGui::SameLine();
                if (Kite::EditorWidgets::SegmentedIconButton("##HudToolRotate", Kite::EditorIconId::Rotate,
                        m_GizmoType == ImGuizmo::OPERATION::ROTATE, "Rotate Tool (E)", ImVec2(24.0f, btnH))) {
                    m_GizmoType = ImGuizmo::OPERATION::ROTATE;
                }
                ImGui::SameLine();
                if (Kite::EditorWidgets::SegmentedIconButton("##HudToolScale", Kite::EditorIconId::Scale,
                        m_GizmoType == ImGuizmo::OPERATION::SCALE, "Scale Tool (R)", ImVec2(24.0f, btnH))) {
                    m_GizmoType = ImGuizmo::OPERATION::SCALE;
                }
                ImGui::SameLine();
                if (Kite::EditorWidgets::SegmentedIconButton("##HudToolRect", Kite::EditorIconId::RectTool,
                        is2DMode, "Rect Tool / 2D UI Edit Mode (T)", ImVec2(24.0f, btnH))) {
                    Set2DViewMode(!is2DMode);
                }
            }
            Kite::EditorWidgets::EndSegmentedGroup(gizmoSplitter, ImVec2(2.0f, 2.0f), 5.0f);

            ImGui::SameLine(0.0f, 6.0f);
            ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, barStart.y + padY));
            ImDrawListSplitter spaceSplitter;
            Kite::EditorWidgets::BeginSegmentedGroup(spaceSplitter, ImVec2(2.0f, 2.0f));
            {
                const Kite::EditorIconId spaceIcon = m_GizmoModeLocal ? Kite::EditorIconId::Space : Kite::EditorIconId::Globe;
                if (SegmentedTextBtn("##HudGizmoSpace", &spaceIcon, m_GizmoModeLocal ? "Local" : "World",
                        m_GizmoModeLocal, "Toggle Gizmo Coordinate Space: World vs Local", 62.0f)) {
                    m_GizmoModeLocal = !m_GizmoModeLocal;
                }
                ImGui::SameLine();
                const Kite::EditorIconId snapIcon = Kite::EditorIconId::Snap;
                if (SegmentedTextBtn("##HudSnapToggle", &snapIcon, "Snap",
                        m_SnapEnabled, "Toggle Transform Grid Snapping", 54.0f)) {
                    m_SnapEnabled = !m_SnapEnabled;
                }
            }
            Kite::EditorWidgets::EndSegmentedGroup(spaceSplitter, ImVec2(2.0f, 2.0f), 5.0f);

            if (m_SnapEnabled) {
                ImGui::SameLine(0.0f, 5.0f);
                ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, barStart.y + padY + 2.0f));
                ImGui::SetNextItemWidth(52.0f);
                if (m_GizmoType == ImGuizmo::OPERATION::ROTATE) {
                    ImGui::DragFloat("##HudSnapRot", &m_SnapRotation, 1.0f, 1.0f, 90.0f, "%.0f deg");
                } else if (m_GizmoType == ImGuizmo::OPERATION::SCALE) {
                    ImGui::DragFloat("##HudSnapScale", &m_SnapScale, 0.05f, 0.05f, 5.0f, "%.2f");
                } else {
                    ImGui::DragFloat("##HudSnapTrans", &m_SnapTranslation, 0.05f, 0.05f, 5.0f, "%.2fm");
                }
            }
            ImGui::PopStyleVar();
        }
        ImGui::EndGroup();
        const ImVec2 lMin = ImGui::GetItemRectMin();
        const ImVec2 lMax = ImGui::GetItemRectMax();
        m_ViewportHudLeftRect = ImVec4(lMin.x, lMin.y, lMax.x, lMax.y);

        // --- Right Header Cluster: Segmented Modes, Debug/Nanite, Camera & Render FX ---
        const float desiredRightX = barStart.x + availW - padX - m_ViewportHudRightWidth;
        const bool actualWrapped = (desiredRightX < lMax.x + 10.0f);
        const float rightPosX = actualWrapped
            ? std::max(barStart.x + padX, barStart.x + availW - padX - m_ViewportHudRightWidth)
            : desiredRightX;
        const float rightPosY = actualWrapped ? (lMax.y + 4.0f) : (barStart.y + padY);

        ImGui::SetCursorScreenPos(ImVec2(rightPosX, rightPosY));
        ImGui::BeginGroup();
        {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(1.0f, 0.0f));
            ImDrawListSplitter modeSplitter;
            Kite::EditorWidgets::BeginSegmentedGroup(modeSplitter, ImVec2(2.0f, 2.0f));
            {
                if (SegmentedTextBtn("##Hud2DMode", nullptr, "2D", is2DMode, "Toggle Viewport 2D UI Edit Mode", 28.0f)) {
                    Set2DViewMode(!is2DMode);
                }
                ImGui::SameLine();
                const Kite::EditorIconId uiIcon = Kite::EditorIconId::UICanvas;
                if (SegmentedTextBtn("##HudUIOverlay", &uiIcon, "UI", m_ShowUIOverlay, "Toggle UI Canvas Live Overlay Preview", 38.0f)) {
                    m_ShowUIOverlay = !m_ShowUIOverlay;
                }
                ImGui::SameLine();
                const bool anyDebugOverlayActive = m_ShowPhysicsDebug ||
                                                   m_ViewportDebugDraw.ShowEntityBounds ||
                                                   m_ViewportDebugDraw.ShowLightVolumes ||
                                                   m_ViewportDebugDraw.ShowReflectionProbes ||
                                                   m_ViewportDebugDraw.ShowNavMesh ||
                                                   m_ViewportDebugDraw.ShowWindFieldGrid;
                const Kite::EditorIconId gridIcon = Kite::EditorIconId::Grid;
                if (SegmentedTextBtn("##HudDebugOverlayBtn", &gridIcon, "Debug",
                        anyDebugOverlayActive || debugOpen || m_PinDebugOverlayPopup,
                        "Configure Viewport Debug Overlays & Physics Wireframe [F1]", 74.0f, true) ||
                    (m_PinDebugOverlayPopup && !debugOpen)) {
                    openDebugPopup = true;
                }
                ImGui::SameLine();
                const bool naniteActive = (m_NaniteVisualizeMode != Kite::NaniteVisualizeMode::None) || m_FreezeNaniteLODCut;
                if (SegmentedTextBtn("##HudNaniteVisBtn", nullptr, "Nanite",
                        naniteActive || naniteOpen,
                        "Select Nanite Virtual Geometry Diagnostic Visualization Mode", 62.0f, true)) {
                    openNanitePopup = true;
                }
            }
            Kite::EditorWidgets::EndSegmentedGroup(modeSplitter, ImVec2(2.0f, 2.0f), 5.0f);

            ImGui::SameLine(0.0f, 6.0f);
            ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, rightPosY));
            const bool gameCamActive = (m_SceneState == SceneState::Play && !m_UseEditorCameraInPlay);
            ImDrawListSplitter camSplitter;
            Kite::EditorWidgets::BeginSegmentedGroup(camSplitter, ImVec2(2.0f, 2.0f));
            {
                const Kite::EditorIconId camIcon = Kite::EditorIconId::Camera;
                if (SegmentedTextBtn("##HudCamSwitch", &camIcon, gameCamActive ? "Game" : "Fly",
                        gameCamActive, "Switch between Free-Fly and Gameplay Camera [C / F2]", 58.0f)) {
                    m_UseEditorCameraInPlay = !m_UseEditorCameraInPlay;
                    if (m_UseEditorCameraInPlay) {
                        SnapEditorCameraToGameplayView();
                    }
                }
                ImGui::SameLine();
                const Kite::EditorIconId fxIcon = Kite::EditorIconId::Sparkles;
                if (SegmentedTextBtn("##HudRenderFXBtn", &fxIcon, "Render FX",
                        fxOpen || m_PinRenderFXPopup,
                        "Configure Viewport Post-Processing & Lighting FX", 96.0f, true) ||
                    (m_PinRenderFXPopup && !fxOpen)) {
                    openFXPopup = true;
                }
            }
            Kite::EditorWidgets::EndSegmentedGroup(camSplitter, ImVec2(2.0f, 2.0f), 5.0f);

            if (!is2DMode && !gameCamActive && m_CameraController) {
                ImGui::SameLine(0.0f, 5.0f);
                ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, rightPosY + 2.0f));
                float camSpeed = m_CameraController->GetMoveSpeed();
                ImGui::SetNextItemWidth(62.0f);
                if (ImGui::DragFloat("##HudFlySpeed", &camSpeed, 0.25f, 0.5f, 100.0f, "%.1f m/s")) {
                    m_CameraController->SetMoveSpeed(camSpeed);
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip("Viewport Camera Fly Speed (RMB + Scroll Wheel)");
                }
            }
            ImGui::PopStyleVar();
        }
        ImGui::EndGroup();
        const ImVec2 rMin = ImGui::GetItemRectMin();
        const ImVec2 rMax = ImGui::GetItemRectMax();
        m_ViewportHudRightRect = ImVec4(rMin.x, rMin.y, rMax.x, rMax.y);
        m_ViewportHudRightWidth = std::max(180.0f, rMax.x - rMin.x);

        // Center Pilot indicator & Eject button when piloting a Scene Camera
        m_ViewportHudPilotRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        if (!actualWrapped && m_SceneState == SceneState::Edit && IsPilotingCamera() && m_Scene &&
            m_Scene->GetRegistry().valid(m_PilotedCameraEntity)) {
            Kite::Entity piloted{ m_PilotedCameraEntity, m_Scene.get() };
            const std::string banner = std::string("Piloting: ") + piloted.GetName();
            const float textW = ImGui::CalcTextSize(banner.c_str()).x;
            const float pillW = textW + 84.0f;
            const float pillX = std::max(lMax.x + 8.0f, std::min(rMin.x - pillW - 8.0f, barStart.x + (availW - pillW) * 0.5f));
            if (pillX + pillW < rMin.x - 4.0f) {
                ImGui::SetCursorScreenPos(ImVec2(pillX, barStart.y + padY + 2.0f));
                ImGui::BeginGroup();
                {
                    const ImVec2 icoPos = ImGui::GetCursorScreenPos();
                    Kite::EditorIconAtlas::Get().Draw(dl, ImVec2(icoPos.x, icoPos.y + 3.0f), 14.0f,
                        Kite::EditorIconId::Camera, Kite::EditorTheme::ToU32(Kite::EditorTheme::AccentPrimaryHover));
                    ImGui::Dummy(ImVec2(18.0f, btnH));
                    ImGui::SameLine(0.0f, 2.0f);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextColored(Kite::EditorTheme::AccentPrimaryHover, "%s", banner.c_str());
                    ImGui::SameLine(0.0f, 6.0f);
                    if (Kite::EditorWidgets::HudIconButton("##HudPilotEject", "Eject", true,
                            "Stop piloting this camera and keep current pose", {}, ImVec2(48.0f, btnH))) {
                        StopPilotingCamera();
                    }
                }
                ImGui::EndGroup();
                const ImVec2 pMin = ImGui::GetItemRectMin();
                const ImVec2 pMax = ImGui::GetItemRectMax();
                m_ViewportHudPilotRect = ImVec4(pMin.x, pMin.y, pMax.x, pMax.y);
            }
        }

        dl->AddLine(ImVec2(barStart.x, barStart.y + headerBarH - 1.0f),
                    ImVec2(barStart.x + availW, barStart.y + headerBarH - 1.0f),
                    Kite::EditorTheme::ToU32(Kite::EditorTheme::SeparatorLine), 1.0f);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    if (openDebugPopup) ImGui::OpenPopup("ViewportDebugOverlayPopup");
    if (openNanitePopup) ImGui::OpenPopup("NaniteVisualizePopup");
    if (openFXPopup) ImGui::OpenPopup("RenderFXPopup");

    RenderFXPopup();
    RenderDebugOverlayPopup();
    RenderNaniteVisualizePopup();
}

void EditorLayer::RenderNaniteVisualizePopup() {
    if (!ImGui::BeginPopup("NaniteVisualizePopup")) {
        return;
    }
    ImGui::TextColored(Kite::EditorTheme::AccentPrimaryHover, KITE_ICON_CUBOID " Nanite Visualization");
    ImGui::Separator();
    for (uint32_t i = 0u; i < Kite::kNaniteVisualizeModeCount; ++i) {
        const auto mode = static_cast<Kite::NaniteVisualizeMode>(i);
        const bool selected = (m_NaniteVisualizeMode == mode);
        if (ImGui::RadioButton(Kite::NaniteVisualizeModeName(mode), selected)) {
            m_NaniteVisualizeMode = mode;
        }
    }
    ImGui::Separator();
    ImGui::Checkbox("Freeze Nanite LOD Cut", &m_FreezeNaniteLODCut);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Freeze Nanite cluster/LOD cut evaluation at the current camera pose so you can fly closer and inspect coarsened geometry up close.");
    }
    ImGui::Separator();
    const auto diag = Kite::RenderService::Get().GetLastFrameDiagnostics();
    const auto& nt = diag.NaniteTelemetry;
    if (!nt.Active && (m_NaniteVisualizeMode != Kite::NaniteVisualizeMode::None || m_FreezeNaniteLODCut)) {
        ImGui::TextColored(Kite::EditorTheme::PauseAmber,
                           "VisibilityBuffer inactive (needs Nanite ClusterDAG/meshlets & MSAA 1x)");
    }
    ImGui::Text("Route: %s (%s)",
                nt.Active ? "VisibilityBuffer" : "Fallback",
                nt.MeshShaderRouteActive ? "MeshShader" : "Indexed");
    ImGui::Text("SW Raster: %s | VisDraws: %u | FwdFallback: %u",
                nt.SWRasterActive ? (nt.SWUsesBufferFallback ? "Buffer64" : "R64_UINT") : "OFF",
                nt.EligibleVisDrawCount, nt.FallbackForwardDrawCount);
    ImGui::TextDisabled("PagePool: %.2f MB | VisBuffer: %.2f MB",
                        static_cast<double>(nt.PagePoolUsedBytes) / (1024.0 * 1024.0),
                        static_cast<double>(nt.VisBufferBytes) / (1024.0 * 1024.0));
    const auto& vt = diag.VSMTelemetry;
    const auto& st = diag.SkeletalNaniteTelemetry;
    ImGui::TextDisabled("VSM: %s (%s) | Hit=%.1f%% | Pages=%u/%u | Pool=%.2f MB",
                        vt.Active ? "Active" : "Off",
                        vt.EffectiveShadowRoute.c_str(),
                        vt.CacheHitRate * 100.0f,
                        vt.PhysicalPagesAllocated,
                        vt.PhysicalPoolCapacityPages,
                        static_cast<double>(vt.PhysicalPoolBytes) / (1024.0 * 1024.0));
    ImGui::TextDisabled("SkelNanite: Skins=%u | Clusters=%u | Verts=%u | Deformed=%.2f MB",
                        st.ActiveSkinCount,
                        st.DeformedClusterCount,
                        st.DeformedVertexCount,
                        static_cast<double>(st.DeformedArenaUsedBytes) / (1024.0 * 1024.0));
    ImGui::EndPopup();
}

void EditorLayer::RenderDebugOverlayPopup() {
    if (!ImGui::BeginPopup("ViewportDebugOverlayPopup")) {
        return;
    }
    ImGui::TextColored(Kite::EditorTheme::AccentPrimaryHover, KITE_ICON_BUG " Viewport Debug Overlays");
    ImGui::SameLine();
    ImGui::Checkbox("Pin##PinDebugOverlay", &m_PinDebugOverlayPopup);
    ImGui::Separator();

    ImGui::Checkbox("Depth Test (Uncheck for X-Ray)", &m_ViewportDebugDraw.DepthTestEnabled);
    ImGui::Checkbox("Entity Bounds", &m_ViewportDebugDraw.ShowEntityBounds);
    ImGui::Checkbox("Light Volumes", &m_ViewportDebugDraw.ShowLightVolumes);
    ImGui::Checkbox("Reflection Probes", &m_ViewportDebugDraw.ShowReflectionProbes);
    ImGui::Checkbox("Extension Debug Lines", &m_ViewportDebugDraw.ShowExtensionDebug);

    const bool wasShowNavMesh = m_ViewportDebugDraw.ShowNavMesh;
    if (ImGui::Checkbox("NavMesh Overlay", &m_ViewportDebugDraw.ShowNavMesh)) {
        if (!wasShowNavMesh && m_ViewportDebugDraw.ShowNavMesh) {
            const bool anyChannelOn =
                m_ViewportDebugDraw.IsNavChannelEnabled("NavMeshPolys") ||
                m_ViewportDebugDraw.IsNavChannelEnabled("NavMeshTileBorders") ||
                m_ViewportDebugDraw.IsNavChannelEnabled("NavMeshObstacles") ||
                m_ViewportDebugDraw.IsNavChannelEnabled("NavOffMeshLinks") ||
                m_ViewportDebugDraw.IsNavChannelEnabled("NavAgentPaths");
            if (!anyChannelOn) {
                m_ViewportDebugDraw.SetChannelEnabled("NavMeshPolys", true);
                m_ViewportDebugDraw.SetChannelEnabled("NavMeshObstacles", true);
                m_ViewportDebugDraw.SetChannelEnabled("NavOffMeshLinks", true);
                m_ViewportDebugDraw.SetChannelEnabled("NavAgentPaths", true);
            }
        }
    }
    if (m_ViewportDebugDraw.ShowNavMesh) {
        ImGui::Indent(10.0f);
        auto drawNavChannel = [&](const char* label, const char* key) {
            bool on = m_ViewportDebugDraw.IsNavChannelEnabled(key);
            if (ImGui::Checkbox(label, &on)) {
                m_ViewportDebugDraw.SetChannelEnabled(key, on);
            }
        };
        drawNavChannel("NavMesh Polys", "NavMeshPolys");
        drawNavChannel("Tile Borders", "NavMeshTileBorders");
        drawNavChannel("Dynamic Obstacles", "NavMeshObstacles");
        drawNavChannel("Off-Mesh Links", "NavOffMeshLinks");
        drawNavChannel("Agent Paths", "NavAgentPaths");
        ImGui::Unindent(10.0f);
    }

    if (ImGui::Checkbox("Wind Field Grid", &m_ViewportDebugDraw.ShowWindFieldGrid)) {
        m_ViewportDebugDraw.SetChannelEnabled("WindFieldGrid", m_ViewportDebugDraw.ShowWindFieldGrid);
    }

    bool showDDGICascades = m_ViewportDebugDraw.IsNavChannelEnabled("DDGICascades");
    if (ImGui::Checkbox("DDGI Cascades", &showDDGICascades)) {
        m_ViewportDebugDraw.SetChannelEnabled("DDGICascades", showDDGICascades);
    }
    bool showDDGIProbeStates = m_ViewportDebugDraw.IsNavChannelEnabled("DDGIProbeStates");
    if (ImGui::Checkbox("DDGI Probe States", &showDDGIProbeStates)) {
        m_ViewportDebugDraw.SetChannelEnabled("DDGIProbeStates", showDDGIProbeStates);
    }

    ImGui::Separator();
    ImGui::Checkbox("FPS & Hardware Monitor", &m_ShowFpsOverlay);
    ImGui::Checkbox("Physics Wireframe [F1]", &m_ShowPhysicsDebug);
    m_ViewportDebugDraw.ShowPhysicsDebug = m_ShowPhysicsDebug;
    if (m_ShowPhysicsDebug) {
        ImGui::Indent(10.0f);
        ImGui::Checkbox("Shapes", &m_PhysicsDrawSettings.DrawShapes);
        ImGui::Checkbox("Wireframe Mesh", &m_PhysicsDrawSettings.DrawWireframe);
        ImGui::Checkbox("Bounding Boxes", &m_PhysicsDrawSettings.DrawBoundingBoxes);
        ImGui::Checkbox("Center of Mass", &m_PhysicsDrawSettings.DrawCenterOfMass);
        ImGui::Checkbox("World Transforms", &m_PhysicsDrawSettings.DrawWorldTransforms);
        ImGui::Checkbox("Velocity Vectors", &m_PhysicsDrawSettings.DrawVelocity);
        ImGui::Checkbox("Constraints / Joints", &m_PhysicsDrawSettings.DrawConstraints);
        ImGui::Checkbox("Constraint Limits", &m_PhysicsDrawSettings.DrawConstraintLimits);
        if (ImGui::Checkbox("Sleep State Colors", &m_PhysicsDrawSettings.DrawSleepState) &&
            m_PhysicsDrawSettings.DrawSleepState) {
            m_PhysicsDrawSettings.DrawMaterialColors = false;
        }
        if (ImGui::Checkbox("Material Colors", &m_PhysicsDrawSettings.DrawMaterialColors) &&
            m_PhysicsDrawSettings.DrawMaterialColors) {
            m_PhysicsDrawSettings.DrawSleepState = false;
        }
        ImGui::Checkbox("Contacts & Normals", &m_PhysicsDrawSettings.DrawContacts);
        ImGui::Checkbox("Query Debug Lines", &m_PhysicsDrawSettings.DrawQueryDebug);
        ImGui::Checkbox("Selected Collider Only (Edit)", &m_PhysicsDrawSettings.DrawCollidersSelectedOnly);
        ImGui::Unindent(10.0f);
    }
    m_ViewportDebugDraw.Physics = m_PhysicsDrawSettings;
    m_ViewportDebugDraw.Enabled = m_ShowPhysicsDebug ||
                                  m_ViewportDebugDraw.ShowEntityBounds ||
                                  m_ViewportDebugDraw.ShowLightVolumes ||
                                  m_ViewportDebugDraw.ShowReflectionProbes ||
                                  m_ViewportDebugDraw.ShowNavMesh ||
                                  m_ViewportDebugDraw.ShowWindFieldGrid ||
                                  m_ViewportDebugDraw.IsNavChannelEnabled("DDGICascades") ||
                                  m_ViewportDebugDraw.IsNavChannelEnabled("DDGIProbeStates");

    ImGui::Separator();
    ImGui::TextDisabled("Submitted Lines: %u", Kite::RenderService::Get().GetPhysicsDebugLineCount());
    if (ImGui::CollapsingHeader("Controls Quick Guide")) {
        ImGui::BulletText("Play/Stop: Toolbar Play / Stop");
        ImGui::BulletText("Fly Camera: Hold RMB + WASD (Shift: Boost)");
        ImGui::BulletText("Gizmo: W (Move), E (Rotate), R (Scale)");
        ImGui::BulletText("Physics Overlay: F1 toggle");
    }
    ImGui::EndPopup();
}

void EditorLayer::RenderFXPopup() {
    if (m_ViewportHudRightRect.z > m_ViewportHudRightRect.x) {
        ImGui::SetNextWindowPos(ImVec2(m_ViewportHudRightRect.z, m_ViewportHudRightRect.w + 4.0f),
                                ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    }
    if (!ImGui::BeginPopup("RenderFXPopup")) {
        return;
    }
    auto fxTooltip = [](const char* text) {
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
    };
    bool fxChanged = false;
    bool presetSelected = false;
    bool rtPresetSelected = false;
    static constexpr const char* kQualityPresetItems[] = { "Low", "Medium", "High", "Ultra", "Custom" };
    int activePreset = m_QualityPreset;
    if (ImGui::Combo("Quality Preset##FXQualityPreset", &activePreset, kQualityPresetItems, 5) && activePreset != 4) {
        RenderFXOverride fx;
        fx.QualityPreset = activePreset;
        ApplyRenderFXOverride(fx);
        fxChanged = true;
        presetSelected = true;
    }
    fxTooltip("Select Low/Medium/High/Ultra render tier (High is the calibrated M30 Tier-A default: VSM, TAA, ACES Filmic, GTAO, Bloom, Auto-Exposure, Clustered/Bindless, Decals); individual overrides switch preset to Custom.");
    const auto fxPolicy = Kite::RenderBackendPolicy::FromDevice(Kite::RHI::RHIDevice::Get().GetCapabilities());
    const auto fxBudget = Kite::ComputeRenderQualityBudgetReport(m_ViewportWidth, m_ViewportHeight, m_LastRenderSettings, &fxPolicy);
    ImGui::TextDisabled("Budget: %s", fxBudget.Summary.c_str());
    ImGui::Separator();
    ImGui::TextDisabled("Viewport Post-Processing & Lighting (Project-Synced)");
    ImGui::Separator();
    fxChanged |= ImGui::Checkbox("Real-Time Shadows", &m_EnableShadows);
    fxTooltip("Enable directional cascaded and local light shadow map passes.");
    if (m_EnableShadows) {
        fxChanged |= ImGui::Checkbox("Virtual Shadow Maps (M29)", &m_EnableVirtualShadowMaps);
        fxTooltip("Use 16K toroidal Cluster-DAG Virtual Shadow Maps with R32_UINT physical page caching.");
        if (m_EnableVirtualShadowMaps) {
            static constexpr const char* kVsmFilterLabels[] = { "Hard PCF", "Soft PCF", "PCSS", "SMRT" };
            int filterIdx = std::clamp(m_VSMFilterMode, 0, 3);
            if (ImGui::Combo("VSM Filter##FXVSMFilter", &filterIdx, kVsmFilterLabels, 4)) {
                m_VSMFilterMode = filterIdx;
                fxChanged = true;
            }
            fxTooltip("Shadow sampling filter applied over R32_UINT VSM physical pages.");
        }
    }
    fxChanged |= ImGui::Checkbox("Skybox & IBL Environment", &m_EnableSkybox);
    fxTooltip("Enable procedural/HDR skybox rendering and IBL skylight fallback.");
    fxChanged |= ImGui::Checkbox("Screen-Space Reflections (SSR)", &m_EnableSSR);
    fxTooltip("Real-time screen-space reflections raymarched in depth space with cubemap fallback (requires MSAA 1x).");
    fxChanged |= ImGui::Checkbox("Planar Reflections", &m_EnablePlanarReflections);
    fxTooltip("Mirrored planar reflections with oblique clipping and SSR/Probe/Sky fallback (requires MSAA 1x).");
    if (m_EnablePlanarReflections) {
        if (ImGui::SliderFloat("Planar Scale##FXPlanarScale", &m_PlanarReflectionResolutionScale,
            Kite::RHI::RHIViewTargets::MinPlanarResolutionScale, Kite::RHI::RHIViewTargets::MaxPlanarResolutionScale, "%.2f")) {
            fxChanged = true;
        }
        fxTooltip("Offscreen planar mirror resolution scale [0.25..1.0].");
        if (ImGui::SliderFloat("Planar Strength##FXPlanarStrength", &m_PlanarReflectionStrength, 0.0f, 2.0f, "%.2f")) {
            fxChanged = true;
        }
        fxTooltip("Global multiplier applied to planar reflection contribution [0..2].");
        if (ImGui::SliderFloat("Planar Max Roughness##FXPlanarRough", &m_PlanarReflectionMaxRoughness, 0.02f, 1.0f, "%.2f")) {
            fxChanged = true;
        }
        fxTooltip("Roughness cutoff blending planar reflections toward SSR/Probe/Sky.");
    }
    if (ImGui::SliderInt("Probe Max / Frame##FXProbeMax", &m_ReflectionCaptureMaxProbesPerFrame, 1, 8)) {
        fxChanged = true;
    }
    fxTooltip("Maximum number of dynamic reflection probes scheduled per frame [1..8].");
    if (ImGui::SliderInt("Probe Faces / Frame##FXProbeFaces", &m_ReflectionCaptureMaxFacesPerFrame, 1, 48)) {
        fxChanged = true;
    }
    fxTooltip("Maximum dynamic cubemap faces rendered per frame across active probes [1..48].");
    if (ImGui::SliderInt("Probe Cache Budget (MB)##FXProbeMB", &m_ReflectionCaptureCacheBudgetMB, 8, 512)) {
        fxChanged = true;
    }
    fxTooltip("VRAM LRU cache budget reserved for dynamic reflection probe captures [8..512 MB].");
    fxChanged |= ImGui::Checkbox("Ambient Occlusion (GTAO)", &m_EnableGTAO);
    fxTooltip("Half-resolution ground-truth ambient occlusion with spatial bilateral denoise.");
    fxChanged |= ImGui::Checkbox("Contact Shadows", &m_EnableContactShadows);
    fxTooltip("Short-range screen-space raymarched contact shadowing against directional light.");
    fxChanged |= ImGui::Checkbox("Subsurface Scattering (SSS)", &m_EnableSubsurfaceScattering);
    fxTooltip("Separable screen-space subsurface diffuse scattering for Opaque/Cutout SSS materials (requires MSAA 1x).");
    fxChanged |= ImGui::Checkbox("Physically Based Bloom", &m_EnableBloom);
    fxTooltip("6-level progressive HDR downsample/upsample bloom filter.");
    bool fogEnabled = IsViewportFogEnabled();
    if (ImGui::Checkbox("Volumetric Fog", &fogEnabled)) { m_ViewportFogOverride = fogEnabled; fxChanged = true; }
    fxTooltip("3D froxel injected and temporally filtered volumetric scattering (requires MSAA 1x).");
    if (m_ViewportFogOverride.has_value() && ImGui::MenuItem("Use Scene Fog Setting")) {
        m_ViewportFogOverride.reset();
        fogEnabled = IsViewportFogEnabled();
        fxChanged = true;
    }
    if (fogEnabled) {
        static constexpr const char* kFogQualityItems[] = { "Low", "Medium", "High", "Ultra" };
        fxChanged |= ImGui::Combo("Fog Quality", &m_FogQuality, kFogQualityItems, 4);
        fxTooltip("Froxel grid spatial resolution tier (Low..Ultra).");
        if (ImGui::SliderFloat("Fog Temporal Weight", &m_FogTemporalWeight, 0.0f, 0.9f, "%.2f")) {
            m_FogTemporalWeight = std::clamp(m_FogTemporalWeight, 0.0f, 0.9f);
            fxChanged = true;
        }
        fxTooltip("Temporal reprojection blend factor [0..0.9] suppressing froxel slicing flicker.");
    }
    fxChanged |= ImGui::Checkbox("Tone Mapping", &m_EnableToneMapping);
    fxTooltip("Applies HDR-to-display tone mapping in PostProcessPass.");
    static constexpr const char* kToneMapLabels[] = {
        "ACES Filmic", "Reinhard", "Uncharted 2", "Linear Bypass", "AgX", "ACES 2.0"
    };
    fxChanged |= ImGui::Combo("Tone Mapper##FXToneMode", &m_ToneMappingMode, kToneMapLabels, 6);
    fxTooltip("Selects HDR tone mapping curve (ACES Filmic, Reinhard, Uncharted 2, Linear Bypass, AgX, ACES 2.0).");
    if (m_ToneMappingMode == static_cast<int>(Kite::ToneMappingOperator::AgX)) {
        fxChanged |= ImGui::Checkbox("AgX Punchy Look##FXAgXPunchy", &m_AgXPunchy);
        fxTooltip("Applies stronger AgX contrast & saturation curve for punchier highlights.");
    }
    fxChanged |= ImGui::Checkbox("Exact sRGB OETF##FXExactSRGB", &m_UseExactSRGBOETF);
    fxTooltip("Uses IEC 61966-2-1 piecewise sRGB display transfer instead of approximate 2.2 power gamma.");
    if (ImGui::SliderFloat("Exposure##FXExposure", &m_Exposure, 0.05f, 16.0f, "%.2f")) {
        fxChanged = true;
    }
    fxTooltip("Manual linear EV multiplier [0.05..16] (superseded when Auto-Exposure or Physical EV100 is enabled).");
    fxChanged |= ImGui::Checkbox("Auto-Exposure", &m_EnableAutoExposure);
    fxTooltip("Histogram-based automatic luminance adaptation.");
    if (m_EnableAutoExposure) {
        if (ImGui::SliderFloat("AE Speed##FXAESpeed", &m_AutoExposureSpeed, 0.05f, 32.0f, "%.2f")) fxChanged = true;
        if (ImGui::SliderFloat("AE Key##FXAEKey", &m_AutoExposureKeyValue, 0.01f, 2.0f, "%.3f")) fxChanged = true;
    }
    if (ImGui::TreeNode("Cinema Color & Physical EV100##FXCinemaColor")) {
        fxChanged |= ImGui::Checkbox("Physical Camera EV100##FXPhysCam", &m_UsePhysicalCameraExposure);
        if (m_UsePhysicalCameraExposure) {
            fxChanged |= ImGui::SliderFloat("Aperture (f/)##FXAperture", &m_CameraAperture, 1.0f, 32.0f, "%.1f");
            fxChanged |= ImGui::SliderFloat("Shutter (s)##FXShutter", &m_CameraShutterSpeed, 1.0f / 4000.0f, 1.0f, "%.4f", ImGuiSliderFlags_Logarithmic);
            fxChanged |= ImGui::SliderFloat("ISO##FXISO", &m_CameraISO, 50.0f, 12800.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
            fxChanged |= ImGui::SliderFloat("AE Min EV100##FXAEMinEV", &m_AutoExposureMinEV100, -10.0f, 16.0f, "%.1f");
            fxChanged |= ImGui::SliderFloat("AE Max EV100##FXAEMaxEV", &m_AutoExposureMaxEV100, -4.0f, 24.0f, "%.1f");
        }
        fxChanged |= ImGui::SliderFloat("EV Compensation##FXEVComp", &m_ExposureCompensationEV, -8.0f, 8.0f, "%.2f");
        fxChanged |= ImGui::SliderFloat("WB Temp (K)##FXWBTemp", &m_WhiteBalanceTemperature, 2000.0f, 12000.0f, "%.0f");
        fxChanged |= ImGui::SliderFloat("WB Tint##FXWBTint", &m_WhiteBalanceTint, -1.0f, 1.0f, "%.2f");
        fxChanged |= ImGui::SliderFloat("Contrast##FXContrast", &m_ColorContrast, 0.25f, 2.5f, "%.2f");
        fxChanged |= ImGui::SliderFloat("Saturation##FXSaturation", &m_ColorSaturation, 0.0f, 2.5f, "%.2f");
        fxChanged |= ImGui::SliderFloat("Vignette##FXVignette", &m_VignetteIntensity, 0.0f, 1.0f, "%.2f");
        fxChanged |= ImGui::DragFloat3("Lift##FXLift", &m_ColorLift.x, 0.005f, -0.5f, 0.5f, "%.3f");
        fxChanged |= ImGui::DragFloat3("Gamma##FXGammaVec", &m_ColorGamma.x, 0.01f, 0.2f, 3.0f, "%.2f");
        fxChanged |= ImGui::DragFloat3("Gain##FXGain", &m_ColorGain.x, 0.01f, 0.0f, 4.0f, "%.2f");
        fxChanged |= ImGui::SliderFloat("3D LUT Blend##FXLUTBlend", &m_ColorLUTIntensity, 0.0f, 1.0f, "%.2f");
        char lutPathBuf[260]{};
        std::snprintf(lutPathBuf, sizeof(lutPathBuf), "%s", m_ColorLUTPath.c_str());
        if (ImGui::InputText(".cube LUT Path##FXLUTPath", lutPathBuf, sizeof(lutPathBuf))) {
            m_ColorLUTPath = lutPathBuf;
            fxChanged = true;
        }
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Lens Effects (DOF & Motion Blur)##FXLensEffects")) {
        fxChanged |= ImGui::Checkbox("Bokeh Depth of Field##FXDOFEnable", &m_EnableDepthOfField);
        if (m_EnableDepthOfField) {
            fxChanged |= ImGui::SliderFloat("Focus Distance (m)##FXDOFFocus", &m_DOFFocusDistance, 0.25f, 150.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            fxChanged |= ImGui::SliderFloat("Focal Length (mm)##FXDOFFocal", &m_DOFFocalLengthMm, 12.0f, 200.0f, "%.0f");
            fxChanged |= ImGui::SliderFloat("DOF Aperture (f/)##FXDOFAperture", &m_DOFAperture, 1.2f, 22.0f, "%.1f");
            fxChanged |= ImGui::SliderFloat("Max Blur Radius (px)##FXDOFRad", &m_DOFMaxBlurRadiusPx, 2.0f, 32.0f, "%.1f");
            fxChanged |= ImGui::SliderInt("DOF Samples##FXDOFSamples", &m_DOFSampleCount, 8, 48);
        }
        fxChanged |= ImGui::Checkbox("Motion Blur##FXMBEnable", &m_EnableMotionBlur);
        if (m_EnableMotionBlur) {
            fxChanged |= ImGui::SliderFloat("MB Intensity##FXMBInt", &m_MotionBlurIntensity, 0.0f, 2.0f, "%.2f");
            fxChanged |= ImGui::SliderFloat("MB Max Vel (px)##FXMBVel", &m_MotionBlurMaxVelocityPx, 4.0f, 64.0f, "%.0f");
            fxChanged |= ImGui::SliderInt("MB Samples##FXMBSamples", &m_MotionBlurSampleCount, 4, 24);
        }
        ImGui::TreePop();
    }
    bool ddgiEnabled = IsViewportDDGIEnabled();
    if (ImGui::Checkbox("Experimental DDGI", &ddgiEnabled)) { m_ViewportDDGIOverride = ddgiEnabled; fxChanged = true; }
    fxTooltip("Uses the scene's enabled DDGI probe grid (requires MSAA 1x). This viewport can temporarily override the scene setting.");
    if (m_ViewportDDGIOverride.has_value() && ImGui::MenuItem("Use Scene DDGI Setting")) {
        m_ViewportDDGIOverride.reset();
        fxChanged = true;
    }
    fxChanged |= ImGui::Checkbox("FXAA (Single-Sample)", &m_EnableFXAA);
    fxTooltip("Fast approximate anti-aliasing at MSAA 1x when TAA is disabled.");
    fxChanged |= ImGui::Checkbox("Temporal Anti-Aliasing (TAA)", &m_EnableTAA);
    fxTooltip("History-reprojected temporal anti-aliasing with reactive/depth rejection; supersedes FXAA at MSAA 1x.");
    fxChanged |= ImGui::Checkbox("Async Compute Overlap", &m_EnableAsyncCompute);
    fxTooltip("Run eligible compute passes on the dedicated AsyncCompute queue. Disabling can raise peak FPS on light scenes.");
    if (ImGui::SliderFloat("Render Scale (DRS)##FXRenderScale", &m_RenderScale,
        Kite::RHI::RHIViewTargets::MinRenderScale, Kite::RHI::RHIViewTargets::MaxRenderScale, "%.2f")) {
        fxChanged = true;
    }
    {
        uint32_t drsInW = m_ViewportWidth, drsInH = m_ViewportHeight;
        Kite::RHI::RHIViewTargets::ComputeInternalRenderExtent(m_ViewportWidth, m_ViewportHeight, m_RenderScale, drsInW, drsInH);
        ImGui::TextDisabled("  Internal: %ux%u -> Display: %ux%u", drsInW, drsInH, m_ViewportWidth, m_ViewportHeight);
    }
    fxTooltip("Dynamic Resolution Scaling [0.50..1.00]: scene/lighting passes render at Internal extent before TAA/Post upscaling to native Display.");
    static constexpr int kMSAASampleCounts[] = { 1, 2, 4, 8 };
    static constexpr const char* kMSAALabels[] = { "1x (Off)", "2x", "4x", "8x" };
    int msaaIndex = 0;
    for (int i = 0; i < 4; ++i) {
        if (kMSAASampleCounts[i] == m_MSAASamples) msaaIndex = i;
    }
    if (ImGui::Combo("MSAA Samples", &msaaIndex, kMSAALabels, 4)) {
        m_MSAASamples = kMSAASampleCounts[msaaIndex];
        fxChanged = true;
    }
    fxTooltip("Hardware multi-sample anti-aliasing [1x..8x]; values > 1x bypass single-sample screen passes.");
    ImGui::Separator();
    if (ImGui::SliderInt("Hi-Z Debug Level (-1=Off)", &m_HiZVisualizationLevel, -1,
        static_cast<int>(Kite::RHI::RHIViewTargets::MaxHiZLevels) - 1)) {
        m_HiZVisualizationLevel = std::clamp(m_HiZVisualizationLevel, -1,
            static_cast<int>(Kite::RHI::RHIViewTargets::MaxHiZLevels) - 1);
    }
    fxTooltip("Inspect conservative min-depth Hi-Z mip level in the viewport (-1 disables debug view).");
    {
        static constexpr const char* kNaniteVisLabels[] = {
            "None", "Triangles", "Clusters", "DAG Levels",
            "HW vs SW Raster", "Overdraw Heatmap", "Page Streaming",
            "VSM Pages", "VSM Cache Hit", "Skeletal Nanite Clusters",
            "Tessellation Patches", "Virtual Splat Pages", "Streaming Residency"
        };
        static_assert(std::size(kNaniteVisLabels) == Kite::kNaniteVisualizeModeCount,
                      "kNaniteVisLabels must stay synchronized with kNaniteVisualizeModeCount");
        int naniteIdx = static_cast<int>(m_NaniteVisualizeMode);
        if (ImGui::Combo("Nanite Debug View", &naniteIdx, kNaniteVisLabels,
                         static_cast<int>(Kite::kNaniteVisualizeModeCount))) {
            m_NaniteVisualizeMode = static_cast<Kite::NaniteVisualizeMode>(
                std::clamp(naniteIdx, 0, static_cast<int>(Kite::kNaniteVisualizeModeCount) - 1));
        }
        fxTooltip("Visualize Nanite triangles, clusters, DAG levels, SW vs HW rasterizers, overdraw, page streaming, VSM pages/cache, or skeletal clusters.");
    }
    ImGui::Checkbox("Freeze Nanite LOD Cut", &m_FreezeNaniteLODCut);
    fxTooltip("Freeze Nanite cluster/LOD cut evaluation at the current camera pose so you can fly closer and inspect coarsened geometry up close.");
    {
        static constexpr const char* kAtmoDebugLabels[] = {
            "None",
            "Transmittance LUT",
            "Sky-View LUT",
            "Aerial Perspective Slice",
            "Dynamic Sky IBL"
        };
        static_assert(std::size(kAtmoDebugLabels) == Kite::kAtmoDebugViewModeCount,
                      "kAtmoDebugLabels must stay synchronized with kAtmoDebugViewModeCount");
        int atmoIdx = static_cast<int>(m_AtmoDebugView);
        if (ImGui::Combo("Atmosphere LUT Debug View", &atmoIdx, kAtmoDebugLabels,
                         static_cast<int>(Kite::kAtmoDebugViewModeCount))) {
            m_AtmoDebugView = static_cast<Kite::AtmoDebugViewMode>(
                std::clamp(atmoIdx, 0, static_cast<int>(Kite::kAtmoDebugViewModeCount) - 1));
        }
        fxTooltip("Inspect Hillaire 2020 Transmittance LUT, Sky-View LUT, Aerial Perspective volume slice, or Dynamic Sky IBL cubemap in the viewport.");
    }
    ImGui::Separator();
    if (ImGui::Checkbox("Enable Water", &m_EnableWater)) {
        fxChanged = true;
    }
    fxTooltip("Toggle Physical Water rendering and simulation passes (Ocean clipmap, Lake, River, Caustics, Underwater).");
    {
        static constexpr const char* kWaterQualityLabels[] = { "Low", "Medium", "High", "Ultra" };
        static_assert(std::size(kWaterQualityLabels) == Kite::kWaterQualityTierCount);
        int wq = std::clamp(m_WaterQuality, 0, static_cast<int>(Kite::kWaterQualityTierCount) - 1);
        if (ImGui::Combo("Water Quality", &wq, kWaterQualityLabels, static_cast<int>(Kite::kWaterQualityTierCount))) {
            m_WaterQuality = wq;
            fxChanged = true;
        }
        fxTooltip("Scale FFT wave resolution, SWE wake grid density (256-1024), caustics, and reflection tiers.");
    }
    {
        static constexpr const char* kWaterDebugLabels[] = {
            "None",
            "Water Depth",
            "Flow Velocity",
            "Wake Grid",
            "Water Reflection",
            "Wave Normals",
            "Underwater Mask"
        };
        static_assert(std::size(kWaterDebugLabels) == Kite::kWaterDebugViewModeCount);
        int wdIdx = static_cast<int>(m_WaterDebugView);
        if (ImGui::Combo("Water Debug View", &wdIdx, kWaterDebugLabels, static_cast<int>(Kite::kWaterDebugViewModeCount))) {
            m_WaterDebugView = static_cast<Kite::WaterDebugViewMode>(
                std::clamp(wdIdx, 0, static_cast<int>(Kite::kWaterDebugViewModeCount) - 1));
        }
        fxTooltip("Inspect water optical depth, flow vectors, SWE wake impulses, reflection buffer, wave normals, or underwater Snell mask.");
    }
    ImGui::Separator();
    {
        static constexpr const char* kTerrainQualityLabels[] = { "Low", "Medium", "High", "Ultra" };
        static_assert(std::size(kTerrainQualityLabels) == Kite::kTerrainQualityTierCount);
        int tq = std::clamp(m_TerrainQuality, 0, static_cast<int>(Kite::kTerrainQualityTierCount) - 1);
        if (ImGui::Combo("Terrain Quality", &tq, kTerrainQualityLabels, static_cast<int>(Kite::kTerrainQualityTierCount))) {
            m_TerrainQuality = tq;
            fxChanged = true;
        }
        fxTooltip("Scale GPU heightfield clipmap ring count (5-10) and deform grid resolution (256-2048).");
    }
    {
        static constexpr const char* kTerrainDebugLabels[] = {
            "None",
            "Heightmap Atlas",
            "Clipmap LOD",
            "Deform Delta",
            "Mud & Scorch Mask",
            "Staging Ring Utilization"
        };
        static_assert(std::size(kTerrainDebugLabels) == Kite::kTerrainDebugViewModeCount);
        int tdIdx = static_cast<int>(m_TerrainDebugView);
        if (ImGui::Combo("Terrain Debug View", &tdIdx, kTerrainDebugLabels, static_cast<int>(Kite::kTerrainDebugViewModeCount))) {
            m_TerrainDebugView = static_cast<Kite::TerrainDebugViewMode>(
                std::clamp(tdIdx, 0, static_cast<int>(Kite::kTerrainDebugViewModeCount) - 1));
        }
        fxTooltip("Inspect heightmap atlas elevation ramp, clipmap LOD rings, real-time deform deltas, mud/scorch mask, or StagingRing upload pressure.");
    }
    RenderRayTracingFXSection(fxChanged, rtPresetSelected, fxTooltip);
    if (ImGui::Button("Reset Render FX Defaults")) {
        ResetRenderFXDefaults();
        fxChanged = true;
    }
    fxTooltip("Restore standardized Editor/Runtime Render FX defaults and sync to active ProjectConfig.");
    if (fxChanged) {
        Kite::SceneRenderSettings candidate{};
        Kite::RenderSettingsSync::ApplyToSceneSettings(
            BuildEditorProjectRenderSettings(), candidate,
            m_ViewportFogOverride, true,
            m_ViewportDDGIOverride, IsViewportDDGIEnabled(), std::nullopt);
        candidate.ForceRayTracingRasterFallback = m_ForceRayTracingRasterFallback;
        if (!presetSelected) {
            m_QualityPreset = static_cast<int>(Kite::DetectRenderQualityPreset(candidate));
        }
        if (!rtPresetSelected) {
            m_RTQualityPreset = static_cast<int>(Kite::DetectRayTracingPreset(candidate));
        }
        SyncEditorRenderSettingsToProject();
    }
    {
        const auto policy = Kite::RenderBackendPolicy::FromDevice(Kite::RHI::RHIDevice::Get().GetCapabilities());
        auto fallbacks = policy.CollectFallbacks(m_LastRenderSettings);
        for (const auto& extra : m_LastMainViewFallbacks) {
            if (std::find(fallbacks.begin(), fallbacks.end(), extra) == fallbacks.end()) {
                fallbacks.push_back(extra);
            }
        }
        if (!fallbacks.empty()) {
            ImGui::Separator();
            ImGui::TextColored(Kite::EditorTheme::WarningAmber, "Capability / Fallback Diagnostics:");
            for (const auto& reason : fallbacks) {
                ImGui::TextDisabled("  - %s", reason.c_str());
            }
        }
    }
    ImGui::EndPopup();
}


void EditorLayer::ClearRHIViewport() {
    if (!m_RHIViewport || !m_RHIViewport->IsValid()) return;
    auto runFn = [this] {
        auto& rhiDevice = Kite::RHI::RHIDevice::Get();
        if (!rhiDevice.CanSubmit()) return;

        auto* queue = rhiDevice.GetGraphicsQueue();
        if (!queue) return;

        Kite::RHI::RHICommandBuffer cmd;
        if (cmd.Init(queue) && cmd.Begin()) {
            cmd.TransitionTexture(m_RHIViewport->GetColorTexture()->GetNative(),
                                  Kite::RHI::RHIResourceLayout::Undefined,
                                  Kite::RHI::RHIResourceLayout::ColorAttachment);

            nri::AttachmentDesc colorAttachment = {};
            colorAttachment.descriptor = m_RHIViewport->GetColorTexture()->GetRTV();
            colorAttachment.loadOp = nri::LoadOp::CLEAR;
            colorAttachment.storeOp = nri::StoreOp::STORE;
            colorAttachment.clearValue.color.f = { 0.12f, 0.14f, 0.18f, 1.0f };

            nri::RenderingDesc renderingDesc = {};
            renderingDesc.colors = &colorAttachment;
            renderingDesc.colorNum = 1;

            cmd.BeginRendering(renderingDesc);
            cmd.EndRendering();

            cmd.TransitionTexture(m_RHIViewport->GetColorTexture()->GetNative(),
                                  Kite::RHI::RHIResourceLayout::ColorAttachment,
                                  Kite::RHI::RHIResourceLayout::ShaderResource);

            cmd.End();
            cmd.Submit(queue);
            rhiDevice.GetNRICore().QueueWaitIdle(queue);
            cmd.Shutdown();
        }
    };
    if (auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext())) {
        rc->ExecuteOnOwnerThread(std::move(runFn));
    } else {
        runFn();
    }
}


void EditorLayer::ApplyRenderFXOverride(const RenderFXOverride& state) {
    if (state.QualityPreset.has_value()) {
        const auto preset = static_cast<Kite::RenderQualityPreset>(std::clamp(*state.QualityPreset, 0, 4));
        if (preset != Kite::RenderQualityPreset::Custom) {
            Kite::SceneRenderSettings s = m_LastRenderSettings;
            Kite::ApplyRenderQualityPreset(s, preset, m_ViewportDDGIOverride.value_or(false));
            m_QualityPreset = static_cast<int>(preset);
            m_EnableShadows = s.EnableShadows;
            m_EnableSkybox = s.EnableSkybox;
            m_EnableGTAO = s.EnableGTAO;
            m_GTAOSliceCount = static_cast<int>(s.GTAOSliceCount);
            m_GTAOStepCount = static_cast<int>(s.GTAOStepCount);
            m_EnableContactShadows = s.EnableContactShadows;
            m_ContactShadowSteps = static_cast<int>(s.ContactShadowSteps);
            m_EnableSSR = s.EnableSSR;
            m_SSRMaxSteps = static_cast<int>(s.SSRMaxSteps);
            m_EnablePlanarReflections = s.EnablePlanarReflections;
            m_PlanarReflectionResolutionScale = s.PlanarReflectionResolutionScale;
            m_EnableSubsurfaceScattering = s.EnableSubsurfaceScattering;
            m_ViewportFogOverride = s.EnableVolumetricFog;
            m_FogQuality = static_cast<int>(s.FogQuality);
            m_FogTemporalWeight = s.FogTemporalWeight;
            m_EnableBloom = s.EnableBloom;
            m_EnableAutoExposure = s.EnableAutoExposure;
            m_EnableTAA = s.EnableTAA;
            m_EnableFXAA = s.EnableFXAA;
            m_MSAASamples = static_cast<int>(s.MSAASamples);
            m_ReflectionCaptureMaxProbesPerFrame = static_cast<int>(s.ReflectionCaptureMaxProbesPerFrame);
            m_ReflectionCaptureMaxFacesPerFrame = static_cast<int>(s.ReflectionCaptureMaxFacesPerFrame);
            m_ReflectionCaptureCacheBudgetMB = static_cast<int>(s.ReflectionCaptureCacheBudgetBytes / (1024ull * 1024ull));
            m_ViewportDDGIOverride = s.EnableDDGI;
            m_EnableVirtualShadowMaps = s.EnableVirtualShadowMaps;
            m_VSMFilterMode = static_cast<int>(s.VSMFilter);
            m_VSMDirectionalClipmapCount = static_cast<int>(s.VSMDirectionalClipmapCount);
            m_VSMPhysicalPoolBudgetMB = static_cast<int>(s.VSMPhysicalPoolBudgetMB);
            m_VSMLocalLightMaxResolution = static_cast<int>(s.VSMLocalLightMaxResolution);
            m_EnableClusteredLighting = s.EnableClusteredLighting;
            m_EnableBindlessMaterials = s.EnableBindlessMaterials;
            m_EnableDecals = s.EnableDecals;
            m_EnableToneMapping = s.EnableToneMapping;
            m_ToneMappingMode = s.ToneMappingMode;
            m_RenderScale = s.RenderScale;
            m_EnableDepthOfField = s.EnableDepthOfField;
            m_DOFSampleCount = static_cast<int>(s.DOFSampleCount);
            m_DOFMaxBlurRadiusPx = s.DOFMaxBlurRadiusPx;
            m_EnableMotionBlur = s.EnableMotionBlur;
            m_MotionBlurSampleCount = static_cast<int>(s.MotionBlurSampleCount);
            m_WaterQuality = static_cast<int>(s.WaterQuality);
            m_TerrainQuality = static_cast<int>(s.TerrainQuality);
        } else {
            m_QualityPreset = 4;
        }
    }
    if (state.Shadows.has_value()) m_EnableShadows = *state.Shadows;
    if (state.SSR.has_value()) m_EnableSSR = *state.SSR;
    if (state.Planar.has_value()) m_EnablePlanarReflections = *state.Planar;
    if (state.GTAO.has_value()) m_EnableGTAO = *state.GTAO;
    if (state.Contact.has_value()) m_EnableContactShadows = *state.Contact;
    if (state.Bloom.has_value()) m_EnableBloom = *state.Bloom;
    if (state.AutoExposure.has_value()) m_EnableAutoExposure = *state.AutoExposure;
    if (state.DDGI.has_value()) m_ViewportDDGIOverride = *state.DDGI;
    if (state.TAA.has_value()) m_EnableTAA = *state.TAA;
    if (state.SSS.has_value()) m_EnableSubsurfaceScattering = *state.SSS;
    if (state.MSAA.has_value()) {
        const int s = *state.MSAA;
        m_MSAASamples = (s == 2 || s == 4 || s == 8) ? s : 1;
    }
    if (state.HiZLevel.has_value()) m_HiZVisualizationLevel = *state.HiZLevel;
    if (state.NaniteVisualizeMode.has_value()) {
        const int clamped = std::clamp(*state.NaniteVisualizeMode, 0, static_cast<int>(Kite::kNaniteVisualizeModeCount) - 1);
        m_NaniteVisualizeMode = static_cast<Kite::NaniteVisualizeMode>(clamped);
    }
    if (state.FreezeNaniteLODCut.has_value()) {
        m_FreezeNaniteLODCut = *state.FreezeNaniteLODCut;
    }
    if (state.AtmoDebugView.has_value()) {
        const int clamped = std::clamp(*state.AtmoDebugView, 0, static_cast<int>(Kite::kAtmoDebugViewModeCount) - 1);
        m_AtmoDebugView = static_cast<Kite::AtmoDebugViewMode>(clamped);
    }
    if (state.EnableWater.has_value()) m_EnableWater = *state.EnableWater;
    if (state.WaterQuality.has_value()) m_WaterQuality = std::clamp(*state.WaterQuality, 0, 3);
    if (state.WaterDebugView.has_value()) {
        const int clamped = std::clamp(*state.WaterDebugView, 0, static_cast<int>(Kite::kWaterDebugViewModeCount) - 1);
        m_WaterDebugView = static_cast<Kite::WaterDebugViewMode>(clamped);
    }
    if (state.TerrainQuality.has_value()) m_TerrainQuality = std::clamp(*state.TerrainQuality, 0, 3);
    if (state.TerrainDebugView.has_value()) {
        const int clamped = std::clamp(*state.TerrainDebugView, 0, static_cast<int>(Kite::kTerrainDebugViewModeCount) - 1);
        m_TerrainDebugView = static_cast<Kite::TerrainDebugViewMode>(clamped);
    }
    if (state.PinRenderFXPopup.has_value()) m_PinRenderFXPopup = *state.PinRenderFXPopup;
    if (state.FogQuality.has_value()) m_FogQuality = std::clamp(*state.FogQuality, 0, 3);
    if (state.GTAOSliceCount.has_value()) m_GTAOSliceCount = std::clamp(*state.GTAOSliceCount, 2, 8);
    if (state.GTAOStepCount.has_value()) m_GTAOStepCount = std::clamp(*state.GTAOStepCount, 2, 8);
    if (state.ContactShadowSteps.has_value()) m_ContactShadowSteps = std::clamp(*state.ContactShadowSteps, 8, 32);
    if (state.SSRMaxSteps.has_value()) m_SSRMaxSteps = std::clamp(*state.SSRMaxSteps, 16, 96);
    if (state.FogTemporalWeight.has_value()) m_FogTemporalWeight = std::clamp(*state.FogTemporalWeight, 0.0f, 0.9f);
    if (state.FogOverride.has_value()) {
        if (*state.FogOverride < 0) m_ViewportFogOverride.reset();
        else m_ViewportFogOverride = (*state.FogOverride != 0);
    }
    if (state.Skybox.has_value()) m_EnableSkybox = *state.Skybox;
    if (state.ToneMapping.has_value()) m_EnableToneMapping = *state.ToneMapping;
    if (state.ToneMappingMode.has_value()) m_ToneMappingMode = std::clamp(*state.ToneMappingMode, 0, Kite::kMaxToneMappingMode);
    if (state.Exposure.has_value()) m_Exposure = std::isfinite(*state.Exposure) ? std::clamp(*state.Exposure, 0.05f, 16.0f) : 1.0f;
    if (state.FXAA.has_value()) m_EnableFXAA = *state.FXAA;
    if (state.PlanarScale.has_value()) {
        m_PlanarReflectionResolutionScale = std::isfinite(*state.PlanarScale)
            ? std::clamp(*state.PlanarScale, Kite::RHI::RHIViewTargets::MinPlanarResolutionScale, Kite::RHI::RHIViewTargets::MaxPlanarResolutionScale)
            : 0.5f;
    }
    if (state.RenderScale.has_value()) {
        m_RenderScale = std::isfinite(*state.RenderScale)
            ? std::clamp(*state.RenderScale, Kite::RHI::RHIViewTargets::MinRenderScale, Kite::RHI::RHIViewTargets::MaxRenderScale)
            : 1.0f;
    }
    if (state.AsyncCompute.has_value()) {
        m_EnableAsyncCompute = *state.AsyncCompute;
    }
    if (state.ProbeMaxProbes.has_value()) m_ReflectionCaptureMaxProbesPerFrame = std::clamp(*state.ProbeMaxProbes, 1, 8);
    if (state.ProbeMaxFaces.has_value()) m_ReflectionCaptureMaxFacesPerFrame = std::clamp(*state.ProbeMaxFaces, 1, 48);
    ApplyRayTracingFXOverride(state);
    if (state.HDRViewport.has_value() && m_RHIViewport && m_RHIViewport->IsValid()) {
        m_RHIViewport->SetHDR(*state.HDRViewport);
        ClearRHIViewport();
    }
    SyncEditorRenderSettingsToProject();
}

void EditorLayer::SetCameraPose(const glm::vec3& position, const glm::vec3& rotationDeg, bool cameraCut) {
    if (!m_CameraController) return;
    m_CameraController->SetPosition(position);
    m_CameraController->SetRotation(rotationDeg);
    if (cameraCut) m_PendingViewCameraCut = true;
}

void EditorLayer::SnapEditorCameraToGameplayView() {
    if (m_SceneState != SceneState::Play || !m_Scene || !m_CameraController) return;
    const auto& director = m_Scene->GetCameraDirector();
    if (director.HasActiveCamera()) {
        const auto& cam = director.GetBlendedCamera();
        m_CameraController->SetPosition(cam.GetPosition());
        m_CameraController->SetRotation(cam.GetRotation());
        m_PendingViewCameraCut = true;
        return;
    }
    auto camEntity = m_Scene->GetPrimaryCameraEntity();
    if (camEntity && camEntity.HasComponent<Kite::TransformComponent>()) {
        const glm::mat4 worldMat = m_Scene->GetWorldTransform((entt::entity)camEntity);
        Kite::PerspectiveCamera tmp;
        tmp.SetWorldTransform(worldMat);
        m_CameraController->SetPosition(tmp.GetPosition());
        m_CameraController->SetRotation(tmp.GetRotation());
        m_PendingViewCameraCut = true;
    }
}

void EditorLayer::SetGameCameraEjected(bool eject) {
    m_UseEditorCameraInPlay = eject;
    if (eject) {
        SnapEditorCameraToGameplayView();
    }
}

bool EditorLayer::IsPilotingCamera() const {
    return m_PilotedCameraEntity != entt::null &&
           m_Scene &&
           m_Scene->GetRegistry().valid(m_PilotedCameraEntity);
}

bool EditorLayer::IsPilotingEntity(Kite::Entity entity) const {
    return entity && IsPilotingCamera() && static_cast<entt::entity>(entity) == m_PilotedCameraEntity;
}

void EditorLayer::StartPilotingCamera(Kite::Entity entity) {
    if (m_SceneState != SceneState::Edit || !m_Scene || !m_CameraController || !entity ||
        !entity.HasComponent<Kite::TransformComponent>()) {
        return;
    }
    if (m_CameraController->Is2DMode()) {
        Set2DViewMode(false);
    }
    const glm::mat4 worldMat = m_Scene->GetWorldTransform(static_cast<entt::entity>(entity));
    Kite::PerspectiveCamera tmp;
    tmp.SetWorldTransform(worldMat);
    m_CameraController->SetPosition(tmp.GetPosition());
    m_CameraController->SetRotation(tmp.GetRotation());
    m_SceneHistory.BeginEntityTransaction(
        *m_Scene,
        entity,
        "Pilot Camera",
        std::to_string(static_cast<Kite::u64>(entity.GetUUID())) + "|TransformComponent|PilotCamera",
        m_PhysicsScene.get(),
        &m_SerializerContext);
    m_PilotTransactionActive = true;
    m_PilotedCameraEntity = static_cast<entt::entity>(entity);
    m_PendingViewCameraCut = true;
}

void EditorLayer::StopPilotingCamera() {
    if (m_PilotedCameraEntity != entt::null) {
        SyncPilotedCameraFromController();
        m_PilotedCameraEntity = entt::null;
        if (m_PilotTransactionActive && m_Scene) {
            m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false);
            m_PilotTransactionActive = false;
        }
        m_PendingViewCameraCut = true;
        UpdateWindowTitle();
    }
}

void EditorLayer::SyncPilotedCameraFromController() {
    if (!IsPilotingCamera() || !m_CameraController) return;
    auto& reg = m_Scene->GetRegistry();
    if (!reg.valid(m_PilotedCameraEntity) || !reg.all_of<Kite::TransformComponent>(m_PilotedCameraEntity)) {
        m_PilotedCameraEntity = entt::null;
        return;
    }

    const auto& cam = m_CameraController->GetCamera();
    const glm::vec3 worldPos = cam.GetPosition();
    const glm::quat worldRot = cam.GetOrientation();

    auto& tc = reg.get<Kite::TransformComponent>(m_PilotedCameraEntity);
    glm::vec3 localPos = worldPos;
    glm::quat localRot = worldRot;

    if (reg.all_of<Kite::HierarchyComponent>(m_PilotedCameraEntity)) {
        const auto& hc = reg.get<Kite::HierarchyComponent>(m_PilotedCameraEntity);
        if (hc.InheritTransform && hc.Parent != entt::null && reg.valid(hc.Parent)) {
            const glm::mat4 parentWorld = m_Scene->GetWorldTransform(hc.Parent);
            const glm::mat4 invParent = glm::inverse(parentWorld);
            localPos = glm::vec3(invParent * glm::vec4(worldPos, 1.0f));

            auto safeNorm = [](const glm::vec3& v, const glm::vec3& fb) {
                const float l = glm::length(v);
                return (std::isfinite(l) && l > 1e-6f) ? (v / l) : fb;
            };
            const glm::vec3 ax = safeNorm(glm::vec3(parentWorld[0]), {1, 0, 0});
            const glm::vec3 ay = safeNorm(glm::vec3(parentWorld[1]), {0, 1, 0});
            const glm::vec3 az = safeNorm(glm::cross(ax, ay), {0, 0, 1});
            const glm::quat parentRot = glm::normalize(glm::quat_cast(glm::mat3(ax, glm::cross(az, ax), az)));
            localRot = glm::normalize(glm::inverse(parentRot) * worldRot);
        }
    }

    tc.Translation = localPos;
    tc.Rotation = localRot;
    m_Scene->UpdateWorldTransforms();
}


std::optional<Kite::RenderWorkerAuxView> EditorLayer::BuildSelectedCameraPiPAuxView(
    const Kite::SceneRenderSettings& baseSettings,
    const Kite::RenderVolumetricFog* authoredFog,
    const Kite::RenderDDGIProbeGrid* authoredDDGI,
    float deltaTime) {
    m_CameraPiPRenderedThisFrame = false;
    m_CameraPiPEntity = {};
    m_CameraPiPLabel.clear();

    if (m_SceneState != SceneState::Edit || !m_Scene) return std::nullopt;
    auto selected = m_SceneHierarchyPanel.GetSelectedEntity();
    if (!selected || !m_Scene->GetRegistry().valid(static_cast<entt::entity>(selected)) ||
        !selected.HasComponent<Kite::CameraComponent>() ||
        !selected.HasComponent<Kite::TransformComponent>() ||
        IsPilotingEntity(selected)) {
        return std::nullopt;
    }

    m_CameraPiPEntity = selected;
    m_CameraPiPLabel = selected.GetName();
    const auto& camComp = selected.GetComponent<Kite::CameraComponent>();
    m_CameraPiPAspect = camComp.ResolveAspectRatio(16.0f / 9.0f);
    if (m_CameraPiPCollapsed) return std::nullopt;

    const uint32_t pipW = 320u;
    const uint32_t pipH = static_cast<uint32_t>(std::clamp(std::lround(static_cast<double>(pipW) / std::max(0.25f, m_CameraPiPAspect)), 120l, 320l));
    const float pipAspect = static_cast<float>(pipW) / static_cast<float>(pipH);

    Kite::SceneRenderSettings pipSettings = baseSettings;
    pipSettings.EnableTAA = false;
    pipSettings.EnableAutoExposure = false;
    pipSettings.EnableSSR = false;
    pipSettings.MSAASamples = 1u;
    pipSettings.ShowPhysicsDebug = false;
    pipSettings.NaniteVisualize = Kite::NaniteVisualizeMode::None;
    pipSettings.FreezeNaniteLODCut = false;
    camComp.ApplyPostProcessOverrides(pipSettings);

    Kite::ViewRequest req;
    req.Kind = Kite::RenderViewKind::CameraPiP;
    req.ViewInstanceKey = 0x50495043414D0001ull ^ static_cast<uint64_t>(selected.GetUUID());
    req.Width = pipW;
    req.Height = pipH;
    camComp.ApplyToCamera(req.Camera, pipAspect);
    req.Camera.SetWorldTransform(m_Scene->GetWorldTransform(static_cast<entt::entity>(selected)));
    req.Settings = pipSettings;
    req.Settings.ShowPhysicsDebug = false;
    req.Settings.DebugDraw = Kite::ViewportDebugDrawSettings::Disabled();
    req.CullingMask = camComp.CullingMask;
    req.IsGameplayView = true;
    req.SkipTargetTextureId = camComp.TargetTextureId;
    req.PhysicsScene = nullptr;
    req.TransformsCurrent = true;
    req.CameraCut = true;
    req.DeltaTime = deltaTime;
    req.Name = "CameraPiP:" + m_CameraPiPLabel;

    if (m_RHIViewport && m_RHIViewport->IsValid()) {
        auto* imguiLayer = dynamic_cast<Kite::ImGuiLayer*>(Kite::Application::Get().GetUIContext());
        if (!imguiLayer) return std::nullopt;
        if (!m_CameraPiPRHIViewport) {
            m_CameraPiPRHIViewport = std::make_unique<Kite::RHIViewportDescriptor>();
            Kite::RHIViewportDesc desc;
            desc.Width = pipW;
            desc.Height = pipH;
            desc.ColorFormat = Kite::RHI::RHITextureFormat::RGBA16_FLOAT;
            desc.EnableDepth = true;
            desc.DepthFormat = Kite::RHI::RHITextureFormat::D32_FLOAT;
            desc.DebugName = "EditorCameraPiP";
            if (!m_CameraPiPRHIViewport->Init(imguiLayer, desc)) {
                m_CameraPiPRHIViewport.reset();
                return std::nullopt;
            }
        } else if (m_CameraPiPRHIViewport->GetWidth() != pipW || m_CameraPiPRHIViewport->GetHeight() != pipH) {
            m_CameraPiPRHIViewport->Resize(pipW, pipH);
        }
        const bool wantsSSS = Kite::SceneRequiresSubsurfacePass(*m_Scene, pipSettings, 1u);
        if (!m_CameraPiPRHIViewport->SetRenderOptions(pipSettings, authoredFog, authoredDDGI, wantsSSS)) {
            return std::nullopt;
        }
        req.ColorTarget = m_CameraPiPRHIViewport->GetColorTexture();
        req.DepthTarget = m_CameraPiPRHIViewport->GetDepthTexture();
        req.ViewTargets = m_CameraPiPRHIViewport->GetTargets();
    } else {
        return std::nullopt;
    }

    Kite::RenderWorkerAuxView aux;
    aux.Request = std::move(req);
    return aux;
}

void EditorLayer::RenderSelectedCameraPiP(const Kite::SceneRenderSettings& baseSettings,
                                          const Kite::RenderVolumetricFog* authoredFog,
                                          const Kite::RenderDDGIProbeGrid* authoredDDGI,
                                          float deltaTime) {
    auto aux = BuildSelectedCameraPiPAuxView(baseSettings, authoredFog, authoredDDGI, deltaTime);
    if (!aux || !m_Scene) return;
    aux->Request.PhysicsScene = m_PhysicsScene.get();
    const auto res = Kite::RenderService::Get().RenderView(*m_Scene, aux->Request);
    m_CameraPiPRenderedThisFrame = res.Success;
}

void EditorLayer::RenderCameraPiPOverlay(const ImVec2& viewportMin, const ImVec2& viewportMax) {
    m_CameraPiPRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    if (!m_CameraPiPEntity || m_SceneState != SceneState::Edit) return;

    const float vpW = viewportMax.x - viewportMin.x;
    const float vpH = viewportMax.y - viewportMin.y;
    if (vpW < 220.0f || vpH < 160.0f) return;

    const float previewW = std::min(256.0f, vpW * 0.34f);
    const float headerH = 26.0f;
    const float previewH = m_CameraPiPCollapsed
        ? 0.0f
        : std::clamp(previewW / std::max(0.25f, m_CameraPiPAspect), 90.0f, vpH * 0.42f);
    const float cardW = previewW + 8.0f;
    const float cardH = headerH + (m_CameraPiPCollapsed ? 6.0f : (previewH + 8.0f));
    const float margin = 12.0f;
    const ImVec2 cardMin(viewportMax.x - margin - cardW, viewportMax.y - margin - cardH);
    const ImVec2 cardMax(cardMin.x + cardW, cardMin.y + cardH);
    m_CameraPiPRect = ImVec4(cardMin.x, cardMin.y, cardMax.x, cardMax.y);

    ImGui::PushClipRect(viewportMin, viewportMax, true);
    ImGui::SetCursorScreenPos(cardMin);
    ImDrawListSplitter splitter;
    Kite::EditorWidgets::BeginFloatingHudPill(splitter, ImVec2(4.0f, 4.0f));
    {
        ImGui::BeginGroup();
        const float pilotBtnW = 46.0f;
        const float collapseBtnW = 22.0f;
        const float labelW = std::max(40.0f, previewW - pilotBtnW - collapseBtnW - 12.0f);
        ImGui::PushClipRect(cardMin, ImVec2(cardMin.x + labelW + 8.0f, cardMin.y + headerH), true);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted((std::string(KITE_ICON_VIDEO " ") + m_CameraPiPLabel).c_str());
        ImGui::PopClipRect();

        ImGui::SameLine(0.0f, 4.0f);
        ImGui::SetCursorPosX(cardMin.x + 4.0f + previewW - pilotBtnW - collapseBtnW - 4.0f);
        if (ImGui::SmallButton("Pilot##PiPPilot")) {
            StartPilotingCamera(m_CameraPiPEntity);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton(m_CameraPiPCollapsed ? "+##PiPToggle" : "-##PiPToggle")) {
            m_CameraPiPCollapsed = !m_CameraPiPCollapsed;
        }

        if (!m_CameraPiPCollapsed && m_CameraPiPRenderedThisFrame) {
            if (m_CameraPiPRHIViewport && m_CameraPiPRHIViewport->IsValid()) {
                const glm::vec2 uv0 = m_CameraPiPRHIViewport->GetUV0();
                const glm::vec2 uv1 = m_CameraPiPRHIViewport->GetUV1();
                ImGui::Image((ImTextureID)(intptr_t)m_CameraPiPRHIViewport->GetImTextureID(),
                             ImVec2(previewW, previewH), ImVec2(uv0.x, uv0.y), ImVec2(uv1.x, uv1.y));
            }
        }
        ImGui::EndGroup();
    }
    Kite::EditorWidgets::EndFloatingHudPill(splitter, ImVec2(4.0f, 4.0f), 6.0f);
    ImGui::PopClipRect();
}

