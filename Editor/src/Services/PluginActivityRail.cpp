#include "Services/PluginActivityRail.hpp"
#include <Kite/EditorIconAtlas.hpp>
#include <Kite/EditorTheme.hpp>
#include <algorithm>
#include <string>

namespace Kite {
namespace {

bool DrawRailIconButton(const char* id,
                        EditorIconId iconId,
                        const std::string& fallbackLabel,
                        bool active,
                        bool accentBar,
                        const char* tooltipTitle,
                        const char* tooltipDesc) {
    constexpr float kBtnSize = 30.0f;
    const ImVec2 pMin = ImGui::GetCursorScreenPos();
    const ImVec2 pMax(pMin.x + kBtnSize, pMin.y + kBtnSize);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(kBtnSize, kBtnSize));
    const bool hovered = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (active) {
        dl->AddRectFilled(pMin, pMax, EditorTheme::ToU32(EditorTheme::AccentPrimarySoft), 5.0f);
        dl->AddRect(pMin, pMax, EditorTheme::ToU32(EditorTheme::AccentPrimary), 5.0f, 0, 1.0f);
        if (accentBar) {
            dl->AddRectFilled(ImVec2(pMin.x - 4.0f, pMin.y + 4.0f),
                              ImVec2(pMin.x - 1.5f, pMax.y - 4.0f),
                              EditorTheme::ToU32(EditorTheme::AccentPrimary), 1.0f);
        }
    } else if (hovered) {
        dl->AddRectFilled(pMin, pMax, EditorTheme::ToU32(EditorTheme::BgHover), 5.0f);
        dl->AddRect(pMin, pMax, EditorTheme::ToU32(EditorTheme::BorderStrong), 5.0f, 0, 1.0f);
    }

    const ImVec2 center((pMin.x + pMax.x) * 0.5f, (pMin.y + pMax.y) * 0.5f);
    const ImVec4 tint = active
        ? EditorTheme::AccentPrimaryHover
        : (hovered ? EditorTheme::TextPrimary : EditorTheme::IconNeutral);
    if (!EditorIconAtlas::Get().DrawCentered(dl, center, 18.0f, iconId, EditorTheme::ToU32(tint))) {
        const char* txt = fallbackLabel.empty() ? "?" : fallbackLabel.c_str();
        const ImVec2 txtSz = ImGui::CalcTextSize(txt);
        dl->AddText(ImVec2(center.x - txtSz.x * 0.5f, center.y - txtSz.y * 0.5f),
                    EditorTheme::ToU32(tint), txt);
    }

    if (hovered && tooltipTitle && tooltipTitle[0] != '\0') {
        ImGui::BeginTooltip();
        ImGui::TextColored(EditorTheme::TextPrimary, "%s", tooltipTitle);
        if (tooltipDesc && tooltipDesc[0] != '\0' && std::string(tooltipDesc) != tooltipTitle) {
            ImGui::TextColored(EditorTheme::TextSecondary, "%s", tooltipDesc);
        }
        ImGui::EndTooltip();
    }

    return clicked;
}

} // namespace

float PluginActivityRail::GetRailWidth(const PluginServiceSession* services) const {
    if (!services) return 0.0f;
    std::vector<RegisteredEditorPanelInfo> panels;
    services->GetRegisteredEditorPanels(panels);
    for (const auto& p : panels) {
        if (p.DefaultSlot != SDK::EditorPanelSlot::ViewportToolbar) {
            return kRailWidth;
        }
    }
    return 0.0f;
}

