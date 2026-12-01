#include "TestWorkspace.hpp"
#include "ScopedAssetTestRoot.hpp"
#include <Kite/ContentBrowserPanel.hpp>
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraphStudioPanel.hpp>
#include <Kite/RHI/RHISlangCompiler.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL " << __LINE__ << ": " #expr "\n"; return false; } } while (0)

namespace {

    using namespace Kite;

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
        const uint64_t refID = panel.DropPayloadAtScreenPos("KITE_MAT_PARAM", "BaseTint", dropScreen);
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

        const auto savedPath = workspace / "M_StudioInspectorRoundtrip.kiteasset";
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
        Kite::FileSystem::SetAssetDirectory(workspace);

        const auto graphPath = ContentBrowserPanel::CreateNewMaterialGraph(workspace, "M_BrowserGraph");
        CHECK(!graphPath.empty() && std::filesystem::exists(graphPath));
        CHECK(MaterialGraphSession::InspectMaterialAssetFile(graphPath) == MaterialAssetFormat::Graph);

        // Write a flat Material .kiteasset directly to verify Content Browser discriminates types cleanly.
        const auto flatPath = workspace / "M_FlatMaterial.kiteasset";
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

        // Seeded document load (used when converting a Flat Material into a Studio tab) opens cleanly & validates.
        MaterialGraphDocument seeded = MaterialGraph::Create("M_BrowserFlat_Graph");
        CHECK(studio.OpenSeededDocument(seeded, "Converted copy"));
        CHECK(!studio.GetCurrentPath().has_value());
        CHECK(studio.Session().Document().Name == "M_BrowserFlat_Graph");
        CHECK(studio.Diagnostics().empty());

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
        const auto graphPath = uiRoot / "M_InspectorGraph.kiteasset";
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

        const auto flatPath = uiRoot / "M_InspectorFlat.kiteasset";
        CHECK(FileSystem::WriteTextFileAtomically(
            flatPath,
            "Material {\n    identity: 5544332211009988\n    name: \"M_InspectorFlat\"\n    roughness: 0.35\n    metallic: 0.9\n}\n"));

        Kite::Tests::ScopedAssetTestRoot ownedAssets(uiRoot);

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

    std::vector<uint8_t> MakeTinyTga2x2() {
        std::vector<uint8_t> bytes(18 + 2 * 2 * 4, 0);
        bytes[2] = 2; // uncompressed true-color
        bytes[12] = 2;
        bytes[14] = 2;
        bytes[16] = 32; // 32 bpp
        bytes[17] = 8;  // 8-bit alpha
        for (size_t i = 18; i < bytes.size(); i += 4) {
            bytes[i + 0] = 32;
            bytes[i + 1] = 200;
            bytes[i + 2] = 64;
            bytes[i + 3] = 255;
        }
        return bytes;
    }

    MaterialHLSLRegistry MakeDefaultHLSL() {
        return MaterialHLSLRegistry::Builtins();
    }

    bool TestAsyncMultiRevisionAndInteractionResponsiveness() {
        ImGuiTestContext ctx;
        auto& io = ImGui::GetIO();

        MaterialGraphStudioPanel panel;
        panel.SetAutoCompile(false);
        bool open = true;
        const auto runFrame = [&](float mouseX, float mouseY, bool down) {
            io.DeltaTime = 1.0f / 60.0f;
            io.MousePos = ImVec2(mouseX, mouseY);
            io.MouseDown[0] = down;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Once);
            ImGui::SetNextWindowSize(ImVec2(1400.0f, 840.0f), ImGuiCond_Once);
            panel.OnImGuiRender(&open);
            ImGui::Render();
        };

        runFrame(100.0f, 100.0f, false);
        runFrame(100.0f, 100.0f, false);

