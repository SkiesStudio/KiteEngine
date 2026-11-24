#include "TestWorkspace.hpp"
#include "ScopedAssetTestRoot.hpp"
#include <Axle/ContentBrowserPanel.hpp>
#include <Axle/SceneHierarchyPanel.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/MaterialGraphStudioPanel.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL " << __LINE__ << ": " #expr "\n"; return false; } } while (0)

namespace {

    using namespace Axle;

    struct ImGuiTestContext {
        ImGuiContext* Previous = nullptr;
        ImGuiContext* Context = nullptr;
        ImGuiTestContext() {
            Previous = ImGui::GetCurrentContext();
            Context = ImGui::CreateContext();
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.DisplaySize = ImVec2(1600.0f, 1000.0f);
            io.ConfigWindowsMoveFromTitleBarOnly = false;
            io.ConfigInputTrickleEventQueue = false;
            unsigned char* pixels = nullptr;
            int width = 0, height = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
            io.Fonts->SetTexID((ImTextureID)1);
        }
        ~ImGuiTestContext() {
            ImGui::DestroyContext(Context);
            ImGui::SetCurrentContext(Previous);
        }
    };

    bool TestBlackboardRenameDragAndApply() {
        ImGuiTestContext ctx;
        auto& io = ImGui::GetIO();

        MaterialGraphStudioPanel panel;
        bool open = true;
        const auto runFrame = [&] {
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Once);
            ImGui::SetNextWindowSize(ImVec2(1400.0f, 840.0f), ImGuiCond_Once);
            panel.OnImGuiRender(&open);
            ImGui::Render();
        };