void PluginActivityRail::RenderRail(PluginServiceSession& services,
                                    ImVec2 pos,
                                    float height,
                                    std::uint64_t sceneId,
                                    std::uint64_t selectedUUID,
                                    bool isPlayMode) {
    std::vector<RegisteredEditorPanelInfo> panels;
    services.GetRegisteredEditorPanels(panels);
    if (panels.empty() || height <= 1.0f) return;

    std::vector<const RegisteredEditorPanelInfo*> modes;
    std::vector<const RegisteredEditorPanelInfo*> utilities;
    for (const auto& p : panels) {
        if (p.DefaultSlot == SDK::EditorPanelSlot::ViewportToolbar) continue;
        if (p.Kind == SDK::EditorPanelKind::ViewportMode) modes.push_back(&p);
        else utilities.push_back(&p);
    }
    if (modes.empty() && utilities.empty()) return;

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(kRailWidth, height));
    ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);

    constexpr ImGuiWindowFlags kRailFlags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBringToFrontOnFocus;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::BgVoid);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 6.0f));

    if (ImGui::Begin("##PluginActivityRail", nullptr, kRailFlags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 winMin = ImGui::GetWindowPos();
        const ImVec2 winMax(winMin.x + ImGui::GetWindowSize().x, winMin.y + ImGui::GetWindowSize().y);
        dl->AddLine(ImVec2(winMax.x - 1.0f, winMin.y), ImVec2(winMax.x - 1.0f, winMax.y),
                    EditorTheme::ToU32(EditorTheme::BorderSubtle), 1.0f);

        const std::string activeModeId = services.GetActiveViewportModePanelId();
        const bool selectActive = activeModeId.empty();
        if (DrawRailIconButton("##RailSelectMode", EditorIconId::Select, "SL",
                               selectActive, true, "Select Mode", "Standard selection and transform gizmos (Esc)")) {
            services.SetActiveViewportModePanel(nullptr, sceneId, selectedUUID, isPlayMode);
        }

        for (const auto* mode : modes) {
            const bool active = (activeModeId == mode->PanelId);
            const std::string btnId = "##RailMode_" + mode->PanelId;
            const EditorIconId iconId = ResolveEditorIconByName(mode->IconName);
            if (DrawRailIconButton(btnId.c_str(), iconId, mode->ShortLabel,
                                   active, true, mode->Title.c_str(), mode->Tooltip.c_str())) {
                if (active) {
                    services.SetActiveViewportModePanel(nullptr, sceneId, selectedUUID, isPlayMode);
                } else {
                    services.SetActiveViewportModePanel(mode->PanelId.c_str(), sceneId, selectedUUID, isPlayMode);
                }
            }
        }

        if (!utilities.empty()) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            for (const auto* util : utilities) {
                const std::string btnId = "##RailUtil_" + util->PanelId;
                const EditorIconId iconId = ResolveEditorIconByName(util->IconName);
                if (DrawRailIconButton(btnId.c_str(), iconId, util->ShortLabel,
                                       util->Open, false, util->Title.c_str(), util->Tooltip.c_str())) {
                    services.SetEditorPanelOpen(util->PanelId.c_str(), !util->Open);
                }
            }
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
}

void PluginActivityRail::RenderOpenPanels(PluginServiceSession& services,
                                          ImGuiID leftDockId,
                                          ImGuiID rightDockId,
                                          ImGuiID bottomDockId,
                                          std::uint64_t sceneId,
                                          std::uint64_t selectedUUID,
                                          bool isPlayMode) {
    std::vector<RegisteredEditorPanelInfo> panels;
    services.GetRegisteredEditorPanels(panels);
    for (const auto& panel : panels) {
        if (!panel.Open || panel.DefaultSlot == SDK::EditorPanelSlot::ViewportToolbar) continue;

        ImGuiID targetDock = leftDockId;
        if (panel.DefaultSlot == SDK::EditorPanelSlot::RightDock && rightDockId != 0) targetDock = rightDockId;
        else if (panel.DefaultSlot == SDK::EditorPanelSlot::BottomDock && bottomDockId != 0) targetDock = bottomDockId;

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
            if (panel.Kind == SDK::EditorPanelKind::ViewportMode) {
                services.SetActiveViewportModePanel(nullptr, sceneId, selectedUUID, isPlayMode);
            } else {
                services.SetEditorPanelOpen(panel.PanelId.c_str(), false);
            }
        }
    }
}

void PluginActivityRail::DrawWindowMenuItems(PluginServiceSession& services,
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
