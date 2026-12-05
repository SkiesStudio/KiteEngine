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
            if (m_InspectorWidgetTxOpen) {
                if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
                m_InspectorWidgetTxOpen = false;
            }
            return;
        }

        bool drewEntityComponents = false;
        ImGui::SetNextWindowSize(ImVec2(340.0f, 500.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Inspector", nullptr)) {
            const bool hasEntity = (m_SelectedEntity && m_Scene && m_Scene->GetRegistry().valid(static_cast<entt::entity>(m_SelectedEntity)));
            const bool hasAsset = (!m_SelectedAsset.empty() && std::filesystem::exists(m_SelectedAsset));

            // Dual-Context Mode Switcher Tab Bar (Matte segmented tabs)
            if (hasEntity && hasAsset) {
                const float tabWidth = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
                const bool isEntityMode = (m_InspectorMode == InspectorMode::Entity);
                const bool isAssetMode = (m_InspectorMode == InspectorMode::Asset);
                ImDrawList* dl = ImGui::GetWindowDrawList();

                auto drawModeTab = [&](const char* label, bool active) -> bool {
                    const ImVec2 pMin = ImGui::GetCursorScreenPos();
                    const ImVec2 pMax(pMin.x + tabWidth, pMin.y + 24.0f);
                    const bool clicked = ImGui::InvisibleButton(label, ImVec2(tabWidth, 24.0f));
                    const bool hovered = ImGui::IsItemHovered();
                    const ImVec4 bg = active ? EditorTheme::AccentPrimarySoft
                                             : (hovered ? EditorTheme::BgHover : EditorTheme::BgElevated);
                    const ImVec4 border = active ? EditorTheme::AccentPrimary
                                                 : (hovered ? EditorTheme::BorderStrong : EditorTheme::BorderSubtle);
                    EditorWidgets::DrawElevatedSurface(dl, pMin, pMax, bg, 4.0f, false, true, &border);
                    const ImVec2 textSz = ImGui::CalcTextSize(label);
                    const ImVec4 txtCol = active ? EditorTheme::AccentPrimaryHover
                                                 : (hovered ? EditorTheme::TextPrimary : EditorTheme::TextSecondary);
                    dl->AddText(ImVec2(pMin.x + (tabWidth - textSz.x) * 0.5f, pMin.y + (24.0f - textSz.y) * 0.5f),
                                EditorTheme::ToU32(txtCol), label);
                    return clicked;
                };

                if (drawModeTab("Scene Entity", isEntityMode)) {
                    m_InspectorMode = InspectorMode::Entity;
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (drawModeTab("Asset File", isAssetMode)) {
                    m_InspectorMode = InspectorMode::Asset;
                }

                ImGui::Separator();
                ImGui::Spacing();
            }

            if (m_InspectorMode == InspectorMode::Entity && hasEntity) {
                DrawComponents(m_SelectedEntity);
                drewEntityComponents = true;
            } else if (m_InspectorMode == InspectorMode::Asset && hasAsset) {
                DrawAssetProperties(m_SelectedAsset);
            } else if (hasEntity) {
                DrawComponents(m_SelectedEntity);
                drewEntityComponents = true;
            } else if (hasAsset) {
                DrawAssetProperties(m_SelectedAsset);
            } else {
                EditorWidgets::DrawEmptyState(EditorIconId::Select, "No Entity Selected.");

                if (ImGui::BeginPopupContextWindow("PropsCreateEntityPopup",
                        ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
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
        if (!drewEntityComponents && m_InspectorWidgetTxOpen) {
            if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            m_InspectorWidgetTxOpen = false;
        }
    }

} // namespace Kite
