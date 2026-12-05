#include "Kite/EditorTheme.hpp"

#include <algorithm>
#include <cctype>

namespace Kite::EditorTheme {

    namespace {
        std::string ToLowerCopy(const std::string& value) {
            std::string out = value;
            std::transform(out.begin(), out.end(), out.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }
    } // namespace

    void ApplyObsidianTheme(ImGuiStyle& style, float dpiScale) {
        ApplyObsidianColors(style);
        ApplyObsidianMetrics(style, dpiScale);
    }

    void ApplyObsidianColors(ImGuiStyle& style) {
        ImGui::StyleColorsDark(&style);
        auto& colors = style.Colors;

        // Typography
        colors[ImGuiCol_Text]                   = TextPrimary;
        colors[ImGuiCol_TextDisabled]           = TextMuted;
        colors[ImGuiCol_TextSelectedBg]         = ImVec4(AccentBlue.x, AccentBlue.y, AccentBlue.z, 0.36f);

        // 4-tier Slate Obsidian surfaces
        colors[ImGuiCol_WindowBg]               = BgPanel;
        colors[ImGuiCol_ChildBg]                = BgPanel;
        colors[ImGuiCol_PopupBg]                = ImVec4(BgElevated.x, BgElevated.y, BgElevated.z, 0.98f);
        colors[ImGuiCol_Border]                 = BorderSubtle;
        colors[ImGuiCol_BorderShadow]           = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);

        // Input wells, sliders & checkboxes
        colors[ImGuiCol_FrameBg]                = BgInput;
        colors[ImGuiCol_FrameBgHovered]         = BgHover;
        colors[ImGuiCol_FrameBgActive]          = BgActive;

        // Title & Menu Bar
        colors[ImGuiCol_TitleBg]                = BgVoid;
        colors[ImGuiCol_TitleBgActive]          = BgElevated;
        colors[ImGuiCol_TitleBgCollapsed]       = BgVoid;
        colors[ImGuiCol_MenuBarBg]              = BgElevated;

        // Scrollbars (pure neutral graphite)
        colors[ImGuiCol_ScrollbarBg]            = ImVec4(BgVoid.x, BgVoid.y, BgVoid.z, 0.60f);
        colors[ImGuiCol_ScrollbarGrab]          = ImVec4(0.22f, 0.22f, 0.22f, 1.00f);
        colors[ImGuiCol_ScrollbarGrabHovered]   = ImVec4(0.30f, 0.30f, 0.30f, 1.00f);
        colors[ImGuiCol_ScrollbarGrabActive]    = ImVec4(0.40f, 0.40f, 0.40f, 1.00f);

        // Accents & interactive states (Warm Amber)
        colors[ImGuiCol_CheckMark]              = AccentPrimaryHover;
        colors[ImGuiCol_CheckboxSelectedBg]     = AccentPrimarySoft;
        colors[ImGuiCol_SliderGrab]             = AccentPrimary;
        colors[ImGuiCol_SliderGrabActive]       = AccentPrimaryHover;

        // Buttons
        colors[ImGuiCol_Button]                 = BgElevated;
        colors[ImGuiCol_ButtonHovered]          = BgHover;
        colors[ImGuiCol_ButtonActive]           = BgActive;

        // Headers / Tree nodes / Selectables
        colors[ImGuiCol_Header]                 = BgHeader;
        colors[ImGuiCol_HeaderHovered]          = BgHover;
        colors[ImGuiCol_HeaderActive]           = AccentPrimarySoft;

        // Separators & Docking Splitters
        colors[ImGuiCol_Separator]              = SeparatorLine;
        colors[ImGuiCol_SeparatorHovered]       = AccentPrimary;
        colors[ImGuiCol_SeparatorActive]        = AccentPrimaryHover;

        // Resize grips
        colors[ImGuiCol_ResizeGrip]             = ImVec4(0.26f, 0.26f, 0.26f, 0.35f);
        colors[ImGuiCol_ResizeGripHovered]      = ImVec4(AccentPrimary.x, AccentPrimary.y, AccentPrimary.z, 0.70f);
        colors[ImGuiCol_ResizeGripActive]       = AccentPrimary;

        // Tabs (Matte docked tabs with subtle Warm Amber top accent)
        colors[ImGuiCol_Tab]                    = BgVoid;
        colors[ImGuiCol_TabHovered]             = BgElevated;
        colors[ImGuiCol_TabSelected]            = BgPanel;
        colors[ImGuiCol_TabSelectedOverline]    = AccentPrimary;
        colors[ImGuiCol_TabDimmed]              = BgVoid;
        colors[ImGuiCol_TabDimmedSelected]      = ImVec4(0.115f, 0.115f, 0.115f, 1.00f);
        colors[ImGuiCol_TabDimmedSelectedOverline] = ImVec4(AccentPrimary.x, AccentPrimary.y, AccentPrimary.z, 0.40f);

        // Docking
        colors[ImGuiCol_DockingPreview]         = ImVec4(AccentPrimary.x, AccentPrimary.y, AccentPrimary.z, 0.38f);
        colors[ImGuiCol_DockingEmptyBg]         = BgVoid;

        // Tables & Property grids
        colors[ImGuiCol_TableHeaderBg]          = BgHeader;
        colors[ImGuiCol_TableBorderStrong]      = BorderStrong;
        colors[ImGuiCol_TableBorderLight]       = BorderSubtle;
        colors[ImGuiCol_TableRowBg]             = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        colors[ImGuiCol_TableRowBgAlt]          = ImVec4(1.0f, 1.0f, 1.0f, 0.015f);
        colors[ImGuiCol_TextLink]               = AccentPrimaryHover;
        colors[ImGuiCol_TreeLines]              = BorderSubtle;

