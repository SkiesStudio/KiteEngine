#include <Kite/ReflectedComponentCodec.hpp>
#include <Kite/DataComponents.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>

namespace Kite::ReflectedCodecDetail {

    namespace {

        int64_t ReadSignedScalar(const void* ptr, size_t sizeBytes) {
            switch (sizeBytes) {
                case 1: return *static_cast<const int8_t*>(ptr);
                case 2: return *static_cast<const int16_t*>(ptr);
                case 4: return *static_cast<const int32_t*>(ptr);
                case 8: return *static_cast<const int64_t*>(ptr);
                default: return *static_cast<const int32_t*>(ptr);
            }
        }

        void WriteSignedScalar(void* ptr, size_t sizeBytes, int64_t value) {
            switch (sizeBytes) {
                case 1:
                    *static_cast<int8_t*>(ptr) = static_cast<int8_t>(std::clamp<int64_t>(
                        value, std::numeric_limits<int8_t>::min(), std::numeric_limits<int8_t>::max()));
                    break;
                case 2:
                    *static_cast<int16_t*>(ptr) = static_cast<int16_t>(std::clamp<int64_t>(
                        value, std::numeric_limits<int16_t>::min(), std::numeric_limits<int16_t>::max()));
                    break;
                case 4:
                    *static_cast<int32_t*>(ptr) = static_cast<int32_t>(std::clamp<int64_t>(
                        value, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()));
                    break;
                case 8:
                    *static_cast<int64_t*>(ptr) = value;
                    break;
                default:
                    *static_cast<int32_t*>(ptr) = static_cast<int32_t>(value);
                    break;
            }
        }

        uint64_t ReadUnsignedScalar(const void* ptr, size_t sizeBytes) {
            switch (sizeBytes) {
                case 1: return *static_cast<const uint8_t*>(ptr);
                case 2: return *static_cast<const uint16_t*>(ptr);
                case 4: return *static_cast<const uint32_t*>(ptr);
                case 8: return *static_cast<const uint64_t*>(ptr);
                default: return *static_cast<const uint32_t*>(ptr);
            }
        }

        void WriteUnsignedScalar(void* ptr, size_t sizeBytes, uint64_t value) {
            switch (sizeBytes) {
                case 1:
                    *static_cast<uint8_t*>(ptr) = static_cast<uint8_t>(std::min<uint64_t>(
                        value, std::numeric_limits<uint8_t>::max()));
                    break;
                case 2:
                    *static_cast<uint16_t*>(ptr) = static_cast<uint16_t>(std::min<uint64_t>(
                        value, std::numeric_limits<uint16_t>::max()));
                    break;
                case 4:
                    *static_cast<uint32_t*>(ptr) = static_cast<uint32_t>(std::min<uint64_t>(
                        value, std::numeric_limits<uint32_t>::max()));
                    break;
                case 8:
                    *static_cast<uint64_t*>(ptr) = value;
                    break;
                default:
                    *static_cast<uint32_t*>(ptr) = static_cast<uint32_t>(value);
                    break;
            }
        }

        uint64_t ReadEnumRaw(const PropertyMeta& prop, const void* ptr) {
            return prop.IsSigned
                ? static_cast<uint64_t>(ReadSignedScalar(ptr, prop.SizeBytes))
                : ReadUnsignedScalar(ptr, prop.SizeBytes);
        }

        void WriteEnumRaw(const PropertyMeta& prop, void* ptr, uint64_t raw) {
            if (prop.IsSigned) {
                WriteSignedScalar(ptr, prop.SizeBytes, static_cast<int64_t>(raw));
            } else {
                WriteUnsignedScalar(ptr, prop.SizeBytes, raw);
            }
        }

