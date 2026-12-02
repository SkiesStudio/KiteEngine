#include <Kite/AssetManager.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/DecalProjectionHelper.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/PhysicsContactCollector.hpp>
#include <Kite/Log.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/SceneTransactionHistory.hpp>

#include <imgui.h>

#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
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

    // M24-C2.2: Editor Decal Tooling, Live Eligibility Diagnostics, Wireframe OBB + -Z Arrow Gizmo, Undo/Redo, and M20 Collision Helper
    bool TestM24DecalEditorToolingAndCollisionHelper() {
        using namespace Kite;
        ScopedTempDir temp("kite_m24_c22_decal_editor");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "materials");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        HeadlessImGuiScope imgui;

        // Create flat PBR valid material, valid textured MaterialGraph, and ineligible Fresnel MaterialGraph
        const auto validFlatPath = assets / "materials" / "decal_flat.kiteasset";
        {
            MaterialComponent flatMat{};
            flatMat.SurfaceType = SurfaceType::Opaque;
            flatMat.AlbedoColor = { 0.85f, 0.15f, 0.12f, 0.90f };
            flatMat.Roughness = 0.45f;
            flatMat.Metallic = 0.0f;
            EU_CHECK(SceneHierarchyPanel::SaveMaterialAsset(validFlatPath, flatMat),
                     "Save valid flat decal material");
        }

        const auto albedoTgaPath = assets / "materials" / "decal_albedo.tga";
        {
            std::array<uint8_t, 18 + 4 * 4 * 4> tga{};
            tga[2] = 2u; // Uncompressed true-color
            tga[12] = 4u;
            tga[14] = 4u;
            tga[16] = 32u;
            tga[17] = 0x08u;
            for (size_t i = 18; i < tga.size(); i += 4) {
                tga[i + 0] = 32u;  // B
                tga[i + 1] = 220u; // G
                tga[i + 2] = 48u;  // R
                tga[i + 3] = 255u; // A
            }
            std::ofstream tgaOut(albedoTgaPath, std::ios::binary | std::ios::trunc);
            EU_CHECK(tgaOut.is_open(), "Open decal TGA texture");
            tgaOut.write(reinterpret_cast<const char*>(tga.data()), static_cast<std::streamsize>(tga.size()));
            EU_CHECK(tgaOut.good(), "Write decal TGA texture");
        }

        auto populateFullOutputPins = [](MaterialGraphDocument& doc) {
            if (!doc.Nodes.empty()) {
                if (const auto* def = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
                    def && !def->Signatures.empty()) {
                    doc.Nodes[0].Inputs.clear();
                    for (const auto& pin : def->Signatures.back().Inputs) {
                        doc.Nodes[0].Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
                    }
                }
            }
        };

        const auto validGraphPath = assets / "materials" / "decal_graph_ok.kiteasset";
        {
            MaterialGraphDocument doc = MaterialGraph::Create("DecalGraphOK");
            doc.Identity = 9246202ull;
            doc.SurfaceType = "Opaque";
            populateFullOutputPins(doc);
            MaterialGraphNode uvNode{};
            uvNode.ID = 2u;
            uvNode.Type = "InputUV";
            uvNode.Outputs.push_back({ "uv", MaterialValueType::Float2, {}, {} });
            doc.Nodes.push_back(std::move(uvNode));

            MaterialGraphNode texNode{};
            texNode.ID = 3u;
            texNode.Type = "SampleTexture2D";
            texNode.Properties.push_back({ "texturePath", std::string("materials/decal_albedo.tga"), {} });
            texNode.Properties.push_back({ "colorSpace", std::string("sRGB"), {} });
            texNode.Properties.push_back({ "sampler", std::string("LinearClamp"), {} });
            texNode.Properties.push_back({ "fallback", std::string("White"), {} });
            texNode.Inputs.push_back({ "uv", MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } }, {} });
            texNode.Outputs.push_back({ "rgba", MaterialValueType::Float4, {}, {} });
            texNode.Outputs.push_back({ "rgb", MaterialValueType::Float3, {}, {} });
            texNode.Outputs.push_back({ "a", MaterialValueType::Float, {}, {} });
            doc.Nodes.push_back(std::move(texNode));

            doc.Connections.push_back({ { 2u, "uv" }, { 3u, "uv" }, {} });
            doc.Connections.push_back({ { 3u, "rgb" }, { 1u, "BaseColor" }, {} });
            doc.Connections.push_back({ { 3u, "a" }, { 1u, "Opacity" }, {} });
            MaterialGraphDiagnostic diag{};
            EU_CHECK(MaterialGraph::Save(validGraphPath, doc, &diag),
                     "Save valid decal MaterialGraph: " + diag.Message);
        }

        const auto ineligibleGraphPath = assets / "materials" / "decal_fresnel_bad.kiteasset";
        {
            MaterialGraphDocument badDoc = MaterialGraph::Create("DecalFresnelBad");
            badDoc.Identity = 9246203ull;
            badDoc.SurfaceType = "Opaque";
            populateFullOutputPins(badDoc);
            MaterialGraphNode fr;
            fr.ID = 20u;
            fr.Type = "Fresnel";
            fr.Inputs = {
                { "normal", MaterialValueType::Float3, MaterialValue{ MaterialValueType::Float3, { 0.0f, 0.0f, 1.0f } }, {} },
                { "power", MaterialValueType::Float, MaterialValue{ MaterialValueType::Float, { 3.0f } }, {} }
            };
            fr.Outputs = { { "result", MaterialValueType::Float, {}, {} } };
            badDoc.Nodes.push_back(fr);
            badDoc.Connections.push_back({ { 20u, "result" }, { 1u, "Opacity" }, {} });
            MaterialGraphDiagnostic diag{};
            EU_CHECK(MaterialGraph::Save(ineligibleGraphPath, badDoc, &diag), "Save ineligible decal MaterialGraph");
        }
        AssetManager::Sync();

        auto scene = std::make_shared<Scene>();
        auto physics = std::make_unique<PhysicsScene>();
        SceneTransactionHistory history;

        SceneHierarchyPanel panel(scene.get(), physics.get());
        panel.SetSceneTransactionCallbacks(
            [&](const std::string& label, const std::string& coalesceKey, Entity targetEntity) {
                if (targetEntity) {
                    history.BeginEntityTransaction(*scene, targetEntity, label, coalesceKey, physics.get());
                } else {
                    history.BeginTransaction(*scene, label, coalesceKey, physics.get());
                }
            },
            [&](bool allowCoalesce) {
                history.CommitTransaction(*scene, physics.get(), nullptr, allowCoalesce);
            },
            [&]() {
                history.CancelTransaction();
            });

        // 1. Creation via SceneHierarchyPanel records undoable Decal Volume with Transform + DecalVolumeComponent
        Entity decalEnt = panel.CreateDecalVolume({ 2.0f, 1.5f, -3.0f });
        EU_CHECK(decalEnt && decalEnt.HasComponent<DecalVolumeComponent>() &&
                 panel.GetSelectedEntity() == decalEnt &&
                 history.GetUndoCount() == 1 &&
                 Near(decalEnt.GetComponent<TransformComponent>().Translation.x, 2.0f) &&
                 Near(decalEnt.GetComponent<TransformComponent>().Translation.y, 1.5f) &&
                 Near(decalEnt.GetComponent<TransformComponent>().Translation.z, -3.0f),
                 "C24-06.2: CreateDecalVolume must spawn selected Decal Volume and record 1 undo transaction");
        const UUID decalUUID = decalEnt.GetUUID();

        // 2. M20 Particle collision normal + Physics contact orientation + 3D Wireframe OBB / -Z Arrow Gizmo check
        {
            const DecalSurfaceOrientation degCheck =
                DecalProjectionHelper::OrientToSurfaceHit({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f });
            EU_CHECK(!degCheck.Valid && std::isfinite(degCheck.Rotation.w) && degCheck.BoxExtents.x >= 0.01f,
                     "C24-06.2: Degenerate collision normal must report Valid=false while keeping finite orientation");

            const DecalSurfaceOrientation floorCheck =
                DecalProjectionHelper::OrientToSurfaceHit({ 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.5f, 0.5f, 0.2f });
            EU_CHECK(floorCheck.Valid &&
                     Near(glm::dot(floorCheck.ProjectionDirection, glm::vec3(0.0f, -1.0f, 0.0f)), 1.0f, 1e-4f) &&
                     Near(floorCheck.BoxExtents.z, 0.4f, 1e-4f),
                     "C24-06.2: Floor hit normal (+Y) must aim local -Z straight down (-Y)");

            PhysicsContactEvent contact{};
            contact.ContactPoint = { 3.0f, 4.0f, 5.0f };
            contact.ContactNormal = glm::normalize(glm::vec3(0.0f, 0.6f, 0.8f));
            const DecalSurfaceOrientation physCheck =
                DecalProjectionHelper::OrientFromPhysicsContact(contact, { 0.25f, 0.25f, 0.1f }, 0.05f);
            EU_CHECK(physCheck.Valid &&
                     Near(glm::distance(physCheck.Translation, contact.ContactPoint + contact.ContactNormal * 0.05f), 0.0f, 1e-4f) &&
                     Near(glm::dot(physCheck.ProjectionDirection, -contact.ContactNormal), 1.0f, 1e-4f),
                     "C24-06.2: PhysicsContactEvent helper must orient -Z inward with offset");

            ParticleEvent pEvt{};
            pEvt.Trigger = SubEmitterTrigger::Collision;
            pEvt.WorldPosition = { -1.25f, 0.75f, 4.0f };
            pEvt.WorldNormal = glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f));

            EU_CHECK(history.BeginEntityTransaction(*scene, decalEnt, "Orient Decal via M20 Collision"),
                     "Begin M20 collision orient tx");
            EU_CHECK(DecalProjectionHelper::ApplyParticleCollisionEvent(decalEnt, pEvt, { 0.4f, 0.6f, 0.25f }),
                     "ApplyParticleCollisionEvent failed");
            EU_CHECK(history.CommitTransaction(*scene, physics.get()), "Commit M20 collision orient tx");
            EU_CHECK(history.GetUndoCount() == 2, "M20 collision orient added 2nd undo step");

            const auto& tc = decalEnt.GetComponent<TransformComponent>();
            const auto& dvc = decalEnt.GetComponent<DecalVolumeComponent>();
            EU_CHECK(Near(glm::distance(tc.Translation, pEvt.WorldPosition), 0.0f, 1e-4f) &&
                     Near(dvc.BoxExtents.x, 0.8f, 1e-4f) &&
                     Near(dvc.BoxExtents.y, 1.2f, 1e-4f) &&
                     Near(dvc.BoxExtents.z, 0.5f, 1e-4f),
                     "C24-06.2: ApplyParticleCollisionEvent must set translation and full BoxExtents = 2*halfExtents");

            const glm::mat4 worldMat = scene->GetWorldTransform(decalEnt);
            const DecalWireframeGeometry gizmo =
                DecalProjectionHelper::BuildWireframeOBBAndArrow(worldMat, dvc.BoxExtents);
            EU_CHECK(gizmo.Valid, "BuildWireframeOBBAndArrow must produce valid geometry");
            for (const auto& edge : gizmo.BoxEdges) {
                EU_CHECK(glm::distance(edge.first, edge.second) > 0.1f, "C24-06.2: OBB wireframe edge must have non-zero length");
            }
            const glm::vec3 shaftVec = gizmo.ProjectionShaft.second - gizmo.ProjectionShaft.first;
            const glm::vec3 expectedProjDir = -glm::normalize(pEvt.WorldNormal);
            EU_CHECK(glm::length(shaftVec) > 0.30f &&
                     Near(glm::dot(glm::normalize(shaftVec), expectedProjDir), 1.0f, 1e-4f) &&
                     Near(glm::distance(gizmo.ArrowHead[0].first, gizmo.ProjectionTip), 0.0f, 1e-5f),
                     "C24-06.2: Wireframe gizmo -Z arrow must point directly into M20 hit surface (-hitNormal)");
        }

        // 3. Live ValidateDecalMaterialDiagnostic across missing, flat PBR valid, MaterialGraph valid & ineligible + headless Inspector UI
        {
            auto& dvc = decalEnt.GetComponent<DecalVolumeComponent>();
            std::string msg, code;

            // Missing empty material
            EU_CHECK(!SceneHierarchyPanel::ValidateDecalMaterialDiagnostic(dvc, &msg, &code) &&
                     code == "DECAL_MAT_MISSING",
                     "Empty decal material must report DECAL_MAT_MISSING");

            // Missing nonexistent path
            dvc.MaterialPath = "materials/does_not_exist_m24.kiteasset";
            EU_CHECK(!SceneHierarchyPanel::ValidateDecalMaterialDiagnostic(dvc, &msg, &code) &&
                     code == "DECAL_MAT_MISSING",
                     "Missing decal file must report DECAL_MAT_MISSING");

            // Ineligible procedural Fresnel graph
            dvc.MaterialPath = "materials/decal_fresnel_bad.kiteasset";
            EU_CHECK(!SceneHierarchyPanel::ValidateDecalMaterialDiagnostic(dvc, &msg, &code) &&
                     code == "DECAL_MAT_PROCEDURAL_NODE",
                     "Procedural Fresnel decal graph must report DECAL_MAT_PROCEDURAL_NODE");

            // Render headless Inspector while ineligible -> populates live BindingDiagnostic
            for (int f = 0; f < 2; ++f) {
                ImGui::NewFrame();
                bool hOpen = true, pOpen = true;
                panel.OnImGuiRender(&hOpen, &pOpen);
                ImGui::EndFrame();
            }
            EU_CHECK(dvc.BindingDiagnostic.find("DECAL_MAT_PROCEDURAL_NODE") != std::string::npos,
                     "Headless Inspector must publish live DECAL_MAT_PROCEDURAL_NODE diagnostic on component");

            // Valid MaterialGraph asset -> eligible, clears BindingDiagnostic on Inspector render
            dvc.MaterialPath = "materials/decal_graph_ok.kiteasset";
            EU_CHECK(SceneHierarchyPanel::ValidateDecalMaterialDiagnostic(dvc, &msg, &code) &&
                     code.empty() && msg.find("MaterialGraph") != std::string::npos,
                     "Valid decal MaterialGraph must pass ValidateDecalMaterialDiagnostic");
            ImGui::NewFrame();
            {
                bool hOpen = true, pOpen = true;
                panel.OnImGuiRender(&hOpen, &pOpen);
            }
            ImGui::EndFrame();
            EU_CHECK(dvc.BindingDiagnostic.empty(),
                     "Valid MaterialGraph must clear BindingDiagnostic in Inspector");

            // Valid Flat PBR asset in an Undoable transaction
            EU_CHECK(history.BeginEntityTransaction(*scene, decalEnt, "Edit Decal Properties"),
                     "Begin edit decal properties tx");
            dvc.MaterialPath = "materials/decal_flat.kiteasset";
            dvc.Priority = 7;
            dvc.ChannelMask = DecalChannelMask::BaseColor | DecalChannelMask::Normal;
            dvc.NormalBlendMode = DecalNormalBlendMode::LinearBlend;
            dvc.Opacity = 0.72f;
            EU_CHECK(history.CommitTransaction(*scene, physics.get()), "Commit edit decal properties tx");
            EU_CHECK(SceneHierarchyPanel::ValidateDecalMaterialDiagnostic(dvc, &msg, &code) &&
                     code.empty() && msg.find("Flat PBR") != std::string::npos,
                     "Valid Flat PBR decal asset must pass ValidateDecalMaterialDiagnostic");
        }

        // 4. Undo / Redo round-trip across Property Edit -> M20 Orientation -> Creation
        EU_CHECK(history.GetUndoCount() == 3, "Expected 3 undo steps (Create, M20 Orient, Property Edit)");

        EU_CHECK(history.Undo(*scene, physics.get()), "Undo property edit");
        {
            const auto& dvc = scene->GetEntityByUUID(decalUUID).GetComponent<DecalVolumeComponent>();
            EU_CHECK(dvc.Priority == 0 && dvc.MaterialPath == "materials/decal_graph_ok.kiteasset" &&
                     dvc.NormalBlendMode == DecalNormalBlendMode::ReorientedNormalMapping &&
                     Near(dvc.Opacity, 1.0f),
                     "Undo 1 must restore prior DecalVolumeComponent properties");
        }

        EU_CHECK(history.Undo(*scene, physics.get()), "Undo M20 collision orient");
        {
            Entity e = scene->GetEntityByUUID(decalUUID);
            EU_CHECK(Near(e.GetComponent<TransformComponent>().Translation.x, 2.0f) &&
                     Near(e.GetComponent<TransformComponent>().Translation.z, -3.0f) &&
                     Near(e.GetComponent<DecalVolumeComponent>().BoxExtents.x, 1.0f),
                     "Undo 2 must restore original spawn transform & box extents");
        }

        EU_CHECK(history.Undo(*scene, physics.get()) && !scene->GetEntityByUUID(decalUUID),
                 "Undo 3 must remove created Decal Volume entity");

        // Redo all 3 steps cleanly
        EU_CHECK(history.Redo(*scene, physics.get()) && scene->GetEntityByUUID(decalUUID),
                 "Redo 1 must restore Decal Volume entity");
        EU_CHECK(history.Redo(*scene, physics.get()), "Redo 2 must restore M20 collision hit pose");
        EU_CHECK(Near(scene->GetEntityByUUID(decalUUID).GetComponent<TransformComponent>().Translation.x, -1.25f) &&
                 Near(scene->GetEntityByUUID(decalUUID).GetComponent<DecalVolumeComponent>().BoxExtents.z, 0.5f),
                 "Redo 2 verified M20 collision pose & extents");
        EU_CHECK(history.Redo(*scene, physics.get()), "Redo 3 must restore edited decal material & priority");
        {
            const auto& dvc = scene->GetEntityByUUID(decalUUID).GetComponent<DecalVolumeComponent>();
            EU_CHECK(dvc.MaterialPath == "materials/decal_flat.kiteasset" &&
                     dvc.Priority == 7 &&
                     dvc.NormalBlendMode == DecalNormalBlendMode::LinearBlend &&
                     Near(dvc.Opacity, 0.72f),
                     "Redo 3 verified edited DecalVolumeComponent state");
        }
        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();
    Kite::JobSystem::Init();
    Kite::PhysicsEngine::Init();

    bool ok = true;
    ok &= TestEditorPanelsAndPilotCameraAndPlayIsolation();
    ok &= TestM24DecalEditorToolingAndCollisionHelper();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "EditorSceneUndoTests FAILED\n";
        return 1;
    }
    std::cout << "EditorSceneUndoTests PASSED\n";
    return 0;
}