        runFrame();
        runFrame();
        CHECK(panel.IsOpen());
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);

        // Add Blackboard parameter + simulate drop from Blackboard onto Canvas at graph pos.
        CHECK(panel.Session().AddParameter("BaseTint", MaterialValue{MaterialValueType::Float3, {0.25f, 0.50f, 0.75f}}));
        const ImVec2 dropScreen = panel.Canvas().GraphToScreen({280.0f, 140.0f});
        const uint64_t refID = panel.DropPayloadAtScreenPos("AXLE_MAT_PARAM", "BaseTint", dropScreen);
        CHECK(refID != 0);
        const auto* refNode = panel.Session().FindNode(refID);
        CHECK(refNode && refNode->Type == "ParameterRef");
        CHECK(std::abs(refNode->EditorPosition[0] - 280.0f) < 1.0f);
        CHECK(std::abs(refNode->EditorPosition[1] - 140.0f) < 1.0f);

        // Connect ParameterRef -> PBRMasterOutput.BaseColor and Apply (CPU DXIL compile).
        CHECK(panel.Session().ConnectPins({refID, "value"}, {1, "BaseColor"}));
        CHECK(panel.Apply(RHI::RHIShaderFormat::DXIL));
        CHECK(panel.LastCompiledProgram().has_value());
        CHECK(panel.LastCompiledProgram()->Graph.Parameters.size() == 1);
        CHECK(panel.LastCompiledProgram()->Graph.Parameters[0].Name == "BaseTint");

        // Atomic Blackboard rename updates document, ParameterRef, and preview instance overrides together.
        panel.PreviewInstances().resize(1);
        panel.PreviewInstances()[0].Overrides["BaseTint"] = {MaterialValueType::Float3, {0.9f, 0.4f, 0.1f}};
        std::string renameErr;
        CHECK(!panel.RenameParameterAtomic("BaseTint", "", &renameErr));
        CHECK(panel.PreviewInstances()[0].Overrides.contains("BaseTint"));

        CHECK(panel.RenameParameterAtomic("BaseTint", "SurfaceTint", &renameErr));
        CHECK(!panel.PreviewInstances()[0].Overrides.contains("BaseTint"));
        CHECK(panel.PreviewInstances()[0].Overrides.contains("SurfaceTint"));
        CHECK(std::get<std::string>(panel.Session().FindNode(refID)->Attributes[0].Value) == "SurfaceTint");

        runFrame();
        CHECK(panel.Apply(RHI::RHIShaderFormat::DXIL));
        CHECK(panel.LastCompiledProgram()->Graph.Parameters[0].Name == "SurfaceTint");
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);
        return true;
    }

    bool TestInspectorEditsDiagnosticsAndSaveReopen(const std::filesystem::path& workspace) {
        ImGuiTestContext ctx;
        auto& io = ImGui::GetIO();

        MaterialGraphStudioPanel panel;
        bool open = true;
        const auto runFrame = [&] {
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Once);
            ImGui::SetNextWindowSize(ImVec2(1400.0f, 840.0f), ImGuiCond_Once);
            panel.OnImGuiRender(&open);
            ImGui::Render();
        };

        runFrame();
        runFrame();

        // Graph Inspector settings edits
        MaterialGraphDocumentSettings docSettings;
        docSettings.Name = "InspectTestGraph";
        docSettings.ShadingModel = "DefaultLit";
        docSettings.SurfaceType = "Opaque";
        docSettings.CullMode = "None";
        docSettings.DepthWrite = false;
        CHECK(panel.Session().SetDocumentSettings(docSettings));

        // Add Constant + SampleTexture2D, edit node properties and positions.
        const uint64_t constID = panel.Session().AddNode("Constant", {460.0f, 220.0f});
        CHECK(constID != 0);
        CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {0.3f, 0.6f, 0.9f}}));
        CHECK(panel.Session().ConnectPins({constID, "value"}, {1, "Emission"}));

        const uint64_t texID = panel.Session().AddNode("SampleTexture2D", {760.0f, 260.0f});
        CHECK(texID != 0);
        CHECK(panel.Session().SetNodeProperty(texID, "texturePath", std::string("textures/albedo.png")));
        CHECK(panel.Session().SetNodeProperty(texID, "sampler", std::string("PointClamp")));
        CHECK(panel.Session().ConnectPins({texID, "rgb"}, {1, "BaseColor"}));

        // Move MasterOutput & Constant to verify layout round-trip on save/reopen.
        panel.Session().BeginDrag("Layout Edit");
        CHECK(panel.Session().SetNodePosition(1, {980.0f, 180.0f}));
        CHECK(panel.Session().SetNodePosition(constID, {495.0f, 245.0f}));
        CHECK(panel.Session().CommitDrag());

        // Select texID and render Inspector frames cleanly
        panel.Session().SetSelection({texID});
        panel.Canvas().SetSelection({texID});
        runFrame();
        panel.Session().SetSelection({constID});
        panel.Canvas().SetSelection({constID});
        runFrame();
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);

        const auto savedPath = workspace / "M_StudioInspectorRoundtrip.axleasset";
        std::string err;
        CHECK(panel.IsDirty());
        CHECK(panel.SaveDocumentAs(savedPath, &err));
        CHECK(!panel.IsDirty());

        // Diagnostic jump: invalid Inspector edit on texID surfaces diagnostic on texID without corrupting state.
        CHECK(!panel.TrySetNodeProperty(texID, "texturePath", std::string("")));
        runFrame();
        CHECK(!panel.Diagnostics().empty());
        CHECK(panel.Diagnostics().front().NodeID == texID);
        panel.FocusDiagnostic(0);
        runFrame();
        const auto focusedRect = panel.Canvas().GetNodeScreenRect(texID);
        CHECK(focusedRect.has_value());
        const auto canvasRect = panel.Canvas().ScreenRect();
        const ImVec2 canvasCenter{(canvasRect.Min.x + canvasRect.Max.x) * 0.5f,
                                  (canvasRect.Min.y + canvasRect.Max.y) * 0.5f};
        const ImVec2 focusedCenter{(focusedRect->x + focusedRect->z) * 0.5f,
                                   (focusedRect->y + focusedRect->w) * 0.5f};
        CHECK(std::abs(focusedCenter.x - canvasCenter.x) < 2.0f);
        CHECK(std::abs(focusedCenter.y - canvasCenter.y) < 2.0f);

        // Edit and Discard restore clean saved baseline.
        CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {1.0f, 1.0f, 1.0f}}));
        CHECK(panel.IsDirty());
        CHECK(panel.DiscardChanges(&err));
        CHECK(!panel.IsDirty());

        // Reopen in fresh Studio panel: values AND node EditorPosition layout must match saved state.
        MaterialGraphStudioPanel reopened;
        CHECK(reopened.OpenDocument(savedPath, &err));
        CHECK(!reopened.IsDirty());
        CHECK(reopened.Session().Document().Name == "InspectTestGraph");
        CHECK(reopened.Session().Document().CullMode == "None");
        CHECK(!reopened.Session().Document().DepthWrite);
        const auto* rMaster = reopened.Session().FindNode(1);
        const auto* rConst = reopened.Session().FindNode(constID);
        const auto* rTex = reopened.Session().FindNode(texID);
        CHECK(rMaster && rConst && rTex);
        CHECK(std::abs(rMaster->EditorPosition[0] - 980.0f) < 1e-2f &&
              std::abs(rMaster->EditorPosition[1] - 180.0f) < 1e-2f);
        CHECK(std::abs(rConst->EditorPosition[0] - 495.0f) < 1e-2f &&
              std::abs(rConst->EditorPosition[1] - 245.0f) < 1e-2f);
        CHECK(std::get<MaterialValue>(rConst->Properties[0].Value).Components == std::vector<float>({0.3f, 0.6f, 0.9f}));
        CHECK(std::get<std::string>(rTex->Properties[0].Value) == "textures/albedo.png");
        return true;
    }

    bool TestContentBrowserCreateAndOpenRouting(const std::filesystem::path& workspace) {
        ImGuiTestContext ctx;
        Axle::FileSystem::SetAssetDirectory(workspace);

        const auto graphPath = ContentBrowserPanel::CreateNewMaterialGraph(workspace, "M_BrowserGraph");
        CHECK(!graphPath.empty() && std::filesystem::exists(graphPath));
        CHECK(MaterialGraphSession::InspectMaterialAssetFile(graphPath) == MaterialAssetFormat::Graph);

        // Write a flat Material .axleasset directly to verify Content Browser discriminates types cleanly.
        const auto flatPath = workspace / "M_FlatMaterial.axleasset";
        CHECK(FileSystem::WriteTextFileAtomically(
            flatPath, "Material {\n    name: \"M_FlatMaterial\"\n    roughness: 0.4\n}\n"));
        CHECK(MaterialGraphSession::InspectMaterialAssetFile(flatPath) == MaterialAssetFormat::Flat);

        ContentBrowserPanel browser(workspace);
        MaterialGraphStudioPanel studio;
        std::filesystem::path routedPath;
        browser.SetOpenMaterialGraphCallback([&](const std::filesystem::path& path) {
            routedPath = path;
            studio.OpenDocument(path);
        });

        // Flat Material must NOT route into MaterialGraphStudioPanel or invoke flat Material::Load.
        CHECK(!browser.OpenAssetPath(flatPath));
        CHECK(routedPath.empty());

        // Graph Material routes cleanly into MaterialGraphStudioPanel without touching flat Material::Load.
        CHECK(browser.OpenAssetPath(graphPath));
        CHECK(routedPath == graphPath);
        CHECK(studio.GetCurrentPath() == graphPath);
        CHECK(studio.Session().Document().Name == "M_BrowserGraph");
        CHECK(!studio.IsDirty());
        return true;
    }

    bool TestInspectorFlatVsGraphDiscriminationAndEntityOverrides(const std::filesystem::path& workspace) {
        ImGuiTestContext ctx;
        auto& io = ImGui::GetIO();
        const auto uiRoot = workspace / "inspector_flat_vs_graph";
        std::filesystem::create_directories(uiRoot);

        // 1. Author a Material Graph asset with exposed Float + Float3 parameters and a flat Material asset.
        const auto graphPath = uiRoot / "M_InspectorGraph.axleasset";
        {
            MaterialGraphDocument doc = MaterialGraph::Create("M_InspectorGraph");
            doc.Identity = 7766554433221100ULL;
            doc.SurfaceType = "Opaque";
            doc.CullMode = "None";
            doc.Parameters.push_back({"Exposure", {MaterialValueType::Float, {1.25f}}, {}});
            doc.Parameters.push_back({"GlowTint", {MaterialValueType::Float3, {0.2f, 0.5f, 0.9f}}, {}});
            MaterialGraphNode ref;
            ref.ID = 2;
            ref.Type = "ParameterRef";
            ref.Attributes = {{"parameter", std::string("GlowTint"), {}}};
            ref.Outputs = {{"value", MaterialValueType::Float3, {}, {}}};
            doc.Nodes.push_back(ref);
            doc.Connections.push_back({{2, "value"}, {1, "Emission"}, {}});
            CHECK(MaterialGraph::Save(graphPath, doc));
        }
        const std::string graphBytesBefore = FileSystem::ReadTextFile(graphPath);

        const auto flatPath = uiRoot / "M_InspectorFlat.axleasset";
        CHECK(FileSystem::WriteTextFileAtomically(
            flatPath,
            "Material {\n    identity: 5544332211009988\n    name: \"M_InspectorFlat\"\n    roughness: 0.35\n    metallic: 0.9\n}\n"));

        Axle::Tests::ScopedAssetTestRoot ownedAssets(uiRoot);

        // 2. SaveMaterialAsset must NEVER overwrite type: "Graph" files, and Load/Apply must discriminate without Material::Load on Graph.
        MaterialComponent probe;
        probe.Roughness = 0.99f;
        CHECK(!SceneHierarchyPanel::SaveMaterialAsset(graphPath, probe));
        CHECK(FileSystem::ReadTextFile(graphPath) == graphBytesBefore);

        MaterialComponent loadedGraph;
        CHECK(SceneHierarchyPanel::ApplyMaterialAssetToComponent(graphPath, loadedGraph));
        CHECK(loadedGraph.UseMaterialGraph && loadedGraph.MaterialAsset == nullptr);

        MaterialComponent loadedFlat;
        CHECK(SceneHierarchyPanel::ApplyMaterialAssetToComponent(flatPath, loadedFlat));
        CHECK(!loadedFlat.UseMaterialGraph && loadedFlat.MaterialAsset != nullptr);
        CHECK(std::abs(loadedFlat.Roughness - 0.35f) < 1e-4f);

        // 3. Drive SceneHierarchyPanel Asset Inspector and Entity Inspector UI cleanly with zero ImGui errors.
        Scene scene;
        auto entA = scene.CreateEntity("EntityGraphA");
        auto& matA = entA.AddComponent<MaterialComponent>();
        CHECK(SceneHierarchyPanel::ApplyMaterialAssetToComponent(graphPath, matA));
        matA.GraphInstance.Overrides["GlowTint"] = {MaterialValueType::Float3, {1.0f, 0.25f, 0.1f}};
        matA.GraphInstance.Overrides["StaleRemovedParam"] = {MaterialValueType::Float, {2.0f}}; // invalid override path

        auto entFlat = scene.CreateEntity("EntityFlat");
        auto& matFlat = entFlat.AddComponent<MaterialComponent>();
        CHECK(SceneHierarchyPanel::ApplyMaterialAssetToComponent(flatPath, matFlat));

        SceneHierarchyPanel inspector(&scene);
        std::filesystem::path studioCallbackPath;
        inspector.SetOpenMaterialGraphCallback([&](const std::filesystem::path& p) { studioCallbackPath = p; });

        auto renderInspectorFrame = [&] {
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            bool hierOpen = true, propOpen = true;
            inspector.OnImGuiRender(&hierOpen, &propOpen);
            ImGui::Render();
            return ctx.Context->ErrorCountCurrentFrame == 0;
        };

        inspector.SetSelectedAsset(graphPath);
        CHECK(renderInspectorFrame());
        CHECK(FileSystem::ReadTextFile(graphPath) == graphBytesBefore);

        inspector.SetSelectedAsset(flatPath);
        CHECK(renderInspectorFrame());

        inspector.SetSelectedEntity(entA);
        CHECK(renderInspectorFrame());

        inspector.SetSelectedEntity(entFlat);
        CHECK(renderInspectorFrame());
        return true;
    }

}

