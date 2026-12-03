#include <Kite/ScriptModule.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/Log.hpp>
#include <Kite/Input.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/Profiler.hpp>

#include <atomic>

namespace {

    class BoundaryProbeScript final : public Kite::ScriptableEntity {
    public:
        void OnCreate() override {
            KITE_INFO("BoundaryProbeScript: OnCreate executed");
        }
    };

} // namespace

KITE_REGISTER_SCRIPT(BoundaryProbeScript)

struct KiteBoundaryProbeResult {
    void* JobScheduler = nullptr;
    const void* InputCtx = nullptr;
    bool GameplayInputBlocked = false;
    bool SpaceKeyPressed = false;
    bool PhysicsInitialized = false;
    bool JobDispatchedAndRan = false;
};

extern "C" {

    KITE_SCRIPT_API void Kite_InitializeScripts(Kite::ScriptRegisterCallback registerCallback) {
        if (!registerCallback) {
            KITE_ERROR("Test_EngineHostBoundary_ValidScriptDll: null registerCallback");
            return;
        }
        const auto& scripts = Kite::ScriptModuleRegistry::GetRegisteredScripts();
        for (const auto& [name, meta] : scripts) {
            registerCallback(name.c_str(), &meta);
        }
    }

    KITE_SCRIPT_API void Kite_ShutdownScripts() {
        KITE_INFO("Test_EngineHostBoundary_ValidScriptDll: ShutdownScripts");
    }

    KITE_SCRIPT_API uint32_t Kite_GetScriptCount() {
        return static_cast<uint32_t>(Kite::ScriptModuleRegistry::GetRegisteredScripts().size());
    }

    KITE_SCRIPT_API uint32_t Kite_GetScriptABIVersion() {
        return Kite::KITE_SCRIPT_ABI_VERSION;
    }

    KITE_SCRIPT_API uint64_t Kite_GetScriptBuildIdentity() {
        return Kite::KITE_SCRIPT_BUILD_ID;
    }

    KITE_SCRIPT_API void KiteTest_ProbeHostBoundary(KiteBoundaryProbeResult* outResult) {
        if (!outResult) return;

        KITE_PROFILE_SCOPE("ScriptDll::CrossDllProbeScope");
        KITE_INFO("BoundaryDllProbe: HelloFromScriptDll");

        outResult->JobScheduler = Kite::JobSystem::GetScheduler();
        outResult->InputCtx = Kite::Input::GetInputContext();
        outResult->GameplayInputBlocked = Kite::Input::IsGameplayInputBlocked();
        outResult->SpaceKeyPressed = Kite::Input::IsKeyPressed(Kite::KeyCode::Space);
        outResult->PhysicsInitialized = Kite::PhysicsEngine::IsInitialized();

        std::atomic<bool> ran{ false };
        Kite::JobHandle job = Kite::JobSystem::Dispatch([&ran]() {
            ran.store(true, std::memory_order_release);
        });
        job.Wait();
        outResult->JobDispatchedAndRan = ran.load(std::memory_order_acquire);
    }

}
