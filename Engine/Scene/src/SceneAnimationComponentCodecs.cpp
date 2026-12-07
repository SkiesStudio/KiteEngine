#include "SceneAnimationInternal.hpp"

#include <Kite/AnimationComponents.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/Components.hpp>
#include <Kite/PropertyReflection.hpp>
#include <Kite/ReflectedComponentCodec.hpp>
#include <Kite/SceneComponentCodec.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

namespace Kite::SceneAnimationDetail {

    namespace {

        struct ScopedYamlDoublePrecision {
            std::ostream& Stream;
            std::streamsize PrevPrecision;
            explicit ScopedYamlDoublePrecision(std::ostream& os, std::streamsize precision = 17)
                : Stream(os), PrevPrecision(os.precision()) {
                Stream << std::setprecision(precision);
            }
            ~ScopedYamlDoublePrecision() {
                Stream.precision(PrevPrecision);
            }
        };

        template<typename T>
        T& EnsureComp(entt::registry& registry, entt::entity entity) {
            if (registry.all_of<T>(entity)) return registry.get<T>(entity);
            return registry.emplace<T>(entity);
        }

        const PropertyValue* FindTreeProp(const ComponentPropertyTree& tree, std::string_view key) {
            const auto it = tree.Properties.find(std::string(key));
            return it == tree.Properties.end() ? nullptr : &it->second;
        }

        void RemapCopyUUID(UUID& id, const ComponentCopyContext& ctx) {
            if (static_cast<u64>(id) == 0u) return;
            const auto it = ctx.UUIDMap.find(id);
            if (it != ctx.UUIDMap.end() &&
                ctx.DstRegistry.valid(it->second) &&
                ctx.DstRegistry.all_of<IDComponent>(it->second)) {
                id = ctx.DstRegistry.get<IDComponent>(it->second).ID;
            }
        }

        template<typename CompT, glm::dvec3 CompT::*Member, int Axis>
        PropertyMeta MakeDVec3AxisMeta(std::string prefixName,
                                       std::string displayPrefix,
                                       const char* suffix) {
            PropertyMeta meta;
            meta.Name = prefixName + suffix;
            meta.DisplayName = displayPrefix + " " + suffix;
            meta.YamlKey = meta.Name;
            meta.Type = PropertyType::Double;
            meta.Flags = kDefaultPropertyFlags;
            meta.SizeBytes = sizeof(double);
            meta.CustomGet = [](const void* comp) -> PropertyValue {
                const glm::dvec3& v = static_cast<const CompT*>(comp)->*Member;
                return PropertyValue::FromDouble(Axis == 0 ? v.x : (Axis == 1 ? v.y : v.z));
            };
            meta.CustomSet = [](void* comp, const PropertyValue& val) -> bool {
                glm::dvec3& v = static_cast<CompT*>(comp)->*Member;
                const double cur = (Axis == 0 ? v.x : (Axis == 1 ? v.y : v.z));
                const double next = val.AsDouble(cur);
                if (!std::isfinite(next)) return false;
                if constexpr (Axis == 0) v.x = next;
                else if constexpr (Axis == 1) v.y = next;
                else v.z = next;
                return true;
            };
            return meta;
        }

        template<typename CompT, glm::dvec3 CompT::*Member>
        void AppendDVec3Properties(std::vector<PropertyMeta>& props,
                                   std::string prefixName,
                                   std::string displayPrefix) {
            props.push_back(MakeDVec3AxisMeta<CompT, Member, 0>(prefixName, displayPrefix, "X"));
            props.push_back(MakeDVec3AxisMeta<CompT, Member, 1>(prefixName, displayPrefix, "Y"));
            props.push_back(MakeDVec3AxisMeta<CompT, Member, 2>(prefixName, displayPrefix, "Z"));
        }

        void WriteDVec3Tree(ComponentPropertyTree& out, const std::string& prefix, const glm::dvec3& v) {
            out.Properties[prefix + "X"] = PropertyValue::FromDouble(v.x);
            out.Properties[prefix + "Y"] = PropertyValue::FromDouble(v.y);
            out.Properties[prefix + "Z"] = PropertyValue::FromDouble(v.z);
        }

        bool ParseDoubleStrict(std::string_view text, double& outVal) {
            try {
                size_t pos = 0;
                const std::string str(CodecYaml::Trim(text));
                if (str.empty()) return false;
                const double parsed = std::stod(str, &pos);
                if (pos != str.size() || !std::isfinite(parsed)) return false;
                outVal = parsed;
                return true;
            } catch (...) {
                return false;
            }
        }

        bool ParseUInt64Strict(std::string_view text, uint64_t& outVal) {
            try {
                size_t pos = 0;
                const std::string str(CodecYaml::Trim(text));
                if (str.empty()) return false;
                const uint64_t parsed = std::stoull(str, &pos, 0);
                if (pos != str.size()) return false;
                outVal = parsed;
                return true;
            } catch (...) {
                return false;
            }
        }

        void RegisterLookAtIKCodec(ComponentCodecRegistry& codecs) {
            TypeDescriptor desc;
            desc.TypeName = "LookAtIKComponent";
            desc.DisplayName = "Look-At IK";
            desc.Category = "Animation";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.CustomInspectorId = "LookAtIKComponent";
            desc.Properties = {
                MakeProperty<LookAtIKComponent, &LookAtIKComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeSubProperty<LookAtIKComponent, &LookAtIKComponent::Config, &LookAtIKConfig::Enabled>(
                    "ConfigEnabled", PropertyType::Bool),
                MakeSubProperty<LookAtIKComponent, &LookAtIKComponent::Config, &LookAtIKConfig::MasterWeight>(
                    "MasterWeight", PropertyType::Float).WithRange(0.0f, 1.0f, 0.01f),
                MakeSubProperty<LookAtIKComponent, &LookAtIKComponent::Config, &LookAtIKConfig::SmoothSpeed>(
                    "SmoothSpeed", PropertyType::Float).WithRange(0.0f, 60.0f, 0.25f),
                MakeSubProperty<LookAtIKComponent, &LookAtIKComponent::Config, &LookAtIKConfig::LocalForwardAxis>(
                    "LocalForwardAxis", PropertyType::Vec3),
                MakeSubProperty<LookAtIKComponent, &LookAtIKComponent::Config, &LookAtIKConfig::LocalUpAxis>(
                    "LocalUpAxis", PropertyType::Vec3),
                MakeProperty<LookAtIKComponent, &LookAtIKComponent::TargetEntityUUID>(
                    "TargetEntityUUID", PropertyType::EntityUUID, kDefaultPropertyFlags | PropertyFlags::EntityRef),
                MakeProperty<LookAtIKComponent, &LookAtIKComponent::TargetActive>("TargetActive", PropertyType::Bool)
            };
            AppendDVec3Properties<LookAtIKComponent, &LookAtIKComponent::TargetWorldPositionD>(
                desc.Properties, "TargetWorld", "Target World Position");
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComponent) {
                auto& copy = *static_cast<LookAtIKComponent*>(dstComponent);
                copy.RuntimeState.Reset();
                copy.Diagnostic.clear();
            };

