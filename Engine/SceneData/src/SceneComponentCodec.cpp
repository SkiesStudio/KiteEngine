#include <Axle/SceneComponentCodec.hpp>
#include <Axle/ComponentCodec.hpp>
#include <Axle/DataComponents.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <unordered_set>

namespace Axle {

    namespace {

        bool FloatBitsOrValueEqual(float a, float b) {
            if (std::isnan(a) && std::isnan(b)) return true;
            return a == b;
        }

        bool DoubleBitsOrValueEqual(double a, double b) {
            if (std::isnan(a) && std::isnan(b)) return true;
            return a == b;
        }

        std::string StripBracketsAndCommas(std::string_view raw) {
            std::string text = CodecYaml::Trim(raw);
            if (text.size() >= 2 && text.front() == '[' && text.back() == ']') {
                text = text.substr(1, text.size() - 2);
            }
            std::replace(text.begin(), text.end(), ',', ' ');
            return text;
        }

    } // namespace

    PropertyValue PropertyValue::FromBool(bool v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::Bool;
        out.BoolVal = v;
        return out;
    }

    PropertyValue PropertyValue::FromInt(int64_t v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::Int64;
        out.IntVal = v;
        out.DoubleVal = static_cast<double>(v);
        return out;
    }

    PropertyValue PropertyValue::FromUInt64(uint64_t v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::UInt64;
        out.UIntVal = v;
        out.DoubleVal = static_cast<double>(v);
        return out;
    }

    PropertyValue PropertyValue::FromFloat(float v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::Float;
        out.VecVal.x = v;
        out.DoubleVal = static_cast<double>(v);
        return out;
    }

    PropertyValue PropertyValue::FromDouble(double v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::Double;
        out.DoubleVal = v;
        out.VecVal.x = static_cast<float>(v);
        return out;
    }

    PropertyValue PropertyValue::FromString(std::string v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::String;
        out.StringVal = std::move(v);
        return out;
    }

    PropertyValue PropertyValue::FromVec2(const glm::vec2& v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::Vec2;
        out.VecVal = glm::vec4(v.x, v.y, 0.0f, 0.0f);
        return out;
    }

    PropertyValue PropertyValue::FromVec3(const glm::vec3& v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::Vec3;
        out.VecVal = glm::vec4(v.x, v.y, v.z, 0.0f);
        return out;
    }

    PropertyValue PropertyValue::FromVec4(const glm::vec4& v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::Vec4;
        out.VecVal = v;
        return out;
    }

    PropertyValue PropertyValue::FromQuat(const glm::quat& v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::Quat;
        out.VecVal = glm::vec4(v.x, v.y, v.z, v.w);
        return out;
    }

    PropertyValue PropertyValue::FromIVec3(const glm::ivec3& v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::IVec3;
        out.IVecVal = v;
        return out;
    }

    PropertyValue PropertyValue::FromStringList(std::vector<std::string> v) {
        PropertyValue out;
        out.Kind = PropertyValueKind::StringList;
        out.StringListVal = std::move(v);
        return out;
    }

    bool PropertyValue::AsBool(bool fallback) const {
        if (Kind == PropertyValueKind::Bool) return BoolVal;
        if (Kind == PropertyValueKind::Int64) return IntVal != 0;
        if (Kind == PropertyValueKind::UInt64) return UIntVal != 0;
        if (Kind == PropertyValueKind::String) {
            bool parsed = fallback;
            if (CodecYaml::ParseBool(StringVal, parsed)) return parsed;
        }
        return fallback;
    }

    int64_t PropertyValue::AsInt(int64_t fallback) const {
        if (Kind == PropertyValueKind::Int64) return IntVal;
        if (Kind == PropertyValueKind::UInt64) return static_cast<int64_t>(UIntVal);
        if (Kind == PropertyValueKind::Float) return static_cast<int64_t>(VecVal.x);
        if (Kind == PropertyValueKind::Double) return static_cast<int64_t>(DoubleVal);
        if (Kind == PropertyValueKind::Bool) return BoolVal ? 1 : 0;
        return fallback;
    }

    uint64_t PropertyValue::AsUInt64(uint64_t fallback) const {
        if (Kind == PropertyValueKind::UInt64) return UIntVal;
        if (Kind == PropertyValueKind::Int64) return IntVal >= 0 ? static_cast<uint64_t>(IntVal) : fallback;
        if (Kind == PropertyValueKind::Float) return VecVal.x >= 0.0f ? static_cast<uint64_t>(VecVal.x) : fallback;
        if (Kind == PropertyValueKind::Double) return DoubleVal >= 0.0 ? static_cast<uint64_t>(DoubleVal) : fallback;
        if (Kind == PropertyValueKind::Bool) return BoolVal ? 1ull : 0ull;
        return fallback;
    }

