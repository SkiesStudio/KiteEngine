#include <Kite/PropertyReflection.hpp>
#include <Kite/EngineSubsystem.hpp>

#include <mutex>
#include <unordered_map>

namespace Kite {

    namespace {

        class ReflectionRegistrySubsystem final : public IEngineSubsystem {
        public:
            std::string_view GetName() const override { return "ReflectionRegistry"; }

            bool OnInit() override {
                (void)ReflectionRegistry::Get();
                return true;
            }

            void OnShutdown() override {
                // Keep static component descriptors intact across test/editor re-inits.
            }
        };

    } // namespace

    struct ReflectionRegistry::Impl {
        mutable std::mutex Mutex;
        std::vector<std::unique_ptr<TypeDescriptor>> Types;
        std::unordered_map<std::string_view, const TypeDescriptor*> LookupByNameOrAlias;
    };

    ReflectionRegistry::ReflectionRegistry()
        : m_Impl(std::make_unique<Impl>()) {}

    ReflectionRegistry::~ReflectionRegistry() = default;

    ReflectionRegistry& ReflectionRegistry::Get() {
        static ReflectionRegistry s_Instance;
        return s_Instance;
    }

    void ReflectionRegistry::RegisterSubsystem() {
        auto& reg = EngineSubsystemRegistry::Get();
        if (!reg.IsRegistered("ReflectionRegistry")) {
            reg.Register(std::make_shared<ReflectionRegistrySubsystem>(), { "Log" });
        }
    }

    bool ReflectionRegistry::RegisterType(TypeDescriptor descriptor) {
        if (descriptor.TypeName.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Impl->Mutex);
        if (m_Impl->LookupByNameOrAlias.contains(descriptor.TypeName)) {
            return false;
        }
        for (const auto& alias : descriptor.LegacyAliases) {
            if (!alias.empty() && m_Impl->LookupByNameOrAlias.contains(alias)) {
                return false;
            }
        }

        auto owned = std::make_unique<TypeDescriptor>(std::move(descriptor));
        const TypeDescriptor* ptr = owned.get();
        m_Impl->Types.push_back(std::move(owned));
        m_Impl->LookupByNameOrAlias.emplace(ptr->TypeName, ptr);
        for (const auto& alias : ptr->LegacyAliases) {
            if (!alias.empty()) {
                m_Impl->LookupByNameOrAlias.emplace(alias, ptr);
            }
        }
        return true;
    }

    bool ReflectionRegistry::UnregisterType(std::string_view typeName) {
        if (typeName.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Impl->Mutex);
        for (size_t i = 0; i < m_Impl->Types.size(); ++i) {
            if (m_Impl->Types[i]->TypeName != typeName) {
                continue;
            }
            const TypeDescriptor* ptr = m_Impl->Types[i].get();
            m_Impl->LookupByNameOrAlias.erase(ptr->TypeName);
            for (const auto& alias : ptr->LegacyAliases) {
                if (!alias.empty()) {
                    m_Impl->LookupByNameOrAlias.erase(alias);
                }
            }
            m_Impl->Types.erase(m_Impl->Types.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
        return false;
    }

    const TypeDescriptor* ReflectionRegistry::FindType(std::string_view nameOrAlias) const {
        if (nameOrAlias.empty()) {
            return nullptr;
        }
        std::lock_guard<std::mutex> lock(m_Impl->Mutex);
        const auto it = m_Impl->LookupByNameOrAlias.find(nameOrAlias);
        return it != m_Impl->LookupByNameOrAlias.end() ? it->second : nullptr;
    }

    bool ReflectionRegistry::HasType(std::string_view typeName) const {
        if (typeName.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Impl->Mutex);
        const auto it = m_Impl->LookupByNameOrAlias.find(typeName);
        return it != m_Impl->LookupByNameOrAlias.end() && it->second->TypeName == typeName;
    }

    std::vector<const TypeDescriptor*> ReflectionRegistry::GetAllTypes() const {
        std::lock_guard<std::mutex> lock(m_Impl->Mutex);
        std::vector<const TypeDescriptor*> result;
        result.reserve(m_Impl->Types.size());
        for (const auto& entry : m_Impl->Types) {
            result.push_back(entry.get());
        }
        return result;
    }

    bool ReflectionRegistry::IsEntityRefProperty(std::string_view componentName, std::string_view propertyPath) const {
        if (componentName.empty() || propertyPath.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Impl->Mutex);
        const auto it = m_Impl->LookupByNameOrAlias.find(componentName);
        if (it == m_Impl->LookupByNameOrAlias.end()) {
            return false;
        }
        const TypeDescriptor* desc = it->second;
        for (const auto& prop : desc->Properties) {
            if (HasPropertyFlag(prop.Flags, PropertyFlags::EntityRef) &&
                (prop.Name == propertyPath || prop.EffectiveYamlKey() == propertyPath)) {
                return true;
            }
        }
        if (desc->DynamicEntityRefPathFn && desc->DynamicEntityRefPathFn(propertyPath)) {
            return true;
        }
        return false;
    }

    size_t ReflectionRegistry::Size() const {
        std::lock_guard<std::mutex> lock(m_Impl->Mutex);
        return m_Impl->Types.size();
    }

    void ReflectionRegistry::ResetForTests() {
        std::lock_guard<std::mutex> lock(m_Impl->Mutex);
        m_Impl->LookupByNameOrAlias.clear();
        m_Impl->Types.clear();
    }

} // namespace Kite
