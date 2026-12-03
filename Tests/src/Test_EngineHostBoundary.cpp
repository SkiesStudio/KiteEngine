#include <Kite/ScriptModule.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Log.hpp>
#include <Kite/Input.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/PhysicsEngine.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
    #ifndef NOMINMAX
    #define NOMINMAX
    #endif
    #include <windows.h>
#endif

namespace {

    struct KiteBoundaryProbeResult {
        void* JobScheduler = nullptr;
        const void* InputCtx = nullptr;
        bool GameplayInputBlocked = false;
        bool SpaceKeyPressed = false;
        bool PhysicsInitialized = false;
        bool JobDispatchedAndRan = false;
    };

    bool Check(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

} // namespace

int main() {
    bool ok = true;

    // 1. Verify Script Build Identity bitfield encoding
    ok &= Check(Kite::KITE_SCRIPT_ABI_VERSION == 5, "KITE_SCRIPT_ABI_VERSION must be 5");
#ifdef KITE_USE_ENGINE_DLL
    ok &= Check((Kite::KITE_SCRIPT_BUILD_ID & (uint64_t(1) << 59)) != 0,
                "Bit 59 (KITE_USE_ENGINE_DLL) must be set when linking KiteEngine DLL");
#else
    ok &= Check((Kite::KITE_SCRIPT_BUILD_ID & (uint64_t(1) << 59)) == 0,
                "Bit 59 (KITE_USE_ENGINE_DLL) must be clear when linking static engine");
#endif
#ifdef KITE_ENABLE_PROFILER
    ok &= Check((Kite::KITE_SCRIPT_BUILD_ID & (uint64_t(1) << 57)) != 0,
                "Bit 57 (KITE_ENABLE_PROFILER) must be set when profiler is enabled");
#else
    ok &= Check((Kite::KITE_SCRIPT_BUILD_ID & (uint64_t(1) << 57)) == 0,
                "Bit 57 (KITE_ENABLE_PROFILER) must be clear when profiler is disabled");
#endif

    // 2. Initialize host core/platform/physics subsystems
    Kite::Log::Init();
    Kite::JobSystem::Init();
    Kite::PhysicsEngine::Init();

    std::mutex logMutex;
    std::vector<std::string> capturedLogs;
    uint64_t sinkHandle = Kite::Log::AddCallbackSink(
        [&logMutex, &capturedLogs](Kite::LogLevel, std::string_view /*loggerName*/, std::string_view formattedMessage) {
            std::lock_guard<std::mutex> lock(logMutex);
            capturedLogs.emplace_back(formattedMessage);
        });

    auto hasLogSubstring = [&logMutex, &capturedLogs](const char* needle) -> bool {
        std::lock_guard<std::mutex> lock(logMutex);
        for (const auto& entry : capturedLogs) {
            if (entry.find(needle) != std::string::npos) return true;
        }
        return false;
    };

    Kite::InputContext sharedInputCtx{};
    sharedInputCtx.IsKeyPressedFn = [](Kite::KeyCode key) -> bool {
        return key == Kite::KeyCode::Space;
    };
    Kite::Input::SetInputContext(&sharedInputCtx);
    Kite::Input::SetGameplayInputBlocked(true);

    // Prepare isolated temporary directory for hot-reload shadow copies
    std::filesystem::path tempRoot =
        std::filesystem::temp_directory_path() / "KiteEngine" / "HostBoundarySoak";
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
    std::filesystem::create_directories(tempRoot, ec);

    const std::filesystem::path validSrcDll(KITE_TEST_VALID_SCRIPTS_DLL);
    const std::filesystem::path badSrcDll(KITE_TEST_BAD_BUILD_ID_SCRIPTS_DLL);
    const std::filesystem::path soakDll = tempRoot / "KiteScripts.dll";

    ok &= Check(std::filesystem::exists(validSrcDll), "Valid test script DLL missing");
    ok &= Check(std::filesystem::exists(badSrcDll), "Bad build ID test script DLL missing");
    ok &= Check(std::filesystem::copy_file(validSrcDll, soakDll, std::filesystem::copy_options::overwrite_existing, ec),
                "Failed to stage temporary KiteScripts.dll for soak");

    auto& reloadMgr = Kite::ScriptHotReloadManager::Get();
    ok &= Check(reloadMgr.SwitchProjectModule(soakDll), "Initial SwitchProjectModule(valid) must succeed");
    ok &= Check(reloadMgr.IsLoaded(), "HotReloadManager must report IsLoaded() after valid load");
    ok &= Check(Kite::ScriptRegistry::Has("BoundaryProbeScript"), "BoundaryProbeScript must be registered");

#ifdef _WIN32
    HMODULE loadedHandle = LoadLibraryW(reloadMgr.GetCurrentRuntimeDllPath().c_str());
    ok &= Check(loadedHandle != nullptr, "Failed to inspect loaded runtime script DLL handle");
    if (loadedHandle) {
        ok &= Check(GetProcAddress(loadedHandle, "Kite_SetInputContext") == nullptr,
                    "Kite_SetInputContext must NOT be exported in ABI v5 shared-engine script DLL");

        using ProbeFn = void (*)(KiteBoundaryProbeResult*);
        auto probeFn = reinterpret_cast<ProbeFn>(GetProcAddress(loadedHandle, "KiteTest_ProbeHostBoundary"));
        ok &= Check(probeFn != nullptr, "KiteTest_ProbeHostBoundary export missing");
        if (probeFn) {
            KiteBoundaryProbeResult probe{};
            probeFn(&probe);

            ok &= Check(hasLogSubstring("BoundaryDllProbe: HelloFromScriptDll"),
                        "Host Log callback must receive message emitted inside script DLL");
            ok &= Check(probe.JobScheduler == Kite::JobSystem::GetScheduler(),
                        "Script DLL must observe identical JobSystem scheduler pointer");
            ok &= Check(probe.JobDispatchedAndRan,
                        "JobSystem::Dispatch inside script DLL must run cleanly");
            ok &= Check(probe.InputCtx == Kite::Input::GetInputContext(),
                        "Script DLL must observe identical InputContext without Kite_SetInputContext");
            ok &= Check(probe.GameplayInputBlocked,
                        "Script DLL must observe host Input::IsGameplayInputBlocked() == true");
            ok &= Check(probe.SpaceKeyPressed,
                        "Script DLL must observe host Input::IsKeyPressed(Space) == true");
            ok &= Check(probe.PhysicsInitialized,
                        "Script DLL must observe PhysicsEngine::IsInitialized() == true");
        }
        FreeLibrary(loadedHandle);
    }
#endif

    // 3. 10-cycle hot-reload soak with an active scene entity
    {
        auto scene = std::make_shared<Kite::Scene>();
        Kite::Entity entity = scene->CreateEntity("ProbeEntity");
        entity.AddComponent<Kite::ScriptStackComponent>("BoundaryProbeScript");

        reloadMgr.RegisterScene(scene.get());
        const uint64_t initialGen = reloadMgr.GetModuleGeneration();

        for (int cycle = 0; cycle < 10; ++cycle) {
            Kite::HotReloadResult res = reloadMgr.Reload(scene, true);
            ok &= Check(res.Success, "Hot-reload soak cycle failed");
            ok &= Check(Kite::ScriptRegistry::Has("BoundaryProbeScript"),
                        "BoundaryProbeScript missing after hot-reload soak cycle");
        }

        ok &= Check(reloadMgr.GetModuleGeneration() == initialGen + 10,
                    "ModuleGeneration must increment once per reload cycle");
        ok &= Check(hasLogSubstring("BoundaryProbeScript: OnCreate executed"),
                    "BoundaryProbeScript::OnCreate must execute during hot-reload soak");

        // 4. Verify KITE_SCRIPT_BUILD_ID mismatch rejection
        {
            std::lock_guard<std::mutex> lock(logMutex);
            capturedLogs.clear();
        }
        ok &= Check(std::filesystem::copy_file(badSrcDll, soakDll, std::filesystem::copy_options::overwrite_existing, ec),
                    "Failed to overwrite soak DLL with mismatched build ID DLL");

        Kite::HotReloadResult badReload = reloadMgr.Reload(scene, true);
        ok &= Check(!badReload.Success,
                    "Reload must reject DLL with mismatched KITE_SCRIPT_BUILD_ID");
        ok &= Check(reloadMgr.IsLoaded() && Kite::ScriptRegistry::Has("BoundaryProbeScript"),
                    "Rejected reload must retain previously valid script module");

        ok &= Check(!reloadMgr.SwitchProjectModule(badSrcDll),
                    "SwitchProjectModule must return false for mismatched KITE_SCRIPT_BUILD_ID DLL");
        ok &= Check(!reloadMgr.IsLoaded(),
                    "Failed SwitchProjectModule must leave manager unloaded");

        reloadMgr.UnregisterScene(scene.get());
    }

    // 5. Clean teardown
    reloadMgr.Shutdown();
    Kite::Input::SetInputContext(nullptr);
    Kite::Input::SetGameplayInputBlocked(false);
    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();
    Kite::Log::RemoveCallbackSink(sinkHandle);
    Kite::Log::Shutdown();

    std::filesystem::remove_all(tempRoot, ec);

    if (!ok) {
        std::cerr << "KiteEngineHostBoundaryTests: FAIL\n";
        return 1;
    }

    std::cout << "KiteEngineHostBoundaryTests: PASS\n";
    return 0;
}