    float PropertyValue::AsFloat(float fallback) const {
        if (Kind == PropertyValueKind::Float) return VecVal.x;
        if (Kind == PropertyValueKind::Double) return static_cast<float>(DoubleVal);
        if (Kind == PropertyValueKind::Int64) return static_cast<float>(IntVal);
        if (Kind == PropertyValueKind::UInt64) return static_cast<float>(UIntVal);
        return fallback;
    }

    double PropertyValue::AsDouble(double fallback) const {
        if (Kind == PropertyValueKind::Double || Kind == PropertyValueKind::Float) return DoubleVal;
        if (Kind == PropertyValueKind::Int64) return static_cast<double>(IntVal);
        if (Kind == PropertyValueKind::UInt64) return static_cast<double>(UIntVal);
        return fallback;
    }

    const std::string& PropertyValue::AsString() const {
        return StringVal;
    }

    glm::vec2 PropertyValue::AsVec2(const glm::vec2& fallback) const {
        if (Kind == PropertyValueKind::Vec2 || Kind == PropertyValueKind::Vec3 || Kind == PropertyValueKind::Vec4) {
            return glm::vec2(VecVal.x, VecVal.y);
        }
        return fallback;
    }

    glm::vec3 PropertyValue::AsVec3(const glm::vec3& fallback) const {
        if (Kind == PropertyValueKind::Vec3 || Kind == PropertyValueKind::Vec4) {
            return glm::vec3(VecVal.x, VecVal.y, VecVal.z);
        }
        return fallback;
    }

    glm::vec4 PropertyValue::AsVec4(const glm::vec4& fallback) const {
        if (Kind == PropertyValueKind::Vec4 || Kind == PropertyValueKind::Vec3 || Kind == PropertyValueKind::Vec2) {
            return VecVal;
        }
        return fallback;
    }

    glm::quat PropertyValue::AsQuat(const glm::quat& fallback) const {
        if (Kind == PropertyValueKind::Quat || Kind == PropertyValueKind::Vec4) {
            return glm::quat(VecVal.w, VecVal.x, VecVal.y, VecVal.z);
        }
        return fallback;
    }

    glm::ivec3 PropertyValue::AsIVec3(const glm::ivec3& fallback) const {
        if (Kind == PropertyValueKind::IVec3) return IVecVal;
        return fallback;
    }

    const std::vector<std::string>& PropertyValue::AsStringList() const {
        return StringListVal;
    }

    bool PropertyValue::operator==(const PropertyValue& other) const {
        if (Kind != other.Kind) return false;
        switch (Kind) {
            case PropertyValueKind::Null:       return true;
            case PropertyValueKind::Bool:       return BoolVal == other.BoolVal;
            case PropertyValueKind::Int64:      return IntVal == other.IntVal;
            case PropertyValueKind::UInt64:     return UIntVal == other.UIntVal;
            case PropertyValueKind::Float:      return FloatBitsOrValueEqual(VecVal.x, other.VecVal.x);
            case PropertyValueKind::Double:     return DoubleBitsOrValueEqual(DoubleVal, other.DoubleVal);
            case PropertyValueKind::String:     return StringVal == other.StringVal;
            case PropertyValueKind::Vec2:
                return FloatBitsOrValueEqual(VecVal.x, other.VecVal.x) &&
                       FloatBitsOrValueEqual(VecVal.y, other.VecVal.y);
            case PropertyValueKind::Vec3:
                return FloatBitsOrValueEqual(VecVal.x, other.VecVal.x) &&
                       FloatBitsOrValueEqual(VecVal.y, other.VecVal.y) &&
                       FloatBitsOrValueEqual(VecVal.z, other.VecVal.z);
            case PropertyValueKind::Vec4:
            case PropertyValueKind::Quat:
                return FloatBitsOrValueEqual(VecVal.x, other.VecVal.x) &&
                       FloatBitsOrValueEqual(VecVal.y, other.VecVal.y) &&
                       FloatBitsOrValueEqual(VecVal.z, other.VecVal.z) &&
                       FloatBitsOrValueEqual(VecVal.w, other.VecVal.w);
            case PropertyValueKind::IVec3:
                return IVecVal == other.IVecVal;
            case PropertyValueKind::StringList:
                return StringListVal == other.StringListVal;
        }
        return false;
    }

