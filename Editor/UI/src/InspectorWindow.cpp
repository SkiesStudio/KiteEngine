#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/EditorAssetSpawnHelper.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <imgui.h>
#include <filesystem>

namespace Kite {

    void SceneHierarchyPanel::RenderInspectorWindow(bool* p_propertiesOpen) {
        if (p_propertiesOpen && !*p_propertiesOpen) {
            return;
        }

        ImGui::SetNextWindowSize(ImVec2(340.0f, 500.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Inspector", nullptr)) {
            const bool hasEntity = (m_SelectedEntity && m_Scene && m_Scene->GetRegistry().valid(static_cast<entt::entity>(m_SelectedEntity)));
            const bool hasAsset = (!m_SelectedAsset.empty() && std::filesystem::exists(m_SelectedAsset));

            // Dual-Context Mode Switcher Tab Bar
            if (hasEntity && hasAsset) {
                const float tabWidth = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
                const bool isEntityMode = (m_InspectorMode == InspectorMode::Entity);
                const bool isAssetMode = (m_InspectorMode == InspectorMode::Asset);

                if (isEntityMode) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.45f, 0.85f, 1.0f));
                if (ImGui::Button("Scene Entity", ImVec2(tabWidth, 24.0f))) {
                    m_InspectorMode = InspectorMode::Entity;
                }
                if (isEntityMode) ImGui::PopStyleColor();

                ImGui::SameLine();

                if (isAssetMode) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.45f, 0.85f, 1.0f));
                if (ImGui::Button("Asset File", ImVec2(tabWidth, 24.0f))) {
                    m_InspectorMode = InspectorMode::Asset;
                }
                if (isAssetMode) ImGui::PopStyleColor();

                ImGui::Separator();
                ImGui::Spacing();
            }

            if (m_InspectorMode == InspectorMode::Entity && hasEntity) {
                DrawComponents(m_SelectedEntity);
            } else if (m_InspectorMode == InspectorMode::Asset && hasAsset) {
                DrawAssetProperties(m_SelectedAsset);
            } else if (hasEntity) {
                DrawComponents(m_SelectedEntity);
            } else if (hasAsset) {
                DrawAssetProperties(m_SelectedAsset);
            } else {
                ImGui::Spacing();
                ImGui::TextDisabled("No entity selected.");
                ImGui::TextWrapped("Select an entity in Hierarchy to inspect its components, or drag a 3D model (.obj) from Project to instantiate.");
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                const float availW = ImGui::GetContentRegionAvail().x;
                if (EditorWidgets::AccentButton(KITE_ICON_PLUS " Create Entity", EditorTheme::AccentBlue, ImVec2(availW, 28.0f))) {
                    ImGui::OpenPopup("PropsCreateEntityPopup");
                }

                if (ImGui::BeginPopup("PropsCreateEntityPopup")) {
                    DrawCreateMenu();
                    ImGui::EndPopup();
                }

                // Drag & Drop to instantiate when no entity selected
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                        const char* pathStr = static_cast<const char*>(payload->Data);
                        const std::filesystem::path droppedPath(pathStr);
                        const auto spawnRes = InstantiateSceneAsset(
                            *m_Scene, m_PhysicsScene, droppedPath, glm::vec3(0.0f, 0.0f, 0.0f), nullptr, "Properties drop");
                        if (spawnRes.SpawnedEntity) {
                            m_SelectedEntity = spawnRes.SpawnedEntity;
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
            }
        }
        ImGui::End();
    }

} // namespace Kite
