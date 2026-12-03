#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/ScriptField.hpp>
#include <Kite/ScriptModule.hpp>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    class ScriptableEntity;
    class Entity;

    class ScriptRegistry {
    public:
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

            RegisterMetadata(name, meta, false);
        }

        KITE_API static const std::unordered_map<std::string, ScriptMetadata>& GetScripts();
        KITE_API static const ScriptMetadata* GetMetadata(const std::string& name);
        KITE_API static bool Has(const std::string& name);
        KITE_API static bool BindByName(Entity entity, const std::string& scriptName);
        KITE_API static ScriptableEntity* Create(const std::string& name);
        KITE_API static void Destroy(const std::string& name, ScriptableEntity* instance);
        KITE_API static std::string ResolveScriptNameFromSourceFile(const std::filesystem::path& sourcePath);

        // Dynamic DLL Metadata Registration & Lifecycle
        KITE_API static void RegisterMetadata(const std::string& name, const ScriptMetadata& meta, bool isDynamic = false);
        KITE_API static void UnregisterMetadata(const std::string& name);
        KITE_API static void ClearDynamicScripts();
        KITE_API static bool IsDynamicScript(const std::string& name);
    };

}

#if defined(_MSC_VER)
#define KITE_SCRIPT_SELECTANY __declspec(selectany)
#elif defined(__GNUC__) || defined(__clang__)
#define KITE_SCRIPT_SELECTANY __attribute__((weak))
#else
#define KITE_SCRIPT_SELECTANY
#endif

#ifdef KITE_SCRIPTS_DLL
#define KITE_REGISTER_SCRIPT(Type) \
    namespace { \
        struct Type##_Registrar { \
            Type##_Registrar() { ::Kite::ScriptModuleRegistry::Register<Type>(#Type); } \
        }; \
        inline static Type##_Registrar s_##Type##_Registrar; \
    }
#else
#define KITE_REGISTER_SCRIPT(Type) \
    namespace Kite::CompiledScripts { \
        inline void RegisterImpl_##Type() { \
            if (!::Kite::ScriptRegistry::Has(#Type)) { \
                ::Kite::ScriptRegistry::Register<Type>(#Type); \
            } \
        } \
        extern void (* const ForceRegister_##Type)(); \
        KITE_SCRIPT_SELECTANY void (* const ForceRegister_##Type)() = &RegisterImpl_##Type; \
    } \
    namespace { \
        struct Type##_Registrar { \
            Type##_Registrar() { ::Kite::CompiledScripts::RegisterImpl_##Type(); } \
        }; \
        inline static Type##_Registrar s_##Type##_Registrar; \
    }
#endif