    namespace CodecYaml {

        std::string Trim(std::string_view text) {
            const size_t first = text.find_first_not_of(" \t\r\n");
            if (first == std::string_view::npos) return {};
            const size_t last = text.find_last_not_of(" \t\r\n");
            return std::string(text.substr(first, last - first + 1));
        }

        bool ParseBool(std::string_view raw, bool& out) {
            const std::string trimmed = Trim(raw);
            if (trimmed == "true" || trimmed == "1") {
                out = true;
                return true;
            }
            if (trimmed == "false" || trimmed == "0") {
                out = false;
                return true;
            }
            return false;
        }

        bool TrySplitKeyValue(std::string_view line, std::string& outKey, std::string& outValue, std::string_view* outRawAfterColon) {
            const std::string_view stripped = [&]() {
                const size_t first = line.find_first_not_of(" \t\r\n");
                if (first == std::string_view::npos) return std::string_view{};
                const size_t last = line.find_last_not_of(" \t\r\n");
                return line.substr(first, last - first + 1);
            }();
            const size_t colon = stripped.find(':');
            if (colon == std::string_view::npos) return false;
            outKey = Trim(stripped.substr(0, colon));
            if (outKey.empty()) return false;
            const std::string_view afterColon = stripped.substr(colon + 1);
            if (outRawAfterColon) *outRawAfterColon = afterColon;
            outValue = Trim(afterColon);
            return true;
        }

        bool ParseVec2(std::string_view raw, glm::vec2& out) {
            std::istringstream iss(StripBracketsAndCommas(raw));
            glm::vec2 parsed = out;
            if (iss >> parsed.x >> parsed.y) {
                out = parsed;
                return true;
            }
            return false;
        }

        bool ParseVec3(std::string_view raw, glm::vec3& out) {
            std::istringstream iss(StripBracketsAndCommas(raw));
            glm::vec3 parsed = out;
            if (iss >> parsed.x >> parsed.y >> parsed.z) {
                out = parsed;
                return true;
            }
            return false;
        }

        bool ParseVec4(std::string_view raw, glm::vec4& out) {
            std::istringstream iss(StripBracketsAndCommas(raw));
            glm::vec4 parsed = out;
            if (iss >> parsed.x >> parsed.y >> parsed.z >> parsed.w) {
                out = parsed;
                return true;
            }
            return false;
        }

        bool ParseQuat(std::string_view raw, glm::quat& out) {
            std::istringstream iss(StripBracketsAndCommas(raw));
            float w = out.w, x = out.x, y = out.y, z = out.z;
            if (iss >> w >> x >> y >> z) {
                out = glm::quat(w, x, y, z);
                return true;
            }
            return false;
        }

        bool ParseIVec3(std::string_view raw, glm::ivec3& out) {
            std::istringstream iss(StripBracketsAndCommas(raw));
            glm::ivec3 parsed = out;
            if (iss >> parsed.x >> parsed.y >> parsed.z) {
                out = parsed;
                return true;
            }
            return false;
        }

        std::string EscapeQuotedString(std::string_view value) {
            std::string out;
            out.reserve(value.size() + 2);
            out.push_back('"');
            for (char c : value) {
                switch (c) {
                    case '\\': out += "\\\\"; break;
                    case '"':  out += "\\\""; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:   out.push_back(c); break;
                }
            }
            out.push_back('"');
            return out;
        }

        std::string UnescapeQuotedString(std::string_view rawAfterColon) {
            const std::string trimmed = Trim(rawAfterColon);
            if (trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"') {
                std::string result;
                result.reserve(trimmed.size() - 2);
                for (size_t i = 1; i + 1 < trimmed.size(); ++i) {
                    if (trimmed[i] == '\\' && i + 2 < trimmed.size()) {
                        const char next = trimmed[i + 1];
                        if (next == '\\' || next == '"') {
                            result.push_back(next);
                            ++i;
                            continue;
                        }
                        if (next == 'n') { result.push_back('\n'); ++i; continue; }
                        if (next == 'r') { result.push_back('\r'); ++i; continue; }
                        if (next == 't') { result.push_back('\t'); ++i; continue; }
                    }
                    result.push_back(trimmed[i]);
                }
                return result;
            }
            if (!rawAfterColon.empty() && rawAfterColon.front() == ' ') {
                return std::string(rawAfterColon.substr(1));
            }
            return std::string(rawAfterColon);
        }

