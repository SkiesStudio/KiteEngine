#include "SceneCodecUserContext.hpp"
#include "ActorStatePersistence.hpp"
#include "CameraPersistence.hpp"
#include "LightingComponentPersistence.hpp"
#include "LocalShadowPersistence.hpp"
#include "ScriptStackPersistence.hpp"

#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationSceneBinding.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/MaterialComponentCodec.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/JointComponents.hpp>
#include <Kite/RagdollComponent.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/ShaderPropertyPersistence.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXSceneBinding.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <sstream>

namespace Kite {

    namespace {

        template<typename T>
        T& EnsureComp(entt::registry& registry, entt::entity entity) {
            if (registry.all_of<T>(entity)) return registry.get<T>(entity);
            return registry.emplace<T>(entity);
        }

        template<typename T>
        PropertyCodecCallbacks MakeBaseCallbacks(std::string name, std::vector<std::string_view> aliases = {}) {
            PropertyCodecCallbacks cb;
            cb.Name = std::move(name);
            cb.LegacyAliases = std::move(aliases);
            cb.HasFn = [](const entt::registry& registry, entt::entity entity) {
                return registry.all_of<T>(entity);
            };
            cb.CopyFn = [](const ComponentCopyContext& ctx) {
                ctx.DstRegistry.emplace_or_replace<T>(ctx.DstEntity, ctx.SrcRegistry.get<T>(ctx.SrcEntity));
            };
            cb.RemoveFn = [](entt::registry& registry, entt::entity entity) {
                registry.remove<T>(entity);
            };
            return cb;
        }

        void RemapEntityUUID(UUID& id, const ComponentCopyContext& ctx) {
            if (static_cast<u64>(id) == 0) return;
            const auto it = ctx.UUIDMap.find(id);
            if (it != ctx.UUIDMap.end() &&
                ctx.DstRegistry.valid(it->second) &&
                ctx.DstRegistry.all_of<IDComponent>(it->second)) {
                id = ctx.DstRegistry.get<IDComponent>(it->second).ID;
            }
        }

        void RemapOptionalUUID(UUID& id, const std::unordered_map<UUID, entt::entity>* uuidMap, const entt::registry& reg) {
            if (!uuidMap || static_cast<u64>(id) == 0) return;
            const auto it = uuidMap->find(id);
            if (it != uuidMap->end() && reg.valid(it->second) && reg.all_of<IDComponent>(it->second)) {
                id = reg.get<IDComponent>(it->second).ID;
            }
        }

        const SceneCodecUserContext* GetReadUserCtx(const ComponentReadContext& ctx) {
            return static_cast<const SceneCodecUserContext*>(ctx.UserContext);
        }

        SceneCodecUserContext* GetMutableUserCtx(const ComponentReadContext& ctx) {
            return static_cast<SceneCodecUserContext*>(ctx.UserContext);
        }

        const SceneCodecUserContext* GetWriteUserCtx(const ComponentWriteContext& ctx) {
            return static_cast<const SceneCodecUserContext*>(ctx.UserContext);
        }

        const PropertyValue* FindProp(const ComponentPropertyTree& tree, std::string_view key) {
            const auto it = tree.Properties.find(std::string(key));
            return it == tree.Properties.end() ? nullptr : &it->second;
        }

        void WriteLocalShadowProps(ComponentPropertyTree& out, const LocalShadowSettings& s) {
            out.Properties["Shadows.CastShadows"] = PropertyValue::FromBool(s.CastShadows);
            out.Properties["Shadows.Bias"] = PropertyValue::FromFloat(s.Bias);
            out.Properties["Shadows.SlopeBias"] = PropertyValue::FromFloat(s.SlopeBias);
            out.Properties["Shadows.NormalBias"] = PropertyValue::FromFloat(s.NormalBias);
            out.Properties["Shadows.FilterRadius"] = PropertyValue::FromFloat(s.FilterRadius);
            out.Properties["Shadows.NearPlane"] = PropertyValue::FromFloat(s.NearPlane);
        }

        void ReadLocalShadowProps(const ComponentPropertyTree& tree, LocalShadowSettings& s) {
            if (const auto* p = FindProp(tree, "Shadows.CastShadows")) s.CastShadows = p->AsBool(s.CastShadows);
            if (const auto* p = FindProp(tree, "Shadows.Bias")) s.Bias = p->AsFloat(s.Bias);
            if (const auto* p = FindProp(tree, "Shadows.SlopeBias")) s.SlopeBias = p->AsFloat(s.SlopeBias);
            if (const auto* p = FindProp(tree, "Shadows.NormalBias")) s.NormalBias = p->AsFloat(s.NormalBias);
            if (const auto* p = FindProp(tree, "Shadows.FilterRadius")) s.FilterRadius = p->AsFloat(s.FilterRadius);
            if (const auto* p = FindProp(tree, "Shadows.NearPlane")) s.NearPlane = p->AsFloat(s.NearPlane);
        }

        void ReadLocalShadowYaml(const std::string& trimmed, ComponentPropertyTree& out) {
            LocalShadowSettings s;
            if (!ReadLocalShadows(trimmed, s)) return;
            std::string k, v;
            if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
            if (k == "CastShadows") out.Properties["Shadows.CastShadows"] = PropertyValue::FromBool(s.CastShadows);
            else if (k == "ShadowBias") out.Properties["Shadows.Bias"] = PropertyValue::FromFloat(s.Bias);
            else if (k == "ShadowSlopeBias") out.Properties["Shadows.SlopeBias"] = PropertyValue::FromFloat(s.SlopeBias);
            else if (k == "ShadowNormalBias") out.Properties["Shadows.NormalBias"] = PropertyValue::FromFloat(s.NormalBias);
            else if (k == "ShadowFilterRadius") out.Properties["Shadows.FilterRadius"] = PropertyValue::FromFloat(s.FilterRadius);
            else if (k == "ShadowNearPlane") out.Properties["Shadows.NearPlane"] = PropertyValue::FromFloat(s.NearPlane);
        }

        void WriteLocalShadowYamlFromTree(std::ostream& out, const ComponentPropertyTree& tree) {
            LocalShadowSettings s;
            ReadLocalShadowProps(tree, s);
            WriteLocalShadows(out, s);
        }

        bool IsValidGraphOverrideTypeStr(std::string_view token, MaterialValueType& outType, size_t& outCount) {
            if (token == "Float")  { outType = MaterialValueType::Float;  outCount = 1; return true; }
            if (token == "Float2") { outType = MaterialValueType::Float2; outCount = 2; return true; }
            if (token == "Float3") { outType = MaterialValueType::Float3; outCount = 3; return true; }
            if (token == "Float4") { outType = MaterialValueType::Float4; outCount = 4; return true; }
            return false;
        }

        bool ParseMaterialGraphOverrideLine(std::string_view payload, std::string& outName, MaterialValue& outValue) {
            std::istringstream iss{ std::string(payload) };
            std::string name;
            if (!(iss >> std::quoted(name)) || name.empty()) return false;
            std::string typeToken;
            if (!(iss >> typeToken)) return false;
            MaterialValueType type = MaterialValueType::Float;
            size_t count = 1;
            if (!IsValidGraphOverrideTypeStr(typeToken, type, count)) return false;
            std::vector<float> components(count, 0.0f);
            for (size_t i = 0; i < count; ++i) {
                if (!(iss >> components[i]) || !std::isfinite(components[i])) return false;
            }
            iss >> std::ws;
            if (!iss.eof()) return false;
            outName = std::move(name);
            outValue.Type = type;
            outValue.Components = std::move(components);
            return true;
        }

        const char* VFXValueTypeName(VFXValueType t) {
            switch (t) {
                case VFXValueType::Bool:  return "Bool";
                case VFXValueType::Int:   return "Int";
                case VFXValueType::Float: return "Float";
                case VFXValueType::Vec2:  return "Vec2";
                case VFXValueType::Vec3:  return "Vec3";
                case VFXValueType::Vec4:  return "Vec4";
                case VFXValueType::Color: return "Color";
                default:                  return "Float";
            }
        }

        VFXValueType ParseVFXValueTypeName(std::string_view s) {
            if (s == "Bool")  return VFXValueType::Bool;
            if (s == "Int")   return VFXValueType::Int;
            if (s == "Float") return VFXValueType::Float;
            if (s == "Vec2")  return VFXValueType::Vec2;
            if (s == "Vec3")  return VFXValueType::Vec3;
            if (s == "Vec4")  return VFXValueType::Vec4;
            if (s == "Color") return VFXValueType::Color;
            return VFXValueType::Float;
        }

        static_assert(kDefaultDecalLayerMask == kDefaultDecalReceiverMask,
                      "Scene kDefaultDecalLayerMask must match Renderer kDefaultDecalReceiverMask");

        void WriteDecalVolumeComponent(const DecalVolumeComponent& d, std::ostream& out, uint64_t resolvedMaterialHandle) {
            out << "    DecalVolumeComponent:\n";
            out << "      Enabled: " << (d.Enabled ? "true" : "false") << "\n";
            if (resolvedMaterialHandle != 0) out << "      MaterialHandle: " << resolvedMaterialHandle << "\n";
            out << "      MaterialPath: " << d.MaterialPath << "\n";
            CodecYaml::WriteVec3(out, "BoxExtents", d.BoxExtents);
            out << "      Priority: " << d.Priority << "\n";
            out << "      SortOrder: " << d.SortOrder << "\n";
            out << "      LayerMask: " << d.LayerMask << "\n";
            out << "      ChannelMask: " << DecalChannelMaskToString(d.ChannelMask) << "\n";
            out << "      NormalBlendMode: " << DecalNormalBlendModeToString(d.NormalBlendMode) << "\n";
            out << "      FadeDistance: " << d.FadeDistance << "\n";
            out << "      FadeRange: " << d.FadeRange << "\n";
            out << "      AngleFadeStart: " << d.AngleFadeStart << "\n";
            out << "      AngleFadeEnd: " << d.AngleFadeEnd << "\n";
            CodecYaml::WriteVec4(out, "TintColor", d.TintColor);
            out << "      Opacity: " << d.Opacity << "\n";
            out << "      RoughnessOverride: " << d.RoughnessOverride << "\n";
            out << "      MetallicOverride: " << d.MetallicOverride << "\n";
            out << "      NormalStrength: " << d.NormalStrength << "\n";
            CodecYaml::WriteVec2(out, "UVScale", d.UVScale);
            CodecYaml::WriteVec2(out, "UVOffset", d.UVOffset);
            out << "      AffectStaticMeshes: " << (d.AffectStaticMeshes ? "true" : "false") << "\n";
            out << "      AffectSkeletalMeshes: " << (d.AffectSkeletalMeshes ? "true" : "false") << "\n";
            out << "      EditorOnly: " << (d.EditorOnly ? "true" : "false") << "\n";
        }

        void ReadDecalVolumeComponentLine(const std::string& trimmed, DecalVolumeComponent& d) {
            std::string k, v;
            if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
            try {
                bool b = false;
                glm::vec2 v2{ 0.0f };
                glm::vec3 v3{ 0.0f };
                glm::vec4 v4{ 0.0f };
                if (k == "Enabled" && CodecYaml::ParseBool(v, b)) d.Enabled = b;
                else if (k == "MaterialHandle") d.MaterialHandle = UUID(std::stoull(v));
                else if (k == "MaterialPath") d.MaterialPath = v;
                else if (k == "BoxExtents" && CodecYaml::ParseVec3(v, v3)) d.BoxExtents = v3;
                else if (k == "Priority") d.Priority = std::stoi(v);
                else if (k == "SortOrder") d.SortOrder = std::stoi(v);
                else if (k == "LayerMask") d.LayerMask = static_cast<uint32_t>(std::stoull(v, nullptr, 0));
                else if (k == "ChannelMask") d.ChannelMask = StringToDecalChannelMask(v);
                else if (k == "NormalBlendMode") d.NormalBlendMode = StringToDecalNormalBlendMode(v);
                else if (k == "FadeDistance") d.FadeDistance = std::stof(v);
                else if (k == "FadeRange") d.FadeRange = std::stof(v);
                else if (k == "AngleFadeStart") d.AngleFadeStart = std::stof(v);
                else if (k == "AngleFadeEnd") d.AngleFadeEnd = std::stof(v);
                else if (k == "TintColor" && CodecYaml::ParseVec4(v, v4)) d.TintColor = v4;
                else if (k == "Opacity") d.Opacity = std::stof(v);
                else if (k == "RoughnessOverride") d.RoughnessOverride = std::stof(v);
                else if (k == "MetallicOverride") d.MetallicOverride = std::stof(v);
                else if (k == "NormalStrength") d.NormalStrength = std::stof(v);
                else if (k == "UVScale" && CodecYaml::ParseVec2(v, v2)) d.UVScale = v2;
                else if (k == "UVOffset" && CodecYaml::ParseVec2(v, v2)) d.UVOffset = v2;
                else if (k == "AffectStaticMeshes" && CodecYaml::ParseBool(v, b)) d.AffectStaticMeshes = b;
                else if (k == "AffectSkeletalMeshes" && CodecYaml::ParseBool(v, b)) d.AffectSkeletalMeshes = b;
                else if (k == "EditorOnly" && CodecYaml::ParseBool(v, b)) d.EditorOnly = b;
            } catch (...) {}
        }

        template<typename T, typename WriteFn, typename ReadFn>
        void RegisterSimpleTreeCodec(ComponentCodecRegistry& codecs,
                                     std::string name,
                                     WriteFn&& writeTreeFn,
                                     ReadFn&& readTreeFn,
                                     std::function<void(const T&, std::ostream&)> writeYamlFn,
                                     std::function<void(const std::string&, T&)> readYamlLineFn,
                                     std::function<void(const ComponentCopyContext&)> customCopy = {},
                                     std::vector<std::string_view> aliases = {}) {
            auto cb = MakeBaseCallbacks<T>(name, std::move(aliases));
            if (customCopy) cb.CopyFn = std::move(customCopy);
            cb.WriteTreeFn = [w = std::forward<WriteFn>(writeTreeFn)](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                w(ctx, ctx.Registry.get<T>(ctx.Entity), out);
                return true;
            };
            cb.ReadTreeFn = [r = std::forward<ReadFn>(readTreeFn)](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& comp = EnsureComp<T>(ctx.Registry, ctx.Entity);
                r(ctx, tree, comp);
                return true;
            };
            cb.WriteYamlFn = [r = std::forward<ReadFn>(readTreeFn), wy = std::move(writeYamlFn)](
                                 const ComponentWriteContext& ctx, const ComponentPropertyTree& tree, std::ostream& out) {
                if (ctx.Registry.valid(ctx.Entity) && ctx.Registry.all_of<T>(ctx.Entity)) {
                    wy(ctx.Registry.get<T>(ctx.Entity), out);
                    return true;
                }
                T temp;
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                ComponentReadContext rctx{ tempReg, tempEnt, nullptr, false, nullptr };
                r(rctx, tree, temp);
                wy(temp, out);
                return true;
            };
            cb.ReadYamlFn = [name, rl = std::move(readYamlLineFn), w = std::forward<WriteFn>(writeTreeFn)](
                                const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = name;
                T comp;
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty() || trimmed[0] == '#') continue;
                    rl(trimmed, comp);
                }
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                ComponentWriteContext wctx{ tempReg, tempEnt, nullptr, false };
                w(wctx, comp, out);
                return true;
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        const char* CollisionShapeTypeToString(CollisionShapeType type) {
            switch (type) {
                case CollisionShapeType::Plane:      return "Plane";
                case CollisionShapeType::Sphere:     return "Sphere";
                case CollisionShapeType::Capsule:    return "Capsule";
                case CollisionShapeType::Cylinder:   return "Cylinder";
                case CollisionShapeType::Cone:       return "Cone";
                case CollisionShapeType::ConvexHull: return "ConvexHull";
                case CollisionShapeType::Mesh:       return "Mesh";
                case CollisionShapeType::Box:
                default:                             return "Box";
            }
        }

        CollisionShapeType ParseCollisionShapeType(std::string_view s) {
            if (s == "Plane") return CollisionShapeType::Plane;
            if (s == "Sphere") return CollisionShapeType::Sphere;
            if (s == "Capsule") return CollisionShapeType::Capsule;
            if (s == "Cylinder") return CollisionShapeType::Cylinder;
            if (s == "Cone") return CollisionShapeType::Cone;
            if (s == "ConvexHull") return CollisionShapeType::ConvexHull;
            if (s == "Mesh") return CollisionShapeType::Mesh;
            return CollisionShapeType::Box;
        }

    } // namespace

