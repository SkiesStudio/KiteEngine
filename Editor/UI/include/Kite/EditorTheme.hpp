#pragma once

#include <imgui.h>
#include <string>

namespace Kite {

    /**
     * @brief UE5 Slate Obsidian design palette, typography metrics, and category accent system.
     *        Centralizes surface hierarchy (Void -> Panel -> Elevated -> Header), hairline borders,
     *        brand/transport/axis accents, and asset category colors across the KiteEngine Editor.
     */
    namespace EditorTheme {

        // 4-tier Slate Obsidian surfaces
        inline constexpr ImVec4 BgVoid          = ImVec4(0.059f, 0.059f, 0.071f, 1.00f); // #0F0F12 Dockspace / deepest well
        inline constexpr ImVec4 BgPanel         = ImVec4(0.086f, 0.086f, 0.106f, 1.00f); // #16161B Docked panels
        inline constexpr ImVec4 BgElevated      = ImVec4(0.118f, 0.118f, 0.145f, 1.00f); // #1E1E25 Toolbars, menus, cards
        inline constexpr ImVec4 BgHeader        = ImVec4(0.141f, 0.141f, 0.173f, 1.00f); // #24242C Section / table headers
        inline constexpr ImVec4 BgInput         = ImVec4(0.071f, 0.071f, 0.090f, 1.00f); // #121217 Input & search wells
        inline constexpr ImVec4 BgHover         = ImVec4(0.173f, 0.173f, 0.212f, 1.00f); // #2C2C36 Hovered interactive control
        inline constexpr ImVec4 BgActive        = ImVec4(0.204f, 0.204f, 0.251f, 1.00f); // #343440 Pressed / active control
        inline constexpr ImVec4 BgFloatingHud   = ImVec4(0.078f, 0.078f, 0.102f, 0.88f); // #14141A @ 88% Viewport pills
        inline constexpr ImVec4 BgCardThumb     = ImVec4(0.102f, 0.106f, 0.129f, 1.00f); // #1A1B21 Asset card preview well

        // Hairline 1px borders
        inline constexpr ImVec4 BorderSubtle    = ImVec4(0.153f, 0.153f, 0.188f, 1.00f); // #272730
        inline constexpr ImVec4 BorderStrong    = ImVec4(0.220f, 0.220f, 0.275f, 1.00f); // #383846
        inline constexpr ImVec4 BorderHud       = ImVec4(1.000f, 1.000f, 1.000f, 0.10f); // Subtle glass rim
        inline constexpr ImVec4 SeparatorLine   = ImVec4(0.145f, 0.145f, 0.180f, 1.00f);

        // Typography hierarchy
        inline constexpr ImVec4 TextPrimary     = ImVec4(0.902f, 0.910f, 0.933f, 1.00f); // #E6E8EE
        inline constexpr ImVec4 TextSecondary   = ImVec4(0.608f, 0.631f, 0.690f, 1.00f); // #9BA1B0
        inline constexpr ImVec4 TextMuted       = ImVec4(0.416f, 0.439f, 0.502f, 1.00f); // #6A7080

        // Brand & interactive accents (UE5 Azure)
        inline constexpr ImVec4 AccentBlue      = ImVec4(0.176f, 0.490f, 1.000f, 1.00f); // #2D7DFF
        inline constexpr ImVec4 AccentBlueHover = ImVec4(0.271f, 0.561f, 1.000f, 1.00f); // #458FFF
        inline constexpr ImVec4 AccentBlueSoft  = ImVec4(0.176f, 0.490f, 1.000f, 0.24f); // Selected row tint
        inline constexpr ImVec4 AccentBlueDim   = ImVec4(0.176f, 0.490f, 1.000f, 0.14f);

