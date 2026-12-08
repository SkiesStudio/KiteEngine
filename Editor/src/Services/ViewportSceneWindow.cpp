#include "EditorServicePreamble.hpp"

void EditorLayer::RenderSceneViewportWindow() {
    // 3. Render 3D Viewport Window (UE5 Scene View)
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("Scene");

    // Dedicated Gizmo / Mode / Render FX strip positioned above the Viewport Image
    RenderViewportHeaderBar();

    const std::uint64_t sceneIdForToolbars = m_Scene ? m_Scene->GetInstanceId() : 0ull;
    const auto selEntForToolbars = m_SceneHierarchyPanel.GetSelectedEntity();
    const std::uint64_t selUUIDForToolbars = selEntForToolbars ? static_cast<std::uint64_t>(selEntForToolbars.GetUUID()) : 0ull;

    Kite::RegisteredEditorPanelInfo activeToolbarPanel{};
    bool hasActiveToolbarPanel = false;
    bool hasAnyActiveViewportMode = false;
    if (m_PluginSession && m_Scene && m_SceneState == SceneState::Edit && !WorkFrozen() && !Is2DViewMode()) {
        const std::string activeModeId = m_PluginSession->RuntimeServices().GetActiveViewportModePanelId();
        hasAnyActiveViewportMode = !activeModeId.empty();
        if (!activeModeId.empty()) {
            std::vector<Kite::RegisteredEditorPanelInfo> panels;
            m_PluginSession->RuntimeServices().GetRegisteredEditorPanels(panels);
            for (const auto& panel : panels) {
                if (panel.PanelId == activeModeId &&
                    panel.DefaultSlot == Kite::SDK::EditorPanelSlot::ViewportToolbar) {
                    activeToolbarPanel = panel;
                    hasActiveToolbarPanel = true;
                    break;
                }
            }
        }
    }

    const ImVec2 sceneBodyOrigin = ImGui::GetCursorScreenPos();
    const ImVec2 contentAvail = ImGui::GetContentRegionAvail();
    const bool showLeftStrip = hasActiveToolbarPanel && contentAvail.x > 120.0f && contentAvail.y > 120.0f;
    const bool showBottomBar = showLeftStrip && activeToolbarPanel.HasViewportBottomBar;
    const float leftStripW = showLeftStrip ? 40.0f : 0.0f;
    const float bottomBarH = showBottomBar ? 36.0f : 0.0f;
    const float mainRowH = std::max(1.0f, contentAvail.y - bottomBarH);

    if (showLeftStrip) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, Kite::EditorTheme::BgVoid);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5.0f, 6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 5.0f));
        if (ImGui::BeginChild("##ViewportLeftToolStrip", ImVec2(leftStripW, mainRowH), false,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 wMin = ImGui::GetWindowPos();
            const ImVec2 wMax(wMin.x + ImGui::GetWindowSize().x, wMin.y + ImGui::GetWindowSize().y);
            dl->AddLine(ImVec2(wMax.x - 1.0f, wMin.y), ImVec2(wMax.x - 1.0f, wMax.y),
                        Kite::EditorTheme::ToU32(Kite::EditorTheme::BorderSubtle), 1.0f);

            const Kite::u64 revBeforeStrip = m_SceneHistory.GetWorkingRevision();
            m_PluginSession->RuntimeServices().DrawRegisteredEditorPanel(
                activeToolbarPanel.PanelId.c_str(), sceneIdForToolbars, selUUIDForToolbars, false);
            if (m_SceneHistory.GetWorkingRevision() != revBeforeStrip) {
                UpdateWindowTitle();
            }
            if (m_PluginSession->RuntimeServices().GetActiveViewportModePanelId().empty() &&
                selUUIDForToolbars != 0ull) {
                m_SuppressedContextualModeEntityUUID = selUUIDForToolbars;
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 0.0f);
    }

    ImVec2 viewportSize(std::max(1.0f, contentAvail.x - leftStripW), mainRowH);
    const Kite::u32 desiredWidth = static_cast<Kite::u32>(viewportSize.x);
    const Kite::u32 desiredHeight = static_cast<Kite::u32>(viewportSize.y);
    if (desiredWidth > 0u && desiredHeight > 0u &&
        (m_ViewportWidth != desiredWidth || m_ViewportHeight != desiredHeight)) {
        // Defer viewport target reallocation to the next UpdateSceneViewportRender so
        // the current frame keeps displaying the last rendered scene without flashing black.
        m_PendingViewportWidth = desiredWidth;
        m_PendingViewportHeight = desiredHeight;
    } else {
        m_PendingViewportWidth = 0;
        m_PendingViewportHeight = 0;
    }

    if (m_RHIViewport && m_RHIViewport->IsValid()) {
        glm::vec2 uv0 = m_RHIViewport->GetUV0();
        glm::vec2 uv1 = m_RHIViewport->GetUV1();
        ImGui::Image((ImTextureID)(intptr_t)m_RHIViewport->GetImTextureID(),
                     viewportSize, ImVec2(uv0.x, uv0.y), ImVec2(uv1.x, uv1.y));
    } else {
        ImGui::Dummy(viewportSize);
    }

    ImVec2 viewportMin = ImGui::GetItemRectMin();
    ImVec2 viewportMax = ImGui::GetItemRectMax();
    ImVec2 viewportBounds = ImGui::GetItemRectSize();

    const ImVec2 mousePosNow = ImGui::GetMousePos();
    auto pointInHudRect = [&](const ImVec4& rect) {
        return rect.z > rect.x && rect.w > rect.y &&
               mousePosNow.x >= rect.x && mousePosNow.x <= rect.z &&
               mousePosNow.y >= rect.y && mousePosNow.y <= rect.w;
    };
    const bool inViewportImage =
        mousePosNow.x >= viewportMin.x && mousePosNow.x <= viewportMax.x &&
        mousePosNow.y >= viewportMin.y && mousePosNow.y <= viewportMax.y;
    const bool overViewportHud = !inViewportImage ||
                                 pointInHudRect(m_ViewportHudLeftRect) ||
                                 pointInHudRect(m_ViewportHudRightRect) ||
                                 pointInHudRect(m_ViewportHudPilotRect) ||
                                 pointInHudRect(m_ViewportHudPerfRect) ||
                                 pointInHudRect(m_CameraPiPRect) ||
                                 ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);

    m_ViewportFocused = ImGui::IsWindowFocused();
    m_ViewportHovered = ImGui::IsWindowHovered() && !overViewportHud;
    Kite::Input::SetViewportHovered(m_ViewportHovered);

    // Deterministic Viewport Input Capture Priority:
    // 1. Active Tool Capture > 2. Camera Orbit/Pan > 3. ImGuizmo > 4. RHIObjectPicker
    m_ActivePluginToolCapturedViewport = false;
    if (m_PluginSession && m_Scene) {
        m_PluginSession->RuntimeServices().SetSceneTransactionHistory(m_Scene->GetInstanceId(), &m_SceneHistory);
        if (m_CameraController && m_SceneState == SceneState::Edit && !WorkFrozen() && !Is2DViewMode() &&
            viewportBounds.x > 0.0f && viewportBounds.y > 0.0f) {
            const float localMouseX = mousePosNow.x - viewportMin.x;
            const float localMouseY = mousePosNow.y - viewportMin.y;
            const float ndcX = (2.0f * (localMouseX / viewportBounds.x)) - 1.0f;
            const float ndcY = 1.0f - (2.0f * (localMouseY / viewportBounds.y));
            const glm::mat4 invVP = glm::inverse(m_CameraController->GetCamera().GetViewProjectionMatrix());
            glm::vec4 nearWorld = invVP * glm::vec4(ndcX, ndcY, -1.0f, 1.0f);
            glm::vec4 farWorld = invVP * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
            if (std::abs(nearWorld.w) > 1e-6f) nearWorld /= nearWorld.w;
            if (std::abs(farWorld.w) > 1e-6f) farWorld /= farWorld.w;
            const glm::vec3 rayOrigin = glm::vec3(nearWorld);
            const glm::vec3 rayDelta = glm::vec3(farWorld - nearWorld);
            const float rayDeltaLen = glm::length(rayDelta);
            const glm::vec3 rayDir = (std::isfinite(rayDeltaLen) && rayDeltaLen > 1e-6f)
                ? (rayDelta / rayDeltaLen)
                : glm::vec3(0.0f, 0.0f, -1.0f);

            Kite::SDK::ViewportMouseStatePOD mouseState{};
            mouseState.StructSize = sizeof(Kite::SDK::ViewportMouseStatePOD);
            mouseState.ViewportX = localMouseX;
            mouseState.ViewportY = localMouseY;
            mouseState.ViewportWidth = viewportBounds.x;
            mouseState.ViewportHeight = viewportBounds.y;
            mouseState.RayOrigin[0] = rayOrigin.x;
            mouseState.RayOrigin[1] = rayOrigin.y;
            mouseState.RayOrigin[2] = rayOrigin.z;
            mouseState.RayDirection[0] = rayDir.x;
            mouseState.RayDirection[1] = rayDir.y;
            mouseState.RayDirection[2] = rayDir.z;
            mouseState.MouseWheelDelta = ImGui::GetIO().MouseWheel;
            mouseState.LeftDown = Kite::Input::IsMouseButtonPressed(Kite::MouseCode::ButtonLeft) ? 1u : 0u;
            mouseState.LeftPressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left) ? 1u : 0u;
            mouseState.LeftReleased = ImGui::IsMouseReleased(ImGuiMouseButton_Left) ? 1u : 0u;
            mouseState.RightDown = Kite::Input::IsMouseButtonPressed(Kite::MouseCode::ButtonRight) ? 1u : 0u;
            mouseState.MiddleDown = Kite::Input::IsMouseButtonPressed(Kite::MouseCode::ButtonMiddle) ? 1u : 0u;
            mouseState.ShiftHeld = (Kite::Input::IsKeyPressed(Kite::KeyCode::LeftShift) || Kite::Input::IsKeyPressed(Kite::KeyCode::RightShift)) ? 1u : 0u;
            mouseState.CtrlHeld = (Kite::Input::IsKeyPressed(Kite::KeyCode::LeftControl) || Kite::Input::IsKeyPressed(Kite::KeyCode::RightControl)) ? 1u : 0u;
            mouseState.AltHeld = (Kite::Input::IsKeyPressed(Kite::KeyCode::LeftAlt) || Kite::Input::IsKeyPressed(Kite::KeyCode::RightAlt)) ? 1u : 0u;
            mouseState.Hovered = m_ViewportHovered ? 1u : 0u;
            if (!ImGui::GetIO().WantTextInput) {
                if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
                    mouseState.KeyFlags |= Kite::SDK::kViewportKeyFlagDeletePressed;
                }
                if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                    mouseState.KeyFlags |= Kite::SDK::kViewportKeyFlagEscapePressed;
                }
                if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket)) {
                    mouseState.KeyFlags |= Kite::SDK::kViewportKeyFlagBracketLeftPressed;
                }
                if (ImGui::IsKeyPressed(ImGuiKey_RightBracket)) {
                    mouseState.KeyFlags |= Kite::SDK::kViewportKeyFlagBracketRightPressed;
                }
            }

            const auto selEnt = m_SceneHierarchyPanel.GetSelectedEntity();
            const std::uint64_t selectedUUID = selEnt ? static_cast<std::uint64_t>(selEnt.GetUUID()) : 0ull;
            const std::uint64_t sceneId = m_Scene->GetInstanceId();

            const glm::mat4& gizView = m_CameraController->GetCamera().GetViewMatrix();
            const glm::mat4& gizProj = m_CameraController->GetCamera().GetProjectionMatrixZO();
            m_PluginSession->EditorServices().SetViewportGizmoContext(
                glm::value_ptr(gizView), glm::value_ptr(gizProj),
                viewportMin.x, viewportMin.y, viewportBounds.x, viewportBounds.y, true);

            const bool toolWantsCapture = m_PluginSession->RuntimeServices().QueryViewportToolCapture(sceneId, selectedUUID, mouseState);
            const bool cameraNavActive = (mouseState.AltHeld != 0u) || (mouseState.RightDown != 0u) || (mouseState.MiddleDown != 0u);
            const bool allowToolInput = toolWantsCapture || (m_ViewportHovered && !m_PlayUIConsumedMouse && !cameraNavActive);
            bool toolConsumedInput = false;
            const Kite::u64 revBeforeTool = m_SceneHistory.GetWorkingRevision();
            m_PluginSession->RuntimeServices().DispatchViewportToolFrame(sceneId, selectedUUID, mouseState, allowToolInput, &toolConsumedInput);
            m_PluginSession->EditorServices().SetViewportGizmoContext(nullptr, nullptr, 0.0f, 0.0f, 0.0f, 0.0f, false);
            if (m_SceneHistory.GetWorkingRevision() != revBeforeTool) {
                UpdateWindowTitle();
            }
            m_ActivePluginToolCapturedViewport = toolWantsCapture || toolConsumedInput;
        }
    }

    // Viewport Mouse-Wheel (2D Ortho Zoom, 3D RMB+Wheel Fly Speed, or 3D Dolly)
    if (m_ViewportHovered && m_CameraController && !m_ActivePluginToolCapturedViewport) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f) {
            if (m_CameraController->Is2DMode()) {
                const float zoomFactor = (wheel > 0.0f) ? 0.88f : 1.14f;
                m_CameraController->SetOrthographicSize(std::clamp(m_CameraController->GetOrthographicSize() * zoomFactor, 1.0f, 2000.0f));
            } else if (Kite::Input::IsMouseButtonPressed(Kite::MouseCode::ButtonRight)) {
                m_CameraController->AdjustMoveSpeedByScroll(wheel);
            } else {
                m_CameraController->DollyByScroll(wheel);
            }
        }
    }



    // Drag & Drop Target: Drag 3D models (.obj) from Content Browser into Viewport to instantiate
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
            const char* pathStr = static_cast<const char*>(payload->Data);
            std::filesystem::path assetPath(pathStr);
            std::string ext = Kite::PathToUtf8(assetPath.extension());
            std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });

            if (ext == ".kitescene" || ext == ".scene") {
                OpenScene(assetPath);
            } else if (Kite::IsSpawnableSceneAsset(assetPath)) {
                glm::vec3 spawnPos(0.0f, 0.0f, 0.0f);
                ImVec2 mousePos = ImGui::GetMousePos();
                float mouseX = mousePos.x - viewportMin.x;
                float mouseY = mousePos.y - viewportMin.y;

                if (mouseX >= 0.0f && mouseX < viewportBounds.x && mouseY >= 0.0f && mouseY < viewportBounds.y) {
                    float ndcX = (2.0f * (mouseX / viewportBounds.x)) - 1.0f;
                    float ndcY = 1.0f - (2.0f * (mouseY / viewportBounds.y));

                    glm::mat4 invVP = glm::inverse(m_CameraController->GetCamera().GetViewProjectionMatrix());
                    glm::vec4 nearPointNDC(ndcX, ndcY, -1.0f, 1.0f);
                    glm::vec4 farPointNDC(ndcX, ndcY, 1.0f, 1.0f);

                    glm::vec4 nearW = invVP * nearPointNDC;
                    glm::vec4 farW = invVP * farPointNDC;
                    if (std::abs(nearW.w) > 1e-6f) nearW /= nearW.w;
                    if (std::abs(farW.w) > 1e-6f) farW /= farW.w;

                    glm::vec3 rayOrigin = glm::vec3(nearW);
                    glm::vec3 rayDir = glm::normalize(glm::vec3(farW - nearW));

                    Kite::RayCastHit hit;
                    if (m_PhysicsScene && m_PhysicsScene->CastRay(rayOrigin, rayDir, 500.0f, hit)) {
                        spawnPos = hit.Position;
                    } else {
                        if (std::abs(rayDir.y) > 1e-4f) {
                            float t = -rayOrigin.y / rayDir.y;
                            if (t > 0.0f && t < 150.0f) {
                                spawnPos = rayOrigin + rayDir * t;
                            } else {
                                spawnPos = rayOrigin + rayDir * 10.0f;
                            }
                        } else {
                            spawnPos = rayOrigin + rayDir * 10.0f;
                        }
                    }
                }

                const auto spawnRes = Kite::InstantiateSceneAsset(
                    *m_Scene, m_PhysicsScene.get(), assetPath, spawnPos, &m_SerializerContext, "Viewport");
                if (spawnRes.SpawnedEntity) {
                    m_SceneHierarchyPanel.SetSelectedEntity(spawnRes.SpawnedEntity);
                }
            } else if (ext == ".kiteasset" ||
                       ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".hdr") {
                // Determine target entity under cursor via Physics Raycast or Mesh OBB
                ImVec2 mousePos = ImGui::GetMousePos();
                float mouseX = mousePos.x - viewportMin.x;
                float mouseY = mousePos.y - viewportMin.y;

                Kite::Entity hitEntity;
                if (mouseX >= 0.0f && mouseX < viewportBounds.x && mouseY >= 0.0f && mouseY < viewportBounds.y) {
                    float ndcX = (2.0f * (mouseX / viewportBounds.x)) - 1.0f;
                    float ndcY = 1.0f - (2.0f * (mouseY / viewportBounds.y));

                    glm::mat4 invVP = glm::inverse(m_CameraController->GetCamera().GetViewProjectionMatrix());
                    glm::vec4 nearW = invVP * glm::vec4(ndcX, ndcY, -1.0f, 1.0f);
                    glm::vec4 farW = invVP * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
                    if (std::abs(nearW.w) > 1e-6f) nearW /= nearW.w;
                    if (std::abs(farW.w) > 1e-6f) farW /= farW.w;

                    glm::vec3 rayOrigin = glm::vec3(nearW);
                    glm::vec3 rayDir = glm::normalize(glm::vec3(farW - nearW));

                    Kite::RayCastHit hit;
                    if (m_PhysicsScene && m_PhysicsScene->CastRay(rayOrigin, rayDir, 500.0f, hit)) {
                        hitEntity = m_Scene->FindEntityByBodyID(hit.HitBodyID);
                    }

                    if (!hitEntity) {
                        float closestDist = 100000.0f;
                        auto meshView = m_Scene->GetRegistry().view<Kite::TransformComponent, Kite::MeshInstance3D>();
                        for (auto entityID : meshView) {
                            Kite::Entity candidate(entityID, m_Scene.get());
                            glm::mat4 worldTransform = candidate.GetWorldTransform();
                            glm::mat4 invTransform = glm::inverse(worldTransform);
                            glm::vec3 localOrigin = glm::vec3(invTransform * glm::vec4(rayOrigin, 1.0f));
                            glm::vec3 localDir = glm::vec3(invTransform * glm::vec4(rayDir, 0.0f));
                            float localDirLen = glm::length(localDir);
                            if (localDirLen < 1e-6f) continue;
                            localDir /= localDirLen;
                            glm::vec3 boxMin(-0.5f), boxMax(0.5f);
                            glm::vec3 invD = 1.0f / localDir;
                            glm::vec3 t0 = (boxMin - localOrigin) * invD;
                            glm::vec3 t1 = (boxMax - localOrigin) * invD;
                            glm::vec3 tmin = glm::min(t0, t1);
                            glm::vec3 tmax = glm::max(t0, t1);
                            float tEnter = glm::max(glm::max(tmin.x, tmin.y), tmin.z);
                            float tExit = glm::min(glm::min(tmax.x, tmax.y), tmax.z);
                            if (tEnter <= tExit && tExit >= 0.0f) {
                                float hitLocalT = (tEnter >= 0.0f) ? tEnter : tExit;
                                glm::vec3 worldHitPoint = glm::vec3(worldTransform * glm::vec4(localOrigin + localDir * hitLocalT, 1.0f));
                                float dist = glm::length(worldHitPoint - rayOrigin);
                                if (dist < closestDist) {
                                    closestDist = dist;
                                    hitEntity = candidate;
                                }
                            }
                        }
                    }
                }

                if (!hitEntity && m_SceneHierarchyPanel.GetSelectedEntity()) {
                    hitEntity = m_SceneHierarchyPanel.GetSelectedEntity();
                }

                bool isTexture = false;
                std::string textureSourcePath;
                std::string textureType = "Color";

                if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".hdr") {
                    isTexture = true;
                    auto desc = Kite::TextureDescriptor::CreateFromImageFile(assetPath, Kite::FileSystem::GetAssetDirectory());
                    textureSourcePath = desc.Source;
                    textureType = desc.Type;
                } else if (ext == ".kiteasset") {
                    Kite::AssetKind kind = Kite::AssetDSL::PeekAssetKindFromFile(Kite::PathToUtf8(assetPath));
                    if (kind == Kite::AssetKind::Texture) {
                        isTexture = true;
                        Kite::TextureDescriptor desc;
                        if (Kite::TextureDescriptor::Load(Kite::PathToUtf8(assetPath), desc)) {
                            textureSourcePath = desc.Source;
                            textureType = desc.Type;
                        }
                    }
                }

                if (isTexture) {
                    if (hitEntity) {
                        if (!hitEntity.HasComponent<Kite::MaterialComponent>()) {
                            hitEntity.AddComponent<Kite::MaterialComponent>();
                        }
                        auto& mc = hitEntity.GetComponent<Kite::MaterialComponent>();
                        if (textureType == "NormalMap") {
                            mc.NormalPath = textureSourcePath;
                            mc.UseNormalMap = true;
                            if (mc.MaterialAsset) { mc.MaterialAsset->SetNormalPath(textureSourcePath); mc.MaterialAsset->SetUseNormalMap(true); }
                            if (mc.RHIMaterialAsset) { mc.RHIMaterialAsset->GetDesc().NormalPath = textureSourcePath; }
                        } else if (textureType == "Data") {
                            mc.RoughnessPath = textureSourcePath;
                            mc.UseRoughnessMap = true;
                            if (mc.MaterialAsset) { mc.MaterialAsset->SetRoughnessPath(textureSourcePath); }
                            if (mc.RHIMaterialAsset) { mc.RHIMaterialAsset->GetDesc().RoughnessPath = textureSourcePath; }
                        } else {
                            mc.AlbedoPath = textureSourcePath;
                            mc.UseAlbedoMap = true;
                            if (mc.MaterialAsset) { mc.MaterialAsset->SetAlbedoPath(textureSourcePath); mc.MaterialAsset->SetUseAlbedoMap(true); }
                            if (mc.RHIMaterialAsset) { mc.RHIMaterialAsset->GetDesc().AlbedoPath = textureSourcePath; }
                        }
                        m_SceneHierarchyPanel.SetSelectedEntity(hitEntity);
                        KITE_INFO("Applied Texture '{0}' ({1}) onto Entity '{2}'",
                            Kite::PathToUtf8(assetPath.filename()), textureType, hitEntity.GetName());
                    } else {
                        m_SceneHierarchyPanel.SetSelectedAsset(assetPath);
                    }
                } else {
                    // Material assignment (Flat vs Graph discrimination — never invoke Material::Load on Graph)
                    if (Kite::MaterialGraphSession::InspectMaterialAssetFile(assetPath) == Kite::MaterialAssetFormat::Graph) {
                        if (hitEntity) {
                            if (!hitEntity.HasComponent<Kite::MaterialComponent>()) {
                                hitEntity.AddComponent<Kite::MaterialComponent>();
                            }
                            auto& mc = hitEntity.GetComponent<Kite::MaterialComponent>();
                            if (Kite::SceneHierarchyPanel::ApplyMaterialAssetToComponent(assetPath, mc)) {
                                m_SceneHierarchyPanel.SetSelectedEntity(hitEntity);
                                KITE_INFO("Applied Material Graph '{0}' onto Entity '{1}' (Handle: {2})",
                                    Kite::PathToUtf8(assetPath.stem()), hitEntity.GetName(), (uint64_t)mc.MaterialHandle);
                            }
                        } else {
                            m_SceneHierarchyPanel.SetSelectedAsset(assetPath);
                        }
                    } else {
                        Kite::UUID matUUID = Kite::AssetManager::GetAssetUUID(assetPath);
                        auto matAsset = Kite::MaterialCache::GetMaterial(assetPath);
                        if (hitEntity) {
                            if (!hitEntity.HasComponent<Kite::MaterialComponent>()) {
                                hitEntity.AddComponent<Kite::MaterialComponent>();
                            }
                            auto& mc = hitEntity.GetComponent<Kite::MaterialComponent>();
                            mc.AssetPath = Kite::PathToUtf8(assetPath);
                            if (matAsset) {
                                mc.SetAsset(matUUID, matAsset);
                            }
                            auto rhiMat = std::make_shared<Kite::RHI::RHIMaterial>();
                            if (rhiMat->Load(assetPath)) {
                                mc.RHIMaterialAsset = rhiMat;
                            }
                            m_SceneHierarchyPanel.SetSelectedEntity(hitEntity);
                            KITE_INFO("Applied Material Asset '{0}' onto Entity '{1}' (Handle: {2})",
                                Kite::PathToUtf8(assetPath.stem()), hitEntity.GetName(), (uint64_t)matUUID);
                        } else {
                            m_SceneHierarchyPanel.SetSelectedAsset(assetPath);
                        }
                    }
                }
            } else if (ext == ".hpp" || ext == ".cpp") {
                // Drop Script into Viewport onto an Entity under the cursor
                std::string scriptName = Kite::ScriptRegistry::ResolveScriptNameFromSourceFile(assetPath);
                if (Kite::ScriptRegistry::Has(scriptName)) {
                    ImVec2 mousePos = ImGui::GetMousePos();
                    float mouseX = mousePos.x - viewportMin.x;
                    float mouseY = mousePos.y - viewportMin.y;

                    Kite::Entity hitEntity;
                    if (mouseX >= 0.0f && mouseX < viewportBounds.x && mouseY >= 0.0f && mouseY < viewportBounds.y) {
                        float ndcX = (2.0f * (mouseX / viewportBounds.x)) - 1.0f;
                        float ndcY = 1.0f - (2.0f * (mouseY / viewportBounds.y));

                        glm::mat4 invVP = glm::inverse(m_CameraController->GetCamera().GetViewProjectionMatrix());
                        glm::vec4 nearW = invVP * glm::vec4(ndcX, ndcY, -1.0f, 1.0f);
                        glm::vec4 farW = invVP * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
                        if (std::abs(nearW.w) > 1e-6f) nearW /= nearW.w;
                        if (std::abs(farW.w) > 1e-6f) farW /= farW.w;

                        glm::vec3 rayOrigin = glm::vec3(nearW);
                        glm::vec3 rayDir = glm::normalize(glm::vec3(farW - nearW));

                        Kite::RayCastHit hit;
                        if (m_PhysicsScene && m_PhysicsScene->CastRay(rayOrigin, rayDir, 500.0f, hit)) {
                            hitEntity = m_Scene->FindEntityByBodyID(hit.HitBodyID);
                        }
                    }

                    if (!hitEntity) {
                        hitEntity = m_SceneHierarchyPanel.GetSelectedEntity();
                    }

                    if (hitEntity) {
                        if (!hitEntity.HasComponent<Kite::ScriptStackComponent>()) {
                            hitEntity.AddComponent<Kite::ScriptStackComponent>();
                        }
                        if (Kite::ScriptRegistry::BindByName(hitEntity, scriptName)) {
                            m_SceneHierarchyPanel.SetSelectedEntity(hitEntity);
                            KITE_INFO("Attached Script '{0}' onto Entity '{1}'", scriptName, hitEntity.GetName());
                        }
                    }
                }
            }
        }

        // Drop Stock UI Widget into Viewport Canvas -> open/route into Studio Session (M18-B1)
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(Kite::UIPalettePanel::DRAG_DROP_PAYLOAD_ID)) {
            const char* widgetTypeName = static_cast<const char*>(payload->Data);
            if (widgetTypeName && m_Scene) {
                Kite::Entity canvasEntity = Kite::UIPalettePanel::GetOrCreateCanvasEntity(m_Scene.get());
                if (canvasEntity && canvasEntity.HasComponent<Kite::UICanvasComponent>()) {
                    auto& canvasComp = canvasEntity.GetComponent<Kite::UICanvasComponent>();
                    glm::vec2 refRes(1920.0f, 1080.0f);
                    Kite::UICanvasScaleMode scaleMode = Kite::UICanvasScaleMode::ScaleWithScreenSize;
                    float matchWH = 0.5f;
                    if (canvasComp.Definition) {
                        if (const auto* rootDef = canvasComp.Definition->FindNode(canvasComp.Definition->RootUID)) {
                            refRes = rootDef->ReferenceResolution;
                            scaleMode = rootDef->ScaleMode;
                            matchWH = rootDef->MatchWidthOrHeight;
                        }
                    } else if (canvasComp.Document && canvasComp.Document->GetRootNode()) {
                        if (const auto* rootCanvas = dynamic_cast<const Kite::UICanvasNode*>(canvasComp.Document->GetRootNode())) {
                            refRes = rootCanvas->ReferenceResolution;
                        }
                    }

                    const Kite::UICanvasMapping sceneMap = Kite::UICanvasMapping::Build({
                        .ReferenceResolution = refRes,
                        .ScaleMode = scaleMode,
                        .MatchWidthOrHeight = matchWH,
                        .ViewportOrigin = { viewportMin.x, viewportMin.y },
                        .ViewportSize = { viewportBounds.x, viewportBounds.y },
                        .DPIScale = 1.0f
                    });
                    const ImVec2 mousePos = ImGui::GetMousePos();
                    const glm::vec2 canvasPos = sceneMap.ViewportToLogical({ mousePos.x, mousePos.y });

                    if (!canvasComp.AssetPath.empty()) {
                        const auto resolvedPath = Kite::FileSystem::ResolveAssetPath(Kite::PathFromUtf8(canvasComp.AssetPath));
                        if (std::filesystem::exists(resolvedPath)) {
                            OpenUICanvasDesigner(resolvedPath);
                        } else {
                            AcquireTargetCanvasStudioTab();
                        }
                    } else {
                        AcquireTargetCanvasStudioTab();
                    }

                    auto& canvasPanel = GetCanvasDesignerPanel();
                    auto& studioSession = canvasPanel.GetSession();
                    const Kite::UINodeUID rootUID = studioSession.Document().RootUID;
                    const Kite::UINodeUID spawnedUID = Kite::UIPalettePanel::SpawnWidgetByNameInSession(
                        studioSession,
                        widgetTypeName,
                        rootUID,
                        canvasPos,
                        { 0.0f, 0.0f, sceneMap.LogicalSize.x, sceneMap.LogicalSize.y }
                    );
                    if (spawnedUID != Kite::kInvalidNodeUID) {
                        canvasPanel.SelectNode(spawnedUID);
                        canvasPanel.SetOpen(true);
                        m_SceneHierarchyPanel.SetSelectedEntity(canvasEntity);
                        KITE_INFO("Routed UI Widget '{0}' into Canvas Studio Tab at ({1:.1f}, {2:.1f})",
                            widgetTypeName, canvasPos.x, canvasPos.y);
                    }
                }
            }
        }
        ImGui::EndDragDropTarget();
    }

    // Configure ImGuizmo rendering bounds
    ImGuizmo::SetDrawlist();
    ImGuizmo::SetRect(viewportMin.x, viewportMin.y, viewportBounds.x, viewportBounds.y);

    const glm::mat4& cameraView = m_CameraController->GetCamera().GetViewMatrix();
    const glm::mat4& cameraProj = m_CameraController->GetCamera().GetProjectionMatrixZO();

    // 1. 3D Transform Gizmo Manipulation for Selected Entity (Active in Edit & Pause modes, suppressed in 2D mode, while piloting selected, or during active plugin viewport mode)
    if (m_SceneState != SceneState::Play && !Is2DViewMode() &&
        !m_ActivePluginToolCapturedViewport && !hasAnyActiveViewportMode) {
        auto selectedEntity = m_SceneHierarchyPanel.GetSelectedEntity();
        if (IsPilotingEntity(selectedEntity)) {
            selectedEntity = {};
        }
        if (selectedEntity && selectedEntity.HasComponent<Kite::TransformComponent>() && m_GizmoType != -1) {
            auto& tc = selectedEntity.GetComponent<Kite::TransformComponent>();
            glm::mat4 worldTransform = m_Scene->GetWorldTransform(selectedEntity);
            glm::mat4 transform = worldTransform;

            ImGuizmo::MODE mode = m_GizmoModeLocal ? ImGuizmo::MODE::LOCAL : ImGuizmo::MODE::WORLD;
            if (m_GizmoType == ImGuizmo::OPERATION::SCALE) {
                mode = ImGuizmo::MODE::LOCAL;
            }

            float snapValues[3] = { 0.0f, 0.0f, 0.0f };
            if (m_SnapEnabled) {
                if (m_GizmoType == ImGuizmo::OPERATION::TRANSLATE) {
                    snapValues[0] = snapValues[1] = snapValues[2] = m_SnapTranslation;
                } else if (m_GizmoType == ImGuizmo::OPERATION::ROTATE) {
                    snapValues[0] = snapValues[1] = snapValues[2] = m_SnapRotation;
                } else if (m_GizmoType == ImGuizmo::OPERATION::SCALE) {
                    snapValues[0] = snapValues[1] = snapValues[2] = m_SnapScale;
                }
            }

            if (m_SceneState == SceneState::Edit && ImGuizmo::IsUsing() && !m_GizmoTransactionActive && selectedEntity) {
                m_SceneHistory.BeginEntityTransaction(
                    *m_Scene,
                    selectedEntity,
                    "Transform Gizmo",
                    std::to_string(static_cast<Kite::u64>(selectedEntity.GetUUID())) + "|TransformComponent|Gizmo",
                    m_PhysicsScene.get(),
                    &m_SerializerContext);
                m_GizmoTransactionActive = true;
            }

            if (ImGuizmo::Manipulate(
                    glm::value_ptr(cameraView),
                    glm::value_ptr(cameraProj),
                    static_cast<ImGuizmo::OPERATION>(m_GizmoType),
                    mode,
                    glm::value_ptr(transform),
                    nullptr,
                    m_SnapEnabled ? snapValues : nullptr
                )) {
                if (m_SceneState == SceneState::Edit && !m_GizmoTransactionActive && selectedEntity) {
                    m_SceneHistory.BeginEntityTransaction(
                        *m_Scene,
                        selectedEntity,
                        "Transform Gizmo",
                        std::to_string(static_cast<Kite::u64>(selectedEntity.GetUUID())) + "|TransformComponent|Gizmo",
                        m_PhysicsScene.get(),
                        &m_SerializerContext);
                    m_GizmoTransactionActive = true;
                }
                if (selectedEntity.HasComponent<Kite::HierarchyComponent>() &&
                    selectedEntity.GetComponent<Kite::HierarchyComponent>().InheritTransform &&
                    selectedEntity.GetComponent<Kite::HierarchyComponent>().Parent != entt::null &&
                    m_Scene->GetRegistry().valid(selectedEntity.GetComponent<Kite::HierarchyComponent>().Parent)) {

                    entt::entity parentID = selectedEntity.GetComponent<Kite::HierarchyComponent>().Parent;
                    glm::mat4 parentWorld = m_Scene->GetWorldTransform(parentID);
                    glm::mat4 localMat = glm::inverse(parentWorld) * transform;

                    float translation[3], rotation[3], scale[3];
                    ImGuizmo::DecomposeMatrixToComponents(glm::value_ptr(localMat), translation, rotation, scale);
                    tc.Translation = glm::vec3(translation[0], translation[1], translation[2]);
                    tc.Rotation = glm::quat(glm::radians(glm::vec3(rotation[0], rotation[1], rotation[2])));
                    tc.Scale = glm::vec3(scale[0], scale[1], scale[2]);
                } else {
                    float translation[3], rotation[3], scale[3];
                    ImGuizmo::DecomposeMatrixToComponents(glm::value_ptr(transform), translation, rotation, scale);
                    tc.Translation = glm::vec3(translation[0], translation[1], translation[2]);
                    tc.Rotation = glm::quat(glm::radians(glm::vec3(rotation[0], rotation[1], rotation[2])));
                    tc.Scale = glm::vec3(scale[0], scale[1], scale[2]);
                }

                selectedEntity.RecomputeWorldTransform();
                if ((m_GizmoType == ImGuizmo::OPERATION::ROTATE || m_GizmoType == ImGuizmo::OPERATION::UNIVERSAL) &&
                    selectedEntity.HasComponent<Kite::DirectionalLightComponent>()) {
                    selectedEntity.GetComponent<Kite::DirectionalLightComponent>().DirectionMode =
                        Kite::SunDirectionMode::TransformRotation;
                    Kite::SceneHierarchyPanel::SyncDirectionalLightAnglesFromTransform(selectedEntity);
                }

                // Real-time synchronization with Jolt Physics bodies
                if (selectedEntity.HasComponent<Kite::RigidBody3D>() && m_PhysicsScene) {
                    auto& rb = selectedEntity.GetComponent<Kite::RigidBody3D>();
                    if (!rb.RuntimeBodyID.IsInvalid() && m_PhysicsScene->IsBodyValid(rb.RuntimeBodyID)) {
                        const bool isDynamic = m_PhysicsScene->IsBodyDynamic(rb.RuntimeBodyID);
                        m_PhysicsScene->SetBodyPositionAndRotation(rb.RuntimeBodyID, tc.Translation, tc.Rotation, isDynamic);
                        if (isDynamic) {
                            m_PhysicsScene->SetLinearVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                            m_PhysicsScene->SetAngularVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                        }
                    }
                }
            }
            if (m_GizmoTransactionActive && (!ImGuizmo::IsUsing() || m_SceneState != SceneState::Edit)) {
                if (m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false)) {
                    UpdateWindowTitle();
                }
                m_GizmoTransactionActive = false;
            }
        }
    }

    // 2. 3D Audio Source & Attenuation Radius Gizmos (Phase 27 Step 4)
    if (m_Scene && (m_SceneState != SceneState::Play || m_UseEditorCameraInPlay)) {
        auto selectedEntity = m_SceneHierarchyPanel.GetSelectedEntity();
        if (selectedEntity) {
            ImDrawList* drawList = ImGui::GetWindowDrawList();
            glm::mat4 viewProj = cameraProj * cameraView;

            auto ProjectWorldToScreen = [&](const glm::vec3& worldPos, ImVec2& outScreenPos) -> bool {
                glm::vec4 clip = viewProj * glm::vec4(worldPos, 1.0f);
                if (clip.w <= 0.001f) return false;
                glm::vec3 ndc = glm::vec3(clip) / clip.w;
                if (ndc.z < -1.0f || ndc.z > 1.0f) return false;
                outScreenPos.x = viewportMin.x + (ndc.x * 0.5f + 0.5f) * viewportBounds.x;
                outScreenPos.y = viewportMin.y + (-ndc.y * 0.5f + 0.5f) * viewportBounds.y;
                return true;
            };

            auto Draw3DAudioRadius = [&](const glm::vec3& center, float radius, ImU32 color, float thickness) {
                if (radius <= 0.05f) return;
                const int segments = 40;
                for (int plane = 0; plane < 3; ++plane) {
                    ImVec2 pts[segments + 1];
                    int validCount = 0;
                    bool anyBehind = false;
                    for (int i = 0; i <= segments; ++i) {
                        float a = (float)i / (float)segments * 6.283185307f;
                        glm::vec3 pt = center;
                        if (plane == 0) {
                            pt.x += cosf(a) * radius;
                            pt.z += sinf(a) * radius;
                        } else if (plane == 1) {
                            pt.x += cosf(a) * radius;
                            pt.y += sinf(a) * radius;
                        } else {
                            pt.y += cosf(a) * radius;
                            pt.z += sinf(a) * radius;
                        }
                        ImVec2 sp;
                        if (!ProjectWorldToScreen(pt, sp)) {
                            anyBehind = true;
                            break;
                        }
                        pts[validCount++] = sp;
                    }
                    if (!anyBehind && validCount > 1) {
                        drawList->AddPolyline(pts, validCount, color, 0, thickness);
                    }
                }
            };

            if (selectedEntity.HasComponent<Kite::AudioSourceComponent>()) {
                const auto& asc = selectedEntity.GetComponent<Kite::AudioSourceComponent>();
                if (asc.Spatialized) {
                    glm::mat4 worldMat = m_Scene->GetWorldTransform(selectedEntity);
                    glm::vec3 center = glm::vec3(worldMat[3]);
                    glm::vec3 forward = glm::normalize(glm::vec3(worldMat * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f)));

                    // Min Distance sphere (Cyan)
                    Draw3DAudioRadius(center, asc.MinDistance, IM_COL32(0, 230, 210, 210), 1.6f);
                    // Max Distance sphere (Amber Gold)
                    Draw3DAudioRadius(center, asc.MaxDistance, IM_COL32(255, 175, 45, 160), 1.2f);

                    // Directional Cone (if angles < 360)
                    if (asc.InnerAngle < 359.0f || asc.OuterAngle < 359.0f) {
                        float coneLength = glm::min(asc.MaxDistance, glm::max(asc.MinDistance * 3.0f, 6.0f));
                        glm::vec3 coneApex = center;
                        float outerRad = glm::radians(asc.OuterAngle * 0.5f);
                        float coneR = tanf(outerRad) * coneLength;

                        glm::vec3 right = glm::normalize(glm::vec3(worldMat * glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)));
                        glm::vec3 up = glm::normalize(glm::vec3(worldMat * glm::vec4(0.0f, 1.0f, 0.0f, 0.0f)));

                        glm::vec3 baseCenter = coneApex + forward * coneLength;
                        glm::vec3 conePts[4] = {
                            baseCenter + up * coneR,
                            baseCenter - up * coneR,
                            baseCenter + right * coneR,
                            baseCenter - right * coneR
                        };

                        ImVec2 apexScreen;
                        if (ProjectWorldToScreen(coneApex, apexScreen)) {
                            for (int i = 0; i < 4; ++i) {
                                ImVec2 baseScreen;
                                if (ProjectWorldToScreen(conePts[i], baseScreen)) {
                                    drawList->AddLine(apexScreen, baseScreen, IM_COL32(255, 215, 65, 180), 1.4f);
                                }
                            }
                        }
                    }

                    // Center Icon / Label Badge
                    ImVec2 centerScreen;
                    if (ProjectWorldToScreen(center, centerScreen)) {
                        drawList->AddCircleFilled(centerScreen, 5.0f, IM_COL32(0, 230, 210, 255));
                        drawList->AddCircle(centerScreen, 7.0f, IM_COL32(255, 255, 255, 200), 12, 1.2f);
                        std::string label = asc.AssetPath.empty()
                            ? "[3D Audio]"
                            : ("[Audio: " + std::filesystem::path(asc.AssetPath).filename().string() + "]");
                        drawList->AddText(ImVec2(centerScreen.x + 10.0f, centerScreen.y - 7.0f), IM_COL32(255, 255, 255, 230), label.c_str());
                    }
                }
            }


            // 4. Passive 2D Canvas Bounds Outline in Scene Viewport (M18-B1)
            if (selectedEntity.HasComponent<Kite::UICanvasComponent>()) {
                const auto& uic = selectedEntity.GetComponent<Kite::UICanvasComponent>();
                Kite::UICanvasMappingDesc mapDesc;
                if (uic.Definition) {
                    if (const auto* rootDef = uic.Definition->FindNode(uic.Definition->RootUID)) {
                        mapDesc.ReferenceResolution = rootDef->ReferenceResolution;
                        mapDesc.ScaleMode = rootDef->ScaleMode;
                        mapDesc.MatchWidthOrHeight = rootDef->MatchWidthOrHeight;
                    }
                } else if (uic.Document && uic.Document->GetRootNode()) {
                    if (const auto* rootCanvas = dynamic_cast<const Kite::UICanvasNode*>(uic.Document->GetRootNode())) {
                        mapDesc.ReferenceResolution = rootCanvas->ReferenceResolution;
                    }
                }
                mapDesc.ViewportOrigin = { viewportMin.x, viewportMin.y };
                mapDesc.ViewportSize = { viewportBounds.x, viewportBounds.y };
                mapDesc.DPIScale = 1.0f;
                m_Viewport2DGizmo.DrawCanvasBoundsOutline(Kite::UICanvasMapping::Build(mapDesc));
            }
        }
    }

    HandleViewportSunOrbit(viewportMin, viewportMax);

    // 5. Viewport Mouse Picking (Click on 3D meshes to select entity; suppressed during Alt+LMB Orbit, Ctrl+L sun orbit, or active plugin tool capture)
    const bool altOrbitHeld = Kite::Input::IsKeyPressed(Kite::KeyCode::LeftAlt) || Kite::Input::IsKeyPressed(Kite::KeyCode::RightAlt);
    if (m_ViewportHovered && !m_PlayUIConsumedMouse && !altOrbitHeld && !m_SunOrbitActive && !m_ActivePluginToolCapturedViewport && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        bool over2DGizmo = m_Viewport2DGizmo.IsOver() || m_Viewport2DGizmo.IsUsing();
        KITE_INFO("[PICK] Left click detected in Viewport. Hovered=true, IsOverGizmo={}, IsUsingGizmo={}, Over2DGizmo={}, RMBPressed={}",
            ImGuizmo::IsOver(), ImGuizmo::IsUsing(), over2DGizmo, Kite::Input::IsMouseButtonPressed(Kite::MouseCode::ButtonRight));
        if (!ImGuizmo::IsOver() && !ImGuizmo::IsUsing() && !over2DGizmo && !Kite::Input::IsMouseButtonPressed(Kite::MouseCode::ButtonRight)) {
            ImVec2 mousePos = ImGui::GetMousePos();
            float mouseX = mousePos.x - viewportMin.x;
            float mouseY = mousePos.y - viewportMin.y;

            if (mouseX >= 0.0f && mouseX < viewportBounds.x && mouseY >= 0.0f && mouseY < viewportBounds.y) {
                bool handledByGPU = false;
                auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext());
                if (rc && rc->IsAsyncWorkerActive() && m_Scene && Kite::RenderService::Get().CanPickEntity()) {
                    const uint32_t vpW = static_cast<uint32_t>(viewportBounds.x);
                    const uint32_t vpH = static_cast<uint32_t>(viewportBounds.y);
                    const uint32_t px = static_cast<uint32_t>(glm::clamp(mouseX, 0.0f, viewportBounds.x - 1.0f));
                    const uint32_t py = static_cast<uint32_t>(glm::clamp(mouseY, 0.0f, viewportBounds.y - 1.0f));
                    Kite::SceneExtractionOptions pickOpts;
                    pickOpts.CameraOverride = &m_CameraController->GetCamera();
                    pickOpts.UpdateTransforms = false;
                    pickOpts.FallbackAspectRatio = vpH > 0u ? (static_cast<float>(vpW) / static_cast<float>(vpH)) : (16.0f / 9.0f);
                    pickOpts.ResolveResources = false;
                    Kite::RenderWorld pickWorld;
                    Kite::ExtractRenderWorldInto(*m_Scene, pickWorld, pickOpts);
                    rc->QueueAsyncPick(std::move(pickWorld), m_CameraController->GetCamera(), vpW, vpH, px, py);
                    handledByGPU = true;
                } else if (Kite::RenderService::Get().CanPickEntity()) {
                    uint32_t px = static_cast<uint32_t>(glm::clamp(mouseX, 0.0f, viewportBounds.x - 1.0f));
                    uint32_t py = static_cast<uint32_t>(glm::clamp(mouseY, 0.0f, viewportBounds.y - 1.0f));
                    uint32_t pickedID = Kite::RenderService::Get().PickEntity(
                        m_Scene,
                        m_CameraController->GetCamera(),
                        static_cast<uint32_t>(viewportBounds.x),
                        static_cast<uint32_t>(viewportBounds.y),
                        px, py
                    );

                    if (pickedID != Kite::RHIObjectPicker::InvalidEntityID && m_Scene && m_Scene->GetRegistry().valid(static_cast<entt::entity>(pickedID))) {
                        Kite::Entity pickedEntity(static_cast<entt::entity>(pickedID), m_Scene.get());
                        std::string tag = pickedEntity.HasComponent<Kite::TagComponent>() ? pickedEntity.GetComponent<Kite::TagComponent>().Tag : "Unnamed";
                        KITE_INFO("[GPU PICK] Selected Entity ID: {}, Tag: '{}' at pixel ({}, {})", pickedID, tag, px, py);
                        m_SceneHierarchyPanel.SetSelectedEntity(pickedEntity);
                    } else {
                        KITE_INFO("[GPU PICK] Clicked empty space at pixel ({}, {}), clearing selection", px, py);
                        m_SceneHierarchyPanel.SetSelectedEntity({});
                    }
                    handledByGPU = true;
                }

                if (!handledByGPU) {
                    float ndcX = (2.0f * (mouseX / viewportBounds.x)) - 1.0f;
                float ndcY = 1.0f - (2.0f * (mouseY / viewportBounds.y));

                glm::mat4 invVP = glm::inverse(m_CameraController->GetCamera().GetViewProjectionMatrix());
                glm::vec4 nearPointNDC(ndcX, ndcY, -1.0f, 1.0f);
                glm::vec4 farPointNDC(ndcX, ndcY, 1.0f, 1.0f);

                glm::vec4 nearWorld = invVP * nearPointNDC;
                if (std::abs(nearWorld.w) > 1e-6f) nearWorld /= nearWorld.w;

                glm::vec4 farWorld = invVP * farPointNDC;
                if (std::abs(farWorld.w) > 1e-6f) farWorld /= farWorld.w;

                glm::vec3 rayOrigin = glm::vec3(nearWorld);
                glm::vec3 delta = glm::vec3(farWorld - nearWorld);
                if (glm::dot(delta, delta) > 1e-6f) {
                    glm::vec3 rayDir = glm::normalize(delta);

                    bool isFiniteRay = std::isfinite(rayOrigin.x) && std::isfinite(rayOrigin.y) && std::isfinite(rayOrigin.z) &&
                                       std::isfinite(rayDir.x) && std::isfinite(rayDir.y) && std::isfinite(rayDir.z);

                    if (isFiniteRay) {
                        KITE_INFO("[PICK] Raycast: origin=({:.2f}, {:.2f}, {:.2f}), dir=({:.2f}, {:.2f}, {:.2f})",
                            rayOrigin.x, rayOrigin.y, rayOrigin.z, rayDir.x, rayDir.y, rayDir.z);

                        Kite::Entity selectedHitEntity{};
                        float closestDist = 100000.0f;

                        // 1. Check Jolt Physics raycast first
                        Kite::RayCastHit hit;
                        if (m_PhysicsScene && m_PhysicsScene->CastRay(rayOrigin, rayDir, 1000.0f, hit)) {
                            Kite::Entity hitEntity = m_Scene->FindEntityByBodyID(hit.HitBodyID);
                            if (hitEntity) {
                                selectedHitEntity = hitEntity;
                                closestDist = hit.Distance;
                                KITE_INFO("[PICK] Physics Raycast HIT body ID: {}", hit.HitBodyID.GetIndexAndSequenceNumber());
                            }
                        }

                        // 2. Ray-OBB intersection test for MeshInstance3D entities (including pure visual primitives without physics)
                        auto meshView = m_Scene->GetRegistry().view<Kite::TransformComponent, Kite::MeshInstance3D>();
                        for (auto entityID : meshView) {
                            Kite::Entity candidate(entityID, m_Scene.get());
                            if (candidate == selectedHitEntity) continue;

                            glm::mat4 worldTransform = candidate.GetWorldTransform();
                            glm::mat4 invTransform = glm::inverse(worldTransform);

                            glm::vec3 localOrigin = glm::vec3(invTransform * glm::vec4(rayOrigin, 1.0f));
                            glm::vec3 localDir = glm::vec3(invTransform * glm::vec4(rayDir, 0.0f));
                            float localDirLen = glm::length(localDir);
                            if (localDirLen < 1e-6f) continue;
                            localDir /= localDirLen;

                            glm::vec3 boxMin(-0.5f);
                            glm::vec3 boxMax(0.5f);

                            // Give Plane mesh a small thickness in Y so it's easy to click
                            if (candidate.GetComponent<Kite::MeshInstance3D>().AssetPath == "builtin://plane") {
                                boxMin.y = -0.05f;
                                boxMax.y = 0.05f;
                            }

                            // Slab intersection test
                            glm::vec3 invD = 1.0f / localDir;
                            glm::vec3 t0 = (boxMin - localOrigin) * invD;
                            glm::vec3 t1 = (boxMax - localOrigin) * invD;
                            glm::vec3 tmin = glm::min(t0, t1);
                            glm::vec3 tmax = glm::max(t0, t1);
                            float tEnter = glm::max(glm::max(tmin.x, tmin.y), tmin.z);
                            float tExit = glm::min(glm::min(tmax.x, tmax.y), tmax.z);

                            if (tEnter <= tExit && tExit >= 0.0f) {
                                float hitLocalT = (tEnter >= 0.0f) ? tEnter : tExit;
                                glm::vec3 worldHitPoint = glm::vec3(worldTransform * glm::vec4(localOrigin + localDir * hitLocalT, 1.0f));
                                float dist = glm::length(worldHitPoint - rayOrigin);
                                if (dist < closestDist) {
                                    closestDist = dist;
                                    selectedHitEntity = candidate;
                                }
                            }
                        }

                        if (selectedHitEntity) {
                            std::string tag = selectedHitEntity.HasComponent<Kite::TagComponent>() ? selectedHitEntity.GetComponent<Kite::TagComponent>().Tag : "Unnamed";
                            KITE_INFO("[PICK] Selected Entity ID: {}, Tag: '{}' (dist={:.2f}m)", (uint32_t)selectedHitEntity, tag, closestDist);
                            m_SceneHierarchyPanel.SetSelectedEntity(selectedHitEntity);
                        } else {
                            KITE_INFO("[PICK] Raycast MISSED (empty space), clearing selection");
                            m_SceneHierarchyPanel.SetSelectedEntity({});
                        }
                    } else {
                        KITE_WARN("[PICK] Non-finite ray origin/dir calculated, skipping CastRay");
                    }
                }
                }
            }
        }
    }

    // Process interactive Canvas2D UI input during Play / Pause modes via shared SceneUISystem
    m_PlayUIConsumedMouse = false;
    if (m_Scene && (m_SceneState == SceneState::Play || m_SceneState == SceneState::Pause)) {
        const bool isDown = m_ViewportHovered && ImGui::IsMouseDown(ImGuiMouseButton_Left);
        const bool isJustPressed = isDown && !m_PrevPlayMouseDown;
        const bool isJustReleased = !isDown && m_PrevPlayMouseDown;
        m_PrevPlayMouseDown = isDown;

        const ImVec2 mousePos = ImGui::GetMousePos();
        const float mouseX = mousePos.x - viewportMin.x;
        const float mouseY = mousePos.y - viewportMin.y;
        const bool insideViewport = m_ViewportHovered &&
            mouseX >= 0.0f && mouseX < viewportBounds.x &&
            mouseY >= 0.0f && mouseY < viewportBounds.y;

        glm::vec2 targetSize(std::max(1.0f, viewportBounds.x), std::max(1.0f, viewportBounds.y));
        if (m_RHIViewport && m_RHIViewport->IsValid()) {
            targetSize = glm::vec2(static_cast<float>(m_RHIViewport->GetWidth()), static_cast<float>(m_RHIViewport->GetHeight()));
        }

        const bool allowKeyboardNav = m_ViewportFocused && !ImGui::GetIO().WantTextInput;
        Kite::SceneUIPointerState uiInput;
        uiInput.ViewportPos = insideViewport
            ? glm::vec2(mouseX * (targetSize.x / std::max(1.0f, viewportBounds.x)),
                        mouseY * (targetSize.y / std::max(1.0f, viewportBounds.y)))
            : glm::vec2(-100000.0f, -100000.0f);
        uiInput.PointerInsideViewport = insideViewport;
        uiInput.MouseDown = isDown && insideViewport;
        uiInput.MouseJustPressed = isJustPressed && insideViewport;
        uiInput.MouseJustReleased = isJustReleased;
        uiInput.WheelDeltaY = insideViewport ? ImGui::GetIO().MouseWheel : 0.0f;
        uiInput.NavUp = allowKeyboardNav && ImGui::IsKeyPressed(ImGuiKey_UpArrow, false);
        uiInput.NavDown = allowKeyboardNav && ImGui::IsKeyPressed(ImGuiKey_DownArrow, false);
        uiInput.NavLeft = allowKeyboardNav && ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false);
        uiInput.NavRight = allowKeyboardNav && ImGui::IsKeyPressed(ImGuiKey_RightArrow, false);
        uiInput.NavActivate = allowKeyboardNav && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_Space, false));

        const auto uiResult = Kite::SceneUISystem::ProcessInputAndQueueActions(
            *m_Scene, uiInput, targetSize, 1.0f, m_PendingPlayUIActions, true, false);
        m_PlayUIConsumedMouse = insideViewport && uiResult.ConsumedPointer;
        Kite::SceneUISystem::DrainUIActions(*m_Scene, m_PendingPlayUIActions);

        const bool blockGameplay = !m_ViewportFocused || ImGui::GetIO().WantTextInput || m_PlayUIConsumedMouse || uiResult.HandledKeyboardNav;
        Kite::Input::SetGameplayInputBlocked(blockGameplay);
        if (!m_ViewportFocused && !m_UseEditorCameraInPlay && IsCursorLocked()) {
            UnlockCursor();
        }
    } else {
        m_PendingPlayUIActions.clear();
        m_PrevPlayMouseDown = false;
        Kite::Input::SetGameplayInputBlocked(false);
    }

    // Collapsible Camera PiP Preview Inset
    RenderCameraPiPOverlay(viewportMin, viewportMax);

    const bool showNaniteBadge = ((m_NaniteVisualizeMode != Kite::NaniteVisualizeMode::None || m_FreezeNaniteLODCut) &&
        (viewportMax.x - viewportMin.x) >= 220.0f && (viewportMax.y - viewportMin.y) >= 120.0f);
    if (showNaniteBadge) {
        ImGui::PushClipRect(viewportMin, viewportMax, true);
        ImGui::SetCursorScreenPos(ImVec2(viewportMin.x + 12.0f, viewportMin.y + 12.0f));
        ImDrawListSplitter naniteBadgeSplitter;
        Kite::EditorWidgets::BeginFloatingHudPill(naniteBadgeSplitter, ImVec2(6.0f, 3.0f));
        {
            ImGui::BeginGroup();
            ImGui::AlignTextToFramePadding();
            if (m_NaniteVisualizeMode != Kite::NaniteVisualizeMode::None) {
                const auto diag = Kite::RenderService::Get().GetLastFrameDiagnostics();
                if (m_NaniteVisualizeMode == Kite::NaniteVisualizeMode::VirtualShadowPages ||
                    m_NaniteVisualizeMode == Kite::NaniteVisualizeMode::VirtualShadowCacheHit) {
                    const auto& vt = diag.VSMTelemetry;
                    ImGui::TextColored(Kite::EditorTheme::CompileCyan,
                                       "Nanite: %s | Cache Hit %.1f%% (%u/%u pages)",
                                       Kite::NaniteVisualizeModeName(m_NaniteVisualizeMode),
                                       vt.CacheHitRate * 100.0f,
                                       vt.PhysicalPagesAllocated,
                                       vt.PhysicalPoolCapacityPages);
                } else if (m_NaniteVisualizeMode == Kite::NaniteVisualizeMode::SkeletalNaniteClusters) {
                    const auto& st = diag.SkeletalNaniteTelemetry;
                    ImGui::TextColored(Kite::EditorTheme::CompileCyan,
                                       "Nanite: %s (%u skins, %u clusters)",
                                       Kite::NaniteVisualizeModeName(m_NaniteVisualizeMode),
                                       st.ActiveSkinCount,
                                       st.DeformedClusterCount);
                } else {
                    ImGui::TextColored(Kite::EditorTheme::CompileCyan, "Nanite: %s",
                                       Kite::NaniteVisualizeModeName(m_NaniteVisualizeMode));
                }
            }
            if (m_FreezeNaniteLODCut) {
                if (m_NaniteVisualizeMode != Kite::NaniteVisualizeMode::None) {
                    ImGui::SameLine(0.0f, 6.0f);
                    ImGui::TextColored(Kite::EditorTheme::PauseAmber, "| LOD Cut Frozen");
                } else {
                    ImGui::TextColored(Kite::EditorTheme::PauseAmber, "Nanite: LOD Cut Frozen");
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::SmallButton("Unfreeze##UnfreezeNaniteLOD")) {
                    m_FreezeNaniteLODCut = false;
                }
            }
            if (m_NaniteVisualizeMode != Kite::NaniteVisualizeMode::None) {
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::SmallButton("Off##ClearNaniteVis")) {
                    m_NaniteVisualizeMode = Kite::NaniteVisualizeMode::None;
                }
            }
            ImGui::EndGroup();
        }
        Kite::EditorWidgets::EndFloatingHudPill(naniteBadgeSplitter, ImVec2(6.0f, 3.0f), 6.0f);
        ImGui::PopClipRect();
    }

    if (m_PluginSession && m_SceneState == SceneState::Edit &&
        (viewportMax.x - viewportMin.x) >= 220.0f && (viewportMax.y - viewportMin.y) >= 120.0f) {
        const std::string activeModeId = m_PluginSession->RuntimeServices().GetActiveViewportModePanelId();
        if (!activeModeId.empty()) {
            const std::uint64_t activeSceneId = m_Scene ? m_Scene->GetInstanceId() : 0ull;
            const auto selEnt = m_SceneHierarchyPanel.GetSelectedEntity();
            const std::uint64_t selUUID = selEnt ? static_cast<std::uint64_t>(selEnt.GetUUID()) : 0ull;

            if ((m_ViewportHovered || m_ViewportFocused || ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) &&
                !ImGui::GetIO().WantTextInput &&
                !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
                ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                m_PluginSession->RuntimeServices().SetActiveViewportModePanel(nullptr, activeSceneId, selUUID, false);
                if (hasActiveToolbarPanel && selUUID != 0ull) {
                    m_SuppressedContextualModeEntityUUID = selUUID;
                }
            }
        }
    }

    if (showBottomBar && m_PluginSession) {
        const std::string activeModeId = m_PluginSession->RuntimeServices().GetActiveViewportModePanelId();
        if (activeModeId == activeToolbarPanel.PanelId) {
            ImGui::SetCursorScreenPos(ImVec2(sceneBodyOrigin.x, sceneBodyOrigin.y + mainRowH));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, Kite::EditorTheme::BgVoid);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 0.0f));
            if (ImGui::BeginChild("##ViewportBottomToolBar", ImVec2(contentAvail.x, bottomBarH), false,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const ImVec2 wMin = ImGui::GetWindowPos();
                const ImVec2 wMax(wMin.x + ImGui::GetWindowSize().x, wMin.y + ImGui::GetWindowSize().y);
                dl->AddLine(ImVec2(wMin.x, wMin.y), ImVec2(wMax.x, wMin.y),
                            Kite::EditorTheme::ToU32(Kite::EditorTheme::BorderSubtle), 1.0f);

                const Kite::u64 revBeforeBar = m_SceneHistory.GetWorkingRevision();
                m_PluginSession->RuntimeServices().DrawRegisteredEditorPanelBottomBar(
                    activeToolbarPanel.PanelId.c_str(), sceneIdForToolbars, selUUIDForToolbars, false);
                if (m_SceneHistory.GetWorkingRevision() != revBeforeBar) {
                    UpdateWindowTitle();
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();
        }
    }

    ImGui::End();
    ImGui::PopStyleVar();
}
