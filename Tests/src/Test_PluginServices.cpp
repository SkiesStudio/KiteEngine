#include "PluginBuild.hpp"
#include "PluginSDKConfig.hpp"
#include "PluginEditorServices.hpp"
#include <imgui.h>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/ExtensionDocument.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/SceneSignificance.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Project.hpp>
#include <Kite/Log.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/UUID.hpp>
#include <chrono>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <limits>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#define CHECK(value) do { if (!(value)) { std::cerr << "FAIL " << __LINE__ << ": " << #value << '\n'; return 1; } } while(false)
struct HookCounts { int Clear = 0, Destroy = 0; };
struct CountingExtension final : Kite::SceneExtension {
    std::shared_ptr<HookCounts> Counts;
    explicit CountingExtension(std::shared_ptr<HookCounts> counts) : Counts(std::move(counts)) {}
    void Clear() override { ++Counts->Clear; }
    void Destroy(Kite::Entity) override { ++Counts->Destroy; }
    bool CanCopy(Kite::Entity) const override { return true; }
    bool Copy(Kite::Entity, const Kite::SceneExtension&, Kite::Entity, const std::unordered_map<std::uint64_t,std::uint64_t>&) override { return true; }
    bool Serialize(Kite::Entity, std::ostream&) const override { return true; }
    bool Deserialize(Kite::Entity, const std::string&, const std::vector<std::string>&) override { return false; }
    bool Ready(std::vector<std::string>&) const override { return true; }
};
int Run(int argc, wchar_t** argv) {
    CHECK(argc == 3);
    Kite::Log::Init(); Kite::JobSystem::Init(1); Kite::PhysicsEngine::Init();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO(); io.IniFilename = nullptr; io.DisplaySize = {800,600}; io.DeltaTime = 1.0f / 60;
    unsigned char* pixels; int width, height; io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    struct EngineCleanup { ~EngineCleanup() { ImGui::DestroyContext(); Kite::PhysicsEngine::Shutdown(); Kite::JobSystem::Shutdown(); } } engineCleanup;
    const auto root = std::filesystem::temp_directory_path() / "KiteEngine" / ("Services-" + std::to_string(static_cast<std::uint64_t>(Kite::UUID{})));
    std::filesystem::create_directories(root / "Plugins/Custom");
    bool done = false;
    struct Cleanup { std::filesystem::path Root; bool& Done; ~Cleanup() { if (Done) { std::error_code ec; std::filesystem::remove_all(Root, ec); } } } cleanup{root, done};
    const auto plugin = root / "Plugins/Custom";
    std::filesystem::copy(argv[2], plugin, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
    std::ofstream(plugin / "Custom.kiteplugin") << R"({"schema":1,"id":"custom.plugin","version":"1.0.0","name":"Custom","modules":[{"name":"CustomPlugin_Base","kind":"runtime","sourceRoot":"Base"},{"name":"CustomPlugin_Runtime","kind":"runtime","sourceRoot":"Runtime","dependencies":["CustomPlugin_Base"]},{"name":"CustomPlugin_Editor","kind":"editor","sourceRoot":"Editor","dependencies":["CustomPlugin_Runtime"]}]})";
    Kite::PluginBuildRequest request;
    request.CMake = argv[1]; request.ProjectDirectory = root; request.SdkDirectory = KITE_PLUGIN_SDK_DIRECTORY;
    request.Generator = KITE_PLUGIN_CMAKE_GENERATOR; request.GeneratorToolset = KITE_PLUGIN_CMAKE_TOOLSET; request.GeneratorInstance = KITE_PLUGIN_CMAKE_INSTANCE;
    const auto catalog = Kite::Plugin::Discover({{root / "Plugins"}, {root / "Plugins"}});
    const auto resolution = Kite::Plugin::Resolve(catalog, {"custom.plugin"}, Kite::Plugin::ProductKind::Tests);
    request.Plan = Kite::Plugin::CreateBuildPlan(resolution, Kite::Plugin::ProductKind::Tests, KITE_PLUGIN_BUILD_CONFIGURATION, KITE_PLUGIN_SDK_FINGERPRINT, KITE_PLUGIN_TOOLCHAIN_FINGERPRINT);
    std::atomic_bool cancel{false}; const auto built = Kite::BuildPlugins(request, cancel);
    if (!built.Success) std::cerr << built.Error << " log=" << Kite::Plugin::PathUtf8(built.LogPath) << '\n';
    CHECK(built.Success);
    Kite::Project::SetActive(Kite::Project::New(root));
    CHECK(Kite::Project::GetActive());
    auto edit = std::make_shared<Kite::Scene>();
    Kite::PluginRuntime::RegistrationRegistry registrations;
    Kite::PluginServiceSession services(registrations); std::string error;
    CHECK(services.Bind(error));
    Kite::PluginEditorServices editorServices(services, registrations); CHECK(editorServices.Bind(error));
    Kite::PluginRuntime::LoadRequest load;
    load.ModulePath = built.GenerationDirectory / "CustomPlugin_Runtime.dll"; load.ReceiptPath = built.GenerationDirectory / "CustomPlugin_Runtime.build.receipt";
    const auto& artifact = *std::find_if(request.Plan.Artifacts.begin(), request.Plan.Artifacts.end(), [](const auto& item) { return item.ModuleName == "CustomPlugin_Runtime"; });
    load.Expected.PluginId = artifact.PluginId; load.Expected.ModuleName = artifact.ModuleName; load.Expected.Kind = artifact.Kind;
    load.Expected.Product = request.Plan.Product; load.Expected.Configuration = request.Plan.Configuration;
    load.Expected.SourceRoot = artifact.SourceRoot; load.Expected.Fingerprint = request.Plan.Fingerprint;
    load.Expected.SdkFingerprint = request.Plan.SdkFingerprint; load.Expected.ToolchainFingerprint = request.Plan.ToolchainFingerprint;
    services.Attach(load);
    auto entity = edit->CreateEntityWithUUID(Kite::UUID(100), "Mover");
    {
        const auto setup = LoadLibraryExW(load.ModulePath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS); CHECK(setup);
        const auto startup = reinterpret_cast<void(*)(std::uint64_t,bool)>(GetProcAddress(setup, "kite_fixture_startup"));
        const auto count = reinterpret_cast<int(*)()>(GetProcAddress(setup, "kite_fixture_components"));
        const auto contexts = reinterpret_cast<int(*)()>(GetProcAddress(setup, "kite_fixture_contexts"));
        CHECK(startup && count && contexts); startup(edit->GetInstanceId(), true);
        Kite::PluginRuntime::NativePlugin rejected;
        CHECK(!rejected.Load(load, registrations, error));
        CHECK(registrations.Size() == 0 && count() == 0 && contexts() == 0);
        startup(0, false); FreeLibrary(setup);
        CHECK(!GetModuleHandleW(load.ModulePath.c_str()));
    }
    auto baseLoad = load; baseLoad.ModulePath = built.GenerationDirectory / "CustomPlugin_Base.dll";
    baseLoad.ReceiptPath = built.GenerationDirectory / "CustomPlugin_Base.build.receipt";
    baseLoad.Expected.ModuleName = "CustomPlugin_Base";
    baseLoad.Expected.SourceRoot = std::find_if(request.Plan.Artifacts.begin(), request.Plan.Artifacts.end(), [](const auto& item) { return item.ModuleName == "CustomPlugin_Base"; })->SourceRoot;
    Kite::PluginRuntime::NativePlugin baseModule; CHECK(baseModule.Load(baseLoad, registrations, error));
    Kite::PluginRuntime::NativePlugin module;
    CHECK(module.Load(load, registrations, error));
    auto editorLoad = load; editorLoad.ModulePath = built.GenerationDirectory / "CustomPlugin_Editor.dll";
    editorLoad.ReceiptPath = built.GenerationDirectory / "CustomPlugin_Editor.build.receipt";
    editorLoad.Expected.ModuleName = "CustomPlugin_Editor"; editorLoad.Expected.Kind = Kite::Plugin::ModuleKind::Editor;
    editorLoad.Expected.SourceRoot = std::find_if(request.Plan.Artifacts.begin(), request.Plan.Artifacts.end(), [](const auto& item) { return item.ModuleName == "CustomPlugin_Editor"; })->SourceRoot;
    Kite::PluginRuntime::NativePlugin editorModule; CHECK(editorModule.Load(editorLoad, registrations, error));
    const auto editorNative = GetModuleHandleW(editorLoad.ModulePath.c_str()); CHECK(editorNative);
    const auto context = reinterpret_cast<const void*(*)()>(GetProcAddress(editorNative, "kite_fixture_editor_context"));
    const auto runtimeTable = reinterpret_cast<const void*(*)()>(GetProcAddress(editorNative, "kite_fixture_editor_runtime_table"));
    const auto draws = reinterpret_cast<int(*)()>(GetProcAddress(editorNative, "kite_fixture_editor_draws"));
    CHECK(context && runtimeTable && draws && context() == ImGui::GetCurrentContext() && runtimeTable() == KiteRuntimeHost_GetV1());
    const auto native = GetModuleHandleW(load.ModulePath.c_str()); CHECK(native);
    const auto components = reinterpret_cast<int(*)()>(GetProcAddress(native, "kite_fixture_components"));
    const auto contexts = reinterpret_cast<int(*)()>(GetProcAddress(native, "kite_fixture_contexts"));
    const auto observedBase = reinterpret_cast<int(*)(const void*)>(GetProcAddress(native, "kite_fixture_observed_base"));
    const auto totalStarts = reinterpret_cast<int(*)()>(GetProcAddress(native, "kite_fixture_total_starts"));
    const auto totalStops = reinterpret_cast<int(*)()>(GetProcAddress(native, "kite_fixture_total_stops"));
    const auto dependencyStops = reinterpret_cast<int(*)()>(GetProcAddress(native, "kite_fixture_dependency_stops"));
    const auto reference = reinterpret_cast<std::uint64_t(*)(const void*)>(GetProcAddress(native, "kite_fixture_reference"));
    const auto starts = reinterpret_cast<int(*)(const void*)>(GetProcAddress(native, "kite_fixture_starts"));
    const auto stops = reinterpret_cast<int(*)(const void*)>(GetProcAddress(native, "kite_fixture_stops"));
    const auto phase = reinterpret_cast<int(*)(const void*,int)>(GetProcAddress(native, "kite_fixture_phase"));
    const auto submit = reinterpret_cast<bool(*)(std::uint64_t)>(GetProcAddress(native, "kite_fixture_submit"));
    const auto completed = reinterpret_cast<int(*)()>(GetProcAddress(native, "kite_fixture_completed"));
    const auto jobsDestroyed = reinterpret_cast<int(*)()>(GetProcAddress(native, "kite_fixture_jobs_destroyed"));
    const auto startReference = reinterpret_cast<std::uint64_t(*)(const void*)>(GetProcAddress(native, "kite_fixture_start_reference"));
    const auto startPhysics = reinterpret_cast<bool(*)(const void*)>(GetProcAddress(native, "kite_fixture_start_physics"));
    const auto mutate = reinterpret_cast<bool(*)(std::uint64_t,std::uint64_t)>(GetProcAddress(native, "kite_fixture_submit_mutator"));
    const auto workAccess = reinterpret_cast<int(*)()>(GetProcAddress(native, "kite_fixture_work_access"));
    const auto workOnOwner = reinterpret_cast<bool(*)()>(GetProcAddress(native, "kite_fixture_work_on_owner"));
    const auto completionAccess = reinterpret_cast<bool(*)()>(GetProcAddress(native, "kite_fixture_completion_access"));
    const auto simScaleAvailable = reinterpret_cast<bool(*)()>(GetProcAddress(native, "kite_fixture_sim_scale_available"));
    const auto querySimScale = reinterpret_cast<std::uint32_t(*)(std::uint64_t,std::uint64_t,std::uint32_t,std::uint32_t,Kite::SDK::SimulationScaleQueryResult*)>(
        GetProcAddress(native, "kite_fixture_query_sim_scale"));
    const auto querySimScaleOffThread = reinterpret_cast<std::uint32_t(*)(std::uint64_t,std::uint64_t)>(
        GetProcAddress(native, "kite_fixture_query_sim_scale_off_thread"));
    const auto physicsAvailable = reinterpret_cast<bool(*)()>(
        GetProcAddress(native, "kite_fixture_physics_available"));
    const auto physicsAddImpulse = reinterpret_cast<std::uint32_t(*)(std::uint64_t,std::uint64_t,float,float,float)>(
        GetProcAddress(native, "kite_fixture_physics_add_impulse"));
    const auto physicsExerciseMotions = reinterpret_cast<std::uint32_t(*)(std::uint64_t,std::uint64_t)>(
        GetProcAddress(native, "kite_fixture_physics_exercise_motions"));
    const auto physicsMoveKinematic = reinterpret_cast<std::uint32_t(*)(std::uint64_t,std::uint64_t,float,float,float,float)>(
        GetProcAddress(native, "kite_fixture_physics_move_kinematic"));
    const auto physicsGetLinVel = reinterpret_cast<std::uint32_t(*)(std::uint64_t,std::uint64_t,float*)>(
        GetProcAddress(native, "kite_fixture_physics_get_linear_vel"));
    const auto physicsCastRay = reinterpret_cast<std::uint32_t(*)(
        std::uint64_t,float,float,float,float,float,float,float,std::uint64_t,
        std::uint32_t,std::uint32_t,Kite::SDK::PhysicsRayHitPOD*,bool*)>(
        GetProcAddress(native, "kite_fixture_physics_cast_ray"));
    const auto physicsSphereCast = reinterpret_cast<std::uint32_t(*)(
        std::uint64_t,float,float,float,float,float,float,float,float,std::uint64_t,
        Kite::SDK::PhysicsRayHitPOD*,bool*)>(
        GetProcAddress(native, "kite_fixture_physics_sphere_cast"));
    const auto physicsOverlapSphere = reinterpret_cast<std::uint32_t(*)(
        std::uint64_t,float,float,float,float,Kite::SDK::EntityRef*,std::uint32_t,std::uint32_t*)>(
        GetProcAddress(native, "kite_fixture_physics_overlap_sphere"));
    const auto physicsOffThread = reinterpret_cast<std::uint32_t(*)(std::uint64_t,std::uint64_t)>(
        GetProcAddress(native, "kite_fixture_physics_off_thread"));
    CHECK(components && contexts && reference && starts && stops && phase && submit && completed && jobsDestroyed &&
          startReference && startPhysics && mutate && workAccess && workOnOwner && completionAccess &&
          observedBase && totalStarts && totalStops && dependencyStops && simScaleAvailable &&
          querySimScale && querySimScaleOffThread &&
          physicsAvailable && physicsAddImpulse && physicsExerciseMotions && physicsMoveKinematic &&
          physicsGetLinVel && physicsCastRay && physicsSphereCast && physicsOverlapSphere && physicsOffThread);
    CHECK(simScaleAvailable());
    CHECK(physicsAvailable());
    const auto baseTable = reinterpret_cast<const void*(*)()>(GetProcAddress(GetModuleHandleW(baseLoad.ModulePath.c_str()), "kite_fixture_base_runtime_table"));
    CHECK(baseTable && baseTable() == KiteRuntimeHost_GetV1());
    const auto& api = services.Services(); const auto owner = module.GetHostApi()->owner_id;
    CHECK(api.Address(api.User, owner, Kite::SDK::ServiceAddress::Project, 0) == Kite::Project::GetActive().get());
    CHECK(api.Address(api.User, owner, Kite::SDK::ServiceAddress::Jobs, 0) == Kite::JobSystem::GetScheduler());
    const Kite::SDK::EntityRef ref{edit->GetInstanceId(), 100};
    const std::string payload = "3 100 \"payload with nested Children: and Unicode text\"";
    CHECK(api.SetComponent(api.User, owner, ref, "custom.plugin/Mover", payload.data(), static_cast<std::uint32_t>(payload.size())));
    auto* data = api.GetComponent(api.User, owner, ref, "custom.plugin/Mover"); CHECK(data && components() == 1);
    ImGui::NewFrame(); ImGui::SetNextWindowSize({500,400}); ImGui::Begin("Plugin inspector");
    editorServices.DrawComponents(entity); ImGui::End(); ImGui::Render();
    CHECK(draws() == 1 && ImGui::GetDrawData()->CmdListsCount > 0);
    auto duplicated = edit->DuplicateEntity(entity); CHECK(duplicated);
    const auto duplicateRef = Kite::SDK::EntityRef{edit->GetInstanceId(), static_cast<std::uint64_t>(duplicated.GetUUID())};
    CHECK(reference(api.GetComponent(api.User, owner, duplicateRef, "custom.plugin/Mover")) == duplicateRef.Entity);
    edit->DestroyEntity(duplicated); CHECK(components() == 1);
    auto child = edit->CreateEntityWithUUID(Kite::UUID(200), "Child"); child.SetParent(entity, false);
    auto set = [&](std::uint64_t scene, std::uint64_t id, const std::string& text) { return api.SetComponent(api.User, owner, {scene,id}, "custom.plugin/Mover", text.data(), static_cast<std::uint32_t>(text.size())); };
    CHECK(set(ref.Scene, 100, "3 200 \"Root\"") && set(ref.Scene, 200, "1 100 \"Child\""));
    auto tree = edit->DuplicateEntity(entity); CHECK(tree && tree.GetChildren().size() == 1);
    const auto treeChild = tree.GetChildren().front();
    CHECK(reference(api.GetComponent(api.User, owner, {ref.Scene, static_cast<std::uint64_t>(tree.GetUUID())}, "custom.plugin/Mover")) == static_cast<std::uint64_t>(treeChild.GetUUID()));
    CHECK(reference(api.GetComponent(api.User, owner, {ref.Scene, static_cast<std::uint64_t>(treeChild.GetUUID())}, "custom.plugin/Mover")) == static_cast<std::uint64_t>(tree.GetUUID()));
    edit->DestroyEntity(tree); CHECK(components() == 2);
    CHECK(set(ref.Scene, 200, "1 100 \"fail-clone\""));
    CHECK(!edit->DuplicateEntity(entity) && components() == 2 && edit->GetRegistry().view<Kite::IDComponent>().size() == 2);
    edit->DestroyEntity(child); CHECK(set(ref.Scene, 100, payload));
    auto bare = edit->CreateEntity("No transform"); bare.RemoveComponent<Kite::TransformComponent>();
    Kite::SDK::Transform missing{}; const Kite::SDK::EntityRef bareRef{ref.Scene, static_cast<std::uint64_t>(bare.GetUUID())};
    CHECK(!api.GetTransform(api.User, owner, bareRef, &missing) && !api.SetTransform(api.User, owner, bareRef, &missing)); edit->DestroyEntity(bare);
    {
        auto badStart = Kite::Scene::Copy(edit); CHECK(badStart && set(badStart->GetInstanceId(), 100, "3 100 \"throw-start\""));
        badStart->OnRuntimeStart(); CHECK(!badStart->IsRuntimeActive() && badStart->IsSimulationFaulted());
        auto badUpdate = Kite::Scene::Copy(edit); CHECK(badUpdate && set(badUpdate->GetInstanceId(), 100, "3 100 \"throw-update\""));
        badUpdate->OnRuntimeStart(); CHECK(badUpdate->IsRuntimeActive()); badUpdate->StepSimulation(1.0f / 60);
        const auto* badData = api.GetComponent(api.User, owner, {badUpdate->GetInstanceId(),100}, "custom.plugin/Mover");
        CHECK(!badUpdate->IsRuntimeActive() && badUpdate->IsSimulationFaulted() && badData && phase(badData, 1) == 0);
    }
    entity.AddComponent<Kite::CollisionShape3D>(); entity.AddComponent<Kite::RigidBody3D>();
    CHECK(api.SetComponent(api.User, owner, ref, "custom.plugin/ZBase", nullptr, 0));
    const auto serialized = Kite::SceneSerializer(edit.get()).SerializeToString(); CHECK(serialized.find("KitePlugin_") != std::string::npos);
    auto reopened = std::make_shared<Kite::Scene>(); CHECK(Kite::SceneSerializer(reopened.get()).DeserializeFromString(serialized));
    CHECK(api.GetComponent(api.User, owner, {reopened->GetInstanceId(), 100}, "custom.plugin/Mover"));
    auto dataOnly = std::make_shared<Kite::SceneData>(); CHECK(Kite::SceneDataDocument::Deserialize(serialized, *dataOnly));
    CHECK(Kite::SceneDataDocument::Serialize(*dataOnly).find("KitePlugin_") != std::string::npos);
    const auto assemblyFile = root / "Mover.kiteasset";
    CHECK(Kite::PrefabSerializer::Serialize(assemblyFile, entity));
    auto assemblyData = Kite::PrefabSerializer::LoadPrefabDocument(assemblyFile); CHECK(assemblyData.IsValid && assemblyData.RootNode.NodeUUID == 100);
    CHECK(Kite::PrefabSerializer::SavePrefabDocument(assemblyFile, assemblyData));
    auto assemblyScene = std::make_shared<Kite::Scene>();
    auto instantiated = Kite::PrefabSerializer::Deserialize(assemblyFile, assemblyScene.get()); CHECK(instantiated);
    const Kite::SDK::EntityRef instantiatedRef{assemblyScene->GetInstanceId(), static_cast<std::uint64_t>(instantiated.GetUUID())};
    CHECK(reference(api.GetComponent(api.User, owner, instantiatedRef, "custom.plugin/Mover")) == instantiatedRef.Entity);
    {
        const auto validText = Kite::FileSystem::ReadTextFile(assemblyFile);
        const auto invalidFile = root / "Invalid.kiteasset";
        const auto before = assemblyScene->GetRegistry().view<Kite::IDComponent>().size();
        for (const auto& invalidText : {
                validText + "\nNode {\n  nodeUUID: 100\n  parentUUID: 0\n  tag: \"Dup\"\n}\n",
                std::string("Prefab {\n  schemaVersion: 1\n  rootNodeUUID: 0\n  Node {\n    nodeUUID: 0\n    parentUUID: 0\n  }\n}\n")}) {
            std::ofstream(invalidFile) << invalidText;
            CHECK(!Kite::PrefabSerializer::Deserialize(invalidFile, assemblyScene.get()));
            CHECK(!Kite::PrefabSerializer::LoadPrefabDocument(invalidFile).IsValid);
            CHECK(assemblyScene->GetRegistry().view<Kite::IDComponent>().size() == before);
        }
    }
    auto play = Kite::Scene::Copy(edit); CHECK(play);
    auto playEntity = play->GetEntityByUUID(Kite::UUID(100));
    playEntity.AddComponent<Kite::CollisionShape3D>(); playEntity.AddComponent<Kite::RigidBody3D>();
    Kite::PhysicsSettings settings; settings.Gravity = {0,0,0};
    auto physics = std::make_unique<Kite::PhysicsScene>(settings);
    play->OnRuntimeStart(physics.get()); CHECK(play->IsRuntimeActive());
    const Kite::SDK::EntityRef playRef{play->GetInstanceId(), 100}; auto* playData = api.GetComponent(api.User, owner, playRef, "custom.plugin/Mover"); CHECK(playData && starts(playData) == 1);
    CHECK(api.Address(api.User, owner, Kite::SDK::ServiceAddress::Physics, playRef.Scene) == physics.get());
    CHECK(api.Address(api.User, owner, Kite::SDK::ServiceAddress::Components, playRef.Scene) == &play->GetRegistry());
    play->StepSimulation(1.0f / 60, physics.get());
    for (int i = 0; i < 5; ++i) CHECK(phase(playData, i) == 1);
    CHECK(observedBase(playData) == 1);
    CHECK(physics->GetLinearVelocity(playEntity.GetComponent<Kite::RigidBody3D>().RuntimeBodyID).x > 2.9f);
    CHECK(playEntity.GetComponent<Kite::TransformComponent>().Translation.x > 0.04f);
    CHECK(entity.GetComponent<Kite::TransformComponent>().Translation.x == 0);

    // M22-D2.1 Read-only Plugin SDK SimulationScaleService validation via compiled plugin DLL
    {
        auto observer = play->CreateEntityWithUUID(Kite::UUID(7001), "SimObserver");
        play->SetLocalTransform(observer, {0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
        auto& obsPolicy = observer.AddComponent<Kite::SimulationPolicyComponent>();
        obsPolicy.InterestPoint = true;

        auto farActor = play->CreateEntityWithUUID(Kite::UUID(7002), "DormantActor");
        play->SetLocalTransform(farActor, {500.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
        auto& farPolicy = farActor.AddComponent<Kite::SimulationPolicyComponent>();
        farPolicy.OptIn = true;
        farPolicy.AllowThrottle = true;
        farPolicy.AllowDormancy = true;

        auto nearActor = play->CreateEntityWithUUID(Kite::UUID(7003), "NearActor");
        play->SetLocalTransform(nearActor, {5.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
        auto& nearPolicy = nearActor.AddComponent<Kite::SimulationPolicyComponent>();
        nearPolicy.OptIn = true;
        nearPolicy.AllowThrottle = true;
        nearPolicy.AllowDormancy = true;

        play->ExecuteFixedTick(Kite::Timestep(1.0f / 60.0f), physics.get());

        Kite::SDK::SimulationScaleQueryResult qRes{};
        const auto sOkNear = static_cast<Kite::SDK::SimulationScaleStatus>(
            querySimScale(play->GetInstanceId(), 7003ull, sizeof(qRes), Kite::SDK::Version, &qRes));
        CHECK(sOkNear == Kite::SDK::SimulationScaleStatus::Ok &&
              qRes.Status == Kite::SDK::SimulationScaleStatus::Ok &&
              qRes.Tier == Kite::SDK::SimulationTier::Full &&
              qRes.ActivityState == Kite::SDK::SimulationActivityState::Active &&
              qRes.CommittedTick == play->GetLastCommittedTickId());

        const auto sOkDormant = static_cast<Kite::SDK::SimulationScaleStatus>(
            querySimScale(play->GetInstanceId(), 7002ull, sizeof(qRes), Kite::SDK::Version, &qRes));
        CHECK(sOkDormant == Kite::SDK::SimulationScaleStatus::Ok &&
              qRes.Tier == Kite::SDK::SimulationTier::Dormant &&
              qRes.ActivityState == Kite::SDK::SimulationActivityState::Dormant &&
              qRes.Reason == Kite::SDK::SimulationTierReason::Distance &&
              qRes.CommittedTick == play->GetLastCommittedTickId());

        const auto sInvalidArg = static_cast<Kite::SDK::SimulationScaleStatus>(
            querySimScale(play->GetInstanceId(), 7003ull, 0u, 0u, nullptr));
        CHECK(sInvalidArg == Kite::SDK::SimulationScaleStatus::InvalidArgument);

        const auto sBadVer = static_cast<Kite::SDK::SimulationScaleStatus>(
            querySimScale(play->GetInstanceId(), 7003ull, sizeof(qRes), 99u, &qRes));
        CHECK(sBadVer == Kite::SDK::SimulationScaleStatus::UnsupportedVersion &&
              qRes.Status == Kite::SDK::SimulationScaleStatus::UnsupportedVersion);

        const auto sSmallStruct = static_cast<Kite::SDK::SimulationScaleStatus>(
            querySimScale(play->GetInstanceId(), 7003ull, 8u, Kite::SDK::Version, &qRes));
        CHECK(sSmallStruct == Kite::SDK::SimulationScaleStatus::UnsupportedVersion &&
              qRes.Status == Kite::SDK::SimulationScaleStatus::UnsupportedVersion);

        const auto sOffThread = static_cast<Kite::SDK::SimulationScaleStatus>(
            querySimScaleOffThread(play->GetInstanceId(), 7003ull));
        CHECK(sOffThread == Kite::SDK::SimulationScaleStatus::WrongThread);

        const auto sStale = static_cast<Kite::SDK::SimulationScaleStatus>(
            querySimScale(play->GetInstanceId(), 999999ull, sizeof(qRes), Kite::SDK::Version, &qRes));
        CHECK(sStale == Kite::SDK::SimulationScaleStatus::StaleEntity &&
              qRes.Status == Kite::SDK::SimulationScaleStatus::StaleEntity);

        auto deadScene = std::make_shared<Kite::Scene>();
        const std::uint64_t deadId = deadScene->GetInstanceId();
        deadScene->Clear();
        const auto sMismatch = static_cast<Kite::SDK::SimulationScaleStatus>(
            querySimScale(deadId, 7003ull, sizeof(qRes), Kite::SDK::Version, &qRes));
        CHECK(sMismatch == Kite::SDK::SimulationScaleStatus::SceneMismatchOrReloaded &&
              qRes.Status == Kite::SDK::SimulationScaleStatus::SceneMismatchOrReloaded);
    }
    // M27-E1.2 Versioned Plugin SDK PhysicsServiceId = 4 validation via compiled plugin DLL
    {
        Kite::PhysicsSettings physSettings;
        physSettings.Gravity = {0.0f, 0.0f, 0.0f};
        auto physWorld = std::make_unique<Kite::PhysicsScene>(physSettings);
        auto physScene = std::make_shared<Kite::Scene>();
        struct PhysGuard {
            std::shared_ptr<Kite::Scene>& ScenePtr;
            ~PhysGuard() {
                if (ScenePtr) {
                    if (ScenePtr->IsRuntimeActive()) ScenePtr->OnRuntimeStop();
                    ScenePtr->Clear();
                    ScenePtr.reset();
                }
            }
        } physGuard{physScene};

        auto dynEnt = physScene->CreateEntityWithUUID(Kite::UUID(8101), "PluginDynBox");
        dynEnt.GetComponent<Kite::TransformComponent>().Translation = {0.0f, 0.0f, 0.0f};
        auto& dynRb = dynEnt.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
        dynRb.Mass = 2.0f;
        dynEnt.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box).HalfExtent = {0.5f, 0.5f, 0.5f};

        auto kinEnt = physScene->CreateEntityWithUUID(Kite::UUID(8102), "PluginKinBox");
        kinEnt.GetComponent<Kite::TransformComponent>().Translation = {6.0f, 0.0f, 0.0f};
        kinEnt.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Kinematic);
        kinEnt.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box).HalfExtent = {0.5f, 0.5f, 0.5f};

        auto staticEnt = physScene->CreateEntityWithUUID(Kite::UUID(8103), "PluginStaticWall");
        staticEnt.GetComponent<Kite::TransformComponent>().Translation = {0.0f, 0.0f, -5.0f};
        staticEnt.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Static);
        staticEnt.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box).HalfExtent = {2.0f, 2.0f, 0.5f};

        auto noBodyEnt = physScene->CreateEntityWithUUID(Kite::UUID(8104), "NoBodyEntity");
        physScene->OnRuntimeStart(physWorld.get());
        CHECK(physScene->IsRuntimeActive());

        const std::uint64_t sid = physScene->GetInstanceId();
        // AddImpulse + velocity readout + forces/torques
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsAddImpulse(sid, 8101ull, 0.0f, 0.0f, 10.0f)) == Kite::SDK::PhysicsStatus::Ok);
        float vel3[3]{};
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsGetLinVel(sid, 8101ull, vel3)) == Kite::SDK::PhysicsStatus::Ok);
        CHECK(vel3[2] > 4.9f);
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsExerciseMotions(sid, 8101ull)) == Kite::SDK::PhysicsStatus::Ok);

        // MoveKinematic
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsMoveKinematic(sid, 8102ull, 6.0f, 3.0f, 0.0f, 1.0f / 60.0f)) == Kite::SDK::PhysicsStatus::Ok);
        physScene->ExecutePhysicsPhase(Kite::Timestep(1.0f / 60.0f), physWorld.get());
        physScene->ExecutePostStepSyncPhase(physWorld.get());
        CHECK(physWorld->GetBodyPosition(kinEnt.GetComponent<Kite::RigidBody3D>().RuntimeBodyID).y > 2.5f);
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsMoveKinematic(sid, 8103ull, 0.0f, 1.0f, -5.0f, 1.0f / 60.0f)) == Kite::SDK::PhysicsStatus::InvalidArgument);

        // CastRay + SphereCast (ignoring dynEnt)
        Kite::SDK::PhysicsRayHitPOD rayHit{};
        bool hasHit = false;
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsCastRay(
            sid, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, -1.0f, 20.0f, 8101ull,
            sizeof(rayHit), Kite::SDK::Version, &rayHit, &hasHit)) == Kite::SDK::PhysicsStatus::Ok);
        CHECK(hasHit && rayHit.HitEntity.Scene == sid && rayHit.HitEntity.Entity == 8103ull && rayHit.Distance > 6.0f);

        Kite::SDK::PhysicsRayHitPOD sphereHit{};
        bool hasSphereHit = false;
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsSphereCast(
            sid, 0.0f, 0.0f, 2.0f, 0.25f, 0.0f, 0.0f, -1.0f, 20.0f, 8101ull,
            &sphereHit, &hasSphereHit)) == Kite::SDK::PhysicsStatus::Ok);
        CHECK(hasSphereHit && sphereHit.HitEntity.Entity == 8103ull);

        // OverlapSphere around kinematic box position
        Kite::SDK::EntityRef overlaps[8]{};
        std::uint32_t overlapCount = 0;
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsOverlapSphere(
            sid, 6.0f, 3.0f, 0.0f, 1.5f, overlaps, 8u, &overlapCount)) == Kite::SDK::PhysicsStatus::Ok);
        CHECK(overlapCount == 1u && overlaps[0].Scene == sid && overlaps[0].Entity == 8102ull);

        // Full error/validation checks: InvalidArgument (NaN), UnsupportedVersion, WrongThread, StaleEntity, NoBody, SceneMismatch
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsAddImpulse(
            sid, 8101ull, std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f)) == Kite::SDK::PhysicsStatus::InvalidArgument);
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsCastRay(
            sid, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 10.0f, 0ull,
            sizeof(rayHit), 99u, &rayHit, &hasHit)) == Kite::SDK::PhysicsStatus::UnsupportedVersion);
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsOffThread(sid, 8101ull)) == Kite::SDK::PhysicsStatus::WrongThread);
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsAddImpulse(sid, 999999ull, 1.0f, 0.0f, 0.0f)) == Kite::SDK::PhysicsStatus::StaleEntity);
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsAddImpulse(sid, 8104ull, 1.0f, 0.0f, 0.0f)) == Kite::SDK::PhysicsStatus::NoBody);

        auto deadScene = std::make_shared<Kite::Scene>();
        const std::uint64_t deadSid = deadScene->GetInstanceId();
        deadScene->Clear();
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsAddImpulse(deadSid, 8101ull, 1.0f, 0.0f, 0.0f)) == Kite::SDK::PhysicsStatus::SceneMismatchOrReloaded);

        physScene->OnRuntimeStop();
        physScene->Clear();
        physScene.reset();
        physWorld.reset();
    }
    auto snapshot = Kite::ExtractRenderWorld(*play); CHECK(snapshot.DebugLines.size() == 1 && snapshot.DebugLines.front().To.x == 3);
    const auto startsBeforeImport = totalStarts(), stopsBeforeImport = totalStops();
    auto runningImport = Kite::PrefabSerializer::Deserialize(assemblyFile, play.get(), physics.get()); CHECK(runningImport);
    const Kite::SDK::EntityRef importRef{play->GetInstanceId(), static_cast<std::uint64_t>(runningImport.GetUUID())};
    const auto* importData = api.GetComponent(api.User, owner, importRef, "custom.plugin/Mover");
    CHECK(importData && starts(importData) == 1 && stops(importData) == 0 && startReference(importData) == importRef.Entity && startPhysics(importData));
    CHECK(totalStarts() == startsBeforeImport + 1 && totalStops() == stopsBeforeImport);
    play->DestroyEntity(runningImport, physics.get());
    CHECK(set(ref.Scene, 100, "3 100 \"fail-clone\""));
    const auto failedImportFile = root / "FailedImport.kiteasset";
    CHECK(Kite::PrefabSerializer::Serialize(failedImportFile, entity)); CHECK(set(ref.Scene, 100, payload));
    const auto startsBeforeFailure = totalStarts(), stopsBeforeFailure = totalStops();
    const auto entitiesBeforeFailure = play->GetRegistry().view<Kite::IDComponent>().size();
    const auto bodiesBeforeFailure = physics->GetNumBodies();
    CHECK(!Kite::PrefabSerializer::Deserialize(failedImportFile, play.get(), physics.get()));
    CHECK(play->IsRuntimeActive() && totalStarts() == startsBeforeFailure && totalStops() == stopsBeforeFailure);
    CHECK(play->GetRegistry().view<Kite::IDComponent>().size() == entitiesBeforeFailure && physics->GetNumBodies() == bodiesBeforeFailure);
    CHECK(mutate(playRef.Scene, playRef.Entity)); Kite::JobSystem::WaitForAll(); services.Drain(); Kite::JobSystem::PumpMainThreadCompletions();
    CHECK(workOnOwner() && workAccess() == 0 && completionAccess());
    CHECK(submit(playRef.Scene)); Kite::JobSystem::WaitForAll(); services.Drain();
    CHECK(completed() == 0); Kite::JobSystem::PumpMainThreadCompletions(); CHECK(completed() == 1 && jobsDestroyed() == 1);
    CHECK(submit(playRef.Scene)); Kite::JobSystem::WaitForAll(); services.Drain();
    services.Quiesce(); CHECK(!submit(playRef.Scene));
    Kite::JobSystem::PumpMainThreadCompletions(); CHECK(completed() == 1 && jobsDestroyed() == 2);
    services.ResumeJobs(); CHECK(submit(playRef.Scene)); services.Quiesce(); services.ResumeJobs();
    auto privateScene = std::make_shared<Kite::Scene>(); const auto oldId = privateScene->GetInstanceId();
    CHECK(submit(oldId)); privateScene->Clear(); CHECK(privateScene->GetInstanceId() != oldId && !Kite::SceneData::FindInstance(oldId));
    Kite::JobSystem::WaitForAll(); services.Drain(); Kite::JobSystem::PumpMainThreadCompletions(); CHECK(completed() == 1 && jobsDestroyed() == 4);
    play->OnRuntimeStop(); CHECK(stops(playData) == 1 && dependencyStops() > 0 && Kite::ExtractRenderWorld(*play).DebugLines.empty() && snapshot.DebugLines.size() == 1);
    CHECK(submit(playRef.Scene)); editorModule.Stop(); module.Stop(); baseModule.Stop(); CHECK(jobsDestroyed() == 5);
    Kite::JobSystem::PumpMainThreadCompletions(); CHECK(completed() == 1);
    std::vector<std::string> errors; CHECK(!edit->ExtensionsReady(errors));
    CHECK(!api.GetComponent(api.User, owner, ref, "custom.plugin/Mover"));
    {
        Kite::SDK::SimulationScaleQueryResult qInactive{};
        const auto sInactive = static_cast<Kite::SDK::SimulationScaleStatus>(
            querySimScale(ref.Scene, 100ull, sizeof(qInactive), Kite::SDK::Version, &qInactive));
        CHECK(sInactive == Kite::SDK::SimulationScaleStatus::InactiveScope &&
              qInactive.Status == Kite::SDK::SimulationScaleStatus::InactiveScope);
        CHECK(static_cast<Kite::SDK::PhysicsStatus>(physicsAddImpulse(ref.Scene, 100ull, 1.0f, 0.0f, 0.0f)) ==
              Kite::SDK::PhysicsStatus::InactiveScope);
    }
    // Values and even an empty host wrapper pool retain their descriptors/code.
    edit->Clear(); reopened->Clear(); dataOnly->Clear(); assemblyScene->Clear(); play->Clear();
    CHECK(components() == 0 && contexts() == 1 && GetModuleHandleW(load.ModulePath.c_str()));
    edit.reset(); reopened.reset(); dataOnly.reset(); assemblyScene.reset(); play.reset(); privateScene.reset(); physics.reset();
    CHECK(contexts() == 0 && GetModuleHandleW(load.ModulePath.c_str())); snapshot.Clear();
    Kite::PluginRuntime::NativePlugin::CollectRetiredModules(); CHECK(!GetModuleHandleW(load.ModulePath.c_str()));
    // An unavailable required schema remains byte-preserved and blocks Play;
    // opaque entity references cannot be duplicated without a remapper.
    auto unavailable = std::make_shared<Kite::Scene>();
    CHECK(Kite::SceneSerializer(unavailable.get()).DeserializeFromString(serialized));
    errors.clear(); CHECK(!unavailable->ExtensionsReady(errors));
    CHECK(!unavailable->DuplicateEntity(unavailable->GetEntityByUUID(Kite::UUID(100))));
    CHECK(Kite::SceneSerializer(unavailable.get()).SerializeToString().find("KitePlugin_") != std::string::npos);
    unavailable->OnRuntimeStart(); CHECK(!unavailable->IsRuntimeActive() && unavailable->IsSimulationFaulted());
    unavailable.reset(); editorServices.Stop(); services.Stop(); Kite::Project::SetActive(nullptr);
    {
        Kite::PluginRuntime::RegistrationRegistry lateRegistry;
        Kite::PluginServiceSession lateServices(lateRegistry); CHECK(lateServices.Bind(error));
        auto lateLoad = load; lateServices.Attach(lateLoad);
        Kite::PluginRuntime::NativePlugin lateModule; CHECK(lateModule.Load(lateLoad, lateRegistry, error));
        auto lateScene = std::make_shared<Kite::Scene>(); auto lateEntity = lateScene->CreateEntity();
        const auto& lateApi = lateServices.Services(); const auto lateOwner = lateModule.GetHostApi()->owner_id;
        CHECK(lateApi.SetComponent(lateApi.User, lateOwner, {lateScene->GetInstanceId(), static_cast<std::uint64_t>(lateEntity.GetUUID())}, "custom.plugin/Mover", nullptr, 0));
        lateServices.Stop(); CHECK(lateApi.Log && lateApi.SetComponent && !lateApi.User);
        lateModule.Stop(); lateScene->Clear(); lateScene.reset();
        Kite::PluginRuntime::NativePlugin::CollectRetiredModules(); CHECK(!GetModuleHandleW(load.ModulePath.c_str()));
    }
    {
        auto counts = std::make_shared<HookCounts>();
        CHECK(Kite::SceneExtensionRegistry::Register("test.lifecycle", [counts](Kite::SceneData&) { return std::make_shared<CountingExtension>(counts); }));
        auto scene = std::make_unique<Kite::Scene>(); auto actor = scene->CreateEntity();
        scene->DestroyEntity(actor); CHECK(counts->Destroy == 1);
        scene->CreateEntity(); scene->Clear(); CHECK(counts->Clear == 1);
        scene.reset(); CHECK(counts->Clear == 2);
        Kite::SceneExtensionRegistry::Unregister("test.lifecycle");
    }
    done = true; std::cout << "Native components, clone/remap, persistence, phases/physics, owned jobs and retained rendering: PASS\n";
    return 0;
}
int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    try { return Run(argc, argv); } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
