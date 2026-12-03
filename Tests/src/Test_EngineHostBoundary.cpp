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
#include <Kite/Profiler.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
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
#if KITE_ENABLE_PROFILER
            auto& prof = Kite::ProfilerSession::Get();
            prof.ClearHistory();
            prof.SetPaused(false);
            prof.SetEnabled(true);
            prof.BeginFrame(777ull);
#endif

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

    // 5. Clean teardown of script boundary state + cross-DLL profiler string interning UAF proof (M24-D2.3)
    reloadMgr.Shutdown();
#if KITE_ENABLE_PROFILER
    {
        auto& prof = Kite::ProfilerSession::Get();
        prof.EndFrame();
#ifdef _WIN32
        ok &= Check(GetModuleHandleW(L"KiteScripts.dll") == nullptr,
                    "KiteScripts.dll must be completely unmapped before post-FreeLibrary ExportChromeTraceJson");
#endif
        const std::filesystem::path uafTracePath = tempRoot / "cross_dll_uaf_proof.json";
        ok &= Check(prof.ExportChromeTraceJson(uafTracePath),
                    "ExportChromeTraceJson after unloading script DLL must succeed without UAF");
        std::ifstream traceIn(uafTracePath, std::ios::binary);
        const std::string traceContent((std::istreambuf_iterator<char>(traceIn)), std::istreambuf_iterator<char>());
        ok &= Check(traceContent.find("ScriptDll::CrossDllProbeScope") != std::string::npos,
                    "Exported trace after FreeLibrary must retain interned cross-DLL scope name in KiteEngine.dll heap");
        prof.SetEnabled(false);
        prof.ClearHistory();
    }
