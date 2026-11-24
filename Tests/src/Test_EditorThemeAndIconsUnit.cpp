#include <Axle/EditorIcons.hpp>
#include <Axle/EditorTheme.hpp>
#include <Axle/ImGuiLayer.hpp>
#include <Axle/UIVectorIcons.hpp>

#include <imgui.h>
#include <imgui_internal.h>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL " << __LINE__ << ": " #expr "\n"; return false; } } while (0)

namespace {

    using namespace Axle;

    ImWchar DecodeFirstUtf8(const char* utf8) {
        if (!utf8) return 0;
        const auto* s = reinterpret_cast<const unsigned char*>(utf8);
        if ((s[0] & 0x80) == 0) return s[0];
        if ((s[0] & 0xE0) == 0xC0 && s[1] != 0)
            return ((ImWchar)(s[0] & 0x1F) << 6) | (ImWchar)(s[1] & 0x3F);
        if ((s[0] & 0xF0) == 0xE0 && s[1] != 0 && s[2] != 0)
            return ((ImWchar)(s[0] & 0x0F) << 12) | ((ImWchar)(s[1] & 0x3F) << 6) | (ImWchar)(s[2] & 0x3F);
        if ((s[0] & 0xF8) == 0xF0 && s[1] != 0 && s[2] != 0 && s[3] != 0)
            return ((ImWchar)(s[0] & 0x07) << 18) | ((ImWchar)(s[1] & 0x3F) << 12) | ((ImWchar)(s[2] & 0x3F) << 6) | (ImWchar)(s[3] & 0x3F);
        return 0;
    }

    float Luminance(const ImVec4& c) {
        return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
    }

    struct HeadlessImGuiContext {
        ImGuiContext* Prev = nullptr;
        ImGuiContext* Ctx = nullptr;
        explicit HeadlessImGuiContext(bool enableRendererHasTextures) {
            Prev = ImGui::GetCurrentContext();
            Ctx = ImGui::CreateContext();
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.DisplaySize = ImVec2(1600.0f, 900.0f);
            io.DeltaTime = 1.0f / 60.0f;
            if (enableRendererHasTextures) {
                io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            }
        }
        ~HeadlessImGuiContext() {
            ImGui::DestroyContext(Ctx);
            ImGui::SetCurrentContext(Prev);
        }
    };

    bool TestObsidianPaletteAndMetrics() {
        ImGuiStyle style;
        EditorTheme::ApplyObsidianTheme(style, 1.0f);

        // Verify strict 4-tier luminance hierarchy: Void < Panel < Elevated < Header
        const float lVoid = Luminance(EditorTheme::BgVoid);
        const float lPanel = Luminance(EditorTheme::BgPanel);
        const float lElevated = Luminance(EditorTheme::BgElevated);
        const float lHeader = Luminance(EditorTheme::BgHeader);
        CHECK(lVoid < lPanel);
        CHECK(lPanel < lElevated);
        CHECK(lElevated < lHeader);

        // High readability contrast between primary text and panel surface
        CHECK(Luminance(EditorTheme::TextPrimary) > 0.75f);
        CHECK(Luminance(style.Colors[ImGuiCol_WindowBg]) == lPanel);
        CHECK(style.FrameBorderSize == 1.0f);
        CHECK(style.WindowRounding == 0.0f);
        CHECK(style.FrameRounding >= 2.0f && style.FrameRounding <= 4.0f);
        CHECK(style.TabBarOverlineSize >= 1.5f);

        // Asset category colors should differentiate primary asset classes
        const ImVec4 mat = EditorTheme::GetAssetCategoryColor(".axlemat");
        const ImVec4 shd = EditorTheme::GetAssetCategoryColor(".hlsl");
        const ImVec4 tex = EditorTheme::GetAssetCategoryColor(".png");
        const ImVec4 msh = EditorTheme::GetAssetCategoryColor(".obj");
        const ImVec4 vfx = EditorTheme::GetAssetCategoryColor(".axlevfx");
        const ImVec4 scn = EditorTheme::GetAssetCategoryColor(".axlescene");
        CHECK(mat.y > mat.x && mat.y > mat.z);
        CHECK(shd.z > shd.x);
        CHECK(tex.x > tex.y && tex.x > tex.z);
        CHECK(msh.z > msh.x);
        CHECK(vfx.x > vfx.z);
        CHECK(scn.y > scn.x);

        return true;
    }

