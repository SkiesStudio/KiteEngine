#include <Axle/ScriptRegistry.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/Components.hpp>
#include <Axle/Entity.hpp>
#include <unordered_set>

namespace Axle {

    static std::unordered_map<std::string, ScriptMetadata>& GetRegistryMap() {
        static std::unordered_map<std::string, ScriptMetadata> s_Registry;
        return s_Registry;
    }

    static std::unordered_set<std::string>& GetDynamicScriptsSet() {
        static std::unordered_set<std::string> s_DynamicScripts;
        return s_DynamicScripts;
    }

    void ScriptRuntimeHandle::DestroyUnbound(ScriptableEntity* instance) noexcept {
        delete instance;
    }

    void ScriptRegistry::RegisterMetadata(const std::string& name, const ScriptMetadata& meta, bool isDynamic) {
        GetRegistryMap()[name] = meta;
        if (isDynamic) {
            GetDynamicScriptsSet().insert(name);
        }
    }

    void ScriptRegistry::UnregisterMetadata(const std::string& name) {
        GetRegistryMap().erase(name);
        GetDynamicScriptsSet().erase(name);
    }

    void ScriptRegistry::ClearDynamicScripts() {
        auto& map = GetRegistryMap();
        for (const auto& name : GetDynamicScriptsSet()) {
            map.erase(name);
        }
        GetDynamicScriptsSet().clear();
    }

    bool ScriptRegistry::IsDynamicScript(const std::string& name) {
        return GetDynamicScriptsSet().find(name) != GetDynamicScriptsSet().end();
    }

    const std::unordered_map<std::string, ScriptMetadata>& ScriptRegistry::GetScripts() {
        return GetRegistryMap();
    }

    const ScriptMetadata* ScriptRegistry::GetMetadata(const std::string& name) {
        auto& map = GetRegistryMap();
        auto it = map.find(name);
        if (it != map.end()) {
            return &it->second;
        }
        return nullptr;
    }

    bool ScriptRegistry::Has(const std::string& name) {
        return GetMetadata(name) != nullptr;
    }

    bool ScriptRegistry::BindByName(Entity entity, const std::string& scriptName) {
        if (!Has(scriptName) || !entity) return false;
        if (!entity.HasComponent<ScriptStackComponent>()) {
            entity.AddComponent<ScriptStackComponent>(scriptName);
        } else {
            auto& stack = entity.GetComponent<ScriptStackComponent>();
            if (auto* existing = stack.FindScript(scriptName)) {
                existing->Bind(scriptName);
            } else {
                stack.AddScript(scriptName);
            }
        }
        return true;
    }

    ScriptableEntity* ScriptRegistry::Create(const std::string& name) {
        const auto* meta = GetMetadata(name);
        if (meta && meta->Factory) {
            return meta->Factory();
        }
        return nullptr;
    }

    void ScriptRegistry::Destroy(const std::string& name, ScriptableEntity* instance) {
        if (!instance) return;
        const auto* meta = GetMetadata(name);
        if (meta && meta->Destroyer) {
            meta->Destroyer(instance);
        } else {
            delete instance;
        }
    }

    void ScriptSlot::ClearFields() {
        FloatFields.clear();
        IntFields.clear();
        BoolFields.clear();
        Vec3Fields.clear();
        StringFields.clear();
        EntityFields.clear();
    }

