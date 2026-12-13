#include "EditorStartup.hpp"
#include "EditorStartupConfig.hpp"
#include "EditorSplashScreen.hpp"
#include "EditorPreferences.hpp"
#include <Kite/Application.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/ScriptCompiler.hpp>
#include <Kite/Log.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHISwitcher.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/Profiler.hpp>
#include "EditorLayer.hpp"
#include "EditorRenderContext.hpp"
#include "VisualCapture.hpp"
#include "MaterialPreviewVerify.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
namespace Kite::Editor { int VerifyWorldPartition(const std::filesystem::path&); }
#include <exception>
#include <csignal>
#include <cstdio>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

static void WriteCrashInfo(const char* title, DWORD code, void* addr, PEXCEPTION_POINTERS ep) {
    FILE* f = fopen("D:\\WorkSpace\\KiteEngine\\crash.log", "w");
    if (!f) f = fopen("crash.log", "w");
    if (f) {
        fprintf(f, "=== %s ===\n", title);
        fprintf(f, "Exception Code: 0x%08lX\n", (unsigned long)code);
        fprintf(f, "Faulting Address: 0x%p\n", addr);
        if (ep && ep->ExceptionRecord && code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2) {
            ULONG_PTR accessType = ep->ExceptionRecord->ExceptionInformation[0];
            ULONG_PTR targetAddr = ep->ExceptionRecord->ExceptionInformation[1];
            fprintf(f, "Access Violation: Attempted to %s memory at 0x%p\n",
                accessType == 0 ? "READ" : (accessType == 1 ? "WRITE" : "EXECUTE"),
                (void*)targetAddr);
        }

        HANDLE hProcess = GetCurrentProcess();
        SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
        SymInitialize(hProcess, "D:\\WorkSpace\\KiteEngine\\build\\Editor\\Release;.;", TRUE);

        void* stack[64];
        unsigned short frames = CaptureStackBackTrace(0, 64, stack, NULL);
        fprintf(f, "\nCallstack Backtrace (%u frames):\n", frames);
        for (unsigned short i = 0; i < frames; ++i) {
            DWORD64 displacement = 0;
            char buffer[sizeof(SYMBOL_INFO) + 256 * sizeof(TCHAR)];
            PSYMBOL_INFO pSymbol = (PSYMBOL_INFO)buffer;
            pSymbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            pSymbol->MaxNameLen = 255;

            IMAGEHLP_LINE64 lineInfo = {};
            lineInfo.SizeOfStruct = sizeof(IMAGEHLP_LINE64);
            DWORD displacementLine = 0;

            if (SymFromAddr(hProcess, (DWORD64)stack[i], &displacement, pSymbol)) {
                fprintf(f, "  [%02u] 0x%p %s + 0x%llX", i, stack[i], pSymbol->Name, displacement);
                if (SymGetLineFromAddr64(hProcess, (DWORD64)stack[i], &displacementLine, &lineInfo)) {
                    fprintf(f, " (%s:%lu)", lineInfo.FileName, lineInfo.LineNumber);
                }
                fprintf(f, "\n");
            } else {
                fprintf(f, "  [%02u] 0x%p\n", i, stack[i]);
            }
        }
        fflush(f);
        fclose(f);
    }
}

