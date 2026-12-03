#include <Kite/EngineSubsystems.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/Export.hpp>
#include <Kite/Log.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/PropertyReflection.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHISlangCompiler.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIPipeline.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kite {

    namespace {

        class LambdaEngineSubsystem final : public IEngineSubsystem {
        public:
            LambdaEngineSubsystem(std::string name, bool (*onInit)(), void (*onShutdown)())
                : m_Name(std::move(name)), m_OnInit(onInit), m_OnShutdown(onShutdown) {}

            std::string_view GetName() const override { return m_Name; }

            bool OnInit() override { return m_OnInit ? m_OnInit() : true; }

            void OnShutdown() override {
                if (m_OnShutdown) {
                    m_OnShutdown();
                }
            }

        private:
            std::string m_Name;
            bool (*m_OnInit)() = nullptr;
            void (*m_OnShutdown)() = nullptr;
        };

        void RegisterIfMissing(const char* name,
                               bool (*onInit)(),
                               void (*onShutdown)(),
                               std::vector<std::string> deps) {
            auto& reg = EngineSubsystemRegistry::Get();
            if (!reg.IsRegistered(name)) {
                reg.Register(std::make_shared<LambdaEngineSubsystem>(name, onInit, onShutdown), std::move(deps));
            }
        }

    } // namespace

    KITE_API const char* GetEngineBundleBuildTag() noexcept {
        return "KiteEngine";
    }

    KITE_API void RegisterCoreEngineSubsystems() {
        RegisterIfMissing("Log",
            []() -> bool {
                Log::Init();
                return true;
            },
            []() {
                Log::Shutdown();
            },
            {});

#if KITE_ENABLE_PROFILER
        RegisterIfMissing("ProfilerSession",
            []() -> bool {
                (void)ProfilerSession::Get();
                return true;
            },
            []() {
                ProfilerSession::Get().Shutdown();
            },
            { "Log" });

        RegisterIfMissing("JobSystem",
            []() -> bool {
                if (!JobSystem::IsInitialized()) {
                    JobSystem::Init();
                }
                return true;
            },
            []() {
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
            },
            { "Log", "ProfilerSession" });
#else
        RegisterIfMissing("JobSystem",
            []() -> bool {
                if (!JobSystem::IsInitialized()) {
                    JobSystem::Init();
                }
                return true;
            },
            []() {
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
            },
            { "Log" });
#endif

        ReflectionRegistry::RegisterSubsystem();

        RegisterIfMissing("ComponentCodecRegistry",
            []() -> bool {
                (void)ComponentCodecRegistry::Get();
                return true;
            },
            []() {},
            { "Log", "ReflectionRegistry" });

        RegisterIfMissing("RHIShaderLibrary",
            []() -> bool {
                (void)RHI::RHIShaderLibrary::Get();
                return true;
            },
            []() {
                RHI::RHIShaderLibrary::Get().Clear();
            },
            { "Log" });

        RegisterIfMissing("MemoryTelemetryRegistry",
            []() -> bool {
                (void)MemoryTelemetryRegistry::Get();
                return true;
            },
            []() {
                MemoryTelemetryRegistry::Get().Shutdown();
            },
            { "Log" });

        RegisterIfMissing("RHIDevice",
            []() -> bool {
                (void)RHI::RHIDevice::Get();
                return true;
            },
            []() {
                if (RHI::RHIDevice::Get().IsInitialized()) {
                    RHI::RHIDevice::Get().Shutdown();
                }
            },
            { "Log", "MemoryTelemetryRegistry", "JobSystem" });

        RegisterIfMissing("RHIShaderCompiler",
            []() -> bool {
                (void)RHI::RHIShaderCompiler::Get();
                return true;
            },
            []() {
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            },
            { "Log", "RHIShaderLibrary" });

        RegisterIfMissing("RHISlangCompiler",
            []() -> bool {
                (void)RHI::RHISlangCompiler::Get();
                return true;
            },
            []() {},
            { "Log" });

        RegisterIfMissing("RHIBindlessRegistry",
            []() -> bool {
                (void)RHI::RHIBindlessRegistry::Get();
                return true;
            },
            []() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
            },
            { "RHIDevice" });

        RegisterIfMissing("RHIPipelineCache",
            []() -> bool {
                (void)RHI::RHIPipelineCache::Get();
                return true;
            },
            []() {
                RHI::RHIPipelineCache::Get().Clear();
            },
            { "RHIDevice" });

        RegisterIfMissing("SurfaceTagRegistry",
            []() -> bool {
                (void)SurfaceTagRegistry::Get();
                return true;
            },
            []() {
                SurfaceTagRegistry::Get().Clear();
            },
            { "Log" });

        RegisterIfMissing("RuntimeRenderTargetRegistry",
            []() -> bool {
                (void)RuntimeRenderTargetRegistry::Get();
                return true;
            },
            []() {
                RuntimeRenderTargetRegistry::Get().ReleaseAllNative();
            },
            { "RHIDevice" });

        RegisterIfMissing("AnimationResourceCache",
            []() -> bool {
                (void)AnimationResourceCache::Get();
                return true;
            },
            []() {
                AnimationResourceCache::Get().Clear();
            },
            { "Log" });

        RegisterIfMissing("ScriptHotReloadManager",
            []() -> bool {
                (void)ScriptHotReloadManager::Get();
                return true;
            },
            []() {
                ScriptHotReloadManager::Get().Shutdown();
            },
            { "Log", "JobSystem" });

        RegisterIfMissing("RHIMeshRegistry",
            []() -> bool {
                (void)RHIMeshRegistry::Get();
                return true;
            },
            []() {
                RHIMeshRegistry::Get().Shutdown();
            },
            { "RHIDevice" });

        RegisterIfMissing("RenderService",
            []() -> bool {
                (void)RenderService::Get();
                return true;
            },
            []() {
                if (RenderService::Get().IsInitialized()) {
                    RenderService::Get().Shutdown();
                }
            },
            { "RHIDevice", "RHIBindlessRegistry", "RHIPipelineCache", "RHIShaderCompiler", "RuntimeRenderTargetRegistry", "RHIMeshRegistry" });
    }

} // namespace Kite
