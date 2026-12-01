#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/UIVectorIcons.hpp>

#include <imgui.h>
#include <imgui_internal.h>

#include <cmath>
#include <iostream>
#include <string>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL " << __LINE__ << ": " #expr "\n"; return false; } } while (0)

namespace {

    using namespace Kite;

    struct HeadlessFrameContext {
        ImGuiContext* Prev = nullptr;
        ImGuiContext* Ctx = nullptr;
        HeadlessFrameContext() {
            Prev = ImGui::GetCurrentContext();
            Ctx = ImGui::CreateContext();
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.DisplaySize = ImVec2(1280.0f, 720.0f);
            io.DeltaTime = 1.0f / 60.0f;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            ImGuiLayer::LoadEditorFonts(io, 1.0f);
            EditorTheme::ApplyObsidianTheme(ImGui::GetStyle(), 1.0f);
        }
        ~HeadlessFrameContext() {
            ImGui::DestroyContext(Ctx);
            ImGui::SetCurrentContext(Prev);
        }
    };

    bool TestWidgetLayoutAndInteractions() {
        HeadlessFrameContext guard;

        std::string query = "Player";
        ImGuiTextFilter filter("Light");
        float vec3[3] = { 1.0f, 2.0f, 3.0f };
        float vec2[2] = { 0.5f, 0.75f };
        float sliderVal = 64.0f;
        bool scaleLocked = true;
        bool componentEnabled = true;

        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(20, 20));
        ImGui::SetNextWindowSize(ImVec2(480, 620));
        if (ImGui::Begin("WidgetsSmokeWindow")) {
            EditorWidgets::SearchInput("##SearchText", query, "Search items...");
            EditorWidgets::SearchFilterInput("##FilterBox", filter, "Filter elements...");

            bool ctxClicked = false;
            if (EditorWidgets::BeginComponentCard("TransformCard", "Transform", true,
                    [](ImDrawList* dl, ImVec2 pos, float sz) { UIIcons::DrawTransformIcon(dl, pos, sz); },
                    &ctxClicked, &componentEnabled)) {
                if (EditorWidgets::BeginPropertyGrid("TransformGrid")) {
                    bool resetPos = false;
                    EditorWidgets::PropertyRow("Position", "World translation", true, &resetPos);
                    EditorWidgets::DrawVec3Control("Pos", vec3, 0.0f, 0.05f, false, nullptr, nullptr);

                    bool resetScale = false;
                    EditorWidgets::PropertyRow("Scale", "Object scale");
                    EditorWidgets::DrawVec3Control("Scl", vec3, 1.0f, 0.05f, true, &scaleLocked, &resetScale);

                    EditorWidgets::PropertyRow("UV Scale");
                    EditorWidgets::DrawVec2Control("UV", vec2, 1.0f, 0.02f, nullptr);

                    EditorWidgets::PropertyRow("Thumbnail Size");
                    EditorWidgets::CleanSliderFloat("##ThumbSlider", &sliderVal, 32.0f, 128.0f, "%.0f px");

                    EditorWidgets::EndPropertyGrid();
                }
                EditorWidgets::EndComponentCard();
            }

            // Floating HUD pill smoke test
            ImDrawListSplitter splitter;
            EditorWidgets::BeginFloatingHudPill(splitter);
            EditorWidgets::HudIconButton("Move", nullptr, true, "Move Tool", UIIcons::DrawToolMoveIcon);
            ImGui::SameLine(0.0f, 2.0f);
            EditorWidgets::ToolbarSeparator();
            ImGui::SameLine(0.0f, 2.0f);
            EditorWidgets::CategoryBadge("Shader", EditorTheme::CatShader);
            EditorWidgets::EndFloatingHudPill(splitter);

            EditorWidgets::AccentButton("Compile", EditorTheme::CompileCyan);
        }
        ImGui::End();
        ImGui::Render();

        ImDrawData* dd = ImGui::GetDrawData();
        CHECK(dd != nullptr && dd->Valid);
        CHECK(dd->CmdListsCount > 0);
        return true;
    }

} // namespace

int main() {
    if (!TestWidgetLayoutAndInteractions()) return 1;
    std::cout << "KiteEditorWidgetsTests passed.\n";
    return 0;
}
