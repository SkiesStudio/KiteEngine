#pragma once

#include <imgui.h>
#include <string>

namespace Kite {

    /**
     * @brief Matte Graphite & Warm Amber design palette, typography metrics, and semantic accent system.
     *        Centralizes achromatic surface hierarchy (Void -> Recessed -> Panel -> Elevated -> Header),
     *        top-edge bevel highlights, warm amber active accents, and asset category colors across KiteEditor.
     */
    namespace EditorTheme {

        // 5-tier Neutral Matte Graphite surfaces (achromatic R == G == B, zero purple/indigo cast)
        inline constexpr ImVec4 BgVoid          = ImVec4(0.047f, 0.047f, 0.047f, 1.00f); // #0C0C0C Dockspace / outer frame
        inline constexpr ImVec4 BgInput         = ImVec4(0.067f, 0.067f, 0.067f, 1.00f); // #111111 Recessed input & search wells
        inline constexpr ImVec4 BgRecessed      = BgInput;
        inline constexpr ImVec4 BgPanel         = ImVec4(0.094f, 0.094f, 0.094f, 1.00f); // #181818 Docked panel bodies
        inline constexpr ImVec4 BgElevated      = ImVec4(0.125f, 0.125f, 0.125f, 1.00f); // #202020 Toolbars, pills, cards, menus
        inline constexpr ImVec4 BgHeader        = ImVec4(0.149f, 0.149f, 0.149f, 1.00f); // #262626 Section / table headers
        inline constexpr ImVec4 BgHover         = ImVec4(0.180f, 0.180f, 0.180f, 1.00f); // #2E2E2E Hovered interactive control
        inline constexpr ImVec4 BgActive        = ImVec4(0.212f, 0.212f, 0.212f, 1.00f); // #363636 Pressed / active neutral control
        inline constexpr ImVec4 BgFloatingHud   = ImVec4(0.078f, 0.078f, 0.078f, 0.92f); // #141414 @ 92% Viewport floating pills
        inline constexpr ImVec4 BgCardThumb     = ImVec4(0.082f, 0.082f, 0.082f, 1.00f); // #151515 Asset card preview well

        // Hairline borders, bevel highlights & drop shadows
        inline constexpr ImVec4 BorderSubtle    = ImVec4(0.141f, 0.141f, 0.141f, 1.00f); // #242424
        inline constexpr ImVec4 BorderStrong    = ImVec4(0.200f, 0.200f, 0.200f, 1.00f); // #333333
        inline constexpr ImVec4 BorderHud       = ImVec4(1.000f, 1.000f, 1.000f, 0.08f); // Subtle glass rim
        inline constexpr ImVec4 HighlightTop    = ImVec4(1.000f, 1.000f, 1.000f, 0.055f);// Micro-bevel top edge highlight
        inline constexpr ImVec4 ShadowDrop      = ImVec4(0.000f, 0.000f, 0.000f, 0.42f); // Soft drop shadow
        inline constexpr ImVec4 SeparatorLine   = ImVec4(0.133f, 0.133f, 0.133f, 1.00f); // #222222

        // Typography hierarchy
        inline constexpr ImVec4 TextPrimary     = ImVec4(0.894f, 0.894f, 0.894f, 1.00f); // #E4E4E4
        inline constexpr ImVec4 TextSecondary   = ImVec4(0.620f, 0.620f, 0.620f, 1.00f); // #9E9E9E
        inline constexpr ImVec4 TextMuted       = ImVec4(0.400f, 0.400f, 0.400f, 1.00f); // #666666

        // Brand & interactive accents (Lucky Engine Warm Amber / Gold)
        inline constexpr ImVec4 AccentPrimary      = ImVec4(0.847f, 0.604f, 0.235f, 1.00f); // #D89A3C
        inline constexpr ImVec4 AccentPrimaryHover = ImVec4(0.898f, 0.663f, 0.298f, 1.00f); // #E5A94C
        inline constexpr ImVec4 AccentPrimarySoft  = ImVec4(0.847f, 0.604f, 0.235f, 0.20f); // Subtle active/selected fill
        inline constexpr ImVec4 AccentPrimaryDim   = ImVec4(0.847f, 0.604f, 0.235f, 0.12f);

        // Compatibility aliases so existing callers immediately adopt Warm Amber without bright blue leaks
        inline constexpr ImVec4 AccentBlue      = AccentPrimary;
        inline constexpr ImVec4 AccentBlueHover = AccentPrimaryHover;
        inline constexpr ImVec4 AccentBlueSoft  = AccentPrimarySoft;
        inline constexpr ImVec4 AccentBlueDim   = AccentPrimaryDim;