int main() {
    Axle::Tests::InitializeWorkspace();
    const auto workspace = std::filesystem::temp_directory_path() /
        ("axle_mg_studio_unit_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(workspace);
    Axle::FileSystem::SetAssetDirectory(workspace);

    const std::pair<const char*, bool(*)()> cases[] = {
        {"Blackboard rename, drag-to-ParameterRef and Apply", TestBlackboardRenameDragAndApply},
    };
    unsigned failures = 0;
    for (const auto& [name, fn] : cases) {
        if (fn()) std::cout << "PASS " << name << "\n";
        else { ++failures; std::cerr << "FAIL " << name << "\n"; }
    }
    if (TestInspectorEditsDiagnosticsAndSaveReopen(workspace))
        std::cout << "PASS Graph Inspector edits, diagnostics focus and save/reopen layout\n";
    else {
        ++failures;
        std::cerr << "FAIL Graph Inspector edits, diagnostics focus and save/reopen layout\n";
    }
    if (TestContentBrowserCreateAndOpenRouting(workspace))
        std::cout << "PASS Content Browser type=Graph create and open routing\n";
    else {
        ++failures;
        std::cerr << "FAIL Content Browser type=Graph create and open routing\n";
    }
    if (TestInspectorFlatVsGraphDiscriminationAndEntityOverrides(workspace))
        std::cout << "PASS Asset/Entity Inspector Flat vs Graph discrimination & instance overrides\n";
    else {
        ++failures;
        std::cerr << "FAIL Asset/Entity Inspector Flat vs Graph discrimination & instance overrides\n";
    }

    std::error_code ec;
    std::filesystem::remove_all(workspace, ec);
    std::cout << (4 - failures) << "/4 passed\n";
    return failures == 0 ? 0 : 1;
}
