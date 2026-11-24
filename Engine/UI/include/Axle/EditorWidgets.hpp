#pragma once

#include <imgui.h>
#include <cstddef>
#include <functional>
#include <string>

namespace Axle::EditorWidgets {

    using VectorIconFn = std::function<void(ImDrawList*, ImVec2, float)>;
    using ColoredVectorIconFn = std::function<void(ImDrawList*, ImVec2, float, ImU32)>;

    /**
     * @brief Renders a UE5-styled search input pill with embedded search icon, non-overlapping hint,
     *        and a right-side clear ('X') button when non-empty.
     */
    bool SearchInput(const char* id, char* buf, size_t bufSize, const char* hint = "Search...", float width = -1.0f);
    bool SearchInput(const char* id, std::string& text, const char* hint = "Search...", float width = -1.0f);
    bool SearchFilterInput(const char* id, ImGuiTextFilter& filter, const char* hint = "Search...", float width = -1.0f);

    /**
     * @brief Renders a UE5 collapsible component card header with chevron, optional crisp vector icon
     *        with zero glyph overlap, bold title, optional right-aligned context ('...') button,
     *        and optional active toggle checkbox.
     *        Always pair a true return value with EndComponentCard().
     */
    bool BeginComponentCard(const char* id,
                            const std::string& title,
                            bool defaultOpen = true,
                            const VectorIconFn& iconDrawer = {},
                            bool* outContextMenuClicked = nullptr,
                            bool* inOutEnabledToggle = nullptr);
    void EndComponentCard();

    /**
     * @brief 2-column UE5 Details property grid (left label, right control + optional reset arrow).
     */
    bool BeginPropertyGrid(const char* id, float labelRatio = 0.38f);
    void PropertyRow(const char* label,
                     const char* tooltip = nullptr,
                     bool isModified = false,
                     bool* outResetClicked = nullptr);
    void EndPropertyGrid();

    /**
     * @brief Draws a UE5 RGB color-coded Vec3 editor (X red pill, Y green pill, Z blue pill)
     *        with optional uniform scale lock and Reset-to-Default arrow.
     *        Returns true if any component was edited.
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
     * @brief Compact square/pill button with centered icon font glyph or vector drawer and
     *        UE5 Azure active state.
     */
    bool HudIconButton(const char* id,
                       const char* iconGlyphOrLabel,
                       bool active,
                       const char* tooltip = nullptr,
                       const ColoredVectorIconFn& vectorIcon = {},
                       ImVec2 size = ImVec2(26.0f, 24.0f));

    /**
     * @brief Crisp small colored category/status badge pill (e.g. RHI backend, Entity tag, Asset type).
     */
    void CategoryBadge(const char* label, const ImVec4& accentColor, bool filled = false);

    /**
     * @brief Crisp vertical hairline toolbar divider respecting ItemSpacing.
     */
    void ToolbarSeparator(float height = 18.0f);

    /**
     * @brief Helper to render an underlined header-tab look or colored accent button cleanly.
     */
    bool AccentButton(const char* label, const ImVec4& accentColor, ImVec2 size = ImVec2(0.0f, 0.0f));

} // namespace Axle::EditorWidgets
