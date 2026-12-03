#pragma once
#include <Kite/Types.hpp>
#include <Kite/ScriptField.hpp>
#include <string>
#include <vector>
#include <utility>

#ifdef _WIN32
    #ifdef KITE_SCRIPT_BUILD_DLL
        #define KITE_SCRIPT_API __declspec(dllexport)
    #else
        #define KITE_SCRIPT_API __declspec(dllimport)
    #endif
#else
    #define KITE_SCRIPT_API
#endif

namespace Kite {

    constexpr uint32_t KITE_SCRIPT_ABI_VERSION = 5; // ImGui-free scripting ABI, zero Kite_SetImGuiContext, M17 foundation
    constexpr uint64_t KITE_SCRIPT_BUILD_ID = (uint64_t(KITE_SCRIPT_ABI_VERSION) << 32)
#ifdef _MSC_FULL_VER
        | uint64_t(_MSC_FULL_VER)
#endif
#ifdef _DEBUG
        | (uint64_t(1) << 63)
#endif
#ifdef _HAS_EXCEPTIONS
        | (uint64_t(_HAS_EXCEPTIONS != 0) << 48)
#endif
#ifdef _ITERATOR_DEBUG_LEVEL
        | (uint64_t(_ITERATOR_DEBUG_LEVEL) << 49)
#endif
#ifdef _DLL
        | (uint64_t(1) << 56)
#endif
#ifdef KITE_ENABLE_PROFILER
        | (uint64_t(1) << 57)
#endif
#ifdef JPH_DOUBLE_PRECISION
        | (uint64_t(1) << 58)
#endif
#if defined(KITE_USE_ENGINE_DLL) || defined(KITE_BUILDING_ENGINE_DLL)
        | (uint64_t(1) << 59)
#endif
        ;

    class ScriptableEntity;

    struct ScriptMetadata {
        std::string Name;
        ScriptableEntity* (*Factory)() = nullptr;
        void (*Destroyer)(ScriptableEntity*) = nullptr;
        std::vector<ScriptField> Fields;
    };

    using ScriptRegisterCallback = void (*)(const char* name, const ScriptMetadata* meta);

    /**
     * @brief Manages the collection of scripts declared in an external DLL (KiteScripts.dll).
     * Automatically populated via KITE_REGISTER_SCRIPT macro when KITE_SCRIPTS_DLL is defined.
     */
    class ScriptModuleRegistry {
    public:
        static std::vector<std::pair<std::string, ScriptMetadata>>& GetRegisteredScripts() {
            static std::vector<std::pair<std::string, ScriptMetadata>> s_Scripts;
            return s_Scripts;
        }

        template<typename T>
        static void Register(const std::string& name) {
            ScriptMetadata meta;
            meta.Name = name;
            meta.Factory = []() -> ScriptableEntity* {
                return static_cast<ScriptableEntity*>(new T());
            };
            meta.Destroyer = [](ScriptableEntity* instance) {
                delete instance;
            };

            ScriptFieldRegistry fieldReg;
            if constexpr (requires(ScriptFieldRegistry& reg) { T::RegisterFields(reg); }) {
                T::RegisterFields(fieldReg);
            }
            meta.Fields = fieldReg.GetFields();

            GetRegisteredScripts().push_back({ name, meta });
        }
    };

}