    void RegisterSceneComponentCodecs() {
        auto& codecs = ComponentCodecRegistry::Get();

        // 1. MeshInstance3D
        {
            auto cb = MakeBaseCallbacks<MeshInstance3D>("MeshInstance3D", { "MeshComponent" });
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& mc = ctx.Registry.get<MeshInstance3D>(ctx.Entity);
                std::string assetPath = mc.AssetPath;
                if (assetPath.empty() && ctx.IncludeRuntimeQueries) {
                    if (const auto* uctx = GetWriteUserCtx(ctx); uctx && uctx->BuiltinMeshes) {
                        assetPath = IdentifyBuiltinMesh(mc.VAO, *uctx->BuiltinMeshes);
                    }
                }
                out.Properties["AssetPath"] = PropertyValue::FromString(assetPath);
                out.Properties["PatternMode"] = PropertyValue::FromInt(mc.PatternMode);
                out.Properties["TileScale"] = PropertyValue::FromFloat(mc.TileScale);
                out.Properties["Color1"] = PropertyValue::FromVec4(mc.Color1);
                out.Properties["Color2"] = PropertyValue::FromVec4(mc.Color2);
                out.Properties["ReceiveDecals"] = PropertyValue::FromBool(mc.ReceiveDecals);
                out.Properties["DecalReceiverMask"] = PropertyValue::FromUInt64(static_cast<uint64_t>(mc.DecalReceiverMask));
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& mc = EnsureComp<MeshInstance3D>(ctx.Registry, ctx.Entity);
                if (const auto* p = FindProp(tree, "AssetPath")) mc.AssetPath = p->AsString();
                if (const auto* p = FindProp(tree, "PatternMode")) mc.PatternMode = static_cast<int>(p->AsInt(mc.PatternMode));
                if (const auto* p = FindProp(tree, "TileScale")) mc.TileScale = p->AsFloat(mc.TileScale);
                if (const auto* p = FindProp(tree, "Color1")) mc.Color1 = p->AsVec4(mc.Color1);
                if (const auto* p = FindProp(tree, "Color2")) mc.Color2 = p->AsVec4(mc.Color2);
                if (const auto* p = FindProp(tree, "ReceiveDecals")) mc.ReceiveDecals = p->AsBool(mc.ReceiveDecals);
                if (const auto* p = FindProp(tree, "DecalReceiverMask")) {
                    mc.DecalReceiverMask = static_cast<uint32_t>(p->AsUInt64(mc.DecalReceiverMask));
                }
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                out << "    MeshInstance3D:\n";
                const auto* path = FindProp(tree, "AssetPath");
                const auto* pat = FindProp(tree, "PatternMode");
                const auto* tile = FindProp(tree, "TileScale");
                const auto* c1 = FindProp(tree, "Color1");
                const auto* c2 = FindProp(tree, "Color2");
                const auto* rd = FindProp(tree, "ReceiveDecals");
                const auto* drm = FindProp(tree, "DecalReceiverMask");
                out << "      AssetPath: " << (path ? path->AsString() : "") << "\n";
                out << "      PatternMode: " << (pat ? pat->AsInt(1) : 1) << "\n";
                out << "      TileScale: " << (tile ? tile->AsFloat(4.0f) : 4.0f) << "\n";
                CodecYaml::WriteVec4(out, "Color1", c1 ? c1->AsVec4(glm::vec4(1.0f)) : glm::vec4(0.88f, 0.89f, 0.92f, 1.0f));
                CodecYaml::WriteVec4(out, "Color2", c2 ? c2->AsVec4(glm::vec4(0.0f)) : glm::vec4(0.45f, 0.48f, 0.52f, 1.0f));
                out << "      ReceiveDecals: " << ((rd ? rd->AsBool(true) : true) ? "true" : "false") << "\n";
                out << "      DecalReceiverMask: " << (drm ? drm->AsUInt64(0xFFFFFFFFull) : 0xFFFFFFFFull) << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "MeshInstance3D";
                for (const auto& line : lines) {
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                    glm::vec4 vec4{ 0.0f };
                    try {
                        if (k == "AssetPath") out.Properties[k] = PropertyValue::FromString(v);
                        else if (k == "PatternMode") out.Properties[k] = PropertyValue::FromInt(std::stoi(v));
                        else if (k == "TileScale") out.Properties[k] = PropertyValue::FromFloat(std::stof(v));
                        else if ((k == "Color1" || k == "Color2") && CodecYaml::ParseVec4(v, vec4)) out.Properties[k] = PropertyValue::FromVec4(vec4);
                        else if (k == "ReceiveDecals") out.Properties[k] = PropertyValue::FromBool(v == "true");
                        else if (k == "DecalReceiverMask") out.Properties[k] = PropertyValue::FromUInt64(static_cast<uint64_t>(std::stoull(v, nullptr, 0)));
                    } catch (...) {}
                }
                return true;
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 2. MaterialComponent
        {
            auto cb = MakeBaseCallbacks<MaterialComponent>("MaterialComponent");
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& mat = ctx.Registry.get<MaterialComponent>(ctx.Entity);
                out.Properties["MaterialHandle"] = PropertyValue::FromUInt64(static_cast<u64>(mat.MaterialHandle));
                const std::string resolvedPath = !mat.AssetPath.empty()
                    ? mat.AssetPath
                    : (mat.MaterialAsset ? mat.MaterialAsset->GetFilePath().string() : std::string{});
                out.Properties["AssetPath"] = PropertyValue::FromString(resolvedPath);
                out.Properties["UseMaterialGraph"] = PropertyValue::FromBool(mat.UseMaterialGraph);
                out.Properties["AlbedoPath"] = PropertyValue::FromString(mat.AlbedoPath);
                out.Properties["UseAlbedoMap"] = PropertyValue::FromBool(mat.UseAlbedoMap);
                out.Properties["AlbedoColor"] = PropertyValue::FromVec4(mat.AlbedoColor);
                out.Properties["AOPath"] = PropertyValue::FromString(mat.AOPath);
                out.Properties["EmissivePath"] = PropertyValue::FromString(mat.EmissivePath);
                out.Properties["ORMPath"] = PropertyValue::FromString(mat.ORMPath);
                out.Properties["CustomShaderPath"] = PropertyValue::FromString(mat.CustomShaderPath);
                out.Properties["TextureMode"] = PropertyValue::FromString(TextureModeToString(mat.TextureMode));
                out.Properties["UseAOMap"] = PropertyValue::FromBool(mat.UseAOMap);
                out.Properties["UseEmissiveMap"] = PropertyValue::FromBool(mat.UseEmissiveMap);
                out.Properties["UseORMMap"] = PropertyValue::FromBool(mat.UseORMMap);
                out.Properties["EnableSpecularHighlights"] = PropertyValue::FromBool(mat.EnableSpecularHighlights);
                out.Properties["EnableEnvironmentReflections"] = PropertyValue::FromBool(mat.EnableEnvironmentReflections);
                out.Properties["UseCustomShader"] = PropertyValue::FromBool(mat.UseCustomShader);
                out.Properties["AOStrength"] = PropertyValue::FromFloat(mat.AOStrength);
                out.Properties["DetailNormalStrength"] = PropertyValue::FromFloat(mat.DetailNormalStrength);
                out.Properties["DetailUVScale"] = PropertyValue::FromVec2(mat.DetailUVScale);
                out.Properties["DetailUVOffset"] = PropertyValue::FromVec2(mat.DetailUVOffset);
                out.Properties["RefractionEnabled"] = PropertyValue::FromBool(mat.RefractionEnabled);
                out.Properties["RefractionStrength"] = PropertyValue::FromFloat(mat.RefractionStrength);
                out.Properties["RefractionIOR"] = PropertyValue::FromFloat(mat.RefractionIOR);
                out.Properties["RefractionThickness"] = PropertyValue::FromFloat(mat.RefractionThickness);
                out.Properties["RefractionTint"] = PropertyValue::FromVec3(mat.RefractionTint);
                out.Properties["ClearcoatStrength"] = PropertyValue::FromFloat(mat.ClearcoatStrength);
                out.Properties["ClearcoatRoughness"] = PropertyValue::FromFloat(mat.ClearcoatRoughness);
                out.Properties["AnisotropyStrength"] = PropertyValue::FromFloat(mat.AnisotropyStrength);
                out.Properties["AnisotropyRotation"] = PropertyValue::FromFloat(mat.AnisotropyRotation);
                out.Properties["SheenEnabled"] = PropertyValue::FromBool(mat.SheenEnabled);
                out.Properties["SheenColor"] = PropertyValue::FromVec3(mat.SheenColor);
                out.Properties["SheenRoughness"] = PropertyValue::FromFloat(mat.SheenRoughness);
                out.Properties["SubsurfaceEnabled"] = PropertyValue::FromBool(mat.SubsurfaceEnabled);
                out.Properties["SubsurfaceColor"] = PropertyValue::FromVec3(mat.SubsurfaceColor);
                out.Properties["SubsurfaceRadius"] = PropertyValue::FromFloat(mat.SubsurfaceRadius);
                out.Properties["AbsorptionEnabled"] = PropertyValue::FromBool(mat.AbsorptionEnabled);
                out.Properties["AbsorptionColor"] = PropertyValue::FromVec3(mat.AbsorptionColor);
                out.Properties["Dispersion"] = PropertyValue::FromFloat(mat.Dispersion);
                out.Properties["RenderQueue"] = PropertyValue::FromInt(mat.RenderQueue);
                out.Properties["ClearcoatPath"] = PropertyValue::FromString(mat.ClearcoatPath);
                out.Properties["UseClearcoatMap"] = PropertyValue::FromBool(mat.UseClearcoatMap);
                out.Properties["AnisotropyFlowPath"] = PropertyValue::FromString(mat.AnisotropyFlowPath);
                out.Properties["UseAnisotropyFlowMap"] = PropertyValue::FromBool(mat.UseAnisotropyFlowMap);
                out.Properties["DetailNormalPath"] = PropertyValue::FromString(mat.DetailNormalPath);
                out.Properties["UseDetailNormalMap"] = PropertyValue::FromBool(mat.UseDetailNormalMap);
                out.Properties["DetailMaskPath"] = PropertyValue::FromString(mat.DetailMaskPath);
                out.Properties["UseDetailMaskMap"] = PropertyValue::FromBool(mat.UseDetailMaskMap);
                out.Properties["NormalPath"] = PropertyValue::FromString(mat.NormalPath);
                out.Properties["UseNormalMap"] = PropertyValue::FromBool(mat.UseNormalMap);
                out.Properties["NormalStrength"] = PropertyValue::FromFloat(mat.NormalStrength);
                out.Properties["RoughnessPath"] = PropertyValue::FromString(mat.RoughnessPath);
                out.Properties["UseRoughnessMap"] = PropertyValue::FromBool(mat.UseRoughnessMap);
                out.Properties["Roughness"] = PropertyValue::FromFloat(mat.Roughness);
                out.Properties["MetallicPath"] = PropertyValue::FromString(mat.MetallicPath);
                out.Properties["UseMetallicMap"] = PropertyValue::FromBool(mat.UseMetallicMap);
                out.Properties["Metallic"] = PropertyValue::FromFloat(mat.Metallic);
                out.Properties["EmissionColor"] = PropertyValue::FromVec3(mat.EmissionColor);
                out.Properties["EmissionIntensity"] = PropertyValue::FromFloat(mat.EmissionIntensity);
                out.Properties["UVScale"] = PropertyValue::FromVec2(mat.UVScale);
                out.Properties["UVOffset"] = PropertyValue::FromVec2(mat.UVOffset);
                out.Properties["SurfaceType"] = PropertyValue::FromString(SurfaceTypeToString(mat.SurfaceType));
                out.Properties["CullMode"] = PropertyValue::FromString(CullModeToString(mat.CullMode));
                out.Properties["AlphaCutoff"] = PropertyValue::FromFloat(mat.AlphaCutoff);
                out.Properties["DepthWrite"] = PropertyValue::FromBool(mat.DepthWrite);

                std::vector<std::string> customNames;
                customNames.reserve(mat.CustomProperties.size());
                for (const auto& p : mat.CustomProperties) {
                    customNames.push_back(p.Desc.Name);
                    const std::string base = "CustomProperties[" + p.Desc.Name + "]";
                    out.Properties[base + ".Type"] = PropertyValue::FromInt(static_cast<int64_t>(p.Desc.Type));
                    if (p.Desc.Type == ShaderPropertyType::Float) out.Properties[base + ".Value"] = PropertyValue::FromFloat(p.FloatVal);
                    else if (p.Desc.Type == ShaderPropertyType::Int) out.Properties[base + ".Value"] = PropertyValue::FromInt(p.IntVal);
                    else if (p.Desc.Type == ShaderPropertyType::Bool) out.Properties[base + ".Value"] = PropertyValue::FromBool(p.BoolVal);
                    else if (p.Desc.Type == ShaderPropertyType::Texture2D) out.Properties[base + ".Value"] = PropertyValue::FromString(p.TexturePath);
                    else out.Properties[base + ".Value"] = PropertyValue::FromVec4(p.Vec4Val);
                    if (p.Desc.HasRange) {
                        out.Properties[base + ".Range"] = PropertyValue::FromVec2({ p.Desc.MinValue, p.Desc.MaxValue });
                    }
                }
                out.Properties["CustomProperties.__Order"] = PropertyValue::FromStringList(std::move(customNames));

                std::vector<std::string> overrideNames;
                overrideNames.reserve(mat.GraphInstance.Overrides.size());
                for (const auto& [name, val] : mat.GraphInstance.Overrides) {
                    overrideNames.push_back(name);
                    const std::string base = "GraphOverrides[" + name + "]";
                    out.Properties[base + ".Type"] = PropertyValue::FromInt(static_cast<int64_t>(val.Type));
                    const auto comp = [&](size_t idx) { return idx < val.Components.size() ? val.Components[idx] : 0.0f; };
                    out.Properties[base + ".Value"] = PropertyValue::FromVec4({ comp(0), comp(1), comp(2), comp(3) });
                }
                out.Properties["GraphOverrides.__Order"] = PropertyValue::FromStringList(std::move(overrideNames));
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& mat = EnsureComp<MaterialComponent>(ctx.Registry, ctx.Entity);
                auto isGraphAssetPath = [](const std::string& raw) {
                    if (raw.empty()) return false;
                    return MaterialGraphSession::InspectMaterialAssetFile(FileSystem::ResolveAssetPath(PathFromUtf8(raw))) == MaterialAssetFormat::Graph;
                };
                auto isGraphHandle = [](UUID handle) {
                    if (handle == 0) return false;
                    const auto p = AssetManager::GetAssetPath(handle);
                    return !p.empty() && MaterialGraphSession::InspectMaterialAssetFile(FileSystem::ResolveAssetPath(p)) == MaterialAssetFormat::Graph;
                };

                if (const auto* p = FindProp(tree, "UseMaterialGraph")) {
                    mat.UseMaterialGraph = p->AsBool(mat.UseMaterialGraph);
                    if (mat.UseMaterialGraph) {
                        mat.MaterialAsset.reset();
                        mat.UseCustomShader = false;
                        mat.CustomShaderPath.clear();
                    }
                }
                if (const auto* p = FindProp(tree, "MaterialHandle")) {
                    mat.MaterialHandle = UUID(p->AsUInt64(0));
                    if (ctx.ResolveResources && mat.MaterialHandle != 0) {
                        AssetManager::TrackReferencedAsset(mat.MaterialHandle);
                        if (mat.UseMaterialGraph || isGraphHandle(mat.MaterialHandle)) {
                            mat.UseMaterialGraph = true;
                            mat.MaterialAsset.reset();
                        } else {
                            mat.MaterialAsset = MaterialCache::GetMaterial(mat.MaterialHandle);
                            if (!mat.MaterialAsset) {
                                const auto resolvedPath = AssetManager::GetAssetPath(mat.MaterialHandle);
                                if (!resolvedPath.empty()) mat.MaterialAsset = MaterialCache::GetMaterial(resolvedPath);
                            }
                            if (mat.MaterialAsset) mat.SyncFromAsset();
                        }
                    }
                }
                if (const auto* p = FindProp(tree, "AssetPath")) {
                    const std::string path = p->AsString();
                    mat.AssetPath = path;
                    if (ctx.ResolveResources) {
                        if (mat.MaterialHandle != 0) {
                            AssetManager::TrackReferencedAsset(mat.MaterialHandle, path);
                            const auto resolved = AssetManager::GetRelativeAssetPath(mat.MaterialHandle);
                            if (!resolved.empty()) mat.AssetPath = resolved.generic_string();
                            else AssetManager::ReportDiagnostic(AssetDiagnostic::Level::Error, "Material UUID is unresolved", path, mat.MaterialHandle);
                        }
                        std::string candidatePath = path;
                        if (mat.MaterialHandle != 0) {
                            const auto resolvedPath = AssetManager::GetAssetPath(mat.MaterialHandle);
                            if (!resolvedPath.empty()) candidatePath = resolvedPath.string();
                        }
                        if (mat.UseMaterialGraph || isGraphHandle(mat.MaterialHandle) || isGraphAssetPath(candidatePath) || isGraphAssetPath(mat.AssetPath)) {
                            mat.UseMaterialGraph = true;
                            mat.MaterialAsset.reset();
                        } else if (!mat.MaterialAsset) {
                            if (mat.MaterialHandle != 0) {
                                const auto resolvedPath = AssetManager::GetAssetPath(mat.MaterialHandle);
                                if (!resolvedPath.empty()) mat.MaterialAsset = MaterialCache::GetMaterial(resolvedPath);
                            }
                            if (!mat.MaterialAsset && !path.empty()) mat.MaterialAsset = MaterialCache::GetMaterial(path);
                            if (mat.MaterialAsset) {
                                if (mat.MaterialHandle == 0) mat.MaterialHandle = mat.MaterialAsset->GetHandle();
                                mat.SyncFromAsset();
                            }
                        }
                    }
                }

                if (const auto* p = FindProp(tree, "AlbedoPath")) {
                    const std::string s = p->AsString();
                    if (ctx.ResolveResources && !s.empty()) mat.SetAlbedo(s);
                    else mat.AlbedoPath = s;
                }
                if (const auto* p = FindProp(tree, "UseAlbedoMap")) mat.UseAlbedoMap = p->AsBool(mat.UseAlbedoMap);
                if (const auto* p = FindProp(tree, "AlbedoColor")) mat.AlbedoColor = p->AsVec4(mat.AlbedoColor);
                if (const auto* p = FindProp(tree, "AOPath")) mat.AOPath = p->AsString();
                if (const auto* p = FindProp(tree, "EmissivePath")) mat.EmissivePath = p->AsString();
                if (const auto* p = FindProp(tree, "ORMPath")) mat.ORMPath = p->AsString();
                if (const auto* p = FindProp(tree, "CustomShaderPath")) mat.CustomShaderPath = p->AsString();
                if (const auto* p = FindProp(tree, "TextureMode")) mat.TextureMode = StringToTextureMode(p->AsString());
                if (const auto* p = FindProp(tree, "UseAOMap")) mat.UseAOMap = p->AsBool(mat.UseAOMap);
                if (const auto* p = FindProp(tree, "UseEmissiveMap")) mat.UseEmissiveMap = p->AsBool(mat.UseEmissiveMap);
                if (const auto* p = FindProp(tree, "UseORMMap")) mat.UseORMMap = p->AsBool(mat.UseORMMap);
                if (const auto* p = FindProp(tree, "EnableSpecularHighlights")) mat.EnableSpecularHighlights = p->AsBool(mat.EnableSpecularHighlights);
                if (const auto* p = FindProp(tree, "EnableEnvironmentReflections")) mat.EnableEnvironmentReflections = p->AsBool(mat.EnableEnvironmentReflections);
                if (const auto* p = FindProp(tree, "UseCustomShader")) mat.UseCustomShader = p->AsBool(mat.UseCustomShader);
                if (const auto* p = FindProp(tree, "AOStrength")) mat.AOStrength = p->AsFloat(mat.AOStrength);
                if (const auto* p = FindProp(tree, "DetailNormalStrength")) mat.DetailNormalStrength = p->AsFloat(mat.DetailNormalStrength);
                if (const auto* p = FindProp(tree, "DetailUVScale")) mat.DetailUVScale = p->AsVec2(mat.DetailUVScale);
                if (const auto* p = FindProp(tree, "DetailUVOffset")) mat.DetailUVOffset = p->AsVec2(mat.DetailUVOffset);
                if (const auto* p = FindProp(tree, "RefractionEnabled")) mat.RefractionEnabled = p->AsBool(mat.RefractionEnabled);
                if (const auto* p = FindProp(tree, "RefractionStrength")) mat.RefractionStrength = p->AsFloat(mat.RefractionStrength);
                if (const auto* p = FindProp(tree, "RefractionIOR")) mat.RefractionIOR = p->AsFloat(mat.RefractionIOR);
                if (const auto* p = FindProp(tree, "RefractionThickness")) mat.RefractionThickness = p->AsFloat(mat.RefractionThickness);
                if (const auto* p = FindProp(tree, "RefractionTint")) mat.RefractionTint = p->AsVec3(mat.RefractionTint);
                if (const auto* p = FindProp(tree, "ClearcoatStrength")) mat.ClearcoatStrength = p->AsFloat(mat.ClearcoatStrength);
                if (const auto* p = FindProp(tree, "ClearcoatRoughness")) mat.ClearcoatRoughness = p->AsFloat(mat.ClearcoatRoughness);
                if (const auto* p = FindProp(tree, "AnisotropyStrength")) mat.AnisotropyStrength = p->AsFloat(mat.AnisotropyStrength);
                if (const auto* p = FindProp(tree, "AnisotropyRotation")) mat.AnisotropyRotation = p->AsFloat(mat.AnisotropyRotation);
                if (const auto* p = FindProp(tree, "SheenEnabled")) mat.SheenEnabled = p->AsBool(mat.SheenEnabled);
                if (const auto* p = FindProp(tree, "SheenColor")) {
                    mat.SheenColor = glm::clamp(p->AsVec3(mat.SheenColor), glm::vec3(0.0f), glm::vec3(1.0f));
                }
                if (const auto* p = FindProp(tree, "SheenRoughness")) {
                    const float v = p->AsFloat(mat.SheenRoughness);
                    if (std::isfinite(v)) mat.SheenRoughness = std::clamp(v, 0.01f, 1.0f);
                }
                if (const auto* p = FindProp(tree, "SubsurfaceEnabled")) mat.SubsurfaceEnabled = p->AsBool(mat.SubsurfaceEnabled);
                if (const auto* p = FindProp(tree, "SubsurfaceColor")) {
                    mat.SubsurfaceColor = glm::clamp(p->AsVec3(mat.SubsurfaceColor), glm::vec3(0.0f), glm::vec3(1.0f));
                }
                if (const auto* p = FindProp(tree, "SubsurfaceRadius")) {
                    const float v = p->AsFloat(mat.SubsurfaceRadius);
                    if (std::isfinite(v)) mat.SubsurfaceRadius = std::clamp(v, 0.0f, 16.0f);
                }
                if (const auto* p = FindProp(tree, "AbsorptionEnabled")) mat.AbsorptionEnabled = p->AsBool(mat.AbsorptionEnabled);
                if (const auto* p = FindProp(tree, "AbsorptionColor")) {
                    mat.AbsorptionColor = glm::max(p->AsVec3(mat.AbsorptionColor), glm::vec3(0.0f));
                }
                if (const auto* p = FindProp(tree, "Dispersion")) {
                    const float v = p->AsFloat(mat.Dispersion);
                    if (std::isfinite(v)) mat.Dispersion = std::clamp(v, 0.0f, 1.0f);
                }
                if (const auto* p = FindProp(tree, "RenderQueue")) mat.RenderQueue = static_cast<int>(p->AsInt(mat.RenderQueue));
                if (const auto* p = FindProp(tree, "ClearcoatPath")) mat.ClearcoatPath = p->AsString();
                if (const auto* p = FindProp(tree, "UseClearcoatMap")) mat.UseClearcoatMap = p->AsBool(mat.UseClearcoatMap);
                if (const auto* p = FindProp(tree, "AnisotropyFlowPath")) mat.AnisotropyFlowPath = p->AsString();
                if (const auto* p = FindProp(tree, "UseAnisotropyFlowMap")) mat.UseAnisotropyFlowMap = p->AsBool(mat.UseAnisotropyFlowMap);
                if (const auto* p = FindProp(tree, "DetailNormalPath")) mat.DetailNormalPath = p->AsString();
                if (const auto* p = FindProp(tree, "UseDetailNormalMap")) mat.UseDetailNormalMap = p->AsBool(mat.UseDetailNormalMap);
                if (const auto* p = FindProp(tree, "DetailMaskPath")) mat.DetailMaskPath = p->AsString();
                if (const auto* p = FindProp(tree, "UseDetailMaskMap")) mat.UseDetailMaskMap = p->AsBool(mat.UseDetailMaskMap);
                if (const auto* p = FindProp(tree, "NormalPath")) {
                    const std::string s = p->AsString();
                    if (ctx.ResolveResources && !s.empty()) mat.SetNormal(s);
                    else mat.NormalPath = s;
                }
                if (const auto* p = FindProp(tree, "UseNormalMap")) mat.UseNormalMap = p->AsBool(mat.UseNormalMap);
                if (const auto* p = FindProp(tree, "NormalStrength")) mat.NormalStrength = p->AsFloat(mat.NormalStrength);
                if (const auto* p = FindProp(tree, "RoughnessPath")) {
                    const std::string s = p->AsString();
                    if (ctx.ResolveResources && !s.empty()) mat.SetRoughnessMap(s);
                    else mat.RoughnessPath = s;
                }
                if (const auto* p = FindProp(tree, "UseRoughnessMap")) mat.UseRoughnessMap = p->AsBool(mat.UseRoughnessMap);
                if (const auto* p = FindProp(tree, "Roughness")) mat.Roughness = p->AsFloat(mat.Roughness);
                if (const auto* p = FindProp(tree, "MetallicPath")) {
                    const std::string s = p->AsString();
                    if (ctx.ResolveResources && !s.empty()) mat.SetMetallicMap(s);
                    else mat.MetallicPath = s;
                }
                if (const auto* p = FindProp(tree, "UseMetallicMap")) mat.UseMetallicMap = p->AsBool(mat.UseMetallicMap);
                if (const auto* p = FindProp(tree, "Metallic")) mat.Metallic = p->AsFloat(mat.Metallic);
                if (const auto* p = FindProp(tree, "EmissionColor")) mat.EmissionColor = p->AsVec3(mat.EmissionColor);
                if (const auto* p = FindProp(tree, "EmissionIntensity")) mat.EmissionIntensity = p->AsFloat(mat.EmissionIntensity);
                if (const auto* p = FindProp(tree, "UVScale")) mat.UVScale = p->AsVec2(mat.UVScale);
                if (const auto* p = FindProp(tree, "UVOffset")) mat.UVOffset = p->AsVec2(mat.UVOffset);
                if (const auto* p = FindProp(tree, "SurfaceType")) mat.SurfaceType = StringToSurfaceType(p->AsString());
                if (const auto* p = FindProp(tree, "CullMode")) mat.CullMode = StringToCullMode(p->AsString());
                if (const auto* p = FindProp(tree, "AlphaCutoff")) {
                    const float v = p->AsFloat(mat.AlphaCutoff);
                    if (std::isfinite(v)) mat.AlphaCutoff = std::clamp(v, 0.0f, 1.0f);
                }
                if (const auto* p = FindProp(tree, "DepthWrite")) mat.DepthWrite = p->AsBool(mat.DepthWrite);

                if (const auto* order = FindProp(tree, "CustomProperties.__Order")) {
                    mat.CustomProperties.clear();
                    for (const auto& name : order->AsStringList()) {
                        const std::string base = "CustomProperties[" + name + "]";
                        ShaderPropertyInstance inst;
                        inst.Desc.Name = name;
                        inst.Desc.DisplayName = ShaderPropertyParser::FormatDisplayName(name);
                        if (const auto* tp = FindProp(tree, base + ".Type")) {
                            inst.Desc.Type = static_cast<ShaderPropertyType>(tp->AsInt(0));
                        }
                        if (const auto* vp = FindProp(tree, base + ".Value")) {
                            if (inst.Desc.Type == ShaderPropertyType::Float) inst.FloatVal = vp->AsFloat();
                            else if (inst.Desc.Type == ShaderPropertyType::Int) inst.IntVal = static_cast<int>(vp->AsInt());
                            else if (inst.Desc.Type == ShaderPropertyType::Bool) inst.BoolVal = vp->AsBool();
                            else if (inst.Desc.Type == ShaderPropertyType::Texture2D) inst.TexturePath = vp->AsString();
                            else inst.Vec4Val = vp->AsVec4();
                        }
                        if (const auto* rp = FindProp(tree, base + ".Range")) {
                            const glm::vec2 r = rp->AsVec2();
                            inst.Desc.HasRange = true;
                            inst.Desc.MinValue = r.x;
                            inst.Desc.MaxValue = r.y;
                        }
                        mat.CustomProperties.push_back(std::move(inst));
                    }
                } else {
                    for (auto& existing : mat.CustomProperties) {
                        const std::string base = "CustomProperties[" + existing.Desc.Name + "]";
                        if (const auto* vp = FindProp(tree, base + ".Value")) {
                            if (existing.Desc.Type == ShaderPropertyType::Float) existing.FloatVal = vp->AsFloat(existing.FloatVal);
                            else if (existing.Desc.Type == ShaderPropertyType::Int) existing.IntVal = static_cast<int>(vp->AsInt(existing.IntVal));
                            else if (existing.Desc.Type == ShaderPropertyType::Bool) existing.BoolVal = vp->AsBool(existing.BoolVal);
                            else if (existing.Desc.Type == ShaderPropertyType::Texture2D) existing.TexturePath = vp->AsString();
                            else existing.Vec4Val = vp->AsVec4(existing.Vec4Val);
                        }
                    }
                }

                if (FindProp(tree, "GraphOverrides.__Order")) {
                    mat.GraphInstance.Overrides.clear();
                }
                for (const auto& [path, val] : tree.Properties) {
                    constexpr std::string_view prefix = "GraphOverrides[";
                    constexpr std::string_view suffix = "].Type";
                    if (path.starts_with(prefix) && path.ends_with(suffix)) {
                        const std::string name = path.substr(prefix.size(), path.size() - prefix.size() - suffix.size());
                        const auto* valProp = FindProp(tree, "GraphOverrides[" + name + "].Value");
                        if (!valProp) continue;
                        const auto vtype = static_cast<MaterialValueType>(val.AsInt(0));
                        const size_t count = static_cast<size_t>(vtype) + 1u;
                        const glm::vec4 vec = valProp->AsVec4();
                        MaterialValue mv;
                        mv.Type = vtype;
                        mv.Components.reserve(count);
                        for (size_t i = 0; i < count; ++i) mv.Components.push_back(vec[static_cast<int>(i)]);
                        mat.GraphInstance.Overrides[name] = std::move(mv);
                    }
                }
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext& ctx, const ComponentPropertyTree& tree, std::ostream& out) {
                if (ctx.Registry.valid(ctx.Entity) && ctx.Registry.all_of<MaterialComponent>(ctx.Entity)) {
                    WriteMaterialComponent(out, ctx.Registry.get<MaterialComponent>(ctx.Entity));
                    return true;
                }
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                ComponentReadContext rctx{ tempReg, tempEnt, nullptr, false, nullptr };
                ComponentPropertyTree cp = tree;
                if (!SceneComponentCodec::ReadComponentTree(rctx, cp)) return false;
                WriteMaterialComponent(out, tempReg.get<MaterialComponent>(tempEnt));
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "MaterialComponent";
                std::vector<ShaderPropertyInstance> customProps;
                std::map<std::string, MaterialValue> graphOverrides;
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty() || trimmed[0] == '#') continue;
                    if (ReadShaderPropertyLine(trimmed, customProps)) continue;
                    if (trimmed.rfind("GraphOverride:", 0) == 0) {
                        std::string name;
                        MaterialValue value;
                        if (ParseMaterialGraphOverrideLine(trimmed.substr(14), name, value)) {
                            graphOverrides[std::move(name)] = std::move(value);
                        }
                        continue;
                    }
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) continue;
                    try {
                        bool b = false;
                        glm::vec2 v2{ 0.0f };
                        glm::vec3 v3{ 0.0f };
                        glm::vec4 v4{ 0.0f };
                        if (k == "MaterialHandle") out.Properties[k] = PropertyValue::FromUInt64(std::stoull(v));
                        else if (k == "AssetPath" || k == "AlbedoPath" || k == "AOPath" || k == "EmissivePath" ||
                                 k == "ORMPath" || k == "CustomShaderPath" || k == "TextureMode" ||
                                 k == "ClearcoatPath" || k == "AnisotropyFlowPath" || k == "DetailNormalPath" ||
                                 k == "DetailMaskPath" || k == "NormalPath" || k == "RoughnessPath" ||
                                 k == "MetallicPath" || k == "SurfaceType" || k == "CullMode") {
                            out.Properties[k] = PropertyValue::FromString(v);
                        } else if ((k == "UseMaterialGraph" || k == "UseAlbedoMap" || k == "UseAOMap" ||
                                    k == "UseEmissiveMap" || k == "UseORMMap" || k == "EnableSpecularHighlights" ||
                                    k == "EnableEnvironmentReflections" || k == "UseCustomShader" ||
                                    k == "RefractionEnabled" || k == "SheenEnabled" || k == "SubsurfaceEnabled" ||
                                    k == "AbsorptionEnabled" || k == "UseClearcoatMap" || k == "UseAnisotropyFlowMap" ||
                                    k == "UseDetailNormalMap" || k == "UseDetailMaskMap" || k == "UseNormalMap" ||
                                    k == "UseRoughnessMap" || k == "UseMetallicMap" || k == "DepthWrite") &&
                                   CodecYaml::ParseBool(v, b)) {
                            out.Properties[k] = PropertyValue::FromBool(b);
                        } else if (k == "RenderQueue") {
                            out.Properties[k] = PropertyValue::FromInt(std::stoi(v));
                        } else if (k == "AOStrength" || k == "DetailNormalStrength" || k == "RefractionStrength" ||
                                   k == "RefractionIOR" || k == "RefractionThickness" || k == "ClearcoatStrength" ||
                                   k == "ClearcoatRoughness" || k == "AnisotropyStrength" || k == "AnisotropyRotation" ||
                                   k == "SheenRoughness" || k == "SubsurfaceRadius" || k == "Dispersion" ||
                                   k == "NormalStrength" || k == "Roughness" || k == "Metallic" ||
                                   k == "EmissionIntensity" || k == "AlphaCutoff") {
                            out.Properties[k] = PropertyValue::FromFloat(std::stof(v));
                        } else if ((k == "DetailUVScale" || k == "DetailUVOffset" || k == "UVScale" || k == "UVOffset") &&
                                   CodecYaml::ParseVec2(v, v2)) {
                            out.Properties[k] = PropertyValue::FromVec2(v2);
                        } else if (k == "UVTiling" && CodecYaml::ParseVec2(v, v2)) {
                            out.Properties["UVScale"] = PropertyValue::FromVec2(v2);
                        } else if ((k == "RefractionTint" || k == "SheenColor" || k == "SubsurfaceColor" ||
                                    k == "AbsorptionColor" || k == "EmissionColor") &&
                                   CodecYaml::ParseVec3(v, v3)) {
                            out.Properties[k] = PropertyValue::FromVec3(v3);
                        } else if (k == "AlbedoColor" && CodecYaml::ParseVec4(v, v4)) {
                            out.Properties[k] = PropertyValue::FromVec4(v4);
                        }
                    } catch (...) {}
                }
                if (!customProps.empty()) {
                    std::vector<std::string> names;
                    names.reserve(customProps.size());
                    for (const auto& p : customProps) {
                        names.push_back(p.Desc.Name);
                        const std::string base = "CustomProperties[" + p.Desc.Name + "]";
                        out.Properties[base + ".Type"] = PropertyValue::FromInt(static_cast<int64_t>(p.Desc.Type));
                        if (p.Desc.Type == ShaderPropertyType::Float) out.Properties[base + ".Value"] = PropertyValue::FromFloat(p.FloatVal);
                        else if (p.Desc.Type == ShaderPropertyType::Int) out.Properties[base + ".Value"] = PropertyValue::FromInt(p.IntVal);
                        else if (p.Desc.Type == ShaderPropertyType::Bool) out.Properties[base + ".Value"] = PropertyValue::FromBool(p.BoolVal);
                        else if (p.Desc.Type == ShaderPropertyType::Texture2D) out.Properties[base + ".Value"] = PropertyValue::FromString(p.TexturePath);
                        else out.Properties[base + ".Value"] = PropertyValue::FromVec4(p.Vec4Val);
                        if (p.Desc.HasRange) out.Properties[base + ".Range"] = PropertyValue::FromVec2({ p.Desc.MinValue, p.Desc.MaxValue });
                    }
                    out.Properties["CustomProperties.__Order"] = PropertyValue::FromStringList(std::move(names));
                }
                if (!graphOverrides.empty()) {
                    std::vector<std::string> names;
                    names.reserve(graphOverrides.size());
                    for (const auto& [name, val] : graphOverrides) {
                        names.push_back(name);
                        const std::string base = "GraphOverrides[" + name + "]";
                        out.Properties[base + ".Type"] = PropertyValue::FromInt(static_cast<int64_t>(val.Type));
                        const auto comp = [&](size_t idx) { return idx < val.Components.size() ? val.Components[idx] : 0.0f; };
                        out.Properties[base + ".Value"] = PropertyValue::FromVec4({ comp(0), comp(1), comp(2), comp(3) });
                    }
                    out.Properties["GraphOverrides.__Order"] = PropertyValue::FromStringList(std::move(names));
                }
                return true;
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 3. DirectionalLightComponent
        RegisterSimpleTreeCodec<DirectionalLightComponent>(
            codecs, "DirectionalLightComponent",
            [](const ComponentWriteContext&, const DirectionalLightComponent& c, ComponentPropertyTree& out) {
                out.Properties["Color"] = PropertyValue::FromVec3(c.Color);
                out.Properties["Intensity"] = PropertyValue::FromFloat(c.Intensity);
                out.Properties["AmbientIntensity"] = PropertyValue::FromFloat(c.AmbientIntensity);
                out.Properties["Azimuth"] = PropertyValue::FromFloat(c.Azimuth);
                out.Properties["Elevation"] = PropertyValue::FromFloat(c.Elevation);
                out.Properties["CastShadows"] = PropertyValue::FromBool(c.CastShadows);
                out.Properties["ShadowOrthoSize"] = PropertyValue::FromFloat(c.ShadowOrthoSize);
                out.Properties["ShadowBias"] = PropertyValue::FromFloat(c.ShadowBias);
                out.Properties["ShadowSlopeBias"] = PropertyValue::FromFloat(c.ShadowSlopeBias);
                out.Properties["ShadowNormalBias"] = PropertyValue::FromFloat(c.ShadowNormalBias);
                out.Properties["ShadowFilterRadius"] = PropertyValue::FromFloat(c.ShadowFilterRadius);
                out.Properties["ShadowQuality"] = PropertyValue::FromInt(c.ShadowQuality);
                out.Properties["CascadeSplitLambda"] = PropertyValue::FromFloat(c.CascadeSplitLambda);
                out.Properties["MaxShadowDistance"] = PropertyValue::FromFloat(c.MaxShadowDistance);
                out.Properties["Exposure"] = PropertyValue::FromFloat(c.Exposure);
                out.Properties["ToneMappingMode"] = PropertyValue::FromInt(c.ToneMappingMode);
                out.Properties["Gamma"] = PropertyValue::FromFloat(c.Gamma);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, DirectionalLightComponent& c) {
                if (const auto* p = FindProp(tree, "Color")) c.Color = p->AsVec3(c.Color);
                if (const auto* p = FindProp(tree, "Intensity")) c.Intensity = p->AsFloat(c.Intensity);
                if (const auto* p = FindProp(tree, "AmbientIntensity")) c.AmbientIntensity = p->AsFloat(c.AmbientIntensity);
                if (const auto* p = FindProp(tree, "Azimuth")) c.Azimuth = p->AsFloat(c.Azimuth);
                if (const auto* p = FindProp(tree, "Elevation")) c.Elevation = p->AsFloat(c.Elevation);
                if (const auto* p = FindProp(tree, "CastShadows")) c.CastShadows = p->AsBool(c.CastShadows);
                if (const auto* p = FindProp(tree, "ShadowOrthoSize")) c.ShadowOrthoSize = p->AsFloat(c.ShadowOrthoSize);
                if (const auto* p = FindProp(tree, "ShadowBias")) c.ShadowBias = p->AsFloat(c.ShadowBias);
                if (const auto* p = FindProp(tree, "ShadowSlopeBias")) c.ShadowSlopeBias = p->AsFloat(c.ShadowSlopeBias);
                if (const auto* p = FindProp(tree, "ShadowNormalBias")) c.ShadowNormalBias = p->AsFloat(c.ShadowNormalBias);
                if (const auto* p = FindProp(tree, "ShadowFilterRadius")) c.ShadowFilterRadius = p->AsFloat(c.ShadowFilterRadius);
                if (const auto* p = FindProp(tree, "ShadowQuality")) c.ShadowQuality = static_cast<int>(p->AsInt(c.ShadowQuality));
                if (const auto* p = FindProp(tree, "CascadeSplitLambda")) c.CascadeSplitLambda = p->AsFloat(c.CascadeSplitLambda);
                if (const auto* p = FindProp(tree, "MaxShadowDistance")) c.MaxShadowDistance = p->AsFloat(c.MaxShadowDistance);
                if (const auto* p = FindProp(tree, "Exposure")) c.Exposure = p->AsFloat(c.Exposure);
                if (const auto* p = FindProp(tree, "ToneMappingMode")) c.ToneMappingMode = static_cast<int>(p->AsInt(c.ToneMappingMode));
                if (const auto* p = FindProp(tree, "Gamma")) c.Gamma = p->AsFloat(c.Gamma);
            },
            [](const DirectionalLightComponent& c, std::ostream& out) { WriteDirectionalLightComponent(out, c); },
            [](const std::string& trimmed, DirectionalLightComponent& c) { ReadDirectionalLightComponentLine(trimmed, c); });

