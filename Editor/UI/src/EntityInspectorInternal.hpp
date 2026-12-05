#pragma once

#include <Kite/EditorIcons.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/ReflectedPropertyDrawer.hpp>
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/UIVectorIcons.hpp>

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Kite {

    struct InspectorAccess {
        static std::vector<std::string> DiscoverCanvasAssets();
        static bool ContainsIgnoreCase(std::string_view str, std::string_view query);
        static bool MatchesFilter(std::string_view text, std::string_view filter);

        static auto& LayerNames(SceneHierarchyPanel& p) { return p.m_LayerNames; }
        static auto& ActiveRenderSettings(SceneHierarchyPanel& p) { return p.m_ActiveRenderSettings; }
        static bool HasActiveRenderSettings(const SceneHierarchyPanel& p) { return p.m_HasActiveRenderSettings; }
        static auto& EntityGraphCache(SceneHierarchyPanel& p) { return p.m_EntityGraphCache; }
        static auto& CustomShaderPickerRef(SceneHierarchyPanel& p) { return p.m_CustomShaderPicker; }
        static auto& MaterialControls(SceneHierarchyPanel& p) { return p.m_MaterialInspectorControls; }
        static auto& PreviewAudioSource(SceneHierarchyPanel& p) { return p.m_EditorPreviewAudioSource; }
        static auto& PreviewAudioPath(SceneHierarchyPanel& p) { return p.m_EditorPreviewPath; }
        static void StopPreviewAudio(SceneHierarchyPanel& p) { p.StopAudioPreview(); }

        static auto& OnOpenMaterialGraph(SceneHierarchyPanel& p) { return p.m_OnOpenMaterialGraphCallback; }
        static auto& OnOpenHLSLStudio(SceneHierarchyPanel& p) { return p.m_OnOpenHLSLStudioCallback; }
        static auto& OnOpenVFXEditor(SceneHierarchyPanel& p) { return p.m_OnOpenVFXEditorCallback; }
        static auto& OnOpenUICanvasDesigner(SceneHierarchyPanel& p) { return p.m_OnOpenUICanvasDesignerCallback; }
        static auto& OnOpenAnimationStudio(SceneHierarchyPanel& p) { return p.m_OnOpenAnimationStudioCallback; }
        static auto& IsPilotingCamera(SceneHierarchyPanel& p) { return p.m_IsPilotingCameraCallback; }
        static auto& TogglePilotCamera(SceneHierarchyPanel& p) { return p.m_TogglePilotCameraCallback; }
    };

    template<typename T, typename UIFunction>
    void DrawCustomComponentCard(
        const std::string& name,
        Entity entity,
        UIFunction uiFunction,
        bool canRemove = true,
        std::function<void(T&)> onRemove = nullptr,
        bool canReset = false,
        std::function<void(T&)> onReset = nullptr)
    {
        if (!entity.HasComponent<T>()) {
            return;
        }
        auto& component = entity.GetComponent<T>();

        bool contextClicked = false;
        const bool open = EditorWidgets::BeginComponentCard(
            name.c_str(),
            name,
            true,
            [&](ImDrawList* dl, ImVec2 iconPos, float iconSize) {
                UIIcons::DrawComponentVectorIcon(dl, iconPos, iconSize, name);
            },
            &contextClicked);

        const std::string settingsPopupId = "ComponentSettings##" + name;
        if (contextClicked) {
            ImGui::OpenPopup(settingsPopupId.c_str());
        }

        bool removeComponent = false;
        if (ImGui::BeginPopup(settingsPopupId.c_str())) {
            if (canReset) {
                if (ImGui::MenuItem("Reset")) {
                    if (onReset) onReset(component);
                    else component = T{};
                }
            } else {
                ImGui::BeginDisabled();
                ImGui::MenuItem("Reset");
                ImGui::EndDisabled();
            }
            ImGui::Separator();
            if (canRemove) {
                if (ImGui::MenuItem("Remove Component")) {
                    removeComponent = true;
                }
            } else {
                ImGui::TextDisabled("Cannot remove required component");
            }
            ImGui::EndPopup();
        }

        if (open) {
            uiFunction(component);
            EditorWidgets::EndComponentCard();
        }

        if (removeComponent) {
            if (onRemove) {
                onRemove(component);
            }
            entity.RemoveComponent<T>();
        }
    }

    void RegisterBuiltinCustomInspectors_Rendering();
    void RegisterBuiltinCustomInspectors_PhysicsAudio();
    void RegisterBuiltinCustomInspectors_Gameplay();

} // namespace Kite
