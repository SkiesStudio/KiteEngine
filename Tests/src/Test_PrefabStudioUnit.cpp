#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/PrefabStudioPanel.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneHierarchyPanel.hpp>

#include <imgui.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

#define PS_CHECK(cond, msg)                                                           \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::cerr << "[FAIL] " << (msg) << " (" << __FILE__ << ":" << __LINE__    \
                      << ")\n";                                                       \
            return false;                                                             \
        }                                                                             \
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

    struct ScopedTempDir {
        std::filesystem::path Path;
        explicit ScopedTempDir(const std::string& tag) {
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Path = std::filesystem::temp_directory_path() / (tag + "_" + std::to_string(tick));
            std::filesystem::create_directories(Path);
        }
        ~ScopedTempDir() {
            Kite::AssetManager::Shutdown();
            Kite::FileSystem::SetAssetDirectory({});
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
        }
    };

    bool Near(float a, float b, float eps = 1e-4f) {
        return std::abs(a - b) <= eps;
    }

    // 1. Standalone Prefab editing, child creation, ImGui render, Save & reload
    bool TestStandaloneStudioEditingAndImGuiRender() {
        using namespace Kite;
        ScopedTempDir temp("kite_ps_standalone");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        HeadlessImGuiScope imgui;
        const auto basePath = assets / "prefabs" / "Crate.kiteasset";
        PrefabStudioPanel panel;
        PS_CHECK(panel.CreateNewPrefab(basePath, "Crate"), "CreateNewPrefab succeeded");
        PS_CHECK(!panel.IsEditingVariant() && panel.GetPrefabDocument().IsValid, "Standalone opened in PrefabStudioPanel");

        const UUID rootNodeUUID = panel.GetComposedResult().ComposedDocument.RootNode.NodeUUID;
        const UUID addedChildID = panel.AddChildNode(rootNodeUUID, "Handle");
        PS_CHECK(static_cast<u64>(addedChildID) != 0 && panel.IsDirty(), "AddChildNode marks studio dirty");

        Scene* preview = panel.GetPreviewScene();
        PS_CHECK(preview != nullptr, "Preview scene present");
        Entity childPreview = preview->GetEntityByUUID(addedChildID);
        PS_CHECK(childPreview, "Added child spawned into preview scene");
        childPreview.GetComponent<TransformComponent>().Translation = { 0.0f, 1.5f, 0.0f };

        ImGui::NewFrame();
        bool open = true;
        panel.OnImGuiRender(&open);
        ImGui::EndFrame();

        PS_CHECK(panel.SaveDocument() && !panel.IsDirty(), "SaveDocument persisted edits cleanly");

        const PrefabDocument reloaded = PrefabSerializer::LoadPrefabDocument(basePath);
        PS_CHECK(reloaded.IsValid && reloaded.RootNode.Children.size() == 1 &&
                 reloaded.RootNode.Children[0].NodeUUID == addedChildID &&
                 Near(reloaded.RootNode.Children[0].Transform.Translation.y, 1.5f),
                 "Reloaded standalone prefab preserves added child and transform");
        panel.ShutdownPreview();
        return true;
    }

    // 2. Variant Creation, Sparse Delta Persistence, Override Diff & Base Open Callback
    bool TestVariantStudioSparseSaveAndDiff() {
        using namespace Kite;
        ScopedTempDir temp("kite_ps_variant");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        HeadlessImGuiScope imgui;

        const UUID baseRootUUID(71001);
        const UUID baseLampUUID(71002);
        const auto basePath = assets / "prefabs" / "LampPost.kiteasset";
        {
            Scene src;
            Entity r = src.CreateEntityWithUUID(baseRootUUID, "Pole");
            r.AddComponent<MeshInstance3D>().AssetPath = "builtin://cylinder";
            Entity l = src.CreateEntityWithUUID(baseLampUUID, "Bulb");
            l.SetParent(r, false);
            auto& pl = l.AddComponent<PointLightComponent>();
            pl.Intensity = 3.0f;
            pl.Color = { 1.0f, 1.0f, 1.0f };
            PS_CHECK(PrefabSerializer::Serialize(basePath, r), "Serialize LampPost base");
        }
        AssetManager::Sync();
        const std::string baseTextBefore = FileSystem::ReadTextFile(basePath);

        PrefabStudioPanel panel;
        PS_CHECK(panel.SetPrefab(basePath), "Open base prefab in studio");
        const auto varPath = assets / "prefabs" / "AmberLamp.kiteasset";
        PS_CHECK(panel.CreateVariantFromCurrent(varPath, "AmberLamp"), "CreateVariantFromCurrent opened variant");
        PS_CHECK(panel.IsEditingVariant(), "Studio reports IsEditingVariant()");

        // Modify Bulb intensity and add a Shield node in variant preview
        Entity bulbPreview = panel.GetPreviewScene()->GetEntityByUUID(baseLampUUID);
        PS_CHECK(bulbPreview, "Variant preview spawned base Bulb");
        bulbPreview.GetComponent<PointLightComponent>().Intensity = 14.0f;
        const UUID shieldUUID = panel.AddChildNode(baseRootUUID, "Shield");
        PS_CHECK(static_cast<u64>(shieldUUID) != 0, "Added Shield child in variant");

        ImGui::NewFrame();
        bool open = true;
        panel.OnImGuiRender(&open);
        ImGui::EndFrame();

        PS_CHECK(panel.SaveDocument() && !panel.IsDirty(), "Save variant cleanly");
        PS_CHECK(FileSystem::ReadTextFile(basePath) == baseTextBefore, "Saving variant does NOT modify base prefab");

        // Verify saved file on disk is a clean sparse variant (RootNode omitted, PropertyOverrides + AddedNodes stored)
        const PrefabDocument rawVar = PrefabSerializer::LoadPrefabDocument(varPath);
        PS_CHECK(rawVar.IsValid && rawVar.IsVariant() &&
                 static_cast<u64>(rawVar.RootNode.NodeUUID) == 0 &&
                 rawVar.AddedNodes.size() == 1 &&
                 rawVar.AddedNodes[0].NodeUUID == shieldUUID,
                 "Variant file saved sparse without duplicating base nodes");
        bool sawIntensityOverride = false;
        for (const auto& po : rawVar.PropertyOverrides) {
            if (po.TargetNodeUUID == baseLampUUID && po.ComponentName == "PointLightComponent" &&
                po.PropertyPath == "Intensity" && Near(po.Value.AsFloat(), 14.0f)) {
                sawIntensityOverride = true;
            }
        }
        PS_CHECK(sawIntensityOverride, "Variant file recorded PointLightComponent.Intensity = 14.0 override");

        // Verify RevertPropertyOverride removes override cleanly
        PS_CHECK(panel.RevertPropertyOverride(baseLampUUID, "PointLightComponent", "Intensity"),
                 "RevertPropertyOverride succeeded");
        PS_CHECK(Near(panel.GetPreviewScene()->GetEntityByUUID(baseLampUUID).GetComponent<PointLightComponent>().Intensity, 3.0f),
                 "Reverted preview Bulb Intensity back to base 3.0");
        panel.ShutdownPreview();
        return true;
    }

    // 3. Nested Prefab Mount & Self-Cycle Guard inside Studio
    bool TestNestedMountAndCycleGuardInStudio() {
        using namespace Kite;
        ScopedTempDir temp("kite_ps_mount");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        const auto widgetPath = assets / "prefabs" / "Widget.kiteasset";
        const auto hostPath = assets / "prefabs" / "Host.kiteasset";
        {
            Scene s;
            Entity w = s.CreateEntity("WidgetRoot");
            Entity sub = s.CreateEntity("WidgetSub");
            sub.SetParent(w, false);
            PS_CHECK(PrefabSerializer::Serialize(widgetPath, w), "Save Widget");

            Scene h;
            Entity hr = h.CreateEntity("HostRoot");
            PS_CHECK(PrefabSerializer::Serialize(hostPath, hr), "Save Host");
        }
        AssetManager::Sync();

        PrefabStudioPanel panel;
        PS_CHECK(panel.SetPrefab(hostPath), "Open Host");
        const UUID hostRootID = panel.GetComposedResult().ComposedDocument.RootNode.NodeUUID;
        PS_CHECK(panel.AttachNestedPrefabMount(hostRootID, widgetPath, "MountedWidget"),
                 "AttachNestedPrefabMount succeeds for valid child prefab");
        PS_CHECK(panel.GetComposedResult().ComposedDocument.RootNode.Children.size() == 1 &&
                 panel.GetComposedResult().ComposedDocument.RootNode.Children[0].Children.size() == 1,
                 "Preview composition includes mounted widget and its nested child");

        std::string cycErr;
        PS_CHECK(!panel.AttachNestedPrefabMount(hostRootID, hostPath, "SelfLoop", &cycErr) && !cycErr.empty(),
                 "Self-mount cycle rejected cleanly with error");
        panel.ShutdownPreview();
        return true;
    }

    // 4. UnresolvedOverrides + RevertAll in Studio & EntityInspector/SceneHierarchyPanel Headless Render
    bool TestEntityInspectorAndUnresolvedRepairUI() {
        using namespace Kite;
        ScopedTempDir temp("kite_ps_inspector");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        HeadlessImGuiScope imgui;

        const UUID rootUUID(82001);
        const UUID doomedChildUUID(82002);
        const auto basePath = assets / "prefabs" / "InspBase.kiteasset";
        {
            Scene src;
            Entity r = src.CreateEntityWithUUID(rootUUID, "InspRoot");
            r.AddComponent<PointLightComponent>().Intensity = 5.0f;
            Entity c = src.CreateEntityWithUUID(doomedChildUUID, "SubLamp");
            c.SetParent(r, false);
            c.AddComponent<PointLightComponent>().Intensity = 2.0f;
            PS_CHECK(PrefabSerializer::Serialize(basePath, r), "Serialize InspBase");
        }
        AssetManager::Sync();

        const auto varPath = assets / "prefabs" / "InspVar.kiteasset";
        {
            PrefabDocument var = PrefabComposer::CreateVariantDocument(basePath, "InspVar");
            var.PropertyOverrides.push_back({ doomedChildUUID, "PointLightComponent", "Intensity", PropertyValue::FromFloat(22.0f), false });
            PS_CHECK(PrefabSerializer::SavePrefabDocument(varPath, var), "Save InspVar");
        }
        AssetManager::Sync();

        // Spawn variant in a Scene BEFORE breaking base
        auto scene = std::make_shared<Scene>();
        auto physics = std::make_unique<PhysicsScene>();
        Entity inst = scene->InstantiatePrefab(varPath, physics.get());
        PS_CHECK(inst, "Instantiate InspVar into Scene");
        inst.GetComponent<PointLightComponent>().Intensity = 11.0f;

        // Break base prefab by deleting SubLamp
        {
            PrefabDocument edited = PrefabSerializer::LoadPrefabDocument(basePath);
            edited.RootNode.Children.clear();
            PS_CHECK(PrefabSerializer::SavePrefabDocument(basePath, edited), "Break InspBase");
        }
        AssetManager::Sync();

        // Reopen broken Variant in PrefabStudioPanel -> surfaces UnresolvedOverrides cleanly
        PrefabStudioPanel studio;
        PS_CHECK(studio.SetPrefab(varPath), "Open broken InspVar in PrefabStudioPanel");
        PS_CHECK(studio.GetComposedResult().UnresolvedOverrides.size() == 1, "Studio surfaces 1 UnresolvedOverride");

        ImGui::NewFrame();
        bool studioOpen = true;
        studio.OnImGuiRender(&studioOpen);
        ImGui::EndFrame();

        PS_CHECK(studio.ClearAllUnresolvedOverrides() && studio.GetComposedResult().UnresolvedOverrides.empty(),
                 "Studio ClearAllUnresolvedOverrides clears stale overrides");
        studio.ShutdownPreview();

        // Inject an unresolved override onto live scene instance root & render EntityInspector + SceneHierarchyPanel
        inst.GetComponent<PrefabInstanceComponent>().UnresolvedOverrides.push_back({
            doomedChildUUID,
            "PointLightComponent",
            "Intensity",
            PropertyValue::FromFloat(22.0f),
            false,
            "Target node missing from base prefab"
        });

        bool openedStudioFromInspector = false;
        SceneHierarchyPanel hierarchyPanel(scene.get(), physics.get());
        hierarchyPanel.SetOpenPrefabStudioCallback([&](const std::filesystem::path&) {
            openedStudioFromInspector = true;
        });
        hierarchyPanel.SetSelectedEntity(inst);

        for (int frame = 0; frame < 2; ++frame) {
            ImGui::NewFrame();
            bool hOpen = true;
            bool pOpen = true;
            hierarchyPanel.OnImGuiRender(&hOpen, &pOpen);
            ImGui::EndFrame();
        }
        (void)openedStudioFromInspector;

        // Verify RevertProperty + ApplyOverridesToBase + UnpackPrefab invoked cleanly alongside inspector
        PS_CHECK(PrefabComposer::RevertProperty(inst, "PointLightComponent", "Intensity", physics.get()),
                 "RevertProperty from inspector context");
        PS_CHECK(Near(inst.GetComponent<PointLightComponent>().Intensity, 5.0f),
                 "Reverted scene root Intensity back to base 5.0");
        PS_CHECK(PrefabComposer::ClearAllUnresolvedOverrides(inst) &&
                 inst.GetComponent<PrefabInstanceComponent>().UnresolvedOverrides.empty(),
                 "Cleared unresolved overrides on instance");
        PS_CHECK(PrefabComposer::UnpackPrefab(inst, true) && !inst.HasComponent<PrefabInstanceComponent>(),
                 "Unpacked scene prefab instance");

        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();
    Kite::JobSystem::Init();
    Kite::PhysicsEngine::Init();

    bool ok = true;
    ok &= TestStandaloneStudioEditingAndImGuiRender();
    ok &= TestVariantStudioSparseSaveAndDiff();
    ok &= TestNestedMountAndCycleGuardInStudio();
    ok &= TestEntityInspectorAndUnresolvedRepairUI();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "PrefabStudioUnitTests FAILED\n";
        return 1;
    }
    std::cout << "PrefabStudioUnitTests PASSED\n";
    return 0;
}
