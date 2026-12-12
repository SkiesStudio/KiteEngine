#include <Kite/Application.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/Log.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/RHI/RHISwitcher.hpp>
#include <Kite/RHI/RHIPresentationContext.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Path.hpp>
#include "RuntimeLayer.hpp"
#include "RuntimeStartup.hpp"
#include "RuntimeRenderContext.hpp"
#include <exception>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

static void WriteCrashInfo(const char* title, DWORD code, void* addr, PEXCEPTION_POINTERS ep) {
    FILE* f = fopen("crash_runtime.log", "w");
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

        void* stack[64];
        unsigned short frames = CaptureStackBackTrace(0, 64, stack, NULL);
        fprintf(f, "\nCallstack Backtrace (%u frames):\n", frames);
        for (unsigned short i = 0; i < frames; ++i) {
            fprintf(f, "  [%02u] 0x%p\n", i, stack[i]);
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
    if (code == EXCEPTION_ACCESS_VIOLATION ||
        code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_PRIV_INSTRUCTION ||
        code == EXCEPTION_STACK_OVERFLOW ||
        code == EXCEPTION_DATATYPE_MISALIGNMENT ||
        code == EXCEPTION_ARRAY_BOUNDS_EXCEEDED ||
        code == EXCEPTION_FLT_DIVIDE_BY_ZERO ||
        code == EXCEPTION_INT_DIVIDE_BY_ZERO) {

        WriteCrashInfo("HARDWARE/SEH CRASH DETECTED VIA VEH", code, pExceptionPointers->ExceptionRecord->ExceptionAddress, pExceptionPointers);
        KITE_CRITICAL("RUNTIME CRASH DETECTED! Code: 0x{0:X}, Address: 0x{1:X}", code, (uint64_t)pExceptionPointers->ExceptionRecord->ExceptionAddress);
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
        FILE* f = fopen("crash_runtime.log", "a");
        if (f) {
            fprintf(f, "Exception what(): %s\n", e.what());
            fclose(f);
        }
    } catch (...) {
        FILE* f = fopen("crash_runtime.log", "a");
        if (f) {
            fprintf(f, "Exception what(): Unknown exception\n");
            fclose(f);
        }
    }
}

static void AbortHandler(int sig) {
    WriteCrashInfo("CRT SIGABRT CALLED", static_cast<DWORD>(sig), nullptr, nullptr);
}
#endif

int RuntimeMain(int argc, char** argv) {
#ifdef _WIN32
    AddVectoredExceptionHandler(1, VectoredCrashHandler);
    SetUnhandledExceptionFilter(VectoredCrashHandler);
    std::set_terminate(TerminateHandler);
    std::signal(SIGABRT, AbortHandler);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif

    try {
        std::string renderPolicyError;
        if (!Kite::RenderService::Get().ConfigureProductArguments(argc, argv, renderPolicyError))
            throw std::runtime_error(renderPolicyError);
        const auto renderPolicy = Kite::RenderService::Get().GetProductRollout();
        fprintf(stdout, "%s\n", renderPolicy.Summary.c_str());
        for (const auto& reason : renderPolicy.Reasons) fprintf(stderr, "Render fallback: %s\n", reason.c_str());
        std::filesystem::path projectPath;
        uint32_t frameLimit = 0;
        bool verifySimulation = false;
        int verifyWorld = 0;
        bool checkContent = false;
        bool verifyUISequence = false;
        bool requirePrewarmedShaders = false;
        bool syncRender = false;
        float fixedStepDt = 0.0f;
        std::filesystem::path captureFramePath;
        std::filesystem::path traceOutPath;
        auto rhiConfig = Kite::RHI::RHISwitcher::ParseCommandLine(argc, argv);
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--verify-world-partition") { verifyWorld = 1; verifySimulation = true; }
            else if (arg == "--verify-world-save") { verifyWorld = 2; verifySimulation = true; }
            else if (arg == "--verify-world-restore") { verifyWorld = 3; verifySimulation = true; }
            else if (arg == "--verify-simulation") verifySimulation = true;
            else if (arg == "--check-content") checkContent = true;
            else if (arg == "--ui-verify-sequence") verifyUISequence = true;
            else if (arg == "--sync-render") syncRender = true;
            else if (arg == "--require-prewarmed-shaders") requirePrewarmedShaders = true;
            else if (arg.rfind("--capture-frame=", 0) == 0) captureFramePath = Kite::PathFromUtf8(arg.substr(16));
            else if (arg.rfind("--trace-out=", 0) == 0) traceOutPath = Kite::PathFromUtf8(arg.substr(12));
            else if (arg.rfind("--fixed-step-dt=", 0) == 0) {
                fixedStepDt = std::stof(arg.substr(16));
                if (!(fixedStepDt > 0.0f && fixedStepDt <= 0.25f)) {
                    throw std::invalid_argument("--fixed-step-dt must be in (0, 0.25]");
                }
            }
            else if (arg.rfind("--frames=", 0) == 0) {
                size_t consumed = 0; const auto value = std::stoul(arg.substr(9),&consumed);
                if (consumed != arg.size()-9 || value == 0 || value > 1000000) throw std::invalid_argument("--frames requires an integer from 1 to 1000000");
                frameLimit = static_cast<uint32_t>(value);
            }
            else if (arg == "--project" && i + 1 < argc) projectPath = Kite::PathFromUtf8(argv[++i]);
            else if (arg.rfind("--project=", 0) == 0) projectPath = Kite::PathFromUtf8(arg.substr(10));
            else if (!arg.empty() && arg[0] != '-') projectPath = Kite::PathFromUtf8(arg);
        }

        const auto startup = Kite::PrepareRuntimeStartup(projectPath,rhiConfig);
        projectPath = startup.ProjectPath; rhiConfig = startup.Backend;
#if defined(KITE_SHIPPING)
        if (Kite::FileSystem::HasMountedPackage()) {
            requirePrewarmedShaders = true;
        }
#endif
        if (requirePrewarmedShaders) {
            Kite::RHI::RHIShaderCompiler::Get().SetAllowDXCFallback(false);
        }
        if (checkContent) {
            if (!startup.ProjectDefinition) throw std::runtime_error("Content preflight requires a project");
            Kite::Log::Init(); Kite::JobSystem::Init(4);
            struct StopJobs { ~StopJobs() { Kite::JobSystem::Shutdown(); } } stopJobs;
            Kite::Project::SetActive(startup.ProjectDefinition);
            Kite::InitializeCompiledScripts();
            Kite::RuntimeComposition composition;
            Kite::ValidateCompiledRuntimeContent(Kite::Project::GetAssetDirectory());
            KITE_INFO("Compiled Runtime content preflight passed");
            return 0;
        }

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

        Kite::ApplicationSpecification spec{
            .Name = "Kite Game Player",
            .Width = 1280,
            .Height = 720,
            .VSync = true,
            .Maximized = true
        };

        Kite::ImageTextureCache::SetSourceResolver(Kite::LoadImageSource);
        std::unique_ptr<Kite::Application> app;
        std::shared_ptr<Kite::RuntimeLayer> layer;
        Kite::RuntimeRenderContext* nativePresenter=nullptr;
        const bool effectiveSyncRender = syncRender || verifySimulation;
        bool productInitialized = false;
        if (effectiveSyncRender) {
            productInitialized = Kite::RHI::RHISwitcher::InitializeProduct(rhiConfig, [&](Kite::GraphicsAPI api) {
                try {
                    nativePresenter=nullptr;
                    spec.GraphicsBackend = api;
                    app = std::make_unique<Kite::Application>(spec);
                    app->RegisterService(std::make_shared<PhysicsApplicationService>());
                    auto presenter=std::make_unique<Kite::RuntimeRenderContext>(app->GetWindow(), true);
                    nativePresenter=presenter.get();app->SetRenderContext(std::move(presenter));
                    layer = std::make_shared<Kite::RuntimeLayer>(projectPath,startup.ProjectDefinition);
                    if (verifyUISequence) layer->SetVerifyUISequence(true);
                    if (fixedStepDt > 0.0f) layer->SetFixedStepDelta(fixedStepDt);
                    if (!traceOutPath.empty()) layer->SetTraceOutputPath(traceOutPath);
                    if (!captureFramePath.empty()) layer->SetCaptureFramePath(captureFramePath, frameLimit ? frameLimit : 5u);
                    app->PushLayer(layer);
                    return true;
                } catch (const std::exception& error) {
                    KITE_ERROR("Runtime backend candidate failed: {0}", error.what());
                    layer.reset();
                    app.reset();
                    return false;
                }
            });
        } else if (rhiConfig.PreferredBackend != Kite::RHI::RHIType::None || rhiConfig.RawArgument.empty()) {
            auto preferred = rhiConfig.PreferredBackend == Kite::RHI::RHIType::None
                ? Kite::RHI::RHIType::Direct3D12
                : rhiConfig.PreferredBackend;
            std::vector<Kite::RHI::RHIType> candidates{preferred};
            if (rhiConfig.AllowFallback) {
                candidates.push_back(preferred == Kite::RHI::RHIType::Direct3D12
                    ? Kite::RHI::RHIType::Vulkan
                    : Kite::RHI::RHIType::Direct3D12);
            }
            for (auto backend : candidates) {
                try {
                    nativePresenter = nullptr;
                    spec.GraphicsBackend = Kite::RHI::RHISwitcher::ToGraphicsAPI(backend);
                    app = std::make_unique<Kite::Application>(spec);
                    app->RegisterService(std::make_shared<PhysicsApplicationService>());
                    Kite::RHI::RHIDeviceDesc devDesc{};
                    devDesc.PreferredBackend = backend;
                    devDesc.AllowFallback = false;
                    devDesc.AdapterIndex = rhiConfig.AdapterIndex;
                    devDesc.EnableValidation = rhiConfig.EnableValidation;
                    auto presenter = std::make_unique<Kite::RuntimeRenderContext>(app->GetWindow(), false, devDesc);
                    nativePresenter = presenter.get();
                    app->SetRenderContext(std::move(presenter));
                    layer = std::make_shared<Kite::RuntimeLayer>(projectPath, startup.ProjectDefinition);
                    if (verifyUISequence) layer->SetVerifyUISequence(true);
                    if (fixedStepDt > 0.0f) layer->SetFixedStepDelta(fixedStepDt);
                    if (!traceOutPath.empty()) layer->SetTraceOutputPath(traceOutPath);
                    if (!captureFramePath.empty()) layer->SetCaptureFramePath(captureFramePath, frameLimit ? frameLimit : 5u);
                    app->PushLayer(layer);
                    productInitialized = true;
                    break;
                } catch (const std::exception& error) {
                    KITE_ERROR("Runtime backend candidate failed: {0}", error.what());
                    layer.reset();
                    app.reset();
                    nativePresenter = nullptr;
                }
            }
        }
        if (!productInitialized) throw std::runtime_error("No requested backend could initialize the Runtime");
        Kite::RegisterCoreEngineSubsystems();
        std::string subsystemInitError;
        if (!Kite::EngineSubsystemRegistry::Get().InitAll(&subsystemInitError)) {
            throw std::runtime_error(subsystemInitError);
        }
        KITE_INFO("Runtime render context: Native sampled presentation ({0}, {1})",
            Kite::RHI::RHITypeToString(Kite::RHI::RHISwitcher::GetActiveBackend()),
            effectiveSyncRender ? "--sync-render" : "async RenderWorker QueueCapacity=2");
        if (verifyWorld) layer->VerifyWorldPartition(verifyWorld);
        else if (verifySimulation) layer->VerifySimulationContract();
        else if (!app->Run(frameLimit)) throw std::runtime_error("Runtime rendering or presentation failed");
        if(!verifySimulation&&nativePresenter) {
            KITE_INFO("Runtime frames presented: {0}",nativePresenter->GetPresentCount());
            if(frameLimit&&nativePresenter->GetPresentCount()!=frameLimit)throw std::runtime_error("Bounded Runtime loop did not present all frames");
        }
        if (!verifySimulation && !checkContent) {
            auto& compiler = Kite::RHI::RHIShaderCompiler::Get();
            const uint64_t hits = compiler.GetPrewarmHitCount();
            const uint64_t dxc = compiler.GetDXCCompileCount();
            const int initFlag = compiler.IsInitialized() ? 1 : 0;
            fprintf(stdout, "Runtime shader cache stats: hits=%llu dxc=%llu initialized=%d\n",
                static_cast<unsigned long long>(hits),
                static_cast<unsigned long long>(dxc),
                initFlag);
            fflush(stdout);
            if (requirePrewarmedShaders && (dxc > 0 || initFlag != 0)) {
                throw std::runtime_error("Prewarmed shader enforcement violated: runtime invoked DXC");
            }
        }
        if (verifyUISequence && !layer->WasUISequenceVerified()) {
            throw std::runtime_error("Runtime UI verification sequence failed: pointer and keyboard actions did not both trigger");
        }
        if (!captureFramePath.empty() && !layer->WasCaptureCompleted()) {
            throw std::runtime_error("Runtime frame capture did not complete");
        }
    } catch (const std::exception& e) {
        KITE_CRITICAL("Unhandled Runtime Exception: {0}", e.what());
        fprintf(stderr, "[FATAL] Unhandled Runtime Exception: %s\n", e.what());
        if (Kite::RHI::RHIDevice::Get().IsInitialized() && Kite::RHI::RHIDevice::Get().IsOwnerThread()) {
            Kite::RHI::RHIDevice::Get().Shutdown();
        }
        return 1;
    } catch (...) {
        KITE_CRITICAL("Unhandled unknown exception caught in Runtime main!");
        fprintf(stderr, "[FATAL] Unhandled unknown exception caught in Runtime main!\n");
        if (Kite::RHI::RHIDevice::Get().IsInitialized() && Kite::RHI::RHIDevice::Get().IsOwnerThread()) {
            Kite::RHI::RHIDevice::Get().Shutdown();
        }
        return 1;
    }

    if (Kite::RHI::RHIDevice::Get().IsInitialized()) {
        return Kite::RHI::RHIDevice::Get().Shutdown() ? 0 : 1;
    }
    return 0;
}

#ifdef _WIN32
int wmain(int argc,wchar_t** arguments) {
    std::vector<std::string> storage; storage.reserve(argc);
    std::vector<char*> argv; argv.reserve(argc+1);
    for(int i=0;i<argc;++i) storage.push_back(Kite::PathToUtf8(arguments[i]));
    for(auto& argument:storage) argv.push_back(argument.data());
    argv.push_back(nullptr); return RuntimeMain(argc,argv.data());
}
#else
int main(int argc,char** argv) { return RuntimeMain(argc,argv); }
#endif
