#pragma once

#include <Kite/EditorIconAtlas.hpp>
#include <imgui.h>
#include <cstddef>
#include <functional>
#include <string>

namespace Kite::EditorWidgets {

    using VectorIconFn = std::function<void(ImDrawList*, ImVec2, float)>;
    using ColoredVectorIconFn = std::function<void(ImDrawList*, ImVec2, float, ImU32)>;

    /**
     * @brief Draws a matte elevated surface with optional soft drop shadow, subtle top-edge
     *        highlight bevel, and clean hairline border.
     */
    void DrawElevatedSurface(ImDrawList* dl,
                             ImVec2 min,
                             ImVec2 max,
                             const ImVec4& bg,
                             float rounding = 4.0f,
                             bool drawShadow = true,
                             bool drawTopHighlight = true,
                             const ImVec4* borderOverride = nullptr);

    /**
     * @brief Draws a recessed input/search well with subtle inner top shadow and state-aware rim.
     */
    void DrawRecessedWell(ImDrawList* dl,
                          ImVec2 min,
                          ImVec2 max,
                          float rounding = 4.0f,
                          bool active = false,
                          bool hovered = false);

    /**
     * @brief Cohesive segmented pill container (replaces scattered standalone toolbar buttons).
     */
    void BeginSegmentedGroup(ImDrawListSplitter& splitter, ImVec2 padding = ImVec2(2.0f, 2.0f));
    void EndSegmentedGroup(ImDrawListSplitter& splitter,
                           ImVec2 padding = ImVec2(2.0f, 2.0f),
                           float rounding = 5.0f);

    /**
     * @brief Compact segmented icon button rendered from EditorIconAtlas with Warm Amber active highlight.
     */
    bool SegmentedIconButton(const char* id,
                             EditorIconId iconId,
                             bool active,
                             const char* tooltip = nullptr,
                             ImVec2 size = ImVec2(26.0f, 22.0f),
                             const ImVec4* customIconTint = nullptr);

    /**
     * @brief Minimal centered empty-state placeholder (muted SVG icon + title + optional subtitle).
     */
    void DrawEmptyState(EditorIconId iconId,
                        const char* title,
                        const char* subtitle = nullptr);

    /**
     * @brief Renders a recessed search input pill with embedded SVG search icon, non-overlapping hint,
     *        and a right-side clear ('X') button when non-empty.
     */
    bool SearchInput(const char* id, char* buf, size_t bufSize, const char* hint = "Search...", float width = -1.0f);
    bool SearchInput(const char* id, std::string& text, const char* hint = "Search...", float width = -1.0f);
    bool SearchFilterInput(const char* id, ImGuiTextFilter& filter, const char* hint = "Search...", float width = -1.0f);

    /**
     * @brief Renders a collapsible component card header with chevron, optional crisp vector icon,
     *        bold title, optional right-aligned context ('...') button, and optional active toggle checkbox.
     *        Always pair a true return value with EndComponentCard().
     */
    bool BeginComponentCard(const char* id,
                            const std::string& title,
                            bool defaultOpen = true,
                            const VectorIconFn& iconDrawer = {},
                            bool* outContextMenuClicked = nullptr,
                            bool* inOutEnabledToggle = nullptr);
    bool BeginComponentCardSvg(const char* id,
                               const std::string& title,
                               EditorIconId iconId,
                               bool defaultOpen = true,
                               bool* outContextMenuClicked = nullptr,
                               bool* inOutEnabledToggle = nullptr);
    void EndComponentCard();

    /**
     * @brief 2-column Details property grid (left label, right control + optional reset arrow).
     */
    bool BeginPropertyGrid(const char* id, float labelRatio = 0.38f);
    void PropertyRow(const char* label,
                     const char* tooltip = nullptr,
                     bool isModified = false,
                     bool* outResetClicked = nullptr);
    void EndPropertyGrid();

    /**
     * @brief Draws an RGB color-coded Vec3 editor (X red pill, Y green pill, Z blue pill)
     *        with optional uniform scale lock and Reset-to-Default arrow.
     */
    bool DrawVec3Control(const char* id,
                         float values[3],
                         float resetValue = 0.0f,
                         float speed = 0.05f,
                         bool allowScaleLock = false,
                         bool* inOutScaleLocked = nullptr,
                         bool* outResetClicked = nullptr);

    bool DrawVec2Control(const char* id,
                         float values[2],
                         float resetValue = 0.0f,
                         float speed = 0.05f,
                         bool* outResetClicked = nullptr);

    /**
     * @brief Minimal track slider with numeric readout pill beside the track so the thumb
     *        never covers digits.
     */
    bool CleanSliderFloat(const char* id,
                          float* value,
                          float minVal,
                          float maxVal,
                          const char* format = "%.2f",
                          float width = -1.0f);

    /**
     * @brief Floating translucent pill container for Viewport HUD clusters using ImDrawListSplitter.
     */
    void BeginFloatingHudPill(ImDrawListSplitter& splitter, ImVec2 padding = ImVec2(6.0f, 4.0f));
    void EndFloatingHudPill(ImDrawListSplitter& splitter,
                            ImVec2 padding = ImVec2(6.0f, 4.0f),
                            float rounding = 6.0f);

    /**
     * @brief Compact square/pill button with centered icon font glyph, vector drawer, or SVG icon
     *        and Warm Amber active state.
     */
    bool HudIconButton(const char* id,
                       const char* iconGlyphOrLabel,
                       bool active,
                       const char* tooltip = nullptr,
                       const ColoredVectorIconFn& vectorIcon = {},
                       ImVec2 size = ImVec2(26.0f, 24.0f));
    bool HudSvgButton(const char* id,
                      EditorIconId iconId,
                      bool active,
                      const char* tooltip = nullptr,
                      ImVec2 size = ImVec2(26.0f, 24.0f),
                      const ImVec4* customIconTint = nullptr);

    /**
     * @brief Crisp small colored category/status badge pill.
     */
    void CategoryBadge(const char* label, const ImVec4& accentColor, bool filled = false);

    /**
     * @brief Crisp vertical hairline toolbar divider respecting ItemSpacing.
     */
    void ToolbarSeparator(float height = 18.0f);

    /**
     * @brief Helper to render a subdued tinted accent button cleanly.
     */
    bool AccentButton(const char* label, const ImVec4& accentColor, ImVec2 size = ImVec2(0.0f, 0.0f));

} // namespace Kite::EditorWidgets
