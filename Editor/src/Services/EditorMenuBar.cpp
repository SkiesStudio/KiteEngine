#include "EditorServicePreamble.hpp"
#include <Kite/ImGuiLayer.hpp>
#include <algorithm>
#include <cfloat>
#include <cmath>

namespace {

    enum class PanelDockGlyph {
        Left,
        Bottom,
        Right
    };

    void DrawMenuBarDivider(ImDrawList* dl, float x, float midY) {
        const float px = std::floor(x) + 0.5f;
        const ImU32 col = Kite::EditorTheme::ToU32(Kite::EditorTheme::BorderSubtle);
        dl->AddLine(ImVec2(px, midY - 8.0f), ImVec2(px, midY + 8.0f), col, 1.0f);
    }

    bool DrawTitlebarQuickIcon(ImDrawList* dl,
                               const char* id,
                               Kite::EditorIconId iconId,
                               bool active,
                               bool enabled,
                               const char* tooltip,
                               float topY) {
        constexpr float kBtnSize = 26.0f;
        constexpr float kIconSize = 16.0f;
        const ImVec2 cursor = ImGui::GetCursorScreenPos();
        const ImVec2 pMin(cursor.x, topY);
        const ImVec2 pMax(cursor.x + kBtnSize, topY + kBtnSize);
        ImGui::SetCursorScreenPos(pMin);

        if (!enabled) {
            ImGui::BeginDisabled();
        }
        const bool clicked = ImGui::InvisibleButton(id, ImVec2(kBtnSize, kBtnSize));
        const bool hovered = enabled && ImGui::IsItemHovered();
        const bool held = enabled && ImGui::IsItemActive();

        if (active) {
            dl->AddRectFilled(pMin, pMax, Kite::EditorTheme::ToU32(Kite::EditorTheme::AccentPrimarySoft), 4.0f);
        } else if (held) {
            dl->AddRectFilled(pMin, pMax, Kite::EditorTheme::ToU32(Kite::EditorTheme::BgActive), 4.0f);
        } else if (hovered) {
            dl->AddRectFilled(pMin, pMax, Kite::EditorTheme::ToU32(Kite::EditorTheme::BgHover), 4.0f);
        }

        const ImVec4 tintVec = !enabled
            ? Kite::EditorTheme::WithAlpha(Kite::EditorTheme::TextMuted, 0.35f)
            : (active
                ? Kite::EditorTheme::AccentPrimaryHover
                : (hovered ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::TextSecondary));
        const ImVec2 iconPos(pMin.x + (kBtnSize - kIconSize) * 0.5f, pMin.y + (kBtnSize - kIconSize) * 0.5f);
        Kite::EditorIconAtlas::Get().Draw(dl, iconPos, kIconSize, iconId, Kite::EditorTheme::ToU32(tintVec));

        if (!enabled) {
            ImGui::EndDisabled();
        }
        if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", tooltip);
        }
        return enabled && clicked;
    }

    bool DrawPanelDockToggle(ImDrawList* dl,
                             const char* id,
                             PanelDockGlyph glyph,
                             bool isOpen,
                             const char* tooltip,
                             float topY) {
        constexpr float kBtnW = 28.0f;
        constexpr float kBtnH = 24.0f;
        const ImVec2 cursor = ImGui::GetCursorScreenPos();
        const ImVec2 pMin(cursor.x, topY);
        const ImVec2 pMax(cursor.x + kBtnW, topY + kBtnH);
        ImGui::SetCursorScreenPos(pMin);

        const bool clicked = ImGui::InvisibleButton(id, ImVec2(kBtnW, kBtnH));
        const bool hovered = ImGui::IsItemHovered();
        const bool held = ImGui::IsItemActive();

        if (held) {
            dl->AddRectFilled(pMin, pMax, Kite::EditorTheme::ToU32(Kite::EditorTheme::BgActive), 4.0f);
        } else if (hovered) {
            dl->AddRectFilled(pMin, pMax, Kite::EditorTheme::ToU32(Kite::EditorTheme::BgHover), 4.0f);
        }

        // Pixel-snapped 15x12 mini layout wireframe
        const float boxW = 15.0f;
        const float boxH = 12.0f;
        const float bx0 = std::floor(pMin.x + (kBtnW - boxW) * 0.5f) + 0.5f;
        const float by0 = std::floor(pMin.y + (kBtnH - boxH) * 0.5f) + 0.5f;
        const float bx1 = bx0 + boxW;
        const float by1 = by0 + boxH;

        const ImVec4 activeTint = hovered ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::TextSecondary;
        const ImU32 strokeCol = Kite::EditorTheme::ToU32(
            isOpen ? activeTint : (hovered ? Kite::EditorTheme::TextSecondary : Kite::EditorTheme::TextMuted));
        const ImU32 fillCol = Kite::EditorTheme::ToU32(
            isOpen ? activeTint : Kite::EditorTheme::WithAlpha(Kite::EditorTheme::TextMuted, 0.25f));

        dl->AddRect(ImVec2(bx0, by0), ImVec2(bx1, by1), strokeCol, 1.5f, 0, 1.0f);
        switch (glyph) {
            case PanelDockGlyph::Left: {
                const float splitX = bx0 + 5.0f;
                dl->AddRectFilled(ImVec2(bx0 + 1.0f, by0 + 1.0f), ImVec2(splitX, by1 - 1.0f), fillCol);
                dl->AddLine(ImVec2(splitX, by0), ImVec2(splitX, by1), strokeCol, 1.0f);
                break;
            }
            case PanelDockGlyph::Bottom: {
                const float splitY = by1 - 4.0f;
                dl->AddRectFilled(ImVec2(bx0 + 1.0f, splitY), ImVec2(bx1 - 1.0f, by1 - 1.0f), fillCol);
                dl->AddLine(ImVec2(bx0, splitY), ImVec2(bx1, splitY), strokeCol, 1.0f);
                break;
            }
            case PanelDockGlyph::Right: {
                const float splitX = bx1 - 5.0f;
                dl->AddRectFilled(ImVec2(splitX, by0 + 1.0f), ImVec2(bx1 - 1.0f, by1 - 1.0f), fillCol);
                dl->AddLine(ImVec2(splitX, by0), ImVec2(splitX, by1), strokeCol, 1.0f);
                break;
            }
        }

        if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", tooltip);
        }
        return clicked;
    }

    void DrawCaptionButtons(ImDrawList* dl,
                            Kite::Window& window,
                            const ImVec2& winMin,
                            const ImVec2& winMax,
                            float startX,
                            float btnW,
                            bool& outCloseClicked) {
        const float barH = winMax.y - winMin.y;
        const float midY = winMin.y + barH * 0.5f;

        ImGui::PushClipRect(winMin, winMax, false);

        // 1. Minimize
        {
            const ImVec2 pMin(startX, winMin.y);
            const ImVec2 pMax(startX + btnW, winMax.y);
            ImGui::SetCursorScreenPos(pMin);
            if (ImGui::InvisibleButton("##TitlebarMinBtn", ImVec2(btnW, barH))) {
                window.Minimize();
            }
            const bool hovered = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive();
            if (held) {
                dl->AddRectFilled(pMin, pMax, Kite::EditorTheme::ToU32(Kite::EditorTheme::BgActive));
            } else if (hovered) {
                dl->AddRectFilled(pMin, pMax, IM_COL32(38, 38, 38, 255));
            }
            const ImU32 glyphCol = Kite::EditorTheme::ToU32(
                hovered ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::TextSecondary);
            const float cx = std::floor(pMin.x + btnW * 0.5f);
            const float ly = std::floor(midY) + 0.5f;
            dl->AddLine(ImVec2(cx - 5.0f, ly), ImVec2(cx + 5.0f, ly), glyphCol, 1.0f);
        }

        // 2. Maximize / Restore
        {
            const float x = startX + btnW;
            const ImVec2 pMin(x, winMin.y);
            const ImVec2 pMax(x + btnW, winMax.y);
            ImGui::SetCursorScreenPos(pMin);
            const bool maximized = window.IsMaximized();
            if (ImGui::InvisibleButton("##TitlebarMaxBtn", ImVec2(btnW, barH))) {
                if (maximized) window.Restore();
                else window.Maximize();
            }
            const bool hovered = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive();
            if (held) {
                dl->AddRectFilled(pMin, pMax, Kite::EditorTheme::ToU32(Kite::EditorTheme::BgActive));
            } else if (hovered) {
                dl->AddRectFilled(pMin, pMax, IM_COL32(38, 38, 38, 255));
            }
            const ImU32 glyphCol = Kite::EditorTheme::ToU32(
                hovered ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::TextSecondary);
            const float cx = std::floor(pMin.x + btnW * 0.5f) + 0.5f;
            const float cy = std::floor(midY) + 0.5f;
            if (maximized) {
                // Overlapping Win11 restore squares
                dl->AddRect(ImVec2(cx - 2.0f, cy - 5.0f), ImVec2(cx + 5.0f, cy + 2.0f), glyphCol, 0.0f, 0, 1.0f);
                dl->AddRectFilled(ImVec2(cx - 5.0f, cy - 2.0f), ImVec2(cx + 2.0f, cy + 5.0f),
                                  hovered ? IM_COL32(38, 38, 38, 255) : Kite::EditorTheme::ToU32(Kite::EditorTheme::BgVoid));
                dl->AddRect(ImVec2(cx - 5.0f, cy - 2.0f), ImVec2(cx + 2.0f, cy + 5.0f), glyphCol, 0.0f, 0, 1.0f);
            } else {
                dl->AddRect(ImVec2(cx - 4.5f, cy - 4.5f), ImVec2(cx + 4.5f, cy + 4.5f), glyphCol, 0.0f, 0, 1.0f);
            }
        }

        // 3. Close
        {
            const float x = startX + btnW * 2.0f;
            const ImVec2 pMin(x, winMin.y);
            const ImVec2 pMax(winMax.x, winMax.y);
            ImGui::SetCursorScreenPos(pMin);
            if (ImGui::InvisibleButton("##TitlebarCloseBtn", ImVec2(pMax.x - pMin.x, barH))) {
                outCloseClicked = true;
            }
            const bool hovered = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive();
            if (held) {
                dl->AddRectFilled(pMin, pMax, IM_COL32(168, 36, 23, 255));
            } else if (hovered) {
                dl->AddRectFilled(pMin, pMax, IM_COL32(196, 43, 28, 255));
            }
            const ImU32 glyphCol = Kite::EditorTheme::ToU32(
                hovered ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::TextSecondary);
            const float cx = std::floor(pMin.x + (pMax.x - pMin.x) * 0.5f);
            const float cy = std::floor(midY);
            dl->AddLine(ImVec2(cx - 4.5f, cy - 4.5f), ImVec2(cx + 4.5f, cy + 4.5f), glyphCol, 1.2f);
            dl->AddLine(ImVec2(cx + 4.5f, cy - 4.5f), ImVec2(cx - 4.5f, cy + 4.5f), glyphCol, 1.2f);
        }

        ImGui::PopClipRect();
    }

    void DrawCenteredTitlebarLabel(ImDrawList* dl,
                                   float centerMinX,
                                   float centerMaxX,
                                   const ImVec2& winMin,
                                   const ImVec2& winMax,
                                   const std::string& projName,
                                   const std::string& sceneName,
                                   bool dirty) {
        const float availW = centerMaxX - centerMinX;
        if (availW < 48.0f) return;

        ImFont* regularFont = Kite::ImGuiLayer::GetTitlebarFont() ? Kite::ImGuiLayer::GetTitlebarFont() : ImGui::GetFont();
        ImFont* boldFont = Kite::ImGuiLayer::GetHeaderFont() ? Kite::ImGuiLayer::GetHeaderFont() : regularFont;
        const float regSize = ImGui::GetFontSize();
        const float boldSize = (boldFont && boldFont->LegacySize > 0.0f) ? boldFont->LegacySize : regSize;

        const std::string prefix = "Kite Engine - ";
        const std::string sep = " - ";
        const std::string dirtyMark = dirty ? " *" : "";

        const float wPrefix = regularFont->CalcTextSizeA(regSize, FLT_MAX, 0.0f, prefix.c_str()).x;
        const float wProj = boldFont->CalcTextSizeA(boldSize, FLT_MAX, 0.0f, projName.c_str()).x;
        const float wSep = regularFont->CalcTextSizeA(regSize, FLT_MAX, 0.0f, sep.c_str()).x;
        const float wScene = regularFont->CalcTextSizeA(regSize, FLT_MAX, 0.0f, sceneName.c_str()).x;
        const float wDirty = dirty ? regularFont->CalcTextSizeA(regSize, FLT_MAX, 0.0f, dirtyMark.c_str()).x : 0.0f;
        const float totalW = wPrefix + wProj + wSep + wScene + wDirty;

        const float globalCenterX = (winMin.x + winMax.x) * 0.5f;
        float textX = globalCenterX - totalW * 0.5f;
        textX = std::clamp(textX, centerMinX, std::max(centerMinX, centerMaxX - totalW));
        const float regY = winMin.y + ((winMax.y - winMin.y) - regSize) * 0.5f;
        const float boldY = winMin.y + ((winMax.y - winMin.y) - boldSize) * 0.5f;

        const ImU32 mutedCol = IM_COL32(158, 158, 158, 255);
        const ImU32 sceneCol = IM_COL32(196, 196, 196, 255);

        dl->PushClipRect(ImVec2(centerMinX, winMin.y), ImVec2(centerMaxX, winMax.y), true);
        float curX = textX;
        dl->AddText(regularFont, regSize, ImVec2(curX, regY), mutedCol, prefix.c_str());
        curX += wPrefix;
        dl->AddText(boldFont, boldSize, ImVec2(curX, boldY), Kite::EditorTheme::ToU32(Kite::EditorTheme::TextPrimary), projName.c_str());
        curX += wProj;
        dl->AddText(regularFont, regSize, ImVec2(curX, regY), mutedCol, sep.c_str());
        curX += wSep;
        dl->AddText(regularFont, regSize, ImVec2(curX, regY), sceneCol, sceneName.c_str());
        curX += wScene;
        if (dirty) {
            dl->AddText(regularFont, regSize, ImVec2(curX, regY), Kite::EditorTheme::ToU32(Kite::EditorTheme::AccentPrimary), dirtyMark.c_str());
        }
        dl->PopClipRect();
    }

} // namespace

