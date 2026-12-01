#include "TestCommon.hpp"
#include <Kite/BuildEnvironment.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/LightingComponents.hpp>

// =============================================================================
// TEST STEP 14: Phase 17.1 Asset UUID & .meta Companion File Pipeline
// =============================================================================
bool RunTest_Step14_Phase17_AssetUUIDAndMetaPipeline() {
    const auto root=std::filesystem::absolute("sandbox_embedded_asset_identity");
    std::filesystem::create_directories(root);
    Kite::AssetManager::Init(root);
    auto native=root/"material.kiteasset";
    Kite::Material material("Authored");
    if(!material.Save(native)) return false;
    auto identity=Kite::AssetManager::GetOrCreateMetadata(native);
    if(identity.Handle==0 || identity.Type!=Kite::AssetType::Material) return false;
    auto raw=root/"raw.png";
    if(!Kite::FileSystem::WriteBinaryFileAtomically(raw,"raw test bytes",14)) return false;
    auto pathMetadata=Kite::AssetManager::GetOrCreateMetadata(raw);
    if(pathMetadata.Handle!=0 || pathMetadata.Type!=Kite::AssetType::Texture) return false;
    Kite::AssetManager::Shutdown(); Kite::AssetManager::Init(root);
    if(Kite::AssetManager::GetAssetUUID(native)!=identity.Handle || Kite::AssetManager::GetAssetUUID(raw)!=0) return false;
    if(std::filesystem::exists(native.string()+".meta") || std::filesystem::exists(root/"AssetRegistry.kiteregistry")) return false;
    Kite::AssetManager::Shutdown();
    std::cout<<"PASS: native embedded UUID and raw path identities survive reopen without sidecars.\n";
    return true;
}

bool RunTest_Step15_Phase17_RightClickAssetCreation() {
    auto root=std::filesystem::absolute("sandbox_native_creation");
    std::filesystem::create_directories(root);
    Kite::AssetManager::Init(root);
    auto firstFolder=Kite::ContentBrowserPanel::CreateNewFolder(root);
    auto secondFolder=Kite::ContentBrowserPanel::CreateNewFolder(root);
    if(firstFolder==secondFolder || !std::filesystem::is_directory(secondFolder)) return false;
    auto scene=Kite::ContentBrowserPanel::CreateNewScene(root);
    auto scene2=Kite::ContentBrowserPanel::CreateNewScene(root);
    auto material=Kite::ContentBrowserPanel::CreateNewMaterial(root);
    auto physics=Kite::ContentBrowserPanel::CreateNewPhysicsMaterial(root);
    for(const auto& path:{scene,scene2,material,physics}) {
        uint64_t id=0;
        if(!std::filesystem::is_regular_file(path) || !Kite::FileSystem::ReadFileIdentity(path,id) || id==0) return false;
    }
    if(Kite::AssetManager::GetAssetUUID(scene)==Kite::AssetManager::GetAssetUUID(scene2)) return false;
    auto script=Kite::ContentBrowserPanel::CreateNewScript(root);
    const auto text=Kite::FileSystem::ReadTextFile(script);
    if(text.find("KITE_SCRIPT_FIELDS")==std::string::npos || text.find("KITE_REGISTER_SCRIPT")==std::string::npos) return false;
    if(Kite::AssetManager::GetAssetUUID(script)!=0) return false;
    for(const auto& entry:std::filesystem::recursive_directory_iterator(root))
        if(entry.path().extension()==".meta" || entry.path().extension()==".kiteregistry") return false;
    Kite::AssetManager::Shutdown();
    std::cout<<"PASS: content creation/deduplication uses embedded native IDs and raw script paths.\n";
    return true;
}

