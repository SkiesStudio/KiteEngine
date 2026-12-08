#include "EntityInspectorInternal.hpp"

#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationSceneBinding.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXComponents.hpp>

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace Kite {

    bool SceneHierarchyPanel::ValidateDecalMaterialDiagnostic(const DecalVolumeComponent& decal,
                                                              std::string* outMessage,
                                                              std::string* outCode,
                                                              DecalMaterialEligibility* outEligibility) {
        auto finish = [&](bool ok, const std::string& code, const std::string& msg, const DecalMaterialEligibility& elig) {
            if (outCode) *outCode = code;
            if (outMessage) *outMessage = msg;
            if (outEligibility) *outEligibility = elig;
            return ok;
        };

        DecalMaterialEligibility emptyElig{};
        if (decal.MaterialPath.empty() && static_cast<u64>(decal.MaterialHandle) == 0) {
            return finish(false, "DECAL_MAT_MISSING",
                "No decal material assigned; decal falls back to base surface.", emptyElig);
        }

        std::filesystem::path resolvedPath;
        if (!decal.MaterialPath.empty()) {
            resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(decal.MaterialPath));
        }
        if ((resolvedPath.empty() || !FileSystem::Exists(resolvedPath)) && static_cast<u64>(decal.MaterialHandle) != 0) {
            const auto byUuid = AssetManager::GetAssetPath(decal.MaterialHandle);
            if (!byUuid.empty()) {
                resolvedPath = FileSystem::ResolveAssetPath(byUuid);
            }
        }
        if (resolvedPath.empty() || !FileSystem::Exists(resolvedPath)) {
            const std::string refLabel = !decal.MaterialPath.empty()
                ? decal.MaterialPath
                : ("UUID:" + std::to_string(static_cast<u64>(decal.MaterialHandle)));
            return finish(false, "DECAL_MAT_MISSING",
                "Material asset missing: " + refLabel, emptyElig);
        }

        const std::string sourceText = FileSystem::ReadTextFile(resolvedPath);
        if (sourceText.empty()) {
            return finish(false, "DECAL_MAT_INVALID",
                "Failed to read decal material source: " + PathToUtf8(resolvedPath), emptyElig);
        }

        DecalMaterialEligibility eligibility{};
        MaterialGraphDiagnostic mgDiag{};
        if (!MaterialGraphHLSL::ValidateDecalMaterialEligibility(sourceText, eligibility, &mgDiag) || !eligibility.Eligible) {
            const std::string code = !eligibility.DiagnosticCode.empty()
                ? eligibility.DiagnosticCode
                : (!mgDiag.Code.empty() ? mgDiag.Code : "DECAL_MAT_INELIGIBLE");
            const std::string reason = !eligibility.Reason.empty()
                ? eligibility.Reason
                : (!mgDiag.Message.empty() ? mgDiag.Message : "Material is not eligible for projected decals.");
            return finish(false, code, reason, eligibility);
        }

        std::string summary = eligibility.Extracted.IsGraph ? "Eligible (MaterialGraph)" : "Eligible (Flat PBR)";
        summary += " | Maps: ";
        bool anyMap = false;
        auto addMap = [&](bool present, const char* label) {
            if (!present) return;
            if (anyMap) summary += "+";
            summary += label;
            anyMap = true;
        };
        addMap(!eligibility.Extracted.AlbedoTexturePath.empty(), "Albedo");
        addMap(!eligibility.Extracted.NormalTexturePath.empty(), "Normal");
        addMap(!eligibility.Extracted.RoughnessTexturePath.empty(), "Rough");
        addMap(!eligibility.Extracted.MetallicTexturePath.empty(), "Metal");
        if (!anyMap) summary += "ConstantsOnly";
        return finish(true, "", summary, eligibility);
    }

    void SceneHierarchyPanel::DrawComponents(Entity entity) {
        if (!entity || !m_Scene || !m_Scene->GetRegistry().valid(static_cast<entt::entity>(entity))) {
            if (m_InspectorWidgetTxOpen && m_OnCommitSceneTransaction) {
                m_OnCommitSceneTransaction(false);
                m_InspectorWidgetTxOpen = false;
            }
            return;
        }

        if (m_InspectorWidgetTxOpen && m_InspectorWidgetEntityUUID != entity.GetUUID()) {
            if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            m_InspectorWidgetTxOpen = false;
        }

        const bool inspectorHovered = ImGui::IsWindowHovered(
            ImGuiHoveredFlags_RootAndChildWindows |
            ImGuiHoveredFlags_AllowWhenBlockedByPopup);
        const bool inspectorHoveredAllowActive = ImGui::IsWindowHovered(
            ImGuiHoveredFlags_RootAndChildWindows |
            ImGuiHoveredFlags_AllowWhenBlockedByPopup |
            ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        const bool inspectorFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

        if (!m_InspectorWidgetTxOpen && m_OnBeginSceneTransaction) {
            const bool mouseStartInInspector = inspectorHovered && ImGui::IsMouseClicked(0);
            const bool dropOnInspector = inspectorHoveredAllowActive &&
                                         ImGui::IsMouseReleased(0) &&
                                         (ImGui::GetDragDropPayload() != nullptr);
            const bool activeEditInInspector = inspectorFocused &&
                                               (ImGui::IsAnyItemActive() || ImGui::GetIO().WantTextInput);
            const bool popupOpenInInspector = ImGui::IsPopupOpen("AddComponentPopup");
            if (mouseStartInInspector || dropOnInspector || activeEditInInspector || popupOpenInInspector) {
                Entity txScope = entity.HasComponent<PrefabInstanceComponent>() ? Entity{} : entity;
                m_OnBeginSceneTransaction(
                    "Inspector Edit",
                    "Inspector|" + std::to_string(static_cast<u64>(entity.GetUUID())),
                    txScope);
                m_InspectorWidgetTxOpen = true;
                m_InspectorWidgetEntityUUID = entity.GetUUID();
            }
        }

        ComponentInspectorRegistry::Get().EnsureBuiltinInspectorsRegistered();

        // Entity Header Banner (Active, Icon, Tag Name, Category Badge, Visibility, Layer, UUID)
        if (entity.HasComponent<TagComponent>()) {
            auto& tag = entity.GetComponent<TagComponent>().Tag;
            char buffer[256]{};
            std::strncpy(buffer, tag.c_str(), sizeof(buffer) - 1);

            const char* entityKind = "Actor";
            ImVec4 kindColor = EditorTheme::TextSecondary;
            EditorIconId primaryIcon = EditorIconId::Entity;
            if (entity.HasComponent<CameraComponent>()) { entityKind = "Camera"; kindColor = EditorTheme::CatShader; primaryIcon = EditorIconId::Camera; }
            else if (entity.HasComponent<DirectionalLightComponent>()) { entityKind = "Dir Light"; kindColor = EditorTheme::CatAnimation; primaryIcon = EditorIconId::DirectionalLight; }
            else if (entity.HasComponent<PointLightComponent>()) { entityKind = "Point Light"; kindColor = EditorTheme::CatAnimation; primaryIcon = EditorIconId::PointLight; }
            else if (entity.HasComponent<SpotLightComponent>()) { entityKind = "Spot Light"; kindColor = EditorTheme::CatAnimation; primaryIcon = EditorIconId::SpotLight; }
            else if (entity.HasComponent<RectLightComponent>()) { entityKind = "Area Light"; kindColor = EditorTheme::CatAnimation; primaryIcon = EditorIconId::AreaLight; }
            else if (entity.HasComponent<SkyboxComponent>()) { entityKind = "Sky"; kindColor = EditorTheme::CatAnimation; primaryIcon = EditorIconId::SkyLight; }
            else if (entity.HasComponent<DecalVolumeComponent>()) { entityKind = "Decal"; kindColor = EditorTheme::CatVFX; primaryIcon = EditorIconId::Decal; }
            else if (entity.HasComponent<ReflectionProbeComponent>() || entity.HasComponent<PlanarReflectionComponent>()) { entityKind = "Reflection"; kindColor = EditorTheme::CatMesh; primaryIcon = EditorIconId::ReflectionProbe; }
            else if (entity.HasComponent<UICanvasComponent>()) { entityKind = "UI Canvas"; kindColor = EditorTheme::CatUI; primaryIcon = EditorIconId::UICanvas; }
            else if (entity.HasComponent<VFXComponent>() || entity.HasComponent<CharacterVFXComponent>()) { entityKind = "VFX"; kindColor = EditorTheme::CatVFX; primaryIcon = EditorIconId::VFX; }
            else if (entity.HasComponent<AudioSourceComponent>() || entity.HasComponent<AudioListenerComponent>()) { entityKind = "Audio"; kindColor = EditorTheme::CatAudio; primaryIcon = EditorIconId::Audio; }
            else if (entity.HasComponent<SkeletalMeshComponent>() || entity.HasComponent<AnimatorComponent>()) { entityKind = "Skeletal Mesh"; kindColor = EditorTheme::CatAnimation; primaryIcon = EditorIconId::Animation; }
            else if (entity.HasComponent<MeshInstance3D>()) { entityKind = "Static Mesh"; kindColor = EditorTheme::CatMesh; primaryIcon = EditorIconId::Mesh; }
            else if (entity.HasComponent<RigidBody3D>() || entity.HasComponent<CollisionShape3D>()) { entityKind = "Physics"; kindColor = EditorTheme::CatMaterial; primaryIcon = EditorIconId::BoxCollider; }

            ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorTheme::BgElevated);
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
            ImGui::BeginChild("##EntityHeaderBanner", ImVec2(0.0f, 84.0f), true, ImGuiWindowFlags_NoScrollbar);
            {
                bool enabledSelf = entity.IsEnabledSelf();
                if (ImGui::Checkbox("##EnabledSelf", &enabledSelf)) entity.SetEnabled(enabledSelf);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Active in Hierarchy");

                ImGui::SameLine(0.0f, 6.0f);
                const ImVec2 iconPos = ImGui::GetCursorScreenPos();
                ImGui::Dummy(ImVec2(22.0f, 22.0f));
                EditorIconAtlas::Get().Draw(ImGui::GetWindowDrawList(), ImVec2(iconPos.x + 2.0f, iconPos.y + 2.0f),
                                            18.0f, primaryIcon, EditorTheme::ToU32(GetEditorIconSemanticColor(primaryIcon)));

                ImGui::SameLine(0.0f, 6.0f);
                ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 86.0f));
                if (ImFont* bold = ImGuiLayer::GetBoldFont()) {
                    ImGui::PushFont(bold);
                    if (ImGui::InputText("##Tag", buffer, sizeof(buffer))) tag = std::string(buffer);
                    ImGui::PopFont();
                } else if (ImGui::InputText("##Tag", buffer, sizeof(buffer))) {
                    tag = std::string(buffer);
                }

                ImGui::SameLine(0.0f, 6.0f);
                EditorWidgets::CategoryBadge(entityKind, kindColor, false);

                bool visibleSelf = entity.IsVisibleSelf();
                if (ImGui::Checkbox("Visible", &visibleSelf)) entity.SetVisible(visibleSelf);
                ImGui::SameLine();
                bool hiddenInGame = entity.IsHiddenInGame();
                if (ImGui::Checkbox("HiddenInGame", &hiddenInGame)) entity.SetHiddenInGame(hiddenInGame);
                ImGui::SameLine();
                bool editorOnly = entity.IsEditorOnly();
                if (ImGui::Checkbox("EditorOnly", &editorOnly)) entity.SetEditorOnly(editorOnly);

                const u8 currentLayer = entity.GetLayer();
                const std::string layerLabelStr = m_LayerNames[currentLayer].empty()
                    ? ("Layer " + std::to_string(currentLayer))
                    : m_LayerNames[currentLayer];
                ImGui::SameLine();
                ImGui::SetNextItemWidth(110.0f);
                if (ImGui::BeginCombo("##ActorLayer", layerLabelStr.c_str())) {
                    for (u8 i = 0; i <= LayerComponent::MaxLayerIndex; ++i) {
                        const std::string itemText = std::to_string(i) + ": " +
                            (m_LayerNames[i].empty() ? ("Layer " + std::to_string(i)) : m_LayerNames[i]);
                        if (ImGui::Selectable(itemText.c_str(), currentLayer == i)) entity.SetLayer(i);
                    }
                    ImGui::EndCombo();
                }

                if (entity.HasComponent<IDComponent>()) {
                    const uint64_t uuid = static_cast<uint64_t>(entity.GetComponent<IDComponent>().ID);
                    ImGui::TextColored(EditorTheme::TextMuted, "Entity ID: %llu", static_cast<unsigned long long>(uuid));
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            // Gameplay tags strip
            {
                char tagInputBuf[128] = "";
                std::string pendingRemoveTag;
                if (entity.HasComponent<GameplayTagComponent>()) {
                    const auto& gtc = entity.GetComponent<GameplayTagComponent>();
                    if (!gtc.Tags.empty()) {
                        ImGui::TextColored(EditorTheme::TextMuted, "Tags:");
                        for (size_t ti = 0; ti < gtc.Tags.size(); ++ti) {
                            ImGui::SameLine();
                            ImGui::PushID(static_cast<int>(ti));
                            if (ImGui::SmallButton((gtc.Tags[ti] + " x").c_str())) pendingRemoveTag = gtc.Tags[ti];
                            ImGui::PopID();
                        }
                    }
                }
                if (!pendingRemoveTag.empty()) entity.RemoveGameplayTag(pendingRemoveTag);
                ImGui::SetNextItemWidth(140.0f);
                const bool enterPressed = ImGui::InputTextWithHint("##AddGameplayTagInput", "Add gameplay tag...",
                    tagInputBuf, sizeof(tagInputBuf), ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::SameLine();
                if (enterPressed || ImGui::SmallButton("+ Tag")) {
                    std::string trimmedTag(tagInputBuf);
                    const size_t f = trimmedTag.find_first_not_of(" \t\r\n");
                    const size_t l = trimmedTag.find_last_not_of(" \t\r\n");
                    if (f != std::string::npos) entity.AddGameplayTag(trimmedTag.substr(f, l - f + 1));
                }
            }

            if (entity.HasComponent<HierarchyComponent>()) {
                auto& hc = entity.GetComponent<HierarchyComponent>();
                if (hc.Parent != entt::null && m_Scene->GetRegistry().valid(hc.Parent)) {
                    Entity parentEntity{ hc.Parent, m_Scene };
                    std::string parentTag = parentEntity.HasComponent<TagComponent>() ? parentEntity.GetComponent<TagComponent>().Tag : "Parent";
                    ImGui::TextColored(EditorTheme::InfoBlue, KITE_ICON_ARROW_UP " Parent: %s", parentTag.c_str());
                    ImGui::SameLine();
                    ImGui::Checkbox("Inherit Transform", &hc.InheritTransform);
                    ImGui::SameLine();
                    ImGui::Checkbox("Inherit Scale", &hc.InheritScale);
                }
                if (!hc.Children.empty()) {
                    ImGui::TextColored(EditorTheme::PlayGreen, KITE_ICON_CHEVRON_DOWN " Children: %zu attached", hc.Children.size());
                }
            }
            ImGui::Spacing();
        }

        // Prefab Instance Identity Banner & Single Per-Entity-Per-Frame Live Delta Cache
        PrefabInstanceComponent liveDelta;
        bool hasDelta = false;
        UUID selectedNodeUUID{ 0 };
        if (entity.HasComponent<PrefabInstanceComponent>()) {
            const auto& pic = entity.GetComponent<PrefabInstanceComponent>();
            selectedNodeUUID = pic.InstanceNodeUUID;
            Entity instanceRoot = PrefabComposer::FindPrefabInstanceRoot(entity);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.75f, 0.2f, 1.0f));
            ImGui::Text(pic.IsRoot ? "[Prefab Instance]" : "[Prefab Member]");
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGui::TextDisabled("(%s)", std::filesystem::path(pic.SourceAssetPath).filename().string().c_str());

            hasDelta = instanceRoot && PrefabComposer::ComputeInstanceDelta(instanceRoot, liveDelta, m_PhysicsScene);
            const size_t totalDeltas = hasDelta
                ? (liveDelta.PropertyOverrides.size() + liveDelta.ComponentOverrides.size() + liveDelta.RemovedNodeUUIDs.size())
                : 0u;
            if (hasDelta) {
                ImGui::TextDisabled("Overrides: %zu prop(s), %zu comp(s), %zu removed",
                    liveDelta.PropertyOverrides.size(), liveDelta.ComponentOverrides.size(), liveDelta.RemovedNodeUUIDs.size());
            }
            if (instanceRoot) {
                if (totalDeltas > 0) {
                    if (ImGui::SmallButton("Apply to Base##Prefab")) PrefabComposer::ApplyOverridesToBase(instanceRoot, m_PhysicsScene);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Revert All##Prefab")) PrefabComposer::RevertAllOverrides(instanceRoot, m_PhysicsScene, nullptr, true);
                    ImGui::SameLine();
                }
                if (ImGui::SmallButton("Unpack##Prefab")) PrefabComposer::UnpackPrefab(instanceRoot, true);
            } else if (ImGui::SmallButton("Unpack")) {
                entity.RemoveComponent<PrefabInstanceComponent>();
            }
            ImGui::Separator();
        }

        // Reflection-Driven Component Drawing Loop
        InspectorDrawContext ctx;
        ctx.ScenePtr = m_Scene;
        ctx.PhysicsPtr = m_PhysicsScene;
        ctx.SelectedEntity = entity;
        ctx.Panel = this;
        ctx.CachedLiveDelta = hasDelta ? &liveDelta : nullptr;
        ctx.SelectedNodeUUID = selectedNodeUUID;
        ctx.LayerNames = &m_LayerNames;
        ctx.HasActiveRenderSettings = m_HasActiveRenderSettings;
        ctx.ActiveRenderSettings = m_HasActiveRenderSettings ? &m_ActiveRenderSettings : nullptr;
        ctx.BeginTransaction = m_OnBeginSceneTransaction;
        ctx.CommitTransaction = m_OnCommitSceneTransaction;
        ctx.CancelTransaction = m_OnCancelSceneTransaction;

        const auto& registry = m_Scene->GetRegistry();
        const entt::entity handle = static_cast<entt::entity>(entity);
        auto& inspectorReg = ComponentInspectorRegistry::Get();

        auto isBannerOwned = [](std::string_view typeName) {
            return typeName == "TagComponent" ||
                   typeName == "EntityStateComponent" ||
                   typeName == "LayerComponent" ||
                   typeName == "GameplayTagComponent" ||
                   typeName == "HierarchyComponent" ||
                   typeName == "PrefabInstanceComponent";
        };

        for (const TypeDescriptor* desc : ReflectionRegistry::Get().GetAllTypes()) {
            if (!desc || isBannerOwned(desc->TypeName)) continue;
            if (!desc->HasComponentFn || !desc->HasComponentFn(registry, handle)) continue;

            const CustomInspectorEntry* custom = inspectorReg.Find(desc->TypeName);
            if (custom && custom->DrawCardFn) {
                custom->DrawCardFn(ctx);
            } else {
                ReflectedPropertyDrawer::DrawComponentCard(ctx, *desc, custom);
            }
        }

        // Quick drop target when entity has no MeshInstance3D
        if (!entity.HasComponent<MeshInstance3D>()) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.18f, 0.24f, 0.65f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.30f, 0.42f, 0.90f));
            ImGui::Button("+ Drop 3D model (.obj) here to add Mesh", ImVec2(-1.0f, 28.0f));
            ImGui::PopStyleColor(2);
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    std::filesystem::path p(static_cast<const char*>(payload->Data));
                    std::string ext = p.extension().string();
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ext == ".kitemesh" || ext == ".kite" || ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx" ||
                        (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(p)) == AssetKind::Mesh)) {
                        auto loaded = AssetSerializer::LoadMesh(p);
                        auto& mc = entity.AddComponent<MeshInstance3D>(
                            p.string(),
                            loaded.Success ? loaded.SourceData.PatternMode : 1,
                            loaded.Success ? loaded.SourceData.TileScale : 8.0f,
                            loaded.Success ? loaded.SourceData.ColorPrimary : glm::vec4(0.85f, 0.88f, 0.92f, 1.0f),
                            loaded.Success ? loaded.SourceData.ColorSecondary : glm::vec4(0.65f, 0.70f, 0.76f, 1.0f));
                        if (loaded.Success) mc.Source = std::make_shared<KiteMeshSource>(loaded.SourceData);
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::Spacing();
        }

        if (m_CustomComponentDrawer) {
            m_CustomComponentDrawer(entity);
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const float availWidth = ImGui::GetContentRegionAvail().x;
        const float btnWidth = std::min(230.0f, availWidth * 0.85f);
        const float offsetX = (availWidth - btnWidth) * 0.5f;
        if (offsetX > 0.0f) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offsetX);
        if (EditorWidgets::AccentButton(KITE_ICON_PLUS " Add Component", EditorTheme::AccentBlue, ImVec2(btnWidth, 28.0f))) {
            ImGui::OpenPopup("AddComponentPopup");
            m_ComponentSearchFilter[0] = '\0';
        }

        DrawAddComponentPopup(entity);

        const bool inspectorHoveredEnd = ImGui::IsWindowHovered(
            ImGuiHoveredFlags_RootAndChildWindows |
            ImGuiHoveredFlags_AllowWhenBlockedByPopup |
            ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        const bool inspectorFocusedEnd = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        const bool keepTxOpen =
            ImGui::IsPopupOpen("AddComponentPopup") ||
            (inspectorFocusedEnd && ImGui::IsAnyItemActive()) ||
            (inspectorHoveredEnd && ImGui::IsMouseDown(0));
        if (m_InspectorWidgetTxOpen && !keepTxOpen) {
            if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            m_InspectorWidgetTxOpen = false;
        }
    }

    void SceneHierarchyPanel::DrawAddComponentPopup(Entity entity) {
        ImGui::SetNextWindowSize(ImVec2(320.0f, 0.0f));
        if (!ImGui::BeginPopup("AddComponentPopup")) {
            return;
        }

        EditorWidgets::SearchInput("##ComponentSearch", m_ComponentSearchFilter, sizeof(m_ComponentSearchFilter), "Search components...");
        ImGui::Separator();

        const std::string searchQuery = m_ComponentSearchFilter;
        const bool isSearching = !searchQuery.empty();
        auto& registry = m_Scene->GetRegistry();
        const entt::entity handle = static_cast<entt::entity>(entity);

        std::vector<const TypeDescriptor*> addableTypes;
        std::vector<std::string> categories;
        for (const TypeDescriptor* desc : ReflectionRegistry::Get().GetAllTypes()) {
            if (!desc || !desc->CanAddInInspector || !desc->HasComponentFn || !desc->EmplaceDefaultFn) continue;
            addableTypes.push_back(desc);
            if (std::find(categories.begin(), categories.end(), desc->Category) == categories.end()) {
                categories.push_back(desc->Category);
            }
        }
        std::sort(categories.begin(), categories.end());

        auto drawItem = [&](const TypeDescriptor* desc) {
            const bool alreadyAdded = desc->HasComponentFn(registry, handle);
            std::string label = desc->DisplayName.empty() ? desc->TypeName : desc->DisplayName;
            if (alreadyAdded) label += " (Already added)";
            if (alreadyAdded) ImGui::BeginDisabled();
            if (ImGui::MenuItem(label.c_str())) {
                desc->EmplaceDefaultFn(registry, handle);
                if (desc->TypeName == "DirectionalLightComponent" &&
                    registry.all_of<DirectionalLightComponent>(handle)) {
                    auto& dlc = registry.get<DirectionalLightComponent>(handle);
                    dlc.DirectionMode = SunDirectionMode::TransformRotation;
                    if (m_Scene && registry.all_of<TransformComponent>(handle)) {
                        const Entity targetEnt(handle, m_Scene);
                        const auto& tc = registry.get<TransformComponent>(handle);
                        const glm::quat identity(1.0f, 0.0f, 0.0f, 0.0f);
                        if (std::abs(glm::dot(glm::normalize(tc.Rotation), identity)) > 0.99999f) {
                            SceneHierarchyPanel::SyncDirectionalLightTransformFromAngles(targetEnt);
                        } else {
                            SceneHierarchyPanel::SyncDirectionalLightAnglesFromTransform(targetEnt);
                        }
                    }
                }
                m_ComponentSearchFilter[0] = '\0';
                ImGui::CloseCurrentPopup();
            }
            if (alreadyAdded) ImGui::EndDisabled();
        };

        if (isSearching) {
            int matchCount = 0;
            for (const TypeDescriptor* desc : addableTypes) {
                if (!InspectorAccess::ContainsIgnoreCase(desc->DisplayName, searchQuery) &&
                    !InspectorAccess::ContainsIgnoreCase(desc->TypeName, searchQuery)) {
                    continue;
                }
                ++matchCount;
                drawItem(desc);
            }
            if (matchCount == 0) ImGui::TextDisabled("No components match '%s'", searchQuery.c_str());
        } else {
            for (const auto& cat : categories) {
                if (ImGui::BeginMenu(cat.c_str())) {
                    for (const TypeDescriptor* desc : addableTypes) {
                        if (desc->Category != cat) continue;
                        drawItem(desc);
                    }
                    ImGui::EndMenu();
                }
            }
        }

        if (m_CustomAddComponentDrawer) {
            ImGui::Separator();
            m_CustomAddComponentDrawer(entity);
        }

        ImGui::EndPopup();
    }

} // namespace Kite
