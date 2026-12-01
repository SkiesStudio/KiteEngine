#include <Kite/ScriptRegistry.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/Components.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Path.hpp>
#include <algorithm>
#include <fstream>
#include <regex>
#include <unordered_set>

namespace Kite {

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

    namespace {

        std::string StripCppComments(const std::string& text) {
            std::string out;
            out.reserve(text.size());
            enum class State { Normal, LineComment, BlockComment, StringLit, CharLit };
            State state = State::Normal;
            for (size_t i = 0; i < text.size(); ++i) {
                const char c = text[i];
                const char next = (i + 1 < text.size()) ? text[i + 1] : '\0';
                switch (state) {
                case State::Normal:
                    if (c == '/' && next == '/') {
                        state = State::LineComment;
                        ++i;
                    } else if (c == '/' && next == '*') {
                        state = State::BlockComment;
                        ++i;
                    } else if (c == '"') {
                        state = State::StringLit;
                        out.push_back(c);
                    } else if (c == '\'') {
                        state = State::CharLit;
                        out.push_back(c);
                    } else {
                        out.push_back(c);
                    }
                    break;
                case State::LineComment:
                    if (c == '\n') {
                        out.push_back('\n');
                        state = State::Normal;
                    }
                    break;
                case State::BlockComment:
                    if (c == '*' && next == '/') {
                        ++i;
                        out.push_back(' ');
                        state = State::Normal;
                    } else if (c == '\n') {
                        out.push_back('\n');
                    }
                    break;
                case State::StringLit:
                    out.push_back(c);
                    if (c == '\\' && i + 1 < text.size()) {
                        out.push_back(text[++i]);
                    } else if (c == '"') {
                        state = State::Normal;
                    }
                    break;
                case State::CharLit:
                    out.push_back(c);
                    if (c == '\\' && i + 1 < text.size()) {
                        out.push_back(text[++i]);
                    } else if (c == '\'') {
                        state = State::Normal;
                    }
                    break;
                }
            }
            return out;
        }

        std::vector<std::filesystem::path> CollectSiblingScriptFiles(const std::filesystem::path& sourcePath) {
            std::vector<std::filesystem::path> candidates;
            if (!sourcePath.empty()) candidates.push_back(sourcePath);
            std::string ext = PathToUtf8(sourcePath.extension());
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext == ".hpp" || ext == ".h") {
                std::filesystem::path cpp = sourcePath;
                cpp.replace_extension(".cpp");
                candidates.push_back(cpp);
            } else if (ext == ".cpp") {
                std::filesystem::path hpp = sourcePath;
                hpp.replace_extension(".hpp");
                candidates.push_back(hpp);
                std::filesystem::path h = sourcePath;
                h.replace_extension(".h");
                candidates.push_back(h);
            }
            return candidates;
        }

    } // namespace

    std::string ScriptRegistry::ResolveScriptNameFromSourceFile(const std::filesystem::path& sourcePath) {
        std::vector<std::string> macroMatches;
        std::vector<std::string> classMatches;

        static const std::regex macroRegex(R"(\bKITE_REGISTER_SCRIPT\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\))");
        static const std::regex classRegex(R"(\b(?:class|struct)\s+([A-Za-z_][A-Za-z0-9_]*)\s*(?:final\s*)?:\s*(?:public\s+)?(?:(?:::)?Kite::)?ScriptableEntity\b)");

        for (const auto& candidate : CollectSiblingScriptFiles(sourcePath)) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(candidate, ec)) continue;
            std::ifstream in(candidate, std::ios::binary);
            if (!in) continue;
            const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const std::string stripped = StripCppComments(raw);

            for (std::sregex_iterator it(stripped.begin(), stripped.end(), macroRegex), end; it != end; ++it) {
                macroMatches.push_back((*it)[1].str());
            }
            for (std::sregex_iterator it(stripped.begin(), stripped.end(), classRegex), end; it != end; ++it) {
                classMatches.push_back((*it)[1].str());
            }
        }

        for (const auto& name : macroMatches) {
            if (Has(name)) return name;
        }
        if (!macroMatches.empty()) return macroMatches.front();
        for (const auto& name : classMatches) {
            if (Has(name)) return name;
        }
        if (!classMatches.empty()) return classMatches.front();

        return PathToUtf8(sourcePath.stem());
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