        PropertyValue ReadPropertyValueFromComponent(const PropertyMeta& prop, const void* component) {
            if (prop.CustomGet) {
                return prop.CustomGet(component);
            }
            if (!prop.ConstMemberPtr || !component) {
                return PropertyValue::Null();
            }
            const void* ptr = prop.ConstMemberPtr(component);
            switch (prop.Type) {
                case PropertyType::Bool:
                    return PropertyValue::FromBool(*static_cast<const bool*>(ptr));
                case PropertyType::Int32:
                    return PropertyValue::FromInt(ReadSignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4));
                case PropertyType::Int64:
                    return PropertyValue::FromInt(*static_cast<const int64_t*>(ptr));
                case PropertyType::UInt32:
                    return PropertyValue::FromUInt64(ReadUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4));
                case PropertyType::UInt64:
                case PropertyType::AssetUUID:
                case PropertyType::EntityUUID:
                    return PropertyValue::FromUInt64(*static_cast<const uint64_t*>(ptr));
                case PropertyType::Float:
                    return PropertyValue::FromFloat(*static_cast<const float*>(ptr));
                case PropertyType::Double:
                    return PropertyValue::FromDouble(*static_cast<const double*>(ptr));
                case PropertyType::Vec2:
                    return PropertyValue::FromVec2(*static_cast<const glm::vec2*>(ptr));
                case PropertyType::Vec3:
                case PropertyType::Color3:
                    return PropertyValue::FromVec3(*static_cast<const glm::vec3*>(ptr));
                case PropertyType::Vec4:
                case PropertyType::Color4:
                    return PropertyValue::FromVec4(*static_cast<const glm::vec4*>(ptr));
                case PropertyType::Quat:
                    return PropertyValue::FromQuat(*static_cast<const glm::quat*>(ptr));
                case PropertyType::IVec3:
                    return PropertyValue::FromIVec3(*static_cast<const glm::ivec3*>(ptr));
                case PropertyType::String:
                    return PropertyValue::FromString(*static_cast<const std::string*>(ptr));
                case PropertyType::StringList:
                    return PropertyValue::FromStringList(*static_cast<const std::vector<std::string>*>(ptr));
                case PropertyType::Enum: {
                    const uint64_t raw = ReadEnumRaw(prop, ptr);
                    if (prop.EnumToString) {
                        return PropertyValue::FromString(prop.EnumToString(raw));
                    }
                    if (!prop.EnumNames.empty()) {
                        const size_t idx = static_cast<size_t>(raw);
                        return PropertyValue::FromString(
                            idx < prop.EnumNames.size() ? prop.EnumNames[idx] : prop.EnumNames.front());
                    }
                    return prop.IsSigned
                        ? PropertyValue::FromInt(static_cast<int64_t>(raw))
                        : PropertyValue::FromUInt64(raw);
                }
                case PropertyType::Bitmask: {
                    const uint64_t raw = ReadUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4);
                    if (prop.EnumToString) {
                        return PropertyValue::FromString(prop.EnumToString(raw));
                    }
                    return PropertyValue::FromUInt64(raw);
                }
                case PropertyType::SubStruct:
                    return PropertyValue::Null();
            }
            return PropertyValue::Null();
        }

        void WritePropertyValueToComponent(const PropertyMeta& prop, void* component, const PropertyValue& val) {
            if (prop.CustomSet) {
                prop.CustomSet(component, val);
                return;
            }
            if (!prop.MemberPtr || !component) {
                return;
            }
            void* ptr = prop.MemberPtr(component);
            switch (prop.Type) {
                case PropertyType::Bool: {
                    auto& dst = *static_cast<bool*>(ptr);
                    dst = val.AsBool(dst);
                    break;
                }
                case PropertyType::Int32: {
                    const int64_t cur = ReadSignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4);
                    WriteSignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4, val.AsInt(cur));
                    break;
                }
                case PropertyType::Int64: {
                    auto& dst = *static_cast<int64_t*>(ptr);
                    dst = val.AsInt(dst);
                    break;
                }
                case PropertyType::UInt32: {
                    const uint64_t cur = ReadUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4);
                    WriteUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4, val.AsUInt64(cur));
                    break;
                }
                case PropertyType::UInt64:
                case PropertyType::AssetUUID:
                case PropertyType::EntityUUID: {
                    auto& dst = *static_cast<uint64_t*>(ptr);
                    dst = val.AsUInt64(dst);
                    break;
                }
                case PropertyType::Float: {
                    auto& dst = *static_cast<float*>(ptr);
                    dst = val.AsFloat(dst);
                    break;
                }
                case PropertyType::Double: {
                    auto& dst = *static_cast<double*>(ptr);
                    dst = val.AsDouble(dst);
                    break;
                }
                case PropertyType::Vec2: {
                    auto& dst = *static_cast<glm::vec2*>(ptr);
                    dst = val.AsVec2(dst);
                    break;
                }
                case PropertyType::Vec3:
                case PropertyType::Color3: {
                    auto& dst = *static_cast<glm::vec3*>(ptr);
                    dst = val.AsVec3(dst);
                    break;
                }
                case PropertyType::Vec4:
                case PropertyType::Color4: {
                    auto& dst = *static_cast<glm::vec4*>(ptr);
                    dst = val.AsVec4(dst);
                    break;
                }
                case PropertyType::Quat: {
                    auto& dst = *static_cast<glm::quat*>(ptr);
                    dst = val.AsQuat(dst);
                    break;
                }
                case PropertyType::IVec3: {
                    auto& dst = *static_cast<glm::ivec3*>(ptr);
                    dst = val.AsIVec3(dst);
                    break;
                }
                case PropertyType::String: {
                    auto& dst = *static_cast<std::string*>(ptr);
                    if (val.Kind == PropertyValueKind::String) {
                        dst = val.AsString();
                    }
                    break;
                }
                case PropertyType::StringList: {
                    auto& dst = *static_cast<std::vector<std::string>*>(ptr);
                    if (val.Kind == PropertyValueKind::StringList) {
                        dst = val.AsStringList();
                    }
                    break;
                }
                case PropertyType::Enum: {
                    if (val.Kind == PropertyValueKind::String) {
                        if (prop.StringToEnum) {
                            uint64_t parsed = 0;
                            if (prop.StringToEnum(val.AsString(), parsed)) {
                                WriteEnumRaw(prop, ptr, parsed);
                            }
                        } else if (!prop.EnumNames.empty()) {
                            for (size_t i = 0; i < prop.EnumNames.size(); ++i) {
                                if (prop.EnumNames[i] == val.AsString()) {
                                    WriteEnumRaw(prop, ptr, static_cast<uint64_t>(i));
                                    break;
                                }
                            }
                        }
                    } else {
                        const uint64_t fallback = ReadEnumRaw(prop, ptr);
                        WriteEnumRaw(prop, ptr, prop.IsSigned ? static_cast<uint64_t>(val.AsInt(static_cast<int64_t>(fallback)))
                                                              : val.AsUInt64(fallback));
                    }
                    break;
                }
                case PropertyType::Bitmask: {
                    if (val.Kind == PropertyValueKind::String && prop.StringToEnum) {
                        uint64_t parsed = 0;
                        if (prop.StringToEnum(val.AsString(), parsed)) {
                            WriteUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4, parsed);
                        }
                    } else {
                        const uint64_t cur = ReadUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4);
                        WriteUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4, val.AsUInt64(cur));
                    }
                    break;
                }
                case PropertyType::SubStruct:
                    break;
            }
        }

        const PropertyValue* FindTreeProperty(const ComponentPropertyTree& tree, const PropertyMeta& prop) {
            if (const auto it = tree.Properties.find(prop.Name); it != tree.Properties.end()) {
                return &it->second;
            }
            if (!prop.YamlKey.empty()) {
                if (const auto it = tree.Properties.find(prop.YamlKey); it != tree.Properties.end()) {
                    return &it->second;
                }
            }
            for (const auto& legacy : prop.LegacyYamlKeys) {
                if (const auto it = tree.Properties.find(legacy); it != tree.Properties.end()) {
                    return &it->second;
                }
            }
            return nullptr;
        }

        const PropertyMeta* FindMatchingYamlProperty(const TypeDescriptor& desc, std::string_view yamlKey) {
            for (const auto& prop : desc.Properties) {
                if (!HasPropertyFlag(prop.Flags, PropertyFlags::Serialized)) {
                    continue;
                }
                if (prop.EffectiveYamlKey() == yamlKey || prop.Name == yamlKey) {
                    return &prop;
                }
                for (const auto& legacy : prop.LegacyYamlKeys) {
                    if (legacy == yamlKey) {
                        return &prop;
                    }
                }
            }
            return nullptr;
        }

        bool ParseYamlScalar(const PropertyMeta& prop,
                             std::string_view trimmedVal,
                             std::string_view rawAfterColon,
                             PropertyValue& outVal) {
            switch (prop.Type) {
                case PropertyType::Bool: {
                    bool b = false;
                    if (!CodecYaml::ParseBool(trimmedVal, b)) return false;
                    outVal = PropertyValue::FromBool(b);
                    return true;
                }
                case PropertyType::Int32: {
                    if (trimmedVal.empty()) return false;
                    int32_t parsed = 0;
                    const auto [end, ec] = std::from_chars(trimmedVal.data(), trimmedVal.data() + trimmedVal.size(), parsed);
                    if (ec != std::errc{} || end != trimmedVal.data() + trimmedVal.size()) return false;
                    outVal = PropertyValue::FromInt(parsed);
                    return true;
                }
                case PropertyType::Int64: {
                    if (trimmedVal.empty()) return false;
                    int64_t parsed = 0;
                    const auto [end, ec] = std::from_chars(trimmedVal.data(), trimmedVal.data() + trimmedVal.size(), parsed);
                    if (ec != std::errc{} || end != trimmedVal.data() + trimmedVal.size()) return false;
                    outVal = PropertyValue::FromInt(parsed);
                    return true;
                }
                case PropertyType::UInt32:
                case PropertyType::UInt64:
                case PropertyType::AssetUUID:
                case PropertyType::EntityUUID: {
                    if (trimmedVal.empty() || trimmedVal.front() == '-') return false;
                    try {
                        size_t idx = 0;
                        const unsigned long long parsed = std::stoull(std::string(trimmedVal), &idx, 0);
                        if (idx != trimmedVal.size()) return false;
                        outVal = PropertyValue::FromUInt64(static_cast<uint64_t>(parsed));
                        return true;
                    } catch (...) {
                        return false;
                    }
                }
                case PropertyType::Float: {
                    if (trimmedVal.empty()) return false;
                    try {
                        size_t idx = 0;
                        const float parsed = std::stof(std::string(trimmedVal), &idx);
                        if (idx != trimmedVal.size() || !std::isfinite(parsed)) return false;
                        outVal = PropertyValue::FromFloat(parsed);
                        return true;
                    } catch (...) {
                        return false;
                    }
                }
                case PropertyType::Double: {
                    if (trimmedVal.empty()) return false;
                    try {
                        size_t idx = 0;
                        const double parsed = std::stod(std::string(trimmedVal), &idx);
                        if (idx != trimmedVal.size() || !std::isfinite(parsed)) return false;
                        outVal = PropertyValue::FromDouble(parsed);
                        return true;
                    } catch (...) {
                        return false;
                    }
                }
                case PropertyType::Vec2: {
                    glm::vec2 v(0.0f);
                    if (!CodecYaml::ParseVec2(trimmedVal, v)) return false;
                    outVal = PropertyValue::FromVec2(v);
                    return true;
                }
                case PropertyType::Vec3:
                case PropertyType::Color3: {
                    glm::vec3 v(0.0f);
                    if (!CodecYaml::ParseVec3(trimmedVal, v)) return false;
                    outVal = PropertyValue::FromVec3(v);
                    return true;
                }
                case PropertyType::Vec4:
                case PropertyType::Color4: {
                    glm::vec4 v(0.0f);
                    if (!CodecYaml::ParseVec4(trimmedVal, v)) return false;
                    outVal = PropertyValue::FromVec4(v);
                    return true;
                }
                case PropertyType::Quat: {
                    glm::quat q(1.0f, 0.0f, 0.0f, 0.0f);
                    if (!CodecYaml::ParseQuat(trimmedVal, q)) return false;
                    outVal = PropertyValue::FromQuat(q);
                    return true;
                }
                case PropertyType::IVec3: {
                    glm::ivec3 iv(0);
                    if (!CodecYaml::ParseIVec3(trimmedVal, iv)) return false;
                    outVal = PropertyValue::FromIVec3(iv);
                    return true;
                }
                case PropertyType::String: {
                    if (HasPropertyFlag(prop.Flags, PropertyFlags::QuotedYaml)) {
                        outVal = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(rawAfterColon));
                    } else {
                        outVal = PropertyValue::FromString(std::string(trimmedVal));
                    }
                    return true;
                }
                case PropertyType::Enum: {
                    const std::string text = HasPropertyFlag(prop.Flags, PropertyFlags::QuotedYaml)
                        ? CodecYaml::UnescapeQuotedString(rawAfterColon)
                        : std::string(trimmedVal);
                    if (prop.StringToEnum) {
                        uint64_t parsed = 0;
                        if (!prop.StringToEnum(text, parsed)) return false;
                        outVal = PropertyValue::FromString(text);
                        return true;
                    }
                    if (!prop.EnumNames.empty()) {
                        const auto it = std::find(prop.EnumNames.begin(), prop.EnumNames.end(), text);
                        if (it != prop.EnumNames.end()) {
                            outVal = PropertyValue::FromString(text);
                            return true;
                        }
                        if (!HasPropertyFlag(prop.Flags, PropertyFlags::StrictYaml)) {
                            // Allow numeric enum values in legacy files
                            int64_t num = 0;
                            const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), num);
                            if (ec == std::errc{} && end == text.data() + text.size() &&
                                num >= 0 && static_cast<size_t>(num) < prop.EnumNames.size()) {
                                outVal = PropertyValue::FromString(prop.EnumNames[static_cast<size_t>(num)]);
                                return true;
                            }
                        }
                        return false;
                    }
                    // Numeric enum without string mapping
                    if (prop.IsSigned) {
                        int64_t parsed = 0;
                        const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
                        if (ec != std::errc{} || end != text.data() + text.size()) return false;
                        outVal = PropertyValue::FromInt(parsed);
                        return true;
                    } else {
                        uint64_t parsed = 0;
                        const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
                        if (ec != std::errc{} || end != text.data() + text.size()) return false;
                        outVal = PropertyValue::FromUInt64(parsed);
                        return true;
                    }
                }
                case PropertyType::Bitmask: {
                    if (prop.StringToEnum) {
                        uint64_t parsed = 0;
                        if (prop.StringToEnum(trimmedVal, parsed)) {
                            outVal = PropertyValue::FromString(std::string(trimmedVal));
                            return true;
                        }
                    }
                    if (!trimmedVal.empty() && trimmedVal.front() != '-') {
                        try {
                            size_t idx = 0;
                            const unsigned long long parsed = std::stoull(std::string(trimmedVal), &idx, 0);
                            if (idx == trimmedVal.size()) {
                                outVal = PropertyValue::FromUInt64(static_cast<uint64_t>(parsed));
                                return true;
                            }
                        } catch (...) {}
                    }
                    return false;
                }
                case PropertyType::StringList:
                    return CodecYaml::ParsePropertyValue(PropertyValueKind::StringList, trimmedVal, outVal);
                case PropertyType::SubStruct:
                    return false;
            }
            return false;
        }

    } // namespace

    bool WritePropertyTreeFromDescriptor(const TypeDescriptor& desc,
                                         const void* component,
                                         ComponentPropertyTree& outTree) {
        if (!component) {
            return false;
        }
        outTree.ComponentName = desc.TypeName;
        for (const auto& prop : desc.Properties) {
            if (!HasPropertyFlag(prop.Flags, PropertyFlags::Serialized)) {
                continue;
            }
            outTree.Properties[prop.Name] = ReadPropertyValueFromComponent(prop, component);
        }
        return true;
    }

    bool ReadPropertyTreeToDescriptor(const TypeDescriptor& desc,
                                      const ComponentReadContext& ctx,
                                      void* component,
                                      const ComponentPropertyTree& tree) {
        if (!component) {
            return false;
        }
        for (const auto& prop : desc.Properties) {
            if (!HasPropertyFlag(prop.Flags, PropertyFlags::Serialized)) {
                continue;
            }
            const PropertyValue* found = FindTreeProperty(tree, prop);
            if (!found) {
                continue;
            }
            PropertyValue resolved = *found;
            if (HasPropertyFlag(prop.Flags, PropertyFlags::EntityRef) && ctx.EntityUUIDMap) {
                const uint64_t oldId = resolved.AsUInt64(0);
                if (oldId != 0) {
                    const auto it = ctx.EntityUUIDMap->find(UUID(oldId));
                    if (it != ctx.EntityUUIDMap->end() &&
                        ctx.Registry.valid(it->second) &&
                        ctx.Registry.all_of<IDComponent>(it->second)) {
                        resolved = PropertyValue::FromUInt64(static_cast<uint64_t>(ctx.Registry.get<IDComponent>(it->second).ID));
                    }
                }
            }
            WritePropertyValueToComponent(prop, component, resolved);
        }
        if (desc.PostDeserializeClampFn) {
            desc.PostDeserializeClampFn(component);
        }
        if (desc.PostReadFn) {
            desc.PostReadFn(ctx, component);
        }
        return true;
    }

    void RemapEntityRefsInComponent(const TypeDescriptor& desc,
                                    const ComponentCopyContext& ctx,
                                    void* dstComponent) {
        if (!dstComponent || ctx.UUIDMap.empty()) {
            return;
        }
        for (const auto& prop : desc.Properties) {
            if (!HasPropertyFlag(prop.Flags, PropertyFlags::EntityRef)) {
                continue;
            }
            const PropertyValue cur = ReadPropertyValueFromComponent(prop, dstComponent);
            const uint64_t oldId = cur.AsUInt64(0);
            if (oldId == 0) {
                continue;
            }
            const auto it = ctx.UUIDMap.find(UUID(oldId));
            if (it != ctx.UUIDMap.end() &&
                ctx.DstRegistry.valid(it->second) &&
                ctx.DstRegistry.all_of<IDComponent>(it->second)) {
                const uint64_t newId = static_cast<uint64_t>(ctx.DstRegistry.get<IDComponent>(it->second).ID);
                WritePropertyValueToComponent(prop, dstComponent, PropertyValue::FromUInt64(newId));
            }
        }
    }

    bool WriteYamlSectionFromDescriptor(const TypeDescriptor& desc,
                                        const ComponentPropertyTree& tree,
                                        const void* defaultComponent,
                                        std::ostream& out) {
        out << "    " << desc.TypeName << ":\n";
        for (const auto& prop : desc.Properties) {
            if (!HasPropertyFlag(prop.Flags, PropertyFlags::Serialized)) {
                continue;
            }
            const std::string_view yamlKey = prop.EffectiveYamlKey();
            const PropertyValue* found = FindTreeProperty(tree, prop);
            PropertyValue val = found
                ? *found
                : (defaultComponent ? ReadPropertyValueFromComponent(prop, defaultComponent) : PropertyValue::Null());

            switch (prop.Type) {
                case PropertyType::Bool:
                    out << "      " << yamlKey << ": " << (val.AsBool(false) ? "true" : "false") << "\n";
                    break;
                case PropertyType::Int32:
                case PropertyType::Int64:
                    out << "      " << yamlKey << ": " << val.AsInt(0) << "\n";
                    break;
                case PropertyType::UInt32:
                case PropertyType::UInt64:
                case PropertyType::AssetUUID:
                case PropertyType::EntityUUID: {
                    const uint64_t uval = val.AsUInt64(0);
                    if (HasPropertyFlag(prop.Flags, PropertyFlags::HexYaml)) {
                        const auto prevFlags = out.flags();
                        out << "      " << yamlKey << ": 0x" << std::hex << uval << "\n";
                        out.flags(prevFlags);
                    } else {
                        out << "      " << yamlKey << ": " << uval << "\n";
                    }
                    break;
                }
                case PropertyType::Float:
                    out << "      " << yamlKey << ": " << val.AsFloat(0.0f) << "\n";
                    break;
                case PropertyType::Double:
                    out << "      " << yamlKey << ": " << val.AsDouble(0.0) << "\n";
                    break;
                case PropertyType::Vec2:
                    CodecYaml::WriteVec2(out, yamlKey, val.AsVec2());
                    break;
                case PropertyType::Vec3:
                case PropertyType::Color3:
                    CodecYaml::WriteVec3(out, yamlKey, val.AsVec3());
                    break;
                case PropertyType::Vec4:
                case PropertyType::Color4:
                    CodecYaml::WriteVec4(out, yamlKey, val.AsVec4());
                    break;
                case PropertyType::Quat:
                    CodecYaml::WriteQuat(out, yamlKey, val.AsQuat());
                    break;
                case PropertyType::IVec3:
                    CodecYaml::WriteIVec3(out, yamlKey, val.AsIVec3());
                    break;
                case PropertyType::String:
                    if (HasPropertyFlag(prop.Flags, PropertyFlags::QuotedYaml)) {
                        out << "      " << yamlKey << ": " << CodecYaml::EscapeQuotedString(val.AsString()) << "\n";
                    } else {
                        out << "      " << yamlKey << ": " << val.AsString() << "\n";
                    }
                    break;
                case PropertyType::StringList: {
                    const auto& items = val.AsStringList();
                    if (!items.empty()) {
                        out << "      " << yamlKey << ":\n";
                        for (const auto& item : items) {
                            out << "        - " << item << "\n";
                        }
                    }
                    break;
                }
                case PropertyType::Enum: {
                    if (val.Kind == PropertyValueKind::String) {
                        out << "      " << yamlKey << ": "
                            << (HasPropertyFlag(prop.Flags, PropertyFlags::QuotedYaml)
                                    ? CodecYaml::EscapeQuotedString(val.AsString())
                                    : val.AsString())
                            << "\n";
                    } else if (prop.EnumToString) {
                        out << "      " << yamlKey << ": " << prop.EnumToString(val.AsUInt64(0)) << "\n";
                    } else if (!prop.EnumNames.empty()) {
                        const size_t idx = static_cast<size_t>(val.AsUInt64(0));
                        const std::string& label = idx < prop.EnumNames.size() ? prop.EnumNames[idx] : prop.EnumNames.front();
                        out << "      " << yamlKey << ": " << label << "\n";
                    } else {
                        out << "      " << yamlKey << ": " << (prop.IsSigned ? val.AsInt(0) : static_cast<int64_t>(val.AsUInt64(0))) << "\n";
                    }
                    break;
                }
                case PropertyType::Bitmask: {
                    if (val.Kind == PropertyValueKind::String) {
                        out << "      " << yamlKey << ": " << val.AsString() << "\n";
                    } else if (prop.EnumToString) {
                        out << "      " << yamlKey << ": " << prop.EnumToString(val.AsUInt64(0)) << "\n";
                    } else {
                        out << "      " << yamlKey << ": " << val.AsUInt64(0) << "\n";
                    }
                    break;
                }
                case PropertyType::SubStruct:
                    break;
            }
        }
        return true;
    }

    bool ReadYamlLinesToDescriptor(const TypeDescriptor& desc,
                                   const std::vector<std::string>& lines,
                                   ComponentPropertyTree& outTree) {
        outTree.ComponentName = desc.TypeName;
        const PropertyMeta* activeListProp = nullptr;
        std::vector<std::string> activeListItems;

        const auto flushList = [&]() {
            if (activeListProp) {
                outTree.Properties[activeListProp->Name] = PropertyValue::FromStringList(std::move(activeListItems));
                activeListItems.clear();
                activeListProp = nullptr;
            }
        };

        for (const auto& line : lines) {
            const std::string trimmed = CodecYaml::Trim(line);
            if (trimmed.empty() || trimmed[0] == '#') {
                continue;
            }

            if (activeListProp && trimmed.starts_with("- ")) {
                const std::string item = CodecYaml::Trim(std::string_view(trimmed).substr(2));
                if (!item.empty()) {
                    activeListItems.push_back(item);
                }
                continue;
            }

            std::string key;
            std::string val;
            std::string_view rawAfterColon;
            if (!CodecYaml::TrySplitKeyValue(trimmed, key, val, &rawAfterColon)) {
                continue;
            }

            flushList();

            const PropertyMeta* prop = FindMatchingYamlProperty(desc, key);
            if (!prop) {
                continue;
            }

            if (prop->Type == PropertyType::StringList && val.empty()) {
                activeListProp = prop;
                activeListItems.clear();
                continue;
            }

            PropertyValue parsed;
            if (ParseYamlScalar(*prop, val, rawAfterColon, parsed)) {
                outTree.Properties[prop->Name] = std::move(parsed);
            } else if (HasPropertyFlag(prop->Flags, PropertyFlags::StrictYaml)) {
                return false;
            }
        }

        flushList();
        return true;
    }

    std::vector<std::string_view> GetLegacySectionAliasesForType(std::string_view typeName) {
        std::vector<std::string_view> aliases;
        if (const TypeDescriptor* desc = ReflectionRegistry::Get().FindType(typeName)) {
            aliases.reserve(desc->LegacyAliases.size());
            for (const auto& alias : desc->LegacyAliases) {
                aliases.push_back(alias);
            }
        }
        return aliases;
    }

} // namespace Kite::ReflectedCodecDetail
