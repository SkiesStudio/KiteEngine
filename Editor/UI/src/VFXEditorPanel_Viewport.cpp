#include "VFXEditorInternal.hpp"

namespace Kite {

    void VFXStudioPanel::RenderPreview(float width, float height) {
        if (width <= 0 || height <= 0) return;
        PollGraphCompileResults();

        u32 reqW = static_cast<u32>(width);
        u32 reqH = static_cast<u32>(height);
        if (reqW > 0 && reqH > 0 && (reqW != m_ViewportWidth || reqH != m_ViewportHeight)) {
            m_ViewportWidth = reqW;
            m_ViewportHeight = reqH;
            if (m_RHIViewport && m_RHIViewport->IsValid()) {
                m_RHIViewport->Resize(m_ViewportWidth, m_ViewportHeight);
            }
        }

        if (!m_PreviewScene) {
            m_PreviewScene = std::make_shared<Scene>();
            auto studio=m_PreviewScene->CreateEntity("Preview studio light");
            studio.AddComponent<DirectionalLightComponent>().CastShadows=false;
            m_PreviewEntity = m_PreviewScene->CreateEntity("VFX Preview");
            m_PreviewEntity.AddComponent<VFXComponent>();
            for (int axis = 0; axis < 2; ++axis)
                for (int line = -10; line <= 10; ++line) {
                    auto entity = m_PreviewScene->CreateEntity("Preview Grid");
                    auto &tc = entity.GetComponent<TransformComponent>();
                    tc.Translation = axis == 0 ? glm::vec3(line * 0.5f, 0, 0) : glm::vec3(0, 0, line * 0.5f);
                    tc.Scale = axis == 0 ? glm::vec3(0.006f, 0.004f, 10) : glm::vec3(10, 0.004f, 0.006f);
                    auto &material = entity.AddComponent<MaterialComponent>();
                    material.AlbedoColor = line == 0 ? (axis == 0 ? glm::vec4(0.12f, 0.18f, 0.35f, 1)
                                                                  : glm::vec4(0.35f, 0.12f, 0.12f, 1))
                                                     : glm::vec4(0.08f, 0.09f, 0.1f, 1);
                    material.EnableSpecularHighlights = false;
                    material.EnableEnvironmentReflections = false;
                    m_PreviewGrid.push_back(entity);
                }
        }
        for (auto entity : m_PreviewGrid) {
            if (m_ShowGroundGrid && !entity.HasComponent<MeshInstance3D>()) {
                auto& mi = entity.AddComponent<MeshInstance3D>();
                auto getCube = [&] { mi.RHIMeshAsset = RHIMeshRegistry::Get().GetCube(); };
                if (m_ImGuiLayer) m_ImGuiLayer->ExecuteOnOwnerThread(getCube);
                else ImGuiLayer::ExecuteOnActiveOwnerThread(getCube);
                mi.AssetPath = "builtin://cube";
            }
            if (!m_ShowGroundGrid && entity.HasComponent<MeshInstance3D>())
                entity.RemoveComponent<MeshInstance3D>();
        }
        auto& component = m_PreviewEntity.GetComponent<VFXComponent>();
        component.Active = true;
        component.AutoPlay = true;
        component.Visible = true;
        const auto previewHandle = m_PreviewScene->GetVFXSystem().EnsureInstance(
            *m_PreviewScene, static_cast<entt::entity>(m_PreviewEntity));
        if (auto* previewInst = m_PreviewScene->GetVFXSystem().GetInstance(previewHandle)) {
            previewInst->Emitters.clear();
            // This private scene renders the panel-owned systems. It is never ticked and never shares user scene
            // systems.
            for (auto& stack : m_EmitterStacks) {
                VFXRuntimeEmitterStack renderStack;
                renderStack.SetDefinition(stack.GetDefinition());
                renderStack.Visible = stack.Visible;
                renderStack.System = stack.System;
                renderStack.RibbonBuilder = stack.RibbonBuilder;
                renderStack.ObservedTeleportCount = stack.ObservedTeleportCount;
                renderStack.ResolvedRoute = stack.ResolvedRoute;
                renderStack.GpuPoolKey = stack.GpuPoolKey;
                renderStack.GpuPoolCapacity = stack.GpuPoolCapacity;
                renderStack.GpuCustomShaderKey = stack.GpuCustomShaderKey;
                renderStack.GpuLogicalTickID = stack.GpuLogicalTickID;
                renderStack.GpuSimulationTime = stack.GpuSimulationTime;
                renderStack.GpuPendingDeltaTime = stack.GpuPendingDeltaTime;
                renderStack.GpuPendingSpawns = stack.GpuPendingSpawns;
                renderStack.GpuResetPending = stack.GpuResetPending;
                renderStack.GpuBridgePositionsAndScales = std::move(stack.GpuBridgePositionsAndScales);
                renderStack.GpuBridgeVelocitiesAndSalts = std::move(stack.GpuBridgeVelocitiesAndSalts);
                renderStack.GpuBridgeColors = std::move(stack.GpuBridgeColors);
                stack.GpuBridgePositionsAndScales.clear();
                stack.GpuBridgeVelocitiesAndSalts.clear();
                stack.GpuBridgeColors.clear();
                stack.GpuPendingDeltaTime = 0.0f;
                stack.GpuPendingSpawns = 0u;
                stack.GpuResetPending = false;
                previewInst->Emitters.push_back(std::move(renderStack));
            }
        }

        auto camera = CreatePreviewCamera(width, height);

        SceneRenderSettings settings = m_HasSceneRenderSettings ? m_SceneRenderSettings : SceneRenderSettings{};
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableStudioLightLobes = false;
        settings.EnableParticles = true;
        settings.ClearColor = m_PreviewBackground;

        ViewRequest request;
        request.Kind = RenderViewKind::VFXPreview;
        request.Width = m_ViewportWidth;
        request.Height = m_ViewportHeight;
        request.Camera = camera;
        request.Settings = settings;
        request.Name = "VFXPreview";

        if (RHI::RHIDevice::Get().IsNativeReady() && m_RHIViewport && m_RHIViewport->IsValid()) {
            if (!m_RHIViewport->SetRenderOptions(settings)) return;
            request.ColorTarget = m_RHIViewport->GetColorTexture();
            request.DepthTarget = m_RHIViewport->GetDepthTexture();
            request.ViewTargets = m_RHIViewport->GetTargets();
            RenderWorld previewWorld;
            RenderService::ExtractViewWorld(*m_PreviewScene, request, previewWorld);
            auto renderFn = [&] { RenderService::Get().RenderView(std::move(previewWorld), request); };
            if (m_ImGuiLayer) m_ImGuiLayer->ExecuteOnOwnerThread(renderFn);
            else ImGuiLayer::ExecuteOnActiveOwnerThread(renderFn);
        }
    }

