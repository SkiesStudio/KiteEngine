#include <Kite/AssetManager.hpp>
#include <Kite/Components.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/Scene.hpp>
#include <Kite/UICanvasDesignerPanel.hpp>
#include <Kite/UIPalettePanel.hpp>
#include <Kite/RectTransformGizmo.hpp>
#include <Kite/UI/UIParser.hpp>

#include <imgui.h>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#define CHECK(cond, msg)                                                                   \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false;                                                                  \
        }                                                                                  \
    } while (0)

namespace {

    struct HeadlessImGuiScope {
        ImGuiContext* Ctx = nullptr;

        HeadlessImGuiScope() {
            Ctx = ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2(1440.0f, 900.0f);
            io.DeltaTime = 1.0f / 60.0f;
            unsigned char* pixels = nullptr;
            int w = 0, h = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
            io.Fonts->SetTexID((ImTextureID)1);
        }

        ~HeadlessImGuiScope() {
            if (Ctx) {
                ImGui::DestroyContext(Ctx);
                Ctx = nullptr;
            }
        }
    };

    std::filesystem::path MakeTempWorkspace(std::string_view tag) {
        static unsigned counter = 0;
        const auto root = std::filesystem::current_path() / "build" /
                          (std::string(tag) + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                           "_" + std::to_string(++counter));
        std::filesystem::create_directories(root / "assets" / "ui");
        std::filesystem::create_directories(root / "assets" / "fonts");
        std::filesystem::create_directories(root / "assets" / "textures");
        return root;
    }

    bool TestHeadlessImGuiStudioFramePresetsAndAssetPickers() {
        const auto ws = MakeTempWorkspace("designer_ui_pickers");
        Kite::FileSystem::SetAssetDirectory(ws / "assets");
        Kite::AssetManager::Init(ws / "assets");

        // Write dummy font and image assets so picker discovery returns real workspace paths
        {
            std::ofstream f(ws / "assets" / "fonts" / "TestFont.ttf", std::ios::binary);
            f << "TTF_DUMMY";
            std::ofstream t(ws / "assets" / "textures" / "HudIcon.png", std::ios::binary);
            t << "PNG_DUMMY";
        }

        const auto fonts = Kite::UICanvasDesignerPanel::DiscoverAssetFiles(std::vector<std::string_view>{ ".ttf", ".otf" });
        const auto imgs = Kite::UICanvasDesignerPanel::DiscoverAssetFiles(std::vector<std::string_view>{ ".png", ".jpg" });
        CHECK(fonts.size() == 1 && fonts[0] == "fonts/TestFont.ttf", "Font asset picker discovers fonts/*.ttf");
        CHECK(imgs.size() == 1 && imgs[0] == "textures/HudIcon.png", "Image asset picker discovers textures/*.png");

        HeadlessImGuiScope imgui;
        Kite::UICanvasDesignerPanel panel;
        panel.SetOpen(true);

        const std::string sampleSrc = R"(
            Canvas {
                id: "hud"
                referenceResolution: [1920, 1080]
                scaleMode: "ScaleWithScreenSize"
                matchWidthOrHeight: 0.5
                Text {
                    id: "lbl"
                    text: "Score: {Player.Score}"
                    fontSize: 24
                }
                Button {
                    id: "btn"
                    anchoredPosition: [40, 80]
                    sizeDelta: [200, 56]
                    onClick: "HUD.Play"
                }
            }
        )";
        CHECK(panel.SetSourceForTesting(sampleSrc), "Studio compiles sample HUD");
        CHECK(panel.GetDetectedBindingKeys().size() == 1 && panel.GetDetectedBindingKeys()[0] == "Player.Score",
              "Studio auto-detects binding keys");

        for (int preset : { 0, 1, 2, 3, 4, 5 }) {
            for (float dpi : { 1.0f, 1.5f, 2.0f }) {
                panel.SetResolutionPreset(preset);
                panel.SetDPIScalePreset(dpi);
                ImGui::NewFrame();
                panel.OnImGuiRender();
                ImGui::EndFrame();
                ImGui::Render();
                CHECK(panel.GetLastPreviewMapping().IsValid, "Preview mapping valid for every preset and DPI");
            }
        }