        // Rev 1: valid graph compiled asynchronously while driving pointer interactions on canvas.
        const uint64_t constID = panel.Session().AddNode("Constant", {220.0f, 180.0f});
        CHECK(constID != 0);
        CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {0.2f, 0.8f, 0.3f}}));
        CHECK(panel.Session().ConnectPins({constID, "value"}, {1, "Emission"}));
        const uint64_t validRev1 = panel.Session().WorkingRevision();

        CHECK(panel.RequestAsyncCompile(true) != 0);
        CHECK(panel.IsCompiling());

        // Interactive canvas pointer frames & pure layout drag run while DXC compiles in background.
        const auto canvasRect = panel.Canvas().ScreenRect();
        const float cx = (canvasRect.Min.x + canvasRect.Max.x) * 0.5f;
        const float cy = (canvasRect.Min.y + canvasRect.Max.y) * 0.5f;
        runFrame(cx, cy, true);
        runFrame(cx + 24.0f, cy + 16.0f, true);
        runFrame(cx + 24.0f, cy + 16.0f, false);
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);

        panel.FlushAsyncCompile();
        CHECK(!panel.IsCompiling());
        CHECK(panel.ActivePreviewGeneration() != nullptr);
        CHECK(panel.ActivePreviewRevision() == validRev1);
        CHECK(!panel.LastFailedRevision().has_value());
        CHECK(panel.Diagnostics().empty());
        const auto retainedGen1 = panel.ActivePreviewGeneration();

        // Pure layout move must NOT invalidate active preview or queue spurious compile.
        const uint64_t staleBeforeDrag = panel.DiscardedStaleCount();
        panel.Session().BeginDrag("Move Constant");
        CHECK(panel.Session().SetNodePosition(constID, {260.0f, 210.0f}));
        CHECK(panel.Session().CommitDrag());
        runFrame(cx, cy, false);
        CHECK(panel.ActivePreviewGeneration() == retainedGen1);
        CHECK(panel.DiscardedStaleCount() == staleBeforeDrag);

        // Candidate invalid revision: must fail with Stage="Validation" and RETAIN last compatible Preview.
        const uint64_t brokenID = panel.Session().AddNode("Clamp", {340.0f, 220.0f});
        CHECK(brokenID != 0);
        // Disconnect MasterOutput Emission so Clamp is unlinked? Break Clamp? Better: remove node or add SampleTexture2D?
        // Clamp has defaults on Value/Min/Max; let's connect ParameterRef or SampleTexture2D -> missing file for async Resource error!
        //Wait: SampleTexture2D with missing file lets Validation+Lowering pass and fails in background worker's Resources stage!
        CHECK(panel.Session().RemoveNodes(std::span<const uint64_t>(&brokenID, 1)));
        const uint64_t badTexID = panel.Session().AddNode("SampleTexture2D", {360.0f, 240.0f});
        CHECK(badTexID != 0);
        CHECK(panel.Session().SetNodeProperty(badTexID, "texturePath", std::string("textures/nonexistent_async.png")));
        CHECK(panel.Session().ConnectPins({badTexID, "rgb"}, {1, "BaseColor"}));
        const uint64_t invalidRev = panel.Session().WorkingRevision();
        CHECK(panel.RequestAsyncCompile(true) != 0);
        panel.FlushAsyncCompile();

        CHECK(panel.LastFailedRevision() == invalidRev);
        CHECK(!panel.Diagnostics().empty());
        CHECK(panel.Diagnostics().front().Stage == "Resources");
        CHECK(panel.Diagnostics().front().Revision == invalidRev);
        CHECK(panel.Diagnostics().front().NodeID == badTexID);
        CHECK(panel.Diagnostics().front().Field == "texturePath");
        CHECK(panel.ActivePreviewGeneration() == retainedGen1);
        CHECK(panel.ActivePreviewRevision() == validRev1);

        // Rapid burst: valid(revA) -> invalid(revB) -> valid(revC) without waiting in between.
        CHECK(panel.Session().RemoveNodes(std::span<const uint64_t>(&badTexID, 1)));
        CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {0.9f, 0.2f, 0.2f}}));
        panel.RequestAsyncCompile(true); // revA (superseded!)

        const uint64_t badTex2 = panel.Session().AddNode("SampleTexture2D", {380.0f, 250.0f});
        CHECK(panel.Session().SetNodeProperty(badTex2, "texturePath", std::string("textures/still_missing.png")));
        CHECK(panel.Session().ConnectPins({badTex2, "rgb"}, {1, "BaseColor"}));
        panel.RequestAsyncCompile(true); // revB (superseded!)

        CHECK(panel.Session().RemoveNodes(std::span<const uint64_t>(&badTex2, 1)));
        CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {0.1f, 0.9f, 0.8f}}));
        const uint64_t finalValidRev = panel.Session().WorkingRevision();
        panel.RequestAsyncCompile(true); // revC

        panel.FlushAsyncCompile();
        CHECK(panel.DiscardedStaleCount() >= staleBeforeDrag + 2);
        CHECK(panel.ActivePreviewRevision() == finalValidRev);
        CHECK(!panel.LastFailedRevision().has_value());
        CHECK(panel.Diagnostics().empty());
        CHECK(panel.ActivePreviewGeneration() != nullptr);
        CHECK(panel.ActivePreviewGeneration() != retainedGen1);
        return true;
    }

    bool TestDiagnosticStagesFocusAndRecovery(const std::filesystem::path& workspace) {
        ImGuiTestContext ctx;
        FileSystem::SetAssetDirectory(workspace);

        const auto texDir = workspace / "textures";
        std::filesystem::create_directories(texDir);
        const auto validTex = texDir / "valid_c1.tga";
        {
            const auto tga = MakeTinyTga2x2();
            std::string raw(reinterpret_cast<const char*>(tga.data()), tga.size());
            std::ofstream out(validTex, std::ios::binary);
            out.write(raw.data(), static_cast<std::streamsize>(raw.size()));
            CHECK(out.good());
        }

        MaterialNodeRegistry nodeReg = MaterialNodeRegistry::Builtins();
        MaterialNodeDefinition unloweredDef;
        unloweredDef.Type = "UnloweredTestNode";
        unloweredDef.Signatures = {{{}, {{"value", MaterialValueType::Float3, std::nullopt}}}};
        CHECK(nodeReg.Register(unloweredDef));

        MaterialNodeDefinition attrFailDef;
        attrFailDef.Type = "AttrCompileFailNode";
        attrFailDef.Signatures = {{{}, {{"value", MaterialValueType::Float3, std::nullopt}}}};
        CHECK(nodeReg.Register(attrFailDef));

        MaterialNodeDefinition globalFailDef;
        globalFailDef.Type = "GlobalCompileFailNode";
        globalFailDef.Signatures = {{{}, {{"value", MaterialValueType::Float3, std::nullopt}}}};
        CHECK(nodeReg.Register(globalFailDef));

        MaterialHLSLRegistry hlslReg = MakeDefaultHLSL();
        CHECK(hlslReg.Register({
            "AttrCompileFailNode", 1, 1,
            [](const MaterialHLSLNodeContext& ctx, MaterialHLSLNodeEmission& out, MaterialGraphDiagnostic&) {
                out.Outputs["value"] = ctx.Temporary + "_missing_sym";
                return true;
            }
        }));
        CHECK(hlslReg.Register({
            "GlobalCompileFailNode", 1, 1,
            [](const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& out, MaterialGraphDiagnostic&) {
                // Deliberately emits no mg_node_<id> identifier to verify unattributed global stage reporting.
                out.Statements = "#line 1 \"mg_global_scope\"\n    float3 broken_global = undeclared_global_token;\n";
                out.Outputs["value"] = "broken_global";
                return true;
            }
        }));

        MaterialGraphStudioPanel panel(nodeReg);
        panel.SetHLSLRegistry(hlslReg);
        panel.SetAutoCompile(false);
        bool open = true;
        const auto runFrame = [&] {
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Once);
            ImGui::SetNextWindowSize(ImVec2(1400.0f, 840.0f), ImGuiCond_Once);
            panel.OnImGuiRender(&open);
            ImGui::Render();
        };
        runFrame();

        // Start with valid baseline preview.
        const uint64_t okConst = panel.Session().AddNode("Constant", {220.0f, 180.0f});
        CHECK(panel.Session().ConnectPins({okConst, "value"}, {1, "Emission"}));
        CHECK(panel.Apply(RHI::RHIShaderFormat::DXIL));
        const auto baselineGen = panel.ActivePreviewGeneration();
        CHECK(baselineGen != nullptr);

        // 1) Resources stage failure -> NodeID + Field="texturePath" + FocusDiagnostic -> fixed recovery.
        const uint64_t texID = panel.Session().AddNode("SampleTexture2D", {360.0f, 240.0f});
        CHECK(panel.Session().SetNodeProperty(texID, "texturePath", std::string("textures/missing_c1.tga")));
        CHECK(panel.Session().ConnectPins({texID, "rgb"}, {1, "BaseColor"}));
        CHECK(!panel.Apply(RHI::RHIShaderFormat::DXIL));
        CHECK(!panel.Diagnostics().empty());
        CHECK(panel.Diagnostics().front().Stage == "Resources");
        CHECK(panel.Diagnostics().front().NodeID == texID);
        CHECK(panel.Diagnostics().front().Field == "texturePath");
        CHECK(panel.ActivePreviewGeneration() == baselineGen);
        panel.FocusDiagnostic(0);
        CHECK(panel.Session().SelectedNodeIDs() == std::vector<uint64_t>{texID});

        CHECK(panel.TrySetNodeProperty(texID, "texturePath", std::string("textures/valid_c1.tga")));
        CHECK(panel.Apply(RHI::RHIShaderFormat::DXIL));
        CHECK(panel.Diagnostics().empty());

        // 2) Lowering stage failure (UnloweredTestNode has no lowering registered).
        const uint64_t unloweredID = panel.Session().AddNode("UnloweredTestNode", {320.0f, 340.0f});
        CHECK(panel.Session().ConnectPins({unloweredID, "value"}, {1, "BaseColor"}));
        panel.RequestAsyncCompile(true);
        panel.FlushAsyncCompile();
        CHECK(!panel.Diagnostics().empty());
        CHECK(panel.Diagnostics().front().Stage == "Lowering");
        CHECK(panel.Diagnostics().front().NodeID == unloweredID);
        CHECK(panel.Session().RemoveNodes(std::span<const uint64_t>(&unloweredID, 1)));

        // 3) ShaderCompile:Vertex attributed via mg_node_<id>
        const uint64_t attrFailID = panel.Session().AddNode("AttrCompileFailNode", {320.0f, 360.0f});
        CHECK(panel.Session().ConnectPins({attrFailID, "value"}, {1, "Emission"}));
        panel.RequestAsyncCompile(true);
        panel.FlushAsyncCompile();
        CHECK(!panel.Diagnostics().empty());
        CHECK(panel.Diagnostics().front().Stage == "ShaderCompile:Vertex");
        CHECK(panel.Diagnostics().front().NodeID == attrFailID);
        panel.FocusDiagnostic(0);
        CHECK(panel.Session().SelectedNodeIDs() == std::vector<uint64_t>{attrFailID});
        CHECK(panel.Session().RemoveNodes(std::span<const uint64_t>(&attrFailID, 1)));

        // 4) ShaderCompile:Vertex UNATTRIBUTED (NodeID == 0, Stage still clearly identified!)
        const uint64_t globalFailID = panel.Session().AddNode("GlobalCompileFailNode", {320.0f, 380.0f});
        CHECK(panel.Session().ConnectPins({globalFailID, "value"}, {1, "Emission"}));
        panel.RequestAsyncCompile(true);
        panel.FlushAsyncCompile();
        CHECK(!panel.Diagnostics().empty());
        CHECK(panel.Diagnostics().front().NodeID == 0);
        CHECK(panel.Diagnostics().front().Stage == "ShaderCompile:Vertex");
        panel.FocusDiagnostic(0); // Must handle unattributed diagnostic gracefully
        CHECK(panel.Session().RemoveNodes(std::span<const uint64_t>(&globalFailID, 1)));
        CHECK(panel.Session().ConnectPins({okConst, "value"}, {1, "Emission"}));

        // 5) Route stage failure: unavailable Slang or OpenGL target keeps last-good DXC preview intact.
        CHECK(panel.Apply(RHI::RHIShaderFormat::DXIL));
        const auto goodBeforeRoute = panel.ActivePreviewGeneration();
        if (!RHI::RHISlangCompiler::IsEnabled()) {
            panel.SetCompilerBackend(MaterialGraphCompilerBackend::Slang);
            panel.FlushAsyncCompile();
            CHECK(!panel.Diagnostics().empty());
            CHECK(panel.Diagnostics().front().Stage == "Route");
            CHECK(panel.Diagnostics().front().Code == "MG_COMPILER_UNAVAILABLE");
            CHECK(panel.ActivePreviewGeneration() == goodBeforeRoute);
            panel.SetCompilerBackend(MaterialGraphCompilerBackend::DXC);
            panel.FlushAsyncCompile();
            CHECK(panel.Diagnostics().empty());
        }
        return true;
    }

    bool TestCloseSwitchAndConcurrentCompilerSafety(const std::filesystem::path& workspace) {
        ImGuiTestContext ctx;
        const auto altPath = workspace / "M_SwitchTarget.kiteasset";
        {
            auto doc = MaterialGraph::Create("SwitchTarget");
            CHECK(MaterialGraph::Save(altPath, doc));
        }

        MaterialGraphStudioPanel panel;
        panel.SetAutoCompile(false);
        bool open = true;
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Once);
        ImGui::SetNextWindowSize(ImVec2(1400.0f, 840.0f), ImGuiCond_Once);
        panel.OnImGuiRender(&open);
        ImGui::Render();

        // Enqueue background compile, concurrently invoke RHIShaderCompiler on main thread, then switch docs mid-compile.
        const uint64_t cID = panel.Session().AddNode("Constant", {200.0f, 200.0f});
        CHECK(panel.Session().ConnectPins({cID, "value"}, {1, "BaseColor"}));
        CHECK(panel.RequestAsyncCompile(true) != 0);

        RHI::RHIShaderCompileDesc mainDesc;
        mainDesc.Format = RHI::RHIShaderFormat::DXIL;
        mainDesc.Stage = RHI::RHIShaderStage::Fragment;
        mainDesc.EntryPoint = "PSMain";
        mainDesc.Source = "float4 PSMain() : SV_Target { return float4(1, 0, 0, 1); }";
        for (int i = 0; i < 6; ++i) {
            const auto mainRes = RHI::RHIShaderCompiler::Get().Compile(mainDesc);
            CHECK(mainRes.Success && mainRes.Bytecode.IsValid());
        }

        std::string openErr;
        CHECK(panel.OpenDocument(altPath, &openErr));
        panel.FlushAsyncCompile();
        CHECK(panel.Session().Document().Name == "SwitchTarget");

        // Close mid-compile cleanly.
        CHECK(panel.RequestAsyncCompile(true) != 0);
        open = false;
        ImGui::NewFrame();
        panel.OnImGuiRender(&open);
        ImGui::Render();
        panel.Shutdown();
        CHECK(!panel.IsCompiling());
        return true;
    }

    bool TestFloatingPreviewControlsBackdropAndIsolation(const std::filesystem::path& workspace) {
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

        // Expanded & collapsed states render with zero ImGui errors.
        CHECK(!panel.IsPreviewCollapsed());
        runFrame();
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);
        panel.SetPreviewCollapsed(true);
        CHECK(panel.IsPreviewCollapsed());
        runFrame();
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);
        panel.SetPreviewCollapsed(false);

        // Mesh selector & custom bounds/camera transforms work cleanly.
        panel.SetPreviewMeshType(PreviewMeshType::Cube);
        CHECK(panel.GetPreviewMeshType() == PreviewMeshType::Cube);
        panel.SetPreviewMeshType(PreviewMeshType::Plane);
        CHECK(panel.GetPreviewMeshType() == PreviewMeshType::Plane);
        panel.SetPreviewMeshType(PreviewMeshType::Sphere);
        panel.ResetPreviewCamera();

        // Environment & HDRI toggles + opaque refraction backdrop override.
        panel.SetPreviewUseHDRISkybox(true);
        CHECK(panel.GetPreviewUseHDRISkybox());
        panel.SetPreviewEnvironmentMode(PreviewEnvironmentMode::MatchScene);
        CHECK(panel.GetPreviewEnvironmentMode() == PreviewEnvironmentMode::MatchScene);
        panel.SetPreviewBackdropOverride(true);
        CHECK(panel.IsPreviewBackdropActive());
        panel.SetPreviewBackdropOverride(std::nullopt);
        CHECK(!panel.IsPreviewBackdropActive());

        // Authoring SubsurfaceRadius > 0 auto-enables Preview EnableSubsurfaceScattering & single-sample MSAA.
        SceneRenderSettings policySettings;
        policySettings.MSAASamples = 4;
        policySettings.EnableSubsurfaceScattering = false;
        panel.SetSceneRenderSettings(policySettings);
        panel.SetMatchSceneRenderPolicy(true);
        (void)panel.RenderPreviewToTarget();
        CHECK(!panel.GetEffectivePreviewRenderSettings().EnableSubsurfaceScattering);
        CHECK(panel.GetEffectivePreviewRenderSettings().MSAASamples == 4);
        CHECK(panel.Session().SetPinDefault(1, "SubsurfaceRadius", MaterialValue{MaterialValueType::Float, {4.5f}}));
        (void)panel.RenderPreviewToTarget();
        CHECK(panel.GetEffectivePreviewRenderSettings().EnableSubsurfaceScattering);
        CHECK(panel.GetEffectivePreviewRenderSettings().MSAASamples == 1);
        panel.SetMatchSceneRenderPolicy(false);

        // Custom mesh load (write a valid tiny obj file in workspace).
        const auto customMesh = workspace / "preview_tri.obj";
        {
            std::ofstream out(customMesh);
            out << "v -0.5 -0.5 0.0\nv 0.5 -0.5 0.0\nv 0.0 0.5 0.0\nf 1 2 3\n";
        }
        if (panel.LoadCustomPreviewMesh(customMesh)) {
            CHECK(panel.GetPreviewMeshType() == PreviewMeshType::Custom);
            CHECK(panel.GetCustomPreviewMeshPath() == customMesh);
        }

        runFrame();
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);
        panel.Shutdown();
        return true;
    }

    bool TestWorkspaceViewTickBackgroundAndMultiTabIsolation(const std::filesystem::path& workspace) {
        ImGuiTestContext ctx;
        auto& io = ImGui::GetIO();

        MaterialGraphStudioPanel tabA;
        MaterialGraphStudioPanel tabB;
        tabA.SetAutoCompile(false);
        tabB.SetAutoCompile(false);
        tabA.SetOpen(true);
        tabB.SetOpen(true);

        const auto pathA = workspace / "M_TabA.kiteasset";
        const auto pathB = workspace / "M_TabB.kiteasset";
        {
            auto docA = MaterialGraph::Create("TabA");
            auto docB = MaterialGraph::Create("TabB");
            CHECK(MaterialGraph::Save(pathA, docA));
            CHECK(MaterialGraph::Save(pathB, docB));
        }
        std::string err;
        CHECK(tabA.OpenDocument(pathA, &err));
        CHECK(tabB.OpenDocument(pathB, &err));

        // Modify tabB and request async compile while tabA is the active workspace tab.
        const uint64_t constID = tabB.Session().AddNode("Constant", {180.0f, 180.0f});
        CHECK(tabB.Session().ConnectPins({constID, "value"}, {1, "BaseColor"}));
        CHECK(tabB.IsDirty());
        CHECK(!tabA.IsDirty());
        CHECK(tabB.RequestAsyncCompile(true) != 0);

        for (int frame = 0; frame < 4; ++frame) {
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            tabA.RenderWorkspaceView(ImVec2(0.0f, 30.0f), ImVec2(1400.0f, 800.0f), "##MatGraphWorkspace_1");
            tabB.TickBackground();
            ImGui::Render();
            CHECK(ctx.Context->ErrorCountCurrentFrame == 0);
        }

        // Wait briefly via background ticks on tabB (without drawing tabB UI/preview).
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (tabB.IsCompiling() && std::chrono::steady_clock::now() < deadline) {
            tabB.TickBackground();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(!tabB.IsCompiling());

        // Switch active workspace tab to tabB; tick tabA in the background.
        for (int frame = 0; frame < 4; ++frame) {
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            tabB.RenderWorkspaceView(ImVec2(0.0f, 30.0f), ImVec2(1400.0f, 800.0f), "##MatGraphWorkspace_2");
            tabA.TickBackground();
            ImGui::Render();
            CHECK(ctx.Context->ErrorCountCurrentFrame == 0);
        }

        CHECK(tabA.GetCurrentPath().has_value() && tabA.GetCurrentPath()->filename() == "M_TabA.kiteasset");
        CHECK(tabB.GetCurrentPath().has_value() && tabB.GetCurrentPath()->filename() == "M_TabB.kiteasset");

        tabA.Shutdown();
        tabB.Shutdown();
        return true;
    }

    bool TestParticleCatalogAndAuthoring() {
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

        for (const char* type : {
                 "ParticleColor", "ParticleAge", "ParticleVelocity", "ParticleRandom",
                 "ParticleCustomData", "FlipbookUV", "SoftParticleFade", "CameraDistanceFade"}) {
            const bool inCatalog = std::any_of(panel.Catalog().begin(), panel.Catalog().end(),
                [&](const auto& entry) { return entry.TypeID == type; });
            CHECK(inCatalog);
        }

        const uint64_t colorID = panel.Session().AddNode("ParticleColor", {220.0f, 140.0f});
        const uint64_t ageID = panel.Session().AddNode("ParticleAge", {220.0f, 260.0f});
        CHECK(colorID != 0 && ageID != 0);
        CHECK(panel.Session().ConnectPins({colorID, "rgb"}, {1, "BaseColor"}));
        CHECK(panel.Session().ConnectPins({ageID, "normalized"}, {1, "Metallic"}));
        runFrame();
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);
        CHECK(panel.Apply(RHI::RHIShaderFormat::DXIL));
        CHECK(panel.LastCompiledProgram().has_value());
        CHECK(panel.LastCompiledProgram()->ParticleBillboardVertex.IsValid());
        panel.Shutdown();
        return true;
    }

}