        void WriteVec2(std::ostream& out, std::string_view key, const glm::vec2& v) {
            out << "      " << key << ": [ " << v.x << " , " << v.y << " ]\n";
        }

        void WriteVec3(std::ostream& out, std::string_view key, const glm::vec3& v) {
            out << "      " << key << ": [ " << v.x << " , " << v.y << " , " << v.z << " ]\n";
        }

        void WriteVec4(std::ostream& out, std::string_view key, const glm::vec4& v) {
            out << "      " << key << ": [ " << v.x << " , " << v.y << " , " << v.z << " , " << v.w << " ]\n";
        }

        void WriteQuat(std::ostream& out, std::string_view key, const glm::quat& q) {
            out << "      " << key << ": [ " << q.w << " , " << q.x << " , " << q.y << " , " << q.z << " ]\n";
        }

        void WriteIVec3(std::ostream& out, std::string_view key, const glm::ivec3& v) {
            out << "      " << key << ": [ " << v.x << " , " << v.y << " , " << v.z << " ]\n";
        }

    } // namespace CodecYaml

    bool SceneComponentCodec::WriteComponentTree(const ComponentWriteContext& ctx,
                                                 std::string_view componentName,
                                                 ComponentPropertyTree& outTree) {
        outTree.ComponentName.clear();
        outTree.Properties.clear();
        if (!ctx.Registry.valid(ctx.Entity)) return false;

        const auto reg = ComponentCodecRegistry::Get().FindCodec(componentName);
        if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) return false;
        if (!reg->Codec->HasComponent(ctx.Registry, ctx.Entity)) return false;