    void ScriptSlot::ApplyFieldDefaults(const std::vector<ScriptField>& fields, bool overwriteExisting) {
        for (const auto& field : fields) {
            switch (field.Type) {
            case ScriptFieldType::Float:
                if (overwriteExisting || FloatFields.find(field.Name) == FloatFields.end()) {
                    FloatFields[field.Name] = field.GetDefaultValue<float>(0.0f);
                }
                break;
            case ScriptFieldType::Int:
                if (overwriteExisting || IntFields.find(field.Name) == IntFields.end()) {
                    IntFields[field.Name] = field.GetDefaultValue<int>(0);
                }
                break;
            case ScriptFieldType::Bool:
                if (overwriteExisting || BoolFields.find(field.Name) == BoolFields.end()) {
                    BoolFields[field.Name] = field.GetDefaultValue<bool>(false);
                }
                break;
            case ScriptFieldType::Vec3:
                if (overwriteExisting || Vec3Fields.find(field.Name) == Vec3Fields.end()) {
                    Vec3Fields[field.Name] = field.GetDefaultValue<glm::vec3>(glm::vec3(0.0f));
                }
                break;
            case ScriptFieldType::String:
                if (overwriteExisting || StringFields.find(field.Name) == StringFields.end()) {
                    StringFields[field.Name] = field.GetDefaultValue<std::string>("");
                }
                break;
            case ScriptFieldType::EntityRef:
                if (overwriteExisting || EntityFields.find(field.Name) == EntityFields.end()) {
                    EntityFields[field.Name] = field.GetDefaultValue<UUID>(UUID(0));
                }
                break;
            default:
                break;
            }
        }
    }

    void ScriptSlot::Bind(const std::string& scriptName, bool resetDefaults) {
        const bool classChanged = !ScriptName.empty() && ScriptName != scriptName;
        ScriptName = scriptName;
        const auto* meta = ScriptRegistry::GetMetadata(scriptName);
        if (meta) {
            InstantiateScript = meta->Factory;
            DestroyScript = meta->Destroyer;
            if (resetDefaults || classChanged) {
                ClearFields();
            }
            ApplyFieldDefaults(meta->Fields, resetDefaults);
        } else {
            InstantiateScript = nullptr;
            DestroyScript = nullptr;
        }
    }

    void ScriptSlot::ResetFieldsToDefaults() {
        Bind(ScriptName, true);
    }

    void ScriptSlot::SyncFieldsToInstance() {
        auto* instance = Runtime.Get();
        if (!instance) return;
        const auto* meta = ScriptRegistry::GetMetadata(ScriptName);
        if (!meta) return;

        for (const auto& field : meta->Fields) {
            switch (field.Type) {
            case ScriptFieldType::Float: {
                auto it = FloatFields.find(field.Name);
                if (it != FloatFields.end()) field.SetValue<float>(instance, it->second);
                break;
            }
            case ScriptFieldType::Int: {
                auto it = IntFields.find(field.Name);
                if (it != IntFields.end()) field.SetValue<int>(instance, it->second);
                break;
            }
            case ScriptFieldType::Bool: {
                auto it = BoolFields.find(field.Name);
                if (it != BoolFields.end()) field.SetValue<bool>(instance, it->second);
                break;
            }
            case ScriptFieldType::Vec3: {
                auto it = Vec3Fields.find(field.Name);
                if (it != Vec3Fields.end()) field.SetValue<glm::vec3>(instance, it->second);
                break;
            }
            case ScriptFieldType::String: {
                auto it = StringFields.find(field.Name);
                if (it != StringFields.end()) field.SetValue<std::string>(instance, it->second);
                break;
            }
            case ScriptFieldType::EntityRef: {
                auto it = EntityFields.find(field.Name);
                if (it != EntityFields.end()) field.SetValue<UUID>(instance, it->second);
                break;
            }
            default:
                break;
            }
        }
    }

    void ScriptSlot::SyncFieldsFromInstance() {
        auto* instance = Runtime.Get();
        if (!instance) return;
        const auto* meta = ScriptRegistry::GetMetadata(ScriptName);
        if (!meta) return;

        for (const auto& field : meta->Fields) {
            switch (field.Type) {
            case ScriptFieldType::Float:
                FloatFields[field.Name] = field.GetValue<float>(instance);
                break;
            case ScriptFieldType::Int:
                IntFields[field.Name] = field.GetValue<int>(instance);
                break;
            case ScriptFieldType::Bool:
                BoolFields[field.Name] = field.GetValue<bool>(instance);
                break;
            case ScriptFieldType::Vec3:
                Vec3Fields[field.Name] = field.GetValue<glm::vec3>(instance);
                break;
            case ScriptFieldType::String:
                StringFields[field.Name] = field.GetValue<std::string>(instance);
                break;
            case ScriptFieldType::EntityRef:
                EntityFields[field.Name] = field.GetValue<UUID>(instance);
                break;
            default:
                break;
            }
        }
    }

}