        // Verify isolated preview Action Log does not leak to external scene context
        Kite::UIDataContext sceneContext;
        bool externalTriggered = false;
        sceneContext.RegisterAction("HUD.Play", [&]() { externalTriggered = true; });
        panel.TriggerPreviewActionForTesting("HUD.Play");
        CHECK(panel.GetActionLog().size() == 1 && panel.GetActionLog()[0].find("HUD.Play") != std::string::npos,
              "Studio captures preview button action in isolated log");
        CHECK(!externalTriggered, "Studio preview action must stay isolated from live scene context");

        panel.ShutdownPreview();
        Kite::AssetManager::Shutdown();
        std::filesystem::remove_all(ws);
        return true;
    }

    bool TestPaletteAllPrimitivesHierarchyOpsAndGizmoDragCoalescing() {
        HeadlessImGuiScope imgui;
        Kite::UICanvasDesignerPanel panel;
        panel.SetOpen(true);

        const Kite::UINodeUID rootUID = panel.Document().RootUID;
        CHECK(rootUID != Kite::kInvalidNodeUID, "Studio initializes valid root");

        // All 10 primitives supported by UIPalettePanel
        const auto& stock = Kite::UIPalettePanel::GetStockWidgets();
        CHECK(stock.size() == 10, "All 10 UI primitives listed in UIPalettePanel");

        Kite::UINodeUID containerUID = Kite::kInvalidNodeUID;
        for (const auto& desc : stock) {
            if (desc.Type == Kite::UIWidgetType::Canvas) continue;
            const Kite::UINodeUID spawned = Kite::UIPalettePanel::SpawnWidgetInSession(
                panel.GetSession(), desc.Type, rootUID, { 240.0f, 160.0f }, { 0.0f, 0.0f, 1920.0f, 1080.0f });
            CHECK(spawned != Kite::kInvalidNodeUID, "Spawn stock widget in Studio session: " + desc.Name);
            if (desc.Type == Kite::UIWidgetType::Column) containerUID = spawned;
        }
        CHECK(containerUID != Kite::kInvalidNodeUID, "Column primitive spawned");

        const Kite::UINodeUID textUID = panel.CreateNode(Kite::UINodeType::Text, containerUID, "status_lbl");
        CHECK(textUID != Kite::kInvalidNodeUID && panel.PrimarySelectedUID() == textUID,
              "CreateNode updates selection in Studio");

        // Duplicate + Reparent + Reorder + Delete
        const auto dups = panel.DuplicateSelectedNodes();
        CHECK(dups.size() == 1 && dups[0] != textUID, "DuplicateSelectedNodes creates distinct UID");
        CHECK(panel.ReorderNode(dups[0], 0), "ReorderNode moves duplicated child to index 0");
        CHECK(panel.ReparentNode(dups[0], rootUID), "ReparentNode moves node onto root");
        CHECK(!panel.ReparentNode(rootUID, dups[0]), "ReparentNode rejects cycle/root reparent");
        panel.SelectNode(dups[0]);
        CHECK(panel.DeleteSelectedNodes(), "DeleteSelectedNodes removes selected child");

        // Coalesced headless gizmo drag via ImGui frame sequence
        const Kite::UINodeUID dragPanelUID = panel.CreateNode(Kite::UINodeType::Panel, rootUID, "drag_box");
        CHECK(dragPanelUID != Kite::kInvalidNodeUID, "Create drag target panel");
        {
            Kite::RectTransform rt = panel.GetSession().FindNode(dragPanelUID)->Transform;
            rt.AnchorMin = { 0.0f, 0.0f };
            rt.AnchorMax = { 0.0f, 0.0f };
            rt.Pivot = { 0.0f, 0.0f };
            rt.AnchoredPosition = { 100.0f, 100.0f };
            rt.SizeDelta = { 300.0f, 180.0f };
            CHECK(panel.GetSession().SetNodeTransform(dragPanelUID, rt), "Position drag_box cleanly");
        }
        const size_t undoBeforeDrag = panel.GetSession().History().UndoCount();
        const Kite::UICanvasMapping mapping = Kite::UICanvasMapping::Build({
            .ReferenceResolution = { 1920.0f, 1080.0f },
            .ScaleMode = Kite::UICanvasScaleMode::ScaleWithScreenSize,
            .ViewportOrigin = { 0.0f, 0.0f },
            .ViewportSize = { 1920.0f, 1080.0f },
            .DPIScale = 1.0f
        });
        panel.GetPreviewInstance()->SetDefinition(panel.DocumentPtr());
        panel.GetPreviewInstance()->UpdateLayout(mapping, true);
        const auto startPos = mapping.LogicalToViewport({ 250.0f, 190.0f });
        const Kite::UIRect parentRect{ 0.0f, 0.0f, 1920.0f, 1080.0f };

        ImGuiIO& io = ImGui::GetIO();
        // Frame 1: hover + mouse down at center of drag_box
        io.MousePos = ImVec2(startPos.x, startPos.y);
        io.MouseDown[0] = true;
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(1400.0f, 900.0f));
        ImGui::Begin("GizmoHost");
        panel.GetGizmo().DrawGizmoForSession(mapping, parentRect, dragPanelUID, panel.GetSession(), true);
        ImGui::End();
        ImGui::EndFrame();
        ImGui::Render();
        CHECK(panel.GetGizmo().IsUsing(), "Headless mouse press engages gizmo Body handle");

        // Frames 2..4: continuous drag +60, +40 logical px
        for (int step = 1; step <= 3; ++step) {
            io.MousePos = ImVec2(startPos.x + static_cast<float>(step * 20),
                                 startPos.y + static_cast<float>(step * 15));
            ImGui::NewFrame();
            ImGui::Begin("GizmoHost");
            panel.GetGizmo().DrawGizmoForSession(mapping, parentRect, dragPanelUID, panel.GetSession(), true);
            ImGui::End();
            ImGui::EndFrame();
            ImGui::Render();
        }
        // Frame 5: release -> commits exactly ONE undo step
        io.MouseDown[0] = false;
        ImGui::NewFrame();
        ImGui::Begin("GizmoHost");
        panel.GetGizmo().DrawGizmoForSession(mapping, parentRect, dragPanelUID, panel.GetSession(), true);
        ImGui::End();
        ImGui::EndFrame();
        ImGui::Render();

        CHECK(!panel.GetGizmo().IsUsing(), "Mouse release ends gizmo drag");
        CHECK(panel.GetSession().History().UndoCount() == undoBeforeDrag + 1,
              "Multi-frame gizmo drag coalesces into single undo transaction");
        CHECK(panel.GetSession().FindNode(dragPanelUID)->Transform.AnchoredPosition == glm::vec2(160.0f, 145.0f),
              "Gizmo drag moved drag_box to expected canvas coordinates");

        CHECK(panel.Undo(), "Single Undo reverts entire coalesced gizmo drag");
        CHECK(panel.GetSession().FindNode(dragPanelUID)->Transform.AnchoredPosition == glm::vec2(100.0f, 100.0f),
              "Undo restores pre-drag position");
        CHECK(panel.Redo(), "Single Redo re-applies entire coalesced gizmo drag");
        CHECK(panel.GetSession().FindNode(dragPanelUID)->Transform.AnchoredPosition == glm::vec2(160.0f, 145.0f),
              "Redo restores post-drag position");

        panel.ShutdownPreview();
        return true;
    }

    bool TestLargeDynamicSourceSaveToSceneSyncAndFailureHandling() {
        const auto ws = MakeTempWorkspace("designer_sync_and_64k");
        Kite::FileSystem::SetAssetDirectory(ws / "assets");
        Kite::AssetManager::Init(ws / "assets");

        const auto canvasPath = ws / "assets" / "ui" / "BigHud.kiteasset";
        Kite::UICanvasDesignerPanel panel;

        // Wire Save-to-Scene callback to verify Scene UICanvasComponent stays synced
        auto scene = std::make_shared<Kite::Scene>();
        Kite::Entity hudEnt = scene->CreateEntity("HUD");
        auto& comp = hudEnt.AddComponent<Kite::UICanvasComponent>("ui/BigHud.kiteasset");

        int saveSyncCount = 0;
        panel.SetOnSavedCallback([&](const std::filesystem::path& savedPath,
                                     const std::shared_ptr<const Kite::UIDocumentDef>& def) {
            ++saveSyncCount;
            comp.Definition = def;
            comp.Instance = std::make_shared<Kite::UIInstance>(def);
            if (def->FileIdentityUUID != 0) comp.AssetHandle = Kite::UUID(def->FileIdentityUUID);
            (void)savedPath;
        });

        // Build >80 KB Canvas source (> 64KB former fixed buffer limit)
        std::string bigSrc = "Canvas {\n  id: \"big_root\"\n  referenceResolution: [1920, 1080]\n";
        for (int i = 0; i < 850; ++i) {
            bigSrc += "  Panel {\n"
                      "    id: \"tile_" + std::to_string(i) + "\"\n"
                      "    anchoredPosition: [10, 20]\n"
                      "    sizeDelta: [120, 40]\n"
                      "  }\n";
        }
        bigSrc += "}\n";
        CHECK(bigSrc.size() > 65536, "Test fixture exceeds legacy 64KB buffer cap");
        CHECK(panel.SetSourceForTesting(bigSrc), "Studio compiles dynamic >64KB source without truncation");
        CHECK(panel.Document().Nodes.size() == 851, "All 851 nodes preserved without truncation");

        CHECK(panel.SaveDocument(canvasPath), "Save large dynamic document succeeds");
        CHECK(!panel.IsDirty() && saveSyncCount == 1, "Save clears dirty and invokes Save-to-Scene sync");
        CHECK(comp.Instance && comp.Instance->GetNodeCount() == 851 && uint64_t(comp.AssetHandle) != 0,
              "Scene UICanvasComponent synced cleanly with saved AF-01 UUID and 851 nodes");

        // Invalid candidate retains last-valid preview and refuses Save
        const std::string savedBytes = Kite::FileSystem::ReadTextFile(canvasPath);
        CHECK(!panel.SetSourceForTesting("Canvas {\n  UnknownInvalidNode {}\n}"),
              "Broken source rejected");
        CHECK(!panel.GetDiagnostics().empty() && panel.GetDiagnostics()[0].Line == 2,
              "Diagnostics expose offending Line");
        CHECK(panel.GetPreviewInstance() && panel.GetPreviewInstance()->GetNodeCount() == 851,
              "Last-valid preview retained across source syntax errors");
        CHECK(!panel.SaveDocument(), "Save refused while source has validation errors");
        CHECK(Kite::FileSystem::ReadTextFile(canvasPath) == savedBytes,
              "Committed file untouched after refused save");

        // Discard restores clean state cleanly
        panel.DiscardChanges();
        CHECK(!panel.IsDirty() && panel.GetDiagnostics().empty(),
              "DiscardChanges clears broken candidate edits and diagnostics");

        // Failed Save due to external file lock preserves dirty & prior bytes
        CHECK(panel.CreateNode(Kite::UINodeType::Text, panel.Document().RootUID, "dirty_txt") != Kite::kInvalidNodeUID,
              "Create dirty edit");
        CHECK(panel.IsDirty(), "Dirty after CreateNode");
#ifdef _WIN32
        HANDLE lock = CreateFileW(canvasPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(lock != INVALID_HANDLE_VALUE, "Open file lock on Canvas asset");
        const bool lockedSaveOk = panel.SaveDocument();
        CloseHandle(lock);
        CHECK(!lockedSaveOk && panel.IsDirty(), "Failed Save keeps Studio dirty");
        CHECK(Kite::FileSystem::ReadTextFile(canvasPath) == savedBytes,
              "Failed Save preserves prior committed bytes");
#endif

        CHECK(panel.SaveDocument(), "Unlocking allows Save to succeed");
        CHECK(saveSyncCount == 2 && comp.Instance->FindNodeByID("dirty_txt") != nullptr,
              "Second Save-to-Scene sync updates live Scene instance");

        panel.ShutdownPreview();
        Kite::AssetManager::Shutdown();
        std::filesystem::remove_all(ws);
        return true;
    }

    bool TestMultiTabCanvasWorkspaceViewIsolation() {
        const auto ws = MakeTempWorkspace("designer_multi_tab_ws");
        Kite::FileSystem::SetAssetDirectory(ws / "assets");
        Kite::AssetManager::Init(ws / "assets");

        const auto pathA = ws / "assets" / "ui" / "HudTabA.kiteasset";
        const auto pathB = ws / "assets" / "ui" / "HudTabB.kiteasset";
        CHECK(Kite::FileSystem::WriteIdentifiedTextFile(pathA,
            "Canvas {\n  id: \"root_a\"\n  Panel { id: \"pan_a\" sizeDelta: [200, 100] }\n}\n"),
            "Write HudTabA.kiteasset");
        CHECK(Kite::FileSystem::WriteIdentifiedTextFile(pathB,
            "Canvas {\n  id: \"root_b\"\n  Text { id: \"lbl_b\" text: \"TabB\" fontSize: 20 }\n}\n"),
            "Write HudTabB.kiteasset");

        HeadlessImGuiScope imgui;
        Kite::UICanvasDesignerPanel tabA;
        Kite::UICanvasDesignerPanel tabB;
        tabA.OpenDocument(pathA);
        tabB.OpenDocument(pathB);

        CHECK(tabA.GetCurrentPath() == pathA && tabB.GetCurrentPath() == pathB,
              "Two Canvas Studio tabs hold distinct paths");
        CHECK(!tabA.IsDirty() && !tabB.IsDirty(), "Clean after open");

        // Mutate only tabB and adjust independent presets
        CHECK(tabB.CreateNode(Kite::UINodeType::Button, tabB.Document().RootUID, "btn_b") != Kite::kInvalidNodeUID,
              "Edit only tabB");
        CHECK(!tabA.IsDirty() && tabB.IsDirty(), "Dirty state isolated per Canvas Studio tab");
        tabA.SetResolutionPreset(0);
        tabB.SetResolutionPreset(3);

        for (int frame = 0; frame < 3; ++frame) {
            ImGui::NewFrame();
            tabA.RenderWorkspaceView(ImVec2(0.0f, 30.0f), ImVec2(1400.0f, 800.0f), "1");
            ImGui::EndFrame();
            ImGui::Render();
            CHECK(tabA.GetLastPreviewMapping().IsValid, "TabA workspace view renders cleanly");
        }
        for (int frame = 0; frame < 3; ++frame) {
            ImGui::NewFrame();
            tabB.RenderWorkspaceView(ImVec2(0.0f, 30.0f), ImVec2(1400.0f, 800.0f), "2");
            ImGui::EndFrame();
            ImGui::Render();
            CHECK(tabB.GetLastPreviewMapping().IsValid, "TabB workspace view renders cleanly");
        }
        CHECK(tabA.GetResolutionPreset() == 0 && tabB.GetResolutionPreset() == 3,
              "Resolution presets stay independent across Canvas Studio tabs");

        tabA.ShutdownPreview();
        tabB.ShutdownPreview();
        Kite::AssetManager::Shutdown();
        std::filesystem::remove_all(ws);
        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();

    bool ok = true;
    ok = ok && TestHeadlessImGuiStudioFramePresetsAndAssetPickers();
    ok = ok && TestPaletteAllPrimitivesHierarchyOpsAndGizmoDragCoalescing();
    ok = ok && TestLargeDynamicSourceSaveToSceneSyncAndFailureHandling();
    ok = ok && TestMultiTabCanvasWorkspaceViewIsolation();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    std::cout << "KiteCanvasDesignerUnitTests: " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
