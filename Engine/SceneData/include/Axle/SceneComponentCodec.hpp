#pragma once

#include <Axle/Types.hpp>
#include <Axle/UUID.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <map>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Axle {

    struct UnknownComponentSection {
        std::string SectionName;
        std::vector<std::string> Lines;
    };

    struct PassiveExtensionComponent {
        std::vector<UnknownComponentSection> Sections;
    };

    enum class PropertyValueKind : u8 {
        Null = 0,
        Bool,
        Int64,
        UInt64,
        Float,
        Double,
        String,
        Vec2,
        Vec3,
        Vec4,
        Quat,
        IVec3,
        StringList
    };

    struct PropertyValue {
        PropertyValueKind Kind = PropertyValueKind::Null;
        bool BoolVal = false;
        int64_t IntVal = 0;
        uint64_t UIntVal = 0;
        double DoubleVal = 0.0;
        glm::vec4 VecVal{ 0.0f };
        glm::ivec3 IVecVal{ 0 };
        std::string StringVal;
        std::vector<std::string> StringListVal;

        static PropertyValue Null() { return {}; }
        static PropertyValue FromBool(bool v);
        static PropertyValue FromInt(int64_t v);
        static PropertyValue FromUInt64(uint64_t v);
        static PropertyValue FromFloat(float v);
        static PropertyValue FromDouble(double v);
        static PropertyValue FromString(std::string v);
        static PropertyValue FromVec2(const glm::vec2& v);
        static PropertyValue FromVec3(const glm::vec3& v);
        static PropertyValue FromVec4(const glm::vec4& v);
        static PropertyValue FromQuat(const glm::quat& v);
        static PropertyValue FromIVec3(const glm::ivec3& v);
        static PropertyValue FromStringList(std::vector<std::string> v);

        bool AsBool(bool fallback = false) const;
        int64_t AsInt(int64_t fallback = 0) const;
        uint64_t AsUInt64(uint64_t fallback = 0) const;
        float AsFloat(float fallback = 0.0f) const;
        double AsDouble(double fallback = 0.0) const;
        const std::string& AsString() const;
        glm::vec2 AsVec2(const glm::vec2& fallback = glm::vec2(0.0f)) const;
        glm::vec3 AsVec3(const glm::vec3& fallback = glm::vec3(0.0f)) const;
        glm::vec4 AsVec4(const glm::vec4& fallback = glm::vec4(0.0f)) const;
        glm::quat AsQuat(const glm::quat& fallback = glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) const;
        glm::ivec3 AsIVec3(const glm::ivec3& fallback = glm::ivec3(0)) const;
        const std::vector<std::string>& AsStringList() const;

        bool operator==(const PropertyValue& other) const;
        bool operator!=(const PropertyValue& other) const { return !(*this == other); }
    };

    struct ComponentPropertyTree {
        std::string ComponentName;
        std::map<std::string, PropertyValue> Properties;
    };

    struct PropertyOverrideOp {
        std::string ComponentName;
        std::string PropertyPath;
        PropertyValue Value;
        bool Remove = false;

        bool operator==(const PropertyOverrideOp& other) const {
            return ComponentName == other.ComponentName &&
                   PropertyPath == other.PropertyPath &&
                   Remove == other.Remove &&
                   Value == other.Value;
        }
    };

    struct ComponentPatch {
        std::vector<std::string> AddedComponents;
        std::vector<std::string> RemovedComponents;
        std::vector<PropertyOverrideOp> PropertyOps;
    };

    struct EntityPropertySnapshot {
        UUID EntityUUID{ 0 };
        std::map<std::string, ComponentPropertyTree> Components;
        std::vector<UnknownComponentSection> PassiveSections;
    };

    struct ComponentWriteContext {
        const entt::registry& Registry;
        entt::entity Entity;
        const void* UserContext = nullptr;
        bool IncludeRuntimeQueries = true;
    };

    struct ComponentReadContext {
        entt::registry& Registry;
        entt::entity Entity;
        void* UserContext = nullptr;
        bool ResolveResources = true;
        const std::unordered_map<UUID, entt::entity>* EntityUUIDMap = nullptr;
    };

    namespace CodecYaml {
        std::string Trim(std::string_view text);
        bool ParseBool(std::string_view raw, bool& out);
        bool TrySplitKeyValue(std::string_view line, std::string& outKey, std::string& outValue, std::string_view* outRawAfterColon = nullptr);
        bool ParseVec2(std::string_view raw, glm::vec2& out);
        bool ParseVec3(std::string_view raw, glm::vec3& out);
        bool ParseVec4(std::string_view raw, glm::vec4& out);
        bool ParseQuat(std::string_view raw, glm::quat& out);
        bool ParseIVec3(std::string_view raw, glm::ivec3& out);
        std::string EscapeQuotedString(std::string_view value);
        std::string UnescapeQuotedString(std::string_view rawAfterColon);
        void WriteVec2(std::ostream& out, std::string_view key, const glm::vec2& v);
        void WriteVec3(std::ostream& out, std::string_view key, const glm::vec3& v);
        void WriteVec4(std::ostream& out, std::string_view key, const glm::vec4& v);
        void WriteQuat(std::ostream& out, std::string_view key, const glm::quat& q);
        void WriteIVec3(std::ostream& out, std::string_view key, const glm::ivec3& v);
        std::string_view PropertyKindToString(PropertyValueKind kind);
        PropertyValueKind StringToPropertyKind(std::string_view text);
        std::string FormatPropertyValue(const PropertyValue& val);
        bool ParsePropertyValue(PropertyValueKind kind, std::string_view rawValue, PropertyValue& outValue);
    } // namespace CodecYaml

    class SceneComponentCodec {
    public:
        static bool WriteComponentTree(const ComponentWriteContext& ctx,
                                       std::string_view componentName,
                                       ComponentPropertyTree& outTree);

        static bool ReadComponentTree(const ComponentReadContext& ctx,
                                      const ComponentPropertyTree& tree);

        static void DiffComponentTree(const ComponentPropertyTree& baseTree,
                                      const ComponentPropertyTree& modifiedTree,
                                      std::vector<PropertyOverrideOp>& outOps);

        static void ApplyComponentPatch(ComponentPropertyTree& targetTree,
                                        const std::vector<PropertyOverrideOp>& ops);

        static bool WriteEntitySnapshot(const ComponentWriteContext& ctx,
                                        EntityPropertySnapshot& outSnapshot);

        static bool ReadEntitySnapshot(const ComponentReadContext& ctx,
                                       const EntityPropertySnapshot& snapshot);

        static void DiffEntitySnapshots(const EntityPropertySnapshot& baseSnap,
                                        const EntityPropertySnapshot& modSnap,
                                        ComponentPatch& outPatch);

        static bool ApplyEntityPatch(const ComponentReadContext& ctx,
                                     const ComponentPatch& patch);
    };

} // namespace Axle
