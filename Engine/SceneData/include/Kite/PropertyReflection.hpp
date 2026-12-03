#pragma once
#include <Kite/Export.hpp>
#include <Kite/SceneComponentCodec.hpp>

#include <entt/entt.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct ComponentCopyContext;

    enum class PropertyType : uint8_t {
        Bool = 0,
        Int32,
        Int64,
        UInt32,
        UInt64,
        Float,
        Double,
        Vec2,
        Vec3,
        Vec4,
        Quat,
        IVec3,
        Color3,
        Color4,
        String,
        StringList,
        AssetUUID,
        EntityUUID,
        Enum,
        Bitmask,
        SubStruct
    };

    enum class PropertyFlags : uint32_t {
        None              = 0,
        Serialized        = 1u << 0,
        Editable          = 1u << 1,
        PrefabOverridable = 1u << 2,
        EntityRef         = 1u << 3,
        AssetRef          = 1u << 4,
        ReadOnly          = 1u << 5,
        AngleDegrees      = 1u << 6,
        Normalized        = 1u << 7,
        HiddenInInspector = 1u << 8,
        QuotedYaml        = 1u << 9,
        HexYaml           = 1u << 10,
        StrictYaml        = 1u << 11
    };

    inline constexpr PropertyFlags operator|(PropertyFlags a, PropertyFlags b) noexcept {
        return static_cast<PropertyFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }

    inline constexpr PropertyFlags operator&(PropertyFlags a, PropertyFlags b) noexcept {
        return static_cast<PropertyFlags>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
    }

    inline constexpr PropertyFlags operator~(PropertyFlags a) noexcept {
        return static_cast<PropertyFlags>(~static_cast<uint32_t>(a));
    }

    inline constexpr PropertyFlags& operator|=(PropertyFlags& a, PropertyFlags b) noexcept {
        a = a | b;
        return a;
    }

    inline constexpr bool HasPropertyFlag(PropertyFlags flags, PropertyFlags bit) noexcept {
        return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(bit)) != 0;
    }

    inline constexpr PropertyFlags kDefaultPropertyFlags =
        PropertyFlags::Serialized | PropertyFlags::Editable | PropertyFlags::PrefabOverridable;

    enum class ReflectionTier : uint8_t {
        PureReflected = 0,
        HookedReflected = 1,
        CustomCodec = 2
    };

    struct PropertyMeta {
        std::string Name;
        std::string DisplayName;
        std::string YamlKey;
        std::vector<std::string> LegacyYamlKeys;
        PropertyType Type = PropertyType::Bool;
        PropertyFlags Flags = kDefaultPropertyFlags;
        size_t SizeBytes = 0;
        bool IsSigned = false;

        float MinValue = 0.0f;
        float MaxValue = 0.0f;
        float Step = 0.1f;
        bool HasBounds = false;

        std::vector<std::string> EnumNames;
        std::string AssetKindFilter;
        std::string Category;
        std::string Tooltip;

        void* (*MemberPtr)(void* component) = nullptr;
        const void* (*ConstMemberPtr)(const void* component) = nullptr;

        PropertyValue (*CustomGet)(const void* component) = nullptr;
        bool (*CustomSet)(void* component, const PropertyValue& value) = nullptr;

        std::string (*EnumToString)(uint64_t rawValue) = nullptr;
        bool (*StringToEnum)(std::string_view text, uint64_t& outRaw) = nullptr;

        bool (*VisibleIf)(const void* component) = nullptr;
        bool (*ReadOnlyIf)(const void* component) = nullptr;

        std::string_view EffectiveYamlKey() const noexcept {
            return YamlKey.empty() ? std::string_view(Name) : std::string_view(YamlKey);
        }

        std::string_view EffectiveDisplayName() const noexcept {
            return DisplayName.empty() ? std::string_view(Name) : std::string_view(DisplayName);
        }

        PropertyMeta& WithDisplayName(std::string displayName) {
            DisplayName = std::move(displayName);
            return *this;
        }

        PropertyMeta& WithYamlKey(std::string yamlKey) {
            YamlKey = std::move(yamlKey);
            return *this;
        }

        PropertyMeta& WithLegacyYamlKeys(std::vector<std::string> keys) {
            LegacyYamlKeys = std::move(keys);
            return *this;
        }

        PropertyMeta& WithFlags(PropertyFlags flags) {
            Flags = flags;
            return *this;
        }

        PropertyMeta& AddFlags(PropertyFlags flags) {
            Flags |= flags;
            return *this;
        }

        PropertyMeta& WithRange(float minVal, float maxVal, float step = 0.1f) {
            MinValue = minVal;
            MaxValue = maxVal;
            Step = step;
            HasBounds = true;
            return *this;
        }

        PropertyMeta& WithStep(float step) {
            Step = step;
            return *this;
        }

        PropertyMeta& WithEnumNames(std::vector<std::string> names) {
            EnumNames = std::move(names);
            return *this;
        }

        PropertyMeta& WithAssetKind(std::string kind) {
            AssetKindFilter = std::move(kind);
            return *this;
        }

        PropertyMeta& WithCategory(std::string category) {
            Category = std::move(category);
            return *this;
        }

        PropertyMeta& WithTooltip(std::string tooltip) {
            Tooltip = std::move(tooltip);
            return *this;
        }

        PropertyMeta& WithCustomTree(PropertyValue (*getter)(const void*),
                                     bool (*setter)(void*, const PropertyValue&)) {
            CustomGet = getter;
            CustomSet = setter;
            return *this;
        }

        PropertyMeta& WithEnumCodec(std::string (*toStr)(uint64_t),
                                    bool (*fromStr)(std::string_view, uint64_t&)) {
            EnumToString = toStr;
            StringToEnum = fromStr;
            return *this;
        }

        PropertyMeta& WithVisibleIf(bool (*pred)(const void*)) {
            VisibleIf = pred;
            return *this;
        }

        PropertyMeta& WithReadOnlyIf(bool (*pred)(const void*)) {
            ReadOnlyIf = pred;
            return *this;
        }
    };

    namespace Detail {
        template<typename T>
        struct FieldStorageSize {
            static constexpr size_t Value = sizeof(T);
        };
    } // namespace Detail

    template<typename CompT, auto Member>
    PropertyMeta MakeProperty(std::string name,
                              PropertyType type,
                              PropertyFlags flags = kDefaultPropertyFlags) {
        PropertyMeta meta;
        meta.Name = std::move(name);
        meta.Type = type;
        meta.Flags = flags;
        using FieldT = std::remove_cvref_t<decltype(std::declval<CompT&>().*Member)>;
        meta.SizeBytes = Detail::FieldStorageSize<FieldT>::Value;
        if constexpr (std::is_enum_v<FieldT>) {
            meta.IsSigned = std::is_signed_v<std::underlying_type_t<FieldT>>;
        } else if constexpr (std::is_integral_v<FieldT>) {
            meta.IsSigned = std::is_signed_v<FieldT>;
        }
        meta.MemberPtr = [](void* comp) -> void* {
            return &(static_cast<CompT*>(comp)->*Member);
        };
        meta.ConstMemberPtr = [](const void* comp) -> const void* {
            return &(static_cast<const CompT*>(comp)->*Member);
        };
        if constexpr (std::is_same_v<FieldT, UUID>) {
            meta.CustomGet = [](const void* comp) -> PropertyValue {
                return PropertyValue::FromUInt64(static_cast<u64>(static_cast<const CompT*>(comp)->*Member));
            };
            meta.CustomSet = [](void* comp, const PropertyValue& val) -> bool {
                auto& field = static_cast<CompT*>(comp)->*Member;
                field = UUID(val.AsUInt64(static_cast<u64>(field)));
                return true;
            };
        }
        return meta;
    }

    template<typename CompT, auto SubMember, auto FieldMember>
    PropertyMeta MakeSubProperty(std::string name,
                                 PropertyType type,
                                 PropertyFlags flags = kDefaultPropertyFlags) {
        PropertyMeta meta;
        meta.Name = std::move(name);
        meta.Type = type;
        meta.Flags = flags;
        using SubT = std::remove_cvref_t<decltype(std::declval<CompT&>().*SubMember)>;
        using FieldT = std::remove_cvref_t<decltype(std::declval<SubT&>().*FieldMember)>;
        meta.SizeBytes = Detail::FieldStorageSize<FieldT>::Value;
        if constexpr (std::is_enum_v<FieldT>) {
            meta.IsSigned = std::is_signed_v<std::underlying_type_t<FieldT>>;
        } else if constexpr (std::is_integral_v<FieldT>) {
            meta.IsSigned = std::is_signed_v<FieldT>;
        }
        meta.MemberPtr = [](void* comp) -> void* {
            return &((static_cast<CompT*>(comp)->*SubMember).*FieldMember);
        };
        meta.ConstMemberPtr = [](const void* comp) -> const void* {
            return &((static_cast<const CompT*>(comp)->*SubMember).*FieldMember);
        };
        if constexpr (std::is_same_v<FieldT, UUID>) {
            meta.CustomGet = [](const void* comp) -> PropertyValue {
                return PropertyValue::FromUInt64(static_cast<u64>((static_cast<const CompT*>(comp)->*SubMember).*FieldMember));
            };
            meta.CustomSet = [](void* comp, const PropertyValue& val) -> bool {
                auto& field = (static_cast<CompT*>(comp)->*SubMember).*FieldMember;
                field = UUID(val.AsUInt64(static_cast<u64>(field)));
                return true;
            };
        }
        return meta;
    }

    struct TypeDescriptor {
        std::string TypeName;
        std::string DisplayName;
        std::string Category = "General";
        std::vector<std::string> LegacyAliases;
        ReflectionTier Tier = ReflectionTier::PureReflected;
        bool CanRemove = true;
        bool CanReset = true;
        bool CanAddInInspector = true;
        std::string CustomInspectorId;
        std::vector<PropertyMeta> Properties;

        bool (*HasComponentFn)(const entt::registry&, entt::entity) = nullptr;
        void* (*GetComponentMutableFn)(entt::registry&, entt::entity) = nullptr;
        const void* (*GetComponentConstFn)(const entt::registry&, entt::entity) = nullptr;
        void* (*EmplaceDefaultFn)(entt::registry&, entt::entity) = nullptr;
        void (*RemoveComponentFn)(entt::registry&, entt::entity) = nullptr;
        void (*ResetToDefaultFn)(entt::registry&, entt::entity) = nullptr;

        std::function<void(const ComponentCopyContext&, void* dstComponent)> PostCopyFn;
        std::function<void(const ComponentReadContext&, void* component)> PostReadFn;
        std::function<void(void* component)> PostDeserializeClampFn;
        bool (*DynamicEntityRefPathFn)(std::string_view propertyPath) = nullptr;

        std::string_view EffectiveDisplayName() const noexcept {
            return DisplayName.empty() ? std::string_view(TypeName) : std::string_view(DisplayName);
        }

        const PropertyMeta* FindProperty(std::string_view nameOrYamlKey) const noexcept {
            for (const auto& prop : Properties) {
                if (prop.Name == nameOrYamlKey || prop.EffectiveYamlKey() == nameOrYamlKey) {
                    return &prop;
                }
                for (const auto& legacy : prop.LegacyYamlKeys) {
                    if (legacy == nameOrYamlKey) return &prop;
                }
            }
            return nullptr;
        }
    };

    template<typename T>
    void BindComponentOps(TypeDescriptor& desc) {
        desc.HasComponentFn = [](const entt::registry& registry, entt::entity entity) -> bool {
            return registry.valid(entity) && registry.all_of<T>(entity);
        };
        desc.GetComponentMutableFn = [](entt::registry& registry, entt::entity entity) -> void* {
            return (registry.valid(entity) && registry.all_of<T>(entity)) ? &registry.get<T>(entity) : nullptr;
        };
        desc.GetComponentConstFn = [](const entt::registry& registry, entt::entity entity) -> const void* {
            return (registry.valid(entity) && registry.all_of<T>(entity)) ? &registry.get<T>(entity) : nullptr;
        };
        desc.EmplaceDefaultFn = [](entt::registry& registry, entt::entity entity) -> void* {
            if (!registry.valid(entity)) return nullptr;
            return &registry.get_or_emplace<T>(entity);
        };
        desc.RemoveComponentFn = [](entt::registry& registry, entt::entity entity) {
            if (registry.valid(entity)) {
                registry.remove<T>(entity);
            }
        };
        desc.ResetToDefaultFn = [](entt::registry& registry, entt::entity entity) {
            if (registry.valid(entity) && registry.all_of<T>(entity)) {
                registry.emplace_or_replace<T>(entity, T{});
            }
        };
    }

    class ReflectionRegistry {
    public:
        KITE_API static ReflectionRegistry& Get();
        KITE_API static void RegisterSubsystem();

        ReflectionRegistry(const ReflectionRegistry&) = delete;
        ReflectionRegistry& operator=(const ReflectionRegistry&) = delete;

        KITE_API bool RegisterType(TypeDescriptor descriptor);
        KITE_API bool UnregisterType(std::string_view typeName);
        KITE_API const TypeDescriptor* FindType(std::string_view nameOrAlias) const;
        KITE_API bool HasType(std::string_view typeName) const;
        KITE_API std::vector<const TypeDescriptor*> GetAllTypes() const;
        KITE_API bool IsEntityRefProperty(std::string_view componentName, std::string_view propertyPath) const;
        KITE_API size_t Size() const;
        KITE_API void ResetForTests();

    private:
        ReflectionRegistry();
        ~ReflectionRegistry();

        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

} // namespace Kite
