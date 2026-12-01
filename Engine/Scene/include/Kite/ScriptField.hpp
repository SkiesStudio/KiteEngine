#pragma once
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <glm/glm.hpp>
#include <cstddef>
#include <cstring>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

namespace Kite {

    enum class ScriptFieldType {
        None = 0,
        Float,
        Int,
        Bool,
        Vec3,
        String,
        EntityRef
    };

    using ScriptFieldValue = std::variant<std::monostate, float, int, bool, glm::vec3, std::string, UUID>;

    struct ScriptFieldAccessor {
        alignas(16) std::byte Storage[32]{};
        void (*Read)(const void* instance, const void* memberStorage, void* outValue) = nullptr;
        void (*Write)(void* instance, const void* memberStorage, const void* inValue) = nullptr;

        bool IsValid() const noexcept { return Read != nullptr && Write != nullptr; }
    };

    struct ScriptField {
        std::string Name;
        ScriptFieldType Type = ScriptFieldType::None;
        ScriptFieldAccessor Accessor;
        ScriptFieldValue DefaultValue;
        float Min = 0.0f;
        float Max = 0.0f;
        std::string Tooltip;

        template<typename T>
        T GetValue(const void* instance) const {
            T value{};
            if (instance && Accessor.Read) {
                Accessor.Read(instance, Accessor.Storage, &value);
            }
            return value;
        }

        template<typename T>
        void SetValue(void* instance, const T& value) const {
            if (instance && Accessor.Write) {
                Accessor.Write(instance, Accessor.Storage, &value);
            }
        }

        template<typename T>
        T GetDefaultValue(const T& fallback = T{}) const {
            if (const T* ptr = std::get_if<T>(&DefaultValue)) {
                return *ptr;
            }
            return fallback;
        }
    };

    class ScriptFieldRegistry {
    public:
        template<typename ClassType, typename MemberType, typename ValueType = MemberType>
        static ScriptFieldAccessor MakeAccessor(MemberType ClassType::* member) {
            static_assert(sizeof(member) <= sizeof(ScriptFieldAccessor::Storage),
                "Pointer-to-member exceeds ScriptFieldAccessor::Storage capacity");
            ScriptFieldAccessor accessor{};
            std::memcpy(accessor.Storage, &member, sizeof(member));
            accessor.Read = [](const void* instance, const void* memberStorage, void* outValue) {
                if (!instance || !memberStorage || !outValue) return;
                MemberType ClassType::* ptr{};
                std::memcpy(&ptr, memberStorage, sizeof(ptr));
                const auto* obj = static_cast<const ClassType*>(instance);
                *static_cast<ValueType*>(outValue) = static_cast<ValueType>(obj->*ptr);
            };
            accessor.Write = [](void* instance, const void* memberStorage, const void* inValue) {
                if (!instance || !memberStorage || !inValue) return;
                MemberType ClassType::* ptr{};
                std::memcpy(&ptr, memberStorage, sizeof(ptr));
                auto* obj = static_cast<ClassType*>(instance);
                obj->*ptr = static_cast<MemberType>(*static_cast<const ValueType*>(inValue));
            };
            return accessor;
        }

        template<typename ClassType, typename MemberType, typename ValueType = MemberType>
        void RegisterField(const std::string& name, ScriptFieldType type, MemberType ClassType::* member,
                           float min = 0.0f, float max = 0.0f, const std::string& tooltip = "") {
            ScriptField field;
            field.Name = name;
            field.Type = type;
            field.Accessor = MakeAccessor<ClassType, MemberType, ValueType>(member);
            if constexpr (std::is_default_constructible_v<ClassType>) {
                const ClassType defaultObj{};
                field.DefaultValue = static_cast<ValueType>(defaultObj.*member);
            }
            field.Min = min;
            field.Max = max;
            field.Tooltip = tooltip;
            m_Fields.push_back(std::move(field));
        }

        template<typename ClassType>
        void AddField(const std::string& name, float ClassType::* member, float min = 0.0f, float max = 0.0f, const std::string& tooltip = "") {
            RegisterField<ClassType, float, float>(name, ScriptFieldType::Float, member, min, max, tooltip);
        }

        template<typename ClassType>
        void AddField(const std::string& name, float ClassType::* member, const std::string& tooltip) {
            AddField(name, member, 0.0f, 0.0f, tooltip);
        }

        template<typename ClassType>
        void AddField(const std::string& name, int ClassType::* member, int min = 0, int max = 0, const std::string& tooltip = "") {
            RegisterField<ClassType, int, int>(name, ScriptFieldType::Int, member,
                static_cast<float>(min), static_cast<float>(max), tooltip);
        }

        template<typename ClassType>
        void AddField(const std::string& name, int ClassType::* member, const std::string& tooltip) {
            AddField(name, member, 0, 0, tooltip);
        }

        template<typename ClassType>
        void AddField(const std::string& name, bool ClassType::* member, const std::string& tooltip = "") {
            RegisterField<ClassType, bool, bool>(name, ScriptFieldType::Bool, member, 0.0f, 0.0f, tooltip);
        }

        template<typename ClassType>
        void AddField(const std::string& name, glm::vec3 ClassType::* member, const std::string& tooltip = "") {
            RegisterField<ClassType, glm::vec3, glm::vec3>(name, ScriptFieldType::Vec3, member, 0.0f, 0.0f, tooltip);
        }

        template<typename ClassType>
        void AddField(const std::string& name, std::string ClassType::* member, const std::string& tooltip = "") {
            RegisterField<ClassType, std::string, std::string>(name, ScriptFieldType::String, member, 0.0f, 0.0f, tooltip);
        }

        template<typename ClassType>
        void AddField(const std::string& name, UUID ClassType::* member, const std::string& tooltip = "") {
            RegisterField<ClassType, UUID, UUID>(name, ScriptFieldType::EntityRef, member, 0.0f, 0.0f, tooltip);
        }

        template<typename ClassType>
        void AddField(const std::string& name, u64 ClassType::* member, const std::string& tooltip = "") {
            RegisterField<ClassType, u64, UUID>(name, ScriptFieldType::EntityRef, member, 0.0f, 0.0f, tooltip);
        }

        const std::vector<ScriptField>& GetFields() const { return m_Fields; }

    private:
        std::vector<ScriptField> m_Fields;
    };

}

#define KITE_SCRIPT_FIELDS(ClassName, ...) \
    static void RegisterFields(::Kite::ScriptFieldRegistry& reg) { \
        using _KiteScriptClass = ClassName; \
        __VA_ARGS__; \
    }

#define KITE_FIELD(Member, ...) \
    reg.AddField(#Member, &_KiteScriptClass::Member, ##__VA_ARGS__)

#define KITE_FIELD_RANGE(Member, MinVal, MaxVal, ...) \
    reg.AddField(#Member, &_KiteScriptClass::Member, MinVal, MaxVal, ##__VA_ARGS__)

#define KITE_FIELD_ENTITY(Member, ...) \
    reg.AddField(#Member, &_KiteScriptClass::Member, ##__VA_ARGS__)