            ReflectedCodecOverrides overrides;
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("LookAtIKComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<LookAtIKComponent>(ctx.Entity)) {
                    return false;
                }
                const auto& comp = ctx.Registry.get<LookAtIKComponent>(ctx.Entity);
                if (!ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &comp, out)) {
                    return false;
                }
                out.Properties["BoneCount"] = PropertyValue::FromUInt64(comp.Config.Bones.size());
                for (size_t i = 0; i < comp.Config.Bones.size(); ++i) {
                    const auto& b = comp.Config.Bones[i];
                    const std::string p = "Bones[" + std::to_string(i) + "].";
                    out.Properties[p + "BoneName"] = PropertyValue::FromString(b.BoneName);
                    out.Properties[p + "Weight"] = PropertyValue::FromFloat(b.Weight);
                    out.Properties[p + "MaxYawRadians"] = PropertyValue::FromFloat(b.MaxYawRadians);
                    out.Properties[p + "MaxPitchRadians"] = PropertyValue::FromFloat(b.MaxPitchRadians);
                }
                return true;
            };
            overrides.CustomReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("LookAtIKComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity)) {
                    return false;
                }
                auto& comp = EnsureComp<LookAtIKComponent>(ctx.Registry, ctx.Entity);
                if (!ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*d, ctx, &comp, tree)) {
                    return false;
                }
                comp.Config.Bones.clear();
                if (const auto* p = FindTreeProp(tree, "BoneCount")) {
                    const size_t cnt = static_cast<size_t>(std::min<uint64_t>(p->AsUInt64(0), 16ull));
                    comp.Config.Bones.resize(cnt);
                }
                for (const auto& [path, val] : tree.Properties) {
                    if (!path.starts_with("Bones[")) continue;
                    const size_t closeBracket = path.find("].", 6);
                    if (closeBracket == std::string::npos) continue;
                    size_t idx = 0;
                    try { idx = std::stoul(path.substr(6, closeBracket - 6)); } catch (...) { continue; }
                    if (idx >= 16) continue;
                    if (idx >= comp.Config.Bones.size()) comp.Config.Bones.resize(idx + 1);
                    auto& b = comp.Config.Bones[idx];
                    const std::string_view rem = std::string_view(path).substr(closeBracket + 2);
                    if (rem == "BoneName") b.BoneName = val.AsString();
                    else if (rem == "Weight") b.Weight = val.AsFloat(b.Weight);
                    else if (rem == "MaxYawRadians") b.MaxYawRadians = val.AsFloat(b.MaxYawRadians);
                    else if (rem == "MaxPitchRadians") b.MaxPitchRadians = val.AsFloat(b.MaxPitchRadians);
                }
                return true;
            };
            overrides.CustomWriteYamlFn = [](const ComponentWriteContext&,
                                             const ComponentPropertyTree& tree,
                                             std::ostream& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("LookAtIKComponent");
                if (!d) return false;
                const LookAtIKComponent defComp{};
                {
                    ScopedYamlDoublePrecision precGuard(out, 17);
                    if (!ReflectedCodecDetail::WriteYamlSectionFromDescriptor(*d, tree, &defComp, out)) {
                        return false;
                    }
                }
                const uint64_t cnt = FindTreeProp(tree, "BoneCount") ? FindTreeProp(tree, "BoneCount")->AsUInt64(0) : 0ull;
                out << "      BoneCount: " << cnt << "\n";
                for (uint64_t i = 0; i < cnt; ++i) {
                    const std::string p = "Bones[" + std::to_string(i) + "].";
                    const std::string yp = "Bone" + std::to_string(i) + "_";
                    const auto* bn = FindTreeProp(tree, p + "BoneName");
                    const auto* w = FindTreeProp(tree, p + "Weight");
                    const auto* yaw = FindTreeProp(tree, p + "MaxYawRadians");
                    const auto* pitch = FindTreeProp(tree, p + "MaxPitchRadians");
                    out << "      " << yp << "BoneName: "
                        << CodecYaml::EscapeQuotedString(bn ? bn->AsString() : std::string{}) << "\n";
                    out << "      " << yp << "Weight: " << (w ? w->AsFloat(1.0f) : 1.0f) << "\n";
                    out << "      " << yp << "MaxYawRadians: " << (yaw ? yaw->AsFloat(1.0f) : 1.0f) << "\n";
                    out << "      " << yp << "MaxPitchRadians: " << (pitch ? pitch->AsFloat(0.6f) : 0.6f) << "\n";
                }
                return true;
            };
            overrides.CustomReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("LookAtIKComponent");
                if (!d) return false;
                if (!ReflectedCodecDetail::ReadYamlLinesToDescriptor(*d, lines, out)) {
                    return false;
                }
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty() || trimmed[0] == '#') continue;
                    std::string key, val;
                    std::string_view raw;
                    if (!CodecYaml::TrySplitKeyValue(trimmed, key, val, &raw)) continue;
                    if (key == "BoneCount") {
                        uint64_t cnt = 0;
                        if (ParseUInt64Strict(val, cnt)) {
                            out.Properties["BoneCount"] = PropertyValue::FromUInt64(cnt);
                        }
                    } else if (key.starts_with("Bone")) {
                        const size_t sep = key.find('_');
                        if (sep == std::string::npos || sep <= 4) continue;
                        size_t idx = 0;
                        try { idx = std::stoul(key.substr(4, sep - 4)); } catch (...) { continue; }
                        if (idx >= 16) continue;
                        const std::string suffix = key.substr(sep + 1);
                        const std::string propPath = "Bones[" + std::to_string(idx) + "]." + suffix;
                        if (suffix == "BoneName") {
                            out.Properties[propPath] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(raw));
                        } else if (double parsed = 0.0; ParseDoubleStrict(val, parsed)) {
                            out.Properties[propPath] = PropertyValue::FromFloat(static_cast<float>(parsed));
                        }
                    }
                }
                return true;
            };
            RegisterReflectedCodec<LookAtIKComponent>(codecs, std::move(desc), std::move(overrides));
        }

        void EnsureHandIKArraySizes(HandIKComponent& comp, size_t count) {
            comp.Chains.resize(count);
            comp.TargetWorldPositionsD.resize(count, glm::dvec3(0.0));
            comp.TargetWorldRotations.resize(count, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            comp.TargetEntityUUIDs.resize(count, UUID{ 0 });
            comp.TargetActives.resize(count, uint8_t{ 0 });
            comp.HasPoleWorldPositions.resize(count, uint8_t{ 0 });
            comp.PoleWorldPositionsD.resize(count, glm::dvec3(0.0));
            comp.PoleEntityUUIDs.resize(count, UUID{ 0 });
        }

        void RegisterHandIKCodec(ComponentCodecRegistry& codecs) {
            TypeDescriptor desc;
            desc.TypeName = "HandIKComponent";
            desc.DisplayName = "Two-Bone Hand IK";
            desc.Category = "Animation";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.CustomInspectorId = "HandIKComponent";
            desc.Properties = {
                MakeProperty<HandIKComponent, &HandIKComponent::Enabled>("Enabled", PropertyType::Bool)
            };
            desc.DynamicEntityRefPathFn = [](std::string_view propPath) -> bool {
                return propPath.ends_with(".TargetEntityUUID") || propPath.ends_with(".PoleEntityUUID");
            };
            desc.PostCopyFn = [](const ComponentCopyContext& ctx, void* dstComponent) {
                auto& copy = *static_cast<HandIKComponent*>(dstComponent);
                for (UUID& id : copy.TargetEntityUUIDs) RemapCopyUUID(id, ctx);
                for (UUID& id : copy.PoleEntityUUIDs) RemapCopyUUID(id, ctx);
                copy.RuntimeState.Reset();
                copy.Diagnostic.clear();
            };

            ReflectedCodecOverrides overrides;
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("HandIKComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<HandIKComponent>(ctx.Entity)) {
                    return false;
                }
                const auto& comp = ctx.Registry.get<HandIKComponent>(ctx.Entity);
                if (!ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &comp, out)) {
                    return false;
                }
                const size_t n = comp.Chains.size();
                out.Properties["ChainCount"] = PropertyValue::FromUInt64(n);
                for (size_t i = 0; i < n; ++i) {
                    const auto& c = comp.Chains[i];
                    const std::string p = "Chains[" + std::to_string(i) + "].";
                    out.Properties[p + "Label"] = PropertyValue::FromString(c.Label);
                    out.Properties[p + "UpperArmBoneName"] = PropertyValue::FromString(c.UpperArmBoneName);
                    out.Properties[p + "ForearmBoneName"] = PropertyValue::FromString(c.ForearmBoneName);
                    out.Properties[p + "HandBoneName"] = PropertyValue::FromString(c.HandBoneName);
                    out.Properties[p + "PoleOffsetLocal"] = PropertyValue::FromVec3(c.PoleOffsetLocal);
                    out.Properties[p + "MaxReachRatio"] = PropertyValue::FromFloat(c.MaxReachRatio);
                    out.Properties[p + "PositionWeight"] = PropertyValue::FromFloat(c.PositionWeight);
                    out.Properties[p + "RotationWeight"] = PropertyValue::FromFloat(c.RotationWeight);
                    out.Properties[p + "SmoothSpeed"] = PropertyValue::FromFloat(c.SmoothSpeed);

                    const glm::dvec3 tPos = (i < comp.TargetWorldPositionsD.size()) ? comp.TargetWorldPositionsD[i] : glm::dvec3(0.0);
                    const glm::quat tRot = (i < comp.TargetWorldRotations.size()) ? comp.TargetWorldRotations[i] : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                    const UUID tUUID = (i < comp.TargetEntityUUIDs.size()) ? comp.TargetEntityUUIDs[i] : UUID{ 0 };
                    const bool tAct = (i < comp.TargetActives.size()) && (comp.TargetActives[i] != 0u);
                    const bool hPole = (i < comp.HasPoleWorldPositions.size()) && (comp.HasPoleWorldPositions[i] != 0u);
                    const glm::dvec3 pPos = (i < comp.PoleWorldPositionsD.size()) ? comp.PoleWorldPositionsD[i] : glm::dvec3(0.0);
                    const UUID pUUID = (i < comp.PoleEntityUUIDs.size()) ? comp.PoleEntityUUIDs[i] : UUID{ 0 };

                    WriteDVec3Tree(out, p + "TargetWorld", tPos);
                    out.Properties[p + "TargetWorldRot"] = PropertyValue::FromQuat(tRot);
                    out.Properties[p + "TargetEntityUUID"] = PropertyValue::FromUInt64(static_cast<u64>(tUUID));
                    out.Properties[p + "TargetActive"] = PropertyValue::FromBool(tAct);
                    out.Properties[p + "HasPole"] = PropertyValue::FromBool(hPole);
                    WriteDVec3Tree(out, p + "PoleWorld", pPos);
                    out.Properties[p + "PoleEntityUUID"] = PropertyValue::FromUInt64(static_cast<u64>(pUUID));
                }
                return true;
            };
            overrides.CustomReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("HandIKComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity)) {
                    return false;
                }
                auto& comp = EnsureComp<HandIKComponent>(ctx.Registry, ctx.Entity);
                if (!ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*d, ctx, &comp, tree)) {
                    return false;
                }
                comp.Chains.clear();
                comp.TargetWorldPositionsD.clear();
                comp.TargetWorldRotations.clear();
                comp.TargetEntityUUIDs.clear();
                comp.TargetActives.clear();
                comp.HasPoleWorldPositions.clear();
                comp.PoleWorldPositionsD.clear();
                comp.PoleEntityUUIDs.clear();
                if (const auto* p = FindTreeProp(tree, "ChainCount")) {
                    const size_t cnt = static_cast<size_t>(std::min<uint64_t>(p->AsUInt64(0), 16ull));
                    EnsureHandIKArraySizes(comp, cnt);
                }
                for (const auto& [path, val] : tree.Properties) {
                    if (!path.starts_with("Chains[")) continue;
                    const size_t closeBracket = path.find("].", 7);
                    if (closeBracket == std::string::npos) continue;
                    size_t idx = 0;
                    try { idx = std::stoul(path.substr(7, closeBracket - 7)); } catch (...) { continue; }
                    if (idx >= 16) continue;
                    if (idx >= comp.Chains.size()) EnsureHandIKArraySizes(comp, idx + 1);
                    auto& c = comp.Chains[idx];
                    const std::string_view rem = std::string_view(path).substr(closeBracket + 2);
                    if (rem == "Label") c.Label = val.AsString();
                    else if (rem == "UpperArmBoneName") c.UpperArmBoneName = val.AsString();
                    else if (rem == "ForearmBoneName") c.ForearmBoneName = val.AsString();
                    else if (rem == "HandBoneName") c.HandBoneName = val.AsString();
                    else if (rem == "PoleOffsetLocal") c.PoleOffsetLocal = val.AsVec3(c.PoleOffsetLocal);
                    else if (rem == "MaxReachRatio") c.MaxReachRatio = val.AsFloat(c.MaxReachRatio);
                    else if (rem == "PositionWeight") c.PositionWeight = val.AsFloat(c.PositionWeight);
                    else if (rem == "RotationWeight") c.RotationWeight = val.AsFloat(c.RotationWeight);
                    else if (rem == "SmoothSpeed") c.SmoothSpeed = val.AsFloat(c.SmoothSpeed);
                    else if (rem == "TargetWorldX") comp.TargetWorldPositionsD[idx].x = val.AsDouble(0.0);
                    else if (rem == "TargetWorldY") comp.TargetWorldPositionsD[idx].y = val.AsDouble(0.0);
                    else if (rem == "TargetWorldZ") comp.TargetWorldPositionsD[idx].z = val.AsDouble(0.0);
                    else if (rem == "TargetWorldRot") comp.TargetWorldRotations[idx] = val.AsQuat(comp.TargetWorldRotations[idx]);
                    else if (rem == "TargetEntityUUID") comp.TargetEntityUUIDs[idx] = UUID(val.AsUInt64(0));
                    else if (rem == "TargetActive") comp.TargetActives[idx] = val.AsBool(false) ? uint8_t{ 1 } : uint8_t{ 0 };
                    else if (rem == "HasPole") comp.HasPoleWorldPositions[idx] = val.AsBool(false) ? uint8_t{ 1 } : uint8_t{ 0 };
                    else if (rem == "PoleWorldX") comp.PoleWorldPositionsD[idx].x = val.AsDouble(0.0);
                    else if (rem == "PoleWorldY") comp.PoleWorldPositionsD[idx].y = val.AsDouble(0.0);
                    else if (rem == "PoleWorldZ") comp.PoleWorldPositionsD[idx].z = val.AsDouble(0.0);
                    else if (rem == "PoleEntityUUID") comp.PoleEntityUUIDs[idx] = UUID(val.AsUInt64(0));
                }
                return true;
            };
            overrides.CustomWriteYamlFn = [](const ComponentWriteContext&,
                                             const ComponentPropertyTree& tree,
                                             std::ostream& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("HandIKComponent");
                if (!d) return false;
                const HandIKComponent defComp{};
                ScopedYamlDoublePrecision precGuard(out, 17);
                if (!ReflectedCodecDetail::WriteYamlSectionFromDescriptor(*d, tree, &defComp, out)) {
                    return false;
                }
                const uint64_t cnt = FindTreeProp(tree, "ChainCount") ? FindTreeProp(tree, "ChainCount")->AsUInt64(0) : 0ull;
                out << "      ChainCount: " << cnt << "\n";
                for (uint64_t i = 0; i < cnt; ++i) {
                    const std::string p = "Chains[" + std::to_string(i) + "].";
                    const std::string yp = "Chain" + std::to_string(i) + "_";
                    auto strVal = [&](const char* k) -> std::string {
                        const auto* prop = FindTreeProp(tree, p + k);
                        return prop ? prop->AsString() : std::string{};
                    };
                    auto fltVal = [&](const char* k, float defV) -> float {
                        const auto* prop = FindTreeProp(tree, p + k);
                        return prop ? prop->AsFloat(defV) : defV;
                    };
                    auto dblVal = [&](const char* k) -> double {
                        const auto* prop = FindTreeProp(tree, p + k);
                        return prop ? prop->AsDouble(0.0) : 0.0;
                    };
                    out << "      " << yp << "Label: " << CodecYaml::EscapeQuotedString(strVal("Label")) << "\n";
                    out << "      " << yp << "UpperArmBoneName: " << CodecYaml::EscapeQuotedString(strVal("UpperArmBoneName")) << "\n";
                    out << "      " << yp << "ForearmBoneName: " << CodecYaml::EscapeQuotedString(strVal("ForearmBoneName")) << "\n";
                    out << "      " << yp << "HandBoneName: " << CodecYaml::EscapeQuotedString(strVal("HandBoneName")) << "\n";
                    const auto* poleOff = FindTreeProp(tree, p + "PoleOffsetLocal");
                    CodecYaml::WriteVec3(out, yp + "PoleOffsetLocal", poleOff ? poleOff->AsVec3(glm::vec3(0.0f, 0.0f, -1.0f)) : glm::vec3(0.0f, 0.0f, -1.0f));
                    out << "      " << yp << "MaxReachRatio: " << fltVal("MaxReachRatio", 0.999f) << "\n";
                    out << "      " << yp << "PositionWeight: " << fltVal("PositionWeight", 1.0f) << "\n";
                    out << "      " << yp << "RotationWeight: " << fltVal("RotationWeight", 0.0f) << "\n";
                    out << "      " << yp << "SmoothSpeed: " << fltVal("SmoothSpeed", 20.0f) << "\n";
                    out << "      " << yp << "TargetWorldX: " << dblVal("TargetWorldX") << "\n";
                    out << "      " << yp << "TargetWorldY: " << dblVal("TargetWorldY") << "\n";
                    out << "      " << yp << "TargetWorldZ: " << dblVal("TargetWorldZ") << "\n";
                    const auto* tRot = FindTreeProp(tree, p + "TargetWorldRot");
                    CodecYaml::WriteQuat(out, yp + "TargetWorldRot", tRot ? tRot->AsQuat(glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
                    const auto* tUUID = FindTreeProp(tree, p + "TargetEntityUUID");
                    out << "      " << yp << "TargetEntityUUID: " << (tUUID ? tUUID->AsUInt64(0) : 0ull) << "\n";
                    const auto* tAct = FindTreeProp(tree, p + "TargetActive");
                    out << "      " << yp << "TargetActive: " << ((tAct && tAct->AsBool(false)) ? "true" : "false") << "\n";
                    const auto* hPole = FindTreeProp(tree, p + "HasPole");
                    out << "      " << yp << "HasPole: " << ((hPole && hPole->AsBool(false)) ? "true" : "false") << "\n";
                    out << "      " << yp << "PoleWorldX: " << dblVal("PoleWorldX") << "\n";
                    out << "      " << yp << "PoleWorldY: " << dblVal("PoleWorldY") << "\n";
                    out << "      " << yp << "PoleWorldZ: " << dblVal("PoleWorldZ") << "\n";
                    const auto* pUUID = FindTreeProp(tree, p + "PoleEntityUUID");
                    out << "      " << yp << "PoleEntityUUID: " << (pUUID ? pUUID->AsUInt64(0) : 0ull) << "\n";
                }
                return true;
            };
            overrides.CustomReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("HandIKComponent");
                if (!d) return false;
                if (!ReflectedCodecDetail::ReadYamlLinesToDescriptor(*d, lines, out)) {
                    return false;
                }
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty() || trimmed[0] == '#') continue;
                    std::string key, val;
                    std::string_view raw;
                    if (!CodecYaml::TrySplitKeyValue(trimmed, key, val, &raw)) continue;
                    if (key == "ChainCount") {
                        uint64_t cnt = 0;
                        if (ParseUInt64Strict(val, cnt)) {
                            out.Properties["ChainCount"] = PropertyValue::FromUInt64(cnt);
                        }
                    } else if (key.starts_with("Chain")) {
                        const size_t sep = key.find('_');
                        if (sep == std::string::npos || sep <= 5) continue;
                        size_t idx = 0;
                        try { idx = std::stoul(key.substr(5, sep - 5)); } catch (...) { continue; }
                        if (idx >= 16) continue;
                        const std::string suffix = key.substr(sep + 1);
                        const std::string propPath = "Chains[" + std::to_string(idx) + "]." + suffix;
                        if (suffix == "Label" || suffix == "UpperArmBoneName" || suffix == "ForearmBoneName" || suffix == "HandBoneName") {
                            out.Properties[propPath] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(raw));
                        } else if (suffix == "PoleOffsetLocal") {
                            if (glm::vec3 v(0.0f); CodecYaml::ParseVec3(val, v)) {
                                out.Properties[propPath] = PropertyValue::FromVec3(v);
                            }
                        } else if (suffix == "TargetWorldRot") {
                            if (glm::quat q(1.0f, 0.0f, 0.0f, 0.0f); CodecYaml::ParseQuat(val, q)) {
                                out.Properties[propPath] = PropertyValue::FromQuat(q);
                            }
                        } else if (suffix == "TargetEntityUUID" || suffix == "PoleEntityUUID") {
                            if (uint64_t u = 0; ParseUInt64Strict(val, u)) {
                                out.Properties[propPath] = PropertyValue::FromUInt64(u);
                            }
                        } else if (suffix == "TargetActive" || suffix == "HasPole") {
                            if (bool b = false; CodecYaml::ParseBool(val, b)) {
                                out.Properties[propPath] = PropertyValue::FromBool(b);
                            }
                        } else if (suffix.starts_with("TargetWorld") || suffix.starts_with("PoleWorld")) {
                            if (double dv = 0.0; ParseDoubleStrict(val, dv)) {
                                out.Properties[propPath] = PropertyValue::FromDouble(dv);
                            }
                        } else if (double fv = 0.0; ParseDoubleStrict(val, fv)) {
                            out.Properties[propPath] = PropertyValue::FromFloat(static_cast<float>(fv));
                        }
                    }
                }
                return true;
            };
            RegisterReflectedCodec<HandIKComponent>(codecs, std::move(desc), std::move(overrides));
        }

        void EnsureChainIKArraySizes(ChainIKComponent& comp, size_t count) {
            comp.Chains.resize(count);
            comp.TargetWorldPositionsD.resize(count, glm::dvec3(0.0));
            comp.TargetEntityUUIDs.resize(count, UUID{ 0 });
            comp.TargetActives.resize(count, uint8_t{ 0 });
            comp.HasPoleWorldPositions.resize(count, uint8_t{ 0 });
            comp.PoleWorldPositionsD.resize(count, glm::dvec3(0.0));
            comp.PoleEntityUUIDs.resize(count, UUID{ 0 });
        }

        void RegisterChainIKCodec(ComponentCodecRegistry& codecs) {
            TypeDescriptor desc;
            desc.TypeName = "ChainIKComponent";
            desc.DisplayName = "Multi-Bone Chain IK";
            desc.Category = "Animation";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.CustomInspectorId = "ChainIKComponent";
            desc.Properties = {
                MakeProperty<ChainIKComponent, &ChainIKComponent::Enabled>("Enabled", PropertyType::Bool)
            };
            desc.DynamicEntityRefPathFn = [](std::string_view propPath) -> bool {
                return propPath.ends_with(".TargetEntityUUID") || propPath.ends_with(".PoleEntityUUID");
            };
            desc.PostCopyFn = [](const ComponentCopyContext& ctx, void* dstComponent) {
                auto& copy = *static_cast<ChainIKComponent*>(dstComponent);
                for (UUID& id : copy.TargetEntityUUIDs) RemapCopyUUID(id, ctx);
                for (UUID& id : copy.PoleEntityUUIDs) RemapCopyUUID(id, ctx);
                copy.RuntimeState.Reset();
                copy.Diagnostic.clear();
            };

            ReflectedCodecOverrides overrides;
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("ChainIKComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<ChainIKComponent>(ctx.Entity)) {
                    return false;
                }
                const auto& comp = ctx.Registry.get<ChainIKComponent>(ctx.Entity);
                if (!ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &comp, out)) {
                    return false;
                }
                const size_t n = comp.Chains.size();
                out.Properties["ChainCount"] = PropertyValue::FromUInt64(n);
                for (size_t i = 0; i < n; ++i) {
                    const auto& c = comp.Chains[i];
                    const std::string p = "Chains[" + std::to_string(i) + "].";
                    out.Properties[p + "Label"] = PropertyValue::FromString(c.Label);
                    out.Properties[p + "RootBoneName"] = PropertyValue::FromString(c.RootBoneName);
                    out.Properties[p + "TipBoneName"] = PropertyValue::FromString(c.TipBoneName);
                    out.Properties[p + "ChainLength"] = PropertyValue::FromUInt64(c.ChainLength);
                    out.Properties[p + "Algorithm"] = PropertyValue::FromUInt64(static_cast<uint64_t>(c.Algorithm));
                    out.Properties[p + "MaxIterations"] = PropertyValue::FromUInt64(c.MaxIterations);
                    out.Properties[p + "Tolerance"] = PropertyValue::FromFloat(c.Tolerance);
                    out.Properties[p + "Weight"] = PropertyValue::FromFloat(c.Weight);
                    out.Properties[p + "SmoothSpeed"] = PropertyValue::FromFloat(c.SmoothSpeed);
                    out.Properties[p + "MaxBoneBendRadians"] = PropertyValue::FromFloat(c.MaxBoneBendRadians);

                    const glm::dvec3 tPos = (i < comp.TargetWorldPositionsD.size()) ? comp.TargetWorldPositionsD[i] : glm::dvec3(0.0);
                    const UUID tUUID = (i < comp.TargetEntityUUIDs.size()) ? comp.TargetEntityUUIDs[i] : UUID{ 0 };
                    const bool tAct = (i < comp.TargetActives.size()) && (comp.TargetActives[i] != 0u);
                    const bool hPole = (i < comp.HasPoleWorldPositions.size()) && (comp.HasPoleWorldPositions[i] != 0u);
                    const glm::dvec3 pPos = (i < comp.PoleWorldPositionsD.size()) ? comp.PoleWorldPositionsD[i] : glm::dvec3(0.0);
                    const UUID pUUID = (i < comp.PoleEntityUUIDs.size()) ? comp.PoleEntityUUIDs[i] : UUID{ 0 };

                    WriteDVec3Tree(out, p + "TargetWorld", tPos);
                    out.Properties[p + "TargetEntityUUID"] = PropertyValue::FromUInt64(static_cast<u64>(tUUID));
                    out.Properties[p + "TargetActive"] = PropertyValue::FromBool(tAct);
                    out.Properties[p + "HasPole"] = PropertyValue::FromBool(hPole);
                    WriteDVec3Tree(out, p + "PoleWorld", pPos);
                    out.Properties[p + "PoleEntityUUID"] = PropertyValue::FromUInt64(static_cast<u64>(pUUID));
                }
                return true;
            };
            overrides.CustomReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("ChainIKComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity)) {
                    return false;
                }
                auto& comp = EnsureComp<ChainIKComponent>(ctx.Registry, ctx.Entity);
                if (!ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*d, ctx, &comp, tree)) {
                    return false;
                }
                comp.Chains.clear();
                comp.TargetWorldPositionsD.clear();
                comp.TargetEntityUUIDs.clear();
                comp.TargetActives.clear();
                comp.HasPoleWorldPositions.clear();
                comp.PoleWorldPositionsD.clear();
                comp.PoleEntityUUIDs.clear();
                if (const auto* p = FindTreeProp(tree, "ChainCount")) {
                    const size_t cnt = static_cast<size_t>(std::min<uint64_t>(p->AsUInt64(0), 16ull));
                    EnsureChainIKArraySizes(comp, cnt);
                }
                for (const auto& [path, val] : tree.Properties) {
                    if (!path.starts_with("Chains[")) continue;
                    const size_t closeBracket = path.find("].", 7);
                    if (closeBracket == std::string::npos) continue;
                    size_t idx = 0;
                    try { idx = std::stoul(path.substr(7, closeBracket - 7)); } catch (...) { continue; }
                    if (idx >= 16) continue;
                    if (idx >= comp.Chains.size()) EnsureChainIKArraySizes(comp, idx + 1);
                    auto& c = comp.Chains[idx];
                    const std::string_view rem = std::string_view(path).substr(closeBracket + 2);
                    if (rem == "Label") c.Label = val.AsString();
                    else if (rem == "RootBoneName") c.RootBoneName = val.AsString();
                    else if (rem == "TipBoneName") c.TipBoneName = val.AsString();
                    else if (rem == "ChainLength") c.ChainLength = static_cast<uint32_t>(val.AsUInt64(c.ChainLength));
                    else if (rem == "Algorithm") c.Algorithm = val.AsUInt64(0) == 1ull ? ChainIKAlgorithm::CCD : ChainIKAlgorithm::FABRIK;
                    else if (rem == "MaxIterations") c.MaxIterations = static_cast<uint32_t>(val.AsUInt64(c.MaxIterations));
                    else if (rem == "Tolerance") c.Tolerance = val.AsFloat(c.Tolerance);
                    else if (rem == "Weight") c.Weight = val.AsFloat(c.Weight);
                    else if (rem == "SmoothSpeed") c.SmoothSpeed = val.AsFloat(c.SmoothSpeed);
                    else if (rem == "MaxBoneBendRadians") c.MaxBoneBendRadians = val.AsFloat(c.MaxBoneBendRadians);
                    else if (rem == "TargetWorldX") comp.TargetWorldPositionsD[idx].x = val.AsDouble(0.0);
                    else if (rem == "TargetWorldY") comp.TargetWorldPositionsD[idx].y = val.AsDouble(0.0);
                    else if (rem == "TargetWorldZ") comp.TargetWorldPositionsD[idx].z = val.AsDouble(0.0);
                    else if (rem == "TargetEntityUUID") comp.TargetEntityUUIDs[idx] = UUID(val.AsUInt64(0));
                    else if (rem == "TargetActive") comp.TargetActives[idx] = val.AsBool(false) ? uint8_t{ 1 } : uint8_t{ 0 };
                    else if (rem == "HasPole") comp.HasPoleWorldPositions[idx] = val.AsBool(false) ? uint8_t{ 1 } : uint8_t{ 0 };
                    else if (rem == "PoleWorldX") comp.PoleWorldPositionsD[idx].x = val.AsDouble(0.0);
                    else if (rem == "PoleWorldY") comp.PoleWorldPositionsD[idx].y = val.AsDouble(0.0);
                    else if (rem == "PoleWorldZ") comp.PoleWorldPositionsD[idx].z = val.AsDouble(0.0);
                    else if (rem == "PoleEntityUUID") comp.PoleEntityUUIDs[idx] = UUID(val.AsUInt64(0));
                }
                return true;
            };
            overrides.CustomWriteYamlFn = [](const ComponentWriteContext&,
                                             const ComponentPropertyTree& tree,
                                             std::ostream& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("ChainIKComponent");
                if (!d) return false;
                const ChainIKComponent defComp{};
                ScopedYamlDoublePrecision precGuard(out, 17);
                if (!ReflectedCodecDetail::WriteYamlSectionFromDescriptor(*d, tree, &defComp, out)) {
                    return false;
                }
                const uint64_t cnt = FindTreeProp(tree, "ChainCount") ? FindTreeProp(tree, "ChainCount")->AsUInt64(0) : 0ull;
                out << "      ChainCount: " << cnt << "\n";
                for (uint64_t i = 0; i < cnt; ++i) {
                    const std::string p = "Chains[" + std::to_string(i) + "].";
                    const std::string yp = "Chain" + std::to_string(i) + "_";
                    auto strVal = [&](const char* k) -> std::string {
                        const auto* prop = FindTreeProp(tree, p + k);
                        return prop ? prop->AsString() : std::string{};
                    };
                    auto fltVal = [&](const char* k, float defV) -> float {
                        const auto* prop = FindTreeProp(tree, p + k);
                        return prop ? prop->AsFloat(defV) : defV;
                    };
                    auto uVal = [&](const char* k, uint64_t defV) -> uint64_t {
                        const auto* prop = FindTreeProp(tree, p + k);
                        return prop ? prop->AsUInt64(defV) : defV;
                    };
                    auto dblVal = [&](const char* k) -> double {
                        const auto* prop = FindTreeProp(tree, p + k);
                        return prop ? prop->AsDouble(0.0) : 0.0;
                    };
                    out << "      " << yp << "Label: " << CodecYaml::EscapeQuotedString(strVal("Label")) << "\n";
                    out << "      " << yp << "RootBoneName: " << CodecYaml::EscapeQuotedString(strVal("RootBoneName")) << "\n";
                    out << "      " << yp << "TipBoneName: " << CodecYaml::EscapeQuotedString(strVal("TipBoneName")) << "\n";
                    out << "      " << yp << "ChainLength: " << uVal("ChainLength", 3u) << "\n";
                    out << "      " << yp << "Algorithm: " << uVal("Algorithm", 0u) << "\n";
                    out << "      " << yp << "MaxIterations: " << uVal("MaxIterations", 12u) << "\n";
                    out << "      " << yp << "Tolerance: " << fltVal("Tolerance", 1e-3f) << "\n";
                    out << "      " << yp << "Weight: " << fltVal("Weight", 1.0f) << "\n";
                    out << "      " << yp << "SmoothSpeed: " << fltVal("SmoothSpeed", 20.0f) << "\n";
                    out << "      " << yp << "MaxBoneBendRadians: " << fltVal("MaxBoneBendRadians", 3.14159265f) << "\n";
                    out << "      " << yp << "TargetWorldX: " << dblVal("TargetWorldX") << "\n";
                    out << "      " << yp << "TargetWorldY: " << dblVal("TargetWorldY") << "\n";
                    out << "      " << yp << "TargetWorldZ: " << dblVal("TargetWorldZ") << "\n";
                    out << "      " << yp << "TargetEntityUUID: " << uVal("TargetEntityUUID", 0u) << "\n";
                    const auto* tAct = FindTreeProp(tree, p + "TargetActive");
                    out << "      " << yp << "TargetActive: " << ((tAct && tAct->AsBool(false)) ? "true" : "false") << "\n";
                    const auto* hPole = FindTreeProp(tree, p + "HasPole");
                    out << "      " << yp << "HasPole: " << ((hPole && hPole->AsBool(false)) ? "true" : "false") << "\n";
                    out << "      " << yp << "PoleWorldX: " << dblVal("PoleWorldX") << "\n";
                    out << "      " << yp << "PoleWorldY: " << dblVal("PoleWorldY") << "\n";
                    out << "      " << yp << "PoleWorldZ: " << dblVal("PoleWorldZ") << "\n";
                    out << "      " << yp << "PoleEntityUUID: " << uVal("PoleEntityUUID", 0u) << "\n";
                }
                return true;
            };
            overrides.CustomReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("ChainIKComponent");
                if (!d) return false;
                if (!ReflectedCodecDetail::ReadYamlLinesToDescriptor(*d, lines, out)) {
                    return false;
                }
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty() || trimmed[0] == '#') continue;
                    std::string key, val;
                    std::string_view raw;
                    if (!CodecYaml::TrySplitKeyValue(trimmed, key, val, &raw)) continue;
                    if (key == "ChainCount") {
                        if (uint64_t cnt = 0; ParseUInt64Strict(val, cnt)) {
                            out.Properties["ChainCount"] = PropertyValue::FromUInt64(cnt);
                        }
                    } else if (key.starts_with("Chain")) {
                        const size_t sep = key.find('_');
                        if (sep == std::string::npos || sep <= 5) continue;
                        size_t idx = 0;
                        try { idx = std::stoul(key.substr(5, sep - 5)); } catch (...) { continue; }
                        if (idx >= 16) continue;
                        const std::string suffix = key.substr(sep + 1);
                        const std::string propPath = "Chains[" + std::to_string(idx) + "]." + suffix;
                        if (suffix == "Label" || suffix == "RootBoneName" || suffix == "TipBoneName") {
                            out.Properties[propPath] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(raw));
                        } else if (suffix == "ChainLength" || suffix == "Algorithm" || suffix == "MaxIterations" ||
                                   suffix == "TargetEntityUUID" || suffix == "PoleEntityUUID") {
                            if (uint64_t u = 0; ParseUInt64Strict(val, u)) {
                                out.Properties[propPath] = PropertyValue::FromUInt64(u);
                            }
                        } else if (suffix == "TargetActive" || suffix == "HasPole") {
                            if (bool b = false; CodecYaml::ParseBool(val, b)) {
                                out.Properties[propPath] = PropertyValue::FromBool(b);
                            }
                        } else if (suffix.starts_with("TargetWorld") || suffix.starts_with("PoleWorld")) {
                            if (double dv = 0.0; ParseDoubleStrict(val, dv)) {
                                out.Properties[propPath] = PropertyValue::FromDouble(dv);
                            }
                        } else if (double fv = 0.0; ParseDoubleStrict(val, fv)) {
                            out.Properties[propPath] = PropertyValue::FromFloat(static_cast<float>(fv));
                        }
                    }
                }
                return true;
            };
            RegisterReflectedCodec<ChainIKComponent>(codecs, std::move(desc), std::move(overrides));
        }

        void RegisterSpringBoneCodec(ComponentCodecRegistry& codecs) {
            TypeDescriptor desc;
            desc.TypeName = "SpringBoneComponent";
            desc.DisplayName = "Spring / Jiggle Bones";
            desc.Category = "Animation";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.CustomInspectorId = "SpringBoneComponent";
            desc.Properties = {
                MakeProperty<SpringBoneComponent, &SpringBoneComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeSubProperty<SpringBoneComponent, &SpringBoneComponent::Config, &SpringBoneConfig::Enabled>(
                    "ConfigEnabled", PropertyType::Bool),
                MakeSubProperty<SpringBoneComponent, &SpringBoneComponent::Config, &SpringBoneConfig::Gravity>(
                    "Gravity", PropertyType::Vec3),
                MakeSubProperty<SpringBoneComponent, &SpringBoneComponent::Config, &SpringBoneConfig::MaxSubstepDt>(
                    "MaxSubstepDt", PropertyType::Float),
                MakeSubProperty<SpringBoneComponent, &SpringBoneComponent::Config, &SpringBoneConfig::MaxTipSpeed>(
                    "MaxTipSpeed", PropertyType::Float),
                MakeSubProperty<SpringBoneComponent, &SpringBoneComponent::Config, &SpringBoneConfig::TeleportResetDistance>(
                    "TeleportResetDistance", PropertyType::Float),
                MakeSubProperty<SpringBoneComponent, &SpringBoneComponent::Config, &SpringBoneConfig::WindLayerMask>(
                    "WindLayerMask", PropertyType::Bitmask)
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComponent) {
                auto& copy = *static_cast<SpringBoneComponent*>(dstComponent);
                copy.RuntimeState.Reset();
                copy.Diagnostic.clear();
            };

            ReflectedCodecOverrides overrides;
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("SpringBoneComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<SpringBoneComponent>(ctx.Entity)) return false;
                const auto& comp = ctx.Registry.get<SpringBoneComponent>(ctx.Entity);
                if (!ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &comp, out)) return false;
                out.Properties["JointCount"] = PropertyValue::FromUInt64(comp.Config.Joints.size());
                for (size_t i = 0; i < comp.Config.Joints.size(); ++i) {
                    const auto& j = comp.Config.Joints[i];
                    const std::string p = "Joints[" + std::to_string(i) + "].";
                    out.Properties[p + "BoneName"] = PropertyValue::FromString(j.BoneName);
                    out.Properties[p + "ChildTipBoneName"] = PropertyValue::FromString(j.ChildTipBoneName);
                    out.Properties[p + "LocalAimAxis"] = PropertyValue::FromVec3(j.LocalAimAxis);
                    out.Properties[p + "TipBoneLength"] = PropertyValue::FromFloat(j.TipBoneLength);
                    out.Properties[p + "Stiffness"] = PropertyValue::FromFloat(j.Stiffness);
                    out.Properties[p + "Damping"] = PropertyValue::FromFloat(j.Damping);
                    out.Properties[p + "GravityFactor"] = PropertyValue::FromFloat(j.GravityFactor);
                    out.Properties[p + "WindDrag"] = PropertyValue::FromFloat(j.WindDrag);
                    out.Properties[p + "MaxConeAngleRadians"] = PropertyValue::FromFloat(j.MaxConeAngleRadians);
                    out.Properties[p + "ColliderRadius"] = PropertyValue::FromFloat(j.ColliderRadius);
                    out.Properties[p + "Weight"] = PropertyValue::FromFloat(j.Weight);
                }
                out.Properties["ColliderCount"] = PropertyValue::FromUInt64(comp.Config.Colliders.size());
                for (size_t i = 0; i < comp.Config.Colliders.size(); ++i) {
                    const auto& c = comp.Config.Colliders[i];
                    const std::string p = "Colliders[" + std::to_string(i) + "].";
                    out.Properties[p + "BoneName"] = PropertyValue::FromString(c.BoneName);
                    out.Properties[p + "OffsetA"] = PropertyValue::FromVec3(c.OffsetA);
                    out.Properties[p + "OffsetB"] = PropertyValue::FromVec3(c.OffsetB);
                    out.Properties[p + "Radius"] = PropertyValue::FromFloat(c.Radius);
                }
                return true;
            };
            overrides.CustomReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("SpringBoneComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity)) return false;
                auto& comp = EnsureComp<SpringBoneComponent>(ctx.Registry, ctx.Entity);
                if (!ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*d, ctx, &comp, tree)) return false;
                comp.Config.Joints.clear();
                comp.Config.Colliders.clear();
                if (const auto* p = FindTreeProp(tree, "JointCount")) {
                    comp.Config.Joints.resize(static_cast<size_t>(std::min<uint64_t>(p->AsUInt64(0), 64ull)));
                }
                if (const auto* p = FindTreeProp(tree, "ColliderCount")) {
                    comp.Config.Colliders.resize(static_cast<size_t>(std::min<uint64_t>(p->AsUInt64(0), 32ull)));
                }
                for (const auto& [path, val] : tree.Properties) {
                    if (path.starts_with("Joints[")) {
                        const size_t cb = path.find("].", 7);
                        if (cb == std::string::npos) continue;
                        size_t idx = 0;
                        try { idx = std::stoul(path.substr(7, cb - 7)); } catch (...) { continue; }
                        if (idx >= 64) continue;
                        if (idx >= comp.Config.Joints.size()) comp.Config.Joints.resize(idx + 1);
                        auto& j = comp.Config.Joints[idx];
                        const std::string_view rem = std::string_view(path).substr(cb + 2);
                        if (rem == "BoneName") j.BoneName = val.AsString();
                        else if (rem == "ChildTipBoneName") j.ChildTipBoneName = val.AsString();
                        else if (rem == "LocalAimAxis") j.LocalAimAxis = val.AsVec3(j.LocalAimAxis);
                        else if (rem == "TipBoneLength") j.TipBoneLength = val.AsFloat(j.TipBoneLength);
                        else if (rem == "Stiffness") j.Stiffness = val.AsFloat(j.Stiffness);
                        else if (rem == "Damping") j.Damping = val.AsFloat(j.Damping);
                        else if (rem == "GravityFactor") j.GravityFactor = val.AsFloat(j.GravityFactor);
                        else if (rem == "WindDrag") j.WindDrag = val.AsFloat(j.WindDrag);
                        else if (rem == "MaxConeAngleRadians") j.MaxConeAngleRadians = val.AsFloat(j.MaxConeAngleRadians);
                        else if (rem == "ColliderRadius") j.ColliderRadius = val.AsFloat(j.ColliderRadius);
                        else if (rem == "Weight") j.Weight = val.AsFloat(j.Weight);
                    } else if (path.starts_with("Colliders[")) {
                        const size_t cb = path.find("].", 10);
                        if (cb == std::string::npos) continue;
                        size_t idx = 0;
                        try { idx = std::stoul(path.substr(10, cb - 10)); } catch (...) { continue; }
                        if (idx >= 32) continue;
                        if (idx >= comp.Config.Colliders.size()) comp.Config.Colliders.resize(idx + 1);
                        auto& c = comp.Config.Colliders[idx];
                        const std::string_view rem = std::string_view(path).substr(cb + 2);
                        if (rem == "BoneName") c.BoneName = val.AsString();
                        else if (rem == "OffsetA") c.OffsetA = val.AsVec3(c.OffsetA);
                        else if (rem == "OffsetB") c.OffsetB = val.AsVec3(c.OffsetB);
                        else if (rem == "Radius") c.Radius = val.AsFloat(c.Radius);
                    }
                }
                return true;
            };
            overrides.CustomWriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("SpringBoneComponent");
                if (!d) return false;
                const SpringBoneComponent defComp{};
                if (!ReflectedCodecDetail::WriteYamlSectionFromDescriptor(*d, tree, &defComp, out)) return false;
                const uint64_t jCnt = FindTreeProp(tree, "JointCount") ? FindTreeProp(tree, "JointCount")->AsUInt64(0) : 0ull;
                out << "      JointCount: " << jCnt << "\n";
                for (uint64_t i = 0; i < jCnt; ++i) {
                    const std::string p = "Joints[" + std::to_string(i) + "].", yp = "Joint" + std::to_string(i) + "_";
                    auto sV = [&](const char* k) { const auto* q = FindTreeProp(tree, p + k); return q ? q->AsString() : std::string{}; };
                    auto fV = [&](const char* k, float defV) { const auto* q = FindTreeProp(tree, p + k); return q ? q->AsFloat(defV) : defV; };
                    out << "      " << yp << "BoneName: " << CodecYaml::EscapeQuotedString(sV("BoneName")) << "\n";
                    out << "      " << yp << "ChildTipBoneName: " << CodecYaml::EscapeQuotedString(sV("ChildTipBoneName")) << "\n";
                    const auto* aim = FindTreeProp(tree, p + "LocalAimAxis");
                    CodecYaml::WriteVec3(out, yp + "LocalAimAxis", aim ? aim->AsVec3(glm::vec3(0.0f, 1.0f, 0.0f)) : glm::vec3(0.0f, 1.0f, 0.0f));
                    out << "      " << yp << "TipBoneLength: " << fV("TipBoneLength", 0.15f) << "\n";
                    out << "      " << yp << "Stiffness: " << fV("Stiffness", 40.0f) << "\n";
                    out << "      " << yp << "Damping: " << fV("Damping", 8.0f) << "\n";
                    out << "      " << yp << "GravityFactor: " << fV("GravityFactor", 1.0f) << "\n";
                    out << "      " << yp << "WindDrag: " << fV("WindDrag", 1.0f) << "\n";
                    out << "      " << yp << "MaxConeAngleRadians: " << fV("MaxConeAngleRadians", 1.047198f) << "\n";
                    out << "      " << yp << "ColliderRadius: " << fV("ColliderRadius", 0.03f) << "\n";
                    out << "      " << yp << "Weight: " << fV("Weight", 1.0f) << "\n";
                }
                const uint64_t cCnt = FindTreeProp(tree, "ColliderCount") ? FindTreeProp(tree, "ColliderCount")->AsUInt64(0) : 0ull;
                out << "      ColliderCount: " << cCnt << "\n";
                for (uint64_t i = 0; i < cCnt; ++i) {
                    const std::string p = "Colliders[" + std::to_string(i) + "].", yp = "Collider" + std::to_string(i) + "_";
                    const auto* bn = FindTreeProp(tree, p + "BoneName");
                    const auto* oa = FindTreeProp(tree, p + "OffsetA");
                    const auto* ob = FindTreeProp(tree, p + "OffsetB");
                    const auto* r = FindTreeProp(tree, p + "Radius");
                    out << "      " << yp << "BoneName: " << CodecYaml::EscapeQuotedString(bn ? bn->AsString() : std::string{}) << "\n";
                    CodecYaml::WriteVec3(out, yp + "OffsetA", oa ? oa->AsVec3(glm::vec3(0.0f)) : glm::vec3(0.0f));
                    CodecYaml::WriteVec3(out, yp + "OffsetB", ob ? ob->AsVec3(glm::vec3(0.0f, 0.2f, 0.0f)) : glm::vec3(0.0f, 0.2f, 0.0f));
                    out << "      " << yp << "Radius: " << (r ? r->AsFloat(0.08f) : 0.08f) << "\n";
                }
                return true;
            };
            overrides.CustomReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("SpringBoneComponent");
                if (!d || !ReflectedCodecDetail::ReadYamlLinesToDescriptor(*d, lines, out)) return false;
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty() || trimmed[0] == '#') continue;
                    std::string key, val;
                    std::string_view raw;
                    if (!CodecYaml::TrySplitKeyValue(trimmed, key, val, &raw)) continue;
                    if (key == "JointCount" || key == "ColliderCount") {
                        if (uint64_t cnt = 0; ParseUInt64Strict(val, cnt)) out.Properties[key] = PropertyValue::FromUInt64(cnt);
                    } else if (key.starts_with("Joint") || key.starts_with("Collider")) {
                        const bool isJoint = key.starts_with("Joint");
                        const size_t prefixLen = isJoint ? 5u : 8u;
                        const size_t sep = key.find('_');
                        if (sep == std::string::npos || sep <= prefixLen) continue;
                        size_t idx = 0;
                        try { idx = std::stoul(key.substr(prefixLen, sep - prefixLen)); } catch (...) { continue; }
                        if (idx >= (isJoint ? 64u : 32u)) continue;
                        const std::string suffix = key.substr(sep + 1);
                        const std::string propPath = (isJoint ? "Joints[" : "Colliders[") + std::to_string(idx) + "]." + suffix;
                        if (suffix == "BoneName" || suffix == "ChildTipBoneName") {
                            out.Properties[propPath] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(raw));
                        } else if (suffix == "LocalAimAxis" || suffix == "OffsetA" || suffix == "OffsetB") {
                            if (glm::vec3 v(0.0f); CodecYaml::ParseVec3(val, v)) out.Properties[propPath] = PropertyValue::FromVec3(v);
                        } else if (double fv = 0.0; ParseDoubleStrict(val, fv)) {
                            out.Properties[propPath] = PropertyValue::FromFloat(static_cast<float>(fv));
                        }
                    }
                }
                return true;
            };
            RegisterReflectedCodec<SpringBoneComponent>(codecs, std::move(desc), std::move(overrides));
        }

    } // namespace

    void RegisterAnimationWave1ComponentCodecs(ComponentCodecRegistry& codecs) {
        RegisterLookAtIKCodec(codecs);
        RegisterHandIKCodec(codecs);
        RegisterChainIKCodec(codecs);
        RegisterSpringBoneCodec(codecs);
        RegisterLocomotionWarpingCodec(codecs);
    }

} // namespace Kite::SceneAnimationDetail
