#include "Kite/EditorWidgets.hpp"
#include "Kite/EditorIcons.hpp"
#include "Kite/EditorTheme.hpp"
#include "Kite/ImGuiLayer.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Kite::EditorWidgets {

    namespace {
        std::string StripIdSuffix(const char* label) {
            if (!label) return {};
            const char* hashes = std::strstr(label, "##");
            if (!hashes) return label;
            return std::string(label, static_cast<size_t>(hashes - label));
        }

        bool BeginComponentCardImpl(const char* id,
                                    const std::string& title,
                                    bool defaultOpen,
                                    const VectorIconFn& iconDrawer,
                                    EditorIconId svgIcon,
                                    bool hasSvgIcon,
                                    bool* outContextMenuClicked,
                                    bool* inOutEnabledToggle) {
            if (outContextMenuClicked) *outContextMenuClicked = false;

            ImGuiWindow* win = ImGui::GetCurrentWindow();
            if (!win || win->SkipItems) return false;

            ImGui::PushID(id);
            const ImGuiID openId = win->GetID("##card_open");
            ImGuiStorage* storage = ImGui::GetStateStorage();
            bool isOpen = storage->GetBool(openId, defaultOpen);

            const float availW = std::max(60.0f, ImGui::GetContentRegionAvail().x);
            const float headerH = 25.0f;
            const ImVec2 headerMin = ImGui::GetCursorScreenPos();
            const ImVec2 headerMax(headerMin.x + availW, headerMin.y + headerH);

            const float rightButtonW = outContextMenuClicked ? 24.0f : 0.0f;
            const float checkW = inOutEnabledToggle ? 24.0f : 0.0f;
            const float toggleZoneW = std::max(24.0f, availW - rightButtonW - checkW - 4.0f);

            const bool toggled = ImGui::InvisibleButton("##header_toggle", ImVec2(toggleZoneW, headerH));
            const bool hovered = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive();
            if (outContextMenuClicked && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                *outContextMenuClicked = true;
            }

            if (toggled) {
                isOpen = !isOpen;
                storage->SetBool(openId, isOpen);
            }

            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec4 bgColor = held ? EditorTheme::BgActive : (hovered ? EditorTheme::BgHover : EditorTheme::BgHeader);
            DrawElevatedSurface(dl, headerMin, headerMax, bgColor, 4.0f, false, true);

            float curX = headerMin.x + 8.0f;
            const float midY = headerMin.y + headerH * 0.5f;

            ImFont* regular = ImGuiLayer::GetRegularFont();
            const char* chevronGlyph = isOpen ? KITE_ICON_CHEVRON_DOWN : KITE_ICON_CHEVRON_RIGHT;
            const ImVec2 chevSize = ImGui::CalcTextSize(chevronGlyph);
            dl->AddText(regular, ImGui::GetFontSize(), ImVec2(curX, midY - chevSize.y * 0.5f),
                        EditorTheme::ToU32(isOpen ? EditorTheme::TextSecondary : EditorTheme::TextMuted), chevronGlyph);
            curX += std::max(14.0f, chevSize.x) + 4.0f;

            if (hasSvgIcon) {
                const float iconSize = 15.0f;
                const ImU32 iconCol = EditorTheme::ToU32(GetEditorIconSemanticColor(svgIcon));
                if (EditorIconAtlas::Get().Draw(dl, ImVec2(curX, midY - iconSize * 0.5f), iconSize, svgIcon, iconCol)) {
                    curX += iconSize + 6.0f;
                }
            } else if (iconDrawer) {
                const float iconSize = 14.0f;
                iconDrawer(dl, ImVec2(curX, midY - iconSize * 0.5f), iconSize);
                curX += iconSize + 6.0f;
            }

            ImFont* boldFont = ImGuiLayer::GetBoldFont() ? ImGuiLayer::GetBoldFont() : ImGui::GetFont();
            const float fontSize = ImGui::GetFontSize();
            const float textMaxX = headerMax.x - rightButtonW - checkW - 6.0f;
            dl->PushClipRect(ImVec2(curX, headerMin.y), ImVec2(std::max(curX + 4.0f, textMaxX), headerMax.y), true);
            const ImVec2 txtSize = boldFont ? boldFont->CalcTextSizeA(fontSize, FLT_MAX, -1.0f, title.c_str()) : ImGui::CalcTextSize(title.c_str());
            dl->AddText(boldFont, fontSize, ImVec2(curX, midY - txtSize.y * 0.5f),
                        EditorTheme::ToU32(EditorTheme::TextPrimary), title.c_str());
            dl->PopClipRect();

            float ctrlRightX = headerMax.x - 4.0f;
            if (inOutEnabledToggle) {
                ctrlRightX -= checkW;
                ImGui::SetCursorScreenPos(ImVec2(ctrlRightX, headerMin.y + (headerH - ImGui::GetFrameHeight()) * 0.5f));
                ImGui::Checkbox("##enabled", inOutEnabledToggle);
            }

            if (outContextMenuClicked) {
                ctrlRightX -= rightButtonW;
                ImGui::SetCursorScreenPos(ImVec2(headerMax.x - rightButtonW - 2.0f, headerMin.y + 2.0f));
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::BgActive);
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::TextSecondary);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
                if (ImGui::Button(KITE_ICON_MORE_V "##ctx", ImVec2(rightButtonW - 2.0f, headerH - 4.0f))) {
                    *outContextMenuClicked = true;
                }
                ImGui::PopStyleVar(2);
                ImGui::PopStyleColor(4);
            }

            ImGui::SetCursorScreenPos(ImVec2(headerMin.x, headerMax.y));
            ImGui::Dummy(ImVec2(availW, isOpen ? 3.0f : 1.0f));
            ImGui::PopID();

            if (isOpen) {
                ImGui::Indent(6.0f);
                ImGui::PushID(id);
            }
            return isOpen;
        }
    } // namespace

    void DrawElevatedSurface(ImDrawList* dl,
                             ImVec2 min,
                             ImVec2 max,
                             const ImVec4& bg,
                             float rounding,
                             bool drawShadow,
                             bool drawTopHighlight,
                             const ImVec4* borderOverride) {
        if (!dl) return;
        if (drawShadow) {
            dl->AddRectFilled(
                ImVec2(min.x + 0.5f, min.y + 1.5f),
                ImVec2(max.x + 0.5f, max.y + 2.5f),
                EditorTheme::ToU32(EditorTheme::ShadowDrop), rounding);
        }
        dl->AddRectFilled(min, max, EditorTheme::ToU32(bg), rounding);
        if (drawTopHighlight && (max.x - min.x) > 8.0f && (max.y - min.y) > 4.0f) {
            const float inset = std::min(rounding, 3.0f);
            dl->AddLine(
                ImVec2(min.x + inset, min.y + 1.0f),
                ImVec2(max.x - inset, min.y + 1.0f),
                EditorTheme::ToU32(EditorTheme::HighlightTop), 1.0f);
        }
        const ImVec4 borderCol = borderOverride ? *borderOverride : EditorTheme::BorderSubtle;
        dl->AddRect(min, max, EditorTheme::ToU32(borderCol), rounding, 0, 1.0f);
    }

    void DrawRecessedWell(ImDrawList* dl,
                          ImVec2 min,
                          ImVec2 max,
                          float rounding,
                          bool active,
                          bool hovered) {
        if (!dl) return;
        dl->AddRectFilled(min, max, EditorTheme::ToU32(EditorTheme::BgRecessed), rounding);
        if ((max.x - min.x) > 8.0f && (max.y - min.y) > 6.0f) {
            const float inset = std::min(rounding, 3.0f);
            dl->AddLine(
                ImVec2(min.x + inset, min.y + 1.0f),
                ImVec2(max.x - inset, min.y + 1.0f),
                IM_COL32(0, 0, 0, 70), 1.0f);
        }
        const ImU32 borderCol = active
            ? EditorTheme::ToU32(EditorTheme::AccentPrimary)
            : (hovered ? EditorTheme::ToU32(EditorTheme::BorderStrong) : EditorTheme::ToU32(EditorTheme::BorderSubtle));
        dl->AddRect(min, max, borderCol, rounding, 0, 1.0f);
    }

    void BeginSegmentedGroup(ImDrawListSplitter& splitter, ImVec2 padding) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        splitter.Split(dl, 2);
        splitter.SetCurrentChannel(dl, 1);
        ImGui::BeginGroup();
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(pos.x + padding.x, pos.y + padding.y));
        ImGui::BeginGroup();
    }

    void EndSegmentedGroup(ImDrawListSplitter& splitter, ImVec2 padding, float rounding) {
        ImGui::EndGroup();
        const ImVec2 contentMin = ImGui::GetItemRectMin();
        const ImVec2 contentMax = ImGui::GetItemRectMax();
        const ImVec2 pillMin(contentMin.x - padding.x, contentMin.y - padding.y);
        const ImVec2 pillMax(contentMax.x + padding.x, contentMax.y + padding.y);

        ImGui::SetCursorScreenPos(pillMax);
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
        ImGui::EndGroup();

        ImDrawList* dl = ImGui::GetWindowDrawList();
        splitter.SetCurrentChannel(dl, 0);
        DrawElevatedSurface(dl, pillMin, pillMax, EditorTheme::BgFloatingHud, rounding, true, true, &EditorTheme::BorderSubtle);
        splitter.Merge(dl);
    }

    bool SegmentedIconButton(const char* id,
                             EditorIconId iconId,
                             bool active,
                             const char* tooltip,
                             ImVec2 size,
                             const ImVec4* customIconTint) {
        ImGui::PushID(id);
        const ImVec2 pMin = ImGui::GetCursorScreenPos();
        const ImVec2 pMax(pMin.x + size.x, pMin.y + size.y);
        const bool clicked = ImGui::InvisibleButton("##seg_btn", size);
        const bool hovered = ImGui::IsItemHovered();
        const bool held = ImGui::IsItemActive();

        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (active || hovered || held) {
            const ImVec4 bg = active
                ? (held ? EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.34f)
                        : (hovered ? EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.28f) : EditorTheme::AccentPrimarySoft))
                : (held ? EditorTheme::BgActive : EditorTheme::BgHover);
            const ImVec4 border = active ? EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.65f) : EditorTheme::BorderStrong;
            DrawElevatedSurface(dl, pMin, pMax, bg, 3.5f, false, true, &border);
        }

        const ImVec4 tintVec = customIconTint
            ? *customIconTint
            : (active ? EditorTheme::AccentPrimaryHover
                      : (hovered ? EditorTheme::TextPrimary : EditorTheme::IconNeutral));
        const float iconSize = std::min(size.x, size.y) * 0.72f;
        const ImVec2 center((pMin.x + pMax.x) * 0.5f, (pMin.y + pMax.y) * 0.5f);
        EditorIconAtlas::Get().DrawCentered(dl, center, iconSize, iconId, EditorTheme::ToU32(tintVec));

        if (tooltip && *tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", tooltip);
        }
        ImGui::PopID();
        return clicked;
    }

    void DrawEmptyState(EditorIconId iconId, const char* title, const char* subtitle) {
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float iconSize = 28.0f;

        ImFont* regular = ImGuiLayer::GetRegularFont() ? ImGuiLayer::GetRegularFont() : ImGui::GetFont();
        ImFont* smallFont = ImGuiLayer::GetSmallFont() ? ImGuiLayer::GetSmallFont() : regular;
        const float titleSize = ImGui::GetFontSize();
        const float subSize = smallFont ? (titleSize * 0.88f) : titleSize;

        const ImVec2 titleSz = (title && *title)
            ? (regular ? regular->CalcTextSizeA(titleSize, FLT_MAX, -1.0f, title) : ImGui::CalcTextSize(title))
            : ImVec2(0.0f, 0.0f);
        const ImVec2 subSz = (subtitle && *subtitle)
            ? (smallFont ? smallFont->CalcTextSizeA(subSize, std::max(80.0f, avail.x - 32.0f), -1.0f, subtitle) : ImGui::CalcTextSize(subtitle))
            : ImVec2(0.0f, 0.0f);

        const float totalH = iconSize + (titleSz.y > 0.0f ? 8.0f + titleSz.y : 0.0f) + (subSz.y > 0.0f ? 4.0f + subSz.y : 0.0f);
        const float topY = start.y + std::max(24.0f, (avail.y - totalH) * 0.42f);
        const float centerX = start.x + avail.x * 0.5f;

        ImDrawList* dl = ImGui::GetWindowDrawList();
        EditorIconAtlas::Get().DrawCentered(dl, ImVec2(centerX, topY + iconSize * 0.5f),
                                            iconSize, iconId, EditorTheme::ToU32(EditorTheme::TextMuted, 0.72f));

        float curY = topY + iconSize + 8.0f;
        if (title && *title) {
            dl->AddText(regular, titleSize, ImVec2(centerX - titleSz.x * 0.5f, curY),
                        EditorTheme::ToU32(EditorTheme::TextMuted), title);
            curY += titleSz.y + 4.0f;
        }
        if (subtitle && *subtitle) {
            const float wrapW = std::max(80.0f, avail.x - 32.0f);
            dl->AddText(smallFont, subSize, ImVec2(centerX - subSz.x * 0.5f, curY),
                        EditorTheme::ToU32(EditorTheme::TextMuted, 0.75f), subtitle, nullptr, wrapW);
        }

        ImGui::Dummy(ImVec2(avail.x, std::max(avail.y, totalH + 32.0f)));
    }

    bool SearchInput(const char* id, char* buf, size_t bufSize, const char* hint, float width) {
        if (!buf || bufSize == 0) return false;

        ImGui::PushID(id);
        ImGui::BeginGroup();
        const float avail = ImGui::GetContentRegionAvail().x;
        const float w = (width > 0.0f) ? width : std::max(80.0f, avail);
        const float h = ImGui::GetFrameHeight();

        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();

        const bool hasText = (buf[0] != '\0');
        const float iconPadL = 8.0f;
        const float iconSize = 14.0f;
        const float clearBtnW = hasText ? 22.0f : 6.0f;

        const ImVec2 rectMin = pos;
        const ImVec2 rectMax(pos.x + w, pos.y + h);

        const float inputX = pos.x + iconPadL + iconSize + 5.0f;
        const float inputW = std::max(32.0f, w - (iconPadL + iconSize + 5.0f + clearBtnW));

        // Draw well in channel 0 via splitter? Or draw background before InputText and border after:
        DrawRecessedWell(dl, rectMin, rectMax, 5.0f, false, false);

        ImFont* regular = ImGuiLayer::GetRegularFont() ? ImGuiLayer::GetRegularFont() : ImGui::GetFont();
        const float fontSize = ImGui::GetFontSize();
        if (!EditorIconAtlas::Get().Draw(dl, ImVec2(pos.x + iconPadL, pos.y + (h - iconSize) * 0.5f),
                                         iconSize, EditorIconId::Search, EditorTheme::ToU32(EditorTheme::TextMuted))) {
            const ImVec2 iconSz = regular ? regular->CalcTextSizeA(fontSize, FLT_MAX, -1.0f, KITE_ICON_SEARCH) : ImGui::CalcTextSize(KITE_ICON_SEARCH);
            dl->AddText(regular, fontSize, ImVec2(pos.x + iconPadL, pos.y + (h - iconSz.y) * 0.5f),
                        EditorTheme::ToU32(EditorTheme::TextMuted), KITE_ICON_SEARCH);
        }

        ImGui::SetCursorScreenPos(ImVec2(inputX, pos.y));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, ImGui::GetStyle().FramePadding.y));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, EditorTheme::TextMuted);

        ImGui::SetNextItemWidth(inputW);
        bool changed = ImGui::InputTextWithHint("##query", hint ? hint : "Search...", buf, bufSize);
        const bool inputActive = ImGui::IsItemActive();
        const bool inputHovered = ImGui::IsItemHovered();

        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(2);

        if (inputActive || inputHovered) {
            const ImU32 borderCol = inputActive
                ? EditorTheme::ToU32(EditorTheme::AccentPrimary)
                : EditorTheme::ToU32(EditorTheme::BorderStrong);
            dl->AddRect(rectMin, rectMax, borderCol, 5.0f, 0, 1.0f);
        }

        if (hasText) {
            ImGui::SetCursorScreenPos(ImVec2(rectMax.x - clearBtnW, pos.y + 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::BgActive);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::TextSecondary);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            if (ImGui::Button(KITE_ICON_CLOSE "##clear", ImVec2(clearBtnW - 2.0f, h - 2.0f))) {
                buf[0] = '\0';
                changed = true;
            }
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(4);
        }

        ImGui::SetCursorScreenPos(ImVec2(rectMax.x, pos.y));
        ImGui::Dummy(ImVec2(0.0f, h));
        ImGui::EndGroup();
        ImGui::PopID();
        return changed;
    }

    bool SearchInput(const char* id, std::string& text, const char* hint, float width) {
        char buf[512];
        const size_t copyLen = std::min(text.size(), sizeof(buf) - 1);
        std::memcpy(buf, text.data(), copyLen);
        buf[copyLen] = '\0';

        if (SearchInput(id, buf, sizeof(buf), hint, width)) {
            text = buf;
            return true;
        }
        return false;
    }

    bool SearchFilterInput(const char* id, ImGuiTextFilter& filter, const char* hint, float width) {
        if (SearchInput(id, filter.InputBuf, sizeof(filter.InputBuf), hint, width)) {
            filter.Build();
            return true;
        }
        return false;
    }

    bool BeginComponentCard(const char* id,
                            const std::string& title,
                            bool defaultOpen,
                            const VectorIconFn& iconDrawer,
                            bool* outContextMenuClicked,
                            bool* inOutEnabledToggle) {
        return BeginComponentCardImpl(id, title, defaultOpen, iconDrawer,
                                      EditorIconId::Entity, false,
                                      outContextMenuClicked, inOutEnabledToggle);
    }

    bool BeginComponentCardSvg(const char* id,
                               const std::string& title,
                               EditorIconId iconId,
                               bool defaultOpen,
                               bool* outContextMenuClicked,
                               bool* inOutEnabledToggle) {
        return BeginComponentCardImpl(id, title, defaultOpen, {},
                                      iconId, true,
                                      outContextMenuClicked, inOutEnabledToggle);
    }

    void EndComponentCard() {
        ImGui::PopID();
        ImGui::Unindent(6.0f);
        ImGui::Spacing();
    }

    bool BeginPropertyGrid(const char* id, float labelRatio) {
        const ImGuiTableFlags flags =
            ImGuiTableFlags_BordersInnerV |
            ImGuiTableFlags_RowBg |
            ImGuiTableFlags_Resizable |
            ImGuiTableFlags_SizingStretchProp;

        if (!ImGui::BeginTable(id, 2, flags)) {
            return false;
        }
        const float ratio = std::clamp(labelRatio, 0.20f, 0.65f);
        ImGui::TableSetupColumn("PropertyLabel", ImGuiTableColumnFlags_WidthStretch, ratio);
        ImGui::TableSetupColumn("PropertyValue", ImGuiTableColumnFlags_WidthStretch, 1.0f - ratio);
        return true;
    }

    void PropertyRow(const char* label,
                     const char* tooltip,
                     bool isModified,
                     bool* outResetClicked) {
        if (outResetClicked) *outResetClicked = false;

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();

        const std::string display = StripIdSuffix(label);
        ImGui::PushStyleColor(ImGuiCol_Text, isModified ? EditorTheme::TextPrimary : EditorTheme::TextSecondary);
        ImGui::TextUnformatted(display.c_str());
        ImGui::PopStyleColor();

        if (tooltip && *tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", tooltip);
        }

        ImGui::TableSetColumnIndex(1);
        const float cellAvail = ImGui::GetContentRegionAvail().x;
        if (outResetClicked) {
            const float resetW = 22.0f;
            const float controlW = std::max(40.0f, cellAvail - resetW - 4.0f);

            ImGui::BeginDisabled(!isModified);
            const ImVec2 cellStart = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(cellStart.x + controlW + 4.0f, cellStart.y));
            ImGui::PushID(label ? label : "prop_row");
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
            ImGui::PushStyleColor(ImGuiCol_Text, isModified ? EditorTheme::AccentPrimary : EditorTheme::TextMuted);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, ImGui::GetStyle().FramePadding.y));
            if (ImGui::Button(KITE_ICON_UNDO "##reset", ImVec2(resetW, ImGui::GetFrameHeight()))) {
                *outResetClicked = true;
            }
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(3);
            if (isModified && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("Reset to default");
            }
            ImGui::PopID();
            ImGui::EndDisabled();

            ImGui::SetCursorScreenPos(cellStart);
            ImGui::SetNextItemWidth(controlW);
        } else {
            ImGui::SetNextItemWidth(-1.0f);
        }
    }

    void EndPropertyGrid() {
        ImGui::EndTable();
    }

    namespace {
        bool DrawAxisDragFloat(const char* btnLabel,
                               const char* dragId,
                               const ImVec4& pillColor,
                               float* value,
                               float resetValue,
                               float speed,
                               float totalAxisWidth,
                               float lineHeight) {
            bool changed = false;
            const float pillW = 16.0f;
            const float dragW = std::max(28.0f, totalAxisWidth - pillW);

            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);

            ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::WithAlpha(pillColor, 0.85f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pillColor);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::WithAlpha(pillColor, 0.72f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.96f, 0.96f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, ImGui::GetStyle().FramePadding.y));

            ImFont* bold = ImGuiLayer::GetBoldFont();
            if (bold) ImGui::PushFont(bold);
            if (ImGui::Button(btnLabel, ImVec2(pillW, lineHeight))) {
                *value = resetValue;
                changed = true;
            }
            if (bold) ImGui::PopFont();

            ImGui::PopStyleVar(1);
            ImGui::PopStyleColor(4);

            ImGui::SameLine();
            ImGui::SetNextItemWidth(dragW);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorTheme::BgRecessed);
            if (ImGui::DragFloat(dragId, value, speed, 0.0f, 0.0f, "%.3f")) {
                changed = true;
            }
            ImGui::PopStyleColor();

            ImGui::PopStyleVar(2);
            return changed;
        }
    } // namespace

    bool DrawVec3Control(const char* id,
                         float values[3],
                         float resetValue,
                         float speed,
                         bool allowScaleLock,
                         bool* inOutScaleLocked,
                         bool* outResetClicked) {
        if (!values) return false;
        if (outResetClicked) *outResetClicked = false;

        bool changed = false;
        ImGui::PushID(id);

        const float availW = std::max(120.0f, ImGui::GetContentRegionAvail().x);
        const float lockW = allowScaleLock ? 24.0f : 0.0f;
        const float resetW = outResetClicked ? 22.0f : 0.0f;
        const float gaps = 4.0f * 2.0f + (allowScaleLock ? 4.0f : 0.0f) + (outResetClicked ? 4.0f : 0.0f);
        const float eachW = std::max(44.0f, (availW - lockW - resetW - gaps) / 3.0f);
        const float lineH = ImGui::GetFrameHeight();

        const float prevX = values[0];
        const float prevY = values[1];
        const float prevZ = values[2];

        const bool chX = DrawAxisDragFloat("X##px", "##X", EditorTheme::AxisX, &values[0], resetValue, speed, eachW, lineH);
        ImGui::SameLine(0.0f, 4.0f);
        const bool chY = DrawAxisDragFloat("Y##py", "##Y", EditorTheme::AxisY, &values[1], resetValue, speed, eachW, lineH);
        ImGui::SameLine(0.0f, 4.0f);
        const bool chZ = DrawAxisDragFloat("Z##pz", "##Z", EditorTheme::AxisZ, &values[2], resetValue, speed, eachW, lineH);

        changed = chX || chY || chZ;

        if (changed && allowScaleLock && inOutScaleLocked && *inOutScaleLocked) {
            if (chX && std::abs(prevX) > 1e-5f) {
                const float ratio = values[0] / prevX;
                values[1] = prevY * ratio;
                values[2] = prevZ * ratio;
            } else if (chY && std::abs(prevY) > 1e-5f) {
                const float ratio = values[1] / prevY;
                values[0] = prevX * ratio;
                values[2] = prevZ * ratio;
            } else if (chZ && std::abs(prevZ) > 1e-5f) {
                const float ratio = values[2] / prevZ;
                values[0] = prevX * ratio;
                values[1] = prevY * ratio;
            }
        }

        if (allowScaleLock && inOutScaleLocked) {
            ImGui::SameLine(0.0f, 4.0f);
            const bool locked = *inOutScaleLocked;
            ImGui::PushStyleColor(ImGuiCol_Button, locked ? EditorTheme::AccentPrimarySoft : EditorTheme::BgElevated);
            ImGui::PushStyleColor(ImGuiCol_Text, locked ? EditorTheme::AccentPrimary : EditorTheme::TextMuted);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            if (ImGui::Button(locked ? KITE_ICON_LOCK "##lock" : KITE_ICON_UNLOCK "##lock", ImVec2(lockW, lineH))) {
                *inOutScaleLocked = !locked;
            }
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip(locked ? "Proportion locked" : "Lock proportions");
            }
        }

        if (outResetClicked) {
            ImGui::SameLine(0.0f, 4.0f);
            const bool modified = (std::abs(values[0] - resetValue) > 1e-4f ||
                                   std::abs(values[1] - resetValue) > 1e-4f ||
                                   std::abs(values[2] - resetValue) > 1e-4f);
            ImGui::BeginDisabled(!modified);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
            ImGui::PushStyleColor(ImGuiCol_Text, modified ? EditorTheme::AccentPrimary : EditorTheme::TextMuted);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            if (ImGui::Button(KITE_ICON_UNDO "##v3reset", ImVec2(resetW, lineH))) {
                values[0] = values[1] = values[2] = resetValue;
                *outResetClicked = true;
                changed = true;
            }
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(3);
            ImGui::EndDisabled();
        }

        ImGui::PopID();
        return changed;
    }

    bool DrawVec2Control(const char* id,
                         float values[2],
                         float resetValue,
                         float speed,
                         bool* outResetClicked) {
        if (!values) return false;
        if (outResetClicked) *outResetClicked = false;

        bool changed = false;
        ImGui::PushID(id);
        const float availW = std::max(100.0f, ImGui::GetContentRegionAvail().x);
        const float resetW = outResetClicked ? 22.0f : 0.0f;
        const float gaps = 4.0f + (outResetClicked ? 4.0f : 0.0f);
        const float eachW = std::max(44.0f, (availW - resetW - gaps) * 0.5f);
        const float lineH = ImGui::GetFrameHeight();

        changed |= DrawAxisDragFloat("X##px", "##X", EditorTheme::AxisX, &values[0], resetValue, speed, eachW, lineH);
        ImGui::SameLine(0.0f, 4.0f);
        changed |= DrawAxisDragFloat("Y##py", "##Y", EditorTheme::AxisY, &values[1], resetValue, speed, eachW, lineH);

        if (outResetClicked) {
            ImGui::SameLine(0.0f, 4.0f);
            const bool modified = (std::abs(values[0] - resetValue) > 1e-4f ||
                                   std::abs(values[1] - resetValue) > 1e-4f);
            ImGui::BeginDisabled(!modified);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
            ImGui::PushStyleColor(ImGuiCol_Text, modified ? EditorTheme::AccentPrimary : EditorTheme::TextMuted);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            if (ImGui::Button(KITE_ICON_UNDO "##v2reset", ImVec2(resetW, lineH))) {
                values[0] = values[1] = resetValue;
                *outResetClicked = true;
                changed = true;
            }
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(3);
            ImGui::EndDisabled();
        }

        ImGui::PopID();
        return changed;
    }

    bool CleanSliderFloat(const char* id,
                          float* value,
                          float minVal,
                          float maxVal,
                          const char* format,
                          float width) {
        if (!value) return false;
        ImGui::PushID(id);
        const float avail = ImGui::GetContentRegionAvail().x;
        const float totalW = (width > 0.0f) ? width : std::max(90.0f, avail);
        const float readoutW = std::min(56.0f, totalW * 0.34f);
        const float trackW = std::max(44.0f, totalW - readoutW - 6.0f);
        const float h = ImGui::GetFrameHeight();

        const ImVec2 trackPos = ImGui::GetCursorScreenPos();
        ImGui::SetNextItemWidth(trackW);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        bool changed = ImGui::SliderFloat("##track", value, minVal, maxVal, "");
        const bool hovered = ImGui::IsItemHovered();
        const bool active = ImGui::IsItemActive();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(5);

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float cy = trackPos.y + h * 0.5f;
        const float trackPad = 4.0f;
        const float x0 = trackPos.x + trackPad;
        const float x1 = trackPos.x + trackW - trackPad;
        const float span = std::max(1.0f, maxVal - minVal);
        const float t = std::clamp((*value - minVal) / span, 0.0f, 1.0f);
        const float thumbX = x0 + (x1 - x0) * t;

        dl->AddRectFilled(ImVec2(x0, cy - 2.0f), ImVec2(x1, cy + 2.0f), EditorTheme::ToU32(EditorTheme::BgRecessed), 2.0f);
        dl->AddRect(ImVec2(x0, cy - 2.0f), ImVec2(x1, cy + 2.0f), EditorTheme::ToU32(EditorTheme::BorderSubtle), 2.0f, 0, 1.0f);
        dl->AddRectFilled(ImVec2(x0, cy - 2.0f), ImVec2(thumbX, cy + 2.0f), EditorTheme::ToU32(EditorTheme::AccentPrimary), 2.0f);
        const float r = active ? 5.8f : (hovered ? 5.3f : 4.8f);
        dl->AddCircleFilled(ImVec2(thumbX, cy), r, EditorTheme::ToU32(active ? EditorTheme::AccentPrimaryHover : EditorTheme::TextPrimary));
        dl->AddCircle(ImVec2(thumbX, cy), r, EditorTheme::ToU32(EditorTheme::AccentPrimary), 12, 1.3f);

        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetNextItemWidth(readoutW);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorTheme::BgRecessed);
        changed |= ImGui::DragFloat("##val", value, span * 0.005f, minVal, maxVal, format ? format : "%.2f");
        ImGui::PopStyleColor();

        ImGui::PopID();
        return changed;
    }

    void BeginFloatingHudPill(ImDrawListSplitter& splitter, ImVec2 padding) {
        BeginSegmentedGroup(splitter, padding);
    }

    void EndFloatingHudPill(ImDrawListSplitter& splitter, ImVec2 padding, float rounding) {
        EndSegmentedGroup(splitter, padding, rounding);
    }

    bool HudIconButton(const char* id,
                       const char* iconGlyphOrLabel,
                       bool active,
                       const char* tooltip,
                       const ColoredVectorIconFn& vectorIcon,
                       ImVec2 size) {
        ImGui::PushID(id);
        ImGui::PushStyleColor(ImGuiCol_Button, active ? EditorTheme::AccentPrimarySoft : ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.30f) : EditorTheme::BgHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.45f));
        ImGui::PushStyleColor(ImGuiCol_Text, active ? EditorTheme::AccentPrimaryHover : EditorTheme::TextSecondary);
        ImGui::PushStyleColor(ImGuiCol_Border, active ? EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.70f) : ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, active ? 1.0f : 0.0f);

        bool clicked = false;
        if (vectorIcon) {
            clicked = ImGui::Button("##vec_btn", size);
            const ImVec2 mn = ImGui::GetItemRectMin();
            const ImVec2 mx = ImGui::GetItemRectMax();
            const ImVec2 center((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
            const ImU32 iconCol = EditorTheme::ToU32(active ? EditorTheme::AccentPrimaryHover : EditorTheme::TextPrimary);
            vectorIcon(ImGui::GetWindowDrawList(), center, std::min(size.x, size.y) * 0.62f, iconCol);
        } else {
            clicked = ImGui::Button(iconGlyphOrLabel ? iconGlyphOrLabel : "", size);
        }

        if (active || ImGui::IsItemHovered()) {
            const ImVec2 mn = ImGui::GetItemRectMin();
            const ImVec2 mx = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddLine(
                ImVec2(mn.x + 3.0f, mn.y + 1.0f),
                ImVec2(mx.x - 3.0f, mn.y + 1.0f),
                EditorTheme::ToU32(EditorTheme::HighlightTop), 1.0f);
        }

        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(5);

        if (tooltip && *tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", tooltip);
        }
        ImGui::PopID();
        return clicked;
    }

    bool HudSvgButton(const char* id,
                      EditorIconId iconId,
                      bool active,
                      const char* tooltip,
                      ImVec2 size,
                      const ImVec4* customIconTint) {
        return SegmentedIconButton(id, iconId, active, tooltip, size, customIconTint);
    }

    void CategoryBadge(const char* label, const ImVec4& accentColor, bool filled) {
        if (!label || !*label) return;
        ImFont* smallFont = ImGuiLayer::GetSmallFont() ? ImGuiLayer::GetSmallFont() : ImGui::GetFont();
        const float fontSize = smallFont ? (ImGui::GetFontSize() * 0.85f) : ImGui::GetFontSize();
        const ImVec2 txtSize = smallFont ? smallFont->CalcTextSizeA(fontSize, FLT_MAX, -1.0f, label) : ImGui::CalcTextSize(label);
        const ImVec2 pad(6.0f, 2.0f);
        const ImVec2 badgeSize(txtSize.x + pad.x * 2.0f, txtSize.y + pad.y * 2.0f);
        const ImVec2 pos = ImGui::GetCursorScreenPos();

        ImGui::Dummy(badgeSize);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 mx(pos.x + badgeSize.x, pos.y + badgeSize.y);
        dl->AddRectFilled(pos, mx, EditorTheme::ToU32(accentColor, filled ? 0.78f : 0.14f), 4.0f);
        dl->AddRect(pos, mx, EditorTheme::ToU32(accentColor, filled ? 0.95f : 0.40f), 4.0f, 0, 1.0f);
        dl->AddText(smallFont, fontSize, ImVec2(pos.x + pad.x, pos.y + pad.y),
                    EditorTheme::ToU32(EditorTheme::TextPrimary), label);
    }

    void ToolbarSeparator(float height) {
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float h = std::max(8.0f, height);
        const float top = pos.y + std::max(0.0f, (ImGui::GetFrameHeight() - h) * 0.5f);
        ImGui::Dummy(ImVec2(5.0f, ImGui::GetFrameHeight()));
        ImGui::GetWindowDrawList()->AddLine(
            ImVec2(pos.x + 2.5f, top),
            ImVec2(pos.x + 2.5f, top + h),
            EditorTheme::ToU32(EditorTheme::BorderStrong), 1.0f);
    }

    bool AccentButton(const char* label, const ImVec4& accentColor, ImVec2 size) {
        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::WithAlpha(accentColor, 0.18f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::WithAlpha(accentColor, 0.30f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::WithAlpha(accentColor, 0.45f));
        ImGui::PushStyleColor(ImGuiCol_Border, EditorTheme::WithAlpha(accentColor, 0.55f));
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::TextPrimary);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        const bool clicked = ImGui::Button(label, size);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(5);
        return clicked;
    }

} // namespace Kite::EditorWidgets
