#include "Axle/EditorWidgets.hpp"
#include "Axle/EditorIcons.hpp"
#include "Axle/EditorTheme.hpp"
#include "Axle/ImGuiLayer.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Axle::EditorWidgets {

    namespace {
        std::string StripIdSuffix(const char* label) {
            if (!label) return {};
            const char* hashes = std::strstr(label, "##");
            if (!hashes) return label;
            return std::string(label, static_cast<size_t>(hashes - label));
        }
    } // namespace

    bool SearchInput(const char* id, char* buf, size_t bufSize, const char* hint, float width) {
        if (!buf || bufSize == 0) return false;

        ImGui::PushID(id);
        ImGui::BeginGroup();
        const float avail = ImGui::GetContentRegionAvail().x;
        const float w = (width > 0.0f) ? width : std::max(80.0f, avail);
        const float h = ImGui::GetFrameHeight();

        ImVec2 pos = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();

        // Reserve clear button width on right if non-empty
        const bool hasText = (buf[0] != '\0');
        const float iconPadL = 8.0f;
        const float iconWidth = 14.0f;
        const float clearBtnW = hasText ? 22.0f : 6.0f;

        // Draw outer recessed rounded well + search icon directly via DrawList
        const ImVec2 rectMin = pos;
        const ImVec2 rectMax(pos.x + w, pos.y + h);
        dl->AddRectFilled(rectMin, rectMax, EditorTheme::ToU32(EditorTheme::BgInput), 4.0f);
        ImFont* regular = ImGuiLayer::GetRegularFont() ? ImGuiLayer::GetRegularFont() : ImGui::GetFont();
        const float fontSize = ImGui::GetFontSize();
        const ImVec2 iconSz = regular ? regular->CalcTextSizeA(fontSize, FLT_MAX, -1.0f, AXLE_ICON_SEARCH) : ImGui::CalcTextSize(AXLE_ICON_SEARCH);
        dl->AddText(regular, fontSize, ImVec2(pos.x + iconPadL, pos.y + (h - iconSz.y) * 0.5f),
                    EditorTheme::ToU32(EditorTheme::TextMuted), AXLE_ICON_SEARCH);

        const float inputX = pos.x + iconPadL + iconWidth + 4.0f;
        const float inputW = std::max(32.0f, w - (iconPadL + iconWidth + 4.0f + clearBtnW));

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

        const ImU32 borderCol = inputActive
            ? EditorTheme::ToU32(EditorTheme::AccentBlue)
            : (inputHovered ? EditorTheme::ToU32(EditorTheme::BorderStrong) : EditorTheme::ToU32(EditorTheme::BorderSubtle));
        dl->AddRect(rectMin, rectMax, borderCol, 4.0f, 0, 1.0f);

        if (hasText) {
            ImGui::SetCursorScreenPos(ImVec2(rectMax.x - clearBtnW, pos.y + 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::BgActive);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::TextSecondary);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            if (ImGui::Button(AXLE_ICON_CLOSE "##clear", ImVec2(clearBtnW - 2.0f, h - 2.0f))) {
                buf[0] = '\0';
                changed = true;
            }
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(4);
        }

        // Preserve exact outer bounds & baseline so SameLine() aligns cleanly with neighboring controls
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
        if (outContextMenuClicked) *outContextMenuClicked = false;

        ImGuiWindow* win = ImGui::GetCurrentWindow();
        if (!win || win->SkipItems) return false;

        ImGui::PushID(id);
        const ImGuiID openId = win->GetID("##card_open");
        ImGuiStorage* storage = ImGui::GetStateStorage();
        bool isOpen = storage->GetBool(openId, defaultOpen);

        const float availW = std::max(60.0f, ImGui::GetContentRegionAvail().x);
        const float headerH = 26.0f;
        const ImVec2 headerMin = ImGui::GetCursorScreenPos();
        const ImVec2 headerMax(headerMin.x + availW, headerMin.y + headerH);

        const float rightButtonW = outContextMenuClicked ? 24.0f : 0.0f;
        const float checkW = inOutEnabledToggle ? 24.0f : 0.0f;
        const float toggleZoneW = std::max(24.0f, availW - rightButtonW - checkW - 4.0f);

        // Interactive header hitbox (excluding optional right controls)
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
        dl->AddRectFilled(headerMin, headerMax, EditorTheme::ToU32(bgColor), 3.0f);
        dl->AddRect(headerMin, headerMax, EditorTheme::ToU32(EditorTheme::BorderSubtle), 3.0f, 0, 1.0f);

        if (isOpen) {
            dl->AddRectFilled(
                ImVec2(headerMin.x, headerMin.y + 3.0f),
                ImVec2(headerMin.x + 2.5f, headerMax.y - 3.0f),
                EditorTheme::ToU32(EditorTheme::AccentBlue), 1.0f);
        }

        float curX = headerMin.x + 8.0f;
        const float midY = headerMin.y + headerH * 0.5f;

        // Chevron icon (Lucide glyph) cleanly separated from component icon
        ImFont* regular = ImGuiLayer::GetRegularFont();
        const char* chevronGlyph = isOpen ? AXLE_ICON_CHEVRON_DOWN : AXLE_ICON_CHEVRON_RIGHT;
        const ImVec2 chevSize = ImGui::CalcTextSize(chevronGlyph);
        dl->AddText(regular, ImGui::GetFontSize(), ImVec2(curX, midY - chevSize.y * 0.5f),
                    EditorTheme::ToU32(EditorTheme::TextSecondary), chevronGlyph);
        curX += std::max(14.0f, chevSize.x) + 4.0f;

        // Optional vector component icon with explicit spacing
        if (iconDrawer) {
            const float iconSize = 14.0f;
            iconDrawer(dl, ImVec2(curX, midY - iconSize * 0.5f), iconSize);
            curX += iconSize + 6.0f;
        }

        // Bold component title (clipped before right controls)
        ImFont* boldFont = ImGuiLayer::GetBoldFont() ? ImGuiLayer::GetBoldFont() : ImGui::GetFont();
        const float fontSize = ImGui::GetFontSize();
        const float textMaxX = headerMax.x - rightButtonW - checkW - 6.0f;
        dl->PushClipRect(ImVec2(curX, headerMin.y), ImVec2(std::max(curX + 4.0f, textMaxX), headerMax.y), true);
        const ImVec2 txtSize = boldFont ? boldFont->CalcTextSizeA(fontSize, FLT_MAX, -1.0f, title.c_str()) : ImGui::CalcTextSize(title.c_str());
        dl->AddText(boldFont, fontSize, ImVec2(curX, midY - txtSize.y * 0.5f),
                    EditorTheme::ToU32(EditorTheme::TextPrimary), title.c_str());
        dl->PopClipRect();

        // Optional active checkbox
        float ctrlRightX = headerMax.x - 4.0f;
        if (inOutEnabledToggle) {
            ctrlRightX -= checkW;
            ImGui::SetCursorScreenPos(ImVec2(ctrlRightX, headerMin.y + (headerH - ImGui::GetFrameHeight()) * 0.5f));
            ImGui::Checkbox("##enabled", inOutEnabledToggle);
        }

        // Optional right context menu ('...') button
        if (outContextMenuClicked) {
            ctrlRightX -= rightButtonW;
            ImGui::SetCursorScreenPos(ImVec2(headerMax.x - rightButtonW - 2.0f, headerMin.y + 2.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::BgActive);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::TextSecondary);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            if (ImGui::Button(AXLE_ICON_MORE_V "##ctx", ImVec2(rightButtonW - 2.0f, headerH - 4.0f))) {
                *outContextMenuClicked = true;
            }
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(4);
        }

        ImGui::SetCursorScreenPos(ImVec2(headerMin.x, headerMax.y));
        ImGui::Dummy(ImVec2(availW, isOpen ? 2.0f : 1.0f));
        ImGui::PopID();

        if (isOpen) {
            ImGui::Indent(6.0f);
            ImGui::PushID(id);
        }
        return isOpen;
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

            // Place the reset button cleanly at the far right edge inside the cell while
            // leaving caller cursor ready on the same line with controlW budget.
            ImGui::BeginDisabled(!isModified);
            const ImVec2 cellStart = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(cellStart.x + controlW + 4.0f, cellStart.y));
            ImGui::PushID(label ? label : "prop_row");
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
            ImGui::PushStyleColor(ImGuiCol_Text, isModified ? EditorTheme::AccentBlue : EditorTheme::TextMuted);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, ImGui::GetStyle().FramePadding.y));
            if (ImGui::Button(AXLE_ICON_UNDO "##reset", ImVec2(resetW, ImGui::GetFrameHeight()))) {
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
            const float pillW = 18.0f;
            const float dragW = std::max(28.0f, totalAxisWidth - pillW);

            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.5f);

            ImGui::PushStyleColor(ImGuiCol_Button, pillColor);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::WithAlpha(pillColor, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::WithAlpha(pillColor, 0.85f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.98f, 0.99f, 1.0f));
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
            if (ImGui::DragFloat(dragId, value, speed, 0.0f, 0.0f, "%.3f")) {
                changed = true;
            }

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
            ImGui::PushStyleColor(ImGuiCol_Button, locked ? EditorTheme::AccentBlueSoft : EditorTheme::BgElevated);
            ImGui::PushStyleColor(ImGuiCol_Text, locked ? EditorTheme::AccentBlue : EditorTheme::TextMuted);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            if (ImGui::Button(locked ? AXLE_ICON_LOCK "##lock" : AXLE_ICON_UNLOCK "##lock", ImVec2(lockW, lineH))) {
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
            ImGui::PushStyleColor(ImGuiCol_Text, modified ? EditorTheme::AccentBlue : EditorTheme::TextMuted);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            if (ImGui::Button(AXLE_ICON_UNDO "##v3reset", ImVec2(resetW, lineH))) {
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
            ImGui::PushStyleColor(ImGuiCol_Text, modified ? EditorTheme::AccentBlue : EditorTheme::TextMuted);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            if (ImGui::Button(AXLE_ICON_UNDO "##v2reset", ImVec2(resetW, lineH))) {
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

        // Interactive invisible slider on track so thumb never overlaps readout text
        ImVec2 trackPos = ImGui::GetCursorScreenPos();
        ImGui::SetNextItemWidth(trackW);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        // Pass empty format so native ImGui text doesn't paint over the track
        bool changed = ImGui::SliderFloat("##track", value, minVal, maxVal, "");
        const bool hovered = ImGui::IsItemHovered();
        const bool active = ImGui::IsItemActive();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(5);

        // Draw crisp slim UE5 track + active fill + circular thumb
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float cy = trackPos.y + h * 0.5f;
        const float trackPad = 4.0f;
        const float x0 = trackPos.x + trackPad;
        const float x1 = trackPos.x + trackW - trackPad;
        const float span = std::max(1.0f, maxVal - minVal);
        const float t = std::clamp((*value - minVal) / span, 0.0f, 1.0f);
        const float thumbX = x0 + (x1 - x0) * t;

        dl->AddRectFilled(ImVec2(x0, cy - 2.0f), ImVec2(x1, cy + 2.0f), EditorTheme::ToU32(EditorTheme::BgInput), 2.0f);
        dl->AddRect(ImVec2(x0, cy - 2.0f), ImVec2(x1, cy + 2.0f), EditorTheme::ToU32(EditorTheme::BorderSubtle), 2.0f, 0, 1.0f);
        dl->AddRectFilled(ImVec2(x0, cy - 2.0f), ImVec2(thumbX, cy + 2.0f), EditorTheme::ToU32(EditorTheme::AccentBlue), 2.0f);
        const float r = active ? 6.0f : (hovered ? 5.5f : 5.0f);
        dl->AddCircleFilled(ImVec2(thumbX, cy), r, EditorTheme::ToU32(active ? EditorTheme::AccentBlueHover : EditorTheme::TextPrimary));
        dl->AddCircle(ImVec2(thumbX, cy), r, EditorTheme::ToU32(EditorTheme::AccentBlue), 12, 1.5f);

        // Right-aligned editable numeric readout box (never obscured by thumb)
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetNextItemWidth(readoutW);
        changed |= ImGui::DragFloat("##val", value, span * 0.005f, minVal, maxVal, format ? format : "%.2f");

        ImGui::PopID();
        return changed;
    }

    void BeginFloatingHudPill(ImDrawListSplitter& splitter, ImVec2 padding) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        splitter.Split(dl, 2);
        splitter.SetCurrentChannel(dl, 1);
        ImGui::BeginGroup();
        ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(pos.x + padding.x, pos.y + padding.y));
        ImGui::BeginGroup();
    }

    void EndFloatingHudPill(ImDrawListSplitter& splitter, ImVec2 padding, float rounding) {
        ImGui::EndGroup();
        ImVec2 contentMin = ImGui::GetItemRectMin();
        ImVec2 contentMax = ImGui::GetItemRectMax();
        ImVec2 pillMin(contentMin.x - padding.x, contentMin.y - padding.y);
        ImVec2 pillMax(contentMax.x + padding.x, contentMax.y + padding.y);

        // Expand outer group bbox to include bottom/right padding
        ImGui::SetCursorScreenPos(ImVec2(pillMax.x, pillMax.y));
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
        ImGui::EndGroup();

        ImDrawList* dl = ImGui::GetWindowDrawList();
        splitter.SetCurrentChannel(dl, 0);
        dl->AddRectFilled(ImVec2(pillMin.x + 1.0f, pillMin.y + 2.0f), ImVec2(pillMax.x + 1.0f, pillMax.y + 2.0f),
                          IM_COL32(0, 0, 0, 75), rounding);
        dl->AddRectFilled(pillMin, pillMax, EditorTheme::ToU32(EditorTheme::BgFloatingHud), rounding);
        dl->AddRect(pillMin, pillMax, EditorTheme::ToU32(EditorTheme::BorderHud), rounding, 0, 1.0f);
        splitter.Merge(dl);
    }

    bool HudIconButton(const char* id,
                       const char* iconGlyphOrLabel,
                       bool active,
                       const char* tooltip,
                       const ColoredVectorIconFn& vectorIcon,
                       ImVec2 size) {
        ImGui::PushID(id);
        ImGui::PushStyleColor(ImGuiCol_Button, active ? EditorTheme::AccentBlueSoft : ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? EditorTheme::WithAlpha(EditorTheme::AccentBlue, 0.36f) : EditorTheme::BgHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::WithAlpha(EditorTheme::AccentBlue, 0.55f));
        ImGui::PushStyleColor(ImGuiCol_Text, active ? EditorTheme::TextPrimary : EditorTheme::TextSecondary);
        ImGui::PushStyleColor(ImGuiCol_Border, active ? EditorTheme::AccentBlue : ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, active ? 1.0f : 0.0f);

        bool clicked = false;
        if (vectorIcon) {
            clicked = ImGui::Button("##vec_btn", size);
            ImVec2 mn = ImGui::GetItemRectMin();
            ImVec2 mx = ImGui::GetItemRectMax();
            ImVec2 center((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
            ImU32 iconCol = EditorTheme::ToU32(active ? EditorTheme::AccentBlueHover : EditorTheme::TextPrimary);
            vectorIcon(ImGui::GetWindowDrawList(), center, std::min(size.x, size.y) * 0.62f, iconCol);
        } else {
            clicked = ImGui::Button(iconGlyphOrLabel ? iconGlyphOrLabel : "", size);
        }

        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(5);

        if (tooltip && *tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", tooltip);
        }
        ImGui::PopID();
        return clicked;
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
        dl->AddRectFilled(pos, mx, EditorTheme::ToU32(accentColor, filled ? 0.85f : 0.16f), 4.0f);
        dl->AddRect(pos, mx, EditorTheme::ToU32(accentColor, filled ? 1.0f : 0.45f), 4.0f, 0, 1.0f);
        dl->AddText(smallFont, fontSize, ImVec2(pos.x + pad.x, pos.y + pad.y),
                    EditorTheme::ToU32(filled ? EditorTheme::TextPrimary : EditorTheme::TextPrimary), label);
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
        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::WithAlpha(accentColor, 0.22f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::WithAlpha(accentColor, 0.36f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::WithAlpha(accentColor, 0.55f));
        ImGui::PushStyleColor(ImGuiCol_Border, EditorTheme::WithAlpha(accentColor, 0.65f));
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::TextPrimary);
        const bool clicked = ImGui::Button(label, size);
        ImGui::PopStyleColor(5);
        return clicked;
    }

} // namespace Axle::EditorWidgets
