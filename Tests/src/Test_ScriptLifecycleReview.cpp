#include <Kite/Scene.hpp>
#include <Kite/Components.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/SimulationDriver.hpp>
#include <Kite/Log.hpp>
#include <Kite/JobSystem.hpp>
#include <windows.h>
#include <iostream>
#include <thread>
namespace {
    int destroyed = 0, destructed = 0, failures = 0;
    void Sink(int event, int generation) {
        if (generation == 1) { destroyed += event == 1; destructed += event == 2; }
    }
    void Check(bool value, int line) { if (!value) { ++failures; std::cerr << "SCRIPT_REVIEW failure line=" << line << " destroyed=" << destroyed << " destructed=" << destructed << '\n'; } }
#define CHECK(expr) Check(bool(expr), __LINE__)
}
int main(int argc, char** argv) {
    if (argc != 8) return 2;
    Kite::Log::Init();
    Kite::JobSystem::Init(2);
    auto& reload = Kite::ScriptHotReloadManager::Get();
    CHECK(reload.Initialize(argv[1]));
    auto edit = std::make_shared<Kite::Scene>();
    auto play = std::make_shared<Kite::Scene>();
    auto preview = std::make_shared<Kite::Scene>();
    auto editEntity = edit->CreateEntity();
    auto playEntity = play->CreateEntity();
    auto previewEntity = preview->CreateEntity();
    editEntity.AddComponent<Kite::ScriptStackComponent>("ReviewScript");
    auto& playStack = playEntity.AddComponent<Kite::ScriptStackComponent>("ReviewScript");
    playStack.AddScript("ReviewScript", 10); // Second slot verifies per-(EntityUUID, SlotID) reload state preservation
    previewEntity.AddComponent<Kite::ScriptStackComponent>("ReviewScript");
    play->OnRuntimeStart();
    preview->OnRuntimeStart();
    auto oldFactory = editEntity.GetComponent<Kite::ScriptStackComponent>().PrimarySlot()->InstantiateScript;
    auto oldInstance = playEntity.GetComponent<Kite::ScriptStackComponent>().Slots[0].GetInstance();
    auto oldSecondInstance = playEntity.GetComponent<Kite::ScriptStackComponent>().Slots[1].GetInstance();
    CHECK(oldInstance != nullptr && oldSecondInstance != nullptr);

    // Cross-DLL entt access verified during OnCreate + DLL UI action registered
    auto* metadata = Kite::ScriptRegistry::GetMetadata("ReviewScript");
    CHECK(metadata != nullptr && metadata->Fields.size() >= 2);
    CHECK(metadata->Fields[1].GetValue<bool>(oldInstance));
    CHECK(play->GetUIDataContext().TriggerAction("Review.Ping"));

    const auto oldModulePath = reload.GetCurrentRuntimeDllPath();
    auto module = GetModuleHandleW(oldModulePath.c_str());
    CHECK(module != nullptr);
    auto setSink = reinterpret_cast<void(*)(void(*)(int, int))>(GetProcAddress(module, "KiteReview_SetSink"));
    if (!setSink) return 2;
    setSink(Sink);
    const auto generation = reload.GetModuleGeneration();
    bool externalInitialize = true, externalReload = true;
    std::thread external([&] {
        externalInitialize = reload.Initialize(argv[2]);
        externalReload = reload.Reload(nullptr, false).Success;
        reload.Shutdown();
    });
    external.join();
    CHECK(!externalInitialize && !externalReload);
    CHECK(reload.IsLoaded() && reload.GetModuleGeneration() == generation);
    for (int candidate : {3, 4, 5, 6}) {
        CHECK(!reload.Initialize(argv[candidate]));
        CHECK(reload.GetModuleGeneration() == generation);
        CHECK(playEntity.GetComponent<Kite::ScriptStackComponent>().Slots[0].GetInstance() == oldInstance);
        CHECK(editEntity.GetComponent<Kite::ScriptStackComponent>().PrimarySlot()->InstantiateScript == oldFactory);
    }
    metadata = Kite::ScriptRegistry::GetMetadata("ReviewScript");
    metadata->Fields[0].SetValue<float>(oldInstance, 23.0f);
    metadata->Fields[0].SetValue<float>(oldSecondInstance, 99.0f);

    // Remove the DLL UI action owner after reload vs testing pre-FreeLibrary teardown directly
    CHECK(reload.Initialize(argv[2]));
    CHECK(destroyed == 3 && destructed == 3);
    CHECK(GetModuleHandleW(oldModulePath.c_str()) == nullptr);
    CHECK(editEntity.GetComponent<Kite::ScriptStackComponent>().PrimarySlot()->InstantiateScript != oldFactory);
    auto* newInst0 = playEntity.GetComponent<Kite::ScriptStackComponent>().Slots[0].GetInstance();
    auto* newInst1 = playEntity.GetComponent<Kite::ScriptStackComponent>().Slots[1].GetInstance();
    CHECK(newInst0 != nullptr && newInst1 != nullptr);
    CHECK(previewEntity.GetComponent<Kite::ScriptStackComponent>().PrimarySlot()->GetInstance() != nullptr);
    metadata = Kite::ScriptRegistry::GetMetadata("ReviewScript");
    CHECK(metadata->Fields[0].GetValue<float>(newInst0) == 23.0f);
    CHECK(metadata->Fields[0].GetValue<float>(newInst1) == 99.0f);
    CHECK(metadata->Fields[1].GetValue<bool>(newInst0));

    // Verify pre-FreeLibrary barrier strips all owned UI actions
    play->OnPreScriptReload();
    CHECK(!play->GetUIDataContext().TriggerAction("Review.Ping"));
    play->OnPostScriptReload(true);
    newInst0 = playEntity.GetComponent<Kite::ScriptStackComponent>().Slots[0].GetInstance();
    newInst1 = playEntity.GetComponent<Kite::ScriptStackComponent>().Slots[1].GetInstance();
    CHECK(newInst0 != nullptr && newInst1 != nullptr);

    Kite::InputContext hardware;
    hardware.IsKeyPressedFn = [](Kite::KeyCode key) { return key == Kite::KeyCode::W; };
    Kite::Input::SetInputContext(&hardware);
    Kite::SimulationDriver driver;
    driver.AdvanceFrame(1.0f / 60.0f, *play);
    CHECK(metadata->Fields[0].GetValue<float>(newInst0) == 24.0f);
    CHECK(metadata->Fields[0].GetValue<float>(newInst1) == 100.0f);
    CHECK(playEntity.GetComponent<Kite::TransformComponent>().Translation.x == 2.0f);

    CHECK(!reload.Initialize(argv[7]));
    CHECK(reload.IsLoaded());
    CHECK(!play->IsRuntimeActive() && !preview->IsRuntimeActive());
    CHECK(play->IsSimulationFaulted());
    CHECK(driver.AdvanceFrame(1.0f, *play) == 0);
    CHECK(driver.IsPaused());
    reload.Shutdown();
    CHECK(!reload.IsLoaded());
    CHECK(!editEntity.GetComponent<Kite::ScriptStackComponent>().PrimarySlot()->InstantiateScript);
    Kite::Input::SetInputContext(nullptr);
    edit.reset(); play.reset(); preview.reset();
    Kite::JobSystem::Shutdown();
    std::cout << "SCRIPT_LIFECYCLE_REVIEW failures=" << failures << '\n';
    return failures ? 1 : 0;
}