        outTree.ComponentName = std::string(reg->Codec->GetComponentName());
        return reg->Codec->WritePropertyTree(ctx, outTree);
    }

    bool SceneComponentCodec::ReadComponentTree(const ComponentReadContext& ctx,
                                                const ComponentPropertyTree& tree) {
        if (!ctx.Registry.valid(ctx.Entity) || tree.ComponentName.empty()) return false;
        const auto reg = ComponentCodecRegistry::Get().FindCodec(tree.ComponentName);
        if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) return false;
        return reg->Codec->ReadPropertyTree(ctx, tree);
    }

    void SceneComponentCodec::DiffComponentTree(const ComponentPropertyTree& baseTree,
                                                const ComponentPropertyTree& modifiedTree,
                                                std::vector<PropertyOverrideOp>& outOps) {
        const std::string& compName = !modifiedTree.ComponentName.empty() ? modifiedTree.ComponentName : baseTree.ComponentName;

        for (const auto& [path, modVal] : modifiedTree.Properties) {
            const auto baseIt = baseTree.Properties.find(path);
            if (baseIt == baseTree.Properties.end() || baseIt->second != modVal) {
                outOps.push_back({ compName, path, modVal, false });
            }
        }
        for (const auto& [path, _] : baseTree.Properties) {
            if (modifiedTree.Properties.find(path) == modifiedTree.Properties.end()) {
                outOps.push_back({ compName, path, PropertyValue::Null(), true });
            }
        }
    }

    void SceneComponentCodec::ApplyComponentPatch(ComponentPropertyTree& targetTree,
                                                  const std::vector<PropertyOverrideOp>& ops) {
        for (const auto& op : ops) {
            if (!op.ComponentName.empty() && !targetTree.ComponentName.empty() && op.ComponentName != targetTree.ComponentName) {
                continue;
            }
            if (op.Remove) {
                targetTree.Properties.erase(op.PropertyPath);
            } else {
                targetTree.Properties[op.PropertyPath] = op.Value;
            }
        }
    }

    bool SceneComponentCodec::WriteEntitySnapshot(const ComponentWriteContext& ctx,
                                                  EntityPropertySnapshot& outSnapshot) {
        outSnapshot = EntityPropertySnapshot{};
        if (!ctx.Registry.valid(ctx.Entity)) return false;

        if (const auto* idComp = ctx.Registry.try_get<IDComponent>(ctx.Entity)) {
            outSnapshot.EntityUUID = idComp->ID;
        }

        const auto codecs = ComponentCodecRegistry::Get().GetRegisteredCodecs();
        for (const auto& reg : codecs) {
            if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) continue;
            if (!reg->Codec->HasComponent(ctx.Registry, ctx.Entity)) continue;

            ComponentPropertyTree tree;
            tree.ComponentName = std::string(reg->Codec->GetComponentName());
            if (!reg->Codec->WritePropertyTree(ctx, tree)) {
                return false;
            }
            outSnapshot.Components.emplace(tree.ComponentName, std::move(tree));
        }

        if (const auto* passive = ctx.Registry.try_get<PassiveExtensionComponent>(ctx.Entity)) {
            outSnapshot.PassiveSections = passive->Sections;
        }
        return true;
    }

    bool SceneComponentCodec::ReadEntitySnapshot(const ComponentReadContext& ctx,
                                                 const EntityPropertySnapshot& snapshot) {
        if (!ctx.Registry.valid(ctx.Entity)) return false;

        if (static_cast<uint64_t>(snapshot.EntityUUID) != 0) {
            if (auto* idComp = ctx.Registry.try_get<IDComponent>(ctx.Entity)) {
                idComp->ID = snapshot.EntityUUID;
            } else {
                ctx.Registry.emplace<IDComponent>(ctx.Entity, snapshot.EntityUUID);
            }
        }

        const auto codecs = ComponentCodecRegistry::Get().GetRegisteredCodecs();
        for (const auto& reg : codecs) {
            if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) continue;
            const std::string compName(reg->Codec->GetComponentName());
            const auto it = snapshot.Components.find(compName);
            if (it == snapshot.Components.end()) {
                if (reg->Codec->HasComponent(ctx.Registry, ctx.Entity)) {
                    reg->Codec->RemoveComponent(ctx.Registry, ctx.Entity);
                }
            }
        }

        for (const auto& [compName, tree] : snapshot.Components) {
            ComponentPropertyTree resolvedTree = tree;
            if (resolvedTree.ComponentName.empty()) resolvedTree.ComponentName = compName;
            if (!ReadComponentTree(ctx, resolvedTree)) {
                return false;
            }
        }

        if (snapshot.PassiveSections.empty()) {
            ctx.Registry.remove<PassiveExtensionComponent>(ctx.Entity);
        } else {
            ctx.Registry.emplace_or_replace<PassiveExtensionComponent>(ctx.Entity).Sections = snapshot.PassiveSections;
        }
        return true;
    }

    void SceneComponentCodec::DiffEntitySnapshots(const EntityPropertySnapshot& baseSnap,
                                                  const EntityPropertySnapshot& modSnap,
                                                  ComponentPatch& outPatch) {
        outPatch = ComponentPatch{};

        for (const auto& [compName, baseTree] : baseSnap.Components) {
            const auto modIt = modSnap.Components.find(compName);
            if (modIt == modSnap.Components.end()) {
                outPatch.RemovedComponents.push_back(compName);
            } else {
                DiffComponentTree(baseTree, modIt->second, outPatch.PropertyOps);
            }
        }

        for (const auto& [compName, modTree] : modSnap.Components) {
            if (baseSnap.Components.find(compName) == baseSnap.Components.end()) {
                outPatch.AddedComponents.push_back(compName);
                for (const auto& [path, val] : modTree.Properties) {
                    outPatch.PropertyOps.push_back({ compName, path, val, false });
                }
            }
        }
    }

    bool SceneComponentCodec::ApplyEntityPatch(const ComponentReadContext& ctx,
                                               const ComponentPatch& patch) {
        if (!ctx.Registry.valid(ctx.Entity)) return false;

        auto& registry = ComponentCodecRegistry::Get();

        for (const auto& removed : patch.RemovedComponents) {
            const auto reg = registry.FindCodec(removed);
            if (reg && reg->Codec && reg->Codec->HasComponent(ctx.Registry, ctx.Entity)) {
                reg->Codec->RemoveComponent(ctx.Registry, ctx.Entity);
            }
        }

        std::map<std::string, std::vector<PropertyOverrideOp>> groupedOps;
        for (const auto& added : patch.AddedComponents) {
            groupedOps[added];
        }
        for (const auto& op : patch.PropertyOps) {
            groupedOps[op.ComponentName].push_back(op);
        }

        for (const auto& [compName, ops] : groupedOps) {
            const auto reg = registry.FindCodec(compName);
            if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) return false;

            ComponentPropertyTree tree;
            tree.ComponentName = std::string(reg->Codec->GetComponentName());
            if (reg->Codec->HasComponent(ctx.Registry, ctx.Entity)) {
                ComponentWriteContext writeCtx{ ctx.Registry, ctx.Entity, ctx.UserContext, false };
                if (!reg->Codec->WritePropertyTree(writeCtx, tree)) return false;
            }
            ApplyComponentPatch(tree, ops);
            if (!reg->Codec->ReadPropertyTree(ctx, tree)) return false;
        }
        return true;
    }

} // namespace Axle