void EditorLayer::RenderToolbar(float yPos) {
    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
    const float toolbarHeight = 38.0f;

    ImGui::SetNextWindowPos(ImVec2(mainViewport->WorkPos.x, yPos));
    ImGui::SetNextWindowSize(ImVec2(mainViewport->WorkSize.x, toolbarHeight));
    ImGui::SetNextWindowViewport(mainViewport->ID);

    ImGuiWindowFlags toolbarFlags = ImGuiWindowFlags_NoDocking
                                  | ImGuiWindowFlags_NoTitleBar
                                  | ImGuiWindowFlags_NoResize
                                  | ImGuiWindowFlags_NoMove
                                  | ImGuiWindowFlags_NoScrollbar
                                  | ImGuiWindowFlags_NoSavedSettings;

    m_HasStatusBarFpsAnchor = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 5.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, Kite::EditorTheme::BgElevated);

    if (ImGui::Begin("##FixedTopToolbar", nullptr, toolbarFlags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 winMin = ImGui::GetWindowPos();
        const ImVec2 winMax(winMin.x + ImGui::GetWindowWidth(), winMin.y + toolbarHeight);
        dl->AddLine(ImVec2(winMin.x, winMax.y - 1.0f), ImVec2(winMax.x, winMax.y - 1.0f),
                    Kite::EditorTheme::ToU32(Kite::EditorTheme::BorderSubtle));

        const float btnH = 26.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

        auto DrawToolbarBtn = [&](const char* id,
                                  Kite::EditorIconId iconId,
                                  const ImVec4& iconTint,
                                  const char* label,
                                  float width,
                                  bool active = false,
                                  const ImVec4* activeFill = nullptr,
                                  bool hasDropdownChevron = false) -> bool {
            const ImVec2 pMin = ImGui::GetCursorScreenPos();
            const ImVec2 pMax(pMin.x + width, pMin.y + btnH);
            const bool clicked = ImGui::InvisibleButton(id, ImVec2(width, btnH));
            const bool hovered = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive();

            ImVec4 bg = Kite::EditorTheme::BgElevated;
            ImVec4 border = Kite::EditorTheme::BorderSubtle;
            if (active && activeFill) {
                bg = *activeFill;
                border = Kite::EditorTheme::WithAlpha(*activeFill, 0.90f);
            } else if (held) {
                bg = Kite::EditorTheme::BgActive;
                border = Kite::EditorTheme::BorderStrong;
            } else if (hovered) {
                bg = Kite::EditorTheme::BgHover;
                border = Kite::EditorTheme::BorderStrong;
            }
            Kite::EditorWidgets::DrawElevatedSurface(dl, pMin, pMax, bg, 4.0f, false, true, &border);

            const float iconSize = 14.0f;
            const float padL = 8.0f;
            const ImVec2 textSz = label ? ImGui::CalcTextSize(label) : ImVec2(0.0f, 0.0f);
            const float chevW = hasDropdownChevron ? ImGui::CalcTextSize(KITE_ICON_CHEVRON_DOWN).x + 4.0f : 0.0f;
            const float contentW = iconSize + (label ? 5.0f + textSz.x : 0.0f) + chevW;
            const float startX = pMin.x + (std::max)(padL, (width - contentW) * 0.5f);
            const float midY = (pMin.y + pMax.y) * 0.5f;

            const ImU32 finalIconTint = Kite::EditorTheme::ToU32(
                hovered && !active ? Kite::EditorTheme::TextPrimary : iconTint);
            Kite::EditorIconAtlas::Get().Draw(dl, ImVec2(startX, midY - iconSize * 0.5f), iconSize, iconId, finalIconTint);

            if (label) {
                const ImU32 textCol = Kite::EditorTheme::ToU32(
                    active ? Kite::EditorTheme::TextPrimary
                           : (hovered ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::TextSecondary));
                dl->AddText(ImVec2(startX + iconSize + 5.0f, midY - textSz.y * 0.5f), textCol, label);
            }
            if (hasDropdownChevron) {
                const ImVec2 chevSz = ImGui::CalcTextSize(KITE_ICON_CHEVRON_DOWN);
                dl->AddText(ImVec2(pMax.x - chevSz.x - 6.0f, midY - chevSz.y * 0.5f),
                            Kite::EditorTheme::ToU32(Kite::EditorTheme::TextMuted), KITE_ICON_CHEVRON_DOWN);
            }
            return clicked;
        };

        // --- 1. LEFT CLUSTER: File / Create / Compile ---
        if (DrawToolbarBtn("##ToolbarSaveBtn", Kite::EditorIconId::Save, Kite::EditorTheme::IconNeutral, "Save", 68.0f)) {
            SaveScene();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Save active scene (Ctrl+S)");
        }

        ImGui::SameLine(0.0f, 5.0f);
        if (DrawToolbarBtn("##ToolbarAddBtn", Kite::EditorIconId::Plus, Kite::EditorTheme::IconNeutral, "Add", 72.0f, false, nullptr, true)) {
            ImGui::OpenPopup("ToolbarAddEntityPopup");
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Quickly add Entity, Light, Camera, Mesh, or VFX to Scene");
        }
        if (ImGui::BeginPopup("ToolbarAddEntityPopup")) {
            m_SceneHierarchyPanel.DrawCreateMenu();
            ImGui::EndPopup();
        }

        ImGui::SameLine(0.0f, 5.0f);
        auto& scriptCompiler = Kite::ScriptCompiler::Get();
        const bool isCompilingScripts = scriptCompiler.IsCompiling();
        if (isCompilingScripts) {
            const float time = static_cast<float>(ImGui::GetTime());
            const float pulse = 0.70f + 0.30f * sinf(time * 6.0f);
            const ImVec4 compBg(0.75f * pulse, 0.52f * pulse, 0.14f, 0.90f);
            const int dotCount = (static_cast<int>(time * 3.0f)) % 4;
            const std::string compText = std::string("Compiling") + std::string(dotCount, '.');
            DrawToolbarBtn("##ToolbarCompileBtn", Kite::EditorIconId::Compile, Kite::EditorTheme::TextPrimary,
                           compText.c_str(), 106.0f, true, &compBg);
        } else if (m_ScriptCompileStatusTimer > 0.0f) {
            DrawToolbarBtn("##ToolbarCompileBtn", Kite::EditorIconId::Compile, Kite::EditorTheme::TextPrimary,
                           m_ScriptCompileStatusText.c_str(), 106.0f, true, &m_ScriptCompileStatusColor);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                TriggerScriptCompilationAndReload();
            }
        } else {
            if (DrawToolbarBtn("##ToolbarCompileBtn", Kite::EditorIconId::Compile, Kite::EditorTheme::IconLight, "Compile", 88.0f)) {
                TriggerScriptCompilationAndReload();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("Compile C++ Scripts & Hot-Reload DLL (F9 / Ctrl+B)");
            }
        }

        // --- 2. CENTER CLUSTER: Matte Segmented Transport Capsule + SimSpeed ---
        const float transportPillWidth = 96.0f;
        const float centerClusterWidth = transportPillWidth + 64.0f;
        const float centerTargetX = (mainViewport->WorkSize.x - centerClusterWidth) * 0.5f;
        if (ImGui::GetCursorPosX() + 10.0f < centerTargetX) {
            ImGui::SameLine(centerTargetX);
        } else {
            ImGui::SameLine(0.0f, 12.0f);
        }

        const bool playing = (m_SceneState == SceneState::Play);
        const bool paused = (m_SceneState == SceneState::Pause);

        ImDrawListSplitter transportSplitter;
        Kite::EditorWidgets::BeginSegmentedGroup(transportSplitter, ImVec2(3.0f, 2.0f));
        {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 0.0f));
            const ImVec4 playTint = playing ? Kite::EditorTheme::StopRed : Kite::EditorTheme::PlayGreen;
            if (Kite::EditorWidgets::SegmentedIconButton(
                    "##PlayStop",
                    playing ? Kite::EditorIconId::Stop : Kite::EditorIconId::Play,
                    playing,
                    playing ? "Stop Simulation (F5 / F7)" : "Play Simulation (F5)",
                    ImVec2(28.0f, 22.0f),
                    &playTint)) {
                if (playing) OnSceneStop();
                else OnScenePlay();
            }

            ImGui::SameLine();
            const bool pauseEnabled = (playing || paused);
            const ImVec4 pauseTint = pauseEnabled
                ? (paused ? Kite::EditorTheme::AccentPrimaryHover : Kite::EditorTheme::PauseAmber)
                : Kite::EditorTheme::WithAlpha(Kite::EditorTheme::TextMuted, 0.40f);
            ImGui::BeginDisabled(!pauseEnabled);
            if (Kite::EditorWidgets::SegmentedIconButton(
                    "##PauseResume",
                    Kite::EditorIconId::Pause,
                    paused,
                    paused ? "Resume Simulation (F6)" : "Pause Simulation (F6)",
                    ImVec2(28.0f, 22.0f),
                    &pauseTint)) {
                if (paused) OnScenePlay();
                else OnScenePause();
            }
            ImGui::EndDisabled();

            ImGui::SameLine();
            const ImVec4 stepTint = paused
                ? Kite::EditorTheme::IconNeutral
                : Kite::EditorTheme::WithAlpha(Kite::EditorTheme::TextMuted, 0.40f);
            ImGui::BeginDisabled(!paused);
            if (Kite::EditorWidgets::SegmentedIconButton(
                    "##StepFrame",
                    Kite::EditorIconId::StepForward,
                    false,
                    "Step 1 Frame (O) - pause the simulation first",
                    ImVec2(28.0f, 22.0f),
                    &stepTint)) {
                m_StepSingleFrame = true;
            }
            ImGui::EndDisabled();
            ImGui::PopStyleVar();
        }
        Kite::EditorWidgets::EndSegmentedGroup(transportSplitter, ImVec2(3.0f, 2.0f), 5.0f);

        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetNextItemWidth(52.0f);
        ImGui::DragFloat("##SimSpeed", &m_SimulationSpeed, 0.05f, 0.1f, 2.0f, "%.1fx");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Simulation Speed Multiplier (0.1x - 2.0x)");
        }

        // --- 3. RIGHT CLUSTER: Plugins & Project Settings (Never clipped) ---
        const float pluginsW = 80.0f;
        const float settingsW = 84.0f;
        const float rightClusterWidth = pluginsW + 6.0f + settingsW + 10.0f;
        const float rightTargetX = mainViewport->WorkSize.x - rightClusterWidth;
        if (ImGui::GetCursorPosX() + 8.0f < rightTargetX) {
            ImGui::SameLine(rightTargetX);
        } else {
            ImGui::SameLine(0.0f, 8.0f);
        }

        if (DrawToolbarBtn("##ToolbarPluginsBtn", Kite::EditorIconId::Plugins, Kite::EditorTheme::IconNeutral, "Plugins", pluginsW, m_ShowPluginsPanel)) {
            m_ShowPluginsPanel = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Open Engine & Project Plugins Manager");
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (DrawToolbarBtn("##ToolbarSettingsBtn", Kite::EditorIconId::Settings, Kite::EditorTheme::IconNeutral, "Settings", settingsW, m_ShowProjectSettingsModal)) {
            m_ShowProjectSettingsModal = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Open Project Settings & Graphics RHI Configuration (Ctrl+Shift+P)");
        }

        ImGui::PopStyleVar(); // FrameRounding
    }
    ImGui::End();
    ImGui::PopStyleColor(); // WindowBg
    ImGui::PopStyleVar(2);
}