        // 4. PointLightComponent
        {
            auto cb = MakeBaseCallbacks<PointLightComponent>("PointLightComponent");
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& plc = ctx.Registry.get<PointLightComponent>(ctx.Entity);
                out.Properties["Color"] = PropertyValue::FromVec3(plc.Color);
                out.Properties["Intensity"] = PropertyValue::FromFloat(plc.Intensity);
                out.Properties["Radius"] = PropertyValue::FromFloat(plc.Radius);
                out.Properties["Falloff"] = PropertyValue::FromFloat(plc.Falloff);
                WriteLocalShadowProps(out, plc.Shadows);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& plc = EnsureComp<PointLightComponent>(ctx.Registry, ctx.Entity);
                if (const auto* p = FindProp(tree, "Color")) plc.Color = p->AsVec3(plc.Color);
                if (const auto* p = FindProp(tree, "Intensity")) plc.Intensity = p->AsFloat(plc.Intensity);
                if (const auto* p = FindProp(tree, "Radius")) plc.Radius = p->AsFloat(plc.Radius);
                if (const auto* p = FindProp(tree, "Falloff")) plc.Falloff = p->AsFloat(plc.Falloff);
                ReadLocalShadowProps(tree, plc.Shadows);
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                out << "    PointLightComponent:\n";
                const auto* c = FindProp(tree, "Color");
                const auto* i = FindProp(tree, "Intensity");
                const auto* r = FindProp(tree, "Radius");
                const auto* f = FindProp(tree, "Falloff");
                CodecYaml::WriteVec3(out, "Color", c ? c->AsVec3(glm::vec3(1.0f)) : glm::vec3(1.0f));
                out << "      Intensity: " << (i ? i->AsFloat(1.0f) : 1.0f) << "\n";
                out << "      Radius: " << (r ? r->AsFloat(10.0f) : 10.0f) << "\n";
                out << "      Falloff: " << (f ? f->AsFloat(1.0f) : 1.0f) << "\n";
                WriteLocalShadowYamlFromTree(out, tree);
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "PointLightComponent";
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty()) continue;
                    ReadLocalShadowYaml(trimmed, out);
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) continue;
                    glm::vec3 v3{ 1.0f };
                    try {
                        if (k == "Color" && CodecYaml::ParseVec3(v, v3)) out.Properties[k] = PropertyValue::FromVec3(v3);
                        else if (k == "Intensity" || k == "Radius" || k == "Falloff") out.Properties[k] = PropertyValue::FromFloat(std::stof(v));
                    } catch (...) {}
                }
                return true;
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 5. SpotLightComponent
        {
            auto cb = MakeBaseCallbacks<SpotLightComponent>("SpotLightComponent");
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& slc = ctx.Registry.get<SpotLightComponent>(ctx.Entity);
                out.Properties["Enabled"] = PropertyValue::FromBool(slc.Enabled);
                out.Properties["Color"] = PropertyValue::FromVec3(slc.Color);
                out.Properties["Intensity"] = PropertyValue::FromFloat(slc.Intensity);
                out.Properties["Range"] = PropertyValue::FromFloat(slc.Range);
                out.Properties["InnerConeAngle"] = PropertyValue::FromFloat(slc.InnerConeAngle);
                out.Properties["OuterConeAngle"] = PropertyValue::FromFloat(slc.OuterConeAngle);
                WriteLocalShadowProps(out, slc.Shadows);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& slc = EnsureComp<SpotLightComponent>(ctx.Registry, ctx.Entity);
                if (const auto* p = FindProp(tree, "Enabled")) slc.Enabled = p->AsBool(slc.Enabled);
                if (const auto* p = FindProp(tree, "Color")) slc.Color = p->AsVec3(slc.Color);
                if (const auto* p = FindProp(tree, "Intensity")) slc.Intensity = p->AsFloat(slc.Intensity);
                if (const auto* p = FindProp(tree, "Range")) slc.Range = p->AsFloat(slc.Range);
                if (const auto* p = FindProp(tree, "InnerConeAngle")) slc.InnerConeAngle = p->AsFloat(slc.InnerConeAngle);
                if (const auto* p = FindProp(tree, "OuterConeAngle")) slc.OuterConeAngle = p->AsFloat(slc.OuterConeAngle);
                ReadLocalShadowProps(tree, slc.Shadows);
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                const auto* en = FindProp(tree, "Enabled");
                const auto* c = FindProp(tree, "Color");
                const auto* i = FindProp(tree, "Intensity");
                const auto* r = FindProp(tree, "Range");
                const auto* ic = FindProp(tree, "InnerConeAngle");
                const auto* oc = FindProp(tree, "OuterConeAngle");
                out << "    SpotLightComponent:\n";
                out << "      Enabled: " << ((en ? en->AsBool(true) : true) ? "true" : "false") << "\n";
                CodecYaml::WriteVec3(out, "Color", c ? c->AsVec3(glm::vec3(1.0f, 0.98f, 0.92f)) : glm::vec3(1.0f, 0.98f, 0.92f));
                out << "      Intensity: " << (i ? i->AsFloat(8.0f) : 8.0f) << "\n";
                out << "      Range: " << (r ? r->AsFloat(35.0f) : 35.0f) << "\n";
                out << "      InnerConeAngle: " << (ic ? ic->AsFloat(18.0f) : 18.0f) << "\n";
                out << "      OuterConeAngle: " << (oc ? oc->AsFloat(32.0f) : 32.0f) << "\n";
                WriteLocalShadowYamlFromTree(out, tree);
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "SpotLightComponent";
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty()) continue;
                    ReadLocalShadowYaml(trimmed, out);
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) continue;
                    bool b = false;
                    glm::vec3 v3{ 1.0f };
                    try {
                        if (k == "Enabled" && CodecYaml::ParseBool(v, b)) out.Properties[k] = PropertyValue::FromBool(b);
                        else if (k == "Color" && CodecYaml::ParseVec3(v, v3)) out.Properties[k] = PropertyValue::FromVec3(v3);
                        else if (k == "Intensity" || k == "Range" || k == "InnerConeAngle" || k == "OuterConeAngle") {
                            out.Properties[k] = PropertyValue::FromFloat(std::stof(v));
                        }
                    } catch (...) {}
                }
                return true;
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 6. ReflectionProbeComponent
        RegisterSimpleTreeCodec<ReflectionProbeComponent>(
            codecs, "ReflectionProbeComponent",
            [](const ComponentWriteContext&, const ReflectionProbeComponent& c, ComponentPropertyTree& out) {
                out.Properties["Enabled"] = PropertyValue::FromBool(c.Enabled);
                out.Properties["Shape"] = PropertyValue::FromString(c.Shape == ProbeShape::Sphere ? "Sphere" : "Box");
                out.Properties["BoxExtents"] = PropertyValue::FromVec3(c.BoxExtents);
                out.Properties["Radius"] = PropertyValue::FromFloat(c.Radius);
                out.Properties["BoxOffset"] = PropertyValue::FromVec3(c.BoxOffset);
                out.Properties["Intensity"] = PropertyValue::FromFloat(c.Intensity);
                out.Properties["CubemapPath"] = PropertyValue::FromString(c.CubemapPath);
                out.Properties["ParallaxCorrected"] = PropertyValue::FromBool(c.ParallaxCorrected);
                out.Properties["DynamicCapture"] = PropertyValue::FromBool(c.DynamicCapture);
                out.Properties["CaptureResolution"] = PropertyValue::FromUInt64(c.CaptureResolution);
                out.Properties["CaptureShadows"] = PropertyValue::FromBool(c.CaptureShadows);
                out.Properties["CaptureNearPlane"] = PropertyValue::FromFloat(c.CaptureNearPlane);
                out.Properties["CaptureFarPlane"] = PropertyValue::FromFloat(c.CaptureFarPlane);
                out.Properties["CaptureMode"] = PropertyValue::FromString(ReflectionProbeCaptureModeToString(c.CaptureMode));
                out.Properties["StorageMode"] = PropertyValue::FromString(ReflectionProbeStorageModeToString(c.StorageMode));
                out.Properties["BlendDistance"] = PropertyValue::FromFloat(c.BlendDistance);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, ReflectionProbeComponent& c) {
                if (const auto* p = FindProp(tree, "Enabled")) c.Enabled = p->AsBool(c.Enabled);
                if (const auto* p = FindProp(tree, "Shape")) c.Shape = (p->AsString() == "Sphere" || p->AsString() == "1") ? ProbeShape::Sphere : ProbeShape::Box;
                if (const auto* p = FindProp(tree, "BoxExtents")) {
                    const glm::vec3 v = p->AsVec3(c.BoxExtents);
                    if (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)) c.BoxExtents = glm::max(v, glm::vec3(0.01f));
                }
                if (const auto* p = FindProp(tree, "Radius")) {
                    const float v = p->AsFloat(c.Radius);
                    if (std::isfinite(v)) c.Radius = std::max(0.01f, v);
                }
                if (const auto* p = FindProp(tree, "BoxOffset")) {
                    const glm::vec3 v = p->AsVec3(c.BoxOffset);
                    if (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)) c.BoxOffset = v;
                }
                if (const auto* p = FindProp(tree, "Intensity")) {
                    const float v = p->AsFloat(c.Intensity);
                    if (std::isfinite(v)) c.Intensity = std::clamp(v, 0.0f, 10.0f);
                }
                if (const auto* p = FindProp(tree, "CubemapPath")) c.CubemapPath = p->AsString();
                if (const auto* p = FindProp(tree, "ParallaxCorrected")) c.ParallaxCorrected = p->AsBool(c.ParallaxCorrected);
                if (const auto* p = FindProp(tree, "DynamicCapture")) c.DynamicCapture = p->AsBool(c.DynamicCapture);
                if (const auto* p = FindProp(tree, "CaptureResolution")) c.CaptureResolution = static_cast<uint32_t>(std::clamp<uint64_t>(p->AsUInt64(c.CaptureResolution), 32ull, 512ull));
                if (const auto* p = FindProp(tree, "CaptureShadows")) c.CaptureShadows = p->AsBool(c.CaptureShadows);
                if (const auto* p = FindProp(tree, "CaptureNearPlane")) {
                    const float v = p->AsFloat(c.CaptureNearPlane);
                    if (std::isfinite(v)) c.CaptureNearPlane = std::max(0.01f, v);
                }
                if (const auto* p = FindProp(tree, "CaptureFarPlane")) {
                    const float v = p->AsFloat(c.CaptureFarPlane);
                    if (std::isfinite(v)) c.CaptureFarPlane = std::max(0.1f, v);
                }
                if (const auto* p = FindProp(tree, "CaptureMode")) c.CaptureMode = StringToReflectionProbeCaptureMode(p->AsString());
                if (const auto* p = FindProp(tree, "StorageMode")) c.StorageMode = StringToReflectionProbeStorageMode(p->AsString());
                if (const auto* p = FindProp(tree, "BlendDistance")) {
                    const float v = p->AsFloat(c.BlendDistance);
                    if (std::isfinite(v)) c.BlendDistance = std::max(0.0f, v);
                }
            },
            [](const ReflectionProbeComponent& c, std::ostream& out) { WriteReflectionProbeComponent(out, c); },
            [](const std::string& trimmed, ReflectionProbeComponent& c) { ReadReflectionProbeComponentLine(trimmed, c); });

        // 7. PlanarReflectionComponent
        RegisterSimpleTreeCodec<PlanarReflectionComponent>(
            codecs, "PlanarReflectionComponent",
            [](const ComponentWriteContext&, const PlanarReflectionComponent& c, ComponentPropertyTree& out) {
                out.Properties["Enabled"] = PropertyValue::FromBool(c.Enabled);
                out.Properties["HalfExtents"] = PropertyValue::FromVec2(c.HalfExtents);
                out.Properties["ResolutionScale"] = PropertyValue::FromFloat(c.ResolutionScale);
                out.Properties["ClipPlaneOffset"] = PropertyValue::FromFloat(c.ClipPlaneOffset);
                out.Properties["EdgeFadeDistance"] = PropertyValue::FromFloat(c.EdgeFadeDistance);
                out.Properties["MaxRoughness"] = PropertyValue::FromFloat(c.MaxRoughness);
                out.Properties["Intensity"] = PropertyValue::FromFloat(c.Intensity);
                out.Properties["CaptureNearPlane"] = PropertyValue::FromFloat(c.CaptureNearPlane);
                out.Properties["CaptureFarPlane"] = PropertyValue::FromFloat(c.CaptureFarPlane);
                out.Properties["CaptureShadows"] = PropertyValue::FromBool(c.CaptureShadows);
                out.Properties["CaptureSkybox"] = PropertyValue::FromBool(c.CaptureSkybox);
                out.Properties["ClipToExtents"] = PropertyValue::FromBool(c.ClipToExtents);
                out.Properties["CaptureMode"] = PropertyValue::FromString(PlanarReflectionCaptureModeToString(c.CaptureMode));
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, PlanarReflectionComponent& c) {
                if (const auto* p = FindProp(tree, "Enabled")) c.Enabled = p->AsBool(c.Enabled);
                if (const auto* p = FindProp(tree, "HalfExtents")) {
                    const glm::vec2 v = p->AsVec2(c.HalfExtents);
                    if (std::isfinite(v.x) && std::isfinite(v.y)) c.HalfExtents = glm::max(v, glm::vec2(0.01f));
                }
                if (const auto* p = FindProp(tree, "ResolutionScale")) {
                    const float v = p->AsFloat(c.ResolutionScale);
                    if (std::isfinite(v)) c.ResolutionScale = std::clamp(v, 0.25f, 1.0f);
                }
                if (const auto* p = FindProp(tree, "ClipPlaneOffset")) {
                    const float v = p->AsFloat(c.ClipPlaneOffset);
                    if (std::isfinite(v)) c.ClipPlaneOffset = v;
                }
                if (const auto* p = FindProp(tree, "EdgeFadeDistance")) {
                    const float v = p->AsFloat(c.EdgeFadeDistance);
                    if (std::isfinite(v)) c.EdgeFadeDistance = std::max(0.0f, v);
                }
                if (const auto* p = FindProp(tree, "MaxRoughness")) {
                    const float v = p->AsFloat(c.MaxRoughness);
                    if (std::isfinite(v)) c.MaxRoughness = std::clamp(v, 0.02f, 1.0f);
                }
                if (const auto* p = FindProp(tree, "Intensity")) {
                    const float v = p->AsFloat(c.Intensity);
                    if (std::isfinite(v)) c.Intensity = std::clamp(v, 0.0f, 10.0f);
                }
                if (const auto* p = FindProp(tree, "CaptureNearPlane")) {
                    const float v = p->AsFloat(c.CaptureNearPlane);
                    if (std::isfinite(v)) c.CaptureNearPlane = std::max(0.01f, v);
                }
                if (const auto* p = FindProp(tree, "CaptureFarPlane")) {
                    const float v = p->AsFloat(c.CaptureFarPlane);
                    if (std::isfinite(v)) c.CaptureFarPlane = std::max(0.1f, v);
                }
                if (const auto* p = FindProp(tree, "CaptureShadows")) c.CaptureShadows = p->AsBool(c.CaptureShadows);
                if (const auto* p = FindProp(tree, "CaptureSkybox")) c.CaptureSkybox = p->AsBool(c.CaptureSkybox);
                if (const auto* p = FindProp(tree, "ClipToExtents")) c.ClipToExtents = p->AsBool(c.ClipToExtents);
                if (const auto* p = FindProp(tree, "CaptureMode")) c.CaptureMode = StringToPlanarReflectionCaptureMode(p->AsString());
            },
            [](const PlanarReflectionComponent& c, std::ostream& out) { WritePlanarReflectionComponent(out, c); },
            [](const std::string& trimmed, PlanarReflectionComponent& c) { ReadPlanarReflectionComponentLine(trimmed, c); });

        // 7b. DecalVolumeComponent
        RegisterSimpleTreeCodec<DecalVolumeComponent>(
            codecs, "DecalVolumeComponent",
            [](const ComponentWriteContext& ctx, const DecalVolumeComponent& c, ComponentPropertyTree& out) {
                uint64_t handleVal = static_cast<uint64_t>(c.MaterialHandle);
                if (handleVal == 0 && !c.MaterialPath.empty() && ctx.IncludeRuntimeQueries) {
                    handleVal = static_cast<uint64_t>(AssetManager::GetAssetUUID(FileSystem::ResolveAssetPath(PathFromUtf8(c.MaterialPath))));
                }
                out.Properties["Enabled"] = PropertyValue::FromBool(c.Enabled);
                out.Properties["MaterialHandle"] = PropertyValue::FromUInt64(handleVal);
                out.Properties["MaterialPath"] = PropertyValue::FromString(c.MaterialPath);
                out.Properties["BoxExtents"] = PropertyValue::FromVec3(c.BoxExtents);
                out.Properties["Priority"] = PropertyValue::FromInt(c.Priority);
                out.Properties["SortOrder"] = PropertyValue::FromInt(c.SortOrder);
                out.Properties["LayerMask"] = PropertyValue::FromUInt64(static_cast<uint64_t>(c.LayerMask));
                out.Properties["ChannelMask"] = PropertyValue::FromString(DecalChannelMaskToString(c.ChannelMask));
                out.Properties["NormalBlendMode"] = PropertyValue::FromString(DecalNormalBlendModeToString(c.NormalBlendMode));
                out.Properties["FadeDistance"] = PropertyValue::FromFloat(c.FadeDistance);
                out.Properties["FadeRange"] = PropertyValue::FromFloat(c.FadeRange);
                out.Properties["AngleFadeStart"] = PropertyValue::FromFloat(c.AngleFadeStart);
                out.Properties["AngleFadeEnd"] = PropertyValue::FromFloat(c.AngleFadeEnd);
                out.Properties["TintColor"] = PropertyValue::FromVec4(c.TintColor);
                out.Properties["Opacity"] = PropertyValue::FromFloat(c.Opacity);
                out.Properties["RoughnessOverride"] = PropertyValue::FromFloat(c.RoughnessOverride);
                out.Properties["MetallicOverride"] = PropertyValue::FromFloat(c.MetallicOverride);
                out.Properties["NormalStrength"] = PropertyValue::FromFloat(c.NormalStrength);
                out.Properties["UVScale"] = PropertyValue::FromVec2(c.UVScale);
                out.Properties["UVOffset"] = PropertyValue::FromVec2(c.UVOffset);
                out.Properties["AffectStaticMeshes"] = PropertyValue::FromBool(c.AffectStaticMeshes);
                out.Properties["AffectSkeletalMeshes"] = PropertyValue::FromBool(c.AffectSkeletalMeshes);
                out.Properties["EditorOnly"] = PropertyValue::FromBool(c.EditorOnly);
            },
            [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree, DecalVolumeComponent& c) {
                if (const auto* p = FindProp(tree, "Enabled")) c.Enabled = p->AsBool(c.Enabled);
                if (const auto* p = FindProp(tree, "MaterialHandle")) c.MaterialHandle = UUID(p->AsUInt64(0));
                if (const auto* p = FindProp(tree, "MaterialPath")) c.MaterialPath = p->AsString();
                if (const auto* p = FindProp(tree, "BoxExtents")) c.BoxExtents = p->AsVec3(c.BoxExtents);
                if (const auto* p = FindProp(tree, "Priority")) c.Priority = static_cast<int32_t>(p->AsInt(c.Priority));
                if (const auto* p = FindProp(tree, "SortOrder")) c.SortOrder = static_cast<int32_t>(p->AsInt(c.SortOrder));
                if (const auto* p = FindProp(tree, "LayerMask")) c.LayerMask = static_cast<uint32_t>(p->AsUInt64(c.LayerMask));
                if (const auto* p = FindProp(tree, "ChannelMask")) c.ChannelMask = StringToDecalChannelMask(p->AsString());
                if (const auto* p = FindProp(tree, "NormalBlendMode")) c.NormalBlendMode = StringToDecalNormalBlendMode(p->AsString());
                if (const auto* p = FindProp(tree, "FadeDistance")) c.FadeDistance = p->AsFloat(c.FadeDistance);
                if (const auto* p = FindProp(tree, "FadeRange")) c.FadeRange = p->AsFloat(c.FadeRange);
                if (const auto* p = FindProp(tree, "AngleFadeStart")) c.AngleFadeStart = p->AsFloat(c.AngleFadeStart);
                if (const auto* p = FindProp(tree, "AngleFadeEnd")) c.AngleFadeEnd = p->AsFloat(c.AngleFadeEnd);
                if (const auto* p = FindProp(tree, "TintColor")) c.TintColor = p->AsVec4(c.TintColor);
                if (const auto* p = FindProp(tree, "Opacity")) c.Opacity = p->AsFloat(c.Opacity);
                if (const auto* p = FindProp(tree, "RoughnessOverride")) c.RoughnessOverride = p->AsFloat(c.RoughnessOverride);
                if (const auto* p = FindProp(tree, "MetallicOverride")) c.MetallicOverride = p->AsFloat(c.MetallicOverride);
                if (const auto* p = FindProp(tree, "NormalStrength")) c.NormalStrength = p->AsFloat(c.NormalStrength);
                if (const auto* p = FindProp(tree, "UVScale")) c.UVScale = p->AsVec2(c.UVScale);
                if (const auto* p = FindProp(tree, "UVOffset")) c.UVOffset = p->AsVec2(c.UVOffset);
                if (const auto* p = FindProp(tree, "AffectStaticMeshes")) c.AffectStaticMeshes = p->AsBool(c.AffectStaticMeshes);
                if (const auto* p = FindProp(tree, "AffectSkeletalMeshes")) c.AffectSkeletalMeshes = p->AsBool(c.AffectSkeletalMeshes);
                if (const auto* p = FindProp(tree, "EditorOnly")) c.EditorOnly = p->AsBool(c.EditorOnly);
                if (ctx.ResolveResources && c.MaterialHandle != 0) {
                    AssetManager::TrackReferencedAsset(c.MaterialHandle, c.MaterialPath);
                    const auto resolved = AssetManager::GetRelativeAssetPath(c.MaterialHandle);
                    if (!resolved.empty()) {
                        c.MaterialPath = resolved.generic_string();
                    }
                }
                SanitizeDecalVolumeComponent(c);
            },
            [](const DecalVolumeComponent& c, std::ostream& out) {
                WriteDecalVolumeComponent(c, out, static_cast<uint64_t>(c.MaterialHandle));
            },
            [](const std::string& trimmed, DecalVolumeComponent& c) { ReadDecalVolumeComponentLine(trimmed, c); });

        // 8. RectLightComponent
        RegisterSimpleTreeCodec<RectLightComponent>(
            codecs, "RectLightComponent",
            [](const ComponentWriteContext&, const RectLightComponent& c, ComponentPropertyTree& out) {
                out.Properties["Enabled"] = PropertyValue::FromBool(c.Enabled);
                out.Properties["Shape"] = PropertyValue::FromString(c.Shape == AreaLightShape::Disk ? "Disk" : "Rectangle");
                out.Properties["ShadowPolicy"] = PropertyValue::FromInt(static_cast<int64_t>(c.ShadowPolicy));
                out.Properties["Color"] = PropertyValue::FromVec3(c.Color);
                out.Properties["Intensity"] = PropertyValue::FromFloat(c.Intensity);
                out.Properties["Width"] = PropertyValue::FromFloat(c.Width);
                out.Properties["Height"] = PropertyValue::FromFloat(c.Height);
                out.Properties["Range"] = PropertyValue::FromFloat(c.Range);
                out.Properties["TwoSided"] = PropertyValue::FromBool(c.TwoSided);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, RectLightComponent& c) {
                if (const auto* p = FindProp(tree, "Enabled")) c.Enabled = p->AsBool(c.Enabled);
                if (const auto* p = FindProp(tree, "Shape")) c.Shape = (p->AsString() == "Disk" || p->AsString() == "1") ? AreaLightShape::Disk : AreaLightShape::Rectangle;
                if (const auto* p = FindProp(tree, "ShadowPolicy")) c.ShadowPolicy = AreaLightShadowPolicy::UnshadowedAnalyticLTC;
                if (const auto* p = FindProp(tree, "Color")) c.Color = p->AsVec3(c.Color);
                if (const auto* p = FindProp(tree, "Intensity")) { const float v = p->AsFloat(c.Intensity); if (std::isfinite(v)) c.Intensity = std::max(0.0f, v); }
                if (const auto* p = FindProp(tree, "Width")) { const float v = p->AsFloat(c.Width); if (std::isfinite(v)) c.Width = std::max(0.01f, v); }
                if (const auto* p = FindProp(tree, "Height")) { const float v = p->AsFloat(c.Height); if (std::isfinite(v)) c.Height = std::max(0.01f, v); }
                if (const auto* p = FindProp(tree, "Range")) { const float v = p->AsFloat(c.Range); if (std::isfinite(v)) c.Range = std::max(0.0f, v); }
                if (const auto* p = FindProp(tree, "TwoSided")) c.TwoSided = p->AsBool(c.TwoSided);
            },
            [](const RectLightComponent& c, std::ostream& out) { WriteRectLightComponent(out, c); },
            [](const std::string& trimmed, RectLightComponent& c) { ReadRectLightComponentLine(trimmed, c); });

        // 9. VolumetricFogComponent
        RegisterSimpleTreeCodec<VolumetricFogComponent>(
            codecs, "VolumetricFogComponent",
            [](const ComponentWriteContext&, const VolumetricFogComponent& c, ComponentPropertyTree& out) {
                out.Properties["Enabled"] = PropertyValue::FromBool(c.Enabled);
                out.Properties["Density"] = PropertyValue::FromFloat(c.Density);
                out.Properties["HeightFalloff"] = PropertyValue::FromFloat(c.HeightFalloff);
                out.Properties["ScatteringAsymmetry"] = PropertyValue::FromFloat(c.ScatteringAsymmetry);
                out.Properties["Color"] = PropertyValue::FromVec3(c.Color);
                out.Properties["MaxDistance"] = PropertyValue::FromFloat(c.MaxDistance);
                out.Properties["Intensity"] = PropertyValue::FromFloat(c.Intensity);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, VolumetricFogComponent& c) {
                if (const auto* p = FindProp(tree, "Enabled")) c.Enabled = p->AsBool(c.Enabled);
                if (const auto* p = FindProp(tree, "Density")) { const float v = p->AsFloat(c.Density); if (std::isfinite(v)) c.Density = std::max(0.0f, v); }
                if (const auto* p = FindProp(tree, "HeightFalloff")) { const float v = p->AsFloat(c.HeightFalloff); if (std::isfinite(v)) c.HeightFalloff = std::max(0.0f, v); }
                if (const auto* p = FindProp(tree, "ScatteringAsymmetry")) { const float v = p->AsFloat(c.ScatteringAsymmetry); if (std::isfinite(v)) c.ScatteringAsymmetry = std::clamp(v, -0.95f, 0.95f); }
                if (const auto* p = FindProp(tree, "Color")) {
                    const glm::vec3 v = p->AsVec3(c.Color);
                    if (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)) c.Color = glm::clamp(v, glm::vec3(0.0f), glm::vec3(1.0f));
                }
                if (const auto* p = FindProp(tree, "MaxDistance")) { const float v = p->AsFloat(c.MaxDistance); if (std::isfinite(v)) c.MaxDistance = v; }
                if (const auto* p = FindProp(tree, "Intensity")) { const float v = p->AsFloat(c.Intensity); if (std::isfinite(v)) c.Intensity = std::max(0.0f, v); }
            },
            [](const VolumetricFogComponent& c, std::ostream& out) { WriteVolumetricFogComponent(out, c); },
            [](const std::string& trimmed, VolumetricFogComponent& c) { ReadVolumetricFogComponentLine(trimmed, c); });

        // 10. DDGIProbeGridComponent
        RegisterSimpleTreeCodec<DDGIProbeGridComponent>(
            codecs, "DDGIProbeGridComponent",
            [](const ComponentWriteContext&, const DDGIProbeGridComponent& c, ComponentPropertyTree& out) {
                out.Properties["Enabled"] = PropertyValue::FromBool(c.Enabled);
                out.Properties["GridDimensions"] = PropertyValue::FromIVec3(c.GridDimensions);
                out.Properties["GridSpacing"] = PropertyValue::FromVec3(c.GridSpacing);
                out.Properties["GridOrigin"] = PropertyValue::FromVec3(c.GridOrigin);
                out.Properties["EnergyMultiplier"] = PropertyValue::FromFloat(c.EnergyMultiplier);
                out.Properties["RaysPerProbe"] = PropertyValue::FromInt(c.RaysPerProbe);
                out.Properties["UpdateFraction"] = PropertyValue::FromFloat(c.UpdateFraction);
                out.Properties["MaxProbesPerFrame"] = PropertyValue::FromInt(c.MaxProbesPerFrame);
                out.Properties["Hysteresis"] = PropertyValue::FromFloat(c.Hysteresis);
                out.Properties["ViewBias"] = PropertyValue::FromFloat(c.ViewBias);
                out.Properties["NormalBias"] = PropertyValue::FromFloat(c.NormalBias);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, DDGIProbeGridComponent& c) {
                if (const auto* p = FindProp(tree, "Enabled")) c.Enabled = p->AsBool(c.Enabled);
                if (const auto* p = FindProp(tree, "GridDimensions")) c.GridDimensions = p->AsIVec3(c.GridDimensions);
                if (const auto* p = FindProp(tree, "GridSpacing")) c.GridSpacing = p->AsVec3(c.GridSpacing);
                if (const auto* p = FindProp(tree, "GridOrigin")) c.GridOrigin = p->AsVec3(c.GridOrigin);
                if (const auto* p = FindProp(tree, "EnergyMultiplier")) c.EnergyMultiplier = p->AsFloat(c.EnergyMultiplier);
                if (const auto* p = FindProp(tree, "RaysPerProbe")) c.RaysPerProbe = static_cast<int>(p->AsInt(c.RaysPerProbe));
                if (const auto* p = FindProp(tree, "UpdateFraction")) c.UpdateFraction = p->AsFloat(c.UpdateFraction);
                if (const auto* p = FindProp(tree, "MaxProbesPerFrame")) c.MaxProbesPerFrame = static_cast<int>(p->AsInt(c.MaxProbesPerFrame));
                if (const auto* p = FindProp(tree, "Hysteresis")) c.Hysteresis = p->AsFloat(c.Hysteresis);
                if (const auto* p = FindProp(tree, "ViewBias")) c.ViewBias = p->AsFloat(c.ViewBias);
                if (const auto* p = FindProp(tree, "NormalBias")) c.NormalBias = p->AsFloat(c.NormalBias);
            },
            [](const DDGIProbeGridComponent& c, std::ostream& out) { WriteDDGIProbeGridComponent(out, c); },
            [](const std::string& trimmed, DDGIProbeGridComponent& c) { ReadDDGIProbeGridComponentLine(trimmed, c); });

        // 11. SkyboxComponent
        RegisterSimpleTreeCodec<SkyboxComponent>(
            codecs, "SkyboxComponent",
            [](const ComponentWriteContext&, const SkyboxComponent& c, ComponentPropertyTree& out) {
                out.Properties["Enabled"] = PropertyValue::FromBool(c.Enabled);
                out.Properties["EnvironmentLighting"] = PropertyValue::FromBool(c.EnvironmentLighting);
                out.Properties["SkyboxType"] = PropertyValue::FromInt(static_cast<int64_t>(c.Type));
                out.Properties["HDRPath"] = PropertyValue::FromString(c.HDRPath);
                out.Properties["Intensity"] = PropertyValue::FromFloat(c.Intensity);
                out.Properties["Exposure"] = PropertyValue::FromFloat(c.Exposure);
                out.Properties["EnvironmentRotation"] = PropertyValue::FromFloat(c.EnvironmentRotation);
                out.Properties["ZenithColor"] = PropertyValue::FromVec3(c.ZenithColor);
                out.Properties["HorizonColor"] = PropertyValue::FromVec3(c.HorizonColor);
                out.Properties["GroundColor"] = PropertyValue::FromVec3(c.GroundColor);
                out.Properties["SunSize"] = PropertyValue::FromFloat(c.SunSize);
                out.Properties["SunGlow"] = PropertyValue::FromFloat(c.SunGlow);
                out.Properties["Turbidity"] = PropertyValue::FromFloat(c.Turbidity);
                out.Properties["SyncWithSun"] = PropertyValue::FromBool(c.SyncWithSun);
                out.Properties["CustomAzimuth"] = PropertyValue::FromFloat(c.CustomAzimuth);
                out.Properties["CustomElevation"] = PropertyValue::FromFloat(c.CustomElevation);
                out.Properties["HemisphereAmbient"] = PropertyValue::FromBool(c.HemisphereAmbient);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, SkyboxComponent& c) {
                if (const auto* p = FindProp(tree, "Enabled")) c.Enabled = p->AsBool(c.Enabled);
                if (const auto* p = FindProp(tree, "EnvironmentLighting")) c.EnvironmentLighting = p->AsBool(c.EnvironmentLighting);
                if (const auto* p = FindProp(tree, "SkyboxType")) c.Type = static_cast<SkyboxType>(p->AsInt(static_cast<int64_t>(c.Type)));
                if (const auto* p = FindProp(tree, "HDRPath")) c.HDRPath = p->AsString();
                if (const auto* p = FindProp(tree, "Intensity")) c.Intensity = p->AsFloat(c.Intensity);
                if (const auto* p = FindProp(tree, "Exposure")) c.Exposure = p->AsFloat(c.Exposure);
                if (const auto* p = FindProp(tree, "EnvironmentRotation")) c.EnvironmentRotation = p->AsFloat(c.EnvironmentRotation);
                if (const auto* p = FindProp(tree, "ZenithColor")) c.ZenithColor = p->AsVec3(c.ZenithColor);
                if (const auto* p = FindProp(tree, "HorizonColor")) c.HorizonColor = p->AsVec3(c.HorizonColor);
                if (const auto* p = FindProp(tree, "GroundColor")) c.GroundColor = p->AsVec3(c.GroundColor);
                if (const auto* p = FindProp(tree, "SunSize")) c.SunSize = p->AsFloat(c.SunSize);
                if (const auto* p = FindProp(tree, "SunGlow")) c.SunGlow = p->AsFloat(c.SunGlow);
                if (const auto* p = FindProp(tree, "Turbidity")) c.Turbidity = p->AsFloat(c.Turbidity);
                if (const auto* p = FindProp(tree, "SyncWithSun")) c.SyncWithSun = p->AsBool(c.SyncWithSun);
                if (const auto* p = FindProp(tree, "CustomAzimuth")) c.CustomAzimuth = p->AsFloat(c.CustomAzimuth);
                if (const auto* p = FindProp(tree, "CustomElevation")) c.CustomElevation = p->AsFloat(c.CustomElevation);
                if (const auto* p = FindProp(tree, "HemisphereAmbient")) c.HemisphereAmbient = p->AsBool(c.HemisphereAmbient);
            },
            [](const SkyboxComponent& c, std::ostream& out) { WriteSkyboxComponent(out, c); },
            [](const std::string& trimmed, SkyboxComponent& c) { ReadSkyboxComponentLine(trimmed, c); });

        // 12. CameraComponent
        RegisterSimpleTreeCodec<CameraComponent>(
            codecs, "CameraComponent",
            [](const ComponentWriteContext&, const CameraComponent& c, ComponentPropertyTree& out) {
                out.Properties["Projection"] = PropertyValue::FromString(c.Projection == CameraProjectionType::Orthographic ? "Orthographic" : "Perspective");
                out.Properties["Primary"] = PropertyValue::FromBool(c.Primary);
                out.Properties["Priority"] = PropertyValue::FromInt(c.Priority);
                out.Properties["FOV"] = PropertyValue::FromFloat(c.FOV);
                out.Properties["OrthoSize"] = PropertyValue::FromFloat(c.OrthoSize);
                out.Properties["NearClip"] = PropertyValue::FromFloat(c.NearClip);
                out.Properties["FarClip"] = PropertyValue::FromFloat(c.FarClip);
                out.Properties["AspectMode"] = PropertyValue::FromString(c.AspectMode == CameraAspectMode::FixedAspect ? "FixedAspect" : "MatchViewport");
                out.Properties["FixedAspectRatio"] = PropertyValue::FromFloat(c.FixedAspectRatio);
                out.Properties["CullingMask"] = PropertyValue::FromUInt64(c.CullingMask);
                out.Properties["ViewportRect"] = PropertyValue::FromVec4(c.ViewportRect);
                const char* clearName = c.ClearMode == CameraClearMode::ClearDepthOnly ? "ClearDepthOnly"
                    : (c.ClearMode == CameraClearMode::DontClear ? "DontClear" : "ClearColorAndDepth");
                out.Properties["ClearMode"] = PropertyValue::FromString(clearName);
                out.Properties["TargetTextureId"] = PropertyValue::FromString(c.TargetTextureId);
                out.Properties["TargetTextureWidth"] = PropertyValue::FromUInt64(c.TargetTextureWidth);
                out.Properties["TargetTextureHeight"] = PropertyValue::FromUInt64(c.TargetTextureHeight);
                out.Properties["BlendTime"] = PropertyValue::FromFloat(c.BlendTime);
                const char* curveName = c.BlendCurve == CameraBlendCurve::Linear ? "Linear"
                    : (c.BlendCurve == CameraBlendCurve::EaseInOut ? "EaseInOut" : "SmoothStep");
                out.Properties["BlendCurve"] = PropertyValue::FromString(curveName);
                out.Properties["OverridePostProcess"] = PropertyValue::FromBool(c.OverridePostProcess);
                out.Properties["PostProcess.OverrideExposure"] = PropertyValue::FromBool(c.PostProcess.OverrideExposure);
                out.Properties["PostProcess.Exposure"] = PropertyValue::FromFloat(c.PostProcess.Exposure);
                out.Properties["PostProcess.OverrideToneMappingMode"] = PropertyValue::FromBool(c.PostProcess.OverrideToneMappingMode);
                out.Properties["PostProcess.ToneMappingMode"] = PropertyValue::FromInt(c.PostProcess.ToneMappingMode);
                out.Properties["PostProcess.OverrideBloomIntensity"] = PropertyValue::FromBool(c.PostProcess.OverrideBloomIntensity);
                out.Properties["PostProcess.BloomIntensity"] = PropertyValue::FromFloat(c.PostProcess.BloomIntensity);
                out.Properties["PostProcess.OverrideBloomThreshold"] = PropertyValue::FromBool(c.PostProcess.OverrideBloomThreshold);
                out.Properties["PostProcess.BloomThreshold"] = PropertyValue::FromFloat(c.PostProcess.BloomThreshold);
                out.Properties["PostProcess.OverrideBloomTint"] = PropertyValue::FromBool(c.PostProcess.OverrideBloomTint);
                out.Properties["PostProcess.BloomTint"] = PropertyValue::FromVec3(c.PostProcess.BloomTint);
                out.Properties["PostProcess.OverrideGamma"] = PropertyValue::FromBool(c.PostProcess.OverrideGamma);
                out.Properties["PostProcess.Gamma"] = PropertyValue::FromFloat(c.PostProcess.Gamma);
                out.Properties["PostProcess.OverrideWhitePoint"] = PropertyValue::FromBool(c.PostProcess.OverrideWhitePoint);
                out.Properties["PostProcess.WhitePoint"] = PropertyValue::FromFloat(c.PostProcess.WhitePoint);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, CameraComponent& c) {
                if (const auto* p = FindProp(tree, "Projection")) c.Projection = (p->AsString() == "Orthographic" || p->AsString() == "1") ? CameraProjectionType::Orthographic : CameraProjectionType::Perspective;
                if (const auto* p = FindProp(tree, "Primary")) c.Primary = p->AsBool(c.Primary);
                if (const auto* p = FindProp(tree, "Priority")) c.Priority = static_cast<int>(p->AsInt(c.Priority));
                if (const auto* p = FindProp(tree, "FOV")) c.FOV = p->AsFloat(c.FOV);
                if (const auto* p = FindProp(tree, "OrthoSize")) c.OrthoSize = p->AsFloat(c.OrthoSize);
                if (const auto* p = FindProp(tree, "NearClip")) c.NearClip = p->AsFloat(c.NearClip);
                if (const auto* p = FindProp(tree, "FarClip")) c.FarClip = p->AsFloat(c.FarClip);
                if (const auto* p = FindProp(tree, "AspectMode")) c.AspectMode = (p->AsString() == "FixedAspect" || p->AsString() == "1") ? CameraAspectMode::FixedAspect : CameraAspectMode::MatchViewport;
                if (const auto* p = FindProp(tree, "FixedAspectRatio")) c.FixedAspectRatio = p->AsFloat(c.FixedAspectRatio);
                if (const auto* p = FindProp(tree, "CullingMask")) c.CullingMask = static_cast<uint32_t>(p->AsUInt64(c.CullingMask));
                if (const auto* p = FindProp(tree, "ViewportRect")) c.ViewportRect = p->AsVec4(c.ViewportRect);
                if (const auto* p = FindProp(tree, "ClearMode")) {
                    const auto& m = p->AsString();
                    c.ClearMode = (m == "ClearDepthOnly" || m == "1") ? CameraClearMode::ClearDepthOnly
                        : ((m == "DontClear" || m == "2") ? CameraClearMode::DontClear : CameraClearMode::ClearColorAndDepth);
                }
                if (const auto* p = FindProp(tree, "TargetTextureId")) c.TargetTextureId = p->AsString();
                if (const auto* p = FindProp(tree, "TargetTextureWidth")) c.TargetTextureWidth = static_cast<uint32_t>(std::max<uint64_t>(16ull, p->AsUInt64(c.TargetTextureWidth)));
                if (const auto* p = FindProp(tree, "TargetTextureHeight")) c.TargetTextureHeight = static_cast<uint32_t>(std::max<uint64_t>(16ull, p->AsUInt64(c.TargetTextureHeight)));
                if (const auto* p = FindProp(tree, "BlendTime")) c.BlendTime = std::max(0.0f, p->AsFloat(c.BlendTime));
                if (const auto* p = FindProp(tree, "BlendCurve")) {
                    const auto& b = p->AsString();
                    c.BlendCurve = (b == "Linear" || b == "0") ? CameraBlendCurve::Linear
                        : ((b == "EaseInOut" || b == "2") ? CameraBlendCurve::EaseInOut : CameraBlendCurve::SmoothStep);
                }
                if (const auto* p = FindProp(tree, "OverridePostProcess")) c.OverridePostProcess = p->AsBool(c.OverridePostProcess);
                if (const auto* p = FindProp(tree, "PostProcess.OverrideExposure")) c.PostProcess.OverrideExposure = p->AsBool(c.PostProcess.OverrideExposure);
                if (const auto* p = FindProp(tree, "PostProcess.Exposure")) c.PostProcess.Exposure = p->AsFloat(c.PostProcess.Exposure);
                if (const auto* p = FindProp(tree, "PostProcess.OverrideToneMappingMode")) c.PostProcess.OverrideToneMappingMode = p->AsBool(c.PostProcess.OverrideToneMappingMode);
                if (const auto* p = FindProp(tree, "PostProcess.ToneMappingMode")) c.PostProcess.ToneMappingMode = static_cast<int>(p->AsInt(c.PostProcess.ToneMappingMode));
                if (const auto* p = FindProp(tree, "PostProcess.OverrideBloomIntensity")) c.PostProcess.OverrideBloomIntensity = p->AsBool(c.PostProcess.OverrideBloomIntensity);
                if (const auto* p = FindProp(tree, "PostProcess.BloomIntensity")) c.PostProcess.BloomIntensity = p->AsFloat(c.PostProcess.BloomIntensity);
                if (const auto* p = FindProp(tree, "PostProcess.OverrideBloomThreshold")) c.PostProcess.OverrideBloomThreshold = p->AsBool(c.PostProcess.OverrideBloomThreshold);
                if (const auto* p = FindProp(tree, "PostProcess.BloomThreshold")) c.PostProcess.BloomThreshold = p->AsFloat(c.PostProcess.BloomThreshold);
                if (const auto* p = FindProp(tree, "PostProcess.OverrideBloomTint")) c.PostProcess.OverrideBloomTint = p->AsBool(c.PostProcess.OverrideBloomTint);
                if (const auto* p = FindProp(tree, "PostProcess.BloomTint")) c.PostProcess.BloomTint = p->AsVec3(c.PostProcess.BloomTint);
                if (const auto* p = FindProp(tree, "PostProcess.OverrideGamma")) c.PostProcess.OverrideGamma = p->AsBool(c.PostProcess.OverrideGamma);
                if (const auto* p = FindProp(tree, "PostProcess.Gamma")) c.PostProcess.Gamma = p->AsFloat(c.PostProcess.Gamma);
                if (const auto* p = FindProp(tree, "PostProcess.OverrideWhitePoint")) c.PostProcess.OverrideWhitePoint = p->AsBool(c.PostProcess.OverrideWhitePoint);
                if (const auto* p = FindProp(tree, "PostProcess.WhitePoint")) c.PostProcess.WhitePoint = p->AsFloat(c.PostProcess.WhitePoint);
            },
            [](const CameraComponent& c, std::ostream& out) { detail::WriteCameraComponent(out, c); },
            [](const std::string& trimmed, CameraComponent& c) { detail::ReadCameraComponentLine(trimmed, c); });

        // 13. SpringArmComponent
        RegisterSimpleTreeCodec<SpringArmComponent>(
            codecs, "SpringArmComponent",
            [](const ComponentWriteContext&, const SpringArmComponent& arm, ComponentPropertyTree& out) {
                out.Properties["TargetLength"] = PropertyValue::FromFloat(arm.TargetLength);
                out.Properties["MinLength"] = PropertyValue::FromFloat(arm.MinLength);
                out.Properties["ProbeRadius"] = PropertyValue::FromFloat(arm.ProbeRadius);
                out.Properties["TargetOffset"] = PropertyValue::FromVec3(arm.TargetOffset);
                out.Properties["SocketOffset"] = PropertyValue::FromVec3(arm.SocketOffset);
                out.Properties["PositionLagSpeed"] = PropertyValue::FromFloat(arm.PositionLagSpeed);
                out.Properties["RotationLagSpeed"] = PropertyValue::FromFloat(arm.RotationLagSpeed);
                out.Properties["CollisionLayerMask"] = PropertyValue::FromUInt64(arm.CollisionLayerMask);
                out.Properties["DoCollisionTest"] = PropertyValue::FromBool(arm.DoCollisionTest);
                out.Properties["UsePawnControlRotation"] = PropertyValue::FromBool(arm.UsePawnControlRotation);
                out.Properties["InheritPitch"] = PropertyValue::FromBool(arm.InheritPitch);
                out.Properties["InheritYaw"] = PropertyValue::FromBool(arm.InheritYaw);
                out.Properties["InheritRoll"] = PropertyValue::FromBool(arm.InheritRoll);
                out.Properties["ExtendRate"] = PropertyValue::FromFloat(arm.ExtendRate);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, SpringArmComponent& arm) {
                if (const auto* p = FindProp(tree, "TargetLength")) { arm.TargetLength = std::max(0.0f, p->AsFloat(arm.TargetLength)); arm.EffectiveLength = arm.TargetLength; }
                if (const auto* p = FindProp(tree, "MinLength")) arm.MinLength = std::max(0.0f, p->AsFloat(arm.MinLength));
                if (const auto* p = FindProp(tree, "ProbeRadius")) arm.ProbeRadius = std::clamp(p->AsFloat(arm.ProbeRadius), 0.01f, 50.0f);
                if (const auto* p = FindProp(tree, "TargetOffset")) arm.TargetOffset = p->AsVec3(arm.TargetOffset);
                if (const auto* p = FindProp(tree, "SocketOffset")) arm.SocketOffset = p->AsVec3(arm.SocketOffset);
                if (const auto* p = FindProp(tree, "PositionLagSpeed")) arm.PositionLagSpeed = std::max(0.0f, p->AsFloat(arm.PositionLagSpeed));
                if (const auto* p = FindProp(tree, "RotationLagSpeed")) arm.RotationLagSpeed = std::max(0.0f, p->AsFloat(arm.RotationLagSpeed));
                if (const auto* p = FindProp(tree, "CollisionLayerMask")) arm.CollisionLayerMask = static_cast<uint32_t>(p->AsUInt64(arm.CollisionLayerMask));
                if (const auto* p = FindProp(tree, "DoCollisionTest")) arm.DoCollisionTest = p->AsBool(arm.DoCollisionTest);
                if (const auto* p = FindProp(tree, "UsePawnControlRotation")) arm.UsePawnControlRotation = p->AsBool(arm.UsePawnControlRotation);
                if (const auto* p = FindProp(tree, "InheritPitch")) arm.InheritPitch = p->AsBool(arm.InheritPitch);
                if (const auto* p = FindProp(tree, "InheritYaw")) arm.InheritYaw = p->AsBool(arm.InheritYaw);
                if (const auto* p = FindProp(tree, "InheritRoll")) arm.InheritRoll = p->AsBool(arm.InheritRoll);
                if (const auto* p = FindProp(tree, "ExtendRate")) arm.ExtendRate = std::max(0.0f, p->AsFloat(arm.ExtendRate));
            },
            [](const SpringArmComponent& arm, std::ostream& out) { detail::WriteSpringArmComponent(out, arm); },
            [](const std::string& trimmed, SpringArmComponent& arm) { detail::ReadSpringArmComponentLine(trimmed, arm); },
            [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<SpringArmComponent>(ctx.SrcEntity);
                copy.EffectiveLength = copy.TargetLength;
                copy.SmoothedWorldOrigin = glm::vec3(0.0f);
                copy.SmoothedWorldRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                copy.HasSmoothedState = false;
                ctx.DstRegistry.emplace_or_replace<SpringArmComponent>(ctx.DstEntity, copy);
            });

        // 14. CameraFollowComponent
        RegisterSimpleTreeCodec<CameraFollowComponent>(
            codecs, "CameraFollowComponent",
            [](const ComponentWriteContext&, const CameraFollowComponent& f, ComponentPropertyTree& out) {
                out.Properties["FollowTarget"] = PropertyValue::FromUInt64(static_cast<u64>(f.FollowTarget));
                out.Properties["LookAtTarget"] = PropertyValue::FromUInt64(static_cast<u64>(f.LookAtTarget));
                out.Properties["Offset"] = PropertyValue::FromVec3(f.Offset);
                out.Properties["LookAtOffset"] = PropertyValue::FromVec3(f.LookAtOffset);
                out.Properties["DeadzoneExtents"] = PropertyValue::FromVec3(f.DeadzoneExtents);
                out.Properties["FollowDamping"] = PropertyValue::FromFloat(f.FollowDamping);
                out.Properties["LookAtDamping"] = PropertyValue::FromFloat(f.LookAtDamping);
                out.Properties["OffsetInTargetSpace"] = PropertyValue::FromBool(f.OffsetInTargetSpace);
            },
            [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree, CameraFollowComponent& f) {
                if (const auto* p = FindProp(tree, "FollowTarget")) {
                    f.FollowTarget = UUID(p->AsUInt64(0));
                    RemapOptionalUUID(f.FollowTarget, ctx.EntityUUIDMap, ctx.Registry);
                }
                if (const auto* p = FindProp(tree, "LookAtTarget")) {
                    f.LookAtTarget = UUID(p->AsUInt64(0));
                    RemapOptionalUUID(f.LookAtTarget, ctx.EntityUUIDMap, ctx.Registry);
                }
                if (const auto* p = FindProp(tree, "Offset")) f.Offset = p->AsVec3(f.Offset);
                if (const auto* p = FindProp(tree, "LookAtOffset")) f.LookAtOffset = p->AsVec3(f.LookAtOffset);
                if (const auto* p = FindProp(tree, "DeadzoneExtents")) f.DeadzoneExtents = p->AsVec3(f.DeadzoneExtents);
                if (const auto* p = FindProp(tree, "FollowDamping")) f.FollowDamping = std::max(0.0f, p->AsFloat(f.FollowDamping));
                if (const auto* p = FindProp(tree, "LookAtDamping")) f.LookAtDamping = std::max(0.0f, p->AsFloat(f.LookAtDamping));
                if (const auto* p = FindProp(tree, "OffsetInTargetSpace")) f.OffsetInTargetSpace = p->AsBool(f.OffsetInTargetSpace);
            },
            [](const CameraFollowComponent& f, std::ostream& out) { detail::WriteCameraFollowComponent(out, f); },
            [](const std::string& trimmed, CameraFollowComponent& f) { detail::ReadCameraFollowComponentLine(trimmed, f); },
            [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<CameraFollowComponent>(ctx.SrcEntity);
                RemapEntityUUID(copy.FollowTarget, ctx);
                RemapEntityUUID(copy.LookAtTarget, ctx);
                copy.CurrentFocusPoint = glm::vec3(0.0f);
                copy.HasFocusState = false;
                ctx.DstRegistry.emplace_or_replace<CameraFollowComponent>(ctx.DstEntity, copy);
            });

        // 15. CameraShakeComponent
        RegisterSimpleTreeCodec<CameraShakeComponent>(
            codecs, "CameraShakeComponent",
            [](const ComponentWriteContext&, const CameraShakeComponent& s, ComponentPropertyTree& out) {
                out.Properties["Trauma"] = PropertyValue::FromFloat(s.Trauma);
                out.Properties["DecayRate"] = PropertyValue::FromFloat(s.DecayRate);
                out.Properties["Frequency"] = PropertyValue::FromFloat(s.Frequency);
                out.Properties["MaxTranslation"] = PropertyValue::FromFloat(s.MaxTranslation);
                out.Properties["MaxRotationDeg"] = PropertyValue::FromFloat(s.MaxRotationDeg);
                out.Properties["MaxFovDelta"] = PropertyValue::FromFloat(s.MaxFovDelta);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, CameraShakeComponent& s) {
                if (const auto* p = FindProp(tree, "Trauma")) s.Trauma = std::clamp(p->AsFloat(s.Trauma), 0.0f, 1.0f);
                if (const auto* p = FindProp(tree, "DecayRate")) s.DecayRate = std::max(0.0f, p->AsFloat(s.DecayRate));
                if (const auto* p = FindProp(tree, "Frequency")) s.Frequency = std::max(0.1f, p->AsFloat(s.Frequency));
                if (const auto* p = FindProp(tree, "MaxTranslation")) s.MaxTranslation = std::max(0.0f, p->AsFloat(s.MaxTranslation));
                if (const auto* p = FindProp(tree, "MaxRotationDeg")) s.MaxRotationDeg = std::max(0.0f, p->AsFloat(s.MaxRotationDeg));
                if (const auto* p = FindProp(tree, "MaxFovDelta")) s.MaxFovDelta = p->AsFloat(s.MaxFovDelta);
            },
            [](const CameraShakeComponent& s, std::ostream& out) { detail::WriteCameraShakeComponent(out, s); },
            [](const std::string& trimmed, CameraShakeComponent& s) { detail::ReadCameraShakeComponentLine(trimmed, s); },
            [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<CameraShakeComponent>(ctx.SrcEntity);
                copy.Phase = 0.0f;
                copy.CurrentOffset = glm::vec3(0.0f);
                copy.CurrentRotationDeg = glm::vec3(0.0f);
                copy.CurrentFovDelta = 0.0f;
                ctx.DstRegistry.emplace_or_replace<CameraShakeComponent>(ctx.DstEntity, copy);
            });

        // 16. RigidBody3D
        {
            auto cb = MakeBaseCallbacks<RigidBody3D>("RigidBody3D", { "RigidBodyComponent" });
            cb.CopyFn = [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<RigidBody3D>(ctx.SrcEntity);
                copy.RuntimeBodyID = {};
                ctx.DstRegistry.emplace_or_replace<RigidBody3D>(ctx.DstEntity, copy);
            };
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& rb = ctx.Registry.get<RigidBody3D>(ctx.Entity);
                bool isDynamic = (rb.MotionType == BodyMotionType::Dynamic);
                if (ctx.IncludeRuntimeQueries) {
                    if (const auto* uctx = GetWriteUserCtx(ctx); uctx && uctx->Physics &&
                        !rb.RuntimeBodyID.IsInvalid() && uctx->Physics->IsBodyValid(rb.RuntimeBodyID)) {
                        isDynamic = uctx->Physics->IsBodyDynamic(rb.RuntimeBodyID);
                    }
                }
                std::string motionStr = isDynamic ? "Dynamic" : "Static";
                if (rb.MotionType == BodyMotionType::Kinematic) motionStr = "Kinematic";
                out.Properties["MotionType"] = PropertyValue::FromString(motionStr);
                out.Properties["IsDynamic"] = PropertyValue::FromBool(isDynamic);
                out.Properties["CollisionDetection"] = PropertyValue::FromString(
                    rb.CollisionDetection == CollisionDetectionMode::LinearCast ? "LinearCast" : "Discrete");
                out.Properties["AllowedDOFs"] = PropertyValue::FromUInt64(static_cast<u64>(rb.AllowedDOFs));
                out.Properties["Mass"] = PropertyValue::FromFloat(rb.Mass);
                out.Properties["AutoMassFromDensity"] = PropertyValue::FromBool(rb.AutoMassFromDensity);
                out.Properties["CenterOfMassOffset"] = PropertyValue::FromVec3(rb.CenterOfMassOffset);
                out.Properties["LinearDamping"] = PropertyValue::FromFloat(rb.LinearDamping);
                out.Properties["AngularDamping"] = PropertyValue::FromFloat(rb.AngularDamping);
                out.Properties["GravityFactor"] = PropertyValue::FromFloat(rb.GravityFactor);
                out.Properties["MaxLinearVelocity"] = PropertyValue::FromFloat(rb.MaxLinearVelocity);
                out.Properties["MaxAngularVelocity"] = PropertyValue::FromFloat(rb.MaxAngularVelocity);
                out.Properties["AllowSleeping"] = PropertyValue::FromBool(rb.AllowSleeping);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& rb = EnsureComp<RigidBody3D>(ctx.Registry, ctx.Entity);
                if (const auto* p = FindProp(tree, "MotionType")) {
                    const auto& m = p->AsString();
                    if (m == "Static") { rb.MotionType = BodyMotionType::Static; rb.IsDynamic = false; }
                    else if (m == "Kinematic") { rb.MotionType = BodyMotionType::Kinematic; rb.IsDynamic = false; }
                    else { rb.MotionType = BodyMotionType::Dynamic; rb.IsDynamic = true; }
                }
                if (const auto* p = FindProp(tree, "IsDynamic")) {
                    rb.IsDynamic = p->AsBool(rb.IsDynamic);
                    if (!FindProp(tree, "MotionType") || rb.MotionType != BodyMotionType::Kinematic) {
                        rb.MotionType = rb.IsDynamic ? BodyMotionType::Dynamic : BodyMotionType::Static;
                    }
                }
                if (const auto* p = FindProp(tree, "CollisionDetection")) {
                    rb.CollisionDetection = (p->AsString() == "LinearCast")
                        ? CollisionDetectionMode::LinearCast
                        : CollisionDetectionMode::Discrete;
                }
                if (const auto* p = FindProp(tree, "AllowedDOFs")) {
                    rb.AllowedDOFs = static_cast<uint8_t>(p->AsUInt64(rb.AllowedDOFs) & 0x3Full);
                }
                if (const auto* p = FindProp(tree, "Mass")) rb.Mass = p->AsFloat(rb.Mass);
                if (const auto* p = FindProp(tree, "AutoMassFromDensity")) rb.AutoMassFromDensity = p->AsBool(rb.AutoMassFromDensity);
                if (const auto* p = FindProp(tree, "CenterOfMassOffset")) rb.CenterOfMassOffset = p->AsVec3(rb.CenterOfMassOffset);
                if (const auto* p = FindProp(tree, "LinearDamping")) rb.LinearDamping = p->AsFloat(rb.LinearDamping);
                if (const auto* p = FindProp(tree, "AngularDamping")) rb.AngularDamping = p->AsFloat(rb.AngularDamping);
                if (const auto* p = FindProp(tree, "GravityFactor")) rb.GravityFactor = p->AsFloat(rb.GravityFactor);
                if (const auto* p = FindProp(tree, "MaxLinearVelocity")) rb.MaxLinearVelocity = p->AsFloat(rb.MaxLinearVelocity);
                if (const auto* p = FindProp(tree, "MaxAngularVelocity")) rb.MaxAngularVelocity = p->AsFloat(rb.MaxAngularVelocity);
                if (const auto* p = FindProp(tree, "AllowSleeping")) rb.AllowSleeping = p->AsBool(rb.AllowSleeping);
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                const auto* mt = FindProp(tree, "MotionType");
                const auto* dyn = FindProp(tree, "IsDynamic");
                const auto* cd = FindProp(tree, "CollisionDetection");
                const auto* dofs = FindProp(tree, "AllowedDOFs");
                const auto* mass = FindProp(tree, "Mass");
                const auto* autoMass = FindProp(tree, "AutoMassFromDensity");
                const auto* com = FindProp(tree, "CenterOfMassOffset");
                const auto* ld = FindProp(tree, "LinearDamping");
                const auto* ad = FindProp(tree, "AngularDamping");
                const auto* gf = FindProp(tree, "GravityFactor");
                const auto* maxLin = FindProp(tree, "MaxLinearVelocity");
                const auto* maxAng = FindProp(tree, "MaxAngularVelocity");
                const auto* sleepProp = FindProp(tree, "AllowSleeping");
                out << "    RigidBody3D:\n";
                out << "      MotionType: " << (mt ? mt->AsString() : "Dynamic") << "\n";
                out << "      IsDynamic: " << ((dyn ? dyn->AsBool(true) : true) ? "true" : "false") << "\n";
                out << "      CollisionDetection: " << (cd ? cd->AsString() : "Discrete") << "\n";
                out << "      AllowedDOFs: " << (dofs ? dofs->AsUInt64(PhysicsDOFFlags::DOF_All) : static_cast<u64>(PhysicsDOFFlags::DOF_All)) << "\n";
                out << "      Mass: " << (mass ? mass->AsFloat(1.0f) : 1.0f) << "\n";
                out << "      AutoMassFromDensity: " << ((autoMass ? autoMass->AsBool(false) : false) ? "true" : "false") << "\n";
                CodecYaml::WriteVec3(out, "CenterOfMassOffset", com ? com->AsVec3(glm::vec3(0.0f)) : glm::vec3(0.0f));
                out << "      LinearDamping: " << (ld ? ld->AsFloat(0.05f) : 0.05f) << "\n";
                out << "      AngularDamping: " << (ad ? ad->AsFloat(0.05f) : 0.05f) << "\n";
                out << "      GravityFactor: " << (gf ? gf->AsFloat(1.0f) : 1.0f) << "\n";
                out << "      MaxLinearVelocity: " << (maxLin ? maxLin->AsFloat(500.0f) : 500.0f) << "\n";
                out << "      MaxAngularVelocity: " << (maxAng ? maxAng->AsFloat(0.25f * 3.14159265359f * 60.0f) : (0.25f * 3.14159265359f * 60.0f)) << "\n";
                out << "      AllowSleeping: " << ((sleepProp ? sleepProp->AsBool(true) : true) ? "true" : "false") << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "RigidBody3D";
                for (const auto& line : lines) {
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                    bool b = false;
                    glm::vec3 v3(0.0f);
                    try {
                        if (k == "MotionType" || k == "CollisionDetection") {
                            out.Properties[k] = PropertyValue::FromString(v);
                        }
                        else if (k == "AllowedDOFs") {
                            out.Properties[k] = PropertyValue::FromUInt64(std::stoull(v));
                        }
                        else if (k == "CenterOfMassOffset" && CodecYaml::ParseVec3(v, v3)) {
                            out.Properties[k] = PropertyValue::FromVec3(v3);
                        }
                        else if ((k == "IsDynamic" || k == "AutoMassFromDensity" || k == "AllowSleeping") && CodecYaml::ParseBool(v, b)) {
                            out.Properties[k] = PropertyValue::FromBool(b);
                        }
                        else if (k == "Mass" || k == "LinearDamping" || k == "AngularDamping" ||
                                 k == "GravityFactor" || k == "MaxLinearVelocity" || k == "MaxAngularVelocity") {
                            out.Properties[k] = PropertyValue::FromFloat(std::stof(v));
                        }
                    } catch (...) {}
                }
                return true;
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 17. CollisionShape3D
        {
            auto cb = MakeBaseCallbacks<CollisionShape3D>("CollisionShape3D", { "CollisionShape" });
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& cs = ctx.Registry.get<CollisionShape3D>(ctx.Entity);
                const std::string shapeName = CollisionShapeTypeToString(cs.ShapeType);

                float friction = cs.Friction;
                float restitution = cs.Restitution;
                if (ctx.IncludeRuntimeQueries && ctx.Registry.all_of<RigidBody3D>(ctx.Entity)) {
                    const auto& rb = ctx.Registry.get<RigidBody3D>(ctx.Entity);
                    if (const auto* uctx = GetWriteUserCtx(ctx); uctx && uctx->Physics &&
                        !rb.RuntimeBodyID.IsInvalid() && uctx->Physics->IsBodyValid(rb.RuntimeBodyID)) {
                        friction = uctx->Physics->GetBodyFriction(rb.RuntimeBodyID);
                        restitution = uctx->Physics->GetBodyRestitution(rb.RuntimeBodyID);
                    }
                }
                out.Properties["ShapeType"] = PropertyValue::FromString(shapeName);
                out.Properties["HalfExtent"] = PropertyValue::FromVec3(cs.HalfExtent);
                out.Properties["Radius"] = PropertyValue::FromFloat(cs.Radius);
                out.Properties["HalfHeight"] = PropertyValue::FromFloat(cs.HalfHeight);
                out.Properties["CapsuleAxis"] = PropertyValue::FromUInt64(static_cast<u64>(cs.CapsuleAxis));
                out.Properties["Offset"] = PropertyValue::FromVec3(cs.Offset);
                out.Properties["Rotation"] = PropertyValue::FromQuat(cs.Rotation);
                out.Properties["Friction"] = PropertyValue::FromFloat(friction);
                out.Properties["Restitution"] = PropertyValue::FromFloat(restitution);
                out.Properties["Density"] = PropertyValue::FromFloat(cs.Density);
                out.Properties["FrictionCombine"] = PropertyValue::FromString(PhysicsMaterial::CombineModeToString(cs.FrictionCombine));
                out.Properties["RestitutionCombine"] = PropertyValue::FromString(PhysicsMaterial::CombineModeToString(cs.RestitutionCombine));
                out.Properties["SurfaceTag"] = PropertyValue::FromString(cs.SurfaceTag.empty() ? "Default" : cs.SurfaceTag);
                out.Properties["PhysicsMaterialPath"] = PropertyValue::FromString(cs.PhysicsMaterialPath);
                out.Properties["PhysicsMaterialAsset"] = PropertyValue::FromUInt64(static_cast<uint64_t>(cs.PhysicsMaterialAsset));
                out.Properties["CookedShapePath"] = PropertyValue::FromString(cs.CookedShapePath);
                out.Properties["IsTrigger"] = PropertyValue::FromBool(cs.IsTrigger);
                out.Properties["AutoFitToMesh"] = PropertyValue::FromBool(cs.AutoFitToMesh);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& cs = EnsureComp<CollisionShape3D>(ctx.Registry, ctx.Entity);
                if (const auto* p = FindProp(tree, "ShapeType")) {
                    cs.ShapeType = ParseCollisionShapeType(p->AsString());
                }
                if (const auto* p = FindProp(tree, "HalfExtent")) cs.HalfExtent = p->AsVec3(cs.HalfExtent);
                if (const auto* p = FindProp(tree, "Radius")) cs.Radius = p->AsFloat(cs.Radius);
                if (const auto* p = FindProp(tree, "HalfHeight")) cs.HalfHeight = p->AsFloat(cs.HalfHeight);
                if (const auto* p = FindProp(tree, "CapsuleAxis")) cs.CapsuleAxis = static_cast<u8>(std::min<u64>(p->AsUInt64(cs.CapsuleAxis), 2ull));
                if (const auto* p = FindProp(tree, "Offset")) cs.Offset = p->AsVec3(cs.Offset);
                if (const auto* p = FindProp(tree, "Rotation")) cs.Rotation = p->AsQuat(cs.Rotation);
                if (const auto* p = FindProp(tree, "Friction")) cs.Friction = p->AsFloat(cs.Friction);
                if (const auto* p = FindProp(tree, "Restitution")) cs.Restitution = p->AsFloat(cs.Restitution);
                if (const auto* p = FindProp(tree, "Density")) cs.Density = p->AsFloat(cs.Density);
                if (const auto* p = FindProp(tree, "FrictionCombine")) {
                    PhysicsCombineMode m = cs.FrictionCombine;
                    if (PhysicsMaterial::CombineModeFromString(p->AsString(), m)) cs.FrictionCombine = m;
                }
                if (const auto* p = FindProp(tree, "RestitutionCombine")) {
                    PhysicsCombineMode m = cs.RestitutionCombine;
                    if (PhysicsMaterial::CombineModeFromString(p->AsString(), m)) cs.RestitutionCombine = m;
                }
                if (const auto* p = FindProp(tree, "SurfaceTag")) cs.SurfaceTag = p->AsString();
                if (const auto* p = FindProp(tree, "PhysicsMaterialPath")) cs.PhysicsMaterialPath = p->AsString();
                if (const auto* p = FindProp(tree, "PhysicsMaterialAsset")) cs.PhysicsMaterialAsset = UUID(p->AsUInt64());
                if (const auto* p = FindProp(tree, "CookedShapePath")) cs.CookedShapePath = p->AsString();
                if (const auto* p = FindProp(tree, "IsTrigger")) cs.IsTrigger = p->AsBool(cs.IsTrigger);
                if (const auto* p = FindProp(tree, "AutoFitToMesh")) cs.AutoFitToMesh = p->AsBool(cs.AutoFitToMesh);
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                const auto* st = FindProp(tree, "ShapeType");
                const auto* he = FindProp(tree, "HalfExtent");
                const auto* r = FindProp(tree, "Radius");
                const auto* hh = FindProp(tree, "HalfHeight");
                const auto* capAxis = FindProp(tree, "CapsuleAxis");
                const auto* off = FindProp(tree, "Offset");
                const auto* rot = FindProp(tree, "Rotation");
                const auto* fr = FindProp(tree, "Friction");
                const auto* re = FindProp(tree, "Restitution");
                const auto* den = FindProp(tree, "Density");
                const auto* fc = FindProp(tree, "FrictionCombine");
                const auto* rc = FindProp(tree, "RestitutionCombine");
                const auto* tag = FindProp(tree, "SurfaceTag");
                const auto* matPath = FindProp(tree, "PhysicsMaterialPath");
                const auto* matAsset = FindProp(tree, "PhysicsMaterialAsset");
                const auto* cooked = FindProp(tree, "CookedShapePath");
                const auto* tr = FindProp(tree, "IsTrigger");
                const auto* autoFit = FindProp(tree, "AutoFitToMesh");
                out << "    CollisionShape3D:\n";
                out << "      ShapeType: " << (st ? st->AsString() : "Box") << "\n";
                CodecYaml::WriteVec3(out, "HalfExtent", he ? he->AsVec3(glm::vec3(0.5f)) : glm::vec3(0.5f));
                out << "      Radius: " << (r ? r->AsFloat(0.5f) : 0.5f) << "\n";
                out << "      HalfHeight: " << (hh ? hh->AsFloat(0.5f) : 0.5f) << "\n";
                out << "      CapsuleAxis: " << (capAxis ? capAxis->AsUInt64(1ull) : 1ull) << "\n";
                CodecYaml::WriteVec3(out, "Offset", off ? off->AsVec3(glm::vec3(0.0f)) : glm::vec3(0.0f));
                CodecYaml::WriteQuat(out, "Rotation", rot ? rot->AsQuat(glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
                out << "      Friction: " << (fr ? fr->AsFloat(0.5f) : 0.5f) << "\n";
                out << "      Restitution: " << (re ? re->AsFloat(0.0f) : 0.0f) << "\n";
                out << "      Density: " << (den ? den->AsFloat(1000.0f) : 1000.0f) << "\n";
                out << "      FrictionCombine: " << (fc ? fc->AsString() : "Average") << "\n";
                out << "      RestitutionCombine: " << (rc ? rc->AsString() : "Max") << "\n";
                out << "      SurfaceTag: " << (tag && !tag->AsString().empty() ? tag->AsString() : "Default") << "\n";
                if (matPath && !matPath->AsString().empty()) {
                    out << "      PhysicsMaterialPath: " << matPath->AsString() << "\n";
                }
                if (matAsset && matAsset->AsUInt64() != 0ull) {
                    out << "      PhysicsMaterialAsset: " << matAsset->AsUInt64() << "\n";
                }
                if (cooked && !cooked->AsString().empty()) {
                    out << "      CookedShapePath: " << cooked->AsString() << "\n";
                }
                out << "      IsTrigger: " << ((tr ? tr->AsBool(false) : false) ? "true" : "false") << "\n";
                out << "      AutoFitToMesh: " << ((autoFit ? autoFit->AsBool(false) : false) ? "true" : "false") << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "CollisionShape3D";
                for (const auto& line : lines) {
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                    glm::vec3 v3{ 0.0f };
                    glm::quat q{ 1.0f, 0.0f, 0.0f, 0.0f };
                    bool b = false;
                    try {
                        if (k == "ShapeType" || k == "FrictionCombine" || k == "RestitutionCombine" ||
                            k == "SurfaceTag" || k == "PhysicsMaterialPath" || k == "CookedShapePath") {
                            out.Properties[k] = PropertyValue::FromString(v);
                        } else if (k == "PhysicsMaterialAsset") {
                            out.Properties[k] = PropertyValue::FromUInt64(std::stoull(v));
                        } else if (k == "CapsuleAxis") {
                            out.Properties[k] = PropertyValue::FromUInt64(static_cast<u64>(std::stoull(v)));
                        } else if ((k == "HalfExtent" || k == "Offset") && CodecYaml::ParseVec3(v, v3)) {
                            out.Properties[k] = PropertyValue::FromVec3(v3);
                        } else if (k == "Rotation" && CodecYaml::ParseQuat(v, q)) {
                            out.Properties[k] = PropertyValue::FromQuat(q);
                        } else if (k == "Radius" || k == "HalfHeight" || k == "Friction" || k == "Restitution" || k == "Density") {
                            out.Properties[k] = PropertyValue::FromFloat(std::stof(v));
                        } else if ((k == "IsTrigger" || k == "AutoFitToMesh") && CodecYaml::ParseBool(v, b)) {
                            out.Properties[k] = PropertyValue::FromBool(b);
                        }
                    } catch (...) {}
                }
                return true;
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 18. ScriptStackComponent
        {
            auto cb = MakeBaseCallbacks<ScriptStackComponent>("ScriptStackComponent");
            cb.CopyFn = [](const ComponentCopyContext& ctx) {
                const auto& srcStack = ctx.SrcRegistry.get<ScriptStackComponent>(ctx.SrcEntity);
                auto& dstStack = ctx.DstRegistry.emplace_or_replace<ScriptStackComponent>(ctx.DstEntity);
                dstStack.Slots = srcStack.Slots;
                for (auto& dstSlot : dstStack.Slots) {
                    dstSlot.Created = false;
                    dstSlot.ActiveEnabled = false;
                    for (auto& [fieldName, targetUUID] : dstSlot.EntityFields) {
                        (void)fieldName;
                        RemapEntityUUID(targetUUID, ctx);
                    }
                }
            };
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& stack = ctx.Registry.get<ScriptStackComponent>(ctx.Entity);
                out.Properties["SlotCount"] = PropertyValue::FromUInt64(stack.Slots.size());
                for (size_t i = 0; i < stack.Slots.size(); ++i) {
                    const auto& slot = stack.Slots[i];
                    const std::string p = "Slots[" + std::to_string(i) + "].";
                    out.Properties[p + "SlotID"] = PropertyValue::FromUInt64(static_cast<u64>(slot.SlotID));
                    out.Properties[p + "ScriptName"] = PropertyValue::FromString(slot.ScriptName);
                    out.Properties[p + "Enabled"] = PropertyValue::FromBool(slot.Enabled);
                    out.Properties[p + "ExecutionOrder"] = PropertyValue::FromInt(slot.ExecutionOrder);
                    for (const auto& [k, v] : slot.FloatFields) out.Properties[p + "FloatFields." + k] = PropertyValue::FromFloat(v);
                    for (const auto& [k, v] : slot.IntFields) out.Properties[p + "IntFields." + k] = PropertyValue::FromInt(v);
                    for (const auto& [k, v] : slot.BoolFields) out.Properties[p + "BoolFields." + k] = PropertyValue::FromBool(v);
                    for (const auto& [k, v] : slot.Vec3Fields) out.Properties[p + "Vec3Fields." + k] = PropertyValue::FromVec3(v);
                    for (const auto& [k, v] : slot.StringFields) out.Properties[p + "StringFields." + k] = PropertyValue::FromString(v);
                    for (const auto& [k, v] : slot.EntityFields) out.Properties[p + "EntityFields." + k] = PropertyValue::FromUInt64(static_cast<u64>(v));
                }
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& stack = EnsureComp<ScriptStackComponent>(ctx.Registry, ctx.Entity);
                if (const auto* countProp = FindProp(tree, "SlotCount")) {
                    const size_t count = static_cast<size_t>(std::min<uint64_t>(countProp->AsUInt64(0), 256ull));
                    stack.Slots.resize(count);
                    for (auto& slot : stack.Slots) {
                        slot.FloatFields.clear();
                        slot.IntFields.clear();
                        slot.BoolFields.clear();
                        slot.Vec3Fields.clear();
                        slot.StringFields.clear();
                        slot.EntityFields.clear();
                        slot.Created = false;
                        slot.ActiveEnabled = false;
                    }
                }
                for (const auto& [path, val] : tree.Properties) {
                    if (!path.starts_with("Slots[")) continue;
                    const size_t closeBracket = path.find("].", 6);
                    if (closeBracket == std::string::npos) continue;
                    size_t idx = 0;
                    try { idx = std::stoul(path.substr(6, closeBracket - 6)); } catch (...) { continue; }
                    if (idx >= 256) continue;
                    if (idx >= stack.Slots.size()) stack.Slots.resize(idx + 1);
                    auto& slot = stack.Slots[idx];
                    const std::string_view rem = std::string_view(path).substr(closeBracket + 2);
                    if (rem == "SlotID") {
                        const u64 sid = val.AsUInt64(0);
                        if (sid != 0) slot.SlotID = UUID(sid);
                    } else if (rem == "ScriptName") slot.ScriptName = val.AsString();
                    else if (rem == "Enabled") slot.Enabled = val.AsBool(slot.Enabled);
                    else if (rem == "ExecutionOrder") slot.ExecutionOrder = static_cast<int32_t>(val.AsInt(slot.ExecutionOrder));
                    else if (rem.starts_with("FloatFields.")) slot.FloatFields[std::string(rem.substr(12))] = val.AsFloat();
                    else if (rem.starts_with("IntFields.")) slot.IntFields[std::string(rem.substr(10))] = static_cast<int>(val.AsInt());
                    else if (rem.starts_with("BoolFields.")) slot.BoolFields[std::string(rem.substr(11))] = val.AsBool();
                    else if (rem.starts_with("Vec3Fields.")) slot.Vec3Fields[std::string(rem.substr(11))] = val.AsVec3();
                    else if (rem.starts_with("StringFields.")) slot.StringFields[std::string(rem.substr(13))] = val.AsString();
                    else if (rem.starts_with("EntityFields.")) {
                        UUID target(val.AsUInt64(0));
                        RemapOptionalUUID(target, ctx.EntityUUIDMap, ctx.Registry);
                        slot.EntityFields[std::string(rem.substr(13))] = target;
                    }
                }
                NotifyScriptSlotMutated();
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext& ctx, const ComponentPropertyTree& tree, std::ostream& out) {
                if (ctx.Registry.valid(ctx.Entity) && ctx.Registry.all_of<ScriptStackComponent>(ctx.Entity)) {
                    WriteScriptStackComponent(out, ctx.Registry.get<ScriptStackComponent>(ctx.Entity));
                    return true;
                }
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                ComponentReadContext rctx{ tempReg, tempEnt, nullptr, false, nullptr };
                if (!SceneComponentCodec::ReadComponentTree(rctx, tree)) return false;
                WriteScriptStackComponent(out, tempReg.get<ScriptStackComponent>(tempEnt));
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "ScriptStackComponent";
                ScriptStackComponent parsed;
                ScriptStackParserState state;
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty() || trimmed[0] == '#') continue;
                    ReadScriptStackComponentLine(line, trimmed, parsed.Slots, state);
                }
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                tempReg.emplace<ScriptStackComponent>(tempEnt, std::move(parsed));
                ComponentWriteContext wctx{ tempReg, tempEnt, nullptr, false };
                return SceneComponentCodec::WriteComponentTree(wctx, "ScriptStackComponent", out);
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 19. AudioListenerComponent
        RegisterSimpleTreeCodec<AudioListenerComponent>(
            codecs, "AudioListenerComponent",
            [](const ComponentWriteContext&, const AudioListenerComponent& c, ComponentPropertyTree& out) {
                out.Properties["Active"] = PropertyValue::FromBool(c.Active);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, AudioListenerComponent& c) {
                if (const auto* p = FindProp(tree, "Active")) c.Active = p->AsBool(c.Active);
            },
            [](const AudioListenerComponent& c, std::ostream& out) {
                out << "    AudioListenerComponent:\n      Active: " << (c.Active ? "true" : "false") << "\n";
            },
            [](const std::string& trimmed, AudioListenerComponent& c) {
                if (trimmed.rfind("Active:", 0) == 0) c.Active = (CodecYaml::Trim(trimmed.substr(7)) == "true");
            });

        // 20. AudioSourceComponent
        RegisterSimpleTreeCodec<AudioSourceComponent>(
            codecs, "AudioSourceComponent",
            [](const ComponentWriteContext&, const AudioSourceComponent& c, ComponentPropertyTree& out) {
                out.Properties["AssetPath"] = PropertyValue::FromString(c.AssetPath);
                out.Properties["Volume"] = PropertyValue::FromFloat(c.Volume);
                out.Properties["Pitch"] = PropertyValue::FromFloat(c.Pitch);
                out.Properties["Loop"] = PropertyValue::FromBool(c.Loop);
                out.Properties["PlayOnAwake"] = PropertyValue::FromBool(c.PlayOnAwake);
                out.Properties["Spatialized"] = PropertyValue::FromBool(c.Spatialized);
                out.Properties["AttenuationModel"] = PropertyValue::FromInt(static_cast<int>(c.Attenuation));
                out.Properties["MinDistance"] = PropertyValue::FromFloat(c.MinDistance);
                out.Properties["MaxDistance"] = PropertyValue::FromFloat(c.MaxDistance);
                out.Properties["RollOff"] = PropertyValue::FromFloat(c.RollOff);
                out.Properties["InnerAngle"] = PropertyValue::FromFloat(c.InnerAngle);
                out.Properties["OuterAngle"] = PropertyValue::FromFloat(c.OuterAngle);
                out.Properties["OuterGain"] = PropertyValue::FromFloat(c.OuterGain);
                out.Properties["DopplerFactor"] = PropertyValue::FromFloat(c.DopplerFactor);
                out.Properties["OcclusionEnabled"] = PropertyValue::FromBool(c.OcclusionEnabled);
                out.Properties["OcclusionGain"] = PropertyValue::FromFloat(c.OcclusionGain);
                out.Properties["OcclusionSmoothing"] = PropertyValue::FromFloat(c.OcclusionSmoothing);
                out.Properties["OcclusionLayerMask"] = PropertyValue::FromUInt64(c.OcclusionLayerMask);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, AudioSourceComponent& c) {
                if (const auto* p = FindProp(tree, "AssetPath")) c.AssetPath = p->AsString();
                if (const auto* p = FindProp(tree, "Volume")) c.Volume = p->AsFloat(c.Volume);
                if (const auto* p = FindProp(tree, "Pitch")) c.Pitch = p->AsFloat(c.Pitch);
                if (const auto* p = FindProp(tree, "Loop")) c.Loop = p->AsBool(c.Loop);
                if (const auto* p = FindProp(tree, "PlayOnAwake")) c.PlayOnAwake = p->AsBool(c.PlayOnAwake);
                if (const auto* p = FindProp(tree, "Spatialized")) c.Spatialized = p->AsBool(c.Spatialized);
                if (const auto* p = FindProp(tree, "AttenuationModel")) c.Attenuation = static_cast<AttenuationModel>(p->AsInt(static_cast<int>(c.Attenuation)));
                if (const auto* p = FindProp(tree, "MinDistance")) c.MinDistance = p->AsFloat(c.MinDistance);
                if (const auto* p = FindProp(tree, "MaxDistance")) c.MaxDistance = p->AsFloat(c.MaxDistance);
                if (const auto* p = FindProp(tree, "RollOff")) c.RollOff = p->AsFloat(c.RollOff);
                if (const auto* p = FindProp(tree, "InnerAngle")) c.InnerAngle = p->AsFloat(c.InnerAngle);
                if (const auto* p = FindProp(tree, "OuterAngle")) c.OuterAngle = p->AsFloat(c.OuterAngle);
                if (const auto* p = FindProp(tree, "OuterGain")) c.OuterGain = p->AsFloat(c.OuterGain);
                if (const auto* p = FindProp(tree, "DopplerFactor")) c.DopplerFactor = p->AsFloat(c.DopplerFactor);
                if (const auto* p = FindProp(tree, "OcclusionEnabled")) c.OcclusionEnabled = p->AsBool(c.OcclusionEnabled);
                if (const auto* p = FindProp(tree, "OcclusionGain")) c.OcclusionGain = p->AsFloat(c.OcclusionGain);
                if (const auto* p = FindProp(tree, "OcclusionSmoothing")) c.OcclusionSmoothing = p->AsFloat(c.OcclusionSmoothing);
                if (const auto* p = FindProp(tree, "OcclusionLayerMask")) c.OcclusionLayerMask = static_cast<uint32_t>(p->AsUInt64(c.OcclusionLayerMask));
            },
            [](const AudioSourceComponent& asc, std::ostream& out) {
                out << "    AudioSourceComponent:\n";
                out << "      AssetPath: " << asc.AssetPath << "\n";
                out << "      Volume: " << asc.Volume << "\n";
                out << "      Pitch: " << asc.Pitch << "\n";
                out << "      Loop: " << (asc.Loop ? "true" : "false") << "\n";
                out << "      PlayOnAwake: " << (asc.PlayOnAwake ? "true" : "false") << "\n";
                out << "      Spatialized: " << (asc.Spatialized ? "true" : "false") << "\n";
                out << "      AttenuationModel: " << static_cast<int>(asc.Attenuation) << "\n";
                out << "      MinDistance: " << asc.MinDistance << "\n";
                out << "      MaxDistance: " << asc.MaxDistance << "\n";
                out << "      RollOff: " << asc.RollOff << "\n";
                out << "      InnerAngle: " << asc.InnerAngle << "\n";
                out << "      OuterAngle: " << asc.OuterAngle << "\n";
                out << "      OuterGain: " << asc.OuterGain << "\n";
                out << "      DopplerFactor: " << asc.DopplerFactor << "\n";
                out << "      OcclusionEnabled: " << (asc.OcclusionEnabled ? "true" : "false") << "\n";
                out << "      OcclusionGain: " << asc.OcclusionGain << "\n";
                out << "      OcclusionSmoothing: " << asc.OcclusionSmoothing << "\n";
                out << "      OcclusionLayerMask: " << asc.OcclusionLayerMask << "\n";
            },
            [](const std::string& trimmed, AudioSourceComponent& asc) {
                try {
                    if (trimmed.rfind("AssetPath:", 0) == 0) asc.AssetPath = CodecYaml::Trim(trimmed.substr(10));
                    else if (trimmed.rfind("Volume:", 0) == 0) asc.Volume = std::stof(CodecYaml::Trim(trimmed.substr(7)));
                    else if (trimmed.rfind("Pitch:", 0) == 0) asc.Pitch = std::stof(CodecYaml::Trim(trimmed.substr(6)));
                    else if (trimmed.rfind("Loop:", 0) == 0) asc.Loop = (CodecYaml::Trim(trimmed.substr(5)) == "true");
                    else if (trimmed.rfind("PlayOnAwake:", 0) == 0) asc.PlayOnAwake = (CodecYaml::Trim(trimmed.substr(12)) == "true");
                    else if (trimmed.rfind("Spatialized:", 0) == 0) asc.Spatialized = (CodecYaml::Trim(trimmed.substr(12)) == "true");
                    else if (trimmed.rfind("AttenuationModel:", 0) == 0) asc.Attenuation = static_cast<AttenuationModel>(std::stoi(CodecYaml::Trim(trimmed.substr(17))));
                    else if (trimmed.rfind("MinDistance:", 0) == 0) asc.MinDistance = std::stof(CodecYaml::Trim(trimmed.substr(12)));
                    else if (trimmed.rfind("MaxDistance:", 0) == 0) asc.MaxDistance = std::stof(CodecYaml::Trim(trimmed.substr(12)));
                    else if (trimmed.rfind("RollOff:", 0) == 0) asc.RollOff = std::stof(CodecYaml::Trim(trimmed.substr(8)));
                    else if (trimmed.rfind("InnerAngle:", 0) == 0) asc.InnerAngle = std::stof(CodecYaml::Trim(trimmed.substr(11)));
                    else if (trimmed.rfind("OuterAngle:", 0) == 0) asc.OuterAngle = std::stof(CodecYaml::Trim(trimmed.substr(11)));
                    else if (trimmed.rfind("OuterGain:", 0) == 0) asc.OuterGain = std::stof(CodecYaml::Trim(trimmed.substr(10)));
                    else if (trimmed.rfind("DopplerFactor:", 0) == 0) asc.DopplerFactor = std::stof(CodecYaml::Trim(trimmed.substr(14)));
                    else if (trimmed.rfind("OcclusionEnabled:", 0) == 0) asc.OcclusionEnabled = (CodecYaml::Trim(trimmed.substr(17)) == "true");
                    else if (trimmed.rfind("OcclusionGain:", 0) == 0) asc.OcclusionGain = std::stof(CodecYaml::Trim(trimmed.substr(14)));
                    else if (trimmed.rfind("OcclusionSmoothing:", 0) == 0) asc.OcclusionSmoothing = std::stof(CodecYaml::Trim(trimmed.substr(19)));
                    else if (trimmed.rfind("OcclusionLayerMask:", 0) == 0) asc.OcclusionLayerMask = static_cast<uint32_t>(std::stoull(CodecYaml::Trim(trimmed.substr(19))));
                } catch (...) {}
            },
            [](const ComponentCopyContext& ctx) {
                const auto& srcAsc = ctx.SrcRegistry.get<AudioSourceComponent>(ctx.SrcEntity);
                auto& dstAsc = ctx.DstRegistry.emplace_or_replace<AudioSourceComponent>(ctx.DstEntity);
                dstAsc.AssetPath = srcAsc.AssetPath;
                dstAsc.Volume = srcAsc.Volume;
                dstAsc.Pitch = srcAsc.Pitch;
                dstAsc.Loop = srcAsc.Loop;
                dstAsc.PlayOnAwake = srcAsc.PlayOnAwake;
                dstAsc.Spatialized = srcAsc.Spatialized;
                dstAsc.Attenuation = srcAsc.Attenuation;
                dstAsc.MinDistance = srcAsc.MinDistance;
                dstAsc.MaxDistance = srcAsc.MaxDistance;
                dstAsc.RollOff = srcAsc.RollOff;
                dstAsc.InnerAngle = srcAsc.InnerAngle;
                dstAsc.OuterAngle = srcAsc.OuterAngle;
                dstAsc.OuterGain = srcAsc.OuterGain;
                dstAsc.DopplerFactor = srcAsc.DopplerFactor;
                dstAsc.OcclusionEnabled = srcAsc.OcclusionEnabled;
                dstAsc.OcclusionGain = srcAsc.OcclusionGain;
                dstAsc.OcclusionSmoothing = srcAsc.OcclusionSmoothing;
                dstAsc.OcclusionLayerMask = srcAsc.OcclusionLayerMask;
            });

        // 21. SkeletalMeshComponent
        RegisterSimpleTreeCodec<SkeletalMeshComponent>(
            codecs, "SkeletalMeshComponent",
            [](const ComponentWriteContext&, const SkeletalMeshComponent& smc, ComponentPropertyTree& out) {
                out.Properties["AssetPath"] = PropertyValue::FromString(smc.AssetPath);
                out.Properties["SkeletonPath"] = PropertyValue::FromString(smc.SkeletonPath);
                out.Properties["PatternMode"] = PropertyValue::FromInt(smc.PatternMode);
                out.Properties["TileScale"] = PropertyValue::FromFloat(smc.TileScale);
                out.Properties["Color1"] = PropertyValue::FromVec4(smc.Color1);
                out.Properties["Color2"] = PropertyValue::FromVec4(smc.Color2);
                out.Properties["CastShadows"] = PropertyValue::FromBool(smc.CastShadows);
                out.Properties["Visible"] = PropertyValue::FromBool(smc.Visible);
                out.Properties["ReceiveDecals"] = PropertyValue::FromBool(smc.ReceiveDecals);
                out.Properties["DecalReceiverMask"] = PropertyValue::FromUInt64(static_cast<uint64_t>(smc.DecalReceiverMask));
                for (const auto& [slotId, matRef] : smc.MaterialOverrides) {
                    out.Properties["MaterialOverrides." + slotId] = PropertyValue::FromString(matRef);
                }
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, SkeletalMeshComponent& smc) {
                if (const auto* p = FindProp(tree, "AssetPath")) smc.AssetPath = p->AsString();
                if (const auto* p = FindProp(tree, "SkeletonPath")) smc.SkeletonPath = p->AsString();
                if (const auto* p = FindProp(tree, "PatternMode")) smc.PatternMode = static_cast<int>(p->AsInt(smc.PatternMode));
                if (const auto* p = FindProp(tree, "TileScale")) smc.TileScale = p->AsFloat(smc.TileScale);
                if (const auto* p = FindProp(tree, "Color1")) smc.Color1 = p->AsVec4(smc.Color1);
                if (const auto* p = FindProp(tree, "Color2")) smc.Color2 = p->AsVec4(smc.Color2);
                if (const auto* p = FindProp(tree, "CastShadows")) smc.CastShadows = p->AsBool(smc.CastShadows);
                if (const auto* p = FindProp(tree, "Visible")) smc.Visible = p->AsBool(smc.Visible);
                if (const auto* p = FindProp(tree, "ReceiveDecals")) smc.ReceiveDecals = p->AsBool(smc.ReceiveDecals);
                if (const auto* p = FindProp(tree, "DecalReceiverMask")) {
                    smc.DecalReceiverMask = static_cast<uint32_t>(p->AsUInt64(smc.DecalReceiverMask));
                }
                smc.MaterialOverrides.clear();
                for (const auto& [path, val] : tree.Properties) {
                    if (path.starts_with("MaterialOverrides.")) {
                        const std::string slotId = path.substr(18);
                        if (!slotId.empty() && !val.AsString().empty()) smc.MaterialOverrides[slotId] = val.AsString();
                    }
                }
            },
            [](const SkeletalMeshComponent& smc, std::ostream& out) {
                out << "    SkeletalMeshComponent:\n";
                WriteAnimationComponentBindingLines(out, &smc, nullptr);
                out << "      AssetPath: " << smc.AssetPath << "\n";
                if (!smc.SkeletonPath.empty()) out << "      SkeletonPath: " << smc.SkeletonPath << "\n";
                out << "      PatternMode: " << smc.PatternMode << "\n";
                out << "      TileScale: " << smc.TileScale << "\n";
                CodecYaml::WriteVec4(out, "Color1", smc.Color1);
                CodecYaml::WriteVec4(out, "Color2", smc.Color2);
                out << "      CastShadows: " << (smc.CastShadows ? "true" : "false") << "\n";
                out << "      Visible: " << (smc.Visible ? "true" : "false") << "\n";
                out << "      ReceiveDecals: " << (smc.ReceiveDecals ? "true" : "false") << "\n";
                out << "      DecalReceiverMask: " << smc.DecalReceiverMask << "\n";
            },
            [](const std::string& trimmed, SkeletalMeshComponent& smc) {
                try {
                    glm::vec4 c4{ 0.0f };
                    if (trimmed.rfind("AssetPath:", 0) == 0) smc.AssetPath = CodecYaml::Trim(trimmed.substr(10));
                    else if (trimmed.rfind("SkeletonPath:", 0) == 0) smc.SkeletonPath = CodecYaml::Trim(trimmed.substr(13));
                    else if (trimmed.rfind("MaterialOverride:", 0) == 0) {
                        const std::string rest = CodecYaml::Trim(trimmed.substr(17));
                        const auto sp = rest.find(' ');
                        if (sp != std::string::npos) {
                            const std::string slotId = CodecYaml::Trim(rest.substr(0, sp));
                            const std::string matRef = CodecYaml::Trim(rest.substr(sp + 1));
                            if (!slotId.empty() && !matRef.empty()) smc.MaterialOverrides[slotId] = matRef;
                        }
                    } else if (trimmed.rfind("PatternMode:", 0) == 0) smc.PatternMode = std::stoi(CodecYaml::Trim(trimmed.substr(12)));
                    else if (trimmed.rfind("TileScale:", 0) == 0) smc.TileScale = std::stof(CodecYaml::Trim(trimmed.substr(10)));
                    else if (trimmed.rfind("Color1:", 0) == 0 && CodecYaml::ParseVec4(trimmed.substr(7), c4)) smc.Color1 = c4;
                    else if (trimmed.rfind("Color2:", 0) == 0 && CodecYaml::ParseVec4(trimmed.substr(7), c4)) smc.Color2 = c4;
                    else if (trimmed.rfind("CastShadows:", 0) == 0) smc.CastShadows = (CodecYaml::Trim(trimmed.substr(12)) == "true");
                    else if (trimmed.rfind("Visible:", 0) == 0) smc.Visible = (CodecYaml::Trim(trimmed.substr(8)) == "true");
                    else if (trimmed.rfind("ReceiveDecals:", 0) == 0) smc.ReceiveDecals = (CodecYaml::Trim(trimmed.substr(14)) == "true");
                    else if (trimmed.rfind("DecalReceiverMask:", 0) == 0) smc.DecalReceiverMask = static_cast<uint32_t>(std::stoull(CodecYaml::Trim(trimmed.substr(18)), nullptr, 0));
                } catch (...) {}
            });

        // 22. AnimatorComponent
        {
            auto cb = MakeBaseCallbacks<AnimatorComponent>("AnimatorComponent");
            cb.CopyFn = [](const ComponentCopyContext& ctx) {
                const auto& srcAc = ctx.SrcRegistry.get<AnimatorComponent>(ctx.SrcEntity);
                auto& dstAc = ctx.DstRegistry.emplace_or_replace<AnimatorComponent>(ctx.DstEntity, srcAc);
                dstAc.LastTickIndex = 0;
                if (dstAc.AnimatorInstance) {
                    dstAc.AnimatorInstance->Reset();
                    dstAc.AnimatorInstance->Update(0.0f);
                }
            };
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& ac = ctx.Registry.get<AnimatorComponent>(ctx.Entity);
                if (!ac.AnimatorInstance && !ac.BindingDiagnostic.empty()) {
                    if (const auto* uctx = GetWriteUserCtx(ctx); uctx && uctx->WriteError) {
                        *uctx->WriteError = ac.BindingDiagnostic;
                    }
                    return false;
                }
                out.Properties["ControllerPath"] = PropertyValue::FromString(ac.ControllerPath);
                out.Properties["IsUnique"] = PropertyValue::FromBool(ac.IsUnique);
                out.Properties["Playing"] = PropertyValue::FromBool(ac.Playing);
                out.Properties["PlaybackSpeed"] = PropertyValue::FromFloat(ac.PlaybackSpeed);
                out.Properties["ApplyRootMotion"] = PropertyValue::FromBool(ac.ApplyRootMotion);
                out.Properties["AllowSceneEventDispatch"] = PropertyValue::FromBool(ac.AllowSceneEventDispatch);
                out.Properties["RequiresPrePhysicsPose"] = PropertyValue::FromBool(ac.RequiresPrePhysicsPose);
                out.Properties["ActiveBoneCount"] = PropertyValue::FromUInt64(ac.ActiveBoneCount);
                out.Properties["PresentationPoseIntervalTicks"] = PropertyValue::FromUInt64(ac.PresentationPoseIntervalTicks);
                out.Properties["UseCameraPresentationLOD"] = PropertyValue::FromBool(ac.UseCameraPresentationLOD);
                out.Properties["RequiredBoneCount"] = PropertyValue::FromUInt64(ac.RequiredBoneNames.size());
                for (size_t i = 0; i < ac.RequiredBoneNames.size(); ++i) {
                    out.Properties["RequiredBoneNames[" + std::to_string(i) + "]"] =
                        PropertyValue::FromString(ac.RequiredBoneNames[i]);
                }
                out.Properties["Speed"] = PropertyValue::FromFloat(ac.Speed);
                out.Properties["IsGrounded"] = PropertyValue::FromBool(ac.IsGrounded);
                out.Properties["VerticalVelocity"] = PropertyValue::FromFloat(ac.VerticalVelocity);
                for (const auto& [k, v] : ac.FloatOverrides) out.Properties["FloatOverrides." + k] = PropertyValue::FromFloat(v);
                for (const auto& [k, v] : ac.IntOverrides) out.Properties["IntOverrides." + k] = PropertyValue::FromInt(v);
                for (const auto& [k, v] : ac.BoolOverrides) out.Properties["BoolOverrides." + k] = PropertyValue::FromBool(v);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& ac = EnsureComp<AnimatorComponent>(ctx.Registry, ctx.Entity);
                if (const auto* p = FindProp(tree, "ControllerPath")) ac.ControllerPath = p->AsString();
                if (const auto* p = FindProp(tree, "IsUnique")) ac.IsUnique = p->AsBool(ac.IsUnique);
                if (const auto* p = FindProp(tree, "Playing")) ac.Playing = p->AsBool(ac.Playing);
                if (const auto* p = FindProp(tree, "PlaybackSpeed")) ac.PlaybackSpeed = p->AsFloat(ac.PlaybackSpeed);
                if (const auto* p = FindProp(tree, "ApplyRootMotion")) ac.ApplyRootMotion = p->AsBool(ac.ApplyRootMotion);
                if (const auto* p = FindProp(tree, "AllowSceneEventDispatch")) ac.AllowSceneEventDispatch = p->AsBool(ac.AllowSceneEventDispatch);
                if (const auto* p = FindProp(tree, "RequiresPrePhysicsPose")) ac.RequiresPrePhysicsPose = p->AsBool(ac.RequiresPrePhysicsPose);
                if (const auto* p = FindProp(tree, "ActiveBoneCount")) {
                    ac.ActiveBoneCount = static_cast<uint32_t>(std::min<uint64_t>(p->AsUInt64(0), 65535ull));
                    ac.CachedLODInputHash = 0;
                }
                if (const auto* p = FindProp(tree, "PresentationPoseIntervalTicks")) {
                    ac.PresentationPoseIntervalTicks = static_cast<uint32_t>(std::min<uint64_t>(p->AsUInt64(0), 65535ull));
                }
                if (const auto* p = FindProp(tree, "UseCameraPresentationLOD")) {
                    ac.UseCameraPresentationLOD = p->AsBool(ac.UseCameraPresentationLOD);
                }
                if (const auto* p = FindProp(tree, "RequiredBoneCount")) {
                    const size_t n = static_cast<size_t>(std::min<uint64_t>(p->AsUInt64(0), 1024ull));
                    ac.RequiredBoneNames.clear();
                    ac.RequiredBoneNames.resize(n);
                    ac.CachedLODInputHash = 0;
                }
                ac.FloatOverrides.clear();
                ac.IntOverrides.clear();
                ac.BoolOverrides.clear();
                if (const auto* p = FindProp(tree, "Speed")) { ac.Speed = p->AsFloat(ac.Speed); ac.FloatOverrides["Speed"] = ac.Speed; }
                if (const auto* p = FindProp(tree, "IsGrounded")) { ac.IsGrounded = p->AsBool(ac.IsGrounded); ac.BoolOverrides["IsGrounded"] = ac.IsGrounded; }
                if (const auto* p = FindProp(tree, "VerticalVelocity")) { ac.VerticalVelocity = p->AsFloat(ac.VerticalVelocity); ac.FloatOverrides["VerticalVelocity"] = ac.VerticalVelocity; }
                for (const auto& [path, val] : tree.Properties) {
                    if (path.starts_with("RequiredBoneNames[")) {
                        const size_t closeB = path.find(']', 18);
                        if (closeB != std::string::npos) {
                            try {
                                const size_t idx = std::stoul(path.substr(18, closeB - 18));
                                if (idx < 1024) {
                                    if (idx >= ac.RequiredBoneNames.size()) ac.RequiredBoneNames.resize(idx + 1);
                                    ac.RequiredBoneNames[idx] = val.AsString();
                                    ac.CachedLODInputHash = 0;
                                }
                            } catch (...) {}
                        }
                    } else if (path.starts_with("FloatOverrides.")) ac.FloatOverrides[path.substr(15)] = val.AsFloat();
                    else if (path.starts_with("IntOverrides.")) ac.IntOverrides[path.substr(13)] = static_cast<int32_t>(val.AsInt());
                    else if (path.starts_with("BoolOverrides.")) ac.BoolOverrides[path.substr(14)] = val.AsBool();
                }
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext& ctx, const ComponentPropertyTree& tree, std::ostream& out) {
                auto writeFromAc = [&](const AnimatorComponent& ac) {
                    std::string diag;
                    if (!WriteAnimationComponentBindingLines(out, nullptr, &ac, &diag)) {
                        if (const auto* uctx = GetWriteUserCtx(ctx); uctx && uctx->WriteError) *uctx->WriteError = diag;
                        return false;
                    }
                    out << "    AnimatorComponent:\n";
                    out << "      ControllerPath: " << ac.ControllerPath << "\n";
                    out << "      IsUnique: " << (ac.IsUnique ? "true" : "false") << "\n";
                    out << "      Playing: " << (ac.Playing ? "true" : "false") << "\n";
                    out << "      PlaybackSpeed: " << ac.PlaybackSpeed << "\n";
                    out << "      ApplyRootMotion: " << (ac.ApplyRootMotion ? "true" : "false") << "\n";
                    out << "      AllowSceneEventDispatch: " << (ac.AllowSceneEventDispatch ? "true" : "false") << "\n";
                    out << "      RequiresPrePhysicsPose: " << (ac.RequiresPrePhysicsPose ? "true" : "false") << "\n";
                    out << "      ActiveBoneCount: " << ac.ActiveBoneCount << "\n";
                    out << "      PresentationPoseIntervalTicks: " << ac.PresentationPoseIntervalTicks << "\n";
                    out << "      UseCameraPresentationLOD: " << (ac.UseCameraPresentationLOD ? "true" : "false") << "\n";
                    for (const auto& boneName : ac.RequiredBoneNames) {
                        if (!boneName.empty()) {
                            out << "      RequiredBone: " << boneName << "\n";
                        }
                    }
                    out << "      Speed: " << ac.Speed << "\n";
                    out << "      IsGrounded: " << (ac.IsGrounded ? "true" : "false") << "\n";
                    out << "      VerticalVelocity: " << ac.VerticalVelocity << "\n";
                    std::vector<std::string> fk, ik, bk;
                    for (const auto& [p, _] : ac.FloatOverrides) fk.push_back(p);
                    for (const auto& [p, _] : ac.IntOverrides) ik.push_back(p);
                    for (const auto& [p, _] : ac.BoolOverrides) bk.push_back(p);
                    std::sort(fk.begin(), fk.end());
                    std::sort(ik.begin(), ik.end());
                    std::sort(bk.begin(), bk.end());
                    for (const auto& p : fk) out << "      FloatOverride: " << p << " " << ac.FloatOverrides.at(p) << "\n";
                    for (const auto& p : ik) out << "      IntOverride: " << p << " " << ac.IntOverrides.at(p) << "\n";
                    for (const auto& p : bk) out << "      BoolOverride: " << p << " " << (ac.BoolOverrides.at(p) ? "true" : "false") << "\n";
                    return true;
                };
                if (ctx.Registry.valid(ctx.Entity) && ctx.Registry.all_of<AnimatorComponent>(ctx.Entity)) {
                    return writeFromAc(ctx.Registry.get<AnimatorComponent>(ctx.Entity));
                }
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                ComponentReadContext rctx{ tempReg, tempEnt, nullptr, false, nullptr };
                if (!SceneComponentCodec::ReadComponentTree(rctx, tree)) return false;
                return writeFromAc(tempReg.get<AnimatorComponent>(tempEnt));
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "AnimatorComponent";
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    try {
                        if (trimmed.rfind("ControllerPath:", 0) == 0) out.Properties["ControllerPath"] = PropertyValue::FromString(CodecYaml::Trim(trimmed.substr(15)));
                        else if (trimmed.rfind("IsUnique:", 0) == 0) out.Properties["IsUnique"] = PropertyValue::FromBool(CodecYaml::Trim(trimmed.substr(9)) == "true");
                        else if (trimmed.rfind("Playing:", 0) == 0) out.Properties["Playing"] = PropertyValue::FromBool(CodecYaml::Trim(trimmed.substr(8)) == "true");
                        else if (trimmed.rfind("PlaybackSpeed:", 0) == 0) out.Properties["PlaybackSpeed"] = PropertyValue::FromFloat(std::stof(CodecYaml::Trim(trimmed.substr(14))));
                        else if (trimmed.rfind("ApplyRootMotion:", 0) == 0) out.Properties["ApplyRootMotion"] = PropertyValue::FromBool(CodecYaml::Trim(trimmed.substr(16)) == "true");
                        else if (trimmed.rfind("AllowSceneEventDispatch:", 0) == 0) out.Properties["AllowSceneEventDispatch"] = PropertyValue::FromBool(CodecYaml::Trim(trimmed.substr(24)) == "true");
                        else if (trimmed.rfind("RequiresPrePhysicsPose:", 0) == 0) out.Properties["RequiresPrePhysicsPose"] = PropertyValue::FromBool(CodecYaml::Trim(trimmed.substr(23)) == "true");
                        else if (trimmed.rfind("ActiveBoneCount:", 0) == 0) out.Properties["ActiveBoneCount"] = PropertyValue::FromUInt64(std::stoull(CodecYaml::Trim(trimmed.substr(16))));
                        else if (trimmed.rfind("PresentationPoseIntervalTicks:", 0) == 0) out.Properties["PresentationPoseIntervalTicks"] = PropertyValue::FromUInt64(std::stoull(CodecYaml::Trim(trimmed.substr(30))));
                        else if (trimmed.rfind("UseCameraPresentationLOD:", 0) == 0) out.Properties["UseCameraPresentationLOD"] = PropertyValue::FromBool(CodecYaml::Trim(trimmed.substr(25)) == "true");
                        else if (trimmed.rfind("RequiredBone:", 0) == 0) {
                            const std::string bn = CodecYaml::Trim(trimmed.substr(13));
                            if (!bn.empty()) {
                                const uint64_t idx = out.Properties.contains("RequiredBoneCount")
                                    ? out.Properties["RequiredBoneCount"].AsUInt64(0)
                                    : 0ull;
                                out.Properties["RequiredBoneNames[" + std::to_string(idx) + "]"] = PropertyValue::FromString(bn);
                                out.Properties["RequiredBoneCount"] = PropertyValue::FromUInt64(idx + 1ull);
                            }
                        } else if (trimmed.rfind("Speed:", 0) == 0) {
                            const float v = std::stof(CodecYaml::Trim(trimmed.substr(6)));
                            out.Properties["Speed"] = PropertyValue::FromFloat(v);
                            out.Properties["FloatOverrides.Speed"] = PropertyValue::FromFloat(v);
                        } else if (trimmed.rfind("IsGrounded:", 0) == 0) {
                            const bool b = (CodecYaml::Trim(trimmed.substr(11)) == "true");
                            out.Properties["IsGrounded"] = PropertyValue::FromBool(b);
                            out.Properties["BoolOverrides.IsGrounded"] = PropertyValue::FromBool(b);
                        } else if (trimmed.rfind("VerticalVelocity:", 0) == 0) {
                            const float v = std::stof(CodecYaml::Trim(trimmed.substr(17)));
                            out.Properties["VerticalVelocity"] = PropertyValue::FromFloat(v);
                            out.Properties["FloatOverrides.VerticalVelocity"] = PropertyValue::FromFloat(v);
                        } else if (trimmed.rfind("FloatOverride:", 0) == 0) {
                            const std::string rest = CodecYaml::Trim(trimmed.substr(14));
                            const auto sp = rest.find(' ');
                            if (sp != std::string::npos) out.Properties["FloatOverrides." + rest.substr(0, sp)] = PropertyValue::FromFloat(std::stof(CodecYaml::Trim(rest.substr(sp + 1))));
                        } else if (trimmed.rfind("IntOverride:", 0) == 0) {
                            const std::string rest = CodecYaml::Trim(trimmed.substr(12));
                            const auto sp = rest.find(' ');
                            if (sp != std::string::npos) out.Properties["IntOverrides." + rest.substr(0, sp)] = PropertyValue::FromInt(std::stoi(CodecYaml::Trim(rest.substr(sp + 1))));
                        } else if (trimmed.rfind("BoolOverride:", 0) == 0) {
                            const std::string rest = CodecYaml::Trim(trimmed.substr(13));
                            const auto sp = rest.find(' ');
                            if (sp != std::string::npos) out.Properties["BoolOverrides." + rest.substr(0, sp)] = PropertyValue::FromBool(CodecYaml::Trim(rest.substr(sp + 1)) == "true");
                        }
                    } catch (...) {}
                }
                return true;
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 23. CharacterControllerComponent
        RegisterSimpleTreeCodec<CharacterControllerComponent>(
            codecs, "CharacterControllerComponent",
            [](const ComponentWriteContext&, const CharacterControllerComponent& ccc, ComponentPropertyTree& out) {
                out.Properties["WalkSpeed"] = PropertyValue::FromFloat(ccc.WalkSpeed);
                out.Properties["RunSpeed"] = PropertyValue::FromFloat(ccc.RunSpeed);
                out.Properties["JumpSpeed"] = PropertyValue::FromFloat(ccc.JumpSpeed);
                out.Properties["TurnSmoothing"] = PropertyValue::FromFloat(ccc.TurnSmoothing);
                out.Properties["OrientRotationToMovement"] = PropertyValue::FromBool(ccc.OrientRotationToMovement);
                out.Properties["Settings.Radius"] = PropertyValue::FromFloat(ccc.Settings.Radius);
                out.Properties["Settings.HalfHeight"] = PropertyValue::FromFloat(ccc.Settings.HalfHeight);
                out.Properties["Settings.Mass"] = PropertyValue::FromFloat(ccc.Settings.Mass);
                out.Properties["Settings.MaxSlopeAngle"] = PropertyValue::FromFloat(ccc.Settings.MaxSlopeAngle);
                out.Properties["Settings.StepOffset"] = PropertyValue::FromFloat(ccc.Settings.StepOffset);
                out.Properties["Settings.CoyoteTimeSeconds"] = PropertyValue::FromFloat(ccc.Settings.CoyoteTimeSeconds);
                out.Properties["Settings.JumpBufferSeconds"] = PropertyValue::FromFloat(ccc.Settings.JumpBufferSeconds);
                out.Properties["Settings.MaxAirJumps"] = PropertyValue::FromUInt64(ccc.Settings.MaxAirJumps);
                out.Properties["Settings.GroundAcceleration"] = PropertyValue::FromFloat(ccc.Settings.GroundAcceleration);
                out.Properties["Settings.GroundDeceleration"] = PropertyValue::FromFloat(ccc.Settings.GroundDeceleration);
                out.Properties["Settings.AirControl"] = PropertyValue::FromFloat(ccc.Settings.AirControl);
                out.Properties["Settings.AirDrag"] = PropertyValue::FromFloat(ccc.Settings.AirDrag);
                out.Properties["ConsumeRootMotion"] = PropertyValue::FromBool(ccc.ConsumeRootMotion);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, CharacterControllerComponent& ccc) {
                if (const auto* p = FindProp(tree, "WalkSpeed")) ccc.WalkSpeed = p->AsFloat(ccc.WalkSpeed);
                if (const auto* p = FindProp(tree, "RunSpeed")) ccc.RunSpeed = p->AsFloat(ccc.RunSpeed);
                if (const auto* p = FindProp(tree, "JumpSpeed")) ccc.JumpSpeed = p->AsFloat(ccc.JumpSpeed);
                if (const auto* p = FindProp(tree, "TurnSmoothing")) ccc.TurnSmoothing = p->AsFloat(ccc.TurnSmoothing);
                if (const auto* p = FindProp(tree, "OrientRotationToMovement")) ccc.OrientRotationToMovement = p->AsBool(ccc.OrientRotationToMovement);
                if (const auto* p = FindProp(tree, "Settings.Radius")) ccc.Settings.Radius = p->AsFloat(ccc.Settings.Radius);
                if (const auto* p = FindProp(tree, "Settings.HalfHeight")) ccc.Settings.HalfHeight = p->AsFloat(ccc.Settings.HalfHeight);
                if (const auto* p = FindProp(tree, "Settings.Mass")) ccc.Settings.Mass = p->AsFloat(ccc.Settings.Mass);
                if (const auto* p = FindProp(tree, "Settings.MaxSlopeAngle")) ccc.Settings.MaxSlopeAngle = p->AsFloat(ccc.Settings.MaxSlopeAngle);
                if (const auto* p = FindProp(tree, "Settings.StepOffset")) ccc.Settings.StepOffset = p->AsFloat(ccc.Settings.StepOffset);
                if (const auto* p = FindProp(tree, "Settings.CoyoteTimeSeconds")) ccc.Settings.CoyoteTimeSeconds = p->AsFloat(ccc.Settings.CoyoteTimeSeconds);
                if (const auto* p = FindProp(tree, "Settings.JumpBufferSeconds")) ccc.Settings.JumpBufferSeconds = p->AsFloat(ccc.Settings.JumpBufferSeconds);
                if (const auto* p = FindProp(tree, "Settings.MaxAirJumps")) ccc.Settings.MaxAirJumps = static_cast<u32>(p->AsUInt64(ccc.Settings.MaxAirJumps));
                if (const auto* p = FindProp(tree, "Settings.GroundAcceleration")) ccc.Settings.GroundAcceleration = p->AsFloat(ccc.Settings.GroundAcceleration);
                if (const auto* p = FindProp(tree, "Settings.GroundDeceleration")) ccc.Settings.GroundDeceleration = p->AsFloat(ccc.Settings.GroundDeceleration);
                if (const auto* p = FindProp(tree, "Settings.AirControl")) ccc.Settings.AirControl = p->AsFloat(ccc.Settings.AirControl);
                if (const auto* p = FindProp(tree, "Settings.AirDrag")) ccc.Settings.AirDrag = p->AsFloat(ccc.Settings.AirDrag);
                if (const auto* p = FindProp(tree, "ConsumeRootMotion")) ccc.ConsumeRootMotion = p->AsBool(ccc.ConsumeRootMotion);
            },
            [](const CharacterControllerComponent& ccc, std::ostream& out) {
                out << "    CharacterControllerComponent:\n";
                out << "      WalkSpeed: " << ccc.WalkSpeed << "\n";
                out << "      RunSpeed: " << ccc.RunSpeed << "\n";
                out << "      JumpSpeed: " << ccc.JumpSpeed << "\n";
                out << "      TurnSmoothing: " << ccc.TurnSmoothing << "\n";
                out << "      OrientRotationToMovement: " << (ccc.OrientRotationToMovement ? "true" : "false") << "\n";
                out << "      Radius: " << ccc.Settings.Radius << "\n";
                out << "      HalfHeight: " << ccc.Settings.HalfHeight << "\n";
                out << "      Mass: " << ccc.Settings.Mass << "\n";
                out << "      MaxSlopeAngle: " << ccc.Settings.MaxSlopeAngle << "\n";
                out << "      StepOffset: " << ccc.Settings.StepOffset << "\n";
                out << "      CoyoteTimeSeconds: " << ccc.Settings.CoyoteTimeSeconds << "\n";
                out << "      JumpBufferSeconds: " << ccc.Settings.JumpBufferSeconds << "\n";
                out << "      MaxAirJumps: " << ccc.Settings.MaxAirJumps << "\n";
                out << "      GroundAcceleration: " << ccc.Settings.GroundAcceleration << "\n";
                out << "      GroundDeceleration: " << ccc.Settings.GroundDeceleration << "\n";
                out << "      AirControl: " << ccc.Settings.AirControl << "\n";
                out << "      AirDrag: " << ccc.Settings.AirDrag << "\n";
                out << "      ConsumeRootMotion: " << (ccc.ConsumeRootMotion ? "true" : "false") << "\n";
            },
            [](const std::string& trimmed, CharacterControllerComponent& ccc) {
                try {
                    if (trimmed.rfind("WalkSpeed:", 0) == 0) ccc.WalkSpeed = std::stof(CodecYaml::Trim(trimmed.substr(10)));
                    else if (trimmed.rfind("RunSpeed:", 0) == 0) ccc.RunSpeed = std::stof(CodecYaml::Trim(trimmed.substr(9)));
                    else if (trimmed.rfind("JumpSpeed:", 0) == 0) ccc.JumpSpeed = std::stof(CodecYaml::Trim(trimmed.substr(10)));
                    else if (trimmed.rfind("TurnSmoothing:", 0) == 0) ccc.TurnSmoothing = std::stof(CodecYaml::Trim(trimmed.substr(14)));
                    else if (trimmed.rfind("OrientRotationToMovement:", 0) == 0) ccc.OrientRotationToMovement = (CodecYaml::Trim(trimmed.substr(25)) == "true");
                    else if (trimmed.rfind("Radius:", 0) == 0) ccc.Settings.Radius = std::stof(CodecYaml::Trim(trimmed.substr(7)));
                    else if (trimmed.rfind("HalfHeight:", 0) == 0) ccc.Settings.HalfHeight = std::stof(CodecYaml::Trim(trimmed.substr(11)));
                    else if (trimmed.rfind("Mass:", 0) == 0) ccc.Settings.Mass = std::stof(CodecYaml::Trim(trimmed.substr(5)));
                    else if (trimmed.rfind("MaxSlopeAngle:", 0) == 0) ccc.Settings.MaxSlopeAngle = std::stof(CodecYaml::Trim(trimmed.substr(14)));
                    else if (trimmed.rfind("StepOffset:", 0) == 0) ccc.Settings.StepOffset = std::stof(CodecYaml::Trim(trimmed.substr(11)));
                    else if (trimmed.rfind("CoyoteTimeSeconds:", 0) == 0) ccc.Settings.CoyoteTimeSeconds = std::stof(CodecYaml::Trim(trimmed.substr(18)));
                    else if (trimmed.rfind("JumpBufferSeconds:", 0) == 0) ccc.Settings.JumpBufferSeconds = std::stof(CodecYaml::Trim(trimmed.substr(18)));
                    else if (trimmed.rfind("MaxAirJumps:", 0) == 0) ccc.Settings.MaxAirJumps = static_cast<u32>(std::stoul(CodecYaml::Trim(trimmed.substr(12))));
                    else if (trimmed.rfind("GroundAcceleration:", 0) == 0) ccc.Settings.GroundAcceleration = std::stof(CodecYaml::Trim(trimmed.substr(19)));
                    else if (trimmed.rfind("GroundDeceleration:", 0) == 0) ccc.Settings.GroundDeceleration = std::stof(CodecYaml::Trim(trimmed.substr(19)));
                    else if (trimmed.rfind("AirControl:", 0) == 0) ccc.Settings.AirControl = std::stof(CodecYaml::Trim(trimmed.substr(11)));
                    else if (trimmed.rfind("AirDrag:", 0) == 0) ccc.Settings.AirDrag = std::stof(CodecYaml::Trim(trimmed.substr(8)));
                    else if (trimmed.rfind("ConsumeRootMotion:", 0) == 0) ccc.ConsumeRootMotion = (CodecYaml::Trim(trimmed.substr(18)) == "true");
                } catch (...) {}
            },
            [](const ComponentCopyContext& ctx) {
                auto cccCopy = ctx.SrcRegistry.get<CharacterControllerComponent>(ctx.SrcEntity);
                cccCopy.RuntimeController.reset();
                cccCopy.PurgePendingRootMotion();
                cccCopy.RootMotionDiagnostic.clear();
                ctx.DstRegistry.emplace_or_replace<CharacterControllerComponent>(ctx.DstEntity, cccCopy);
            });

        // 24. VFXComponent
        {
            auto cb = MakeBaseCallbacks<VFXComponent>("VFXComponent");
            cb.CopyFn = [](const ComponentCopyContext& ctx) {
                auto vfxCopy = ctx.SrcRegistry.get<VFXComponent>(ctx.SrcEntity);
                vfxCopy.ClearRuntimeState();
                ctx.DstRegistry.emplace_or_replace<VFXComponent>(ctx.DstEntity, std::move(vfxCopy));
            };
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& comp = ctx.Registry.get<VFXComponent>(ctx.Entity);
                out.Properties["BindingMode"] = PropertyValue::FromString(comp.BindingMode == VFXBindingMode::Reference ? "Reference" : "Inline");
                uint64_t uuidVal = static_cast<uint64_t>(comp.EffectAsset);
                if (uuidVal == 0 && comp.BindingMode == VFXBindingMode::Reference && !comp.AssetPath.empty() && ctx.IncludeRuntimeQueries) {
                    uuidVal = static_cast<uint64_t>(AssetManager::GetAssetUUID(FileSystem::ResolveAssetPath(PathFromUtf8(comp.AssetPath))));
                }
                out.Properties["EffectAsset"] = PropertyValue::FromUInt64(uuidVal);
                out.Properties["EffectRef"] = PropertyValue::FromString(comp.AssetPath);
                out.Properties["Active"] = PropertyValue::FromBool(comp.Active);
                out.Properties["AutoPlay"] = PropertyValue::FromBool(comp.AutoPlay);
                out.Properties["Visible"] = PropertyValue::FromBool(comp.Visible);
                out.Properties["SeedOverride"] = PropertyValue::FromUInt64(comp.SeedOverride);
                out.Properties["MaxRenderDistance"] = PropertyValue::FromFloat(comp.MaxRenderDistance);
                out.Properties["OffscreenPolicy"] = PropertyValue::FromInt(static_cast<int64_t>(comp.OffscreenPolicy));
                out.Properties["Priority"] = PropertyValue::FromInt(comp.Priority);

                std::vector<std::string> paramNames;
                paramNames.reserve(comp.ParameterOverrides.size());
                for (const auto& ov : comp.ParameterOverrides) {
                    paramNames.push_back(ov.ParamId);
                    const std::string base = "ParamOverrides[" + ov.ParamId + "]";
                    out.Properties[base + ".Type"] = PropertyValue::FromString(VFXValueTypeName(ov.Value.Type));
                    if (ov.Value.Type == VFXValueType::Bool) out.Properties[base + ".Value"] = PropertyValue::FromBool(ov.Value.BoolVal);
                    else if (ov.Value.Type == VFXValueType::Int) out.Properties[base + ".Value"] = PropertyValue::FromInt(ov.Value.IntVal);
                    else if (ov.Value.Type == VFXValueType::Float) out.Properties[base + ".Value"] = PropertyValue::FromFloat(ov.Value.VecVal.x);
                    else if (ov.Value.Type == VFXValueType::Vec2) out.Properties[base + ".Value"] = PropertyValue::FromVec2({ ov.Value.VecVal.x, ov.Value.VecVal.y });
                    else if (ov.Value.Type == VFXValueType::Vec3) out.Properties[base + ".Value"] = PropertyValue::FromVec3({ ov.Value.VecVal.x, ov.Value.VecVal.y, ov.Value.VecVal.z });
                    else out.Properties[base + ".Value"] = PropertyValue::FromVec4(ov.Value.VecVal);
                }
                out.Properties["ParamOverrides.__Order"] = PropertyValue::FromStringList(std::move(paramNames));

                std::vector<std::string> matEmitterIds;
                matEmitterIds.reserve(comp.MaterialOverrides.size());
                for (const auto& mat : comp.MaterialOverrides) {
                    matEmitterIds.push_back(mat.EmitterId);
                    const std::string base = "MaterialOverrides[" + mat.EmitterId + "]";
                    out.Properties[base + ".Path"] = PropertyValue::FromString(mat.MaterialPath);
                    out.Properties[base + ".UUID"] = PropertyValue::FromUInt64(mat.MaterialAssetUUID);
                }
                out.Properties["MaterialOverrides.__Order"] = PropertyValue::FromStringList(std::move(matEmitterIds));

                if (comp.BindingMode == VFXBindingMode::Inline) {
                    out.Properties["InlineEffectDSL"] = PropertyValue::FromString(VFXAssetCodec::Serialize(comp.InlineDefinition));
                }
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& comp = EnsureComp<VFXComponent>(ctx.Registry, ctx.Entity);
                if (const auto* p = FindProp(tree, "BindingMode")) {
                    comp.BindingMode = (p->AsString() == "Reference") ? VFXBindingMode::Reference : VFXBindingMode::Inline;
                    if (comp.BindingMode == VFXBindingMode::Reference) comp.InlineDefinition = ParticleEffectDefinition{};
                }
                if (const auto* p = FindProp(tree, "EffectAsset")) comp.EffectAsset = UUID(p->AsUInt64(0));
                if (const auto* p = FindProp(tree, "EffectRef")) comp.AssetPath = p->AsString();
                if (const auto* p = FindProp(tree, "Active")) comp.Active = p->AsBool(comp.Active);
                if (const auto* p = FindProp(tree, "AutoPlay")) comp.AutoPlay = p->AsBool(comp.AutoPlay);
                if (const auto* p = FindProp(tree, "Visible")) comp.Visible = p->AsBool(comp.Visible);
                if (const auto* p = FindProp(tree, "SeedOverride")) comp.SeedOverride = static_cast<uint32_t>(p->AsUInt64(comp.SeedOverride));
                if (const auto* p = FindProp(tree, "MaxRenderDistance")) comp.MaxRenderDistance = p->AsFloat(comp.MaxRenderDistance);
                if (const auto* p = FindProp(tree, "OffscreenPolicy")) comp.OffscreenPolicy = static_cast<VFXOffscreenPolicy>(p->AsInt(static_cast<int>(comp.OffscreenPolicy)));
                if (const auto* p = FindProp(tree, "Priority")) comp.Priority = static_cast<int32_t>(p->AsInt(comp.Priority));

                if (const auto* order = FindProp(tree, "ParamOverrides.__Order")) {
                    comp.ParameterOverrides.clear();
                    for (const auto& pid : order->AsStringList()) {
                        const std::string base = "ParamOverrides[" + pid + "]";
                        const auto* tp = FindProp(tree, base + ".Type");
                        const auto* vp = FindProp(tree, base + ".Value");
                        if (!tp || !vp) continue;
                        VFXTypedValue tv;
                        tv.Type = ParseVFXValueTypeName(tp->AsString());
                        if (tv.Type == VFXValueType::Bool) tv.BoolVal = vp->AsBool();
                        else if (tv.Type == VFXValueType::Int) tv.IntVal = static_cast<int32_t>(vp->AsInt());
                        else if (tv.Type == VFXValueType::Float) tv.VecVal.x = vp->AsFloat();
                        else if (tv.Type == VFXValueType::Vec2) { const auto v2 = vp->AsVec2(); tv.VecVal.x = v2.x; tv.VecVal.y = v2.y; }
                        else if (tv.Type == VFXValueType::Vec3) { const auto v3 = vp->AsVec3(); tv.VecVal = glm::vec4(v3, 0.0f); }
                        else tv.VecVal = vp->AsVec4();
                        comp.SetParameterOverride(pid, tv);
                    }
                }
                if (const auto* order = FindProp(tree, "MaterialOverrides.__Order")) {
                    comp.MaterialOverrides.clear();
                    for (const auto& eid : order->AsStringList()) {
                        const std::string base = "MaterialOverrides[" + eid + "]";
                        const auto* mp = FindProp(tree, base + ".Path");
                        const auto* mu = FindProp(tree, base + ".UUID");
                        comp.SetMaterialOverride(eid, mp ? mp->AsString() : std::string{}, mu ? mu->AsUInt64(0) : 0ull);
                    }
                }
                if (comp.BindingMode == VFXBindingMode::Inline) {
                    if (const auto* dsl = FindProp(tree, "InlineEffectDSL")) {
                        ParticleEffectDefinition def;
                        if (!VFXAssetCodec::Deserialize(dsl->AsString(), def)) return false;
                        comp.InlineDefinition = std::move(def);
                    }
                }
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext& ctx, const ComponentPropertyTree& tree, std::ostream& out) {
                if (ctx.Registry.valid(ctx.Entity) && ctx.Registry.all_of<VFXComponent>(ctx.Entity)) {
                    WriteVFXComponentLines(out, ctx.Registry.get<VFXComponent>(ctx.Entity));
                    return true;
                }
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                ComponentReadContext rctx{ tempReg, tempEnt, nullptr, false, nullptr };
                if (!SceneComponentCodec::ReadComponentTree(rctx, tree)) return false;
                WriteVFXComponentLines(out, tempReg.get<VFXComponent>(tempEnt));
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "VFXComponent";
                VFXComponent comp;
                VFXComponentParseState state;
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (!state.InInlineBlock && (trimmed.empty() || trimmed[0] == '#')) continue;
                    if (!ReadVFXComponentLine(line, trimmed, comp, state)) return false;
                }
                if (!FinalizeVFXComponentParse(comp, state)) return false;
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                tempReg.emplace<VFXComponent>(tempEnt, std::move(comp));
                ComponentWriteContext wctx{ tempReg, tempEnt, nullptr, false };
                return SceneComponentCodec::WriteComponentTree(wctx, "VFXComponent", out);
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 25. CharacterVFXComponent
        {
            auto cb = MakeBaseCallbacks<CharacterVFXComponent>("CharacterVFXComponent");
            cb.CopyFn = [](const ComponentCopyContext& ctx) {
                auto cvfxCopy = ctx.SrcRegistry.get<CharacterVFXComponent>(ctx.SrcEntity);
                cvfxCopy.ClearRuntimeState();
                ctx.DstRegistry.emplace_or_replace<CharacterVFXComponent>(ctx.DstEntity, std::move(cvfxCopy));
            };
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& c = ctx.Registry.get<CharacterVFXComponent>(ctx.Entity);
                out.Properties["Enabled"] = PropertyValue::FromBool(c.Enabled);
                out.Properties["FootstepMinSpeed"] = PropertyValue::FromFloat(c.Config.FootstepMinSpeed);
                out.Properties["StrideLength"] = PropertyValue::FromFloat(c.Config.StrideLength);
                out.Properties["FootSpread"] = PropertyValue::FromFloat(c.Config.FootSpread);
                out.Properties["WalkPuffCount"] = PropertyValue::FromUInt64(c.Config.WalkPuffCount);
                out.Properties["RunPuffCount"] = PropertyValue::FromUInt64(c.Config.RunPuffCount);
                out.Properties["LandingImpactThreshold"] = PropertyValue::FromFloat(c.Config.LandingImpactThreshold);
                out.Properties["HeavyLandingThreshold"] = PropertyValue::FromFloat(c.Config.HeavyLandingThreshold);
                out.Properties["NormalLandingCount"] = PropertyValue::FromUInt64(c.Config.NormalLandingCount);
                out.Properties["HeavyLandingCount"] = PropertyValue::FromUInt64(c.Config.HeavyLandingCount);
                out.Properties["ShockwaveRadius"] = PropertyValue::FromFloat(c.Config.ShockwaveRadius);
                out.Properties["FootstepEffectAsset"] = PropertyValue::FromUInt64(static_cast<u64>(c.Config.FootstepEffectAsset));
                out.Properties["FootstepEffectRef"] = PropertyValue::FromString(c.Config.FootstepEffectPath);
                out.Properties["LandingEffectAsset"] = PropertyValue::FromUInt64(static_cast<u64>(c.Config.LandingEffectAsset));
                out.Properties["LandingEffectRef"] = PropertyValue::FromString(c.Config.LandingEffectPath);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& c = EnsureComp<CharacterVFXComponent>(ctx.Registry, ctx.Entity);
                if (const auto* p = FindProp(tree, "Enabled")) c.Enabled = p->AsBool(c.Enabled);
                if (const auto* p = FindProp(tree, "FootstepMinSpeed")) c.Config.FootstepMinSpeed = p->AsFloat(c.Config.FootstepMinSpeed);
                if (const auto* p = FindProp(tree, "StrideLength")) c.Config.StrideLength = p->AsFloat(c.Config.StrideLength);
                if (const auto* p = FindProp(tree, "FootSpread")) c.Config.FootSpread = p->AsFloat(c.Config.FootSpread);
                if (const auto* p = FindProp(tree, "WalkPuffCount")) c.Config.WalkPuffCount = static_cast<uint32_t>(p->AsUInt64(c.Config.WalkPuffCount));
                if (const auto* p = FindProp(tree, "RunPuffCount")) c.Config.RunPuffCount = static_cast<uint32_t>(p->AsUInt64(c.Config.RunPuffCount));
                if (const auto* p = FindProp(tree, "LandingImpactThreshold")) c.Config.LandingImpactThreshold = p->AsFloat(c.Config.LandingImpactThreshold);
                if (const auto* p = FindProp(tree, "HeavyLandingThreshold")) c.Config.HeavyLandingThreshold = p->AsFloat(c.Config.HeavyLandingThreshold);
                if (const auto* p = FindProp(tree, "NormalLandingCount")) c.Config.NormalLandingCount = static_cast<uint32_t>(p->AsUInt64(c.Config.NormalLandingCount));
                if (const auto* p = FindProp(tree, "HeavyLandingCount")) c.Config.HeavyLandingCount = static_cast<uint32_t>(p->AsUInt64(c.Config.HeavyLandingCount));
                if (const auto* p = FindProp(tree, "ShockwaveRadius")) c.Config.ShockwaveRadius = p->AsFloat(c.Config.ShockwaveRadius);
                if (const auto* p = FindProp(tree, "FootstepEffectAsset")) c.Config.FootstepEffectAsset = UUID(p->AsUInt64(0));
                if (const auto* p = FindProp(tree, "FootstepEffectRef")) c.Config.FootstepEffectPath = p->AsString();
                if (const auto* p = FindProp(tree, "LandingEffectAsset")) c.Config.LandingEffectAsset = UUID(p->AsUInt64(0));
                if (const auto* p = FindProp(tree, "LandingEffectRef")) c.Config.LandingEffectPath = p->AsString();
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext& ctx, const ComponentPropertyTree& tree, std::ostream& out) {
                if (ctx.Registry.valid(ctx.Entity) && ctx.Registry.all_of<CharacterVFXComponent>(ctx.Entity)) {
                    WriteCharacterVFXComponentLines(out, ctx.Registry.get<CharacterVFXComponent>(ctx.Entity));
                    return true;
                }
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                ComponentReadContext rctx{ tempReg, tempEnt, nullptr, false, nullptr };
                if (!SceneComponentCodec::ReadComponentTree(rctx, tree)) return false;
                WriteCharacterVFXComponentLines(out, tempReg.get<CharacterVFXComponent>(tempEnt));
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "CharacterVFXComponent";
                CharacterVFXComponent cvfx;
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty() || trimmed[0] == '#') continue;
                    ReadCharacterVFXComponentLine(trimmed, cvfx);
                }
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                tempReg.emplace<CharacterVFXComponent>(tempEnt, std::move(cvfx));
                ComponentWriteContext wctx{ tempReg, tempEnt, nullptr, false };
                return SceneComponentCodec::WriteComponentTree(wctx, "CharacterVFXComponent", out);
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 26. BoneSocketComponent
        RegisterSimpleTreeCodec<BoneSocketComponent>(
            codecs, "BoneSocketComponent",
            [](const ComponentWriteContext&, const BoneSocketComponent& bs, ComponentPropertyTree& out) {
                out.Properties["Enabled"] = PropertyValue::FromBool(bs.Enabled);
                out.Properties["SocketId"] = PropertyValue::FromString(bs.SocketId);
                out.Properties["SocketName"] = PropertyValue::FromString(bs.SocketName);
                out.Properties["TargetEntityUUID"] = PropertyValue::FromUInt64(static_cast<u64>(bs.TargetEntityUUID));
                out.Properties["BoneName"] = PropertyValue::FromString(bs.BoneName);
                out.Properties["LocalPosition"] = PropertyValue::FromVec3(bs.LocalPosition);
                out.Properties["LocalRotation"] = PropertyValue::FromQuat(bs.LocalRotation);
                out.Properties["LocalScale"] = PropertyValue::FromVec3(bs.LocalScale);
                out.Properties["AttachmentOffsetPosition"] = PropertyValue::FromVec3(bs.AttachmentOffsetPosition);
                out.Properties["AttachmentOffsetRotation"] = PropertyValue::FromQuat(bs.AttachmentOffsetRotation);
                out.Properties["AttachmentOffsetScale"] = PropertyValue::FromVec3(bs.AttachmentOffsetScale);
                out.Properties["InheritScale"] = PropertyValue::FromBool(bs.InheritScale);
            },
            [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree, BoneSocketComponent& bs) {
                if (const auto* p = FindProp(tree, "Enabled")) bs.Enabled = p->AsBool(bs.Enabled);
                if (const auto* p = FindProp(tree, "SocketId")) bs.SocketId = p->AsString();
                if (const auto* p = FindProp(tree, "SocketName")) bs.SocketName = p->AsString();
                if (const auto* p = FindProp(tree, "TargetEntityUUID")) {
                    bs.TargetEntityUUID = UUID(p->AsUInt64(0));
                    RemapOptionalUUID(bs.TargetEntityUUID, ctx.EntityUUIDMap, ctx.Registry);
                }
                if (const auto* p = FindProp(tree, "BoneName")) bs.BoneName = p->AsString();
                if (const auto* p = FindProp(tree, "LocalPosition")) bs.LocalPosition = p->AsVec3(bs.LocalPosition);
                if (const auto* p = FindProp(tree, "LocalRotation")) bs.LocalRotation = p->AsQuat(bs.LocalRotation);
                if (const auto* p = FindProp(tree, "LocalScale")) bs.LocalScale = p->AsVec3(bs.LocalScale);
                if (const auto* p = FindProp(tree, "AttachmentOffsetPosition")) bs.AttachmentOffsetPosition = p->AsVec3(bs.AttachmentOffsetPosition);
                if (const auto* p = FindProp(tree, "AttachmentOffsetRotation")) bs.AttachmentOffsetRotation = p->AsQuat(bs.AttachmentOffsetRotation);
                if (const auto* p = FindProp(tree, "AttachmentOffsetScale")) bs.AttachmentOffsetScale = p->AsVec3(bs.AttachmentOffsetScale);
                if (const auto* p = FindProp(tree, "InheritScale")) bs.InheritScale = p->AsBool(bs.InheritScale);
            },
            [](const BoneSocketComponent& bs, std::ostream& out) { WriteBoneSocketComponentLines(out, bs); },
            [](const std::string& trimmed, BoneSocketComponent& bs) { ReadBoneSocketComponentLine(trimmed, bs); },
            [](const ComponentCopyContext& ctx) {
                auto bscCopy = ctx.SrcRegistry.get<BoneSocketComponent>(ctx.SrcEntity);
                bscCopy.TargetSceneInstanceId = 0;
                bscCopy.BindingDiagnostic.clear();
                bscCopy.HasValidWorldTransform = false;
                RemapEntityUUID(bscCopy.TargetEntityUUID, ctx);
                ctx.DstRegistry.emplace_or_replace<BoneSocketComponent>(ctx.DstEntity, std::move(bscCopy));
            });

        // 27. FootIKComponent
        RegisterSimpleTreeCodec<FootIKComponent>(
            codecs, "FootIKComponent",
            [](const ComponentWriteContext&, const FootIKComponent& ik, ComponentPropertyTree& out) {
                out.Properties["Enabled"] = PropertyValue::FromBool(ik.Enabled);
                out.Properties["ConfigEnabled"] = PropertyValue::FromBool(ik.Config.Enabled);
                out.Properties["PelvisBoneName"] = PropertyValue::FromString(ik.Config.PelvisBoneName);
                out.Properties["MaxPelvisStepDown"] = PropertyValue::FromFloat(ik.Config.MaxPelvisStepDown);
                out.Properties["MaxPelvisStepUp"] = PropertyValue::FromFloat(ik.Config.MaxPelvisStepUp);
                out.Properties["PelvisSmoothSpeed"] = PropertyValue::FromFloat(ik.Config.PelvisSmoothSpeed);
                out.Properties["FootSmoothSpeed"] = PropertyValue::FromFloat(ik.Config.FootSmoothSpeed);
                out.Properties["MaxReachRatio"] = PropertyValue::FromFloat(ik.Config.MaxReachRatio);
                out.Properties["FootCount"] = PropertyValue::FromUInt64(ik.Config.Feet.size());
                for (size_t i = 0; i < ik.Config.Feet.size(); ++i) {
                    const auto& f = ik.Config.Feet[i];
                    const std::string p = "Feet[" + std::to_string(i) + "].";
                    out.Properties[p + "Id"] = PropertyValue::FromString(f.Id);
                    out.Properties[p + "Label"] = PropertyValue::FromString(f.Label);
                    out.Properties[p + "HipBoneName"] = PropertyValue::FromString(f.HipBoneName);
                    out.Properties[p + "KneeBoneName"] = PropertyValue::FromString(f.KneeBoneName);
                    out.Properties[p + "AnkleBoneName"] = PropertyValue::FromString(f.AnkleBoneName);
                    out.Properties[p + "PoleOffsetLocal"] = PropertyValue::FromVec3(f.PoleOffsetLocal);
                    out.Properties[p + "FootSoleHeight"] = PropertyValue::FromFloat(f.FootSoleHeight);
                    out.Properties[p + "TraceStartAboveAnkle"] = PropertyValue::FromFloat(f.TraceStartAboveAnkle);
                    out.Properties[p + "TraceMaxDistance"] = PropertyValue::FromFloat(f.TraceMaxDistance);
                    out.Properties[p + "SphereRadius"] = PropertyValue::FromFloat(f.SphereRadius);
                    out.Properties[p + "MaxSlopeRadians"] = PropertyValue::FromFloat(f.MaxSlopeRadians);
                    out.Properties[p + "Weight"] = PropertyValue::FromFloat(f.Weight);
                }
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, FootIKComponent& ik) {
                if (const auto* p = FindProp(tree, "Enabled")) ik.Enabled = p->AsBool(ik.Enabled);
                if (const auto* p = FindProp(tree, "ConfigEnabled")) ik.Config.Enabled = p->AsBool(ik.Config.Enabled);
                if (const auto* p = FindProp(tree, "PelvisBoneName")) ik.Config.PelvisBoneName = p->AsString();
                if (const auto* p = FindProp(tree, "MaxPelvisStepDown")) ik.Config.MaxPelvisStepDown = p->AsFloat(ik.Config.MaxPelvisStepDown);
                if (const auto* p = FindProp(tree, "MaxPelvisStepUp")) ik.Config.MaxPelvisStepUp = p->AsFloat(ik.Config.MaxPelvisStepUp);
                if (const auto* p = FindProp(tree, "PelvisSmoothSpeed")) ik.Config.PelvisSmoothSpeed = p->AsFloat(ik.Config.PelvisSmoothSpeed);
                if (const auto* p = FindProp(tree, "FootSmoothSpeed")) ik.Config.FootSmoothSpeed = p->AsFloat(ik.Config.FootSmoothSpeed);
                if (const auto* p = FindProp(tree, "MaxReachRatio")) ik.Config.MaxReachRatio = p->AsFloat(ik.Config.MaxReachRatio);
                if (const auto* p = FindProp(tree, "FootCount")) {
                    const size_t cnt = static_cast<size_t>(std::min<uint64_t>(p->AsUInt64(0), 16ull));
                    ik.Config.Feet.resize(cnt);
                }
                for (const auto& [path, val] : tree.Properties) {
                    if (!path.starts_with("Feet[")) continue;
                    const size_t closeBracket = path.find("].", 5);
                    if (closeBracket == std::string::npos) continue;
                    size_t idx = 0;
                    try { idx = std::stoul(path.substr(5, closeBracket - 5)); } catch (...) { continue; }
                    if (idx >= 16) continue;
                    if (idx >= ik.Config.Feet.size()) ik.Config.Feet.resize(idx + 1);
                    auto& f = ik.Config.Feet[idx];
                    const std::string_view rem = std::string_view(path).substr(closeBracket + 2);
                    if (rem == "Id") f.Id = val.AsString();
                    else if (rem == "Label") f.Label = val.AsString();
                    else if (rem == "HipBoneName") f.HipBoneName = val.AsString();
                    else if (rem == "KneeBoneName") f.KneeBoneName = val.AsString();
                    else if (rem == "AnkleBoneName") f.AnkleBoneName = val.AsString();
                    else if (rem == "PoleOffsetLocal") f.PoleOffsetLocal = val.AsVec3(f.PoleOffsetLocal);
                    else if (rem == "FootSoleHeight") f.FootSoleHeight = val.AsFloat(f.FootSoleHeight);
                    else if (rem == "TraceStartAboveAnkle") f.TraceStartAboveAnkle = val.AsFloat(f.TraceStartAboveAnkle);
                    else if (rem == "TraceMaxDistance") f.TraceMaxDistance = val.AsFloat(f.TraceMaxDistance);
                    else if (rem == "SphereRadius") f.SphereRadius = val.AsFloat(f.SphereRadius);
                    else if (rem == "MaxSlopeRadians") f.MaxSlopeRadians = val.AsFloat(f.MaxSlopeRadians);
                    else if (rem == "Weight") f.Weight = val.AsFloat(f.Weight);
                }
            },
            [](const FootIKComponent& ik, std::ostream& out) { WriteFootIKComponentLines(out, ik); },
            [](const std::string& trimmed, FootIKComponent& ik) { ReadFootIKComponentLine(trimmed, ik); },
            [](const ComponentCopyContext& ctx) {
                auto ikCopy = ctx.SrcRegistry.get<FootIKComponent>(ctx.SrcEntity);
                ikCopy.AdditionalIgnoredBodies.clear();
                ikCopy.RuntimeState.Reset();
                ikCopy.Diagnostic.clear();
                ctx.DstRegistry.emplace_or_replace<FootIKComponent>(ctx.DstEntity, std::move(ikCopy));
            });

        // 28. UICanvasComponent
        {
            auto cb = MakeBaseCallbacks<UICanvasComponent>("UICanvasComponent");
            cb.CopyFn = [](const ComponentCopyContext& ctx) {
                const auto& src = ctx.SrcRegistry.get<UICanvasComponent>(ctx.SrcEntity);
                auto& dst = ctx.DstRegistry.emplace_or_replace<UICanvasComponent>(ctx.DstEntity);
                dst.AssetHandle = src.AssetHandle;
                dst.AssetPath = src.AssetPath;
                dst.DataSourceEntityID = src.DataSourceEntityID;
                RemapEntityUUID(dst.DataSourceEntityID, ctx);
                dst.SortOrder = src.SortOrder;
                dst.Visible = src.Visible;
                dst.RenderTargetId = src.RenderTargetId;
                dst.Definition = src.Definition;
                if (src.Instance) dst.Instance = src.Instance->Clone();
                else if (dst.Definition) dst.Instance = std::make_shared<UIInstance>(dst.Definition);
                if (src.Document) {
                    dst.Document = src.Document->CloneIsolated();
                    if (!dst.Definition) {
                        dst.Definition = std::make_shared<const UIDocumentDef>(src.Document->ToDefinition());
                        if (!dst.Instance) {
                            dst.Instance = std::make_shared<UIInstance>(dst.Definition);
                            dst.Instance->SetDefaultFont(src.Document->GetDefaultFont());
                        }
                    }
                }
            };
            cb.WriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto& uic = ctx.Registry.get<UICanvasComponent>(ctx.Entity);
                uint64_t handleVal = static_cast<uint64_t>(uic.AssetHandle);
                if (handleVal == 0 && !uic.AssetPath.empty() && ctx.IncludeRuntimeQueries) {
                    handleVal = static_cast<uint64_t>(AssetManager::GetAssetUUID(FileSystem::ResolveAssetPath(PathFromUtf8(uic.AssetPath))));
                }
                out.Properties["AssetHandle"] = PropertyValue::FromUInt64(handleVal);
                out.Properties["AssetPath"] = PropertyValue::FromString(uic.AssetPath);
                out.Properties["DataSourceEntityID"] = PropertyValue::FromUInt64(static_cast<uint64_t>(uic.DataSourceEntityID));
                out.Properties["RenderTargetId"] = PropertyValue::FromString(uic.RenderTargetId);
                out.Properties["SortOrder"] = PropertyValue::FromInt(uic.SortOrder);
                out.Properties["Visible"] = PropertyValue::FromBool(uic.Visible);
                return true;
            };
            cb.ReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                auto& uic = EnsureComp<UICanvasComponent>(ctx.Registry, ctx.Entity);
                if (const auto* p = FindProp(tree, "AssetHandle")) uic.AssetHandle = UUID(p->AsUInt64(0));
                if (const auto* p = FindProp(tree, "AssetPath")) uic.AssetPath = p->AsString();
                if (const auto* p = FindProp(tree, "DataSourceEntityID")) {
                    uic.DataSourceEntityID = UUID(p->AsUInt64(0));
                    RemapOptionalUUID(uic.DataSourceEntityID, ctx.EntityUUIDMap, ctx.Registry);
                }
                if (const auto* p = FindProp(tree, "RenderTargetId")) uic.RenderTargetId = p->AsString();
                if (const auto* p = FindProp(tree, "SortOrder")) uic.SortOrder = static_cast<int32_t>(p->AsInt(uic.SortOrder));
                if (const auto* p = FindProp(tree, "Visible")) uic.Visible = p->AsBool(uic.Visible);
                return true;
            };
            cb.WriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                const auto* h = FindProp(tree, "AssetHandle");
                const auto* p = FindProp(tree, "AssetPath");
                const auto* ds = FindProp(tree, "DataSourceEntityID");
                const auto* rt = FindProp(tree, "RenderTargetId");
                const auto* so = FindProp(tree, "SortOrder");
                const auto* vis = FindProp(tree, "Visible");
                out << "    UICanvasComponent:\n";
                if (h && h->AsUInt64(0) != 0) out << "      AssetHandle: " << h->AsUInt64(0) << "\n";
                out << "      AssetPath: " << (p ? p->AsString() : "") << "\n";
                if (ds && ds->AsUInt64(0) != 0) out << "      DataSourceEntityID: " << ds->AsUInt64(0) << "\n";
                if (rt && !rt->AsString().empty()) out << "      RenderTargetId: " << rt->AsString() << "\n";
                out << "      SortOrder: " << (so ? so->AsInt(0) : 0) << "\n";
                out << "      Visible: " << ((vis ? vis->AsBool(true) : true) ? "true" : "false") << "\n";
                return true;
            };
            cb.ReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) {
                out.ComponentName = "UICanvasComponent";
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    try {
                        if (trimmed.rfind("AssetHandle:", 0) == 0) out.Properties["AssetHandle"] = PropertyValue::FromUInt64(std::stoull(CodecYaml::Trim(trimmed.substr(12))));
                        else if (trimmed.rfind("AssetPath:", 0) == 0) out.Properties["AssetPath"] = PropertyValue::FromString(CodecYaml::Trim(trimmed.substr(10)));
                        else if (trimmed.rfind("DataSourceEntityID:", 0) == 0) out.Properties["DataSourceEntityID"] = PropertyValue::FromUInt64(std::stoull(CodecYaml::Trim(trimmed.substr(19))));
                        else if (trimmed.rfind("RenderTargetId:", 0) == 0) out.Properties["RenderTargetId"] = PropertyValue::FromString(CodecYaml::Trim(trimmed.substr(15)));
                        else if (trimmed.rfind("SortOrder:", 0) == 0) out.Properties["SortOrder"] = PropertyValue::FromInt(std::stoi(CodecYaml::Trim(trimmed.substr(10))));
                        else if (trimmed.rfind("Visible:", 0) == 0) out.Properties["Visible"] = PropertyValue::FromBool(CodecYaml::Trim(trimmed.substr(8)) == "true");
                    } catch (...) {}
                }
                return true;
            };
            codecs.RegisterCodec(std::make_unique<PropertyComponentCodec>(std::move(cb)));
        }

        // 29. CompoundCollider3D
        RegisterSimpleTreeCodec<CompoundCollider3D>(
            codecs, "CompoundCollider3D",
            [](const ComponentWriteContext&, const CompoundCollider3D& cc, ComponentPropertyTree& out) {
                out.Properties["AllowRuntimeShapeMutation"] = PropertyValue::FromBool(cc.AllowRuntimeShapeMutation);
                out.Properties["SubShapeCount"] = PropertyValue::FromUInt64(cc.SubShapes.size());
                for (size_t i = 0; i < cc.SubShapes.size(); ++i) {
                    const auto& sub = cc.SubShapes[i];
                    const std::string p = "SubShapes[" + std::to_string(i) + "].";
                    out.Properties[p + "ShapeType"] = PropertyValue::FromString(CollisionShapeTypeToString(sub.ShapeType));
                    out.Properties[p + "HalfExtent"] = PropertyValue::FromVec3(sub.HalfExtent);
                    out.Properties[p + "Radius"] = PropertyValue::FromFloat(sub.Radius);
                    out.Properties[p + "HalfHeight"] = PropertyValue::FromFloat(sub.HalfHeight);
                    out.Properties[p + "CapsuleAxis"] = PropertyValue::FromUInt64(static_cast<u64>(sub.CapsuleAxis));
                    out.Properties[p + "Offset"] = PropertyValue::FromVec3(sub.Offset);
                    out.Properties[p + "Rotation"] = PropertyValue::FromQuat(sub.Rotation);
                    out.Properties[p + "Friction"] = PropertyValue::FromFloat(sub.Friction);
                    out.Properties[p + "Restitution"] = PropertyValue::FromFloat(sub.Restitution);
                    out.Properties[p + "Density"] = PropertyValue::FromFloat(sub.Density);
                    out.Properties[p + "FrictionCombine"] = PropertyValue::FromString(PhysicsMaterial::CombineModeToString(sub.FrictionCombine));
                    out.Properties[p + "RestitutionCombine"] = PropertyValue::FromString(PhysicsMaterial::CombineModeToString(sub.RestitutionCombine));
                    out.Properties[p + "SurfaceTag"] = PropertyValue::FromString(sub.SurfaceTag.empty() ? "Default" : sub.SurfaceTag);
                    out.Properties[p + "PhysicsMaterialPath"] = PropertyValue::FromString(sub.PhysicsMaterialPath);
                    out.Properties[p + "PhysicsMaterialAsset"] = PropertyValue::FromUInt64(static_cast<u64>(sub.PhysicsMaterialAsset));
                    out.Properties[p + "CookedShapePath"] = PropertyValue::FromString(sub.CookedShapePath);
                    out.Properties[p + "IsTrigger"] = PropertyValue::FromBool(sub.IsTrigger);
                    out.Properties[p + "SubShapeTag"] = PropertyValue::FromString(sub.SubShapeTag);
                }
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, CompoundCollider3D& cc) {
                if (const auto* p = FindProp(tree, "AllowRuntimeShapeMutation")) {
                    cc.AllowRuntimeShapeMutation = p->AsBool(cc.AllowRuntimeShapeMutation);
                }
                if (const auto* p = FindProp(tree, "SubShapeCount")) {
                    const size_t cnt = static_cast<size_t>(std::min<u64>(p->AsUInt64(0), 256ull));
                    cc.SubShapes.resize(cnt);
                }
                for (const auto& [path, val] : tree.Properties) {
                    if (!path.starts_with("SubShapes[")) continue;
                    const size_t closeBracket = path.find("].", 10);
                    if (closeBracket == std::string::npos) continue;
                    size_t idx = 0;
                    try { idx = std::stoul(path.substr(10, closeBracket - 10)); } catch (...) { continue; }
                    if (idx >= 256) continue;
                    if (idx >= cc.SubShapes.size()) cc.SubShapes.resize(idx + 1);
                    auto& sub = cc.SubShapes[idx];
                    const std::string_view rem = std::string_view(path).substr(closeBracket + 2);
                    if (rem == "ShapeType") sub.ShapeType = ParseCollisionShapeType(val.AsString());
                    else if (rem == "HalfExtent") sub.HalfExtent = val.AsVec3(sub.HalfExtent);
                    else if (rem == "Radius") sub.Radius = val.AsFloat(sub.Radius);
                    else if (rem == "HalfHeight") sub.HalfHeight = val.AsFloat(sub.HalfHeight);
                    else if (rem == "CapsuleAxis") sub.CapsuleAxis = static_cast<u8>(std::min<u64>(val.AsUInt64(sub.CapsuleAxis), 2ull));
                    else if (rem == "Offset") sub.Offset = val.AsVec3(sub.Offset);
                    else if (rem == "Rotation") sub.Rotation = val.AsQuat(sub.Rotation);
                    else if (rem == "Friction") sub.Friction = val.AsFloat(sub.Friction);
                    else if (rem == "Restitution") sub.Restitution = val.AsFloat(sub.Restitution);
                    else if (rem == "Density") sub.Density = val.AsFloat(sub.Density);
                    else if (rem == "FrictionCombine") {
                        PhysicsCombineMode m = sub.FrictionCombine;
                        if (PhysicsMaterial::CombineModeFromString(val.AsString(), m)) sub.FrictionCombine = m;
                    } else if (rem == "RestitutionCombine") {
                        PhysicsCombineMode m = sub.RestitutionCombine;
                        if (PhysicsMaterial::CombineModeFromString(val.AsString(), m)) sub.RestitutionCombine = m;
                    } else if (rem == "SurfaceTag") sub.SurfaceTag = val.AsString();
                    else if (rem == "PhysicsMaterialPath") sub.PhysicsMaterialPath = val.AsString();
                    else if (rem == "PhysicsMaterialAsset") sub.PhysicsMaterialAsset = UUID(val.AsUInt64(0));
                    else if (rem == "CookedShapePath") sub.CookedShapePath = val.AsString();
                    else if (rem == "IsTrigger") sub.IsTrigger = val.AsBool(sub.IsTrigger);
                    else if (rem == "SubShapeTag") sub.SubShapeTag = val.AsString();
                }
            },
            [](const CompoundCollider3D& cc, std::ostream& out) {
                out << "    CompoundCollider3D:\n";
                out << "      AllowRuntimeShapeMutation: " << (cc.AllowRuntimeShapeMutation ? "true" : "false") << "\n";
                out << "      SubShapeCount: " << cc.SubShapes.size() << "\n";
                for (size_t i = 0; i < cc.SubShapes.size(); ++i) {
                    const auto& sub = cc.SubShapes[i];
                    const std::string p = "SubShape_" + std::to_string(i) + "_";
                    out << "      " << p << "ShapeType: " << CollisionShapeTypeToString(sub.ShapeType) << "\n";
                    CodecYaml::WriteVec3(out, p + "HalfExtent", sub.HalfExtent);
                    out << "      " << p << "Radius: " << sub.Radius << "\n";
                    out << "      " << p << "HalfHeight: " << sub.HalfHeight << "\n";
                    out << "      " << p << "CapsuleAxis: " << static_cast<u64>(sub.CapsuleAxis) << "\n";
                    CodecYaml::WriteVec3(out, p + "Offset", sub.Offset);
                    CodecYaml::WriteQuat(out, p + "Rotation", sub.Rotation);
                    out << "      " << p << "Friction: " << sub.Friction << "\n";
                    out << "      " << p << "Restitution: " << sub.Restitution << "\n";
                    out << "      " << p << "Density: " << sub.Density << "\n";
                    out << "      " << p << "FrictionCombine: " << PhysicsMaterial::CombineModeToString(sub.FrictionCombine) << "\n";
                    out << "      " << p << "RestitutionCombine: " << PhysicsMaterial::CombineModeToString(sub.RestitutionCombine) << "\n";
                    out << "      " << p << "SurfaceTag: " << (sub.SurfaceTag.empty() ? "Default" : sub.SurfaceTag) << "\n";
                    if (!sub.PhysicsMaterialPath.empty()) {
                        out << "      " << p << "PhysicsMaterialPath: " << sub.PhysicsMaterialPath << "\n";
                    }
                    if (static_cast<u64>(sub.PhysicsMaterialAsset) != 0ull) {
                        out << "      " << p << "PhysicsMaterialAsset: " << static_cast<u64>(sub.PhysicsMaterialAsset) << "\n";
                    }
                    if (!sub.CookedShapePath.empty()) {
                        out << "      " << p << "CookedShapePath: " << sub.CookedShapePath << "\n";
                    }
                    out << "      " << p << "IsTrigger: " << (sub.IsTrigger ? "true" : "false") << "\n";
                    if (!sub.SubShapeTag.empty()) {
                        out << "      " << p << "SubShapeTag: " << sub.SubShapeTag << "\n";
                    }
                }
            },
            [](const std::string& trimmed, CompoundCollider3D& cc) {
                std::string k, v;
                if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
                try {
                    if (k == "AllowRuntimeShapeMutation") {
                        bool b = false;
                        if (CodecYaml::ParseBool(v, b)) cc.AllowRuntimeShapeMutation = b;
                    } else if (k == "SubShapeCount") {
                        const size_t cnt = static_cast<size_t>(std::min<u64>(std::stoull(v), 256ull));
                        cc.SubShapes.resize(cnt);
                    } else if (k.rfind("SubShape_", 0) == 0) {
                        const size_t us = k.find('_', 9);
                        if (us == std::string::npos) return;
                        const size_t idx = static_cast<size_t>(std::stoul(k.substr(9, us - 9)));
                        if (idx >= 256) return;
                        if (idx >= cc.SubShapes.size()) cc.SubShapes.resize(idx + 1);
                        auto& sub = cc.SubShapes[idx];
                        const std::string_view rem = std::string_view(k).substr(us + 1);
                        glm::vec3 v3{ 0.0f };
                        glm::quat q{ 1.0f, 0.0f, 0.0f, 0.0f };
                        bool b = false;
                        if (rem == "ShapeType") sub.ShapeType = ParseCollisionShapeType(v);
                        else if (rem == "HalfExtent" && CodecYaml::ParseVec3(v, v3)) sub.HalfExtent = v3;
                        else if (rem == "Radius") sub.Radius = std::stof(v);
                        else if (rem == "HalfHeight") sub.HalfHeight = std::stof(v);
                        else if (rem == "CapsuleAxis") sub.CapsuleAxis = static_cast<u8>(std::min<u64>(std::stoull(v), 2ull));
                        else if (rem == "Offset" && CodecYaml::ParseVec3(v, v3)) sub.Offset = v3;
                        else if (rem == "Rotation" && CodecYaml::ParseQuat(v, q)) sub.Rotation = q;
                        else if (rem == "Friction") sub.Friction = std::stof(v);
                        else if (rem == "Restitution") sub.Restitution = std::stof(v);
                        else if (rem == "Density") sub.Density = std::stof(v);
                        else if (rem == "FrictionCombine") {
                            PhysicsCombineMode m = sub.FrictionCombine;
                            if (PhysicsMaterial::CombineModeFromString(v, m)) sub.FrictionCombine = m;
                        } else if (rem == "RestitutionCombine") {
                            PhysicsCombineMode m = sub.RestitutionCombine;
                            if (PhysicsMaterial::CombineModeFromString(v, m)) sub.RestitutionCombine = m;
                        } else if (rem == "SurfaceTag") sub.SurfaceTag = v;
                        else if (rem == "PhysicsMaterialPath") sub.PhysicsMaterialPath = v;
                        else if (rem == "PhysicsMaterialAsset") sub.PhysicsMaterialAsset = UUID(std::stoull(v));
                        else if (rem == "CookedShapePath") sub.CookedShapePath = v;
                        else if (rem == "IsTrigger" && CodecYaml::ParseBool(v, b)) sub.IsTrigger = b;
                        else if (rem == "SubShapeTag") sub.SubShapeTag = v;
                    }
                } catch (...) {}
            });

        // 30-35. Physics Joint Components (FixedJoint3D..SixDOFJoint3D)
        auto motorModeToString = [](JointMotorMode mode) -> const char* {
            switch (mode) {
                case JointMotorMode::Velocity: return "Velocity";
                case JointMotorMode::Position: return "Position";
                default: return "Off";
            }
        };
        auto parseMotorMode = [](std::string_view text) -> JointMotorMode {
            if (text == "Velocity") return JointMotorMode::Velocity;
            if (text == "Position") return JointMotorMode::Position;
            return JointMotorMode::Off;
        };
        auto writeJointCommonTree = [](const JointCommonSettings& j, ComponentPropertyTree& out) {
            out.Properties["ConnectedEntityUUID"] = PropertyValue::FromUInt64(static_cast<u64>(j.ConnectedEntityUUID));
            out.Properties["LocalAnchorA"] = PropertyValue::FromVec3(j.LocalAnchorA);
            out.Properties["LocalAnchorB"] = PropertyValue::FromVec3(j.LocalAnchorB);
            out.Properties["AutoConfigureConnectedAnchor"] = PropertyValue::FromBool(j.AutoConfigureConnectedAnchor);
            out.Properties["CollideConnected"] = PropertyValue::FromBool(j.CollideConnected);
            out.Properties["BreakForce"] = PropertyValue::FromFloat(j.BreakForce);
            out.Properties["BreakTorque"] = PropertyValue::FromFloat(j.BreakTorque);
        };
        auto readJointCommonTree = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree, JointCommonSettings& j) {
            if (const auto* p = FindProp(tree, "ConnectedEntityUUID")) {
                j.ConnectedEntityUUID = UUID(p->AsUInt64(static_cast<u64>(j.ConnectedEntityUUID)));
                RemapOptionalUUID(j.ConnectedEntityUUID, ctx.EntityUUIDMap, ctx.Registry);
            }
            if (const auto* p = FindProp(tree, "LocalAnchorA")) j.LocalAnchorA = p->AsVec3(j.LocalAnchorA);
            if (const auto* p = FindProp(tree, "LocalAnchorB")) j.LocalAnchorB = p->AsVec3(j.LocalAnchorB);
            if (const auto* p = FindProp(tree, "AutoConfigureConnectedAnchor")) {
                j.AutoConfigureConnectedAnchor = p->AsBool(j.AutoConfigureConnectedAnchor);
            }
            if (const auto* p = FindProp(tree, "CollideConnected")) j.CollideConnected = p->AsBool(j.CollideConnected);
            if (const auto* p = FindProp(tree, "BreakForce")) j.BreakForce = p->AsFloat(j.BreakForce);
            if (const auto* p = FindProp(tree, "BreakTorque")) j.BreakTorque = p->AsFloat(j.BreakTorque);
            j.Broken = false;
            j.RuntimeHandle = {};
        };
        auto writeJointCommonYaml = [](const JointCommonSettings& j, std::ostream& out) {
            out << "      ConnectedEntityUUID: " << static_cast<u64>(j.ConnectedEntityUUID) << "\n";
            CodecYaml::WriteVec3(out, "LocalAnchorA", j.LocalAnchorA);
            CodecYaml::WriteVec3(out, "LocalAnchorB", j.LocalAnchorB);
            out << "      AutoConfigureConnectedAnchor: " << (j.AutoConfigureConnectedAnchor ? "true" : "false") << "\n";
            out << "      CollideConnected: " << (j.CollideConnected ? "true" : "false") << "\n";
            out << "      BreakForce: " << j.BreakForce << "\n";
            out << "      BreakTorque: " << j.BreakTorque << "\n";
        };
        auto tryParseJointCommonYaml = [](const std::string& k, const std::string& v, JointCommonSettings& j) -> bool {
            bool b = false;
            glm::vec3 v3{ 0.0f };
            if (k == "ConnectedEntityUUID") { j.ConnectedEntityUUID = UUID(std::stoull(v)); return true; }
            if (k == "LocalAnchorA" && CodecYaml::ParseVec3(v, v3)) { j.LocalAnchorA = v3; return true; }
            if (k == "LocalAnchorB" && CodecYaml::ParseVec3(v, v3)) { j.LocalAnchorB = v3; return true; }
            if (k == "AutoConfigureConnectedAnchor" && CodecYaml::ParseBool(v, b)) {
                j.AutoConfigureConnectedAnchor = b; return true;
            }
            if (k == "CollideConnected" && CodecYaml::ParseBool(v, b)) {
                j.CollideConnected = b; return true;
            }
            if (k == "BreakForce") { j.BreakForce = std::stof(v); return true; }
            if (k == "BreakTorque") { j.BreakTorque = std::stof(v); return true; }
            return false;
        };
        auto makeJointCopyFn = []<typename JointT>() {
            return [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<JointT>(ctx.SrcEntity);
                RemapEntityUUID(copy.ConnectedEntityUUID, ctx);
                copy.RuntimeHandle = {};
                copy.Broken = false;
                ctx.DstRegistry.emplace_or_replace<JointT>(ctx.DstEntity, copy);
            };
        };

        RegisterSimpleTreeCodec<FixedJoint3D>(
            codecs, "FixedJoint3D",
            [&](const ComponentWriteContext&, const FixedJoint3D& j, ComponentPropertyTree& out) {
                writeJointCommonTree(j, out);
                out.Properties["LocalAxisA"] = PropertyValue::FromVec3(j.LocalAxisA);
                out.Properties["LocalAxisB"] = PropertyValue::FromVec3(j.LocalAxisB);
            },
            [&](const ComponentReadContext& ctx, const ComponentPropertyTree& tree, FixedJoint3D& j) {
                readJointCommonTree(ctx, tree, j);
                if (const auto* p = FindProp(tree, "LocalAxisA")) j.LocalAxisA = p->AsVec3(j.LocalAxisA);
                if (const auto* p = FindProp(tree, "LocalAxisB")) j.LocalAxisB = p->AsVec3(j.LocalAxisB);
            },
            [&](const FixedJoint3D& j, std::ostream& out) {
                out << "    FixedJoint3D:\n";
                writeJointCommonYaml(j, out);
                CodecYaml::WriteVec3(out, "LocalAxisA", j.LocalAxisA);
                CodecYaml::WriteVec3(out, "LocalAxisB", j.LocalAxisB);
            },
            [&](const std::string& trimmed, FixedJoint3D& j) {
                std::string k, v;
                if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
                try {
                    if (tryParseJointCommonYaml(k, v, j)) return;
                    glm::vec3 v3{ 0.0f };
                    if (k == "LocalAxisA" && CodecYaml::ParseVec3(v, v3)) j.LocalAxisA = v3;
                    else if (k == "LocalAxisB" && CodecYaml::ParseVec3(v, v3)) j.LocalAxisB = v3;
                } catch (...) {}
            },
            makeJointCopyFn.operator()<FixedJoint3D>());

        RegisterSimpleTreeCodec<HingeJoint3D>(
            codecs, "HingeJoint3D",
            [&](const ComponentWriteContext&, const HingeJoint3D& j, ComponentPropertyTree& out) {
                writeJointCommonTree(j, out);
                out.Properties["LocalAxisA"] = PropertyValue::FromVec3(j.LocalAxisA);
                out.Properties["LocalAxisB"] = PropertyValue::FromVec3(j.LocalAxisB);
                out.Properties["LocalNormalA"] = PropertyValue::FromVec3(j.LocalNormalA);
                out.Properties["LocalNormalB"] = PropertyValue::FromVec3(j.LocalNormalB);
                out.Properties["UseLimits"] = PropertyValue::FromBool(j.UseLimits);
                out.Properties["LimitsMinDeg"] = PropertyValue::FromFloat(j.LimitsMinDeg);
                out.Properties["LimitsMaxDeg"] = PropertyValue::FromFloat(j.LimitsMaxDeg);
                out.Properties["MaxFrictionTorque"] = PropertyValue::FromFloat(j.MaxFrictionTorque);
                out.Properties["MotorMode"] = PropertyValue::FromString(motorModeToString(j.MotorMode));
                out.Properties["TargetVelocityDegPerSec"] = PropertyValue::FromFloat(j.TargetVelocityDegPerSec);
                out.Properties["TargetAngleDeg"] = PropertyValue::FromFloat(j.TargetAngleDeg);
                out.Properties["MaxMotorTorque"] = PropertyValue::FromFloat(j.MaxMotorTorque);
                out.Properties["SpringFrequency"] = PropertyValue::FromFloat(j.SpringFrequency);
                out.Properties["SpringDamping"] = PropertyValue::FromFloat(j.SpringDamping);
            },
            [&](const ComponentReadContext& ctx, const ComponentPropertyTree& tree, HingeJoint3D& j) {
                readJointCommonTree(ctx, tree, j);
                if (const auto* p = FindProp(tree, "LocalAxisA")) j.LocalAxisA = p->AsVec3(j.LocalAxisA);
                if (const auto* p = FindProp(tree, "LocalAxisB")) j.LocalAxisB = p->AsVec3(j.LocalAxisB);
                if (const auto* p = FindProp(tree, "LocalNormalA")) j.LocalNormalA = p->AsVec3(j.LocalNormalA);
                if (const auto* p = FindProp(tree, "LocalNormalB")) j.LocalNormalB = p->AsVec3(j.LocalNormalB);
                if (const auto* p = FindProp(tree, "UseLimits")) j.UseLimits = p->AsBool(j.UseLimits);
                if (const auto* p = FindProp(tree, "LimitsMinDeg")) j.LimitsMinDeg = p->AsFloat(j.LimitsMinDeg);
                if (const auto* p = FindProp(tree, "LimitsMaxDeg")) j.LimitsMaxDeg = p->AsFloat(j.LimitsMaxDeg);
                if (const auto* p = FindProp(tree, "MaxFrictionTorque")) j.MaxFrictionTorque = p->AsFloat(j.MaxFrictionTorque);
                if (const auto* p = FindProp(tree, "MotorMode")) j.MotorMode = parseMotorMode(p->AsString());
                if (const auto* p = FindProp(tree, "TargetVelocityDegPerSec")) j.TargetVelocityDegPerSec = p->AsFloat(j.TargetVelocityDegPerSec);
                if (const auto* p = FindProp(tree, "TargetAngleDeg")) j.TargetAngleDeg = p->AsFloat(j.TargetAngleDeg);
                if (const auto* p = FindProp(tree, "MaxMotorTorque")) j.MaxMotorTorque = p->AsFloat(j.MaxMotorTorque);
                if (const auto* p = FindProp(tree, "SpringFrequency")) j.SpringFrequency = p->AsFloat(j.SpringFrequency);
                if (const auto* p = FindProp(tree, "SpringDamping")) j.SpringDamping = p->AsFloat(j.SpringDamping);
            },
            [&](const HingeJoint3D& j, std::ostream& out) {
                out << "    HingeJoint3D:\n";
                writeJointCommonYaml(j, out);
                CodecYaml::WriteVec3(out, "LocalAxisA", j.LocalAxisA);
                CodecYaml::WriteVec3(out, "LocalAxisB", j.LocalAxisB);
                CodecYaml::WriteVec3(out, "LocalNormalA", j.LocalNormalA);
                CodecYaml::WriteVec3(out, "LocalNormalB", j.LocalNormalB);
                out << "      UseLimits: " << (j.UseLimits ? "true" : "false") << "\n";
                out << "      LimitsMinDeg: " << j.LimitsMinDeg << "\n";
                out << "      LimitsMaxDeg: " << j.LimitsMaxDeg << "\n";
                out << "      MaxFrictionTorque: " << j.MaxFrictionTorque << "\n";
                out << "      MotorMode: " << motorModeToString(j.MotorMode) << "\n";
                out << "      TargetVelocityDegPerSec: " << j.TargetVelocityDegPerSec << "\n";
                out << "      TargetAngleDeg: " << j.TargetAngleDeg << "\n";
                out << "      MaxMotorTorque: " << j.MaxMotorTorque << "\n";
                out << "      SpringFrequency: " << j.SpringFrequency << "\n";
                out << "      SpringDamping: " << j.SpringDamping << "\n";
            },
            [&](const std::string& trimmed, HingeJoint3D& j) {
                std::string k, v;
                if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
                try {
                    if (tryParseJointCommonYaml(k, v, j)) return;
                    bool b = false;
                    glm::vec3 v3{ 0.0f };
                    if (k == "LocalAxisA" && CodecYaml::ParseVec3(v, v3)) j.LocalAxisA = v3;
                    else if (k == "LocalAxisB" && CodecYaml::ParseVec3(v, v3)) j.LocalAxisB = v3;
                    else if (k == "LocalNormalA" && CodecYaml::ParseVec3(v, v3)) j.LocalNormalA = v3;
                    else if (k == "LocalNormalB" && CodecYaml::ParseVec3(v, v3)) j.LocalNormalB = v3;
                    else if (k == "UseLimits" && CodecYaml::ParseBool(v, b)) j.UseLimits = b;
                    else if (k == "LimitsMinDeg") j.LimitsMinDeg = std::stof(v);
                    else if (k == "LimitsMaxDeg") j.LimitsMaxDeg = std::stof(v);
                    else if (k == "MaxFrictionTorque") j.MaxFrictionTorque = std::stof(v);
                    else if (k == "MotorMode") j.MotorMode = parseMotorMode(v);
                    else if (k == "TargetVelocityDegPerSec") j.TargetVelocityDegPerSec = std::stof(v);
                    else if (k == "TargetAngleDeg") j.TargetAngleDeg = std::stof(v);
                    else if (k == "MaxMotorTorque") j.MaxMotorTorque = std::stof(v);
                    else if (k == "SpringFrequency") j.SpringFrequency = std::stof(v);
                    else if (k == "SpringDamping") j.SpringDamping = std::stof(v);
                } catch (...) {}
            },
            makeJointCopyFn.operator()<HingeJoint3D>());

        RegisterSimpleTreeCodec<SliderJoint3D>(
            codecs, "SliderJoint3D",
            [&](const ComponentWriteContext&, const SliderJoint3D& j, ComponentPropertyTree& out) {
                writeJointCommonTree(j, out);
                out.Properties["LocalAxisA"] = PropertyValue::FromVec3(j.LocalAxisA);
                out.Properties["LocalAxisB"] = PropertyValue::FromVec3(j.LocalAxisB);
                out.Properties["LocalNormalA"] = PropertyValue::FromVec3(j.LocalNormalA);
                out.Properties["LocalNormalB"] = PropertyValue::FromVec3(j.LocalNormalB);
                out.Properties["UseLimits"] = PropertyValue::FromBool(j.UseLimits);
                out.Properties["LimitsMin"] = PropertyValue::FromFloat(j.LimitsMin);
                out.Properties["LimitsMax"] = PropertyValue::FromFloat(j.LimitsMax);
                out.Properties["MaxFrictionForce"] = PropertyValue::FromFloat(j.MaxFrictionForce);
                out.Properties["MotorEnabled"] = PropertyValue::FromBool(j.MotorEnabled);
                out.Properties["MotorPositionMode"] = PropertyValue::FromBool(j.MotorPositionMode);
                out.Properties["TargetVelocity"] = PropertyValue::FromFloat(j.TargetVelocity);
                out.Properties["TargetPosition"] = PropertyValue::FromFloat(j.TargetPosition);
                out.Properties["MaxMotorForce"] = PropertyValue::FromFloat(j.MaxMotorForce);
                out.Properties["SpringFrequency"] = PropertyValue::FromFloat(j.SpringFrequency);
                out.Properties["SpringDamping"] = PropertyValue::FromFloat(j.SpringDamping);
            },
            [&](const ComponentReadContext& ctx, const ComponentPropertyTree& tree, SliderJoint3D& j) {
                readJointCommonTree(ctx, tree, j);
                if (const auto* p = FindProp(tree, "LocalAxisA")) j.LocalAxisA = p->AsVec3(j.LocalAxisA);
                if (const auto* p = FindProp(tree, "LocalAxisB")) j.LocalAxisB = p->AsVec3(j.LocalAxisB);
                if (const auto* p = FindProp(tree, "LocalNormalA")) j.LocalNormalA = p->AsVec3(j.LocalNormalA);
                if (const auto* p = FindProp(tree, "LocalNormalB")) j.LocalNormalB = p->AsVec3(j.LocalNormalB);
                if (const auto* p = FindProp(tree, "UseLimits")) j.UseLimits = p->AsBool(j.UseLimits);
                if (const auto* p = FindProp(tree, "LimitsMin")) j.LimitsMin = p->AsFloat(j.LimitsMin);
                if (const auto* p = FindProp(tree, "LimitsMax")) j.LimitsMax = p->AsFloat(j.LimitsMax);
                if (const auto* p = FindProp(tree, "MaxFrictionForce")) j.MaxFrictionForce = p->AsFloat(j.MaxFrictionForce);
                if (const auto* p = FindProp(tree, "MotorEnabled")) j.MotorEnabled = p->AsBool(j.MotorEnabled);
                if (const auto* p = FindProp(tree, "MotorPositionMode")) j.MotorPositionMode = p->AsBool(j.MotorPositionMode);
                if (const auto* p = FindProp(tree, "TargetVelocity")) j.TargetVelocity = p->AsFloat(j.TargetVelocity);
                if (const auto* p = FindProp(tree, "TargetPosition")) j.TargetPosition = p->AsFloat(j.TargetPosition);
                if (const auto* p = FindProp(tree, "MaxMotorForce")) j.MaxMotorForce = p->AsFloat(j.MaxMotorForce);
                if (const auto* p = FindProp(tree, "SpringFrequency")) j.SpringFrequency = p->AsFloat(j.SpringFrequency);
                if (const auto* p = FindProp(tree, "SpringDamping")) j.SpringDamping = p->AsFloat(j.SpringDamping);
            },
            [&](const SliderJoint3D& j, std::ostream& out) {
                out << "    SliderJoint3D:\n";
                writeJointCommonYaml(j, out);
                CodecYaml::WriteVec3(out, "LocalAxisA", j.LocalAxisA);
                CodecYaml::WriteVec3(out, "LocalAxisB", j.LocalAxisB);
                CodecYaml::WriteVec3(out, "LocalNormalA", j.LocalNormalA);
                CodecYaml::WriteVec3(out, "LocalNormalB", j.LocalNormalB);
                out << "      UseLimits: " << (j.UseLimits ? "true" : "false") << "\n";
                out << "      LimitsMin: " << j.LimitsMin << "\n";
                out << "      LimitsMax: " << j.LimitsMax << "\n";
                out << "      MaxFrictionForce: " << j.MaxFrictionForce << "\n";
                out << "      MotorEnabled: " << (j.MotorEnabled ? "true" : "false") << "\n";
                out << "      MotorPositionMode: " << (j.MotorPositionMode ? "true" : "false") << "\n";
                out << "      TargetVelocity: " << j.TargetVelocity << "\n";
                out << "      TargetPosition: " << j.TargetPosition << "\n";
                out << "      MaxMotorForce: " << j.MaxMotorForce << "\n";
                out << "      SpringFrequency: " << j.SpringFrequency << "\n";
                out << "      SpringDamping: " << j.SpringDamping << "\n";
            },
            [&](const std::string& trimmed, SliderJoint3D& j) {
                std::string k, v;
                if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
                try {
                    if (tryParseJointCommonYaml(k, v, j)) return;
                    bool b = false;
                    glm::vec3 v3{ 0.0f };
                    if (k == "LocalAxisA" && CodecYaml::ParseVec3(v, v3)) j.LocalAxisA = v3;
                    else if (k == "LocalAxisB" && CodecYaml::ParseVec3(v, v3)) j.LocalAxisB = v3;
                    else if (k == "LocalNormalA" && CodecYaml::ParseVec3(v, v3)) j.LocalNormalA = v3;
                    else if (k == "LocalNormalB" && CodecYaml::ParseVec3(v, v3)) j.LocalNormalB = v3;
                    else if (k == "UseLimits" && CodecYaml::ParseBool(v, b)) j.UseLimits = b;
                    else if (k == "LimitsMin") j.LimitsMin = std::stof(v);
                    else if (k == "LimitsMax") j.LimitsMax = std::stof(v);
                    else if (k == "MaxFrictionForce") j.MaxFrictionForce = std::stof(v);
                    else if (k == "MotorEnabled" && CodecYaml::ParseBool(v, b)) j.MotorEnabled = b;
                    else if (k == "MotorPositionMode" && CodecYaml::ParseBool(v, b)) j.MotorPositionMode = b;
                    else if (k == "TargetVelocity") j.TargetVelocity = std::stof(v);
                    else if (k == "TargetPosition") j.TargetPosition = std::stof(v);
                    else if (k == "MaxMotorForce") j.MaxMotorForce = std::stof(v);
                    else if (k == "SpringFrequency") j.SpringFrequency = std::stof(v);
                    else if (k == "SpringDamping") j.SpringDamping = std::stof(v);
                } catch (...) {}
            },
            makeJointCopyFn.operator()<SliderJoint3D>());

        RegisterSimpleTreeCodec<DistanceJoint3D>(
            codecs, "DistanceJoint3D",
            [&](const ComponentWriteContext&, const DistanceJoint3D& j, ComponentPropertyTree& out) {
                writeJointCommonTree(j, out);
                out.Properties["MinDistance"] = PropertyValue::FromFloat(j.MinDistance);
                out.Properties["MaxDistance"] = PropertyValue::FromFloat(j.MaxDistance);
                out.Properties["SpringFrequency"] = PropertyValue::FromFloat(j.SpringFrequency);
                out.Properties["SpringDamping"] = PropertyValue::FromFloat(j.SpringDamping);
            },
            [&](const ComponentReadContext& ctx, const ComponentPropertyTree& tree, DistanceJoint3D& j) {
                readJointCommonTree(ctx, tree, j);
                if (const auto* p = FindProp(tree, "MinDistance")) j.MinDistance = p->AsFloat(j.MinDistance);
                if (const auto* p = FindProp(tree, "MaxDistance")) j.MaxDistance = p->AsFloat(j.MaxDistance);
                if (const auto* p = FindProp(tree, "SpringFrequency")) j.SpringFrequency = p->AsFloat(j.SpringFrequency);
                if (const auto* p = FindProp(tree, "SpringDamping")) j.SpringDamping = p->AsFloat(j.SpringDamping);
            },
            [&](const DistanceJoint3D& j, std::ostream& out) {
                out << "    DistanceJoint3D:\n";
                writeJointCommonYaml(j, out);
                out << "      MinDistance: " << j.MinDistance << "\n";
                out << "      MaxDistance: " << j.MaxDistance << "\n";
                out << "      SpringFrequency: " << j.SpringFrequency << "\n";
                out << "      SpringDamping: " << j.SpringDamping << "\n";
            },
            [&](const std::string& trimmed, DistanceJoint3D& j) {
                std::string k, v;
                if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
                try {
                    if (tryParseJointCommonYaml(k, v, j)) return;
                    if (k == "MinDistance") j.MinDistance = std::stof(v);
                    else if (k == "MaxDistance") j.MaxDistance = std::stof(v);
                    else if (k == "SpringFrequency") j.SpringFrequency = std::stof(v);
                    else if (k == "SpringDamping") j.SpringDamping = std::stof(v);
                } catch (...) {}
            },
            makeJointCopyFn.operator()<DistanceJoint3D>());

        RegisterSimpleTreeCodec<ConeTwistJoint3D>(
            codecs, "ConeTwistJoint3D",
            [&](const ComponentWriteContext&, const ConeTwistJoint3D& j, ComponentPropertyTree& out) {
                writeJointCommonTree(j, out);
                out.Properties["LocalTwistAxisA"] = PropertyValue::FromVec3(j.LocalTwistAxisA);
                out.Properties["LocalTwistAxisB"] = PropertyValue::FromVec3(j.LocalTwistAxisB);
                out.Properties["LocalPlaneAxisA"] = PropertyValue::FromVec3(j.LocalPlaneAxisA);
                out.Properties["LocalPlaneAxisB"] = PropertyValue::FromVec3(j.LocalPlaneAxisB);
                out.Properties["HalfConeAngleDeg"] = PropertyValue::FromFloat(j.HalfConeAngleDeg);
                out.Properties["PlaneHalfConeAngleDeg"] = PropertyValue::FromFloat(j.PlaneHalfConeAngleDeg);
                out.Properties["TwistMinDeg"] = PropertyValue::FromFloat(j.TwistMinDeg);
                out.Properties["TwistMaxDeg"] = PropertyValue::FromFloat(j.TwistMaxDeg);
                out.Properties["MaxFrictionTorque"] = PropertyValue::FromFloat(j.MaxFrictionTorque);
            },
            [&](const ComponentReadContext& ctx, const ComponentPropertyTree& tree, ConeTwistJoint3D& j) {
                readJointCommonTree(ctx, tree, j);
                if (const auto* p = FindProp(tree, "LocalTwistAxisA")) j.LocalTwistAxisA = p->AsVec3(j.LocalTwistAxisA);
                if (const auto* p = FindProp(tree, "LocalTwistAxisB")) j.LocalTwistAxisB = p->AsVec3(j.LocalTwistAxisB);
                if (const auto* p = FindProp(tree, "LocalPlaneAxisA")) j.LocalPlaneAxisA = p->AsVec3(j.LocalPlaneAxisA);
                if (const auto* p = FindProp(tree, "LocalPlaneAxisB")) j.LocalPlaneAxisB = p->AsVec3(j.LocalPlaneAxisB);
                if (const auto* p = FindProp(tree, "HalfConeAngleDeg")) j.HalfConeAngleDeg = p->AsFloat(j.HalfConeAngleDeg);
                if (const auto* p = FindProp(tree, "PlaneHalfConeAngleDeg")) j.PlaneHalfConeAngleDeg = p->AsFloat(j.PlaneHalfConeAngleDeg);
                if (const auto* p = FindProp(tree, "TwistMinDeg")) j.TwistMinDeg = p->AsFloat(j.TwistMinDeg);
                if (const auto* p = FindProp(tree, "TwistMaxDeg")) j.TwistMaxDeg = p->AsFloat(j.TwistMaxDeg);
                if (const auto* p = FindProp(tree, "MaxFrictionTorque")) j.MaxFrictionTorque = p->AsFloat(j.MaxFrictionTorque);
            },
            [&](const ConeTwistJoint3D& j, std::ostream& out) {
                out << "    ConeTwistJoint3D:\n";
                writeJointCommonYaml(j, out);
                CodecYaml::WriteVec3(out, "LocalTwistAxisA", j.LocalTwistAxisA);
                CodecYaml::WriteVec3(out, "LocalTwistAxisB", j.LocalTwistAxisB);
                CodecYaml::WriteVec3(out, "LocalPlaneAxisA", j.LocalPlaneAxisA);
                CodecYaml::WriteVec3(out, "LocalPlaneAxisB", j.LocalPlaneAxisB);
                out << "      HalfConeAngleDeg: " << j.HalfConeAngleDeg << "\n";
                out << "      PlaneHalfConeAngleDeg: " << j.PlaneHalfConeAngleDeg << "\n";
                out << "      TwistMinDeg: " << j.TwistMinDeg << "\n";
                out << "      TwistMaxDeg: " << j.TwistMaxDeg << "\n";
                out << "      MaxFrictionTorque: " << j.MaxFrictionTorque << "\n";
            },
            [&](const std::string& trimmed, ConeTwistJoint3D& j) {
                std::string k, v;
                if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
                try {
                    if (tryParseJointCommonYaml(k, v, j)) return;
                    glm::vec3 v3{ 0.0f };
                    if (k == "LocalTwistAxisA" && CodecYaml::ParseVec3(v, v3)) j.LocalTwistAxisA = v3;
                    else if (k == "LocalTwistAxisB" && CodecYaml::ParseVec3(v, v3)) j.LocalTwistAxisB = v3;
                    else if (k == "LocalPlaneAxisA" && CodecYaml::ParseVec3(v, v3)) j.LocalPlaneAxisA = v3;
                    else if (k == "LocalPlaneAxisB" && CodecYaml::ParseVec3(v, v3)) j.LocalPlaneAxisB = v3;
                    else if (k == "HalfConeAngleDeg") j.HalfConeAngleDeg = std::stof(v);
                    else if (k == "PlaneHalfConeAngleDeg") j.PlaneHalfConeAngleDeg = std::stof(v);
                    else if (k == "TwistMinDeg") j.TwistMinDeg = std::stof(v);
                    else if (k == "TwistMaxDeg") j.TwistMaxDeg = std::stof(v);
                    else if (k == "MaxFrictionTorque") j.MaxFrictionTorque = std::stof(v);
                } catch (...) {}
            },
            makeJointCopyFn.operator()<ConeTwistJoint3D>());

        RegisterSimpleTreeCodec<SixDOFJoint3D>(
            codecs, "SixDOFJoint3D",
            [&](const ComponentWriteContext&, const SixDOFJoint3D& j, ComponentPropertyTree& out) {
                writeJointCommonTree(j, out);
                out.Properties["LocalAxisXA"] = PropertyValue::FromVec3(j.LocalAxisXA);
                out.Properties["LocalAxisYA"] = PropertyValue::FromVec3(j.LocalAxisYA);
                out.Properties["LocalAxisXB"] = PropertyValue::FromVec3(j.LocalAxisXB);
                out.Properties["LocalAxisYB"] = PropertyValue::FromVec3(j.LocalAxisYB);
                out.Properties["LinearMotion"] = PropertyValue::FromIVec3(glm::ivec3(
                    static_cast<int>(j.LinearMotion[0]),
                    static_cast<int>(j.LinearMotion[1]),
                    static_cast<int>(j.LinearMotion[2])));
                out.Properties["AngularMotion"] = PropertyValue::FromIVec3(glm::ivec3(
                    static_cast<int>(j.AngularMotion[0]),
                    static_cast<int>(j.AngularMotion[1]),
                    static_cast<int>(j.AngularMotion[2])));
                out.Properties["LinearLimitMin"] = PropertyValue::FromVec3(j.LinearLimitMin);
                out.Properties["LinearLimitMax"] = PropertyValue::FromVec3(j.LinearLimitMax);
                out.Properties["AngularLimitMinDeg"] = PropertyValue::FromVec3(j.AngularLimitMinDeg);
                out.Properties["AngularLimitMaxDeg"] = PropertyValue::FromVec3(j.AngularLimitMaxDeg);
                out.Properties["LinearSpringFrequency"] = PropertyValue::FromVec3(j.LinearSpringFrequency);
                out.Properties["LinearSpringDamping"] = PropertyValue::FromVec3(j.LinearSpringDamping);
            },
            [&](const ComponentReadContext& ctx, const ComponentPropertyTree& tree, SixDOFJoint3D& j) {
                readJointCommonTree(ctx, tree, j);
                auto clampMotion = [](int v) -> SixDOFAxisMotion {
                    if (v <= 0) return SixDOFAxisMotion::Locked;
                    if (v >= 2) return SixDOFAxisMotion::Free;
                    return SixDOFAxisMotion::Limited;
                };
                if (const auto* p = FindProp(tree, "LocalAxisXA")) j.LocalAxisXA = p->AsVec3(j.LocalAxisXA);
                if (const auto* p = FindProp(tree, "LocalAxisYA")) j.LocalAxisYA = p->AsVec3(j.LocalAxisYA);
                if (const auto* p = FindProp(tree, "LocalAxisXB")) j.LocalAxisXB = p->AsVec3(j.LocalAxisXB);
                if (const auto* p = FindProp(tree, "LocalAxisYB")) j.LocalAxisYB = p->AsVec3(j.LocalAxisYB);
                if (const auto* p = FindProp(tree, "LinearMotion")) {
                    const glm::ivec3 m = p->AsIVec3(glm::ivec3(0));
                    for (int a = 0; a < 3; ++a) j.LinearMotion[a] = clampMotion(m[a]);
                }
                if (const auto* p = FindProp(tree, "AngularMotion")) {
                    const glm::ivec3 m = p->AsIVec3(glm::ivec3(0));
                    for (int a = 0; a < 3; ++a) j.AngularMotion[a] = clampMotion(m[a]);
                }
                if (const auto* p = FindProp(tree, "LinearLimitMin")) j.LinearLimitMin = p->AsVec3(j.LinearLimitMin);
                if (const auto* p = FindProp(tree, "LinearLimitMax")) j.LinearLimitMax = p->AsVec3(j.LinearLimitMax);
                if (const auto* p = FindProp(tree, "AngularLimitMinDeg")) j.AngularLimitMinDeg = p->AsVec3(j.AngularLimitMinDeg);
                if (const auto* p = FindProp(tree, "AngularLimitMaxDeg")) j.AngularLimitMaxDeg = p->AsVec3(j.AngularLimitMaxDeg);
                if (const auto* p = FindProp(tree, "LinearSpringFrequency")) j.LinearSpringFrequency = p->AsVec3(j.LinearSpringFrequency);
                if (const auto* p = FindProp(tree, "LinearSpringDamping")) j.LinearSpringDamping = p->AsVec3(j.LinearSpringDamping);
            },
            [&](const SixDOFJoint3D& j, std::ostream& out) {
                out << "    SixDOFJoint3D:\n";
                writeJointCommonYaml(j, out);
                CodecYaml::WriteVec3(out, "LocalAxisXA", j.LocalAxisXA);
                CodecYaml::WriteVec3(out, "LocalAxisYA", j.LocalAxisYA);
                CodecYaml::WriteVec3(out, "LocalAxisXB", j.LocalAxisXB);
                CodecYaml::WriteVec3(out, "LocalAxisYB", j.LocalAxisYB);
                CodecYaml::WriteIVec3(out, "LinearMotion", glm::ivec3(
                    static_cast<int>(j.LinearMotion[0]),
                    static_cast<int>(j.LinearMotion[1]),
                    static_cast<int>(j.LinearMotion[2])));
                CodecYaml::WriteIVec3(out, "AngularMotion", glm::ivec3(
                    static_cast<int>(j.AngularMotion[0]),
                    static_cast<int>(j.AngularMotion[1]),
                    static_cast<int>(j.AngularMotion[2])));
                CodecYaml::WriteVec3(out, "LinearLimitMin", j.LinearLimitMin);
                CodecYaml::WriteVec3(out, "LinearLimitMax", j.LinearLimitMax);
                CodecYaml::WriteVec3(out, "AngularLimitMinDeg", j.AngularLimitMinDeg);
                CodecYaml::WriteVec3(out, "AngularLimitMaxDeg", j.AngularLimitMaxDeg);
                CodecYaml::WriteVec3(out, "LinearSpringFrequency", j.LinearSpringFrequency);
                CodecYaml::WriteVec3(out, "LinearSpringDamping", j.LinearSpringDamping);
            },
            [&](const std::string& trimmed, SixDOFJoint3D& j) {
                std::string k, v;
                if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
                auto clampMotion = [](int val) -> SixDOFAxisMotion {
                    if (val <= 0) return SixDOFAxisMotion::Locked;
                    if (val >= 2) return SixDOFAxisMotion::Free;
                    return SixDOFAxisMotion::Limited;
                };
                try {
                    if (tryParseJointCommonYaml(k, v, j)) return;
                    glm::vec3 v3{ 0.0f };
                    glm::ivec3 iv3{ 0 };
                    if (k == "LocalAxisXA" && CodecYaml::ParseVec3(v, v3)) j.LocalAxisXA = v3;
                    else if (k == "LocalAxisYA" && CodecYaml::ParseVec3(v, v3)) j.LocalAxisYA = v3;
                    else if (k == "LocalAxisXB" && CodecYaml::ParseVec3(v, v3)) j.LocalAxisXB = v3;
                    else if (k == "LocalAxisYB" && CodecYaml::ParseVec3(v, v3)) j.LocalAxisYB = v3;
                    else if (k == "LinearMotion" && CodecYaml::ParseIVec3(v, iv3)) {
                        for (int a = 0; a < 3; ++a) j.LinearMotion[a] = clampMotion(iv3[a]);
                    } else if (k == "AngularMotion" && CodecYaml::ParseIVec3(v, iv3)) {
                        for (int a = 0; a < 3; ++a) j.AngularMotion[a] = clampMotion(iv3[a]);
                    }
                    else if (k == "LinearLimitMin" && CodecYaml::ParseVec3(v, v3)) j.LinearLimitMin = v3;
                    else if (k == "LinearLimitMax" && CodecYaml::ParseVec3(v, v3)) j.LinearLimitMax = v3;
                    else if (k == "AngularLimitMinDeg" && CodecYaml::ParseVec3(v, v3)) j.AngularLimitMinDeg = v3;
                    else if (k == "AngularLimitMaxDeg" && CodecYaml::ParseVec3(v, v3)) j.AngularLimitMaxDeg = v3;
                    else if (k == "LinearSpringFrequency" && CodecYaml::ParseVec3(v, v3)) j.LinearSpringFrequency = v3;
                    else if (k == "LinearSpringDamping" && CodecYaml::ParseVec3(v, v3)) j.LinearSpringDamping = v3;
                } catch (...) {}
            },
            makeJointCopyFn.operator()<SixDOFJoint3D>());

        // RagdollComponent
        RegisterSimpleTreeCodec<RagdollComponent>(
            codecs, "RagdollComponent",
            [](const ComponentWriteContext&, const RagdollComponent& r, ComponentPropertyTree& out) {
                out.Properties["Mode"] = PropertyValue::FromInt(static_cast<int>(r.Mode));
                out.Properties["AssetPath"] = PropertyValue::FromString(r.AssetPath);
                out.Properties["RagdollAsset"] = PropertyValue::FromUInt64(static_cast<uint64_t>(r.RagdollAsset));
                out.Properties["AutoGenerateFromSkeleton"] = PropertyValue::FromBool(r.AutoGenerateFromSkeleton);
                out.Properties["Stabilize"] = PropertyValue::FromBool(r.Stabilize);
                out.Properties["DisableCharacterControllerInFullRagdoll"] = PropertyValue::FromBool(r.DisableCharacterControllerInFullRagdoll);
                out.Properties["LayerIndex"] = PropertyValue::FromInt(static_cast<int>(r.LayerIndex));
                out.Properties["MotorStiffness"] = PropertyValue::FromFloat(r.MotorStiffness);
                out.Properties["MotorDamping"] = PropertyValue::FromFloat(r.MotorDamping);
                out.Properties["MaxMotorTorque"] = PropertyValue::FromFloat(r.MaxMotorTorque);
                out.Properties["DefaultBoneRadius"] = PropertyValue::FromFloat(r.DefaultBoneRadius);
                out.Properties["DefaultTotalMass"] = PropertyValue::FromFloat(r.DefaultTotalMass);
                out.Properties["PhysicsMaterialPath"] = PropertyValue::FromString(r.PhysicsMaterialPath);
                out.Properties["PhysicsMaterialAsset"] = PropertyValue::FromUInt64(static_cast<uint64_t>(r.PhysicsMaterialAsset));
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, RagdollComponent& r) {
                if (const auto* p = FindProp(tree, "Mode")) {
                    const int64_t m = std::clamp<int64_t>(p->AsInt(0), 0, 3);
                    r.Mode = static_cast<RagdollMode>(m);
                }
                if (const auto* p = FindProp(tree, "AssetPath")) r.AssetPath = p->AsString();
                if (const auto* p = FindProp(tree, "RagdollAsset")) r.RagdollAsset = UUID(p->AsUInt64(0));
                if (const auto* p = FindProp(tree, "AutoGenerateFromSkeleton")) r.AutoGenerateFromSkeleton = p->AsBool(r.AutoGenerateFromSkeleton);
                if (const auto* p = FindProp(tree, "Stabilize")) r.Stabilize = p->AsBool(r.Stabilize);
                if (const auto* p = FindProp(tree, "DisableCharacterControllerInFullRagdoll")) r.DisableCharacterControllerInFullRagdoll = p->AsBool(r.DisableCharacterControllerInFullRagdoll);
                if (const auto* p = FindProp(tree, "LayerIndex")) r.LayerIndex = static_cast<uint8_t>(p->AsInt(0) & 31);
                if (const auto* p = FindProp(tree, "MotorStiffness")) r.MotorStiffness = p->AsFloat(r.MotorStiffness);
                if (const auto* p = FindProp(tree, "MotorDamping")) r.MotorDamping = p->AsFloat(r.MotorDamping);
                if (const auto* p = FindProp(tree, "MaxMotorTorque")) r.MaxMotorTorque = p->AsFloat(r.MaxMotorTorque);
                if (const auto* p = FindProp(tree, "DefaultBoneRadius")) r.DefaultBoneRadius = p->AsFloat(r.DefaultBoneRadius);
                if (const auto* p = FindProp(tree, "DefaultTotalMass")) r.DefaultTotalMass = p->AsFloat(r.DefaultTotalMass);
                if (const auto* p = FindProp(tree, "PhysicsMaterialPath")) r.PhysicsMaterialPath = p->AsString();
                if (const auto* p = FindProp(tree, "PhysicsMaterialAsset")) r.PhysicsMaterialAsset = UUID(p->AsUInt64(0));
            },
            [](const RagdollComponent& r, std::ostream& out) {
                out << "    RagdollComponent:\n";
                out << "      Mode: " << static_cast<int>(r.Mode) << "\n";
                out << "      AssetPath: " << r.AssetPath << "\n";
                out << "      RagdollAsset: " << static_cast<uint64_t>(r.RagdollAsset) << "\n";
                out << "      AutoGenerateFromSkeleton: " << (r.AutoGenerateFromSkeleton ? "true" : "false") << "\n";
                out << "      Stabilize: " << (r.Stabilize ? "true" : "false") << "\n";
                out << "      DisableCharacterControllerInFullRagdoll: " << (r.DisableCharacterControllerInFullRagdoll ? "true" : "false") << "\n";
                out << "      LayerIndex: " << static_cast<int>(r.LayerIndex) << "\n";
                out << "      MotorStiffness: " << r.MotorStiffness << "\n";
                out << "      MotorDamping: " << r.MotorDamping << "\n";
                out << "      MaxMotorTorque: " << r.MaxMotorTorque << "\n";
                out << "      DefaultBoneRadius: " << r.DefaultBoneRadius << "\n";
                out << "      DefaultTotalMass: " << r.DefaultTotalMass << "\n";
                out << "      PhysicsMaterialPath: " << r.PhysicsMaterialPath << "\n";
                out << "      PhysicsMaterialAsset: " << static_cast<uint64_t>(r.PhysicsMaterialAsset) << "\n";
            },
            [](const std::string& trimmed, RagdollComponent& r) {
                std::string k, v;
                if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
                try {
                    if (k == "Mode") r.Mode = static_cast<RagdollMode>(std::clamp(std::stoi(v), 0, 3));
                    else if (k == "AssetPath") r.AssetPath = v;
                    else if (k == "RagdollAsset") r.RagdollAsset = UUID(std::stoull(v));
                    else if (k == "AutoGenerateFromSkeleton") r.AutoGenerateFromSkeleton = (v == "true");
                    else if (k == "Stabilize") r.Stabilize = (v == "true");
                    else if (k == "DisableCharacterControllerInFullRagdoll") r.DisableCharacterControllerInFullRagdoll = (v == "true");
                    else if (k == "LayerIndex") r.LayerIndex = static_cast<uint8_t>(std::stoi(v) & 31);
                    else if (k == "MotorStiffness") r.MotorStiffness = std::stof(v);
                    else if (k == "MotorDamping") r.MotorDamping = std::stof(v);
                    else if (k == "MaxMotorTorque") r.MaxMotorTorque = std::stof(v);
                    else if (k == "DefaultBoneRadius") r.DefaultBoneRadius = std::stof(v);
                    else if (k == "DefaultTotalMass") r.DefaultTotalMass = std::stof(v);
                    else if (k == "PhysicsMaterialPath") r.PhysicsMaterialPath = v;
                    else if (k == "PhysicsMaterialAsset") r.PhysicsMaterialAsset = UUID(std::stoull(v));
                } catch (...) {}
            },
            [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<RagdollComponent>(ctx.SrcEntity);
                copy.RuntimeRagdoll.reset();
                copy.RuntimeBoneBindings.clear();
                copy.CachedWorldBoneMatrices.clear();
                copy.BindModelBoneMatrices.clear();
                copy.AppliedMode = RagdollMode::Disabled;
                copy.HasValidWorldPoseCache = false;
                copy.CharacterWasDisabledByRagdoll = false;
                copy.NeedsPoseSnap = true;
                copy.LastDiagnostic.clear();
                ctx.DstRegistry.emplace_or_replace<RagdollComponent>(ctx.DstEntity, std::move(copy));
            });

        // PhysicsImpactAudioComponent
        RegisterSimpleTreeCodec<PhysicsImpactAudioComponent>(
            codecs, "PhysicsImpactAudioComponent",
            [](const ComponentWriteContext&, const PhysicsImpactAudioComponent& imp, ComponentPropertyTree& out) {
                out.Properties["Enabled"] = PropertyValue::FromBool(imp.Enabled);
                out.Properties["DefaultAudioAssetPath"] = PropertyValue::FromString(imp.DefaultAudioAssetPath);
                out.Properties["MinImpactSpeed"] = PropertyValue::FromFloat(imp.MinImpactSpeed);
                out.Properties["MinNormalImpulse"] = PropertyValue::FromFloat(imp.MinNormalImpulse);
                out.Properties["ReferenceImpulse"] = PropertyValue::FromFloat(imp.ReferenceImpulse);
                out.Properties["MinVolume"] = PropertyValue::FromFloat(imp.MinVolume);
                out.Properties["MaxVolume"] = PropertyValue::FromFloat(imp.MaxVolume);
                out.Properties["CooldownSeconds"] = PropertyValue::FromFloat(imp.CooldownSeconds);
                out.Properties["MaxVoices"] = PropertyValue::FromUInt64(imp.MaxVoices);
            },
            [](const ComponentReadContext&, const ComponentPropertyTree& tree, PhysicsImpactAudioComponent& imp) {
                if (const auto* p = FindProp(tree, "Enabled")) imp.Enabled = p->AsBool(imp.Enabled);
                if (const auto* p = FindProp(tree, "DefaultAudioAssetPath")) imp.DefaultAudioAssetPath = p->AsString();
                if (const auto* p = FindProp(tree, "MinImpactSpeed")) imp.MinImpactSpeed = p->AsFloat(imp.MinImpactSpeed);
                if (const auto* p = FindProp(tree, "MinNormalImpulse")) imp.MinNormalImpulse = p->AsFloat(imp.MinNormalImpulse);
                if (const auto* p = FindProp(tree, "ReferenceImpulse")) imp.ReferenceImpulse = p->AsFloat(imp.ReferenceImpulse);
                if (const auto* p = FindProp(tree, "MinVolume")) imp.MinVolume = p->AsFloat(imp.MinVolume);
                if (const auto* p = FindProp(tree, "MaxVolume")) imp.MaxVolume = p->AsFloat(imp.MaxVolume);
                if (const auto* p = FindProp(tree, "CooldownSeconds")) imp.CooldownSeconds = p->AsFloat(imp.CooldownSeconds);
                if (const auto* p = FindProp(tree, "MaxVoices")) imp.MaxVoices = static_cast<uint32_t>(p->AsUInt64(imp.MaxVoices));
            },
            [](const PhysicsImpactAudioComponent& imp, std::ostream& out) {
                out << "    PhysicsImpactAudioComponent:\n";
                out << "      Enabled: " << (imp.Enabled ? "true" : "false") << "\n";
                out << "      DefaultAudioAssetPath: " << imp.DefaultAudioAssetPath << "\n";
                out << "      MinImpactSpeed: " << imp.MinImpactSpeed << "\n";
                out << "      MinNormalImpulse: " << imp.MinNormalImpulse << "\n";
                out << "      ReferenceImpulse: " << imp.ReferenceImpulse << "\n";
                out << "      MinVolume: " << imp.MinVolume << "\n";
                out << "      MaxVolume: " << imp.MaxVolume << "\n";
                out << "      CooldownSeconds: " << imp.CooldownSeconds << "\n";
                out << "      MaxVoices: " << imp.MaxVoices << "\n";
            },
            [](const std::string& trimmed, PhysicsImpactAudioComponent& imp) {
                std::string k, v;
                if (!CodecYaml::TrySplitKeyValue(trimmed, k, v)) return;
                try {
                    if (k == "Enabled") imp.Enabled = (v == "true");
                    else if (k == "DefaultAudioAssetPath") imp.DefaultAudioAssetPath = v;
                    else if (k == "MinImpactSpeed") imp.MinImpactSpeed = std::stof(v);
                    else if (k == "MinNormalImpulse") imp.MinNormalImpulse = std::stof(v);
                    else if (k == "ReferenceImpulse") imp.ReferenceImpulse = std::stof(v);
                    else if (k == "MinVolume") imp.MinVolume = std::stof(v);
                    else if (k == "MaxVolume") imp.MaxVolume = std::stof(v);
                    else if (k == "CooldownSeconds") imp.CooldownSeconds = std::stof(v);
                    else if (k == "MaxVoices") imp.MaxVoices = static_cast<uint32_t>(std::stoull(v));
                } catch (...) {}
            },
            [](const ComponentCopyContext& ctx) {
                const auto& src = ctx.SrcRegistry.get<PhysicsImpactAudioComponent>(ctx.SrcEntity);
                auto& dst = ctx.DstRegistry.emplace_or_replace<PhysicsImpactAudioComponent>(ctx.DstEntity);
                dst.Enabled = src.Enabled;
                dst.DefaultAudioAssetPath = src.DefaultAudioAssetPath;
                dst.MinImpactSpeed = src.MinImpactSpeed;
                dst.MinNormalImpulse = src.MinNormalImpulse;
                dst.ReferenceImpulse = src.ReferenceImpulse;
                dst.MinVolume = src.MinVolume;
                dst.MaxVolume = src.MaxVolume;
                dst.CooldownSeconds = src.CooldownSeconds;
                dst.MaxVoices = src.MaxVoices;
                dst.SurfaceRules = src.SurfaceRules;
            });
    }

} // namespace Kite