    void VFXStudioPanel::DrawDocumentDialogs() {
            if (m_RequestFileDialog) {
                m_RequestFileDialog = false;
                m_EffectSearch[0] = 0;
                m_EffectFiles.clear();
                std::error_code error;
                const auto root = FileSystem::GetAssetDirectory();
                for (std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, error), end;
                     !error && it != end; it.increment(error)) {
                    if (!it->is_regular_file(error)) continue;
                    const auto path = it->path();
                    const auto extension = PathToUtf8(path.extension());
                    if (extension == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(path)) == AssetKind::ParticleEmitter)
                        m_EffectFiles.push_back(path);
                }
                std::sort(m_EffectFiles.begin(), m_EffectFiles.end());
                if (!m_Document.GetFilePath().empty()) strncpy_s(m_FilePath, m_Document.GetFilePath().c_str(), sizeof(m_FilePath) - 1);
                ImGui::OpenPopup("Effect File");
            }
            if (ImGui::BeginPopup("Effect File")) {
                ImGui::SetNextItemWidth(440);
                ImGui::InputText("Asset path", m_FilePath, sizeof(m_FilePath));
                if (m_FileAction == 1) {
                    ImGui::SetNextItemWidth(440);
                    ImGui::InputTextWithHint("##EffectSearch", "Search project effects...", m_EffectSearch, sizeof(m_EffectSearch));
                    ImGuiTextFilter filter(m_EffectSearch);
                    ImGui::BeginChild("Project Effects", ImVec2(440, 220), true);
                    for (const auto& path : m_EffectFiles) {
                        std::error_code error;
                        const auto relative = std::filesystem::relative(path, FileSystem::GetAssetDirectory(), error);
                        const auto label = error ? PathToUtf8(path) : PathToUtf8(relative);
                        if (filter.PassFilter(label.c_str()) && ImGui::Selectable(label.c_str()))
                            strncpy_s(m_FilePath, PathToUtf8(path).c_str(), sizeof(m_FilePath) - 1);
                    }
                    if (m_EffectFiles.empty()) ImGui::TextDisabled("No particle effect assets in this project.");
                    ImGui::EndChild();
                }
                if (ImGui::Button(m_FileAction == 1 ? "Open" : "Save As")) {
                    bool ok = m_FileAction == 1 ? OpenDocument(m_FilePath) : SaveDocumentAs(std::string(m_FilePath));
                    if (ok || m_PendingAction)
                        ImGui::CloseCurrentPopup();
                }
                for (const auto& diagnostic : m_Diagnostics) ImGui::TextWrapped("%s", diagnostic.Message.c_str());
                ImGui::EndPopup();
            }
            if (m_PendingAction)
                ImGui::OpenPopup("Unsaved Effect");
            if (ImGui::BeginPopupModal("Unsaved Effect", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::TextUnformatted("Save or discard the current effect before continuing.");
                ImGui::SetNextItemWidth(440);
                ImGui::InputText("Save path", m_FilePath, sizeof(m_FilePath));
                auto proceed = [&]() {
                    const auto action = m_PendingAction;
                    const auto path = m_PendingPath;
                    m_PendingAction = 0;
                    m_DiscardApproved = true;
                    if (action == 1)
                        NewDocument(path);
                    else if (action == 2)
                        OpenDocument(path);
                    else if (action == 3) {
                        m_Document.DiscardChanges();
                        SyncStacksFromDocument();
                        m_DiscardApproved = true;
                        m_IsOpen = false;
                    }
                    ImGui::CloseCurrentPopup();
                };
                if (ImGui::Button("Save and Continue")) {
                    bool saved =
                        m_Document.GetFilePath().empty() ? SaveDocumentAs(std::string(m_FilePath)) : SaveDocument();
                    if (saved)
                        proceed();
                }
                ImGui::SameLine();
                if (ImGui::Button("Discard"))
                    proceed();
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) {
                    m_PendingAction = 0;
                    ImGui::CloseCurrentPopup();
                }
                for (const auto& diagnostic : m_Diagnostics) ImGui::TextWrapped("%s", diagnostic.Message.c_str());
                ImGui::EndPopup();
            }
    }

    void VFXStudioPanel::DrawEmitterStackColumn(float width, float height) {
        ImGui::BeginChild("VFX_EmitterStack_Column", ImVec2(width, height), true);
        {
            std::string docTitle = m_Document.GetDefinition().Name;
            if (m_Document.IsDirty()) docTitle += " *";
            ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "%s", docTitle.c_str());

            if (ImGui::Button("New", ImVec2(38, 20))) {
                NewDocument();
            }
            ImGui::SameLine();
            if (ImGui::Button("Save", ImVec2(40, 20))) {
                if (m_Document.GetFilePath().empty()) {
                    m_FileAction = 2;
                    m_RequestFileDialog = true;
                } else
                    SaveDocument();
            }
            ImGui::SameLine();
            if (ImGui::Button("Undo", ImVec2(40, 20))) {
                Undo();
            }
            ImGui::SameLine();
            if (ImGui::Button("Redo", ImVec2(40, 20))) {
                Redo();
            }

            if (ImGui::Button("Open...")) {
                m_FileAction = 1;
                m_RequestFileDialog = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Save As...")) {
                m_FileAction = 2;
                m_RequestFileDialog = true;
            }
            for (const auto &diag : m_Diagnostics)
                ImGui::TextWrapped("%s", diag.Message.c_str());

            char effectName[256]{};
            strncpy_s(effectName, m_Document.GetDefinition().Name.c_str(), sizeof(effectName) - 1);
            if (ImGui::InputText("Effect", effectName, sizeof(effectName)))
                m_Document.SetEffectName(effectName);
            int seed = static_cast<int>(m_Document.GetDefinition().Seed);
            if (ImGui::InputInt("Seed", &seed)) {
                auto definition = m_Document.GetDefinition();
                definition.Seed = static_cast<uint32_t>(seed);
                m_Document.ReplaceDefinition(definition, "Change Effect Seed");
                SyncStacksFromDocument();
            }
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.2f, 1.0f), "Emitter Stacks");
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 24.0f);
            if (ImGui::Button("+", ImVec2(22.0f, 20.0f))) {
                std::string newName = "Emitter " + std::to_string(m_EmitterStacks.size() + 1);
                AddEmitterStack(newName, ParticleEmitterConfig::CreateNeutral());
            }

            ImGui::Separator();
            ImGui::Spacing();

            for (size_t i = 0; i < m_EmitterStacks.size(); ++i) {
                ImGui::PushID(m_EmitterStacks[i].Id.c_str());
                ImGui::BeginGroup();
                bool isSelected = (i == m_SelectedStackIndex);
                if (isSelected) {
                    ImGui::PushStyleColor(ImGuiCol_Header, EditorTheme::AccentPrimarySoft);
                }

                // Enabled toggle
                if (ImGui::Checkbox("##Enabled", &m_EmitterStacks[i].Enabled)) {
                    if (m_EmitterStacks[i].System)
                        m_EmitterStacks[i].System->SetEmitting(m_EmitterStacks[i].Enabled &&
                                                               !m_EmitterStacks[i].TriggerOnly);
                    SyncDocumentFromStacks();
                }
                ImGui::SameLine();

                // Selectable stack row
                std::string label = m_EmitterStacks[i].Name.empty() ? ("Emitter " + std::to_string(i)) : m_EmitterStacks[i].Name;
                if (ImGui::Selectable(label.c_str(), isSelected, 0, ImVec2(ImGui::GetContentRegionAvail().x - 30.0f, 22.0f))) {
                    SelectEmitterStack(i);
                }

                if (isSelected) {
                    ImGui::PopStyleColor();
                }

                // Visibility toggle
                ImGui::SameLine();
                bool vis = m_EmitterStacks[i].Visible;
                if (ImGui::SmallButton(vis ? "V" : "H")) {
                    m_EmitterStacks[i].Visible = !vis;
                }

                ImGui::EndGroup();

                // Right click context menu on row
                if (ImGui::BeginPopupContextItem("Emitter Actions")) {
                    if (ImGui::MenuItem("Duplicate Emitter")) {
                        DuplicateEmitterStack(i);
                    }
                    if (ImGui::MenuItem("Move Up", nullptr, false, i > 0)) {
                        ReorderEmitterStack(i, i - 1);
                    }
                    if (ImGui::MenuItem("Move Down", nullptr, false, i + 1 < m_EmitterStacks.size())) {
                        ReorderEmitterStack(i, i + 1);
                    }
                    if (ImGui::MenuItem("Solo Preview"))
                        for (size_t j = 0; j < m_EmitterStacks.size(); ++j)
                            m_EmitterStacks[j].Visible = j == i;
                    if (ImGui::MenuItem("Show All"))
                        for (auto &stack : m_EmitterStacks)
                            stack.Visible = true;
                    if (ImGui::MenuItem("Delete Emitter")) {
                        RemoveEmitterStack(i);
                        ImGui::EndPopup();
                        ImGui::PopID();
                        break;
                    }
                    ImGui::EndPopup();
                }

                ImGui::PopID();
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Stack statistics
            uint32_t totalParticles = 0;
            for (const auto& s : m_EmitterStacks) {
                if (s.System) totalParticles += s.System->GetActiveParticleCount();
            }
            ImGui::TextDisabled("Total VFX Stats:");
            ImGui::Text("Emitters: %zu", m_EmitterStacks.size());
            ImGui::Text("Total P: %u", totalParticles);
        }
        ImGui::EndChild();
    }

    void VFXStudioPanel::DrawTransportBar() {
        const auto next = [](float width) {
            if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <
                ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x) ImGui::SameLine();
        };
        if (ImGui::Button(m_IsPlaying ? "Pause" : "Play")) {
            if (m_IsPlaying) PausePreview(); else PlayPreview();
        }
        next(45);
        if (ImGui::Button("Stop")) StopPreview();
        next(50);
        if (ImGui::Button("Restart")) ResetPreview();
        next(45);
        if (ImGui::Button("Step")) {
            PausePreview(); Step();
            m_PlaybackScrubberTime = static_cast<float>(m_Clock.Tick * m_Clock.StepSeconds);
        }
        next(100);
        ImGui::SetNextItemWidth(80);
        ImGui::SliderFloat("##Speed", &m_Clock.PlaybackSpeed, 0.1f, 3, "%.1fx");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Preview playback speed");
        next(100);
        ImGui::SetNextItemWidth(90);
        ImGui::InputInt("##BurstCount", &m_PreviewBurstCount);
        m_PreviewBurstCount = std::clamp(m_PreviewBurstCount, 1, 20000);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Manual preview burst count; this does not edit Emission");
        next(45);
        ImGui::BeginDisabled(m_EmitterStacks.empty());
        if (ImGui::Button("Emit")) TriggerBurst(static_cast<uint32_t>(m_PreviewBurstCount));
        ImGui::EndDisabled();
        next(120);
        if (ImGui::Button("Preview Settings")) ImGui::OpenPopup("Preview Settings");
        if (ImGui::BeginPopup("Preview Settings")) {
            if (ImGui::Checkbox("Allow authored looping", &m_IsLooping)) ResetPreview();
            ImGui::Checkbox("Ground grid", &m_ShowGroundGrid);
            ImGui::Checkbox("Live bounds", &m_ShowBounds);
            ImGui::ColorEdit3("Background", glm::value_ptr(m_PreviewBackground));
            if (ImGui::Button("Frame Effect")) FramePreview();
            ImGui::SameLine();
            if (ImGui::Button("Reset Camera")) {
                m_CameraDistance = 5; m_CameraPitch = 20; m_CameraYaw = 45;
                m_CameraTarget = glm::vec3(0);
            }
            ImGui::TextDisabled("Preview settings do not modify the asset.");
            ImGui::EndPopup();
        }
        float duration = 1;
        uint32_t count = 0;
        for (const auto& stack : m_EmitterStacks) {
            duration = std::max(duration, stack.Config.Duration);
            if (stack.System) count += stack.System->GetActiveParticleCount();
        }
        ImGui::SetNextItemWidth(-1);
        float time = m_PlaybackScrubberTime;
        if (ImGui::SliderFloat("##Timeline", &time, 0, duration, "%.2f s")) SeekTo(time);
        ImGui::TextDisabled("%u particles | %.2f s%s", count, m_PlaybackScrubberTime, m_IsSeeking ? " | Seeking..." : "");
    }


    void VFXStudioPanel::DrawPreviewViewport(float width, float height) {
            ImGui::BeginChild("VFX_Viewport_Child", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);
            {
                ImVec2 avail = ImGui::GetContentRegionAvail();
                avail.x = std::max(1.0f, avail.x); avail.y = std::max(1.0f, avail.y);
                const ImVec2 origin = ImGui::GetCursorScreenPos();

                uint64_t rhiTexID = 0;
                if (RHI::RHIDevice::Get().IsNativeReady() && m_RHIViewport && m_RHIViewport->IsValid()) {
                    uint32_t reqW = (uint32_t)avail.x;
                    uint32_t reqH = (uint32_t)avail.y;
                    if (reqW > 0 && reqH > 0 && (reqW != m_ViewportWidth || reqH != m_ViewportHeight)) {
                        m_ViewportWidth = reqW;
                        m_ViewportHeight = reqH;
                        m_RHIViewport->Resize(m_ViewportWidth, m_ViewportHeight);
                    }
                    RenderPreview(avail.x, avail.y);
                    rhiTexID = m_RHIViewport->GetImTextureID();
                }

                auto* draw = ImGui::GetWindowDrawList();
                const ImVec2 end(origin.x + avail.x, origin.y + avail.y);
                if (rhiTexID != 0) {
                    glm::vec2 uv0 = m_RHIViewport->GetUV0();
                    glm::vec2 uv1 = m_RHIViewport->GetUV1();
                    draw->AddImage((ImTextureID)(intptr_t)rhiTexID, origin, end, ImVec2(uv0.x, uv0.y), ImVec2(uv1.x, uv1.y));
                } else {
                    ImVec2 p0 = ImGui::GetCursorScreenPos();
                    ImVec2 p1 = ImVec2(p0.x + avail.x, p0.y + avail.y);
                    ImDrawList* drawList = ImGui::GetWindowDrawList();
                    drawList->AddRectFilled(p0, p1, IM_COL32(18, 20, 24, 255));
                    drawList->AddRect(p0, p1, IM_COL32(40, 44, 52, 255));

                    const char *txt = "VFX preview renderer unavailable";
                    ImVec2 txtSize = ImGui::CalcTextSize(txt);
                    ImVec2 txtPos = ImVec2(p0.x + (avail.x - txtSize.x) * 0.5f, p0.y + 12.0f);
                    drawList->AddText(txtPos, IM_COL32(100, 200, 255, 255), txt);
                }

                // Own preview drags so ImGui does not treat the image as window background.
                // Use the same input surface for both renderers and the unavailable fallback.
                ImGui::InvisibleButton("##PreviewInput", avail, ImGuiButtonFlags_MouseButtonLeft
                    | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
                m_ViewportHovered = ImGui::IsItemHovered();
                m_ViewportFocused = ImGui::IsItemFocused();
                if (ImGui::IsItemActivated()) {
                    for (int button = 0; button < 3; ++button) {
                        if (ImGui::IsMouseClicked(button)) { m_PreviewDragButton = button; break; }
                    }
                }
                if (!ImGui::IsItemActive()) m_PreviewDragButton = -1;

                auto& io = ImGui::GetIO();
                if (m_ViewportHovered) {
                    if (io.MouseWheel != 0) m_CameraDistance = glm::clamp(m_CameraDistance * std::pow(0.9f, io.MouseWheel), 0.1f, 500.0f);
                    if (ImGui::IsKeyPressed(ImGuiKey_F) && !io.WantTextInput) FramePreview();
                }
                if (m_PreviewDragButton >= 0) {
                    if (!ImGui::IsMouseDown(m_PreviewDragButton)) m_PreviewDragButton = -1;
                    else if (m_PreviewDragButton == ImGuiMouseButton_Left) {
                        m_CameraYaw += io.MouseDelta.x * 0.5f;
                        m_CameraPitch = glm::clamp(m_CameraPitch - io.MouseDelta.y * 0.5f, -89.0f, 89.0f);
                    } else {
                        const auto camera = CreatePreviewCamera(avail.x, avail.y);
                        const auto inverseView = glm::inverse(camera.GetViewMatrix());
                        const float unitsPerPixel = 2 * m_CameraDistance * std::tan(glm::radians(27.5f)) / avail.y;
                        m_CameraTarget += (-glm::vec3(inverseView[0]) * io.MouseDelta.x + glm::vec3(inverseView[1]) * io.MouseDelta.y) * unitsPerPixel;
                    }
                }
                if (m_ShowBounds) {
                    glm::vec3 minimum, maximum;
                    if (GetPreviewBounds(minimum, maximum)) {
                        const auto matrix = CreatePreviewCamera(avail.x, avail.y).GetViewProjectionMatrix();
                        glm::vec4 corners[8];
                        for (int i = 0; i < 8; ++i) corners[i] = matrix * glm::vec4(
                            (i & 1) ? maximum.x : minimum.x, (i & 2) ? maximum.y : minimum.y,
                            (i & 4) ? maximum.z : minimum.z, 1);
                        const auto project = [&](const glm::vec4& point) {
                            return ImVec2(origin.x + (point.x / point.w + 1) * avail.x * 0.5f,
                                          origin.y + (1 - point.y / point.w) * avail.y * 0.5f);
                        };
                        for (int i = 0; i < 8; ++i) for (int bit = 1; bit <= 4; bit *= 2) {
                            const int j = i ^ bit;
                            if (i < j && corners[i].w > 0.01f && corners[j].w > 0.01f)
                                draw->AddLine(project(corners[i]), project(corners[j]), IM_COL32(100, 205, 240, 220));
                        }
                    }
                }
                draw->AddText(ImVec2(origin.x + 8, origin.y + avail.y - ImGui::GetTextLineHeight() - 6),
                              IM_COL32(180, 185, 190, 220), "LMB orbit | RMB/MMB pan | Wheel zoom | F frame");
                if (m_ShowTelemetryOverlay) {
                    DrawViewportTelemetryOverlay(draw, origin, avail);
                }
            }
            ImGui::EndChild();
    }

    std::string VFXStudioPanel::CollectDiagnosticsSummary() const {
        if (m_Diagnostics.empty()) {
            return "VFX operation failed.";
        }
        std::string combined;
        for (size_t i = 0; i < m_Diagnostics.size(); ++i) {
            if (i > 0) combined += " | ";
            combined += m_Diagnostics[i].Message;
        }
        return combined;
    }

    VFXRuntimeTelemetry VFXStudioPanel::GetPreviewTelemetry() const {
        VFXRuntimeTelemetry telemetry;
        if (m_PreviewScene) {
            telemetry = m_PreviewScene->GetVFXSystem().GetTelemetry();
        }

        uint32_t totalAlive = 0;
        uint64_t poolBytes = 0;
        VFXExecutionRoute requestedRoute = VFXExecutionRoute::Auto;
        if (const auto* activeStack = (m_SelectedStackIndex < m_EmitterStacks.size()) ? &m_EmitterStacks[m_SelectedStackIndex] : nullptr) {
            requestedRoute = activeStack->RequestedRoute;
        } else {
            const auto& emitters = m_Document.GetDefinition().Emitters;
            if (!emitters.empty()) {
                requestedRoute = emitters.front().RequestedRoute;
            }
        }
        for (const auto& stack : m_EmitterStacks) {
            if (stack.System) {
                totalAlive += stack.System->GetActiveParticleCount();
                poolBytes += static_cast<uint64_t>(stack.System->GetPool().GetCapacity()) * 128ull;
            }
        }

        telemetry.RequestedRoute = requestedRoute;
        if (!m_PreviewScene) {
            telemetry.EffectiveRoute = (requestedRoute == VFXExecutionRoute::GPU) ? VFXExecutionRoute::CPU : requestedRoute;
            if (requestedRoute == VFXExecutionRoute::GPU) {
                telemetry.EffectiveRoute = VFXExecutionRoute::CPU;
                telemetry.FallbackOrFailureReason = "Preview headless CPU evaluation";
            } else {
                telemetry.EffectiveRoute = VFXExecutionRoute::CPU;
            }
            telemetry.ActiveInstances = m_EmitterStacks.empty() ? 0u : 1u;
            telemetry.HighTierInstances = telemetry.ActiveInstances;
        }
        if (telemetry.AliveParticles < totalAlive) {
            telemetry.AliveParticles = totalAlive;
        }
        if (telemetry.CpuPoolBytes < poolBytes) {
            telemetry.CpuPoolBytes = poolBytes;
        }
        return telemetry;
    }

    void VFXStudioPanel::DrawViewportTelemetryOverlay(ImDrawList* draw, const ImVec2& origin, const ImVec2& avail) const {
        if (!draw || avail.x < 180.0f || avail.y < 80.0f) return;
        const auto telemetry = GetPreviewTelemetry();
        auto routeLabel = [](VFXExecutionRoute r) -> const char* {
            switch (r) {
                case VFXExecutionRoute::Auto: return "Auto";
                case VFXExecutionRoute::CPU:  return "CPU";
                case VFXExecutionRoute::GPU:  return "GPU";
            }
            return "CPU";
        };
        char line1[160]{};
        std::snprintf(line1, sizeof(line1), "Route: %s -> %s | Alive: %u | Dropped: %llu",
            routeLabel(telemetry.RequestedRoute), routeLabel(telemetry.EffectiveRoute),
            telemetry.AliveParticles, static_cast<unsigned long long>(telemetry.DroppedSpawns));
        char line2[160]{};
        std::snprintf(line2, sizeof(line2), "Pool: %.1f KB | Active: %u | Culled: %u",
            static_cast<double>(telemetry.CpuPoolBytes) / 1024.0,
            telemetry.ActiveInstances, telemetry.CulledInstances);

        const ImVec2 boxMin(origin.x + 8.0f, origin.y + 8.0f);
        const ImVec2 sz1 = ImGui::CalcTextSize(line1);
        const ImVec2 sz2 = ImGui::CalcTextSize(line2);
        const float boxW = std::max(sz1.x, sz2.x) + 16.0f;
        const float boxH = ImGui::GetTextLineHeight() * 2.0f + 12.0f;
        draw->AddRectFilled(boxMin, ImVec2(boxMin.x + boxW, boxMin.y + boxH), IM_COL32(14, 17, 23, 200), 4.0f);
        draw->AddRect(boxMin, ImVec2(boxMin.x + boxW, boxMin.y + boxH), IM_COL32(72, 96, 130, 180), 4.0f);
        draw->AddText(ImVec2(boxMin.x + 8.0f, boxMin.y + 4.0f), IM_COL32(220, 230, 245, 255), line1);
        draw->AddText(ImVec2(boxMin.x + 8.0f, boxMin.y + 6.0f + ImGui::GetTextLineHeight()), IM_COL32(160, 200, 230, 255), line2);
    }


} // namespace Kite