    bool TestFontAtlasAndBundledIcons() {
        HeadlessImGuiContext guard(/*enableRendererHasTextures=*/true);
        auto& io = ImGui::GetIO();
        ImGuiLayer::LoadEditorFonts(io, 1.0f);

        CHECK(ImGuiLayer::GetRegularFont() != nullptr);
        CHECK(ImGuiLayer::GetBoldFont() != nullptr);
        CHECK(ImGuiLayer::GetHeaderFont() != nullptr);
        CHECK(ImGuiLayer::GetSmallFont() != nullptr);
        CHECK(ImGuiLayer::GetCodeFont() != nullptr);

        // Apply UE5 Obsidian theme + begin a headless frame to trigger on-demand glyph baking
        EditorTheme::ApplyObsidianTheme(ImGui::GetStyle(), 1.0f);
        ImGui::NewFrame();

        ImFont* regular = ImGuiLayer::GetRegularFont();
        CHECK(regular->Sources.Size >= 3); // Base UI font + lucide.ttf + codicon.ttf
        ImFontBaked* baked = regular->GetFontBaked(15.5f);
        CHECK(baked != nullptr);

        // Every bundled Lucide & Codicon icon glyph used across Toolbar, Outliner, Inspector, Console, Browser must resolve cleanly
        const char* requiredIcons[] = {
            AXLE_ICON_SAVE, AXLE_ICON_PLUS, AXLE_ICON_HAMMER,
            AXLE_ICON_PLAY, AXLE_ICON_PAUSE, AXLE_ICON_STOP, AXLE_ICON_STEP_FORWARD,
            AXLE_ICON_SELECT, AXLE_ICON_MOVE, AXLE_ICON_ROTATE, AXLE_ICON_SCALE, AXLE_ICON_RECT_TOOL,
            AXLE_ICON_GLOBE, AXLE_ICON_BOX, AXLE_ICON_MAGNET, AXLE_ICON_EYE, AXLE_ICON_EYE_OFF,
            AXLE_ICON_CAMERA, AXLE_ICON_SPARKLES, AXLE_ICON_FOLDER, AXLE_ICON_FOLDER_TREE,
            AXLE_ICON_FILE_CODE, AXLE_ICON_IMAGE, AXLE_ICON_SEARCH, AXLE_ICON_CLOSE,
            AXLE_ICON_CHEVRON_DOWN, AXLE_ICON_CHEVRON_RIGHT, AXLE_ICON_UNDO,
            AXLE_ICON_INFO, AXLE_ICON_WARNING, AXLE_ICON_ERROR, AXLE_ICON_PLUG,
            AXLE_ICON_CODICON_PROPERTY, AXLE_ICON_CODICON_WARNING, AXLE_ICON_CODICON_ERROR, AXLE_ICON_CODICON_INFO
        };

        for (const char* icon : requiredIcons) {
            const ImWchar cp = DecodeFirstUtf8(icon);
            CHECK(cp >= 0xE000);
            const ImFontGlyph* glyph = baked->FindGlyphNoFallback(cp);
            CHECK(glyph != nullptr);
            CHECK(glyph->Visible != 0);
        }

        // Verify lucide.ttf's < 0xE000 glyphs never hijack base ASCII / punctuation / Vietnamese text
        const ImWchar asciiAndUnicodeSamples[] = {
            '-', '0', '9', 'a', 's', 'A', 'Z',
            0x2014, // Em dash (used across panels)
            0x2022, // Bullet
            0x1ED9  // Vietnamese 'o' with circumflex + dot below
        };
        for (ImWchar cp : asciiAndUnicodeSamples) {
            const ImFontGlyph* g = baked->FindGlyphNoFallback(cp);
            CHECK(g != nullptr);
            CHECK(g->SourceIdx == 0);
        }

        // Smoke-exercise custom vector draw helpers against a real ImDrawList
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        CHECK(dl != nullptr);
        UIIcons::DrawTransformIcon(dl, ImVec2(10.0f, 10.0f), 14.0f);
        UIIcons::DrawGizmoSpaceIcon(dl, ImVec2(30.0f, 10.0f), 14.0f, true);
        UIIcons::DrawSnapIcon(dl, ImVec2(50.0f, 10.0f), 14.0f, true);
        UIIcons::DrawEyeIcon(dl, ImVec2(70.0f, 10.0f), 14.0f, true);
        UIIcons::DrawAssetTypeVectorIcon(dl, ImVec2(90.0f, 10.0f), 16.0f, ".axlemat");
        UIIcons::DrawLogSeverityIcon(dl, ImVec2(110.0f, 10.0f), 14.0f, 2);

        ImGui::EndFrame();
        return true;
    }

} // namespace

int main() {
    if (!TestObsidianPaletteAndMetrics()) return 1;
    if (!TestFontAtlasAndBundledIcons()) return 2;
    std::cout << "AxleEditorThemeTests passed.\n";
    return 0;
}