        // Semantic icon tints
        inline constexpr ImVec4 IconNeutral     = ImVec4(0.824f, 0.824f, 0.824f, 1.00f); // #D2D2D2
        inline constexpr ImVec4 IconMuted       = ImVec4(0.478f, 0.478f, 0.478f, 1.00f); // #7A7A7A
        inline constexpr ImVec4 IconLight       = ImVec4(0.890f, 0.725f, 0.467f, 1.00f); // #E3B977
        inline constexpr ImVec4 IconCollider    = ImVec4(0.494f, 0.800f, 0.671f, 1.00f); // #7ECCAB
        inline constexpr ImVec4 IconTrigger     = ImVec4(0.725f, 0.651f, 0.918f, 1.00f); // #B9A6EA

        // Transport, compile, diagnostics (restrained saturation)
        inline constexpr ImVec4 PlayGreen       = ImVec4(0.231f, 0.651f, 0.431f, 1.00f); // #3BA66E
        inline constexpr ImVec4 PlayGreenSoft   = ImVec4(0.231f, 0.651f, 0.431f, 0.20f);
        inline constexpr ImVec4 PauseAmber      = ImVec4(0.847f, 0.604f, 0.235f, 1.00f); // #D89A3C
        inline constexpr ImVec4 StopRed         = ImVec4(0.788f, 0.294f, 0.294f, 1.00f); // #C94B4B
        inline constexpr ImVec4 CompileCyan     = ImVec4(0.345f, 0.600f, 0.722f, 1.00f); // #5899B8
        inline constexpr ImVec4 InfoBlue        = ImVec4(0.361f, 0.604f, 0.839f, 1.00f); // #5C9AD6
        inline constexpr ImVec4 WarningAmber    = ImVec4(0.875f, 0.651f, 0.255f, 1.00f); // #DFA641
        inline constexpr ImVec4 ErrorRed        = ImVec4(0.839f, 0.310f, 0.310f, 1.00f); // #D64F4F

        // Transform axis colors (restrained ergonomic RGB pills)
        inline constexpr ImVec4 AxisX           = ImVec4(0.745f, 0.267f, 0.267f, 1.00f); // #BE4444
        inline constexpr ImVec4 AxisY           = ImVec4(0.267f, 0.588f, 0.318f, 1.00f); // #449651
        inline constexpr ImVec4 AxisZ           = ImVec4(0.255f, 0.467f, 0.765f, 1.00f); // #4177C3
        inline constexpr ImVec4 AxisW           = ImVec4(0.600f, 0.388f, 0.722f, 1.00f); // #9963B8

        // Asset category bar accents (subdued tool-grade tones)
        inline constexpr ImVec4 CatScene        = ImVec4(0.275f, 0.620f, 0.580f, 1.00f);
        inline constexpr ImVec4 CatMaterial     = ImVec4(0.310f, 0.667f, 0.467f, 1.00f);
        inline constexpr ImVec4 CatShader       = ImVec4(0.361f, 0.569f, 0.788f, 1.00f);
        inline constexpr ImVec4 CatTexture      = ImVec4(0.765f, 0.345f, 0.392f, 1.00f);
        inline constexpr ImVec4 CatMesh         = ImVec4(0.345f, 0.659f, 0.745f, 1.00f);
        inline constexpr ImVec4 CatAudio        = ImVec4(0.620f, 0.494f, 0.800f, 1.00f);
        inline constexpr ImVec4 CatAnimation    = ImVec4(0.824f, 0.643f, 0.329f, 1.00f);
        inline constexpr ImVec4 CatVFX          = ImVec4(0.824f, 0.525f, 0.267f, 1.00f);
        inline constexpr ImVec4 CatPrefab       = ImVec4(0.420f, 0.600f, 0.788f, 1.00f);
        inline constexpr ImVec4 CatUI           = ImVec4(0.745f, 0.439f, 0.667f, 1.00f);
        inline constexpr ImVec4 CatFolder       = ImVec4(0.560f, 0.560f, 0.560f, 1.00f); // Matte neutral folder
        inline constexpr ImVec4 CatScript       = ImVec4(0.533f, 0.627f, 0.718f, 1.00f);
        inline constexpr ImVec4 CatDefault      = ImVec4(0.460f, 0.460f, 0.460f, 1.00f);

        // Apply the full Matte Graphite & Warm Amber palette + layout metrics to ImGuiStyle
        void ApplyObsidianTheme(ImGuiStyle& style, float dpiScale = 1.0f);
        void ApplyObsidianColors(ImGuiStyle& style);
        void ApplyObsidianMetrics(ImGuiStyle& style, float dpiScale = 1.0f);

        // Color & asset helpers
        ImU32 ToU32(const ImVec4& col, float alphaScale = 1.0f);
        ImVec4 WithAlpha(const ImVec4& col, float alpha);
        ImVec4 GetAssetCategoryColor(const std::string& assetTypeOrExtension);

    } // namespace EditorTheme

} // namespace Kite