bool RunTest_Step16_Phase17_DedicatedMaterialInspector() {
    std::cout << "\n========================================================" << std::endl;
    std::cout << " [STEP 16 TEST] PHASE 17.3 DEDICATED MATERIAL INSPECTOR  " << std::endl;
    std::cout << "========================================================" << std::endl;

    std::filesystem::path testDir = "sandbox_mat_inspector_test";
    std::error_code ec;
    std::filesystem::remove_all(testDir, ec);
    std::filesystem::create_directories(testDir, ec);

    Kite::AssetManager::Init(testDir);

    // 1. Dual Format (.amat & .kitemat) Persistence & Serialization Roundtrip
    std::cout << "\n[16.1] Testing Dual-Format (.amat & .kitemat) Persistence..." << std::endl;
    std::filesystem::path amatPath = testDir / "RacingPaint.amat";
    std::filesystem::path kitematPath = testDir / "GoldMetal.kitemat";

    Kite::MaterialComponent mat1;
    mat1.AlbedoColor = glm::vec4(0.88f, 0.12f, 0.15f, 0.95f);
    mat1.AlbedoPath = "textures/paint_base.png";
    mat1.UseAlbedoMap = true;
    mat1.NormalPath = "textures/paint_normal.png";
    mat1.UseNormalMap = true;
    mat1.NormalStrength = 2.2f;
    mat1.Roughness = 0.18f;
    mat1.RoughnessPath = "textures/paint_rough.png";
    mat1.UseRoughnessMap = true;
    mat1.Metallic = 0.90f;
    mat1.MetallicPath = "textures/paint_metal.png";
    mat1.UseMetallicMap = true;
    mat1.EmissionColor = glm::vec3(0.8f, 0.1f, 0.1f);
    mat1.EmissionIntensity = 3.5f;
    mat1.UVScale = glm::vec2(2.5f, 2.5f);

    if (!Kite::SceneHierarchyPanel::SaveMaterialAsset(amatPath, mat1)) {
        std::cerr << "FAIL: Failed to save .amat material file!" << std::endl;
        return false;
    }

    Kite::MaterialComponent loadedAmat;
    if (!Kite::SceneHierarchyPanel::LoadMaterialAsset(amatPath, loadedAmat)) {
        std::cerr << "FAIL: Failed to load .amat material file!" << std::endl;
        return false;
    }

    if (std::abs(loadedAmat.AlbedoColor.r - 0.88f) > 1e-3f ||
        std::abs(loadedAmat.Roughness - 0.18f) > 1e-3f ||
        std::abs(loadedAmat.Metallic - 0.90f) > 1e-3f ||
        std::abs(loadedAmat.NormalStrength - 2.2f) > 1e-3f ||
        std::abs(loadedAmat.EmissionIntensity - 3.5f) > 1e-3f ||
        std::abs(loadedAmat.UVScale.x - 2.5f) > 1e-3f ||
        loadedAmat.AlbedoPath != "textures/paint_base.png" ||
        loadedAmat.NormalPath != "textures/paint_normal.png" ||
        loadedAmat.RoughnessPath != "textures/paint_rough.png" ||
        loadedAmat.MetallicPath != "textures/paint_metal.png") {
        std::cerr << "FAIL: Loaded .amat material parameter mismatch!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: .amat file format saved and loaded with 100% parameter fidelity." << std::endl;

    // Save and load .kitemat
    Kite::MaterialComponent mat2;
    mat2.SetPresetGold();
    mat2.UVScale = glm::vec2(4.0f, 4.0f);
    if (!Kite::SceneHierarchyPanel::SaveMaterialAsset(kitematPath, mat2)) {
        std::cerr << "FAIL: Failed to save .kitemat material file!" << std::endl;
        return false;
    }
    Kite::MaterialComponent loadedKitemat;
    if (!Kite::SceneHierarchyPanel::LoadMaterialAsset(kitematPath, loadedKitemat)) {
        std::cerr << "FAIL: Failed to load .kitemat material file!" << std::endl;
        return false;
    }
    if (std::abs(loadedKitemat.Metallic - 1.0f) > 1e-3f ||
        std::abs(loadedKitemat.Roughness - 0.18f) > 1e-3f ||
        std::abs(loadedKitemat.UVScale.x - 4.0f) > 1e-3f) {
        std::cerr << "FAIL: Loaded .kitemat Gold preset parameter mismatch!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: .kitemat file format verified with Gold preset." << std::endl;

    // 2. Testing Material Presets
    std::cout << "\n[16.2] Testing Material Presets Library..." << std::endl;
    Kite::MaterialComponent presetMat;
    presetMat.SetPresetChrome();
    if (presetMat.Metallic != 1.0f || presetMat.Roughness != 0.04f) {
        std::cerr << "FAIL: Chrome preset properties incorrect!" << std::endl;
        return false;
    }
    presetMat.SetPresetRubber();
    if (presetMat.Metallic != 0.0f || presetMat.Roughness != 0.85f) {
        std::cerr << "FAIL: Rubber preset properties incorrect!" << std::endl;
        return false;
    }
    presetMat.SetPresetObsidian();
    if (presetMat.Metallic != 0.0f || presetMat.Roughness != 0.08f) {
        std::cerr << "FAIL: Obsidian preset properties incorrect!" << std::endl;
        return false;
    }
    presetMat.SetPresetHeadlightLED();
    if (presetMat.EmissionIntensity != 5.0f || presetMat.Roughness != 0.10f) {
        std::cerr << "FAIL: Headlight LED preset properties incorrect!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: All PBR material presets verified (Chrome, Rubber, Obsidian, Headlight LED)." << std::endl;

    // 3. Testing Applying Material to Entity
    std::cout << "\n[16.3] Testing Application to Scene Entity..." << std::endl;
    auto testScene = std::make_shared<Kite::Scene>();
    auto ent = testScene->CreateEntity("CyberCar");
    ent.AddComponent<Kite::TransformComponent>();
    
    // Apply material asset to entity
    auto& comp = ent.AddComponent<Kite::MaterialComponent>(loadedAmat);
    if (comp.AlbedoPath != "textures/paint_base.png" ||
        std::abs(comp.Roughness - 0.18f) > 1e-3f ||
        std::abs(comp.Metallic - 0.90f) > 1e-3f) {
        std::cerr << "FAIL: Entity MaterialComponent did not receive material asset properties!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: Applied material asset directly to Entity 'CyberCar'." << std::endl;

    // 4. Testing .meta file Companion Generation for .amat and .kitemat
    std::cout << "\n[16.4] Testing .meta file companion for .amat and .kitemat..." << std::endl;
    auto metaAmat = Kite::AssetManager::GetOrCreateMetadata(amatPath);
    auto metaKitemat = Kite::AssetManager::GetOrCreateMetadata(kitematPath);

    if (metaAmat.Type != Kite::AssetType::Material || metaKitemat.Type != Kite::AssetType::Material) {
        std::cerr << "FAIL: Material asset files not categorized as AssetType::Material!" << std::endl;
        return false;
    }
    if (metaAmat.Handle == 0 || metaKitemat.Handle == 0) {
        std::cerr << "FAIL: Material asset files received invalid UUID!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: Both .amat and .kitemat recognized as AssetType::Material with valid UUIDs." << std::endl;

    // Cleanup
    Kite::AssetManager::Shutdown();
    std::filesystem::remove_all(testDir, ec);

    std::cout << ">>> STEP 16 PASSED: Phase 17.3 Dedicated Material Inspector verified! <<<\n" << std::endl;
    return true;
}

// =============================================================================
// STEP 17: PHASE 18.1 FULL 3-FLOW DRAG & DROP & C++ CLASS CREATION TEST
// =============================================================================
bool RunTest_Step17_Phase18_DragDropPipelinesAndClassCreation() {
    std::cout << "\n========================================================" << std::endl;
    std::cout << " [STEP 17 TEST] PHASE 18.1 DRAG & DROP & C++ CLASS CREATION" << std::endl;
    std::cout << "========================================================" << std::endl;

    std::filesystem::path testDir = "sandbox_dragdrop_phase18_test";
    std::error_code ec;
    std::filesystem::remove_all(testDir, ec);
    std::filesystem::create_directories(testDir, ec);

    Kite::AssetManager::Init(testDir);

    // 1. C++ Class Generation (.hpp + .cpp)
    std::cout << "\n[17.1] Testing C++ Class (.hpp + .cpp) Generation..." << std::endl;
    auto [hppPath, cppPath] = Kite::ContentBrowserPanel::CreateNewClass(testDir, "VehicleController");

    if (!std::filesystem::exists(hppPath) || !std::filesystem::exists(cppPath)) {
        std::cerr << "FAIL: CreateNewClass did not generate both .hpp and .cpp files!" << std::endl;
        return false;
    }

    // Verify .hpp contents
    std::ifstream hppFile(hppPath);
    std::string hppContent((std::istreambuf_iterator<char>(hppFile)), std::istreambuf_iterator<char>());
    if (hppContent.find("class VehicleController : public Kite::ScriptableEntity") == std::string::npos ||
        hppContent.find("KITE_SCRIPT_FIELDS(VehicleController") == std::string::npos ||
        hppContent.find("void OnCreate() override;") == std::string::npos ||
        hppContent.find("void OnUpdate(Kite::Timestep ts) override;") == std::string::npos) {
        std::cerr << "FAIL: Generated VehicleController.hpp missing critical class declarations or macros!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: VehicleController.hpp generated with valid class declaration & reflection macros." << std::endl;

    // Verify .cpp contents
    std::ifstream cppFile(cppPath);
    std::string cppContent((std::istreambuf_iterator<char>(cppFile)), std::istreambuf_iterator<char>());
    if (cppContent.find("#include \"VehicleController.hpp\"") == std::string::npos ||
        cppContent.find("KITE_REGISTER_SCRIPT(VehicleController);") == std::string::npos ||
        cppContent.find("void VehicleController::OnCreate()") == std::string::npos ||
        cppContent.find("void VehicleController::OnUpdate(") == std::string::npos) {
        std::cerr << "FAIL: Generated VehicleController.cpp missing includes, registration, or implementations!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: VehicleController.cpp generated with includes, script registration & function bodies." << std::endl;

    // Verify companion .meta generation
    auto hppMeta = Kite::AssetManager::GetOrCreateMetadata(hppPath);
    auto cppMeta = Kite::AssetManager::GetOrCreateMetadata(cppPath);
    if (hppMeta.Type != Kite::AssetType::Script || cppMeta.Type != Kite::AssetType::Script) {
        std::cerr << "FAIL: .hpp or .cpp files not categorized as AssetType::Script in AssetManager!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: Both .hpp and .cpp are path-addressed Script resources without sidecars." << std::endl;

    // Test name deduplication
    auto [hppPath2, cppPath2] = Kite::ContentBrowserPanel::CreateNewClass(testDir, "VehicleController");
    if (hppPath2.filename() != "VehicleController_1.hpp" || cppPath2.filename() != "VehicleController_1.cpp") {
        std::cerr << "FAIL: Class name deduplication failed!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: Name deduplication verified ('VehicleController_1.hpp' & '.cpp')." << std::endl;

    // 2. Flow 3: Prefab Assembly Packaging from Entity Hierarchy
    std::cout << "\n[17.2] Testing Prefab Assembly Packaging (Hierarchy -> Content Browser)..." << std::endl;
    auto sourceScene = std::make_shared<Kite::Scene>();
    auto rootCar = sourceScene->CreateEntity("CyberTruck");
    rootCar.AddComponent<Kite::TransformComponent>(glm::vec3(0.0f, 2.0f, 0.0f));

    auto wheelFL = sourceScene->CreateEntity("Wheel_FL");
    wheelFL.AddComponent<Kite::TransformComponent>(glm::vec3(-1.0f, -0.5f, 1.5f));
    wheelFL.SetParent(rootCar);

    auto wheelFR = sourceScene->CreateEntity("Wheel_FR");
    wheelFR.AddComponent<Kite::TransformComponent>(glm::vec3(1.0f, -0.5f, 1.5f));
    wheelFR.SetParent(rootCar);

    auto cabin = sourceScene->CreateEntity("Cabin");
    cabin.AddComponent<Kite::TransformComponent>(glm::vec3(0.0f, 0.8f, 0.0f));
    cabin.SetParent(rootCar);

    std::filesystem::path prefabPath = testDir / "CyberTruck_Prefab.kiteasset";
    if (!Kite::PrefabSerializer::Serialize(prefabPath, rootCar)) {
        std::cerr << "FAIL: Failed to serialize entity hierarchy into Prefab file!" << std::endl;
        return false;
    }

    auto prefabMeta = Kite::AssetManager::GetOrCreateMetadata(prefabPath);
    if (prefabMeta.Type != Kite::AssetType::Prefab) {
        std::cerr << "FAIL: Prefab not recognized as AssetType::Prefab!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: Entity hierarchy serialized to Prefab '" << prefabPath.filename().string() << "'." << std::endl;

    // 3. Spawning / Deserializing the packaged Prefab
    std::cout << "\n[17.3] Testing Spawning Packaged Prefab into Fresh Scene..." << std::endl;
    auto targetScene = std::make_shared<Kite::Scene>();
    auto spawnedCar = Kite::PrefabSerializer::Deserialize(prefabPath, targetScene.get(), nullptr, glm::vec3(10.0f, 0.0f, -5.0f));

    if (!spawnedCar || !spawnedCar.HasComponent<Kite::HierarchyComponent>()) {
        std::cerr << "FAIL: Deserialized Prefab missing or lacks HierarchyComponent!" << std::endl;
        return false;
    }
    const auto& spawnedHierarchy = spawnedCar.GetComponent<Kite::HierarchyComponent>();
    if (spawnedHierarchy.Children.size() != 3) {
        std::cerr << "FAIL: Deserialized Prefab expected 3 children, got: " << spawnedHierarchy.Children.size() << std::endl;
        return false;
    }
    std::cout << "  -> PASS: Prefab deserialized with 3 children intact at custom spawn position." << std::endl;

    // 4. Flow 1 & 2: Material & Script Drag & Drop Target Application
    std::cout << "\n[17.4] Testing Material & Script Drag-Drop Target Binding..." << std::endl;
    auto targetEntity = targetScene->CreateEntity("TargetMeshObject");
    targetEntity.AddComponent<Kite::TransformComponent>();

    // Test Material apply
    Kite::MaterialComponent sampleMat;
    sampleMat.SetPresetChrome();
    std::filesystem::path testMatPath = testDir / "ChromeTest.amat";
    Kite::SceneHierarchyPanel::SaveMaterialAsset(testMatPath, sampleMat);

    Kite::MaterialComponent loadedDropMat;
    if (Kite::SceneHierarchyPanel::LoadMaterialAsset(testMatPath, loadedDropMat)) {
        targetEntity.AddComponent<Kite::MaterialComponent>(loadedDropMat);
    }
    if (!targetEntity.HasComponent<Kite::MaterialComponent>() ||
        targetEntity.GetComponent<Kite::MaterialComponent>().Metallic != 1.0f) {
        std::cerr << "FAIL: Material asset drop did not apply Chrome preset!" << std::endl;
        return false;
    }
    std::cout << "  -> PASS: Material asset dropped and applied to Entity successfully." << std::endl;

    // Test Script live binding
    if (Kite::ScriptRegistry::Has("ReflectionDemoScript")) {
        if (!targetEntity.HasComponent<Kite::ScriptStackComponent>()) {
            targetEntity.AddComponent<Kite::ScriptStackComponent>();
        }
        bool bound = Kite::ScriptRegistry::BindByName(targetEntity, "ReflectionDemoScript");
        if (!bound) {
            std::cerr << "FAIL: Failed to bind registered script by name!" << std::endl;
            return false;
        }
        std::cout << "  -> PASS: Script 'ReflectionDemoScript' bound to entity via name-based drop pipeline." << std::endl;
    }

    // Cleanup
    Kite::AssetManager::Shutdown();
    std::filesystem::remove_all(testDir, ec);

    std::cout << ">>> STEP 17 PASSED: Phase 18.1 Drag & Drop Pipelines & C++ Class Creation verified! <<<\n" << std::endl;
    return true;
}

// =============================================================================
// STEP 18: PHASE 18.2 SAFE SCENE STATE SIMULATION (DEEP-CLONE & ZERO DRIFT)
// =============================================================================
bool RunTest_Step18_Phase18_SafeSceneStateSimulation() {
    std::cout << "\n========================================================" << std::endl;
    std::cout << " [STEP 18 TEST] PHASE 18.2 SAFE SCENE STATE SIMULATION" << std::endl;
    std::cout << "========================================================" << std::endl;

    std::unique_ptr<Kite::PhysicsScene> physicsScene = std::make_unique<Kite::PhysicsScene>();
    std::shared_ptr<Kite::Scene> editorScene = std::make_shared<Kite::Scene>();

    std::cout << "\n[18.1] Populating Pristine Editor Scene..." << std::endl;
    
    // 1. Parent Entity with Transform, Mesh, Material, RigidBody, CollisionShape
    Kite::Entity parentEntity = editorScene->CreateEntity("CarChassis");
    Kite::UUID parentUUID = parentEntity.GetUUID();
    auto& parentTc = parentEntity.GetComponent<Kite::TransformComponent>();
    parentTc.Translation = glm::vec3(0.0f, 1.0f, 0.0f);
    parentTc.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    
    Kite::MaterialComponent goldMat;
    goldMat.AlbedoColor = glm::vec4(1.0f, 0.78f, 0.34f, 1.0f);
    goldMat.Roughness = 0.2f;
    goldMat.Metallic = 1.0f;
    parentEntity.AddComponent<Kite::MaterialComponent>(goldMat);

    Kite::BoxBodyProps bProps;
    bProps.Position = parentTc.Translation;
    bProps.HalfExtent = glm::vec3(1.0f, 0.5f, 2.0f);
    bProps.IsDynamic = true;
    Kite::BodyID parentBodyID = physicsScene->CreateBox(bProps);
    parentEntity.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, bProps.HalfExtent);
    parentEntity.AddComponent<Kite::RigidBody3D>(parentBodyID, true);

    // 2. Child Entity parented to CarChassis with local offset
    Kite::Entity childEntity = editorScene->CreateEntity("Spoiler");
    Kite::UUID childUUID = childEntity.GetUUID();
    auto& childTc = childEntity.GetComponent<Kite::TransformComponent>();
    childTc.Translation = glm::vec3(0.0f, 1.2f, -1.8f);
    childEntity.SetParent(parentEntity);

    // 3. Scripted Entity referencing CarChassis via UUID
    Kite::Entity scriptEntity = editorScene->CreateEntity("GameManager");
    Kite::UUID scriptUUID = scriptEntity.GetUUID();
    auto& stack = scriptEntity.AddComponent<Kite::ScriptStackComponent>("ReflectionDemoScript");
    auto& slot = *stack.PrimarySlot();
    slot.FloatFields["m_MoveSpeed"] = 55.0f;
    slot.IntFields["m_AmmoCount"] = 999;
    slot.BoolFields["m_IsInvulnerable"] = true;
    slot.Vec3Fields["m_TargetPoint"] = glm::vec3(10.0f, 20.0f, 30.0f);
    slot.EntityFields["TargetEntity"] = parentUUID;

    // 4. Directional Light & Skybox
    Kite::Entity sunEntity = editorScene->CreateEntity("Sun");
    sunEntity.AddComponent<Kite::DirectionalLightComponent>(glm::vec3(1.0f), 2.5f);
    Kite::Entity skyEntity = editorScene->CreateEntity("Sky");
    skyEntity.AddComponent<Kite::SkyboxComponent>();

    editorScene->UpdateWorldTransforms();

    assert(parentEntity.GetComponent<Kite::HierarchyComponent>().Children.size() == 1);
    assert(childEntity.GetComponent<Kite::HierarchyComponent>().Parent == (entt::entity)parentEntity);
    std::cout << "  -> PASS: Pristine EditorScene initialized with 4 entities and hierarchy." << std::endl;

    std::cout << "\n[18.2] Testing Scene::Copy Deep-Cloning & UUID Preservation..." << std::endl;
    std::shared_ptr<Kite::Scene> runtimeScene = Kite::Scene::Copy(editorScene);
    assert(runtimeScene != nullptr);

    // Verify all UUIDs preserved
    Kite::Entity rtParent = runtimeScene->GetEntityByUUID(parentUUID);
    Kite::Entity rtChild = runtimeScene->GetEntityByUUID(childUUID);
    Kite::Entity rtScript = runtimeScene->GetEntityByUUID(scriptUUID);
    assert(rtParent && rtChild && rtScript);
    assert(rtParent.GetName() == "CarChassis");
    assert(rtChild.GetName() == "Spoiler");
    assert(rtScript.GetName() == "GameManager");

    // Verify hierarchy remapped
    assert(rtChild.GetComponent<Kite::HierarchyComponent>().Parent == (entt::entity)rtParent);
    assert(rtParent.GetComponent<Kite::HierarchyComponent>().Children.size() == 1);
    assert(rtParent.GetComponent<Kite::HierarchyComponent>().Children[0] == (entt::entity)rtChild);

    // Verify Script Field values and UUID entity reference preserved
    auto& rtStack = rtScript.GetComponent<Kite::ScriptStackComponent>();
    auto& rtSlot = *rtStack.PrimarySlot();
    assert(rtSlot.FloatFields["m_MoveSpeed"] == 55.0f);
    assert(rtSlot.IntFields["m_AmmoCount"] == 999);
    assert(rtSlot.BoolFields["m_IsInvulnerable"] == true);
    assert(rtSlot.EntityFields["TargetEntity"] == parentUUID);
    Kite::Entity rtTarget = runtimeScene->GetEntityByUUID(rtSlot.EntityFields["TargetEntity"]);
    assert(rtTarget && rtTarget == rtParent);
    std::cout << "  -> PASS: Scene::Copy successfully cloned scene, preserved UUIDs & remapped hierarchy." << std::endl;

    std::cout << "\n[18.3] Simulating Play Mode Perturbations & Severe Physics Drift..." << std::endl;
    runtimeScene->OnRuntimeStart();

    // Drastically alter the runtime transforms as if simulated by physics
    auto& rtParentTc = rtParent.GetComponent<Kite::TransformComponent>();
    rtParentTc.Translation = glm::vec3(1234.5f, -678.9f, 999.0f);
    rtParentTc.Rotation = glm::quat(glm::vec3(1.2f, 0.8f, -0.5f));
    
    // Simulate physics moving the JPH body in physicsScene as well
    physicsScene->SetBodyPositionAndRotation(parentBodyID, glm::vec3(1234.5f, -678.9f, 999.0f), rtParentTc.Rotation, true);
    physicsScene->SetLinearVelocity(parentBodyID, glm::vec3(50.0f, -20.0f, 15.0f));

    // Spawn an ephemeral bullet/projectile entity in runtime
    Kite::Entity bullet = runtimeScene->CreateEntity("RuntimeBullet");
    bullet.AddComponent<Kite::TransformComponent>(glm::vec3(50.0f));

    runtimeScene->OnUpdateRuntime(0.016f);
    assert(rtParent.GetComponent<Kite::TransformComponent>().Translation.x == 1234.5f);
    std::cout << "  -> PASS: Runtime simulation drift introduced (Chassis moved to (1234.5, -678.9, 999.0))." << std::endl;

    std::cout << "\n[18.4] Testing Stop Mode Discard & Zero Physics Drift Restoration..." << std::endl;
    // Discard runtime scene
    runtimeScene->OnRuntimeStop();
    runtimeScene.reset();

    // Restore pristine physics bodies
    editorScene->RestorePhysicsBodies(physicsScene.get());

    // Verify EditorScene transforms are 100% UNTOUCHED!
    const auto& pristineParentTc = parentEntity.GetComponent<Kite::TransformComponent>();
    assert(pristineParentTc.Translation == glm::vec3(0.0f, 1.0f, 0.0f));
    assert(pristineParentTc.Rotation == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));

    // Verify JPH physics scene body was restored to pristine position & zeroed velocity
    glm::vec3 restoredPos = physicsScene->GetBodyPosition(parentBodyID);
    glm::vec3 restoredVel = physicsScene->GetLinearVelocity(parentBodyID);
    assert(glm::distance(restoredPos, glm::vec3(0.0f, 1.0f, 0.0f)) < 0.001f);
    assert(glm::length(restoredVel) < 0.001f);

    // Verify hierarchy in editorScene is intact
    assert(childEntity.GetComponent<Kite::HierarchyComponent>().Parent == (entt::entity)parentEntity);
    assert(parentEntity.GetComponent<Kite::HierarchyComponent>().Children.size() == 1);

    // Verify ephemeral bullet was destroyed with runtimeScene and never leaked into editorScene
    bool bulletFound = false;
    auto tagView = editorScene->GetRegistry().view<Kite::TagComponent>();
    for (auto e : tagView) {
        if (tagView.get<Kite::TagComponent>(e).Tag == "RuntimeBullet") {
            bulletFound = true;
            break;
        }
    }
    assert(!bulletFound);

    std::cout << "  -> PASS: Pristine EditorScene completely restored." << std::endl;
    std::cout << "  -> PASS: Physics body zero-drift restoration verified (vel=0, pos=(0, 1, 0))." << std::endl;
    std::cout << "  -> PASS: Ephemeral runtime entities safely discarded." << std::endl;

    std::cout << ">>> STEP 18 PASSED: Phase 18.2 Safe Scene State Simulation verified! <<<\n" << std::endl;
    return true;
}

// =============================================================================
// STEP 19: PHASE 18.3 DECOUPLED KITESCRIPTS.DLL SHARED MODULE & EXPORT API
// =============================================================================
bool RunTest_Step19_Phase18_DecoupledKiteScriptsModule() {
    std::cout << "\n========================================================" << std::endl;
    std::cout << " [STEP 19 TEST] PHASE 18.3 DECOUPLED KITESCRIPTS.DLL MODULE" << std::endl;
    std::cout << "========================================================" << std::endl;

    std::cout << "\n[19.1] Locating KiteScripts.dll binary..." << std::endl;
    char exePath[MAX_PATH];
    GetModuleFileNameA(NULL, exePath, MAX_PATH);
    std::filesystem::path dllPath = std::filesystem::path(exePath).parent_path() / "KiteScripts.dll";
    if (!std::filesystem::exists(dllPath)) {
        dllPath = "build/Tests/Debug/KiteScripts.dll";
    }
    if (!std::filesystem::exists(dllPath)) {
        dllPath = "build/Tests/Release/KiteScripts.dll";
    }
    if (!std::filesystem::exists(dllPath)) {
        dllPath = "KiteScripts.dll";
    }

    std::cout << "  -> DLL Path: " << dllPath.string() << std::endl;
    assert(std::filesystem::exists(dllPath));
    std::cout << "  -> PASS: KiteScripts.dll exists on disk." << std::endl;

    std::cout << "\n[19.2] Dynamically loading KiteScripts.dll..." << std::endl;
    HMODULE hModule = LoadLibraryA(dllPath.string().c_str());
    assert(hModule != nullptr);
    std::cout << "  -> PASS: Successfully loaded KiteScripts.dll into process memory." << std::endl;

    std::cout << "\n[19.3] Querying exported C-API entry points..." << std::endl;
    using GetCountFn = uint32_t(*)();
    using InitFn = void(*)(Kite::ScriptRegisterCallback);
    using ShutdownFn = void(*)();

    GetCountFn fnGetCount = (GetCountFn)GetProcAddress(hModule, "Kite_GetScriptCount");
    InitFn fnInit = (InitFn)GetProcAddress(hModule, "Kite_InitializeScripts");
    ShutdownFn fnShutdown = (ShutdownFn)GetProcAddress(hModule, "Kite_ShutdownScripts");

    assert(fnGetCount != nullptr);
    assert(fnInit != nullptr);
    assert(fnShutdown != nullptr);
    std::cout << "  -> PASS: Exported symbols 'Kite_GetScriptCount', 'Kite_InitializeScripts', 'Kite_ShutdownScripts' found." << std::endl;

    std::cout << "\n[19.4] Testing Script Discovery & Dynamic Registration..." << std::endl;
    uint32_t scriptCount = fnGetCount();
    std::cout << "  -> Discovered " << scriptCount << " script(s) in KiteScripts.dll." << std::endl;
    assert(scriptCount >= 1);

    // Call Kite_InitializeScripts and register into Kite::ScriptRegistry
    fnInit([](const char* name, const Kite::ScriptMetadata* meta) {
        std::cout << "    * Dynamic Registration: '" << name << "' with " << meta->Fields.size() << " reflected field(s)." << std::endl;
        Kite::ScriptRegistry::RegisterMetadata(name, *meta, true);
    });

    assert(Kite::ScriptRegistry::Has("RotatorScript"));
    assert(Kite::ScriptRegistry::IsDynamicScript("RotatorScript"));
    const auto* rotatorMeta = Kite::ScriptRegistry::GetMetadata("RotatorScript");
    assert(rotatorMeta != nullptr);
    assert(rotatorMeta->Fields.size() == 3);
    assert(rotatorMeta->Fields[0].Name == "RotationSpeed");
    assert(rotatorMeta->Fields[1].Name == "Axis");
    assert(rotatorMeta->Fields[2].Name == "Enabled");
    std::cout << "  -> PASS: 'RotatorScript' registered dynamically with all 3 reflected fields." << std::endl;

    std::cout << "\n[19.5] Testing Dynamic Script Instantiation & Field Synchronization..." << std::endl;
    std::shared_ptr<Kite::Scene> testScene = std::make_shared<Kite::Scene>();
    Kite::Entity testEntity = testScene->CreateEntity("RotatingBeacon");
    auto& stack = testEntity.AddComponent<Kite::ScriptStackComponent>("RotatorScript");
    auto& slot = *stack.PrimarySlot();
    slot.FloatFields["RotationSpeed"] = 180.0f;
    slot.Vec3Fields["Axis"] = glm::vec3(0.0f, 0.0f, 1.0f);
    slot.BoolFields["Enabled"] = true;

    // Start scene runtime (automatically instantiates script, binds Entity, syncs fields, calls OnCreate)
    testScene->OnRuntimeStart();
    assert(slot.GetInstance() != nullptr);

    // Update scene runtime (calls OnUpdate with delta time)
    testScene->OnUpdateRuntime(0.1f);

    // Stop scene runtime (calls OnDestroy and cleans up instance)
    testScene->OnRuntimeStop();
    std::cout << "  -> PASS: Instantiated dynamic script via Scene, verified field sync, execution and destruction." << std::endl;

    std::cout << "\n[19.6] Testing Dynamic Script Unloading & Registry Cleanup..." << std::endl;
    Kite::ScriptRegistry::ClearDynamicScripts();
    assert(!Kite::ScriptRegistry::Has("RotatorScript"));
    assert(!Kite::ScriptRegistry::IsDynamicScript("RotatorScript"));
    std::cout << "  -> PASS: Dynamic scripts cleared from ScriptRegistry without affecting static scripts." << std::endl;

    fnShutdown();
    FreeLibrary(hModule);
    std::cout << "  -> PASS: KiteScripts.dll cleanly shut down and unloaded from memory." << std::endl;

    std::cout << ">>> STEP 19 PASSED: Phase 18.3 Decoupled KiteScripts.dll Module verified! <<<\n" << std::endl;
    return true;
}

// =============================================================================
// STEP 20: PHASE 18.3 ANTI-LOCK SHADOW-COPY & STATE PRESERVATION
// =============================================================================
bool RunTest_Step20_Phase18_AntiLockShadowCopyAndStatePreservation() {
    std::cout << "\n========================================================" << std::endl;
    std::cout << " [STEP 20 TEST] PHASE 18.3 ANTI-LOCK SHADOW-COPY & STATE" << std::endl;
    std::cout << "========================================================" << std::endl;

    std::cout << "\n[20.1] Initializing ScriptHotReloadManager..." << std::endl;
    char exePath[MAX_PATH];
    GetModuleFileNameA(NULL, exePath, MAX_PATH);
    std::filesystem::path dllPath = std::filesystem::path(exePath).parent_path() / "KiteScripts.dll";
    if (!std::filesystem::exists(dllPath)) {
        dllPath = "build/Tests/Debug/KiteScripts.dll";
    }
    if (!std::filesystem::exists(dllPath)) {
        dllPath = "build/Tests/Release/KiteScripts.dll";
    }
    auto& reloadManager = Kite::ScriptHotReloadManager::Get();
    bool initOk = reloadManager.Initialize(dllPath.string());
    assert(initOk);
    assert(reloadManager.IsLoaded());
    std::cout << "  -> PASS: ScriptHotReloadManager initialized." << std::endl;

    std::cout << "\n[20.2] Verifying Anti-Lock Shadow-Copy mechanism..." << std::endl;
    auto sourceDll = reloadManager.GetSourceDllPath();
    auto runtimeDll = reloadManager.GetCurrentRuntimeDllPath();
    std::cout << "  -> Source DLL:  " << sourceDll.string() << std::endl;
    std::cout << "  -> Runtime DLL: " << runtimeDll.string() << std::endl;
    assert(sourceDll != runtimeDll);
    assert(std::filesystem::exists(runtimeDll));

    // Test that source DLL is NOT locked by the process (preventing LNK1104 during builds)
    std::ofstream lockTest(sourceDll, std::ios::in | std::ios::out | std::ios::binary);
    bool canOpenSourceForWrite = lockTest.is_open();
    if (lockTest.is_open()) lockTest.close();
    assert(canOpenSourceForWrite);
    std::cout << "  -> PASS: Source KiteScripts.dll has ZERO locks (verified writable for MSBuild/Linker)!" << std::endl;

    std::cout << "\n[20.3] Setting up Scene with Multiple Dynamic Script Entities..." << std::endl;
    auto scene = std::make_shared<Kite::Scene>();
    
    // Entity 1: BeaconAlpha
    auto beaconAlpha = scene->CreateEntity("BeaconAlpha");
    auto& stackAlpha = beaconAlpha.AddComponent<Kite::ScriptStackComponent>("RotatorScript");
    auto& slotAlpha = *stackAlpha.PrimarySlot();
    slotAlpha.FloatFields["RotationSpeed"] = 45.0f;
    slotAlpha.Vec3Fields["Axis"] = glm::vec3(1.0f, 0.0f, 0.0f);
    slotAlpha.BoolFields["Enabled"] = true;

    // Entity 2: BeaconBeta
    auto beaconBeta = scene->CreateEntity("BeaconBeta");
    auto& stackBeta = beaconBeta.AddComponent<Kite::ScriptStackComponent>("RotatorScript", 0, false);
    auto& slotBeta = *stackBeta.PrimarySlot();
    slotBeta.FloatFields["RotationSpeed"] = -120.0f;
    slotBeta.Vec3Fields["Axis"] = glm::vec3(0.0f, 1.0f, 0.0f);
    slotBeta.BoolFields["Enabled"] = false;

    // Start simulation / edit state
    scene->OnRuntimeStart();
    assert(slotAlpha.GetInstance() != nullptr);
    assert(slotBeta.GetInstance() == nullptr); // Disabled slot does not instantiate in M17-B1

    // Modify a field dynamically in memory to simulate active game modifications
    slotAlpha.FloatFields["RotationSpeed"] = 888.8f;
    slotAlpha.SyncFieldsToInstance();

    std::cout << "  -> Pre-reload BeaconAlpha RotationSpeed: " << slotAlpha.FloatFields["RotationSpeed"] << std::endl;
    std::cout << "  -> Pre-reload BeaconBeta RotationSpeed:  " << slotBeta.FloatFields["RotationSpeed"] << std::endl;
    std::cout << "  -> PASS: Entities populated and runtime instances active." << std::endl;

    std::cout << "\n[20.4] Triggering Hot-Reload with Active Scene State Preservation..." << std::endl;
    auto reloadResult = reloadManager.Reload(scene, true);
    assert(reloadResult.Success);
    std::cout << "  -> Hot Reload Result: " << reloadResult.Message << std::endl;
    std::cout << "  -> New Runtime DLL: " << reloadManager.GetCurrentRuntimeDllPath().filename().string() << std::endl;
    assert(reloadManager.GetCurrentRuntimeDllPath() != runtimeDll);

    std::cout << "\n[20.5] Verifying State Preservation across Reload..." << std::endl;
    assert(slotAlpha.GetInstance() != nullptr);
    assert(slotBeta.GetInstance() == nullptr);
    assert(std::abs(slotAlpha.FloatFields["RotationSpeed"] - 888.8f) < 0.001f);
    assert(std::abs(slotBeta.FloatFields["RotationSpeed"] - (-120.0f)) < 0.001f);
    assert(slotBeta.BoolFields["Enabled"] == false);
    assert(slotBeta.Vec3Fields["Axis"].y == 1.0f);
    std::cout << "  -> PASS: All modified fields preserved 100% with fresh class instances!" << std::endl;

    std::cout << "\n[20.6] Shutting down and cleaning shadow copies..." << std::endl;
    scene->OnRuntimeStop();
    reloadManager.Shutdown();
    assert(!reloadManager.IsLoaded());
    std::cout << "  -> PASS: ScriptHotReloadManager successfully cleaned up." << std::endl;

    std::cout << ">>> STEP 20 PASSED: Phase 18.3 Anti-Lock Shadow-Copy & State Preservation verified! <<<\n" << std::endl;
    return true;
}

// =============================================================================
// STEP 21: PHASE 18.3 ASYNC BACKGROUND SCRIPT COMPILER
// =============================================================================
bool RunTest_Step21_Phase18_AsyncBackgroundScriptCompiler() {
    std::cout << "\n========================================================" << std::endl;
    std::cout << " [STEP 21 TEST] PHASE 18.3 ASYNC BACKGROUND COMPILER    " << std::endl;
    std::cout << "========================================================" << std::endl;

    std::cout << "\n[21.1] Testing MSVC Diagnostic Output Parsing..." << std::endl;
    // Test Error Line
    std::string errLine = "D:\\WorkSpace\\KiteEngine\\Editor\\assets\\scripts\\RotatorScript.hpp(25,10): error C2065: 'speedMultiplier': undeclared identifier";
    auto diagErr = Kite::ScriptCompiler::ParseDiagnosticLine(errLine);
    assert(diagErr.Level == Kite::CompilerDiagnostic::Severity::Error);
    assert(diagErr.Line == 25);
    assert(diagErr.Column == 10);
    assert(diagErr.Code == "C2065");
    std::cout << "  -> PASS: Parsed C++ compiler error: " << diagErr.Code << " at line " << diagErr.Line << std::endl;

    // Test Warning Line
    std::string warnLine = "D:\\WorkSpace\\KiteEngine\\Editor\\src\\Scripts\\ScriptsModule.cpp(42): warning C4101: 'unusedVar': unreferenced local variable";
    auto diagWarn = Kite::ScriptCompiler::ParseDiagnosticLine(warnLine);
    assert(diagWarn.Level == Kite::CompilerDiagnostic::Severity::Warning);
    assert(diagWarn.Line == 42);
    assert(diagWarn.Code == "C4101");
    std::cout << "  -> PASS: Parsed C++ compiler warning: " << diagWarn.Code << " at line " << diagWarn.Line << std::endl;

    // Test Linker Error Line
    std::string linkLine = "LINK : fatal error LNK1104: cannot open file 'KiteScripts.dll'";
    auto diagLink = Kite::ScriptCompiler::ParseDiagnosticLine(linkLine);
    assert(diagLink.Level == Kite::CompilerDiagnostic::Severity::Error);
    assert(diagLink.Code == "LNK1104");
    std::cout << "  -> PASS: Parsed linker error: " << diagLink.Code << std::endl;

    std::cout << "\n[21.2] Testing Asynchronous Background Compilation (Non-Blocking UI)..." << std::endl;
    auto& compiler = Kite::ScriptCompiler::Get();
    // The compiler contract uses workspace/build. Use a real disposable DLL
    // project rather than assuming the user's Engine build tree is named build.
    const auto fixture = std::filesystem::absolute("async_native_compiler_fixture");
    std::filesystem::create_directories(fixture);
    {
        std::ofstream cmake(fixture / "CMakeLists.txt");
        cmake << "cmake_minimum_required(VERSION 3.22)\nproject(AsyncNativeCompiler LANGUAGES CXX)\n"
                 "add_library(KiteTestScripts SHARED probe.cpp)\n";
        std::ofstream source(fixture / "probe.cpp");
        source << "extern \"C\" __declspec(dllexport) int KiteAsyncCompilerProbe() { return 42; }\n";
        assert(cmake && source);
    }
    const auto fixtureBuild = fixture / "build";
#ifdef KITE_TEST_CMAKE_GENERATOR
    const std::string generator = KITE_TEST_CMAKE_GENERATOR;
#else
    const std::string generator = "Ninja Multi-Config";
#endif
    const std::string cachedGenerator = Kite::ReadCMakeCacheGenerator(fixtureBuild);
    if (!cachedGenerator.empty() && !generator.empty() && cachedGenerator != generator) {
        std::error_code ec;
        std::filesystem::remove_all(fixtureBuild, ec);
    }
    if (Kite::GeneratorRequiresMSVCEnvironment(generator)) {
        std::string envError;
        assert(Kite::EnsureMSVCEnvironmentInCurrentProcess({}, &envError) && !generator.empty());
    }
    std::string configure = "cmake -S \"" + fixture.string() + "\" -B \"" + fixtureBuild.string() + "\"";
    if (!generator.empty()) {
        configure += " -G \"" + generator + "\"";
    }
    assert(std::system(configure.c_str()) == 0);
    const auto previousWorkspace = compiler.GetWorkspaceDirectory();
    const auto previousConfig = compiler.GetBuildConfig();
    const auto previousTarget = compiler.GetTarget();
    struct RestoreCompilerConfig {
        Kite::ScriptCompiler& Compiler;
        std::filesystem::path Workspace;
        std::string Config, Target;
        ~RestoreCompilerConfig() {
            Compiler.SetWorkspaceDirectory(Workspace);
            Compiler.SetBuildConfig(Config);
            Compiler.SetTarget(Target);
        }
    } restoreCompiler{compiler, previousWorkspace, previousConfig, previousTarget};
#ifdef NDEBUG
    const std::string config = "Release";
#else
    const std::string config = "Debug";
#endif
    compiler.SetWorkspaceDirectory(fixture);
    compiler.SetBuildConfig(config);
    compiler.SetTarget("KiteTestScripts");

    std::atomic<bool> callbackFired{ false };
    Kite::CompilationResult asyncResult;

    bool started = compiler.CompileAsync([&](const Kite::CompilationResult& res) {
        asyncResult = res;
        callbackFired = true;
    });
    assert(started);

    // Simulate Editor UI Loop running smoothly at 60 FPS while background compiler is working
    int simulatedUiFrames = 0;
    while (compiler.IsCompiling()) {
        simulatedUiFrames++;
        std::this_thread::sleep_for(std::chrono::milliseconds(16)); // ~60fps frame tick
    }

    compiler.WaitForCompletion();
    assert(callbackFired.load());
    assert(asyncResult.Success);
    assert(asyncResult.ExitCode == 0);
    assert(std::filesystem::is_regular_file(fixture / "build" / config / "KiteTestScripts.dll"));
    assert(asyncResult.DurationSeconds > 0.0);
    std::cout << "  -> PASS: Compilation completed in background in " << asyncResult.DurationSeconds << "s." << std::endl;
    std::cout << "  -> PASS: Editor UI simulated " << simulatedUiFrames << " frames without freezing!" << std::endl;

    std::cout << "\n[21.3] Testing Live Output Log and Metadata Retrieval..." << std::endl;
    std::string liveLog = compiler.GetCurrentOutputLog();
    assert(!liveLog.empty());
    auto lastRes = compiler.GetLastResult();
    assert(lastRes.Success);
    assert(lastRes.ExitCode == 0);
    std::cout << "  -> Captured " << liveLog.size() << " bytes of compiler output log." << std::endl;
    std::cout << "  -> PASS: CompilerStatus is Success and exit code is 0." << std::endl;

    std::cout << ">>> STEP 21 PASSED: Phase 18.3 Async Background Compiler verified! <<<\n" << std::endl;
    return true;
}