void EditorLayer::RenderMainMenuBar() {
    // 1. Unified Integrated Top Chrome / Custom Win32 Titlebar (Lucky-Engine 36px Graphite Void Strip)
    constexpr float kTitlebarHeight = 36.0f;
    ImFont* titlebarFont = Kite::ImGuiLayer::GetTitlebarFont();
    if (titlebarFont) {
        ImGui::PushFont(titlebarFont, titlebarFont->LegacySize);
    }
    const float fontH = ImGui::GetFontSize();
    const float menuPadY = std::max(4.0f, (kTitlebarHeight - fontH) * 0.5f);

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, menuPadY));
    m_HasStatusBarFpsAnchor = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 4.0f));
    ImGui::PushStyleColor(ImGuiCol_MenuBarBg, Kite::EditorTheme::BgVoid);

    const bool barOpen = ImGui::BeginMainMenuBar();
    if (barOpen) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 winMin = ImGui::GetWindowPos();
        const ImVec2 winSize = ImGui::GetWindowSize();
        const ImVec2 winMax(winMin.x + winSize.x, winMin.y + winSize.y);
        const float midY = winMin.y + winSize.y * 0.5f;

        // Bottom 1px separator across entire bar width
        dl->PushClipRect(winMin, winMax, false);
        dl->AddLine(ImVec2(winMin.x, winMax.y - 0.5f), ImVec2(winMax.x, winMax.y - 0.5f),
                    Kite::EditorTheme::ToU32(Kite::EditorTheme::BorderSubtle), 1.0f);
        dl->PopClipRect();
        if (ImGui::BeginMenu("File")) {
            // Project Management
            if (ImGui::MenuItem("New Project...")) {
                NewProject();
            }
            if (ImGui::MenuItem("Open Project...", "Ctrl+Shift+O")) {
                OpenProject();
            }
            if (ImGui::MenuItem("Save Project")) {
                SaveProject();
            }
            if (ImGui::MenuItem("Save Project As...")) {
                SaveProjectAs();
            }
            if (ImGui::MenuItem("Project Settings...", "Ctrl+Shift+P")) {
                m_ShowProjectSettingsModal = true;
            }
            ImGui::Separator();

            // Scene Operations
            if (ImGui::MenuItem("New Scene", "Ctrl+N")) {
                NewScene();
            }
            if (ImGui::MenuItem("Open Scene...", "Ctrl+O")) {
                OpenScene();
            }
            if (ImGui::MenuItem("Save Scene", "Ctrl+S")) {
                SaveScene();
            }
            if (ImGui::MenuItem("Save Scene As...", "Ctrl+Shift+S")) {
                SaveSceneAs();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Export Standalone Game...", "Ctrl+Shift+E")) {
                m_ShowExportGameModal = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Reset Simulation", "Ctrl+R")) {
                ResetSimulation();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Exit", "Alt+F4")) {
                RequestClose();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Edit")) {
            const bool canEditHistory = (m_SceneState == SceneState::Edit && !WorkFrozen());
            const std::string undoLabel = m_SceneHistory.CanUndo()
                ? ("Undo " + std::string(m_SceneHistory.GetUndoLabel()))
                : "Undo";
            const std::string redoLabel = m_SceneHistory.CanRedo()
                ? ("Redo " + std::string(m_SceneHistory.GetRedoLabel()))
                : "Redo";
            if (ImGui::MenuItem(undoLabel.c_str(), "Ctrl+Z", false, canEditHistory && m_SceneHistory.CanUndo())) {
                UndoSceneEdit();
            }
            if (ImGui::MenuItem(redoLabel.c_str(), "Ctrl+Y", false, canEditHistory && m_SceneHistory.CanRedo())) {
                RedoSceneEdit();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Editor Preferences...")) {
                m_EditorPreferences.Open();
            }
            if (ImGui::MenuItem("Plugins...")) {
                m_ShowPluginsPanel = true;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Asset")) {
            if (ImGui::MenuItem("Compile Modified Assets", "Ctrl+Shift+B")) {
                CompileAndHotReloadAssets(false);
            }
            if (ImGui::MenuItem("Rebuild All Binary Caches", "Shift+F9")) {
                CompileAndHotReloadAssets(true);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Build")) {
            bool canCompile = !Kite::ScriptCompiler::Get().IsCompiling();
            if (ImGui::MenuItem("Compile Scripts", "F9 / Ctrl+B", false, canCompile)) {
                TriggerScriptCompilationAndReload();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Export Standalone Game (Package .kitepak)...", "Ctrl+Shift+E")) {
                m_ShowExportGameModal = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Open in Visual Studio")) {
                OpenInVisualStudio();
            }
            if (ImGui::MenuItem("Open Scripts Directory")) {
                OpenScriptsDirectory();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Entity")) {
            if (ImGui::MenuItem("Create Empty Entity")) {
                if (m_SceneState == SceneState::Edit && m_Scene && !WorkFrozen()) {
                    m_SceneHistory.BeginTransaction(*m_Scene, "Create Entity", {}, m_PhysicsScene.get(), &m_SerializerContext);
                }
                auto entity = m_Scene->CreateEntity("Empty Entity");
                entity.AddComponent<Kite::TransformComponent>();
                m_SceneHierarchyPanel.SetSelectedEntity(entity);
                if (m_SceneState == SceneState::Edit && m_Scene) {
                    if (m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false)) {
                        UpdateWindowTitle();
                    }
                }
            }
            ImGui::Separator();
            if (ImGui::BeginMenu("3D Object")) {
                if (ImGui::MenuItem("Cube")) {
                    m_SceneHierarchyPanel.CreatePrimitive(0, glm::vec3(0.0f, 0.5f, 0.0f));
                }
                if (ImGui::MenuItem("Sphere")) {
                    m_SceneHierarchyPanel.CreatePrimitive(1, glm::vec3(0.0f, 1.0f, 0.0f));
                }
                if (ImGui::MenuItem("Cylinder")) {
                    m_SceneHierarchyPanel.CreatePrimitive(2, glm::vec3(0.0f, 0.5f, 0.0f));
                }
                if (ImGui::MenuItem("Cone")) {
                    m_SceneHierarchyPanel.CreatePrimitive(3, glm::vec3(0.0f, 0.5f, 0.0f));
                }
                if (ImGui::MenuItem("Plane")) {
                    m_SceneHierarchyPanel.CreatePrimitive(4, glm::vec3(0.0f, 0.0f, 0.0f));
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Physics Templates")) {
                if (ImGui::MenuItem("Dynamic Box (Falling)")) {
                    m_SceneHierarchyPanel.CreatePrimitive(0, glm::vec3(0.0f, 2.0f, 0.0f), true);
                }
                if (ImGui::MenuItem("Dynamic Sphere (Falling)")) {
                    m_SceneHierarchyPanel.CreatePrimitive(1, glm::vec3(0.0f, 2.0f, 0.0f), true);
                }
                ImGui::EndMenu();
            }
            DrawPluginCreateEntityMenuItems();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Simulation")) {
            if (ImGui::MenuItem("Play", "F5", m_SceneState == SceneState::Play, m_SceneState != SceneState::Play)) {
                OnScenePlay();
            }
            if (ImGui::MenuItem("Pause", "F6", m_SceneState == SceneState::Pause, m_SceneState == SceneState::Play)) {
                OnScenePause();
            }
            if (ImGui::MenuItem("Stop", "F7", m_SceneState == SceneState::Edit, m_SceneState != SceneState::Edit)) {
                OnSceneStop();
            }
            if (ImGui::MenuItem("Step 1 Frame", "O", false, m_SceneState == SceneState::Pause)) {
                m_StepSingleFrame = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Reset Scene", "Ctrl+R")) {
                ResetSimulation();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Gizmo")) {
            if (ImGui::MenuItem("Select Tool", "Q", m_GizmoType == -1)) {
                m_GizmoType = -1;
            }
            if (ImGui::MenuItem("Translate", "W", m_GizmoType == ImGuizmo::OPERATION::TRANSLATE)) {
                m_GizmoType = ImGuizmo::OPERATION::TRANSLATE;
            }
            if (ImGui::MenuItem("Rotate", "E", m_GizmoType == ImGuizmo::OPERATION::ROTATE)) {
                m_GizmoType = ImGuizmo::OPERATION::ROTATE;
            }
            if (ImGui::MenuItem("Scale", "R", m_GizmoType == ImGuizmo::OPERATION::SCALE)) {
                m_GizmoType = ImGuizmo::OPERATION::SCALE;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Local Coordinates", nullptr, m_GizmoModeLocal)) {
                m_GizmoModeLocal = !m_GizmoModeLocal;
            }
            if (ImGui::MenuItem("Grid Snapping", nullptr, m_SnapEnabled)) {
                m_SnapEnabled = !m_SnapEnabled;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            ImGui::MenuItem("Hierarchy", nullptr, &m_ShowSceneHierarchy);
            ImGui::MenuItem("Inspector", nullptr, &m_ShowProperties);
            ImGui::MenuItem("Console", nullptr, &m_ShowConsole);
            ImGui::MenuItem("Project", nullptr, &m_ShowContentBrowser);
            ImGui::MenuItem("Prefab Studio", nullptr, &m_ShowPrefabStudio);
            ImGui::MenuItem("UI Library", nullptr, &m_ShowUIPalette);
            const WorkspaceTab* activeStudio = FindWorkspaceTab(m_ActiveWorkspaceTabID);
            const bool canvasWorkspaceActive = (activeStudio && activeStudio->Kind == WorkspaceTabKind::CanvasStudio);
            if (ImGui::MenuItem("UI Canvas Studio", nullptr, canvasWorkspaceActive)) {
                if (canvasWorkspaceActive) {
                    m_ActiveWorkspaceTabID = 0;
                } else {
                    ActivateOrCreateWorkspaceTab(WorkspaceTabKind::CanvasStudio);
                }
            }
            if (ImGui::MenuItem("New UI Canvas Tab")) {
                CreateCanvasStudioTab(true);
            }
            const bool matWorkspaceActive = (activeStudio && activeStudio->Kind == WorkspaceTabKind::MaterialGraph);
            if (ImGui::MenuItem("Material Graph Studio", nullptr, matWorkspaceActive)) {
                if (matWorkspaceActive) {
                    m_ActiveWorkspaceTabID = 0;
                } else {
                    ActivateOrCreateWorkspaceTab(WorkspaceTabKind::MaterialGraph);
                }
            }
            if (ImGui::MenuItem("New Material Graph Tab")) {
                CreateMaterialGraphTab(true);
            }
            const bool animWorkspaceActive = (activeStudio && activeStudio->Kind == WorkspaceTabKind::Animation);
            if (ImGui::MenuItem("Animation Studio", nullptr, animWorkspaceActive)) {
                if (animWorkspaceActive) {
                    m_ActiveWorkspaceTabID = 0;
                } else {
                    ActivateOrCreateWorkspaceTab(WorkspaceTabKind::Animation);
                }
            }
            if (ImGui::MenuItem("New Animation Studio Tab")) {
                CreateAnimationStudioTab(true);
            }
            const bool vfxWorkspaceActive = (activeStudio && activeStudio->Kind == WorkspaceTabKind::VFX);
            if (ImGui::MenuItem("VFX Studio", nullptr, vfxWorkspaceActive)) {
                if (vfxWorkspaceActive) {
                    m_ActiveWorkspaceTabID = 0;
                } else {
                    ActivateOrCreateWorkspaceTab(WorkspaceTabKind::VFX);
                }
            }
            if (ImGui::MenuItem("New VFX Studio Tab")) {
                CreateVFXStudioTab(true);
            }
            if (ImGui::BeginMenu("Developer / Advanced")) {
                ImGui::MenuItem("HLSL Shader Studio", nullptr, &m_ShowHLSLStudio);
                ImGui::EndMenu();
            }
            ImGui::MenuItem("Plugins", nullptr, &m_ShowPluginsPanel);
            if (m_PluginSession && !WorkFrozen()) {
                const std::uint64_t activeSceneId = m_Scene ? m_Scene->GetInstanceId() : 0ull;
                const auto selEnt = m_SceneHierarchyPanel.GetSelectedEntity();
                const std::uint64_t selUUID = selEnt ? static_cast<std::uint64_t>(selEnt.GetUUID()) : 0ull;
                m_PluginPanelHost.DrawWindowMenuItems(
                    m_PluginSession->RuntimeServices(),
                    activeSceneId,
                    selUUID,
                    m_SceneState != SceneState::Edit);
            }
            ImGui::MenuItem("FPS & Hardware Monitor", nullptr, &m_ShowFpsOverlay);
            ImGui::MenuItem("World Partition", nullptr, &m_ShowWorldPartition);
            ImGui::MenuItem("Profiler & Diagnostics", nullptr, &m_ShowTelemetry);
            ImGui::MenuItem("NavMesh Baker", nullptr, &m_ShowNavMeshBaker);
            ImGui::MenuItem("Physics Wireframe", "F1", &m_ShowPhysicsDebug);
            if (ImGui::BeginMenu("Nanite Visualization")) {
                for (uint32_t i = 0u; i < Kite::kNaniteVisualizeModeCount; ++i) {
                    const auto mode = static_cast<Kite::NaniteVisualizeMode>(i);
                    if (ImGui::MenuItem(Kite::NaniteVisualizeModeName(mode), nullptr, m_NaniteVisualizeMode == mode)) {
                        m_NaniteVisualizeMode = mode;
                    }
                }
                ImGui::Separator();
                ImGui::MenuItem("Freeze Nanite LOD Cut", nullptr, &m_FreezeNaniteLODCut);
                ImGui::EndMenu();
            }
            if (m_RHIViewport && m_RHIViewport->IsValid()) {
                bool isHDR = m_RHIViewport->IsHDR();
                if (ImGui::MenuItem("HDR Viewport (RGBA16_FLOAT)", nullptr, &isHDR)) {
                    m_RHIViewport->SetHDR(isHDR);
                    ClearRHIViewport();
                }
            }
            if (ImGui::BeginMenu("Rendering Features")) {
                bool fxChanged = false;
                fxChanged |= ImGui::MenuItem("Real-Time Shadows", nullptr, &m_EnableShadows);
                if (m_EnableShadows) {
                    fxChanged |= ImGui::MenuItem("Virtual Shadow Maps (M29)", nullptr, &m_EnableVirtualShadowMaps);
                }
                fxChanged |= ImGui::MenuItem("Skybox & IBL Environment", nullptr, &m_EnableSkybox);
                fxChanged |= ImGui::MenuItem("Screen-Space Reflections (SSR)", nullptr, &m_EnableSSR);
                fxChanged |= ImGui::MenuItem("Planar Reflections", nullptr, &m_EnablePlanarReflections);
                fxChanged |= ImGui::MenuItem("Ambient Occlusion (GTAO)", nullptr, &m_EnableGTAO);
                fxChanged |= ImGui::MenuItem("Contact Shadows", nullptr, &m_EnableContactShadows);
                fxChanged |= ImGui::MenuItem("Subsurface Scattering (SSS)", nullptr, &m_EnableSubsurfaceScattering);
                fxChanged |= ImGui::MenuItem("Physically Based Bloom", nullptr, &m_EnableBloom);
                bool fogEnabled = IsViewportFogEnabled();
                if (ImGui::MenuItem("Volumetric Fog", nullptr, &fogEnabled)) { m_ViewportFogOverride = fogEnabled; fxChanged = true; }
                if (m_ViewportFogOverride.has_value() && ImGui::MenuItem("Use Scene Fog Setting")) {
                    m_ViewportFogOverride.reset();
                    fxChanged = true;
                }
                fxChanged |= ImGui::MenuItem("Tone Mapping", nullptr, &m_EnableToneMapping);
                fxChanged |= ImGui::MenuItem("Auto-Exposure", nullptr, &m_EnableAutoExposure);
                bool ddgiEnabled = IsViewportDDGIEnabled();
                if (ImGui::MenuItem("Experimental DDGI", nullptr, &ddgiEnabled)) { m_ViewportDDGIOverride = ddgiEnabled; fxChanged = true; }
                if (m_ViewportDDGIOverride.has_value() && ImGui::MenuItem("Use Scene DDGI Setting")) {
                    m_ViewportDDGIOverride.reset();
                    fxChanged = true;
                }
                fxChanged |= ImGui::MenuItem("FXAA (Single-Sample)", nullptr, &m_EnableFXAA);
                fxChanged |= ImGui::MenuItem("Temporal Anti-Aliasing (TAA)", nullptr, &m_EnableTAA);
                if (ImGui::BeginMenu("MSAA Samples")) {
                    for (int count : { 1, 2, 4, 8 }) {
                        const std::string label = count == 1 ? "1x (Off)" : (std::to_string(count) + "x");
                        if (ImGui::MenuItem(label.c_str(), nullptr, m_MSAASamples == count)) { m_MSAASamples = count; fxChanged = true; }
                    }
                    ImGui::EndMenu();
                }
                if (fxChanged) SyncEditorRenderSettingsToProject();
                ImGui::EndMenu();
            }
            ImGui::Separator();
            bool isMaximized = Kite::Application::Get().GetWindow().IsMaximized();
            if (ImGui::MenuItem(isMaximized ? "Restore Window" : "Maximize Window", "F11")) {
                if (isMaximized) {
                    Kite::Application::Get().GetWindow().Restore();
                } else {
                    Kite::Application::Get().GetWindow().Maximize();
                }
            }
            if (ImGui::MenuItem("Reset Default Layout")) {
                m_ResetLayout = true;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Camera")) {
            bool isGameCam = (m_SceneState == SceneState::Play && !m_UseEditorCameraInPlay);
            if (ImGui::MenuItem("Game View (Primary Camera)", "F2", isGameCam)) {
                m_UseEditorCameraInPlay = false;
            }
            if (ImGui::MenuItem("Eject Free-Fly Camera", "F2", !isGameCam)) {
                m_UseEditorCameraInPlay = true;
                SnapEditorCameraToGameplayView();
            }
            ImGui::EndMenu();
        }

        // --- Left Zone Part 2: Divider + 5 Monochrome SVG Quick-Action Buttons ---
        const float iconTopY = winMin.y + (winSize.y - 26.0f) * 0.5f;
        const float divLeftX = ImGui::GetCursorScreenPos().x + 4.0f;
        DrawMenuBarDivider(dl, divLeftX, midY);
        ImGui::SetCursorScreenPos(ImVec2(divLeftX + 8.0f, iconTopY));

        if (DrawTitlebarQuickIcon(dl, "##TitlebarSaveBtn", Kite::EditorIconId::Save,
                                  false, true, "Save Scene (Ctrl+S)", iconTopY)) {
            SaveScene();
        }
        ImGui::SameLine(0.0f, 2.0f);
        const bool canUndoQuick = (m_SceneState == SceneState::Edit && !WorkFrozen() && m_SceneHistory.CanUndo());
        if (DrawTitlebarQuickIcon(dl, "##TitlebarUndoBtn", Kite::EditorIconId::Undo,
                                  false, canUndoQuick, "Undo Last Edit (Ctrl+Z)", iconTopY)) {
            UndoSceneEdit();
        }
        ImGui::SameLine(0.0f, 2.0f);
        const bool compilingQuick = Kite::ScriptCompiler::Get().IsCompiling();
        if (DrawTitlebarQuickIcon(dl, "##TitlebarCompileBtn", Kite::EditorIconId::Compile,
                                  compilingQuick, !compilingQuick, "Compile C++ Scripts & Hot-Reload (F9 / Ctrl+B)", iconTopY)) {
            TriggerScriptCompilationAndReload();
        }
        ImGui::SameLine(0.0f, 2.0f);
        if (DrawTitlebarQuickIcon(dl, "##TitlebarPluginsBtn", Kite::EditorIconId::Plugins,
                                  m_ShowPluginsPanel, true, "Toggle Plugins Manager", iconTopY)) {
            m_ShowPluginsPanel = !m_ShowPluginsPanel;
        }
        ImGui::SameLine(0.0f, 2.0f);
        if (DrawTitlebarQuickIcon(dl, "##TitlebarSettingsBtn", Kite::EditorIconId::Settings,
                                  m_ShowProjectSettingsModal, true, "Project Settings (Ctrl+Shift+P)", iconTopY)) {
            m_ShowProjectSettingsModal = true;
        }

        const float leftInteractiveEndX = (ImGui::GetCursorScreenPos().x - winMin.x) + 8.0f;

        // --- Right Zone: 3 Panel Dock Toggles + Native Win32 Caption Controls ---
        auto& window = Kite::Application::Get().GetWindow();
        const bool hasCustomTitlebar = window.HasCustomTitlebar();
        constexpr float kToggleBtnW = 28.0f;
        constexpr float kToggleGap = 2.0f;
        constexpr float kCaptionBtnW = 46.0f;
        const float togglesTotalW = kToggleBtnW * 3.0f + kToggleGap * 2.0f;
        const float captionTotalW = hasCustomTitlebar ? (14.0f + kCaptionBtnW * 3.0f) : 10.0f;
        const float rightClusterStartX = winMax.x - togglesTotalW - captionTotalW;
        const float dockTopY = winMin.y + (winSize.y - 24.0f) * 0.5f;

        if (rightClusterStartX > winMin.x + leftInteractiveEndX + 8.0f) {
            ImGui::SetCursorScreenPos(ImVec2(rightClusterStartX, dockTopY));
            if (DrawPanelDockToggle(dl, "##TitlebarDockLeftBtn", PanelDockGlyph::Left,
                                    m_ShowSceneHierarchy, "Toggle Left Panel (Hierarchy)", dockTopY)) {
                m_ShowSceneHierarchy = !m_ShowSceneHierarchy;
            }
            ImGui::SameLine(0.0f, kToggleGap);

            const bool bottomOpen = (m_ShowConsole || m_ShowContentBrowser);
            if (DrawPanelDockToggle(dl, "##TitlebarDockBottomBtn", PanelDockGlyph::Bottom,
                                    bottomOpen, "Toggle Bottom Panels (Console & Project)", dockTopY)) {
                const bool nextState = !bottomOpen;
                m_ShowConsole = nextState;
                m_ShowContentBrowser = nextState;
            }
            ImGui::SameLine(0.0f, kToggleGap);

            if (DrawPanelDockToggle(dl, "##TitlebarDockRightBtn", PanelDockGlyph::Right,
                                    m_ShowProperties, "Toggle Right Panel (Inspector)", dockTopY)) {
                m_ShowProperties = !m_ShowProperties;
            }

            if (hasCustomTitlebar) {
                const float divRightX = rightClusterStartX + togglesTotalW + 7.0f;
                DrawMenuBarDivider(dl, divRightX, midY);

                bool closeClicked = false;
                DrawCaptionButtons(dl, window, winMin, winMax, winMax.x - kCaptionBtnW * 3.0f, kCaptionBtnW, closeClicked);
                if (closeClicked) {
                    RequestClose();
                }
            }
        }

        const float rightExcludeWidth = (winMax.x - rightClusterStartX) + 8.0f;

        // --- Center Zone: Draggable Title Label ---
        std::string projName = "Sandbox";
        if (auto activeProj = Kite::Project::GetActive()) {
            projName = activeProj->GetConfig().Name;
        } else if (!m_CurrentProjectPath.empty()) {
            projName = Kite::PathToUtf8(m_CurrentProjectPath.stem());
        }
        const std::string sceneName = m_CurrentScenePath.empty() ? "Untitled" : Kite::PathToUtf8(m_CurrentScenePath.filename());
        DrawCenteredTitlebarLabel(dl,
                                  winMin.x + leftInteractiveEndX + 12.0f,
                                  rightClusterStartX - 12.0f,
                                  winMin,
                                  winMax,
                                  projName,
                                  sceneName,
                                  m_SceneHistory.IsDirty());

        // Sync live physical hit-test regions with Win32 WndProc (for HTCAPTION drag & snap)
        if (hasCustomTitlebar) {
            const ImVec2 fbScale = ImGui::GetIO().DisplayFramebufferScale;
            const float scaleX = fbScale.x > 0.0f ? fbScale.x : 1.0f;
            const float scaleY = fbScale.y > 0.0f ? fbScale.y : 1.0f;
            const bool anyPopupOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
            window.SetCustomTitlebarMetrics(
                static_cast<Kite::u32>(std::max(1.0f, winSize.y * scaleY)),
                static_cast<Kite::u32>(std::max(0.0f, leftInteractiveEndX * scaleX)),
                static_cast<Kite::u32>(std::max(0.0f, rightExcludeWidth * scaleX)),
                !anyPopupOpen);
        }

        ImGui::EndMainMenuBar();
    }

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
    if (titlebarFont) {
        ImGui::PopFont();
    }
}

void EditorLayer::RenderStatusBar() {
    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
    const float statusBarHeight = 24.0f;
    const ImVec2 statusBarPos = ImVec2(mainViewport->WorkPos.x, mainViewport->WorkPos.y + mainViewport->WorkSize.y - statusBarHeight);
    const ImVec2 statusBarSize = ImVec2(mainViewport->WorkSize.x, statusBarHeight);

    ImGui::SetNextWindowPos(statusBarPos);
    ImGui::SetNextWindowSize(statusBarSize);
    ImGui::SetNextWindowViewport(mainViewport->ID);

    ImGuiWindowFlags statusFlags = ImGuiWindowFlags_NoDocking
                                 | ImGuiWindowFlags_NoTitleBar
                                 | ImGuiWindowFlags_NoResize
                                 | ImGuiWindowFlags_NoMove
                                 | ImGuiWindowFlags_NoScrollbar
                                 | ImGuiWindowFlags_NoSavedSettings;

    m_HasStatusBarFpsAnchor = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 3.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, Kite::EditorTheme::BgVoid);

    if (ImGui::Begin("##UnityStatusBar", nullptr, statusFlags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddLine(statusBarPos, ImVec2(statusBarPos.x + statusBarSize.x, statusBarPos.y),
                    Kite::EditorTheme::ToU32(Kite::EditorTheme::BorderSubtle));

        if (m_CompileNotificationTimer > 0.0f) {
            ImGui::TextColored(Kite::EditorTheme::PlayGreen, KITE_ICON_CIRCLE_CHECK " %s", m_CompileNotificationMessage.c_str());
        } else if (m_SceneState == SceneState::Play) {
            ImGui::TextColored(Kite::EditorTheme::PlayGreen, KITE_ICON_PLAY " Play Mode Active  ·  WASD/Arrows move, Space brake, C switch camera");
        } else if (m_SceneState == SceneState::Pause) {
            ImGui::TextColored(Kite::EditorTheme::PauseAmber, KITE_ICON_PAUSE " Simulation Paused  ·  Hold RMB+WASD or drag gizmos");
        } else {
            ImGui::TextColored(Kite::EditorTheme::TextSecondary, KITE_ICON_CIRCLE_CHECK " Ready");
        }

        const auto perfStats = m_FpsOverlay.GetStatsSnapshot();
        const float fps = perfStats.DisplayFps > 0.0f
            ? perfStats.DisplayFps
            : (m_LastDeltaTime > 0.0f ? 1.0f / m_LastDeltaTime : 0.0f);
        const float ms = perfStats.DisplayFrameMs > 0.0f
            ? perfStats.DisplayFrameMs
            : (m_LastDeltaTime * 1000.0f);
        const char* rhiName = "Direct3D 12";
        if (Kite::RHI::RHIDevice::Get().IsNativeReady() && Kite::RHI::RHIDevice::Get().GetBackend() == Kite::RHI::RHIType::Vulkan) {
            rhiName = "Vulkan 1.3";
        }

        const std::string sceneName = m_CurrentScenePath.empty() ? "Untitled Scene" : Kite::PathToUtf8(m_CurrentScenePath.filename());
        const std::string prefixText = std::string(rhiName) + "  |  ";
        const std::string fpsText = std::to_string(static_cast<int>(fps)) + " FPS (" + std::to_string(static_cast<int>(ms)) + " ms)";
        const std::string suffixText = "  |  " + sceneName;

        const ImVec2 prefixSz = ImGui::CalcTextSize(prefixText.c_str());
        const ImVec2 fpsSz = ImGui::CalcTextSize(fpsText.c_str());
        const ImVec2 suffixSz = ImGui::CalcTextSize(suffixText.c_str());
        const float textWidth = prefixSz.x + fpsSz.x + suffixSz.x;
        const float rightX = statusBarSize.x - textWidth - 14.0f;
        if (rightX > ImGui::GetCursorPosX()) {
            ImGui::SameLine(rightX);
            ImGui::TextColored(Kite::EditorTheme::TextMuted, "%s", prefixText.c_str());
            ImGui::SameLine(0.0f, 0.0f);
            const ImVec2 fpsPos = ImGui::GetCursorScreenPos();
            m_StatusBarFpsAnchor = ImVec2(fpsPos.x + fpsSz.x * 0.5f, statusBarPos.y);
            m_HasStatusBarFpsAnchor = true;
            if (ImGui::InvisibleButton("##StatusBarFpsToggle", ImVec2(fpsSz.x, fpsSz.y))) {
                m_ShowFpsOverlay = !m_ShowFpsOverlay;
            }
            const bool fpsHovered = ImGui::IsItemHovered();
            const ImVec4 fpsColor = fpsHovered
                ? Kite::EditorTheme::AccentPrimaryHover
                : (m_ShowFpsOverlay ? Kite::EditorTheme::TextSecondary : Kite::EditorTheme::TextMuted);
            dl->AddText(fpsPos, Kite::EditorTheme::ToU32(fpsColor), fpsText.c_str());
            if (fpsHovered) {
                ImGui::SetTooltip("Click to %s compact FPS & hardware monitor", m_ShowFpsOverlay ? "hide" : "show");
            }
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::TextColored(Kite::EditorTheme::TextMuted, "%s", suffixText.c_str());
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

