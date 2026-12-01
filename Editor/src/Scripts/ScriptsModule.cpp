#include <Kite/ScriptModule.hpp>
#include <Kite/Input.hpp>
#include <Kite/Log.hpp>

#if __has_include("AutoScripts.inc")
    #include "AutoScripts.inc"
#endif

struct GLFWwindow;

extern "C" {

    KITE_SCRIPT_API void Kite_SetInputContext(void* context) {
        if (context) {
            const auto* inputCtx = static_cast<const Kite::InputContext*>(context);
            if (inputCtx->IsKeyPressedFn != nullptr) {
                Kite::Input::SetInputContext(inputCtx);
            } else {
                Kite::Input::SetContext(static_cast<GLFWwindow*>(context));
            }
        }
    }

    KITE_SCRIPT_API void Kite_InitializeScripts(Kite::ScriptRegisterCallback registerCallback) {
        if (!registerCallback) {
            KITE_ERROR("Kite_InitializeScripts called with null registerCallback!");
            return;
        }

        const auto& scripts = Kite::ScriptModuleRegistry::GetRegisteredScripts();
        KITE_INFO("KiteScripts.dll: Initializing and exporting {0} script(s)", scripts.size());

        for (const auto& [name, meta] : scripts) {
            registerCallback(name.c_str(), &meta);
            KITE_TRACE("  -> Exported Script: {0}", name);
        }
    }

    KITE_SCRIPT_API void Kite_ShutdownScripts() {
        KITE_INFO("KiteScripts.dll: Shutting down script module");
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

}