#endif
    Kite::Input::SetInputContext(nullptr);
    Kite::Input::SetGameplayInputBlocked(false);
    Kite::PhysicsEngine::Shutdown();
    Kite::Log::RemoveCallbackSink(sinkHandle);

    // 6. Shader VFS transitive include hashing + ReloadModifiedShaders (M24-C2.2)
    {
        const std::filesystem::path shaderTemp =
            std::filesystem::temp_directory_path() / "KiteEngine" / "ShaderVfsBoundary";
        std::filesystem::remove_all(shaderTemp, ec);
        std::filesystem::create_directories(shaderTemp, ec);

        auto writeText = [](const std::filesystem::path& p, const std::string& content) {
            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            out.write(content.data(), static_cast<std::streamsize>(content.size()));
        };

        const std::filesystem::path hlsliPath = shaderTemp / "VfsBoundaryCommon.hlsli";
        const std::filesystem::path hlslPath = shaderTemp / "VfsBoundaryTest.hlsl";
        writeText(hlsliPath, "static const float kVfsScale = 1.0f;\n");
        writeText(hlslPath, "#include \"VfsBoundaryCommon.hlsli\"\nfloat4 VSMain(float3 p : POSITION) : SV_Position { return float4(p * kVfsScale, 1.0f); }\n");

        auto& shaderLib = Kite::RHI::RHIShaderLibrary::Get();
        shaderLib.Clear();
        shaderLib.SetShaderRootDirectory(shaderTemp);

        Kite::RHI::LoadedShaderSource loaded;
        std::string loadErr;
        ok &= Check(shaderLib.LoadShader("VfsBoundaryTest.hlsl", loaded, &loadErr),
                    "RHIShaderLibrary::LoadShader must load temp VFS shader");
        bool hasTransitive = false;
        for (const auto& dep : loaded.TransitiveDependencies) {
            if (dep.filename() == "VfsBoundaryCommon.hlsli") {
                hasTransitive = true;
                break;
            }
        }
        ok &= Check(hasTransitive, "LoadedShaderSource::TransitiveDependencies must record included .hlsli");

        Kite::RHI::RHIShaderCompileDesc cd{};
        cd.Source = loaded.Source;
        cd.SourcePath = loaded.VirtualPath;
        cd.IncludeDirs = loaded.IncludeDirs;
        cd.EntryPoint = "VSMain";
        cd.Stage = Kite::RHI::RHIShaderStage::Vertex;
        cd.Format = Kite::RHI::RHIShaderFormat::DXIL;
        const auto keyBefore = Kite::RHI::RHIShaderCompiler::Get().ComputeContentKey(cd);

        bool callbackFired = false;
        const uint64_t cbHandle = shaderLib.RegisterReloadCallback([&](const std::vector<std::string>& changed) {
            for (const auto& name : changed) {
                if (name == "VfsBoundaryTest.hlsl") callbackFired = true;
            }
        });

        writeText(hlsliPath, "static const float kVfsScale = 2.5f;\n");
        const auto prevTime = std::filesystem::last_write_time(hlsliPath, ec);
        if (!ec) {
            std::filesystem::last_write_time(hlsliPath, prevTime + std::chrono::seconds(2), ec);
        }

        const auto modified = shaderLib.ReloadModifiedShaders();
        shaderLib.UnregisterReloadCallback(cbHandle);
        ok &= Check(std::find(modified.begin(), modified.end(), "VfsBoundaryTest.hlsl") != modified.end(),
                    "ReloadModifiedShaders must detect transitive .hlsli edit");
        ok &= Check(callbackFired, "ReloadModifiedShaders must notify registered reload callback");

        Kite::RHI::LoadedShaderSource reloaded;
        ok &= Check(shaderLib.LoadShader("VfsBoundaryTest.hlsl", reloaded, &loadErr),
                    "RHIShaderLibrary::LoadShader must succeed after reload");
        cd.Source = reloaded.Source;
        cd.IncludeDirs = reloaded.IncludeDirs;
        const auto keyAfter = Kite::RHI::RHIShaderCompiler::Get().ComputeContentKey(cd);
        ok &= Check(!(keyBefore == keyAfter),
                    "ComputeContentKey must change when transitive .hlsli content changes");

        shaderLib.SetShaderRootDirectory({});
        shaderLib.Clear();
        std::filesystem::remove_all(shaderTemp, ec);
    }

    // 7. EngineSubsystemRegistry DAG topological ordering, cycle detection, and reverse teardown (M24-C2.1/C2.2)
    {
        class ProbeSubsystem final : public Kite::IEngineSubsystem {
        public:
            ProbeSubsystem(std::string name, std::vector<std::string>& log)
                : m_Name(std::move(name)), m_Log(log) {}
            std::string_view GetName() const override { return m_Name; }
            bool OnInit() override { m_Log.push_back("init:" + m_Name); return true; }
            void OnShutdown() override { m_Log.push_back("shutdown:" + m_Name); }
        private:
            std::string m_Name;
            std::vector<std::string>& m_Log;
        };

        auto& reg = Kite::EngineSubsystemRegistry::Get();
        reg.ResetForTests();

        std::vector<std::string> events;
        reg.Register(std::make_shared<ProbeSubsystem>("Tail", events), { "Mid" });
        reg.Register(std::make_shared<ProbeSubsystem>("Root", events), {});
        reg.Register(std::make_shared<ProbeSubsystem>("Mid", events), { "Root" });

        std::string dagErr;
        const auto order = reg.ResolveStartupOrder(&dagErr);
        ok &= Check(order.size() == 3 && order[0] == "Root" && order[1] == "Mid" && order[2] == "Tail",
                    "ResolveStartupOrder must topologically sort dependencies regardless of registration order");
        ok &= Check(reg.InitAll(&dagErr), "EngineSubsystemRegistry::InitAll must succeed on acyclic DAG");
        reg.ShutdownAll();
        const auto shutdownOrder = reg.GetLastShutdownOrder();
        ok &= Check(shutdownOrder.size() == 3 &&
                    shutdownOrder[0] == "Tail" && shutdownOrder[1] == "Mid" && shutdownOrder[2] == "Root",
                    "EngineSubsystemRegistry::ShutdownAll must execute in strict reverse topological order");
        ok &= Check(events.size() == 6 && events[3] == "shutdown:Tail" && events[4] == "shutdown:Mid" && events[5] == "shutdown:Root",
                    "ProbeSubsystem lifecycle callbacks must run in reverse topological order");

        reg.ResetForTests();
        reg.Register(std::make_shared<ProbeSubsystem>("CycleA", events), { "CycleB" });
        reg.Register(std::make_shared<ProbeSubsystem>("CycleB", events), { "CycleA" });
        ok &= Check(reg.ResolveStartupOrder(&dagErr).empty() && !dagErr.empty(),
                    "ResolveStartupOrder must reject cyclic subsystem dependencies");

        reg.ResetForTests();
        Kite::RegisterCoreEngineSubsystems();
        dagErr.clear();
        const auto coreOrder = reg.ResolveStartupOrder(&dagErr);
        auto indexOf = [&coreOrder](std::string_view name) -> ptrdiff_t {
            for (size_t i = 0; i < coreOrder.size(); ++i) {
                if (coreOrder[i] == name) return static_cast<ptrdiff_t>(i);
            }
            return -1;
        };
        ok &= Check(!coreOrder.empty(), "RegisterCoreEngineSubsystems must produce valid acyclic DAG");
#if KITE_ENABLE_PROFILER
        ok &= Check(indexOf("ProfilerSession") >= 0 &&
                    indexOf("Log") < indexOf("ProfilerSession") &&
                    indexOf("ProfilerSession") < indexOf("JobSystem"),
                    "ProfilerSession must initialize after Log and before JobSystem");
#endif
        ok &= Check(indexOf("Log") >= 0 && indexOf("Log") < indexOf("JobSystem"),
                    "Log must initialize before JobSystem");
        ok &= Check(indexOf("MemoryTelemetryRegistry") >= 0 &&
                    indexOf("MemoryTelemetryRegistry") < indexOf("RHIDevice"),
                    "MemoryTelemetryRegistry must initialize before RHIDevice");
        ok &= Check(indexOf("JobSystem") < indexOf("RHIDevice"),
                    "JobSystem must initialize before RHIDevice");
        ok &= Check(indexOf("RHIDevice") < indexOf("RenderService") &&
                    indexOf("RHIMeshRegistry") < indexOf("RenderService") &&
                    indexOf("RHIPipelineCache") < indexOf("RenderService") &&
                    indexOf("RHIBindlessRegistry") < indexOf("RenderService"),
                    "RenderService must initialize after RHIDevice and GPU resource registries");
        ok &= Check(indexOf("RHIShaderLibrary") < indexOf("RHIShaderCompiler"),
                    "RHIShaderLibrary must initialize before RHIShaderCompiler");

        ok &= Check(reg.InitAll(&dagErr), "Core subsystems InitAll must succeed");
        reg.ShutdownAll();
        const auto coreShutdown = reg.GetLastShutdownOrder();
        auto shutdownIndexOf = [&coreShutdown](std::string_view name) -> ptrdiff_t {
            for (size_t i = 0; i < coreShutdown.size(); ++i) {
                if (coreShutdown[i] == name) return static_cast<ptrdiff_t>(i);
            }
            return -1;
        };
        ok &= Check(!coreShutdown.empty() &&
                    shutdownIndexOf("RenderService") >= 0 &&
                    shutdownIndexOf("RenderService") < shutdownIndexOf("RHIDevice") &&
                    shutdownIndexOf("RHIDevice") < shutdownIndexOf("JobSystem") &&
                    shutdownIndexOf("JobSystem") < shutdownIndexOf("Log"),
                    "Core ShutdownAll must tear down RenderService -> RHIDevice -> JobSystem -> Log");
#if KITE_ENABLE_PROFILER
        ok &= Check(shutdownIndexOf("JobSystem") >= 0 &&
                    shutdownIndexOf("ProfilerSession") >= 0 &&
                    shutdownIndexOf("JobSystem") < shutdownIndexOf("ProfilerSession") &&
                    shutdownIndexOf("ProfilerSession") < shutdownIndexOf("Log"),
                    "ProfilerSession must shut down strictly after JobSystem and before Log");
#endif
        reg.ResetForTests();
    }

    std::filesystem::remove_all(tempRoot, ec);

    if (!ok) {
        std::cerr << "KiteEngineHostBoundaryTests: FAIL\n";
        return 1;
    }

    std::cout << "KiteEngineHostBoundaryTests: PASS\n";
    return 0;
}
