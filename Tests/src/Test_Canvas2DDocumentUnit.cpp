#include <Axle/AssetDSL.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/BlockText.hpp>
#include <Axle/Components.hpp>
#include <Axle/UIComponents.hpp>
#include <Axle/Entity.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/Package.hpp>
#include <Axle/Path.hpp>
#include <Axle/PhysicsEngine.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/UI/UICanvasSession.hpp>
#include <Axle/UI/UIDocumentDef.hpp>
#include <Axle/UI/UIInstance.hpp>
#include <Axle/UI/UIParser.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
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

    bool TestStrictBlockTextParsingAndValidation() {
        using namespace Axle;

        // 1. Valid Canvas containing all M18 schema node kinds + escaped strings + comments
        const std::string validSource = R"(
            // Header comment
            Canvas {
                id: "hud_root"
                referenceResolution: [1920, 1080]
                scaleMode: "ScaleWithScreenSize"
                matchWidthOrHeight: 0.75

                ScrollView {
                    id: "feed_scroll"
                    anchorMin: [0.0, 0.0]
                    anchorMax: [0.0, 0.0]
                    pivot: [0.0, 0.0]
                    anchoredPosition: [20, 20]
                    sizeDelta: [420, 240]
                    horizontalScroll: true
                    verticalScroll: true
                    showScrollbar: false
                    scrollSensitivity: 32
                    clipChildren: true

                    Column {
                        id: "rows_col"
                        spacing: 8
                        padding: [10, 12, 10, 12]
                        minSize: [100, 40]
                        maxSize: [500, 600]

                        Text {
                            id: "title_lbl"
                            text: "Quote: \"Hello\"\nNext line"
                            font: "fonts/Custom.ttf"
                            fontSize: 22
                            autoSize: false
                            textAlign: "Center"
                            color: "#AABBCCDD"
                            zIndex: 4
                            enabled: false
                            raycastTarget: true
                        }
                        Image {
                            id: "logo_img"
                            texture: "textures/Badge.png"
                            tintColor: "#FFFFFFFF"
                            optional: true
                        }
                        Image {
                            id: "minimap_rt"
                            texture: "rt://minimap"
                        }
                        Button {
                            id: "play_btn"
                            normalColor: "#11223344"
                            hoverColor: "#22334455"
                            pressedColor: "#33445566"
                            disabledColor: "#44556677"
                            cornerRadius: 6
                            borderWidth: 2
                            borderColor: "#8899AABB"
                            onClick: "Game.Start"
                            navDown: "quit_btn"
                        }
                        ProgressBar {
                            id: "hp_bar"
                            value: "{Player.HP ?? 0.5}"
                            fillColor: "#11AA55FF"
                            backgroundColor: "#222222FF"
                            cornerRadius: 5
                        }
                        RadialGauge {
                            id: "rpm_gauge"
                            value: 0.42
                            startAngle: -180
                            endAngle: 90
                            thickness: 14
                            showTicks: true
                            tickCount: 10
                            thresholdValue: 0.85
                            thresholdColor: "#FF0000FF"
                        }
                    }
                }
            }
        )";

        UIDocumentDef def;
        UIValidationDiagnostic diag;
        CHECK(UIParser::ParseDefinition(validSource, def, &diag), "Valid BlockText canvas failed: " + diag.Format());
        CHECK(def.Nodes.size() == 9, "Expected 9 parsed UI nodes including ScrollView");

        // 2. Enumerate typed dependencies (M21 bridge)
        const auto deps = def.EnumerateDependencies();
        CHECK(deps.size() == 3, "Expected 3 dependencies (font + image + rt target)");
        CHECK(deps[0].Kind == UIDependencyKind::Font && deps[0].AssetRef == "fonts/Custom.ttf" && deps[0].Required, "Font dep required");
        CHECK(deps[1].Kind == UIDependencyKind::Image && deps[1].AssetRef == "textures/Badge.png" && !deps[1].Required, "Optional image dep");
        CHECK(deps[2].Kind == UIDependencyKind::RuntimeTarget && deps[2].AssetRef == "rt://minimap" && !deps[2].Required, "rt:// tagged non-packaged");

        // 3. Lossless round-trip serialization + re-parse
        const std::string serialized = UIParser::SerializeDefinition(def);
        UIDocumentDef roundtrip;
        CHECK(UIParser::ParseDefinition(serialized, roundtrip, &diag), "Round-trip parse failed: " + diag.Format());
        if (roundtrip != def) {
            std::cerr << "Roundtrip mismatch! Nodes: " << roundtrip.Nodes.size() << " vs " << def.Nodes.size()
                      << ", Bindings: " << roundtrip.Bindings.size() << " vs " << def.Bindings.size() << "\n";
            for (size_t i = 0; i < std::min(roundtrip.Nodes.size(), def.Nodes.size()); ++i) {
                if (!(roundtrip.Nodes[i] == def.Nodes[i])) {
                    std::cerr << "  Node mismatch at [" << i << "] ID=" << def.Nodes[i].ID << "\n";
                }
            }
            for (size_t i = 0; i < std::min(roundtrip.Bindings.size(), def.Bindings.size()); ++i) {
                if (!(roundtrip.Bindings[i] == def.Bindings[i])) {
                    std::cerr << "  Binding mismatch at [" << i << "] key=" << def.Bindings[i].SourceKey << "\n";
                }
            }
        }
        CHECK(roundtrip == def, "UIDocumentDef must round-trip losslessly (including normalColor, autoSize=false, zIndex, clipChildren, enabled, escapes, binding defaults)");

        // 4. Reject unknown node type (zero fallback to Rectangle) with line/col diagnostics
        UIValidationDiagnostic errDiag;
        CHECK(!UIParser::ParseDefinition("Canvas {\n    UnknownWidget {\n    }\n}", def, &errDiag), "Unknown node kind must be rejected");
        CHECK(errDiag.Line == 2 && errDiag.Column > 0, "Unknown node error must include Line/Column");

        // 5. Reject non-finite values, invalid color, duplicate id, duplicate uid, depth > 64
        CHECK(!UIParser::ParseDefinition("Canvas {\n  referenceResolution: [NaN, 1080]\n}", def, &errDiag), "NaN float rejected");
        CHECK(!UIParser::ParseDefinition("Canvas {\n  Text { fontSize: 0 text: \"x\" }\n}", def, &errDiag), "Zero fontSize rejected");
        CHECK(!UIParser::ParseDefinition("Canvas {\n  Panel { color: \"not_hex\" }\n}", def, &errDiag), "Invalid hex color rejected");
        CHECK(!UIParser::ParseDefinition("Canvas {\n  Text { id: \"dup\" text: \"a\" }\n  Text { id: \"dup\" text: \"b\" }\n}", def, &errDiag), "Duplicate symbolic ID rejected");
        CHECK(!UIParser::ParseDefinition("Canvas {\n  uid: 5\n  Text { uid: 5 text: \"a\" }\n}", def, &errDiag), "Duplicate UID rejected");
        CHECK(!UIParser::ParseDefinition("Canvas {\n  Panel { position: [10, 10] size: [100, 40] }\n}", def, &errDiag), "Legacy position/size layout fields rejected");
        CHECK(!UIParser::ParseDefinition("Canvas {\n  Panel { useRectTransform: true }\n}", def, &errDiag), "Removed useRectTransform flag rejected");

        std::string deepSrc = "Canvas { id: \"r\"\n";
        for (int i = 0; i <= 65; ++i) deepSrc += "Panel {\n";
        for (int i = 0; i <= 65; ++i) deepSrc += "}\n";
        deepSrc += "}\n";
        CHECK(!UIParser::ParseDefinition(deepSrc, def, &errDiag), "Depth > 64 must be rejected");

        return true;
    }

    bool TestCanvasSessionTransactionsUndoAndSaveFailure() {
        using namespace Axle;

        const auto ws = MakeTempWorkspace("ui_session_test");
        FileSystem::SetAssetDirectory(ws / "assets");
        AssetManager::Init(ws / "assets");

        UICanvasSession session;
        session.NewDocument("HUD", { 1920.0f, 1080.0f });
        const UINodeUID rootUID = session.Document().RootUID;
        CHECK(rootUID != kInvalidNodeUID && !session.IsDirty(), "New document starts clean with root UID");

        // Typed CRUD + transaction drag coalescing
        UIValidationDiagnostic diag;
        const UINodeUID panelUID = session.CreateNode(UINodeType::Panel, rootUID, std::nullopt, "panel_a", &diag);
        CHECK(panelUID != kInvalidNodeUID && session.IsDirty() && session.CanUndo(), "CreateNode marks dirty and records undo");

        session.BeginTransaction("Drag Panel");
        for (int step = 1; step <= 5; ++step) {
            RectTransform rt = session.FindNode(panelUID)->Transform;
            rt.AnchoredPosition = { static_cast<float>(step * 10), static_cast<float>(step * 5) };
            CHECK(session.SetNodeTransform(panelUID, rt, &diag), "Transform during drag");
        }
        CHECK(session.CommitTransaction("Move panel_a"), "Commit drag transaction collapses into 1 undo step");
        CHECK(session.History().UndoCount() == 2, "Expected 2 undo entries (Create + Coalesced Drag)");
        CHECK(session.FindNode(panelUID)->Transform.AnchoredPosition == glm::vec2(50.0f, 25.0f), "Final drag position committed");

        CHECK(session.Undo(), "Undo coalesced drag");
        CHECK(session.FindNode(panelUID)->Transform.AnchoredPosition == glm::vec2(0.0f, 0.0f), "Undo reverted all 5 drag steps atomically");
        CHECK(session.Redo(), "Redo coalesced drag");
        CHECK(session.FindNode(panelUID)->Transform.AnchoredPosition == glm::vec2(50.0f, 25.0f), "Redo restored final drag position");

        // Branching discards redo tail
        CHECK(session.Undo(), "Undo again before branch");
        const UINodeUID childBtn = session.CreateNode(UINodeType::Button, panelUID, std::nullopt, "btn_ok", &diag);
        CHECK(childBtn != kInvalidNodeUID && !session.CanRedo(), "Branch edit clears redo tail");

        // Duplicate + Reorder + Reparent + Cycle guard
        const auto dupUIDs = session.DuplicateNodes(std::vector<UINodeUID>{ panelUID }, &diag);
        CHECK(dupUIDs.size() == 1 && dupUIDs[0] != panelUID, "Duplicate clones subtree with distinct UID");
        CHECK(!session.ReparentNode(panelUID, childBtn, std::nullopt, &diag), "Cycle reparent must be rejected atomically");
        CHECK(session.ReparentNode(childBtn, dupUIDs[0], std::nullopt, &diag), "Reparent child onto duplicated panel");
        CHECK(session.ReorderNode(dupUIDs[0], 0, &diag), "Reorder duplicated panel to index 0");

        // Invalid candidate source preserves last valid working definition
        const uint64_t revBeforeBadSource = session.WorkingRevision();
        std::vector<UIValidationDiagnostic> sourceDiags;
        CHECK(!session.ApplySourceCandidate("Canvas {\n  UnknownTag {}\n}", &sourceDiags), "Bad source rejected");
        CHECK(!sourceDiags.empty() && sourceDiags[0].Line == 2, "Source error line surfaced");
        CHECK(session.WorkingRevision() == revBeforeBadSource && session.FindNode(childBtn) != nullptr,
              "Invalid candidate source preserved prior working document");

        // Save + AF-01 UUID stability + SaveAs new UUID + Failed Save preservation
        const auto primaryPath = ws / "assets" / "ui" / "Main.axleasset";
        CHECK(session.SaveAs(primaryPath, &diag), "SaveAs succeeds: " + diag.Format());
        CHECK(!session.IsDirty(), "Successful SaveAs clears dirty");
        const uint64_t id1 = session.Document().FileIdentityUUID;
        CHECK(id1 != 0, "AF-01 UUID allocated on SaveAs");

        const auto secondaryPath = ws / "assets" / "ui" / "Copy.axleasset";
        CHECK(session.SaveAs(secondaryPath, &diag), "Second SaveAs");
        const uint64_t id2 = session.Document().FileIdentityUUID;
        CHECK(id2 != 0 && id2 != id1, "SaveAs allocates distinct AF-01 UUID");

        // Modify + Lock target file on Windows -> failed Save keeps dirty and prior file bytes intact
        const std::string committedBytes = FileSystem::ReadTextFile(secondaryPath);
        CHECK(session.CreateNode(UINodeType::Text, rootUID, std::nullopt, "unsaved_txt", &diag) != kInvalidNodeUID, "Modify after SaveAs");
        CHECK(session.IsDirty(), "Dirty after modification");
#ifdef _WIN32
        HANDLE lock = CreateFileW(secondaryPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(lock != INVALID_HANDLE_VALUE, "Open read lock on secondary file");
        const bool savedLocked = session.Save(&diag);
        CloseHandle(lock);
        CHECK(!savedLocked && session.IsDirty(), "Failed save must keep session dirty");
        CHECK(FileSystem::ReadTextFile(secondaryPath) == committedBytes, "Failed save must preserve prior committed file bytes");
#endif

        AssetManager::Shutdown();
        std::filesystem::remove_all(ws);
        return true;
    }

    bool TestEditPlayIsolationAndAssetHandleRelocation() {
        using namespace Axle;

        const auto ws = MakeTempWorkspace("ui_scene_isolation");
        FileSystem::SetAssetDirectory(ws / "assets");
        AssetManager::Init(ws / "assets");

        const auto origPath = ws / "assets" / "ui" / "HUD_Orig.axleasset";
        UIDocumentDef def;
        CHECK(UIParser::ParseDefinition(R"(
            Canvas {
                id: "hud"
                referenceResolution: [1920, 1080]
                Text {
                    id: "score_lbl"
                    text: "{Player.Score}"
                    fontSize: 28
                }
                Button {
                    id: "start_btn"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [20, 20]
                    sizeDelta: [160, 48]
                    onClick: "UI.Start"
                }
            }
        )", def), "Parse HUD def");
        CHECK(UIParser::SaveDefinition(origPath, def), "Save HUD definition");
        AssetManager::Sync();
        const Axle::UUID hudUUID = AssetManager::GetAssetUUID(origPath);
        CHECK(uint64_t(hudUUID) != 0, "AssetManager tracks saved Canvas AF-01 UUID");

        // 1. Edit vs Play isolation through Scene::Copy (RuntimeComponentCodec)
        auto editScene = std::make_shared<Scene>();
        Entity editCanvasEnt = editScene->CreateEntity("HUD");
        auto& editComp = editCanvasEnt.AddComponent<UICanvasComponent>("ui/HUD_Orig.axleasset");
        editComp.AssetHandle = hudUUID;
        editComp.Definition = std::make_shared<const UIDocumentDef>(def);
        editComp.Instance = std::make_shared<UIInstance>(editComp.Definition);
        editComp.Document = UIDocument::FromDefinition(editComp.Definition);
        editComp.Document->SetFilePath(PathToUtf8(origPath));
        editComp.Document->SetDirty(false);

        auto playScene = Scene::Copy(editScene);
        CHECK(playScene != nullptr, "Scene::Copy succeeds");
        Entity playCanvasEnt = playScene->GetEntityByUUID(editCanvasEnt.GetUUID());
        CHECK(playCanvasEnt && playCanvasEnt.HasComponent<UICanvasComponent>(), "Copied Play entity has UICanvasComponent");

        auto& playComp = playCanvasEnt.GetComponent<UICanvasComponent>();
        CHECK(playComp.AssetHandle == hudUUID, "Play component preserves AssetHandle");
        CHECK(playComp.Instance && playComp.Instance != editComp.Instance, "Play gets distinct isolated UIInstance");
        CHECK(playComp.Document && playComp.Document != editComp.Document, "Play gets isolated transitional UIDocument");
        CHECK(playComp.Definition == editComp.Definition, "Edit and Play share immutable UIDocumentDef safely");

        UIDataContext playCtx;
        playCtx.SetInt("Player.Score", 999);
        playComp.Instance->UpdateLayout({ 1920.0f, 1080.0f });
        playComp.Instance->EvaluateBindings(playCtx);
        CHECK(playComp.Instance->ProcessInput({ 60.0f, 40.0f }, true, true, playCtx), "Play button input handled");
        CHECK(playComp.Instance->FindNodeByID("score_lbl")->Text == "999", "Play instance text updated");
        CHECK(playComp.Instance->FindNodeByID("start_btn")->IsPressed, "Play button pressed");
        CHECK(editComp.Instance->FindNodeByID("score_lbl")->Text.empty(), "Edit instance text untouched by Play");
        CHECK(!editComp.Instance->FindNodeByID("start_btn")->IsPressed, "Edit button state untouched by Play");

        playComp.Document->EvaluateBindings(playCtx);
        CHECK(dynamic_cast<UITextNode*>(playComp.Document->FindNodeByID("score_lbl"))->Text == "999", "Play UIDocument updated");
        CHECK(dynamic_cast<UITextNode*>(editComp.Document->FindNodeByID("score_lbl"))->Text.empty(),
              "Edit UIDocument untouched by Play mutation");

        // 2. Scene serialization + Move/Rename survival via AF-01 AssetHandle
        const auto scenePath = ws / "assets" / "TestMove.axlescene";
        SceneSerializer serializer(editScene.get());
        CHECK(serializer.Serialize(scenePath), "Serialize scene with AssetHandle");

        const auto movedPath = ws / "assets" / "ui" / "nested" / "HUD_Moved.axleasset";
        CHECK(AssetManager::RelocateAsset(origPath, movedPath), "Relocate canvas preserving AF-01 UUID");
        CHECK(AssetManager::GetAssetUUID(movedPath) == hudUUID, "Moved canvas retained UUID");

        auto loadedScene = std::make_shared<Scene>();
        SceneSerializer loader(loadedScene.get());
        CHECK(loader.Deserialize(scenePath), "Deserialize scene after Canvas move");
        Entity loadedEnt = loadedScene->GetEntityByUUID(editCanvasEnt.GetUUID());
        CHECK(loadedEnt && loadedEnt.HasComponent<UICanvasComponent>(), "Loaded scene entity has UICanvasComponent");
        const auto& loadedComp = loadedEnt.GetComponent<UICanvasComponent>();
        CHECK(loadedComp.AssetHandle == hudUUID && loadedComp.Instance != nullptr, "Loaded canvas hydrated via moved AF-01 UUID");
        CHECK(loadedComp.AssetPath.find("HUD_Moved.axleasset") != std::string::npos, "Loaded canvas updated relative AssetPath after relocation");

        // 3. VFS .axlepak SceneSerializer resolution (zero loose disk files)
        const std::filesystem::path pakFile = ws / "TestCanvas.axlepak";
        const auto pakScenePath = ws / "assets" / "TestPak.axlescene";
        CHECK(SceneSerializer(loadedScene.get()).Serialize(pakScenePath), "Serialize updated scene for pak");
        {
            PackageWriter writer;
            CHECK(writer.Begin(pakFile), "Begin .axlepak");
            const std::string pakScene = FileSystem::ReadTextFile(pakScenePath);
            const std::string pakCanvas = FileSystem::ReadTextFile(movedPath);
            CHECK(writer.AddData("TestPak.axlescene", pakScene.data(), pakScene.size()), "Add scene to pak");
            CHECK(writer.AddData("ui/nested/HUD_Moved.axleasset", pakCanvas.data(), pakCanvas.size()), "Add canvas to pak");
            CHECK(writer.Finish(), "Finish .axlepak");
        }
        AssetManager::Shutdown();
        std::filesystem::remove_all(ws / "assets");
        FileSystem::SetAssetDirectory(ws / "nonexistent_loose_assets");
        CHECK(FileSystem::MountPackage(pakFile), "Mount VFS package");
        AssetManager::Init(ws / "nonexistent_loose_assets");
        auto vfsScene = std::make_shared<Scene>();
        SceneSerializer vfsLoader(vfsScene.get());
        CHECK(vfsLoader.Deserialize("TestPak.axlescene"), "SceneSerializer deserializes scene + canvas directly from .axlepak VFS");
        Entity vfsEnt = vfsScene->GetEntityByUUID(editCanvasEnt.GetUUID());
        CHECK(vfsEnt && vfsEnt.GetComponent<UICanvasComponent>().Instance != nullptr &&
              vfsEnt.GetComponent<UICanvasComponent>().Instance->FindNodeByID("score_lbl") != nullptr,
              "VFS loaded UIInstance hydrated from Data.axlepak");
        AssetManager::Shutdown();
        FileSystem::UnmountPackage();

        std::filesystem::remove_all(ws);
        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();
    Axle::JobSystem::Init(2);
    Axle::PhysicsEngine::Init();

    bool ok = true;
    ok = ok && TestStrictBlockTextParsingAndValidation();
    ok = ok && TestCanvasSessionTransactionsUndoAndSaveFailure();
    ok = ok && TestEditPlayIsolationAndAssetHandleRelocation();

    Axle::PhysicsEngine::Shutdown();
    Axle::JobSystem::Shutdown();

    std::cout << "AxleCanvas2DDocumentUnitTests: " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