        // Transport, compile, diagnostics
        inline constexpr ImVec4 PlayGreen       = ImVec4(0.169f, 0.714f, 0.451f, 1.00f); // #2BB673
        inline constexpr ImVec4 PlayGreenSoft   = ImVec4(0.169f, 0.714f, 0.451f, 0.20f);
        inline constexpr ImVec4 PauseAmber      = ImVec4(0.898f, 0.663f, 0.231f, 1.00f); // #E5A93B
        inline constexpr ImVec4 StopRed         = ImVec4(0.851f, 0.294f, 0.294f, 1.00f); // #D94B4B
        inline constexpr ImVec4 CompileCyan     = ImVec4(0.208f, 0.722f, 0.902f, 1.00f); // #35B8E6
        inline constexpr ImVec4 InfoBlue        = ImVec4(0.320f, 0.650f, 0.980f, 1.00f);
        inline constexpr ImVec4 WarningAmber    = ImVec4(0.920f, 0.680f, 0.240f, 1.00f);
        inline constexpr ImVec4 ErrorRed        = ImVec4(0.900f, 0.300f, 0.300f, 1.00f);

        // Transform axis colors (UE5 RGB pills)
        inline constexpr ImVec4 AxisX           = ImVec4(0.851f, 0.263f, 0.263f, 1.00f); // #D94343
        inline constexpr ImVec4 AxisY           = ImVec4(0.247f, 0.659f, 0.310f, 1.00f); // #3FA84F
        inline constexpr ImVec4 AxisZ           = ImVec4(0.227f, 0.482f, 0.878f, 1.00f); // #3A7BE0
        inline constexpr ImVec4 AxisW           = ImVec4(0.651f, 0.388f, 0.800f, 1.00f); // #A663CC

        // Asset category bar accents (UE5 Content Browser signature stripes)
        inline constexpr ImVec4 CatScene        = ImVec4(0.180f, 0.659f, 0.612f, 1.00f); // #2EA89C Teal
        inline constexpr ImVec4 CatMaterial     = ImVec4(0.176f, 0.710f, 0.404f, 1.00f); // #2DB567 Emerald
        inline constexpr ImVec4 CatShader       = ImVec4(0.231f, 0.510f, 0.965f, 1.00f); // #3B82F6 Azure
        inline constexpr ImVec4 CatTexture      = ImVec4(0.851f, 0.294f, 0.361f, 1.00f); // #D94B5C Crimson
        inline constexpr ImVec4 CatMesh         = ImVec4(0.227f, 0.757f, 0.878f, 1.00f); // #3AC1E0 Cyan
        inline constexpr ImVec4 CatAudio        = ImVec4(0.557f, 0.361f, 0.851f, 1.00f); // #8E5CD9 Violet
        inline constexpr ImVec4 CatAnimation    = ImVec4(0.851f, 0.643f, 0.220f, 1.00f); // #D9A438 Amber
        inline constexpr ImVec4 CatVFX          = ImVec4(0.902f, 0.494f, 0.133f, 1.00f); // #E67E22 Orange
        inline constexpr ImVec4 CatPrefab       = ImVec4(0.322f, 0.580f, 0.886f, 1.00f); // #5294E2 Sky Blue
        inline constexpr ImVec4 CatUI           = ImVec4(0.851f, 0.357f, 0.710f, 1.00f); // #D95BB5 Magenta
        inline constexpr ImVec4 CatFolder       = ImVec4(0.831f, 0.643f, 0.290f, 1.00f); // #D4A44A Folder Gold
        inline constexpr ImVec4 CatScript       = ImVec4(0.478f, 0.620f, 0.761f, 1.00f); // #7A9EC2 Slate Blue
        inline constexpr ImVec4 CatDefault      = ImVec4(0.440f, 0.465f, 0.530f, 1.00f);

        // Apply the full UE5 Slate Obsidian palette + layout metrics to ImGuiStyle
        void ApplyObsidianTheme(ImGuiStyle& style, float dpiScale = 1.0f);
        void ApplyObsidianColors(ImGuiStyle& style);
        void ApplyObsidianMetrics(ImGuiStyle& style, float dpiScale = 1.0f);

        // Color & asset helpers
        ImU32 ToU32(const ImVec4& col, float alphaScale = 1.0f);
        ImVec4 WithAlpha(const ImVec4& col, float alpha);
        ImVec4 GetAssetCategoryColor(const std::string& assetTypeOrExtension);

    } // namespace EditorTheme

} // namespace Kite