static LONG WINAPI VectoredCrashHandler(PEXCEPTION_POINTERS pExceptionPointers) {
    if (!pExceptionPointers || !pExceptionPointers->ExceptionRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    DWORD code = pExceptionPointers->ExceptionRecord->ExceptionCode;
    // Intercept fatal hardware exceptions and access violations
    if (code == EXCEPTION_ACCESS_VIOLATION ||
        code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_PRIV_INSTRUCTION ||
        code == EXCEPTION_STACK_OVERFLOW ||
        code == EXCEPTION_DATATYPE_MISALIGNMENT ||
        code == EXCEPTION_ARRAY_BOUNDS_EXCEEDED ||
        code == EXCEPTION_FLT_DIVIDE_BY_ZERO ||
        code == EXCEPTION_INT_DIVIDE_BY_ZERO) {

        WriteCrashInfo("HARDWARE/SEH CRASH DETECTED VIA VEH", code, pExceptionPointers->ExceptionRecord->ExceptionAddress, pExceptionPointers);
        KITE_CRITICAL("CRASH DETECTED! Code: 0x{0:X}, Address: 0x{1:X}", code, (uint64_t)pExceptionPointers->ExceptionRecord->ExceptionAddress);
        fflush(stderr);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void TerminateHandler() {
    WriteCrashInfo("CRT TERMINATE CALLED (unhandled exception or abort)", 0xE0000001, nullptr, nullptr);
    try {
        auto ex = std::current_exception();
        if (ex) std::rethrow_exception(ex);
    } catch (const std::exception& e) {
        FILE* f = fopen("D:\\WorkSpace\\KiteEngine\\crash.log", "a");
        if (f) {
            fprintf(f, "Exception what(): %s\n", e.what());
            fclose(f);
        }
    } catch (...) {
        FILE* f = fopen("D:\\WorkSpace\\KiteEngine\\crash.log", "a");
        if (f) {
            fprintf(f, "Exception what(): Unknown exception\n");
            fclose(f);
        }
    }
}

static void AbortHandler(int sig) {
    WriteCrashInfo("CRT SIGABRT CALLED", static_cast<DWORD>(sig), nullptr, nullptr);
}

static std::atomic<DWORD> g_MainThreadId{0};
static std::atomic<int> g_ActiveCtrlCallbacks{0};
static std::mutex g_ShutdownSyncMutex;
static std::condition_variable g_ShutdownSyncCv;
static bool g_EditorShutdownComplete = false;

static BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType) {
    switch (ctrlType) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_LOGOFF_EVENT:
        case CTRL_SHUTDOWN_EVENT: {
            struct CallbackCountGuard {
                CallbackCountGuard() noexcept { g_ActiveCtrlCallbacks.fetch_add(1, std::memory_order_acq_rel); }
                ~CallbackCountGuard() noexcept { g_ActiveCtrlCallbacks.fetch_sub(1, std::memory_order_acq_rel); }
            } countGuard;

            Kite::Application::RequestExternalShutdown();
            const DWORD mainTid = g_MainThreadId.load(std::memory_order_acquire);
            if (mainTid != 0) {
                PostThreadMessageW(mainTid, WM_NULL, 0, 0);
            }

            // Hold Windows console teardown until EditorMain finishes Application/PluginSession/RHI cleanup.
            const auto waitBudget = (ctrlType == CTRL_CLOSE_EVENT || ctrlType == CTRL_LOGOFF_EVENT || ctrlType == CTRL_SHUTDOWN_EVENT)
                ? std::chrono::milliseconds(4500)
                : std::chrono::milliseconds(15000);
            std::unique_lock<std::mutex> lock(g_ShutdownSyncMutex);
            g_ShutdownSyncCv.wait_for(lock, waitBudget, [] { return g_EditorShutdownComplete; });
            return TRUE;
        }
        default:
            return FALSE;
    }
}

struct ConsoleShutdownGuard {
    ConsoleShutdownGuard() noexcept {
        Kite::Application::ResetExternalShutdown();
        g_MainThreadId.store(GetCurrentThreadId(), std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(g_ShutdownSyncMutex);
            g_EditorShutdownComplete = false;
        }
        SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
    }
    ~ConsoleShutdownGuard() noexcept {
        {
            std::lock_guard<std::mutex> lock(g_ShutdownSyncMutex);
            g_EditorShutdownComplete = true;
        }
        g_ShutdownSyncCv.notify_all();
        for (int i = 0; i < 200 && g_ActiveCtrlCallbacks.load(std::memory_order_acquire) > 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
        g_MainThreadId.store(0, std::memory_order_release);
    }
};
#endif

int EditorMain(int argc, char** argv) {
#ifdef _WIN32
    AddVectoredExceptionHandler(1, VectoredCrashHandler);
    SetUnhandledExceptionFilter(VectoredCrashHandler);
    std::set_terminate(TerminateHandler);
    std::signal(SIGABRT, AbortHandler);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    ConsoleShutdownGuard consoleShutdownGuard;
#endif

    std::string renderPolicyError;
    if (!Kite::RenderService::Get().ConfigureProductArguments(argc, argv, renderPolicyError)) {
        fprintf(stderr, "%s\n", renderPolicyError.c_str()); return 1;
    }
    const auto renderPolicy = Kite::RenderService::Get().GetProductRollout();
    fprintf(stdout, "%s\n", renderPolicy.Summary.c_str());
    for (const auto& reason : renderPolicy.Reasons) fprintf(stderr, "Render fallback: %s\n", reason.c_str());
    // Explicit projects override the build-configured development sample.
    std::filesystem::path requestedProject;
    std::filesystem::path capturePlanPath;
    std::filesystem::path verifyPreviewAssetPath;
    std::filesystem::path verifyPreviewOutputPath = "build/m51_material_preview.png";
    std::optional<bool> verifyPreviewTess;
    std::string verifyGeometryRoute;
    bool verifyMeasuredGrass = false;
    float verifyGroundElevation = 0.f;
    Kite::MaterialPreviewPreset verifyPreviewPreset = Kite::MaterialPreviewPreset::DarkStudio;
    bool emptyProject = false;
    bool verifyEmptyStartup = false;
    bool verifyStartup = false;
    bool verifyProfilerPanel = false;
    bool verifyDebugDraw = false;
    bool verifySimulation = false;
    bool verifyPluginWorkflow = false;
    bool verifyPluginRecovery = false;
    bool safeMode = false;
    bool autoBuildPlugins = false;
    bool syncRender = false;
    bool verifyRestartExit = false, verifyRestartFrameFailure = false;
    std::string expectedPluginPlan, restartChannel;
    Kite::PluginRestartSnapshot expectedPluginSnapshot;
    bool hasPluginGeneration = false;
    unsigned long restartParent = 0;
    std::string startupRejection;
    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "--empty-project") emptyProject = true;
        else if (argument == "--safe-mode" || argument == "--recovery") safeMode = true;
        else if (argument == "--sync-render") syncRender = true;
        else if (argument == "--verify-restart-exit") verifyRestartExit = true;
        else if (argument == "--verify-restart-frame-failure") verifyRestartFrameFailure = true;
        else if (argument.rfind("--expected-plugin-plan=", 0) == 0) expectedPluginPlan = argument.substr(23);
        else if (argument.starts_with("--expected-plugin-generation=")) {
            const auto path = argument.substr(std::string("--expected-plugin-generation=").size());
            hasPluginGeneration = true; expectedPluginSnapshot.Generation = path == "none" ? std::filesystem::path{} : Kite::PathFromUtf8(path);
        }
        else if (argument.starts_with("--expected-plugin-receipts=")) expectedPluginSnapshot.ReceiptSet = argument.substr(std::string("--expected-plugin-receipts=").size());
        else if (argument == "--auto-build-plugins") autoBuildPlugins = true;
        else if (argument.rfind("--restart-channel=", 0) == 0) restartChannel = argument.substr(18);
        else if (argument.rfind("--restart-parent=", 0) == 0) {
            try { std::size_t consumed = 0; auto text = argument.substr(17); restartParent = std::stoul(text, &consumed); if (consumed != text.size()) return 1; }
            catch (...) { return 1; }
        }
        else if (argument == "--verify-empty-startup") verifyEmptyStartup = true;
        else if (argument == "--verify-startup") verifyStartup = true;
        else if (argument == "--verify-profiler-panel") { verifyProfilerPanel = true; verifyStartup = true; }
        else if (argument == "--verify-debug-draw") { verifyDebugDraw = true; verifyStartup = true; }
        else if (argument == "--verify-simulation") verifySimulation = true;
        else if (argument == "--verify-plugin-workflow") verifyPluginWorkflow = true;
        else if (argument == "--verify-plugin-recovery") { verifyPluginRecovery = true; verifyStartup = true; }
        else if (argument.rfind("--verify-startup-rejection=", 0) == 0) startupRejection = argument.substr(27);
        else if (argument == "--project" && i + 1 < argc) requestedProject = Kite::PathFromUtf8(argv[++i]);
        else if (argument.rfind("--project=", 0) == 0) requestedProject = Kite::PathFromUtf8(argument.substr(10));
        else if (argument.rfind("--capture-plan=", 0) == 0) capturePlanPath = Kite::PathFromUtf8(argument.substr(15));
        else if (argument == "--verify-material-preview" && i + 1 < argc) verifyPreviewAssetPath = Kite::PathFromUtf8(argv[++i]);
        else if (argument.rfind("--verify-material-preview=", 0) == 0) verifyPreviewAssetPath = Kite::PathFromUtf8(argument.substr(26));
        else if (argument == "--output" && i + 1 < argc) verifyPreviewOutputPath = Kite::PathFromUtf8(argv[++i]);
        else if (argument.rfind("--output=", 0) == 0) verifyPreviewOutputPath = Kite::PathFromUtf8(argument.substr(9));
        else if (argument == "--tess") verifyPreviewTess = true;
        else if (argument == "--measured-grass") verifyMeasuredGrass = true;
        else if (argument == "--ground-front") verifyGroundElevation = 85.f;
        else if (argument == "--ground-low") verifyGroundElevation = 15.f;
        else if (argument == "--expect-geometry" && i + 1 < argc) verifyGeometryRoute = argv[++i];
        else if (argument == "--no-tess") verifyPreviewTess = false;
        else if (argument == "--preset" && i + 1 < argc) {
            const std::string p = argv[++i];
            if (p == "neutral") verifyPreviewPreset = Kite::MaterialPreviewPreset::NeutralGrey;
            else if (p == "outdoor") verifyPreviewPreset = Kite::MaterialPreviewPreset::OutdoorSky;
            else if (p == "checker") verifyPreviewPreset = Kite::MaterialPreviewPreset::Checkerboard;
            else verifyPreviewPreset = Kite::MaterialPreviewPreset::DarkStudio;
        }
        else {
            const auto candidate = Kite::PathFromUtf8(argument);
            if (candidate.extension() == ".kiteproj" || candidate.extension() == ".kiteproject")
                requestedProject = candidate;
        }
    }
    Kite::PluginRestartChild restartChild;
    const bool restarting = !restartChannel.empty() || restartParent != 0 || !expectedPluginPlan.empty();
    if (restarting) {
        std::string error;
        const bool hasStrictSnapshot = hasPluginGeneration && !expectedPluginSnapshot.ReceiptSet.empty();
        if (expectedPluginPlan.empty() || (!autoBuildPlugins && !hasStrictSnapshot) || requestedProject.empty() || safeMode ||
            !restartChild.Connect(restartChannel, restartParent, error,
                                  autoBuildPlugins ? std::chrono::seconds(300) : std::chrono::seconds(120))) {
            fprintf(stderr, "Invalid restart handoff: %s\n", error.c_str()); return 1;
        }
    }

    // Headless CLI Cooker / Exporter
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--verify-world-partition") {
            if (i+2 >= argc || std::string_view(argv[i+1]) != "--output" || !argv[i+2][0]) {
                fprintf(stderr,"--verify-world-partition requires --output <directory>\n");
                return 2;
            }
            return Kite::Editor::VerifyWorldPartition(Kite::PathFromUtf8(argv[i+2]));
        }
        if (arg == "--export" || arg == "--cook") {
            Kite::Log::Init();
            std::filesystem::path outDir = "Export";
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                outDir = Kite::PathFromUtf8(argv[++i]);
            }
            Kite::CookSettings settings;
            if (requestedProject.empty() || !Kite::Project::Load(requestedProject)) {
                KITE_ERROR("CLI export requires an explicit valid --project path.");
                return 1;
            }
            settings.ProjectPath = requestedProject;
            settings.AssetDirectory = Kite::Project::GetAssetDirectory();
            settings.OutputDirectory = outDir;
            settings.BakeMeshesToBinary = true;
            settings.IncludeShaders = true;
            settings.CopyExecutables = arg == "--export";
            const auto environment = Kite::GetPluginSessionEnvironment();
            const auto pluginRoot = Kite::Project::GetProjectDirectory() / "Plugins";
            const auto catalog = Kite::Plugin::Discover({{environment.EnginePlugins, pluginRoot}, {pluginRoot}});
            const auto selected = Kite::Plugin::Resolve(catalog, Kite::Project::GetActive()->GetConfig().SelectedPlugins, Kite::Plugin::ProductKind::Editor);
            if (!selected.IsValid()) { KITE_ERROR("CLI export rejected: selected plugins cannot be resolved"); return 1; }
            Kite::JobSystem::Init(4);
            struct StopJobs { ~StopJobs() { Kite::JobSystem::Shutdown(); } } stopJobs;
            ImGuiContext* validationContext = ImGui::CreateContext();
            struct DestroyContext { ImGuiContext* Context; ~DestroyContext() { ImGui::DestroyContext(Context); } } destroyContext{validationContext};
            Kite::PluginBuildRequest pluginBuild;
            pluginBuild.CMake = environment.CMake; pluginBuild.SdkDirectory = environment.SdkDirectory;
            pluginBuild.ProjectDirectory = Kite::Project::GetProjectDirectory();
            pluginBuild.Generator = environment.Generator; pluginBuild.GeneratorToolset = environment.GeneratorToolset; pluginBuild.GeneratorInstance = environment.GeneratorInstance;
            pluginBuild.Plan = Kite::Plugin::CreateBuildPlan(selected, Kite::Plugin::ProductKind::Editor, environment.Configuration, environment.SdkFingerprint, environment.ToolchainFingerprint);
            std::atomic_bool cancel{false};
            const auto validationBuild = Kite::BuildPlugins(pluginBuild, cancel);
            if (!validationBuild.Success) { KITE_ERROR("Plugin validation build failed: {0}", validationBuild.Error); return 1; }
            Kite::PluginProjectSession validationSession(environment);
            std::string error;
            if (!validationSession.Bind(error) || !validationSession.Open(Kite::Project::GetActive(), requestedProject)) { KITE_ERROR("Cannot activate plugin data preflight: {0} {1}", error, validationSession.Error()); return 1; }
            settings.ValidatePluginDocument = Kite::ValidatePluginAssetDocument;
            settings.InspectAssetDependencies = Kite::InspectEditorAssetDependencies;
            std::string uiErr;
            if (!Kite::SceneUISystem::ValidateProjectCanvasAssets(settings.AssetDirectory, uiErr)) {
                KITE_ERROR("UI Canvas preflight failed: {0}", uiErr);
                return 1;
            }
            auto request = Kite::GetRuntimeBuildRequest(); request.ProjectPath = requestedProject;
            for (int option = 1; option < argc; ++option) {
                const std::string value = argv[option];
                if (value.starts_with("--runtime-configuration=")) request.Configuration = value.substr(24);
                else if (value.starts_with("--derived-cache=") && value.size() > 16)
                    settings.DerivedCacheDirectory = std::filesystem::absolute(Kite::PathFromUtf8(value.substr(16)));
                else if (value == "--profile=Shipping" || value == "--profile=shipping") settings.Profile = Kite::CookProfile::Shipping;
                else if (value == "--profile=Development" || value == "--profile=development") settings.Profile = Kite::CookProfile::Development;
            }
            if (!Kite::FreezeRuntimeBuildRequest(request, error) || !Kite::ValidateRuntimeBuildDocuments(request, settings.ValidatePluginDocument, error)) { KITE_ERROR("Product preflight failed: {0}", error); return 1; }
            settings.OutputDirectory = std::filesystem::absolute(outDir.is_absolute() ? outDir : requestedProject.parent_path() / outDir);
            settings.CancelFlag = &cancel;
            if (settings.CopyExecutables) {
                const auto built = Kite::BuildRuntime(request, cancel);
                if (!built.Success || !Kite::BindRuntimeExport(request, built, settings, error)) { KITE_ERROR("Runtime export build failed: {0} {1}; log: {2}", built.Error, error, Kite::PathToUtf8(built.LogPath)); return 1; }
                KITE_INFO("Runtime product build: {0}; generation: {1}", Kite::PathToUtf8(built.ProductBuildDirectory), Kite::PathToUtf8(built.GenerationDirectory));
            } else if (!Kite::BindRuntimeCook(request, settings, error)) { KITE_ERROR("Snapshot cook failed: {0}", error); return 1; }

            auto res = Kite::ProjectCooker::CookProject(settings);
            if (res.Success) {
                KITE_INFO("CLI Export Succeeded! Created {0} ({1} assets, {2} KB, receipt={3}, sha256={4})",
                    Kite::PathToUtf8(res.PackagePath), res.TotalAssetsCooked, res.PackageSizeBytes / 1024,
                    Kite::PathToUtf8(res.ReceiptPath), res.PackageSHA256);
                return 0;
            } else {
                KITE_ERROR("CLI Export Failed: {0}", res.ErrorMessage);
                return 1;
            }
        }
    }
    const auto startupPath = Kite::ResolveEditorStartupProject(
        requestedProject, KITE_EDITOR_DEFAULT_PROJECT, emptyProject || verifyEmptyStartup || verifySimulation);
    if (requestedProject.empty() && startupPath.empty() && !emptyProject && !verifyEmptyStartup &&
        std::string(KITE_EDITOR_DEFAULT_PROJECT).size() != 0)
        KITE_WARN("Configured development project is unavailable; opening an empty project: {0}", KITE_EDITOR_DEFAULT_PROJECT);

    // Parse RHI Switcher command line flags (--rhi=dx12, --rhi=vulkan)
    Kite::RHI::RHIBackendConfig rhiConfig = Kite::RHI::RHISwitcher::ParseCommandLine(argc, argv);

    // If no explicit CLI backend was provided, inspect Project configuration
    if (rhiConfig.RawArgument.empty()) {
        const auto& projPath = startupPath;
        if (std::filesystem::exists(projPath)) {
            auto tempProj = Kite::Project::New();
            Kite::ProjectSerializer serializer(tempProj);
            if (serializer.Deserialize(projPath)) {
                const std::string& b = tempProj->GetConfig().RHIBackend;
                if (b == "Direct3D12" || b == "dx12" || b == "d3d12") {
                    rhiConfig.PreferredBackend = Kite::RHI::RHIType::Direct3D12;
                } else if (b == "Vulkan" || b == "vulkan" || b == "vk") {
                    rhiConfig.PreferredBackend = Kite::RHI::RHIType::Vulkan;
                } else if (b == "OpenGL" || b == "opengl" || b == "gl") {
                    KITE_WARN("Project config specifies retired OpenGL backend; using Direct3D12/Vulkan instead.");
                }
            }
        }
    }

    Kite::GraphicsAPI activeAPI = Kite::GraphicsAPI::None;
    bool startupRejected = false;
    bool productReady = false;
    Kite::RHI::ScopedRHIFault startupFault([&](std::string_view operation) -> std::optional<nri::Result> {
        if (restarting && verifyRestartFrameFailure && productReady && operation == "QueuePresent" &&
            Kite::Application::Get().GetCompletedFrameCount() == 4) return nri::Result::FAILURE;
        if (!startupRejection.empty() && operation == startupRejection &&
            (!startupRejected || startupRejection == "CreateDevice")) {
            startupRejected = true;
            KITE_INFO("STARTUP_FAULT_REACHED {0}", operation);
            return nri::Result::FAILURE;
        }
        return {};
    });

    // Enclose every product return/exception, including rejected restart
    // candidates. Application locals unwind before device callbacks retire;
    // process caches must still exist when those callbacks run.
    struct ProductDeviceCleanup {
        ~ProductDeviceCleanup() {
            Kite::RHIMeshRegistry::Get().Shutdown();
            Kite::RHI::RHIDevice::Get().Shutdown();
        }
    } deviceCleanup;
    try {
        bool captureCompleted = false;
        class PhysicsApplicationService final : public Kite::IApplicationService {
        public:
            const char* GetName() const override { return "Physics"; }
            void OnInit() override {
                if (!Kite::PhysicsEngine::IsInitialized()) {
                    Kite::PhysicsEngine::Init();
                }
            }
            void OnShutdown() override {
                if (Kite::PhysicsEngine::IsInitialized()) {
                    Kite::PhysicsEngine::Shutdown();
                }
            }
        };

        bool verifyPreviewCompleted = false;
        const bool noSplashEnv = []() {
            if (const char* v = std::getenv("KITE_NO_SPLASH")) {
                return std::string_view(v) == "1";
            }
            return false;
        }();
        const bool suppressSplash = noSplashEnv ||
                                    restarting ||
                                    verifyEmptyStartup ||
                                    verifyStartup ||
                                    verifyProfilerPanel ||
                                    verifyDebugDraw ||
                                    verifySimulation ||
                                    verifyPluginWorkflow ||
                                    verifyPluginRecovery ||
                                    verifyRestartExit ||
                                    verifyRestartFrameFailure ||
                                    !verifyPreviewAssetPath.empty() ||
                                    !capturePlanPath.empty() ||
                                    !startupRejection.empty();

        std::string projectDisplayName = startupPath.empty()
            ? std::string("Empty Project")
            : Kite::PathToUtf8(startupPath.stem());
        const char* backendDisplayName =
            (rhiConfig.PreferredBackend == Kite::RHI::RHIType::Vulkan) ? "Vulkan 1.3" : "Direct3D 12";

        Kite::EditorSplashScreen splash;
        if (!suppressSplash) {
            splash.Start(projectDisplayName, backendDisplayName);
            splash.SetProgress(0.05f, "Opening project...", projectDisplayName);
        }

        struct ShaderEventCallbackGuard {
            ~ShaderEventCallbackGuard() {
                Kite::RHI::RHIShaderCompiler::Get().SetCompileEventCallback({});
            }
        } shaderEventGuard;

        if (!suppressSplash) {
            Kite::RHI::RHIShaderCompiler::Get().SetCompileEventCallback(
                [&splash](std::string_view shaderName, std::string_view entryPoint, bool cacheHit) {
                    splash.RecordShaderEvent(shaderName, entryPoint, cacheHit);
                });
        }

        Kite::ApplicationSpecification spec{
            .Name = "Kite Editor",
            .Width = 1280,
            .Height = 720,
            .VSync = Kite::EditorPreferences::LoadVSync(),
            .Maximized = true,
            .StartHidden = !suppressSplash,
            .CustomTitlebar = true,
            .GraphicsBackend = activeAPI
        };

        {
            auto startupProject = Kite::OpenEditorStartupProject(startupPath);
            if (!startupProject) {
                KITE_ERROR("Could not open the selected startup project.");
                return 1;
            }
            std::unique_ptr<Kite::Application> app;
            std::shared_ptr<EditorLayer> editorLayer;
            const bool initialized = Kite::RHI::RHISwitcher::InitializeProduct(rhiConfig, [&](Kite::GraphicsAPI api) {
                try {
                    activeAPI = api;
                    spec.GraphicsBackend = api;
                    if (!suppressSplash) {
                        const char* activeLabel = (api == Kite::GraphicsAPI::Vulkan) ? "Vulkan 1.3" : "Direct3D 12";
                        splash.SetProgress(0.10f, "Initializing graphics device & window...", activeLabel);
                    }
                    app = std::make_unique<Kite::Application>(spec);
                    app->RegisterService(std::make_shared<PhysicsApplicationService>());
                    if (!suppressSplash) {
                        splash.SetProgress(0.18f, "Initializing UI context & swapchain...", {});
                    }
                    app->SetUIContext(std::make_unique<Kite::ImGuiLayer>(Kite::ToImGuiBackend(api)));
                    auto* ui = static_cast<Kite::ImGuiLayer*>(app->GetUIContext());
                    const bool enableAsyncRender = !syncRender && Kite::EditorPreferences::LoadUseAsyncRenderThread();
                    app->SetRenderContext(std::make_unique<Kite::EditorRenderContext>(app->GetWindow(), ui, enableAsyncRender));
                    if (Kite::RHI::ScopedRHIFault::Invoke("ProductUI", [] { return nri::Result::SUCCESS; }) != nri::Result::SUCCESS)
                        throw std::runtime_error("Injected rejection after native UI readiness");
                    editorLayer = std::make_shared<EditorLayer>(startupPath);
                    if (!suppressSplash) {
                        editorLayer->SetStartupProgressCallback([&splash](float fraction, std::string_view stage, std::string_view detail) {
                            splash.SetProgress(fraction, stage, detail);
                        });
                    }
                    if (restarting && !autoBuildPlugins) editorLayer->SetExpectedPluginSnapshot(expectedPluginSnapshot);
                    if (safeMode) editorLayer->GetPluginsPanel().SetSafeMode(true);
                    app->PushLayer(editorLayer);
                    if (Kite::RHI::ScopedRHIFault::Invoke("ProductRenderer", [] { return nri::Result::SUCCESS; }) != nri::Result::SUCCESS)
                        throw std::runtime_error("Injected rejection after Editor renderer readiness");
                    return true;
                } catch (const std::exception& error) {
                    KITE_ERROR("Product backend candidate failed: {0}", error.what());
                    editorLayer.reset();
                    app.reset();
                    Kite::RHIMeshRegistry::Get().Shutdown();
                    return false;
                }
            });
            if (!initialized) {
                KITE_ERROR("No requested backend could initialize the complete Editor");
                return 1;
            }
            if (!suppressSplash) {
                splash.SetProgress(0.98f, "Initializing engine subsystems...", {});
            }
            Kite::RegisterCoreEngineSubsystems();
            {
                class EditorScriptCompilerSubsystem final : public Kite::IEngineSubsystem {
                public:
                    std::string_view GetName() const override { return "ScriptCompiler"; }
                    bool OnInit() override { (void)Kite::ScriptCompiler::Get(); return true; }
                    void OnShutdown() override {
                        Kite::ScriptCompiler::Get().Cancel();
                        Kite::ScriptCompiler::Get().WaitForCompletion();
                    }
                };
                Kite::EngineSubsystemRegistry::Get().Register(
                    std::make_shared<EditorScriptCompilerSubsystem>(),
                    { "Log", "JobSystem", "ScriptHotReloadManager" });
            }
            std::string subsystemInitError;
            if (!Kite::EngineSubsystemRegistry::Get().InitAll(&subsystemInitError)) {
                KITE_ERROR("Engine subsystem initialization failed: {0}", subsystemInitError);
                return 1;
            }
            {
                const auto& shaderCompiler = Kite::RHI::RHIShaderCompiler::Get();
                KITE_INFO("Editor startup shader cache summary: disk_hits={0}, prewarm_hits={1}, dxc_compiles={2}",
                          shaderCompiler.GetDiskCacheHitCount(),
                          shaderCompiler.GetPrewarmHitCount(),
                          shaderCompiler.GetDXCCompileCount());
            }
            if (!suppressSplash) {
                Kite::RHI::RHIShaderCompiler::Get().SetCompileEventCallback({});
                splash.SetProgress(1.0f, "Ready — launching Kite Editor...", {});
                splash.Close();
                app->GetWindow().Show();
            }
            if (restarting) {
                const auto* session = editorLayer->GetPluginSession();
                if (!session || session->GetStatus() != Kite::PluginProjectSession::Status::Active ||
                    session->ActiveFingerprint() != expectedPluginPlan) {
                    KITE_ERROR("Restart rejected: plugin plan or verified generation changed before child startup"); return 1;
                }
                const auto expectedBackend = rhiConfig.PreferredBackend;
                if (Kite::ToImGuiBackend(activeAPI) != Kite::ToImGuiBackend(Kite::RHI::RHISwitcher::ToGraphicsAPI(expectedBackend)))
                    { KITE_ERROR("Restart rejected: requested graphics backend did not initialize"); return 1; }
                struct RestartHandshake final : Kite::Layer {
                    Kite::PluginRestartChild& Child;
                    bool Committed = false;
                    bool ExitAfterCommit;
                    RestartHandshake(Kite::PluginRestartChild& child, bool exitAfterCommit) : Child(child), ExitAfterCommit(exitAfterCommit) {}
                    void OnImGuiRender() override {
                        if (Committed) return;
                        std::string error;
                        if (Kite::Application::Get().GetCompletedFrameCount() >= 5 && !Child.Ready(error)) throw std::runtime_error(error);
                        const auto state = Child.Poll(error);
                        if (state == Kite::PluginRestartChild::Result::Failed) throw std::runtime_error(error);
                        Committed = state == Kite::PluginRestartChild::Result::Committed;
                        if (Committed && ExitAfterCommit) Kite::Application::Get().Close();
                    }
                };
                app->PushLayer(std::make_shared<RestartHandshake>(restartChild, verifyRestartExit));
            }
            productReady = true;
            if (!startupRejection.empty() && !startupRejected) throw std::runtime_error("Startup rejection probe did not reach the requested operation");
            if (verifyEmptyStartup || verifyStartup) {
                if (verifyProfilerPanel) {
#if KITE_ENABLE_PROFILER
                    Kite::ProfilerSession::Get().SetPaused(false);
                    Kite::ProfilerSession::Get().SetEnabled(true);
#endif
                    editorLayer->SetTelemetryVisible(true);
                }
                if (verifyDebugDraw) {
                    Kite::ViewportDebugDrawSettings dbg{};
                    dbg.Enabled = true;
                    dbg.ShowPhysicsDebug = true;
                    dbg.ShowEntityBounds = true;
                    dbg.ShowLightVolumes = true;
                    dbg.ShowReflectionProbes = true;
                    dbg.ShowExtensionDebug = true;
                    dbg.DepthTestEnabled = true;
                    editorLayer->SetViewportDebugDrawSettings(dbg);
                }
                // Check after the Editor's UI each frame: panels may mutate the scene.
                struct StartupVerifier final : Kite::Layer {
                    std::shared_ptr<EditorLayer> Editor;
                    unsigned Frames = 0;
                    bool RequireEmpty;
                    bool RequireRecovery;
                    bool RequireProfiler;
                    bool RequireDebugDraw;
                    std::filesystem::path ExpectedProjectDirectory = Kite::Project::GetProjectDirectory();
                    StartupVerifier(std::shared_ptr<EditorLayer> editor, bool requireEmpty, bool requireRecovery, bool requireProfiler, bool requireDebugDraw)
                        : Editor(std::move(editor)), RequireEmpty(requireEmpty), RequireRecovery(requireRecovery), RequireProfiler(requireProfiler), RequireDebugDraw(requireDebugDraw) {}
                    void OnImGuiRender() override {
                        if (Kite::Project::GetProjectDirectory() != ExpectedProjectDirectory)
                            throw std::runtime_error("Editor startup project changed unexpectedly");
                        if (RequireEmpty && (Editor->GetSceneEntityCount() != 0 ||
                            !Kite::Project::GetActive()->GetConfig().StartScene.empty() ||
                            !std::filesystem::is_empty(Kite::Project::GetAssetDirectory())))
                            throw std::runtime_error("Editor empty startup verification failed after UI frame");
                        if (RequireRecovery && (!Editor->GetPluginSession() || !Editor->GetPluginSession()->IsSafeMode() || Editor->GetPluginSession()->HasNativeModules()))
                            throw std::runtime_error("Plugin recovery startup did not disable native modules");
                        if (RequireProfiler) {
                            constexpr Kite::ProfilerPanelTab kTabs[] = {
                                Kite::ProfilerPanelTab::CPUFlamegraph,
                                Kite::ProfilerPanelTab::GPUPasses,
                                Kite::ProfilerPanelTab::MemoryVRAM,
                                Kite::ProfilerPanelTab::PhysicsDiagnostics,
                                Kite::ProfilerPanelTab::CPUFlamegraph
                            };
                            Editor->SetProfilerPanelTab(kTabs[std::min<unsigned>(Frames, 4u)]);
                        }
                        if (++Frames == 5) {
                            if (auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext())) {
                                rc->DrainAndWait(5000u, false);
                            }
                            Editor->SyncRenderWorkerCounters();
                            if (Editor->GetFailedViewCount() != 0 || Editor->GetSuccessfulViewCount() == 0)
                                throw std::runtime_error("Editor startup verification failed: scene views were not rendered successfully");
                            if (RequireDebugDraw) {
                                const uint32_t lineCount = Kite::RenderService::Get().GetPhysicsDebugLineCount();
                                if (lineCount == 0u)
                                    throw std::runtime_error("Debug draw verification failed: zero RHI debug lines submitted");
                                KITE_INFO("DebugDraw verification: PASS ({0} debug lines rendered across 5 frames)", lineCount);
                            } else if (RequireProfiler) {
                                const auto renderDiag = Kite::RenderService::Get().GetLastFrameDiagnostics();
                                if (renderDiag.Passes.empty())
                                    throw std::runtime_error("ProfilerPanel verification failed: Main frame RenderDiagnostics passes empty");
#if KITE_ENABLE_PROFILER
                                if (Kite::ProfilerSession::Get().GetRecentFrames().empty())
                                    throw std::runtime_error("ProfilerPanel verification failed: ProfilerSession history empty");
                                Kite::ProfilerSession::Get().SetEnabled(false);
#endif
                                KITE_INFO("ProfilerPanel verification: PASS ({0} render passes across 4 tabs)", renderDiag.Passes.size());
                            } else if (RequireEmpty)
                                KITE_INFO("Editor empty startup verification: PASS (0 entities, 0 assets, no start scene; 5 UI frames)");
                            else
                                KITE_INFO("Editor startup verification: PASS (project '{0}', {1} entities; 5 UI frames)",
                                    Kite::PathToUtf8(ExpectedProjectDirectory), Editor->GetSceneEntityCount());
                            Kite::Application::Get().Close();
                        }
                    }
                };
                if (verifyEmptyStartup && !requestedProject.empty()) throw std::runtime_error("Empty startup verification requires an untitled project");
                app->PushLayer(std::make_shared<StartupVerifier>(editorLayer, verifyEmptyStartup, verifyPluginRecovery, verifyProfilerPanel, verifyDebugDraw));
            }
            if (verifyPluginWorkflow) { editorLayer->VerifyPluginWorkflow(); app->Close(); }
            else if (verifySimulation) editorLayer->VerifySimulationContract();
            else {
                if (!capturePlanPath.empty()) app->PushLayer(Kite::CreateEditorVisualCaptureLayer(editorLayer, capturePlanPath, captureCompleted));
                if (!verifyPreviewAssetPath.empty()) {
                    app->PushLayer(Kite::CreateMaterialPreviewVerifyLayer(
                        verifyPreviewAssetPath, verifyPreviewOutputPath, verifyPreviewTess, verifyPreviewPreset,
                        verifyPreviewCompleted, verifyGeometryRoute, verifyMeasuredGrass, verifyGroundElevation));
                }
                if (!app->Run()) throw std::runtime_error("Editor rendering or presentation failed");
                if (!capturePlanPath.empty() && !captureCompleted && !Kite::Application::IsExternalShutdownRequested())
                    throw std::runtime_error("Editor closed before the capture plan completed");
                if (!verifyPreviewAssetPath.empty() && !verifyPreviewCompleted && !Kite::Application::IsExternalShutdownRequested())
                    throw std::runtime_error("Editor closed before --verify-material-preview completed");
            }
            KITE_INFO("Main: Application run loop completed, now destroying app object...");
        }

        if (Kite::RHI::RHIDevice::Get().IsInitialized()) {
            Kite::RHIMeshRegistry::Get().Shutdown();
            Kite::RHI::RHIDevice::Get().Shutdown();
        }
        fprintf(stdout, "Main: Kite Editor exited cleanly!\n");
        fflush(stdout);
    } catch (const std::exception& e) {
        KITE_CRITICAL("Unhandled C++ Exception: {0}", e.what());
        fprintf(stderr, "[FATAL] Unhandled C++ Exception: %s\n", e.what());
        FILE* f = fopen("D:\\WorkSpace\\KiteEngine\\crash.log", "w");
        if (f) {
            fprintf(f, "Unhandled C++ Exception: %s\n", e.what());
            fclose(f);
        }
        fflush(stderr);
        return 1;
    } catch (...) {
        KITE_CRITICAL("Unhandled unknown exception caught in main!");
        fprintf(stderr, "[FATAL] Unhandled unknown exception caught in main!\n");
        FILE* f = fopen("D:\\WorkSpace\\KiteEngine\\crash.log", "w");
        if (f) {
            fprintf(f, "Unhandled unknown exception caught in main!\n");
            fclose(f);
        }
        fflush(stderr);
        return 1;
    }

    return 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t** arguments) {
    std::vector<std::string> storage; storage.reserve(argc);
    std::vector<char*> argv; argv.reserve(argc + 1);
    for (int i = 0; i < argc; ++i) storage.push_back(Kite::PathToUtf8(arguments[i]));
    for (auto& argument : storage) argv.push_back(argument.data());
    argv.push_back(nullptr); return EditorMain(argc, argv.data());
}
#else
int main(int argc, char** argv) { return EditorMain(argc, argv); }
#endif