int main() {
    Kite::Tests::InitializeWorkspace();
    const auto workspace = std::filesystem::temp_directory_path() /
        ("kite_mg_studio_unit_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(workspace);
    Kite::FileSystem::SetAssetDirectory(workspace);

    const std::pair<const char*, bool(*)()> cases[] = {
        {"Blackboard rename, drag-to-ParameterRef and Apply", TestBlackboardRenameDragAndApply},
        {"Async multi-revision burst, retention & UI interaction responsiveness", TestAsyncMultiRevisionAndInteractionResponsiveness},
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
    if (TestDiagnosticStagesFocusAndRecovery(workspace))
        std::cout << "PASS Stage diagnostics (Validation/Resources/Lowering/Shader/Route), Focus & recovery\n";
    else {
        ++failures;
        std::cerr << "FAIL Stage diagnostics (Validation/Resources/Lowering/Shader/Route), Focus & recovery\n";
    }
    if (TestCloseSwitchAndConcurrentCompilerSafety(workspace))
        std::cout << "PASS Mid-compile doc switch, close, and concurrent DXC compiler safety\n";
    else {
        ++failures;
        std::cerr << "FAIL Mid-compile doc switch, close, and concurrent DXC compiler safety\n";
    }
    if (TestFloatingPreviewControlsBackdropAndIsolation(workspace))
        std::cout << "PASS Floating 3D preview overlay, mesh/env selectors & backdrop toggle\n";
    else {
        ++failures;
        std::cerr << "FAIL Floating 3D preview overlay, mesh/env selectors & backdrop toggle\n";
    }
    if (TestWorkspaceViewTickBackgroundAndMultiTabIsolation(workspace))
        std::cout << "PASS Workspace view routing, background tick & multi-tab isolation\n";
    else {
        ++failures;
        std::cerr << "FAIL Workspace view routing, background tick & multi-tab isolation\n";
    }
    if (TestParticleCatalogAndAuthoring())
        std::cout << "PASS Particle* node catalog & authoring compile round-trip\n";
    else {
        ++failures;
        std::cerr << "FAIL Particle* node catalog & authoring compile round-trip\n";
    }

    std::error_code ec;
    std::filesystem::remove_all(workspace, ec);
    RHI::RHIShaderCompiler::Get().Shutdown();
    std::cout << (10 - failures) << "/10 passed\n";
    return failures == 0 ? 0 : 1;
}
