#include "Services/PluginPanelHost.hpp"
#include <string>
#include <vector>

namespace Kite {

void PluginPanelHost::RenderUtilityPanels(PluginServiceSession& services,
                                          ImGuiID rightDockId,
                                          ImGuiID bottomDockId,
                                          std::uint64_t sceneId,
                                          std::uint64_t selectedUUID,
                                          bool isPlayMode) {
    std::vector<RegisteredEditorPanelInfo> panels;
    services.GetRegisteredEditorPanels(panels);
    for (const auto& panel : panels) {
        if (!panel.Open ||
            panel.Kind != SDK::EditorPanelKind::UtilityPanel ||
            panel.DefaultSlot == SDK::EditorPanelSlot::ViewportToolbar) {
            continue;
        }

        ImGuiID targetDock = rightDockId;
        if (panel.DefaultSlot == SDK::EditorPanelSlot::BottomDock && bottomDockId != 0) {
            targetDock = bottomDockId;
        }

        if (targetDock != 0 && !m_DockedOnce.contains(panel.PanelId)) {
            ImGui::SetNextWindowDockID(targetDock, ImGuiCond_FirstUseEver);
            m_DockedOnce.insert(panel.PanelId);
        }

        ImGui::SetNextWindowSize(ImVec2(300.0f, 420.0f), ImGuiCond_FirstUseEver);
        const std::string windowLabel = panel.Title + "###PluginPanel_" + panel.PanelId;
        bool open = panel.Open;
        if (ImGui::Begin(windowLabel.c_str(), &open)) {
            services.DrawRegisteredEditorPanel(panel.PanelId.c_str(), sceneId, selectedUUID, isPlayMode);
        }
        ImGui::End();

        if (!open) {
            services.SetEditorPanelOpen(panel.PanelId.c_str(), false);
        }
    }
}

void PluginPanelHost::DrawWindowMenuItems(PluginServiceSession& services,
                                          std::uint64_t sceneId,
                                          std::uint64_t selectedUUID,
                                          bool isPlayMode) {
    std::vector<RegisteredEditorPanelInfo> panels;
    services.GetRegisteredEditorPanels(panels);
    if (panels.empty()) return;

    if (ImGui::BeginMenu("Plugin Tools")) {
        const std::string activeModeId = services.GetActiveViewportModePanelId();
        if (ImGui::MenuItem("Select Mode (None)", "Esc", activeModeId.empty())) {
            services.SetActiveViewportModePanel(nullptr, sceneId, selectedUUID, isPlayMode);
        }
        ImGui::Separator();
        for (const auto& p : panels) {
            const bool checked = (p.Kind == SDK::EditorPanelKind::ViewportMode) ? (activeModeId == p.PanelId) : p.Open;
            if (ImGui::MenuItem(p.Title.c_str(), nullptr, checked)) {
                if (p.Kind == SDK::EditorPanelKind::ViewportMode) {
                    services.SetActiveViewportModePanel(checked ? nullptr : p.PanelId.c_str(),
                                                        sceneId, selectedUUID, isPlayMode);
                } else {
                    services.SetEditorPanelOpen(p.PanelId.c_str(), !checked);
                }
            }
        }
        ImGui::EndMenu();
    }
}

} // namespace Kite
