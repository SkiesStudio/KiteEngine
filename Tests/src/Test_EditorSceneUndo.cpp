#include <Kite/AssetManager.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/SceneTransactionHistory.hpp>

#include <imgui.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

#define EU_CHECK(cond, msg)                                                           \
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

    // Tests SceneHierarchyPanel + EntityInspector + Pilot Camera + Prefab Override Undo + Play/Stop Isolation
    bool TestEditorPanelsAndPilotCameraAndPlayIsolation() {
        using namespace Kite;
        ScopedTempDir temp("kite_eu_editor");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        HeadlessImGuiScope imgui;

        const auto prefabPath = assets / "prefabs" / "Rig.kiteasset";
        {
            Scene src;
            Entity r = src.CreateEntity("Rig");
            r.AddComponent<PointLightComponent>().Intensity = 5.0f;
            EU_CHECK(PrefabSerializer::Serialize(prefabPath, r), "Serialize Rig");
        }
        AssetManager::Sync();

        auto editorScene = std::make_shared<Scene>();
        auto editorPhysics = std::make_unique<PhysicsScene>();
        SceneTransactionHistory history;

        SceneHierarchyPanel panel(editorScene.get(), editorPhysics.get());
        panel.SetSceneTransactionCallbacks(
            [&](const std::string& label, const std::string& coalesceKey, Entity targetEntity) {
                if (targetEntity) {
                    history.BeginEntityTransaction(*editorScene, targetEntity, label, coalesceKey, editorPhysics.get());
                } else {
                    history.BeginTransaction(*editorScene, label, coalesceKey, editorPhysics.get());
                }
            },
            [&](bool allowCoalesce) {
                history.CommitTransaction(*editorScene, editorPhysics.get(), nullptr, allowCoalesce);
            },
            [&]() {
                history.CancelTransaction();
            });

        // 1. Primitive creation through panel records undoable transaction
        Entity cube = panel.CreatePrimitive(0, { 1.0f, 0.5f, 0.0f });
        EU_CHECK(cube && history.GetUndoCount() == 1, "Panel CreatePrimitive recorded 1 undo step");

        // 2. Pilot Camera transaction (M17-12) across 10 camera fly updates -> 1 atomic undo step
        Entity cam = editorScene->CreateEntity("MainCamera");
        cam.AddComponent<CameraComponent>();
        cam.GetComponent<TransformComponent>().Translation = { 0.0f, 2.0f, 10.0f };
        {
            const std::string pilotKey = std::to_string(static_cast<u64>(cam.GetUUID())) + "|TransformComponent|PilotCamera";
            EU_CHECK(history.BeginEntityTransaction(*editorScene, cam, "Pilot Camera", pilotKey, editorPhysics.get()),
                     "Start Pilot Camera tx");
            for (int step = 1; step <= 10; ++step) {
                cam.GetComponent<TransformComponent>().Translation.z -= 0.5f;
                editorScene->UpdateWorldTransforms();
            }
            EU_CHECK(history.CommitTransaction(*editorScene, editorPhysics.get()), "Stop Pilot Camera commit");
        }
        EU_CHECK(history.GetUndoCount() == 2 && Near(cam.GetComponent<TransformComponent>().Translation.z, 5.0f),
                 "Pilot Camera flight collapsed to 1 step at z=5");

        // 3. Prefab Instance override & render EntityInspector headlessly
        EU_CHECK(history.BeginTransaction(*editorScene, "Spawn Rig"), "Begin spawn rig");
        Entity rig = editorScene->InstantiatePrefab(prefabPath, editorPhysics.get());
        EU_CHECK(rig && history.CommitTransaction(*editorScene, editorPhysics.get()), "Commit spawn rig");

        EU_CHECK(history.BeginTransaction(*editorScene, "Override Rig Light"), "Begin override rig light");
        rig.GetComponent<PointLightComponent>().Intensity = 18.0f;
        EU_CHECK(history.CommitTransaction(*editorScene, editorPhysics.get()), "Commit override rig light");

        panel.SetSelectedEntity(rig);
        for (int frame = 0; frame < 2; ++frame) {
            ImGui::NewFrame();
            bool hOpen = true;
            bool pOpen = true;
            panel.OnImGuiRender(&hOpen, &pOpen);
            ImGui::EndFrame();
        }

        // 4. Simulate Play/Stop lifecycle: Edit history suspended, runtime clone mutated, Stop restores Edit scene & history
        history.SetRecordingSuspended(true);
        auto runtimeScene = Scene::Copy(editorScene);
        EU_CHECK(runtimeScene != nullptr, "Cloned runtime scene");
        runtimeScene->OnRuntimeStart();
        Entity rtCam = runtimeScene->GetEntityByUUID(cam.GetUUID());
        rtCam.GetComponent<TransformComponent>().Translation.x = 999.0f;
        EU_CHECK(!history.BeginTransaction(*runtimeScene, "PlayMutation"), "History suspended during Play");
        runtimeScene->OnRuntimeStop();
        runtimeScene.reset();
        history.SetRecordingSuspended(false);

        EU_CHECK(history.GetUndoCount() == 4 && Near(cam.GetComponent<TransformComponent>().Translation.x, 0.0f),
                 "Pre-Play Edit scene & transaction stack preserved untouched after Stop");

        // 5. Undo sequence back through Rig Override -> Spawn Rig -> Pilot Camera -> CreatePrimitive
        EU_CHECK(history.Undo(*editorScene, editorPhysics.get()) &&
                 Near(rig.GetComponent<PointLightComponent>().Intensity, 5.0f),
                 "Undo restored Rig PointLight Intensity = 5");
        const UUID rigID = rig.GetUUID();
        EU_CHECK(history.Undo(*editorScene, editorPhysics.get()) && !editorScene->GetEntityByUUID(rigID),
                 "Undo removed spawned Rig");
        EU_CHECK(history.Undo(*editorScene, editorPhysics.get()) &&
                 Near(cam.GetComponent<TransformComponent>().Translation.z, 10.0f),
                 "Undo Pilot Camera restored pre-pilot camera pose z=10 in 1 step");
        const UUID cubeID = cube.GetUUID();
        EU_CHECK(history.Undo(*editorScene, editorPhysics.get()) && !editorScene->GetEntityByUUID(cubeID),
                 "Undo CreatePrimitive removed Cube");

        // Redo Pilot Camera + CreatePrimitive
        EU_CHECK(history.Redo(*editorScene, editorPhysics.get()) && editorScene->GetEntityByUUID(cubeID),
                 "Redo restored Cube");
        EU_CHECK(history.Redo(*editorScene, editorPhysics.get()) &&
                 Near(cam.GetComponent<TransformComponent>().Translation.z, 5.0f),
                 "Redo restored Pilot Camera pose z=5");
        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();
    Kite::JobSystem::Init();
    Kite::PhysicsEngine::Init();

    bool ok = true;
    ok &= TestEditorPanelsAndPilotCameraAndPlayIsolation();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "EditorSceneUndoTests FAILED\n";
        return 1;
    }
    std::cout << "EditorSceneUndoTests PASSED\n";
    return 0;
}