        // Plots, DragDrop & Keyboard Navigation
        colors[ImGuiCol_PlotLines]              = AccentPrimary;
        colors[ImGuiCol_PlotLinesHovered]       = AccentPrimaryHover;
        colors[ImGuiCol_PlotHistogram]          = PlayGreen;
        colors[ImGuiCol_PlotHistogramHovered]   = CompileCyan;
        colors[ImGuiCol_DragDropTarget]         = ImVec4(AccentPrimary.x, AccentPrimary.y, AccentPrimary.z, 0.90f);
        colors[ImGuiCol_NavCursor]              = AccentPrimary;
        colors[ImGuiCol_NavWindowingHighlight]  = ImVec4(AccentPrimary.x, AccentPrimary.y, AccentPrimary.z, 0.70f);
        colors[ImGuiCol_NavWindowingDimBg]      = ImVec4(0.02f, 0.02f, 0.02f, 0.55f);
        colors[ImGuiCol_ModalWindowDimBg]       = ImVec4(0.02f, 0.02f, 0.02f, 0.65f);
    }

    void ApplyObsidianMetrics(ImGuiStyle& style, float dpiScale) {
        const float s = (dpiScale > 0.5f) ? dpiScale : 1.0f;

        style.WindowRounding         = 0.0f;
        style.ChildRounding          = 3.5f;
        style.FrameRounding          = 3.5f;
        style.PopupRounding          = 5.0f;
        style.ScrollbarRounding      = 4.0f;
        style.GrabRounding           = 3.0f;
        style.TabRounding            = 3.0f;
        style.TreeLinesRounding      = 2.0f;

        style.WindowPadding          = ImVec2(7.0f * s, 7.0f * s);
        style.FramePadding           = ImVec2(7.0f * s, 4.0f * s);
        style.CellPadding            = ImVec2(6.0f * s, 3.0f * s);
        style.ItemSpacing            = ImVec2(6.0f * s, 4.0f * s);
        style.ItemInnerSpacing       = ImVec2(5.0f * s, 4.0f * s);
        style.TouchExtraPadding      = ImVec2(0.0f, 0.0f);
        style.IndentSpacing          = 14.0f * s;
        style.ScrollbarSize          = 10.0f * s;
        style.GrabMinSize            = 8.0f * s;

        style.WindowBorderSize       = 1.0f;
        style.ChildBorderSize        = 1.0f;
        style.PopupBorderSize        = 1.0f;
        style.FrameBorderSize        = 0.0f;
        style.TabBorderSize          = 0.0f;
        style.TabBarBorderSize       = 1.0f;
        style.TabBarOverlineSize     = 2.0f;
        style.DockingSeparatorSize   = 2.0f;
        style.SeparatorTextBorderSize = 1.0f;
        style.WindowMenuButtonPosition = ImGuiDir_Right;
    }

    ImU32 ToU32(const ImVec4& col, float alphaScale) {
        ImVec4 c = col;
        c.w = std::clamp(c.w * alphaScale, 0.0f, 1.0f);
        return ImGui::ColorConvertFloat4ToU32(c);
    }

    ImVec4 WithAlpha(const ImVec4& col, float alpha) {
        return ImVec4(col.x, col.y, col.z, std::clamp(alpha, 0.0f, 1.0f));
    }

    ImVec4 GetAssetCategoryColor(const std::string& assetTypeOrExtension) {
        const std::string k = ToLowerCopy(assetTypeOrExtension);
        if (k.empty()) return CatDefault;

        if (k.find("folder") != std::string::npos || k == "dir" || k == "directory")
            return CatFolder;
        if (k.find("material") != std::string::npos || k == ".kitemat" || k == "mat")
            return CatMaterial;
        if (k.find("shader") != std::string::npos || k == ".hlsl" || k == ".kiteshader")
            return CatShader;
        if (k.find("texture") != std::string::npos || k.find("image") != std::string::npos ||
            k == ".png" || k == ".jpg" || k == ".jpeg" || k == ".tga" || k == ".dds" || k == ".hdr" || k == ".exr")
            return CatTexture;
        if (k.find("mesh") != std::string::npos || k.find("model") != std::string::npos ||
            k == ".obj" || k == ".fbx" || k == ".gltf" || k == ".glb" || k == ".kitemesh")
            return CatMesh;
        if (k.find("scene") != std::string::npos || k == ".kitescene" || k == ".scene")
            return CatScene;
        if (k.find("audio") != std::string::npos || k.find("sound") != std::string::npos ||
            k == ".wav" || k == ".ogg" || k == ".mp3")
            return CatAudio;
        if (k.find("anim") != std::string::npos || k == ".kiteanim")
            return CatAnimation;
        if (k.find("vfx") != std::string::npos || k.find("particle") != std::string::npos)
            return CatVFX;
        if (k.find("prefab") != std::string::npos || k.find("assembly") != std::string::npos ||
            k == ".kiteprefab" || k == ".kiteasm")
            return CatPrefab;
        if (k.find("ui") != std::string::npos || k.find("canvas") != std::string::npos)
            return CatUI;
        if (k.find("script") != std::string::npos || k.find("lua") != std::string::npos || k.find("code") != std::string::npos ||
            k == ".lua" || k == ".cpp" || k == ".hpp" || k == ".json")
            return CatScript;

        return CatDefault;
    }

} // namespace Kite::EditorTheme
