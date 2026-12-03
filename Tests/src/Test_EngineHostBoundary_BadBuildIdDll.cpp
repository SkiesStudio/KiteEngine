#include <Kite/ScriptModule.hpp>

extern "C" {

    KITE_SCRIPT_API void Kite_InitializeScripts(Kite::ScriptRegisterCallback) {}

    KITE_SCRIPT_API void Kite_ShutdownScripts() {}

    KITE_SCRIPT_API uint32_t Kite_GetScriptCount() {
        return 0;
    }

    KITE_SCRIPT_API uint32_t Kite_GetScriptABIVersion() {
        return Kite::KITE_SCRIPT_ABI_VERSION;
    }

    KITE_SCRIPT_API uint64_t Kite_GetScriptBuildIdentity() {
        // Flip bit 57 (KITE_ENABLE_PROFILER) to simulate an incompatible script build configuration.
        return Kite::KITE_SCRIPT_BUILD_ID ^ (uint64_t(1) << 57);
    }

}
