#include "SceneCodecUserContext.hpp"
#include "WorldPartitionCodecs.hpp"
#include "SceneAnimationInternal.hpp"
#include "ActorStatePersistence.hpp"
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
#include <Kite/NavigationComponents.hpp>
#include <Kite/WindComponents.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/JointComponents.hpp>
#include <Kite/RagdollComponent.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PropertyReflection.hpp>
#include <Kite/ReflectedComponentCodec.hpp>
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

        template<typename CompT, LocalShadowSettings CompT::*ShadowsMember>
        void AppendLocalShadowProperties(std::vector<PropertyMeta>& props) {
            props.push_back(MakeSubProperty<CompT, ShadowsMember, &LocalShadowSettings::CastShadows>(
                "Shadows.CastShadows", PropertyType::Bool)
                .WithDisplayName("Cast Shadows")
                .WithYamlKey("CastShadows")
                .WithCategory("Shadows"));
            props.push_back(MakeSubProperty<CompT, ShadowsMember, &LocalShadowSettings::Bias>(
                "Shadows.Bias", PropertyType::Float)
                .WithDisplayName("Shadow Bias")
                .WithYamlKey("ShadowBias")
                .WithRange(0.0f, 0.05f, 0.0001f)
                .WithCategory("Shadows"));
            props.push_back(MakeSubProperty<CompT, ShadowsMember, &LocalShadowSettings::SlopeBias>(
                "Shadows.SlopeBias", PropertyType::Float)
                .WithDisplayName("Shadow Slope Bias")
                .WithYamlKey("ShadowSlopeBias")
                .WithRange(0.0f, 0.1f, 0.0005f)
                .WithCategory("Shadows"));
            props.push_back(MakeSubProperty<CompT, ShadowsMember, &LocalShadowSettings::NormalBias>(
                "Shadows.NormalBias", PropertyType::Float)
                .WithDisplayName("Shadow Normal Bias")
                .WithYamlKey("ShadowNormalBias")
                .WithRange(0.0f, 0.2f, 0.001f)
                .WithCategory("Shadows"));
            props.push_back(MakeSubProperty<CompT, ShadowsMember, &LocalShadowSettings::FilterRadius>(
                "Shadows.FilterRadius", PropertyType::Float)
                .WithDisplayName("Shadow Filter Radius")
                .WithYamlKey("ShadowFilterRadius")
                .WithRange(0.0f, 8.0f, 0.1f)
                .WithCategory("Shadows"));
            props.push_back(MakeSubProperty<CompT, ShadowsMember, &LocalShadowSettings::NearPlane>(
                "Shadows.NearPlane", PropertyType::Float)
                .WithDisplayName("Shadow Near Plane")
                .WithYamlKey("ShadowNearPlane")
                .WithRange(0.01f, 5.0f, 0.01f)
                .WithCategory("Shadows"));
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

        // 1. MeshInstance3D (Tier 1 Pure Reflected, legacy alias "MeshComponent")
        {
            TypeDescriptor desc;
            desc.TypeName = "MeshInstance3D";
            desc.DisplayName = "Mesh Instance 3D";
            desc.Category = "Rendering";
            desc.LegacyAliases = { "MeshComponent" };
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<MeshInstance3D, &MeshInstance3D::AssetPath>("AssetPath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Mesh"),
                MakeProperty<MeshInstance3D, &MeshInstance3D::PatternMode>("PatternMode", PropertyType::Int32)
                    .WithRange(0.0f, 3.0f, 1.0f),
                MakeProperty<MeshInstance3D, &MeshInstance3D::TileScale>("TileScale", PropertyType::Float)
                    .WithRange(0.01f, 256.0f, 0.1f),
                MakeProperty<MeshInstance3D, &MeshInstance3D::Color1>("Color1", PropertyType::Color4),
                MakeProperty<MeshInstance3D, &MeshInstance3D::Color2>("Color2", PropertyType::Color4),
                MakeProperty<MeshInstance3D, &MeshInstance3D::ReceiveDecals>("ReceiveDecals", PropertyType::Bool),
                MakeProperty<MeshInstance3D, &MeshInstance3D::DecalReceiverMask>("DecalReceiverMask", PropertyType::Bitmask),
                MakeProperty<MeshInstance3D, &MeshInstance3D::LightChannelMask>("LightChannelMask", PropertyType::Bitmask),
                MakeProperty<MeshInstance3D, &MeshInstance3D::MaxWPOExtent>("MaxWPOExtent", PropertyType::Float)
                    .WithRange(0.0f, 100.0f, 0.05f),
                MakeProperty<MeshInstance3D, &MeshInstance3D::RTParticipation>("RTParticipation", PropertyType::Enum)
                    .WithEnumNames({ "Default", "ForceInclude", "ExcludeFromRT" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string {
                            switch (static_cast<RTParticipationMode>(v)) {
                                case RTParticipationMode::ForceInclude: return "ForceInclude";
                                case RTParticipationMode::ExcludeFromRT: return "ExcludeFromRT";
                                default: return "Default";
                            }
                        },
                        [](std::string_view s, uint64_t& out) -> bool {
                            if (s == "ForceInclude" || s == "1") out = static_cast<uint64_t>(RTParticipationMode::ForceInclude);
                            else if (s == "ExcludeFromRT" || s == "2") out = static_cast<uint64_t>(RTParticipationMode::ExcludeFromRT);
                            else out = static_cast<uint64_t>(RTParticipationMode::Default);
                            return true;
                        }),
                MakeProperty<MeshInstance3D, &MeshInstance3D::CastRTShadows>("CastRTShadows", PropertyType::Bool),
                MakeProperty<MeshInstance3D, &MeshInstance3D::VisibleInRTReflections>("VisibleInRTReflections", PropertyType::Bool)
            };
            RegisterWorldPartitionCodecs(codecs, std::move(desc));
        }

        // 2. MaterialComponent (Tier 3 CustomCodec + metadata descriptor)
        {
            TypeDescriptor desc;
            desc.TypeName = "MaterialComponent";
            desc.DisplayName = "Material";
            desc.Category = "Rendering";
            desc.Tier = ReflectionTier::CustomCodec;
            desc.CustomInspectorId = "MaterialComponent";
            BindComponentOps<MaterialComponent>(desc);
            ReflectionRegistry::Get().RegisterType(std::move(desc));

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
                out.Properties["FlipNormalY"] = PropertyValue::FromBool(mat.FlipNormalY);
                out.Properties["Specular"] = PropertyValue::FromFloat(mat.Specular);
                out.Properties["MicroShadowStrength"] = PropertyValue::FromFloat(mat.MicroShadowStrength);
                out.Properties["SpecularAAStrength"] = PropertyValue::FromFloat(mat.SpecularAAStrength);
                out.Properties["EnablePOMPixelDepthOffset"] = PropertyValue::FromBool(mat.EnablePOMPixelDepthOffset);
                out.Properties["PixelDepthOffsetScale"] = PropertyValue::FromFloat(mat.PixelDepthOffsetScale);
                out.Properties["MaterialShadingModel"] = PropertyValue::FromString(MaterialShadingModelToString(mat.ShadingModelUE));

                std::vector<std::string> customNames;
                customNames.reserve(mat.CustomProperties.size());
                for (const auto& p : mat.CustomProperties) {
                    customNames.push_back(p.Desc.Name);
                    const std::string base = "CustomProperties[" + p.Desc.Name + "]";
                    out.Properties[base + ".Type"] = PropertyValue::FromInt(static_cast<int64_t>(p.Desc.Type));
                    if (p.Desc.Type == ShaderPropertyType::Float) out.Properties[base + ".Value"] = PropertyValue::FromFloat(p.FloatVal);
                    else if (p.Desc.Type == ShaderPropertyType::Int) out.Properties[base + ".Value"] = PropertyValue::FromInt(p.IntVal);
                    else if (p.Desc.Type == ShaderPropertyType::Bool) out.Properties[base + ".Value"] = PropertyValue::FromBool(p.BoolVal);
                    else if (p.Desc.Type == ShaderPropertyType::Texture2D || p.Desc.Type == ShaderPropertyType::Texture2DArray) out.Properties[base + ".Value"] = PropertyValue::FromString(p.TexturePath);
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
                    const auto fmt = MaterialGraphSession::InspectMaterialAssetFile(FileSystem::ResolveAssetPath(PathFromUtf8(raw)));
                    return fmt == MaterialAssetFormat::Graph || fmt == MaterialAssetFormat::Instance;
                };
                auto isGraphHandle = [](UUID handle) {
                    if (handle == 0) return false;
                    const auto p = AssetManager::GetAssetPath(handle);
                    if (p.empty()) return false;
                    const auto fmt = MaterialGraphSession::InspectMaterialAssetFile(FileSystem::ResolveAssetPath(p));
                    return fmt == MaterialAssetFormat::Graph || fmt == MaterialAssetFormat::Instance;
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
                if (const auto* p = FindProp(tree, "FlipNormalY")) mat.FlipNormalY = p->AsBool(mat.FlipNormalY);
                if (const auto* p = FindProp(tree, "Specular")) mat.Specular = MaterialParameterBounds::ClampFinite(p->AsFloat(mat.Specular), MaterialParameterBounds::MinSpecular, MaterialParameterBounds::MaxSpecular, MaterialParameterBounds::DefaultSpecular);
                if (const auto* p = FindProp(tree, "MicroShadowStrength")) mat.MicroShadowStrength = MaterialParameterBounds::ClampFinite(p->AsFloat(mat.MicroShadowStrength), MaterialParameterBounds::MinMicroShadowStrength, MaterialParameterBounds::MaxMicroShadowStrength, MaterialParameterBounds::DefaultMicroShadowStrength);
                if (const auto* p = FindProp(tree, "SpecularAAStrength")) mat.SpecularAAStrength = MaterialParameterBounds::ClampFinite(p->AsFloat(mat.SpecularAAStrength), MaterialParameterBounds::MinSpecularAAStrength, MaterialParameterBounds::MaxSpecularAAStrength, MaterialParameterBounds::DefaultSpecularAAStrength);
                if (const auto* p = FindProp(tree, "EnablePOMPixelDepthOffset")) mat.EnablePOMPixelDepthOffset = p->AsBool(mat.EnablePOMPixelDepthOffset);
                if (const auto* p = FindProp(tree, "PixelDepthOffsetScale")) mat.PixelDepthOffsetScale = MaterialParameterBounds::ClampFinite(p->AsFloat(mat.PixelDepthOffsetScale), MaterialParameterBounds::MinPixelDepthOffsetScale, MaterialParameterBounds::MaxPixelDepthOffsetScale, MaterialParameterBounds::DefaultPixelDepthOffsetScale);
                if (const auto* p = FindProp(tree, "MaterialShadingModel")) mat.ShadingModelUE = StringToMaterialShadingModel(p->AsString());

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
                            else if (inst.Desc.Type == ShaderPropertyType::Texture2D || inst.Desc.Type == ShaderPropertyType::Texture2DArray) inst.TexturePath = vp->AsString();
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
                            else if (existing.Desc.Type == ShaderPropertyType::Texture2D || existing.Desc.Type == ShaderPropertyType::Texture2DArray) existing.TexturePath = vp->AsString();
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
                        else if (p.Desc.Type == ShaderPropertyType::Texture2D || p.Desc.Type == ShaderPropertyType::Texture2DArray) out.Properties[base + ".Value"] = PropertyValue::FromString(p.TexturePath);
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

        // 3. DirectionalLightComponent (Tier 1 Pure Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "DirectionalLightComponent";
            desc.DisplayName = "Directional Light";
            desc.Category = "Lighting";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::Color>("Color", PropertyType::Color3),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::Intensity>("Intensity", PropertyType::Float)
                    .WithRange(0.0f, 100.0f, 0.05f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::AmbientIntensity>("AmbientIntensity", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.01f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::UseTemperature>("UseTemperature", PropertyType::Bool),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::TemperatureK>("TemperatureK", PropertyType::Float)
                    .WithRange(1500.0f, 15000.0f, 50.0f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::SourceAngleDeg>("SourceAngleDeg", PropertyType::Float)
                    .WithRange(0.0f, 15.0f, 0.02f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::AtmosphereSunLight>("AtmosphereSunLight", PropertyType::Bool),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::AtmosphereSunIndex>("AtmosphereSunIndex", PropertyType::Int32)
                    .WithRange(0.0f, 1.0f, 1.0f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::DirectionMode>("DirectionMode", PropertyType::Int32)
                    .WithRange(0.0f, 1.0f, 1.0f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::Azimuth>("Azimuth", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(0.0f, 360.0f, 0.5f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::Elevation>("Elevation", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(-90.0f, 90.0f, 0.5f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::CastShadows>("CastShadows", PropertyType::Bool),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::ShadowOrthoSize>("ShadowOrthoSize", PropertyType::Float)
                    .WithRange(1.0f, 500.0f, 0.5f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::ShadowBias>("ShadowBias", PropertyType::Float)
                    .WithRange(0.0f, 0.05f, 0.0001f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::ShadowSlopeBias>("ShadowSlopeBias", PropertyType::Float)
                    .WithRange(0.0f, 0.1f, 0.0005f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::ShadowNormalBias>("ShadowNormalBias", PropertyType::Float)
                    .WithRange(0.0f, 0.2f, 0.001f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::ShadowFilterRadius>("ShadowFilterRadius", PropertyType::Float)
                    .WithRange(0.0f, 8.0f, 0.1f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::ShadowQuality>("ShadowQuality", PropertyType::Int32)
                    .WithRange(0.0f, 2.0f, 1.0f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::CascadeSplitLambda>("CascadeSplitLambda", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::MaxShadowDistance>("MaxShadowDistance", PropertyType::Float)
                    .WithRange(5.0f, 1000.0f, 1.0f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::Exposure>("Exposure", PropertyType::Float)
                    .WithRange(0.01f, 32.0f, 0.05f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::ToneMappingMode>("ToneMappingMode", PropertyType::Int32)
                    .WithRange(0.0f, 3.0f, 1.0f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::Gamma>("Gamma", PropertyType::Float)
                    .WithRange(0.5f, 4.0f, 0.05f),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::LightChannelMask>("LightChannelMask", PropertyType::Bitmask),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::CookieTexturePath>("CookieTexturePath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Texture"),
                MakeProperty<DirectionalLightComponent, &DirectionalLightComponent::CookieScale>("CookieScale", PropertyType::Float)
                    .WithRange(0.05f, 500.0f, 0.5f)
            };
            RegisterReflectedCodec<DirectionalLightComponent>(codecs, std::move(desc));
        }

        // 4. PointLightComponent (Tier 1 Pure Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "PointLightComponent";
            desc.DisplayName = "Point Light";
            desc.Category = "Lighting";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<PointLightComponent, &PointLightComponent::Color>("Color", PropertyType::Color3),
                MakeProperty<PointLightComponent, &PointLightComponent::Intensity>("Intensity", PropertyType::Float)
                    .WithRange(0.0f, 1000.0f, 0.1f),
                MakeProperty<PointLightComponent, &PointLightComponent::Radius>("Radius", PropertyType::Float)
                    .WithRange(0.05f, 500.0f, 0.1f),
                MakeProperty<PointLightComponent, &PointLightComponent::Falloff>("Falloff", PropertyType::Float)
                    .WithRange(0.1f, 8.0f, 0.05f),
                MakeProperty<PointLightComponent, &PointLightComponent::LightChannelMask>("LightChannelMask", PropertyType::Bitmask),
                MakeProperty<PointLightComponent, &PointLightComponent::IESProfilePath>("IESProfilePath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("IESProfile")
            };
            AppendLocalShadowProperties<PointLightComponent, &PointLightComponent::Shadows>(desc.Properties);
            RegisterReflectedCodec<PointLightComponent>(codecs, std::move(desc));
        }

        // 5. SpotLightComponent (Tier 1 Pure Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "SpotLightComponent";
            desc.DisplayName = "Spot Light";
            desc.Category = "Lighting";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<SpotLightComponent, &SpotLightComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<SpotLightComponent, &SpotLightComponent::Color>("Color", PropertyType::Color3),
                MakeProperty<SpotLightComponent, &SpotLightComponent::Intensity>("Intensity", PropertyType::Float)
                    .WithRange(0.0f, 1000.0f, 0.1f),
                MakeProperty<SpotLightComponent, &SpotLightComponent::Range>("Range", PropertyType::Float)
                    .WithRange(0.1f, 500.0f, 0.25f),
                MakeProperty<SpotLightComponent, &SpotLightComponent::InnerConeAngle>("InnerConeAngle", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(0.0f, 89.0f, 0.5f),
                MakeProperty<SpotLightComponent, &SpotLightComponent::OuterConeAngle>("OuterConeAngle", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(0.5f, 89.5f, 0.5f),
                MakeProperty<SpotLightComponent, &SpotLightComponent::LightChannelMask>("LightChannelMask", PropertyType::Bitmask),
                MakeProperty<SpotLightComponent, &SpotLightComponent::IESProfilePath>("IESProfilePath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("IESProfile"),
                MakeProperty<SpotLightComponent, &SpotLightComponent::CookieTexturePath>("CookieTexturePath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Texture")
            };
            AppendLocalShadowProperties<SpotLightComponent, &SpotLightComponent::Shadows>(desc.Properties);
            RegisterReflectedCodec<SpotLightComponent>(codecs, std::move(desc));
        }

        // 6. ReflectionProbeComponent (Tier 2 Hooked Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "ReflectionProbeComponent";
            desc.DisplayName = "Reflection Probe";
            desc.Category = "Lighting";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::Shape>("Shape", PropertyType::Enum)
                    .WithEnumNames({ "Box", "Sphere" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string { return static_cast<ProbeShape>(v) == ProbeShape::Sphere ? "Sphere" : "Box"; },
                        [](std::string_view s, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>((s == "Sphere" || s == "1") ? ProbeShape::Sphere : ProbeShape::Box);
                            return true;
                        }),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::BoxExtents>("BoxExtents", PropertyType::Vec3),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::Radius>("Radius", PropertyType::Float)
                    .WithRange(0.01f, 500.0f, 0.1f),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::BoxOffset>("BoxOffset", PropertyType::Vec3),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::Intensity>("Intensity", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.05f),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::CubemapPath>("CubemapPath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Texture"),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::ParallaxCorrected>("ParallaxCorrected", PropertyType::Bool),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::DynamicCapture>("DynamicCapture", PropertyType::Bool),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::CaptureResolution>("CaptureResolution", PropertyType::UInt32)
                    .WithRange(32.0f, 512.0f, 32.0f),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::CaptureShadows>("CaptureShadows", PropertyType::Bool),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::CaptureNearPlane>("CaptureNearPlane", PropertyType::Float)
                    .WithRange(0.01f, 50.0f, 0.01f),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::CaptureFarPlane>("CaptureFarPlane", PropertyType::Float)
                    .WithRange(0.1f, 5000.0f, 1.0f),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::CaptureMode>("CaptureMode", PropertyType::Enum)
                    .WithEnumNames({ "Automatic", "OnLoad", "Manual" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string { return ReflectionProbeCaptureModeToString(static_cast<ReflectionProbeCaptureMode>(v)); },
                        [](std::string_view s, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>(StringToReflectionProbeCaptureMode(s));
                            return true;
                        }),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::StorageMode>("StorageMode", PropertyType::Enum)
                    .WithEnumNames({ "Auto", "Cubemap", "OctahedralAtlas" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string { return ReflectionProbeStorageModeToString(static_cast<ReflectionProbeStorageMode>(v)); },
                        [](std::string_view s, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>(StringToReflectionProbeStorageMode(s));
                            return true;
                        }),
                MakeProperty<ReflectionProbeComponent, &ReflectionProbeComponent::BlendDistance>("BlendDistance", PropertyType::Float)
                    .WithRange(0.0f, 50.0f, 0.1f)
            };
            desc.PostDeserializeClampFn = [](void* component) {
                auto& c = *static_cast<ReflectionProbeComponent*>(component);
                if (std::isfinite(c.BoxExtents.x) && std::isfinite(c.BoxExtents.y) && std::isfinite(c.BoxExtents.z)) {
                    c.BoxExtents = glm::max(c.BoxExtents, glm::vec3(0.01f));
                } else {
                    c.BoxExtents = glm::vec3(10.0f);
                }
                c.Radius = std::isfinite(c.Radius) ? std::max(0.01f, c.Radius) : 10.0f;
                if (!std::isfinite(c.BoxOffset.x) || !std::isfinite(c.BoxOffset.y) || !std::isfinite(c.BoxOffset.z)) {
                    c.BoxOffset = glm::vec3(0.0f);
                }
                c.Intensity = std::isfinite(c.Intensity) ? std::clamp(c.Intensity, 0.0f, 10.0f) : 1.0f;
                c.CaptureResolution = std::clamp<uint32_t>(c.CaptureResolution, 32u, 512u);
                c.CaptureNearPlane = std::isfinite(c.CaptureNearPlane) ? std::max(0.01f, c.CaptureNearPlane) : 0.1f;
                c.CaptureFarPlane = std::isfinite(c.CaptureFarPlane) ? std::max(0.1f, c.CaptureFarPlane) : 100.0f;
                c.BlendDistance = std::isfinite(c.BlendDistance) ? std::max(0.0f, c.BlendDistance) : 0.0f;
            };
            RegisterReflectedCodec<ReflectionProbeComponent>(codecs, std::move(desc));
        }

        // 7. PlanarReflectionComponent (Tier 2 Hooked Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "PlanarReflectionComponent";
            desc.DisplayName = "Planar Reflection";
            desc.Category = "Lighting";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::HalfExtents>("HalfExtents", PropertyType::Vec2),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::ResolutionScale>("ResolutionScale", PropertyType::Float)
                    .WithRange(0.25f, 1.0f, 0.05f),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::ClipPlaneOffset>("ClipPlaneOffset", PropertyType::Float),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::EdgeFadeDistance>("EdgeFadeDistance", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.05f),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::MaxRoughness>("MaxRoughness", PropertyType::Float)
                    .WithRange(0.02f, 1.0f, 0.01f),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::Intensity>("Intensity", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.05f),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::CaptureNearPlane>("CaptureNearPlane", PropertyType::Float)
                    .WithRange(0.01f, 50.0f, 0.01f),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::CaptureFarPlane>("CaptureFarPlane", PropertyType::Float)
                    .WithRange(0.1f, 5000.0f, 1.0f),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::CaptureShadows>("CaptureShadows", PropertyType::Bool),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::CaptureSkybox>("CaptureSkybox", PropertyType::Bool),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::ClipToExtents>("ClipToExtents", PropertyType::Bool),
                MakeProperty<PlanarReflectionComponent, &PlanarReflectionComponent::CaptureMode>("CaptureMode", PropertyType::Enum)
                    .WithEnumNames({ "Automatic", "OnDemand" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string { return PlanarReflectionCaptureModeToString(static_cast<PlanarReflectionCaptureMode>(v)); },
                        [](std::string_view s, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>(StringToPlanarReflectionCaptureMode(s));
                            return true;
                        })
            };
            desc.PostDeserializeClampFn = [](void* component) {
                auto& c = *static_cast<PlanarReflectionComponent*>(component);
                if (std::isfinite(c.HalfExtents.x) && std::isfinite(c.HalfExtents.y)) {
                    c.HalfExtents = glm::max(c.HalfExtents, glm::vec2(0.01f));
                } else {
                    c.HalfExtents = glm::vec2(5.0f);
                }
                c.ResolutionScale = std::isfinite(c.ResolutionScale) ? std::clamp(c.ResolutionScale, 0.25f, 1.0f) : 0.5f;
                if (!std::isfinite(c.ClipPlaneOffset)) c.ClipPlaneOffset = 0.0f;
                c.EdgeFadeDistance = std::isfinite(c.EdgeFadeDistance) ? std::max(0.0f, c.EdgeFadeDistance) : 0.15f;
                c.MaxRoughness = std::isfinite(c.MaxRoughness) ? std::clamp(c.MaxRoughness, 0.02f, 1.0f) : 0.45f;
                c.Intensity = std::isfinite(c.Intensity) ? std::clamp(c.Intensity, 0.0f, 10.0f) : 1.0f;
                c.CaptureNearPlane = std::isfinite(c.CaptureNearPlane) ? std::max(0.01f, c.CaptureNearPlane) : 0.1f;
                c.CaptureFarPlane = std::isfinite(c.CaptureFarPlane) ? std::max(0.1f, c.CaptureFarPlane) : 1000.0f;
            };
            RegisterReflectedCodec<PlanarReflectionComponent>(codecs, std::move(desc));
        }

        // 7b. DecalVolumeComponent (Tier 2 Hooked Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "DecalVolumeComponent";
            desc.DisplayName = "Decal Volume";
            desc.Category = "Rendering";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::MaterialHandle>("MaterialHandle", PropertyType::AssetUUID,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Material"),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::MaterialPath>("MaterialPath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Material"),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::BoxExtents>("BoxExtents", PropertyType::Vec3),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::Priority>("Priority", PropertyType::Int32),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::SortOrder>("SortOrder", PropertyType::Int32),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::LayerMask>("LayerMask", PropertyType::Bitmask),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::ChannelMask>("ChannelMask", PropertyType::Bitmask)
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string { return DecalChannelMaskToString(static_cast<DecalChannelMask>(v)); },
                        [](std::string_view s, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>(StringToDecalChannelMask(s));
                            return true;
                        }),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::NormalBlendMode>("NormalBlendMode", PropertyType::Enum)
                    .WithEnumNames({ "ReorientedNormalMapping", "Replace", "Blend" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string { return DecalNormalBlendModeToString(static_cast<DecalNormalBlendMode>(v)); },
                        [](std::string_view s, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>(StringToDecalNormalBlendMode(s));
                            return true;
                        }),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::FadeDistance>("FadeDistance", PropertyType::Float)
                    .WithRange(0.0f, 1000.0f, 0.5f),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::FadeRange>("FadeRange", PropertyType::Float)
                    .WithRange(0.0f, 500.0f, 0.25f),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::AngleFadeStart>("AngleFadeStart", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::AngleFadeEnd>("AngleFadeEnd", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::TintColor>("TintColor", PropertyType::Color4),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::Opacity>("Opacity", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::OverrideRoughness>("OverrideRoughness", PropertyType::Bool),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::RoughnessOverride>("RoughnessOverride", PropertyType::Float)
                    .WithRange(0.04f, 1.0f, 0.01f),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::OverrideMetallic>("OverrideMetallic", PropertyType::Bool),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::MetallicOverride>("MetallicOverride", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::NormalStrength>("NormalStrength", PropertyType::Float)
                    .WithRange(0.0f, 4.0f, 0.05f),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::UVScale>("UVScale", PropertyType::Vec2),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::UVOffset>("UVOffset", PropertyType::Vec2),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::AffectStaticMeshes>("AffectStaticMeshes", PropertyType::Bool),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::AffectSkeletalMeshes>("AffectSkeletalMeshes", PropertyType::Bool),
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::EditorOnly>("EditorOnly", PropertyType::Bool)
            };
            desc.PostReadFn = [](const ComponentReadContext& ctx, void* component) {
                auto& c = *static_cast<DecalVolumeComponent*>(component);
                if (ctx.ResolveResources && c.MaterialHandle != 0) {
                    AssetManager::TrackReferencedAsset(c.MaterialHandle, c.MaterialPath);
                    const auto resolved = AssetManager::GetRelativeAssetPath(c.MaterialHandle);
                    if (!resolved.empty()) {
                        c.MaterialPath = resolved.generic_string();
                    }
                }
                SanitizeDecalVolumeComponent(c);
            };
            ReflectedCodecOverrides overrides;
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("DecalVolumeComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<DecalVolumeComponent>(ctx.Entity)) {
                    return false;
                }
                const auto& c = ctx.Registry.get<DecalVolumeComponent>(ctx.Entity);
                if (!ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &c, out)) {
                    return false;
                }
                uint64_t handleVal = static_cast<uint64_t>(c.MaterialHandle);
                if (handleVal == 0 && !c.MaterialPath.empty() && ctx.IncludeRuntimeQueries) {
                    handleVal = static_cast<uint64_t>(AssetManager::GetAssetUUID(FileSystem::ResolveAssetPath(PathFromUtf8(c.MaterialPath))));
                    out.Properties["MaterialHandle"] = PropertyValue::FromUInt64(handleVal);
                }
                return true;
            };
            RegisterReflectedCodec<DecalVolumeComponent>(codecs, std::move(desc), std::move(overrides));
        }

        // 8. RectLightComponent (Tier 2 Hooked Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "RectLightComponent";
            desc.DisplayName = "Rect Light";
            desc.Category = "Lighting";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<RectLightComponent, &RectLightComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<RectLightComponent, &RectLightComponent::Shape>("Shape", PropertyType::Enum)
                    .WithEnumNames({ "Rectangle", "Disk" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string { return static_cast<AreaLightShape>(v) == AreaLightShape::Disk ? "Disk" : "Rectangle"; },
                        [](std::string_view s, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>((s == "Disk" || s == "1") ? AreaLightShape::Disk : AreaLightShape::Rectangle);
                            return true;
                        }),
                MakeProperty<RectLightComponent, &RectLightComponent::ShadowPolicy>("ShadowPolicy", PropertyType::Enum)
                    .WithEnumNames({ "UnshadowedAnalyticLTC", "VSMSoftArea", "AreaLightRTShadow" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string {
                            return AreaLightShadowPolicyName(static_cast<AreaLightShadowPolicy>(v));
                        },
                        [](std::string_view s, uint64_t& out) -> bool {
                            if (s == "VSMSoftArea" || s == "1") {
                                out = static_cast<uint64_t>(AreaLightShadowPolicy::VSMSoftArea);
                            } else if (s == "AreaLightRTShadow" || s == "2") {
                                out = static_cast<uint64_t>(AreaLightShadowPolicy::AreaLightRTShadow);
                            } else {
                                out = static_cast<uint64_t>(AreaLightShadowPolicy::UnshadowedAnalyticLTC);
                            }
                            return true;
                        }),
                MakeProperty<RectLightComponent, &RectLightComponent::Color>("Color", PropertyType::Color3),
                MakeProperty<RectLightComponent, &RectLightComponent::Intensity>("Intensity", PropertyType::Float)
                    .WithRange(0.0f, 1000.0f, 0.1f),
                MakeProperty<RectLightComponent, &RectLightComponent::Width>("Width", PropertyType::Float)
                    .WithRange(0.01f, 200.0f, 0.05f),
                MakeProperty<RectLightComponent, &RectLightComponent::Height>("Height", PropertyType::Float)
                    .WithRange(0.01f, 200.0f, 0.05f),
                MakeProperty<RectLightComponent, &RectLightComponent::Range>("Range", PropertyType::Float)
                    .WithRange(0.0f, 500.0f, 0.25f),
                MakeProperty<RectLightComponent, &RectLightComponent::TwoSided>("TwoSided", PropertyType::Bool),
                MakeProperty<RectLightComponent, &RectLightComponent::LightChannelMask>("LightChannelMask", PropertyType::Bitmask),
                MakeProperty<RectLightComponent, &RectLightComponent::CookieTexturePath>("CookieTexturePath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Texture")
            };
            AppendLocalShadowProperties<RectLightComponent, &RectLightComponent::Shadows>(desc.Properties);
            desc.PostDeserializeClampFn = [](void* component) {
                auto& c = *static_cast<RectLightComponent*>(component);
                const auto policyVal = static_cast<uint8_t>(c.ShadowPolicy);
                c.ShadowPolicy = (policyVal <= static_cast<uint8_t>(AreaLightShadowPolicy::AreaLightRTShadow))
                    ? static_cast<AreaLightShadowPolicy>(policyVal)
                    : AreaLightShadowPolicy::UnshadowedAnalyticLTC;
                c.Intensity = std::isfinite(c.Intensity) ? std::max(0.0f, c.Intensity) : 10.0f;
                c.Width = std::isfinite(c.Width) ? std::max(0.01f, c.Width) : 2.0f;
                c.Height = std::isfinite(c.Height) ? std::max(0.01f, c.Height) : 1.0f;
                c.Range = std::isfinite(c.Range) ? std::max(0.0f, c.Range) : 20.0f;
            };
            RegisterReflectedCodec<RectLightComponent>(codecs, std::move(desc));
        }

        // 9. VolumetricFogComponent (Tier 2 Hooked Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "VolumetricFogComponent";
            desc.DisplayName = "Volumetric Fog";
            desc.Category = "Environment";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<VolumetricFogComponent, &VolumetricFogComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<VolumetricFogComponent, &VolumetricFogComponent::Density>("Density", PropertyType::Float)
                    .WithRange(0.0f, 2.0f, 0.001f),
                MakeProperty<VolumetricFogComponent, &VolumetricFogComponent::HeightFalloff>("HeightFalloff", PropertyType::Float)
                    .WithRange(0.0f, 2.0f, 0.005f),
                MakeProperty<VolumetricFogComponent, &VolumetricFogComponent::ScatteringAsymmetry>("ScatteringAsymmetry", PropertyType::Float)
                    .WithRange(-0.95f, 0.95f, 0.01f),
                MakeProperty<VolumetricFogComponent, &VolumetricFogComponent::Color>("Color", PropertyType::Color3),
                MakeProperty<VolumetricFogComponent, &VolumetricFogComponent::MaxDistance>("MaxDistance", PropertyType::Float)
                    .WithRange(1.0f, 2000.0f, 1.0f),
                MakeProperty<VolumetricFogComponent, &VolumetricFogComponent::Intensity>("Intensity", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.05f)
            };
            desc.PostDeserializeClampFn = [](void* component) {
                auto& c = *static_cast<VolumetricFogComponent*>(component);
                c.Density = std::isfinite(c.Density) ? std::max(0.0f, c.Density) : 0.02f;
                c.HeightFalloff = std::isfinite(c.HeightFalloff) ? std::max(0.0f, c.HeightFalloff) : 0.1f;
                c.ScatteringAsymmetry = std::isfinite(c.ScatteringAsymmetry) ? std::clamp(c.ScatteringAsymmetry, -0.95f, 0.95f) : 0.7f;
                if (std::isfinite(c.Color.x) && std::isfinite(c.Color.y) && std::isfinite(c.Color.z)) {
                    c.Color = glm::clamp(c.Color, glm::vec3(0.0f), glm::vec3(1.0f));
                } else {
                    c.Color = glm::vec3(0.8f, 0.85f, 0.9f);
                }
                if (!std::isfinite(c.MaxDistance)) c.MaxDistance = 100.0f;
                c.Intensity = std::isfinite(c.Intensity) ? std::max(0.0f, c.Intensity) : 1.0f;
            };
            RegisterReflectedCodec<VolumetricFogComponent>(codecs, std::move(desc));
        }

        // 9b. VolumetricCloudComponent (Tier 2 Hooked Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "VolumetricCloudComponent";
            desc.DisplayName = "Volumetric Clouds";
            desc.Category = "Environment";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::BottomAltitudeKm>("BottomAltitudeKm", PropertyType::Float)
                    .WithRange(0.1f, 30.0f, 0.1f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::TopAltitudeKm>("TopAltitudeKm", PropertyType::Float)
                    .WithRange(0.5f, 50.0f, 0.1f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::Coverage>("Coverage", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::Density>("Density", PropertyType::Float)
                    .WithRange(0.0f, 0.5f, 0.002f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::DetailErosion>("DetailErosion", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::SilverLiningIntensity>("SilverLiningIntensity", PropertyType::Float)
                    .WithRange(0.0f, 4.0f, 0.05f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::SilverLiningSpread>("SilverLiningSpread", PropertyType::Float)
                    .WithRange(0.05f, 1.0f, 0.02f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::MultiScatterContribution>("MultiScatterContribution", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.02f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::WindSpeedScale>("WindSpeedScale", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.05f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::ShadowExtentMeters>("ShadowExtentMeters", PropertyType::Float)
                    .WithRange(500.0f, 50000.0f, 100.0f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::ShadowIntensity>("ShadowIntensity", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.02f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::TemporalBlendFactor>("TemporalBlendFactor", PropertyType::Float)
                    .WithRange(0.0f, 0.96f, 0.02f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::MaxRaymarchSteps>("MaxRaymarchSteps", PropertyType::UInt32)
                    .WithRange(16.0f, 128.0f, 4.0f),
                MakeProperty<VolumetricCloudComponent, &VolumetricCloudComponent::Albedo>("Albedo", PropertyType::Color3)
            };
            desc.PostDeserializeClampFn = [](void* component) {
                auto& c = *static_cast<VolumetricCloudComponent*>(component);
                c.BottomAltitudeKm = std::isfinite(c.BottomAltitudeKm) ? std::clamp(c.BottomAltitudeKm, 0.1f, 30.0f) : 1.5f;
                c.TopAltitudeKm = std::isfinite(c.TopAltitudeKm)
                    ? std::clamp(c.TopAltitudeKm, c.BottomAltitudeKm + 0.25f, 60.0f)
                    : (c.BottomAltitudeKm + 3.5f);
                c.Coverage = std::isfinite(c.Coverage) ? std::clamp(c.Coverage, 0.0f, 1.0f) : 0.52f;
                c.Density = std::isfinite(c.Density) ? std::clamp(c.Density, 0.0f, 0.5f) : 0.045f;
                c.DetailErosion = std::isfinite(c.DetailErosion) ? std::clamp(c.DetailErosion, 0.0f, 1.0f) : 0.35f;
                c.SilverLiningIntensity = std::isfinite(c.SilverLiningIntensity) ? std::clamp(c.SilverLiningIntensity, 0.0f, 4.0f) : 0.8f;
                c.SilverLiningSpread = std::isfinite(c.SilverLiningSpread) ? std::clamp(c.SilverLiningSpread, 0.05f, 1.0f) : 0.6f;
                c.MultiScatterContribution = std::isfinite(c.MultiScatterContribution) ? std::clamp(c.MultiScatterContribution, 0.0f, 1.0f) : 0.5f;
                c.WindSpeedScale = std::isfinite(c.WindSpeedScale) ? std::clamp(c.WindSpeedScale, 0.0f, 10.0f) : 1.0f;
                c.ShadowExtentMeters = std::isfinite(c.ShadowExtentMeters) ? std::clamp(c.ShadowExtentMeters, 500.0f, 50000.0f) : 8000.0f;
                c.ShadowIntensity = std::isfinite(c.ShadowIntensity) ? std::clamp(c.ShadowIntensity, 0.0f, 1.0f) : 0.85f;
                c.TemporalBlendFactor = std::isfinite(c.TemporalBlendFactor) ? std::clamp(c.TemporalBlendFactor, 0.0f, 0.96f) : 0.88f;
                c.MaxRaymarchSteps = std::clamp(c.MaxRaymarchSteps, 16u, 128u);
                if (std::isfinite(c.Albedo.x) && std::isfinite(c.Albedo.y) && std::isfinite(c.Albedo.z)) {
                    c.Albedo = glm::clamp(c.Albedo, glm::vec3(0.0f), glm::vec3(2.0f));
                } else {
                    c.Albedo = glm::vec3(1.0f);
                }
            };
            RegisterReflectedCodec<VolumetricCloudComponent>(codecs, std::move(desc));
        }

        // 10. DDGIProbeGridComponent (Tier 1 Pure Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "DDGIProbeGridComponent";
            desc.DisplayName = "DDGI Probe Grid";
            desc.Category = "Lighting";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::GridDimensions>("GridDimensions", PropertyType::IVec3),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::GridSpacing>("GridSpacing", PropertyType::Vec3),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::GridOrigin>("GridOrigin", PropertyType::Vec3),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::EnergyMultiplier>("EnergyMultiplier", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.05f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::RaysPerProbe>("RaysPerProbe", PropertyType::Int32)
                    .WithRange(16.0f, 1024.0f, 16.0f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::UpdateFraction>("UpdateFraction", PropertyType::Float)
                    .WithRange(0.01f, 1.0f, 0.01f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::MaxProbesPerFrame>("MaxProbesPerFrame", PropertyType::Int32)
                    .WithRange(1.0f, 512.0f, 1.0f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::Hysteresis>("Hysteresis", PropertyType::Float)
                    .WithRange(0.0f, 0.99f, 0.01f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::ViewBias>("ViewBias", PropertyType::Float)
                    .WithRange(0.0f, 2.0f, 0.01f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::NormalBias>("NormalBias", PropertyType::Float)
                    .WithRange(0.0f, 2.0f, 0.01f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::CascadeCount>("CascadeCount", PropertyType::Int32)
                    .WithRange(1.0f, 3.0f, 1.0f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::CascadeSpacingScale>("CascadeSpacingScale", PropertyType::Float)
                    .WithRange(1.5f, 8.0f, 0.25f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::FollowCamera>("FollowCamera", PropertyType::Bool),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::CascadeBlendFraction>("CascadeBlendFraction", PropertyType::Float)
                    .WithRange(0.05f, 0.45f, 0.01f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::EnableProbeRelocation>("EnableProbeRelocation", PropertyType::Bool),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::EnableProbeClassification>("EnableProbeClassification", PropertyType::Bool),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::RelocationMinFrontfaceDist>("RelocationMinFrontfaceDist", PropertyType::Float)
                    .WithRange(0.02f, 2.0f, 0.02f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::RelocationMaxOffsetFraction>("RelocationMaxOffsetFraction", PropertyType::Float)
                    .WithRange(0.0f, 0.45f, 0.02f),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::UseCoarseLODCapture>("UseCoarseLODCapture", PropertyType::Bool),
                MakeProperty<DDGIProbeGridComponent, &DDGIProbeGridComponent::BackendMode>("BackendMode", PropertyType::Enum)
                    .WithEnumNames({ "RasterCapture", "RTDDGI" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string {
                            return static_cast<DDGIBackendMode>(v) == DDGIBackendMode::RTDDGI ? "RTDDGI" : "RasterCapture";
                        },
                        [](std::string_view s, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>((s == "RTDDGI" || s == "1") ? DDGIBackendMode::RTDDGI : DDGIBackendMode::RasterCapture);
                            return true;
                        })
            };
            RegisterReflectedCodec<DDGIProbeGridComponent>(codecs, std::move(desc));
        }

        // 11. SkyboxComponent (Tier 1 Pure Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "SkyboxComponent";
            desc.DisplayName = "Skybox";
            desc.Category = "Environment";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<SkyboxComponent, &SkyboxComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<SkyboxComponent, &SkyboxComponent::EnvironmentLighting>("EnvironmentLighting", PropertyType::Bool),
                MakeProperty<SkyboxComponent, &SkyboxComponent::Type>("SkyboxType", PropertyType::Int32)
                    .WithRange(0.0f, 2.0f, 1.0f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::HDRPath>("HDRPath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Texture"),
                MakeProperty<SkyboxComponent, &SkyboxComponent::Intensity>("Intensity", PropertyType::Float)
                    .WithRange(0.0f, 20.0f, 0.05f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::Exposure>("Exposure", PropertyType::Float)
                    .WithRange(0.01f, 16.0f, 0.05f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::EnvironmentRotation>("EnvironmentRotation", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(0.0f, 360.0f, 0.5f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::ZenithColor>("ZenithColor", PropertyType::Color3),
                MakeProperty<SkyboxComponent, &SkyboxComponent::HorizonColor>("HorizonColor", PropertyType::Color3),
                MakeProperty<SkyboxComponent, &SkyboxComponent::GroundColor>("GroundColor", PropertyType::Color3),
                MakeProperty<SkyboxComponent, &SkyboxComponent::SunSize>("SunSize", PropertyType::Float)
                    .WithRange(0.001f, 0.5f, 0.001f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::SunGlow>("SunGlow", PropertyType::Float)
                    .WithRange(0.0f, 2.0f, 0.01f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::Turbidity>("Turbidity", PropertyType::Float)
                    .WithRange(0.1f, 10.0f, 0.05f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::SyncWithSun>("SyncWithSun", PropertyType::Bool),
                MakeProperty<SkyboxComponent, &SkyboxComponent::CustomAzimuth>("CustomAzimuth", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(0.0f, 360.0f, 0.5f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::CustomElevation>("CustomElevation", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(-90.0f, 90.0f, 0.5f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::HemisphereAmbient>("HemisphereAmbient", PropertyType::Bool),
                MakeProperty<SkyboxComponent, &SkyboxComponent::PhysicalSunAngularRadius>("PhysicalSunAngularRadius", PropertyType::Float)
                    .WithRange(0.001f, 0.25f, 0.0005f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::PlanetRadiusKm>("PlanetRadiusKm", PropertyType::Float)
                    .WithRange(1000.0f, 20000.0f, 10.0f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::AtmosphereHeightKm>("AtmosphereHeightKm", PropertyType::Float)
                    .WithRange(10.0f, 300.0f, 1.0f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::RayleighScattering>("RayleighScattering", PropertyType::Vec3),
                MakeProperty<SkyboxComponent, &SkyboxComponent::RayleighScaleHeightKm>("RayleighScaleHeightKm", PropertyType::Float)
                    .WithRange(0.5f, 32.0f, 0.1f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::MieScattering>("MieScattering", PropertyType::Float)
                    .WithRange(0.0f, 0.1f, 0.0001f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::MieExtinction>("MieExtinction", PropertyType::Float)
                    .WithRange(0.0f, 0.1f, 0.0001f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::MieScatteringCoeff>("MieScatteringCoeff", PropertyType::Vec3),
                MakeProperty<SkyboxComponent, &SkyboxComponent::MieAbsorptionCoeff>("MieAbsorptionCoeff", PropertyType::Vec3),
                MakeProperty<SkyboxComponent, &SkyboxComponent::MieScaleHeightKm>("MieScaleHeightKm", PropertyType::Float)
                    .WithRange(0.1f, 16.0f, 0.05f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::MieAnisotropy>("MieAnisotropy", PropertyType::Float)
                    .WithRange(-0.95f, 0.95f, 0.01f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::OzoneAbsorption>("OzoneAbsorption", PropertyType::Vec3),
                MakeProperty<SkyboxComponent, &SkyboxComponent::OzoneCenterKm>("OzoneCenterKm", PropertyType::Float)
                    .WithRange(5.0f, 60.0f, 0.5f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::OzoneWidthKm>("OzoneWidthKm", PropertyType::Float)
                    .WithRange(1.0f, 40.0f, 0.5f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::GroundAlbedo>("GroundAlbedo", PropertyType::Color3),
                MakeProperty<SkyboxComponent, &SkyboxComponent::LowerHemisphereColor>("LowerHemisphereColor", PropertyType::Color3),
                MakeProperty<SkyboxComponent, &SkyboxComponent::LowerHemisphereIsSolidColor>("LowerHemisphereIsSolidColor", PropertyType::Bool),
                MakeProperty<SkyboxComponent, &SkyboxComponent::AerialPerspectiveDistanceKm>("AerialPerspectiveDistanceKm", PropertyType::Float)
                    .WithRange(0.5f, 256.0f, 0.5f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::AerialPerspectiveStartDistanceKm>("AerialPerspectiveStartDistanceKm", PropertyType::Float)
                    .WithRange(0.0f, 64.0f, 0.1f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::AerialPerspectiveIntensity>("AerialPerspectiveIntensity", PropertyType::Float)
                    .WithRange(0.0f, 4.0f, 0.05f),
                MakeProperty<SkyboxComponent, &SkyboxComponent::AtmosphericWeatherTurbidity>("AtmosphericWeatherTurbidity", PropertyType::Float)
                    .WithRange(0.1f, 5.0f, 0.05f)
            };
            RegisterReflectedCodec<SkyboxComponent>(codecs, std::move(desc));
        }

        // 12. CameraComponent (Tier 2 Hooked Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "CameraComponent";
            desc.DisplayName = "Camera";
            desc.Category = "Camera";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<CameraComponent, &CameraComponent::Projection>("Projection", PropertyType::Enum)
                    .WithEnumNames({ "Perspective", "Orthographic" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string {
                            return static_cast<CameraProjectionType>(v) == CameraProjectionType::Orthographic ? "Orthographic" : "Perspective";
                        },
                        [](std::string_view s, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>((s == "Orthographic" || s == "1")
                                ? CameraProjectionType::Orthographic : CameraProjectionType::Perspective);
                            return true;
                        }),
                MakeProperty<CameraComponent, &CameraComponent::Primary>("Primary", PropertyType::Bool),
                MakeProperty<CameraComponent, &CameraComponent::Priority>("Priority", PropertyType::Int32),
                MakeProperty<CameraComponent, &CameraComponent::FOV>("FOV", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(5.0f, 165.0f, 0.5f),
                MakeProperty<CameraComponent, &CameraComponent::OrthoSize>("OrthoSize", PropertyType::Float)
                    .WithRange(0.05f, 10000.0f, 0.1f),
                MakeProperty<CameraComponent, &CameraComponent::NearClip>("NearClip", PropertyType::Float)
                    .WithRange(0.001f, 100.0f, 0.01f),
                MakeProperty<CameraComponent, &CameraComponent::FarClip>("FarClip", PropertyType::Float)
                    .WithRange(0.1f, 100000.0f, 1.0f),
                MakeProperty<CameraComponent, &CameraComponent::AspectMode>("AspectMode", PropertyType::Enum)
                    .WithEnumNames({ "MatchViewport", "FixedAspect" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string {
                            return static_cast<CameraAspectMode>(v) == CameraAspectMode::FixedAspect ? "FixedAspect" : "MatchViewport";
                        },
                        [](std::string_view s, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>((s == "FixedAspect" || s == "1")
                                ? CameraAspectMode::FixedAspect : CameraAspectMode::MatchViewport);
                            return true;
                        }),
                MakeProperty<CameraComponent, &CameraComponent::FixedAspectRatio>("FixedAspectRatio", PropertyType::Float)
                    .WithRange(0.05f, 20.0f, 0.01f),
                MakeProperty<CameraComponent, &CameraComponent::CullingMask>("CullingMask", PropertyType::Bitmask),
                MakeProperty<CameraComponent, &CameraComponent::ViewportRect>("ViewportRect", PropertyType::Vec4),
                MakeProperty<CameraComponent, &CameraComponent::ClearMode>("ClearMode", PropertyType::Enum)
                    .WithEnumNames({ "ClearColorAndDepth", "ClearDepthOnly", "DontClear" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string {
                            switch (static_cast<CameraClearMode>(v)) {
                                case CameraClearMode::ClearDepthOnly: return "ClearDepthOnly";
                                case CameraClearMode::DontClear:      return "DontClear";
                                default:                              return "ClearColorAndDepth";
                            }
                        },
                        [](std::string_view s, uint64_t& out) -> bool {
                            if (s == "ClearDepthOnly" || s == "1") out = static_cast<uint64_t>(CameraClearMode::ClearDepthOnly);
                            else if (s == "DontClear" || s == "2") out = static_cast<uint64_t>(CameraClearMode::DontClear);
                            else out = static_cast<uint64_t>(CameraClearMode::ClearColorAndDepth);
                            return true;
                        }),
                MakeProperty<CameraComponent, &CameraComponent::TargetTextureId>("TargetTextureId", PropertyType::String),
                MakeProperty<CameraComponent, &CameraComponent::TargetTextureWidth>("TargetTextureWidth", PropertyType::UInt32)
                    .WithRange(16.0f, 4096.0f, 16.0f),
                MakeProperty<CameraComponent, &CameraComponent::TargetTextureHeight>("TargetTextureHeight", PropertyType::UInt32)
                    .WithRange(16.0f, 4096.0f, 16.0f),
                MakeProperty<CameraComponent, &CameraComponent::BlendTime>("BlendTime", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.05f),
                MakeProperty<CameraComponent, &CameraComponent::BlendCurve>("BlendCurve", PropertyType::Enum)
                    .WithEnumNames({ "Linear", "SmoothStep", "EaseInOut" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string {
                            switch (static_cast<CameraBlendCurve>(v)) {
                                case CameraBlendCurve::Linear:    return "Linear";
                                case CameraBlendCurve::EaseInOut: return "EaseInOut";
                                default:                          return "SmoothStep";
                            }
                        },
                        [](std::string_view s, uint64_t& out) -> bool {
                            if (s == "Linear" || s == "0") out = static_cast<uint64_t>(CameraBlendCurve::Linear);
                            else if (s == "EaseInOut" || s == "2") out = static_cast<uint64_t>(CameraBlendCurve::EaseInOut);
                            else out = static_cast<uint64_t>(CameraBlendCurve::SmoothStep);
                            return true;
                        }),
                MakeProperty<CameraComponent, &CameraComponent::OverridePostProcess>("OverridePostProcess", PropertyType::Bool),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::OverrideExposure>(
                    "PostProcess.OverrideExposure", PropertyType::Bool).WithYamlKey("OverrideExposure").WithCategory("PostProcess"),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::Exposure>(
                    "PostProcess.Exposure", PropertyType::Float).WithYamlKey("Exposure").WithCategory("PostProcess").WithRange(0.01f, 32.0f, 0.05f),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::OverrideToneMappingMode>(
                    "PostProcess.OverrideToneMappingMode", PropertyType::Bool).WithYamlKey("OverrideToneMappingMode").WithCategory("PostProcess"),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::ToneMappingMode>(
                    "PostProcess.ToneMappingMode", PropertyType::Int32).WithYamlKey("ToneMappingMode").WithCategory("PostProcess").WithRange(0.0f, 3.0f, 1.0f),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::OverrideBloomIntensity>(
                    "PostProcess.OverrideBloomIntensity", PropertyType::Bool).WithYamlKey("OverrideBloomIntensity").WithCategory("PostProcess"),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::BloomIntensity>(
                    "PostProcess.BloomIntensity", PropertyType::Float).WithYamlKey("BloomIntensity").WithCategory("PostProcess").WithRange(0.0f, 10.0f, 0.05f),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::OverrideBloomThreshold>(
                    "PostProcess.OverrideBloomThreshold", PropertyType::Bool).WithYamlKey("OverrideBloomThreshold").WithCategory("PostProcess"),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::BloomThreshold>(
                    "PostProcess.BloomThreshold", PropertyType::Float).WithYamlKey("BloomThreshold").WithCategory("PostProcess").WithRange(0.0f, 32.0f, 0.05f),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::OverrideBloomTint>(
                    "PostProcess.OverrideBloomTint", PropertyType::Bool).WithYamlKey("OverrideBloomTint").WithCategory("PostProcess"),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::BloomTint>(
                    "PostProcess.BloomTint", PropertyType::Color3).WithYamlKey("BloomTint").WithCategory("PostProcess"),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::OverrideGamma>(
                    "PostProcess.OverrideGamma", PropertyType::Bool).WithYamlKey("OverrideGamma").WithCategory("PostProcess"),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::Gamma>(
                    "PostProcess.Gamma", PropertyType::Float).WithYamlKey("Gamma").WithCategory("PostProcess").WithRange(0.5f, 4.0f, 0.05f),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::OverrideWhitePoint>(
                    "PostProcess.OverrideWhitePoint", PropertyType::Bool).WithYamlKey("OverrideWhitePoint").WithCategory("PostProcess"),
                MakeSubProperty<CameraComponent, &CameraComponent::PostProcess, &CameraPostProcessOverrides::WhitePoint>(
                    "PostProcess.WhitePoint", PropertyType::Float).WithYamlKey("WhitePoint").WithCategory("PostProcess").WithRange(0.1f, 64.0f, 0.1f)
            };
            desc.PostDeserializeClampFn = [](void* component) {
                auto& c = *static_cast<CameraComponent*>(component);
                c.TargetTextureWidth = std::max<uint32_t>(16u, c.TargetTextureWidth);
                c.TargetTextureHeight = std::max<uint32_t>(16u, c.TargetTextureHeight);
                c.BlendTime = std::max(0.0f, c.BlendTime);
            };
            RegisterReflectedCodec<CameraComponent>(codecs, std::move(desc));
        }

        // 13. SpringArmComponent (Tier 2 Hooked Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "SpringArmComponent";
            desc.DisplayName = "Spring Arm";
            desc.Category = "Camera";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<SpringArmComponent, &SpringArmComponent::TargetLength>("TargetLength", PropertyType::Float)
                    .WithRange(0.0f, 100.0f, 0.1f),
                MakeProperty<SpringArmComponent, &SpringArmComponent::MinLength>("MinLength", PropertyType::Float)
                    .WithRange(0.0f, 100.0f, 0.1f),
                MakeProperty<SpringArmComponent, &SpringArmComponent::ProbeRadius>("ProbeRadius", PropertyType::Float)
                    .WithRange(0.01f, 50.0f, 0.01f),
                MakeProperty<SpringArmComponent, &SpringArmComponent::TargetOffset>("TargetOffset", PropertyType::Vec3),
                MakeProperty<SpringArmComponent, &SpringArmComponent::SocketOffset>("SocketOffset", PropertyType::Vec3),
                MakeProperty<SpringArmComponent, &SpringArmComponent::PositionLagSpeed>("PositionLagSpeed", PropertyType::Float)
                    .WithRange(0.0f, 100.0f, 0.5f),
                MakeProperty<SpringArmComponent, &SpringArmComponent::RotationLagSpeed>("RotationLagSpeed", PropertyType::Float)
                    .WithRange(0.0f, 100.0f, 0.5f),
                MakeProperty<SpringArmComponent, &SpringArmComponent::CollisionLayerMask>("CollisionLayerMask", PropertyType::Bitmask),
                MakeProperty<SpringArmComponent, &SpringArmComponent::DoCollisionTest>("DoCollisionTest", PropertyType::Bool),
                MakeProperty<SpringArmComponent, &SpringArmComponent::UsePawnControlRotation>("UsePawnControlRotation", PropertyType::Bool),
                MakeProperty<SpringArmComponent, &SpringArmComponent::InheritPitch>("InheritPitch", PropertyType::Bool),
                MakeProperty<SpringArmComponent, &SpringArmComponent::InheritYaw>("InheritYaw", PropertyType::Bool),
                MakeProperty<SpringArmComponent, &SpringArmComponent::InheritRoll>("InheritRoll", PropertyType::Bool),
                MakeProperty<SpringArmComponent, &SpringArmComponent::ExtendRate>("ExtendRate", PropertyType::Float)
                    .WithRange(0.0f, 50.0f, 0.1f)
            };
            desc.PostDeserializeClampFn = [](void* component) {
                auto& arm = *static_cast<SpringArmComponent*>(component);
                arm.TargetLength = std::max(0.0f, arm.TargetLength);
                arm.EffectiveLength = arm.TargetLength;
                arm.MinLength = std::max(0.0f, arm.MinLength);
                arm.ProbeRadius = std::clamp(arm.ProbeRadius, 0.01f, 50.0f);
                arm.PositionLagSpeed = std::max(0.0f, arm.PositionLagSpeed);
                arm.RotationLagSpeed = std::max(0.0f, arm.RotationLagSpeed);
                arm.ExtendRate = std::max(0.0f, arm.ExtendRate);
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComponent) {
                auto& copy = *static_cast<SpringArmComponent*>(dstComponent);
                copy.EffectiveLength = copy.TargetLength;
                copy.SmoothedWorldOrigin = glm::vec3(0.0f);
                copy.SmoothedWorldRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                copy.HasSmoothedState = false;
            };
            RegisterReflectedCodec<SpringArmComponent>(codecs, std::move(desc));
        }

        // 14. CameraFollowComponent (Tier 2 Hooked Reflected with EntityRef FollowTarget & LookAtTarget)
        {
            TypeDescriptor desc;
            desc.TypeName = "CameraFollowComponent";
            desc.DisplayName = "Camera Follow";
            desc.Category = "Camera";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<CameraFollowComponent, &CameraFollowComponent::FollowTarget>("FollowTarget", PropertyType::EntityUUID,
                    kDefaultPropertyFlags | PropertyFlags::EntityRef),
                MakeProperty<CameraFollowComponent, &CameraFollowComponent::LookAtTarget>("LookAtTarget", PropertyType::EntityUUID,
                    kDefaultPropertyFlags | PropertyFlags::EntityRef),
                MakeProperty<CameraFollowComponent, &CameraFollowComponent::Offset>("Offset", PropertyType::Vec3),
                MakeProperty<CameraFollowComponent, &CameraFollowComponent::LookAtOffset>("LookAtOffset", PropertyType::Vec3),
                MakeProperty<CameraFollowComponent, &CameraFollowComponent::DeadzoneExtents>("DeadzoneExtents", PropertyType::Vec3),
                MakeProperty<CameraFollowComponent, &CameraFollowComponent::FollowDamping>("FollowDamping", PropertyType::Float)
                    .WithRange(0.0f, 100.0f, 0.25f),
                MakeProperty<CameraFollowComponent, &CameraFollowComponent::LookAtDamping>("LookAtDamping", PropertyType::Float)
                    .WithRange(0.0f, 100.0f, 0.25f),
                MakeProperty<CameraFollowComponent, &CameraFollowComponent::OffsetInTargetSpace>("OffsetInTargetSpace", PropertyType::Bool)
            };
            desc.PostDeserializeClampFn = [](void* component) {
                auto& f = *static_cast<CameraFollowComponent*>(component);
                f.FollowDamping = std::max(0.0f, f.FollowDamping);
                f.LookAtDamping = std::max(0.0f, f.LookAtDamping);
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComponent) {
                auto& copy = *static_cast<CameraFollowComponent*>(dstComponent);
                copy.CurrentFocusPoint = glm::vec3(0.0f);
                copy.HasFocusState = false;
            };
            RegisterReflectedCodec<CameraFollowComponent>(codecs, std::move(desc));
        }

        // 15. CameraShakeComponent (Tier 2 Hooked Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "CameraShakeComponent";
            desc.DisplayName = "Camera Shake";
            desc.Category = "Camera";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<CameraShakeComponent, &CameraShakeComponent::Trauma>("Trauma", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
                MakeProperty<CameraShakeComponent, &CameraShakeComponent::DecayRate>("DecayRate", PropertyType::Float)
                    .WithRange(0.0f, 20.0f, 0.05f),
                MakeProperty<CameraShakeComponent, &CameraShakeComponent::Frequency>("Frequency", PropertyType::Float)
                    .WithRange(0.1f, 100.0f, 0.5f),
                MakeProperty<CameraShakeComponent, &CameraShakeComponent::MaxTranslation>("MaxTranslation", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.05f),
                MakeProperty<CameraShakeComponent, &CameraShakeComponent::MaxRotationDeg>("MaxRotationDeg", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(0.0f, 45.0f, 0.25f),
                MakeProperty<CameraShakeComponent, &CameraShakeComponent::MaxFovDelta>("MaxFovDelta", PropertyType::Float)
            };
            desc.PostDeserializeClampFn = [](void* component) {
                auto& s = *static_cast<CameraShakeComponent*>(component);
                s.Trauma = std::clamp(s.Trauma, 0.0f, 1.0f);
                s.DecayRate = std::max(0.0f, s.DecayRate);
                s.Frequency = std::max(0.1f, s.Frequency);
                s.MaxTranslation = std::max(0.0f, s.MaxTranslation);
                s.MaxRotationDeg = std::max(0.0f, s.MaxRotationDeg);
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComponent) {
                auto& copy = *static_cast<CameraShakeComponent*>(dstComponent);
                copy.Phase = 0.0f;
                copy.CurrentOffset = glm::vec3(0.0f);
                copy.CurrentRotationDeg = glm::vec3(0.0f);
                copy.CurrentFovDelta = 0.0f;
            };
            RegisterReflectedCodec<CameraShakeComponent>(codecs, std::move(desc));
        }

        // 16. RigidBody3D (Tier 2 HookedReflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "RigidBody3D";
            desc.DisplayName = "Rigid Body 3D";
            desc.Category = "Physics";
            desc.LegacyAliases = { "RigidBodyComponent" };
            desc.Tier = ReflectionTier::HookedReflected;
            BindComponentOps<RigidBody3D>(desc);
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dst) {
                static_cast<RigidBody3D*>(dst)->RuntimeBodyID = {};
            };
            desc.Properties = {
                PropertyMeta{ "MotionType", "Motion Type", "MotionType", {}, PropertyType::Enum, kDefaultPropertyFlags,
                              sizeof(BodyMotionType), false }
                    .WithEnumNames({ "Static", "Kinematic", "Dynamic" })
                    .WithCustomTree(
                        [](const void* comp) -> PropertyValue {
                            const auto& rb = *static_cast<const RigidBody3D*>(comp);
                            if (rb.MotionType == BodyMotionType::Kinematic) return PropertyValue::FromString("Kinematic");
                            if (rb.MotionType == BodyMotionType::Static) return PropertyValue::FromString("Static");
                            return PropertyValue::FromString("Dynamic");
                        },
                        [](void* comp, const PropertyValue& val) -> bool {
                            auto& rb = *static_cast<RigidBody3D*>(comp);
                            const auto& m = val.AsString();
                            if (m == "Static") { rb.MotionType = BodyMotionType::Static; rb.IsDynamic = false; }
                            else if (m == "Kinematic") { rb.MotionType = BodyMotionType::Kinematic; rb.IsDynamic = false; }
                            else { rb.MotionType = BodyMotionType::Dynamic; rb.IsDynamic = true; }
                            return true;
                        }),
                MakeProperty<RigidBody3D, &RigidBody3D::IsDynamic>("IsDynamic", PropertyType::Bool)
                    .WithDisplayName("Is Dynamic")
                    .WithCustomTree(
                        [](const void* comp) -> PropertyValue {
                            const auto& rb = *static_cast<const RigidBody3D*>(comp);
                            return PropertyValue::FromBool(rb.MotionType == BodyMotionType::Dynamic);
                        },
                        [](void* comp, const PropertyValue& val) -> bool {
                            auto& rb = *static_cast<RigidBody3D*>(comp);
                            rb.IsDynamic = val.AsBool(rb.IsDynamic);
                            if (rb.MotionType != BodyMotionType::Kinematic) {
                                rb.MotionType = rb.IsDynamic ? BodyMotionType::Dynamic : BodyMotionType::Static;
                            }
                            return true;
                        }),
                MakeProperty<RigidBody3D, &RigidBody3D::CollisionDetection>("CollisionDetection", PropertyType::Enum)
                    .WithDisplayName("Collision Detection")
                    .WithEnumNames({ "Discrete", "LinearCast" })
                    .WithEnumCodec(
                        [](uint64_t raw) -> std::string {
                            return static_cast<CollisionDetectionMode>(raw) == CollisionDetectionMode::LinearCast
                                ? "LinearCast" : "Discrete";
                        },
                        [](std::string_view text, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>(text == "LinearCast"
                                ? CollisionDetectionMode::LinearCast : CollisionDetectionMode::Discrete);
                            return true;
                        }),
                MakeProperty<RigidBody3D, &RigidBody3D::AllowedDOFs>("AllowedDOFs", PropertyType::Bitmask)
                    .WithDisplayName("Allowed DOFs")
                    .WithCustomTree(
                        [](const void* comp) -> PropertyValue {
                            return PropertyValue::FromUInt64(static_cast<u64>(static_cast<const RigidBody3D*>(comp)->AllowedDOFs));
                        },
                        [](void* comp, const PropertyValue& val) -> bool {
                            auto& rb = *static_cast<RigidBody3D*>(comp);
                            rb.AllowedDOFs = static_cast<uint8_t>(val.AsUInt64(rb.AllowedDOFs) & 0x3Full);
                            return true;
                        }),
                MakeProperty<RigidBody3D, &RigidBody3D::Mass>("Mass", PropertyType::Float)
                    .WithRange(0.001f, 100000.0f, 0.1f),
                MakeProperty<RigidBody3D, &RigidBody3D::AutoMassFromDensity>("AutoMassFromDensity", PropertyType::Bool)
                    .WithDisplayName("Auto Mass From Density"),
                MakeProperty<RigidBody3D, &RigidBody3D::CenterOfMassOffset>("CenterOfMassOffset", PropertyType::Vec3)
                    .WithDisplayName("Center Of Mass Offset"),
                MakeProperty<RigidBody3D, &RigidBody3D::LinearDamping>("LinearDamping", PropertyType::Float)
                    .WithDisplayName("Linear Damping").WithRange(0.0f, 100.0f, 0.01f),
                MakeProperty<RigidBody3D, &RigidBody3D::AngularDamping>("AngularDamping", PropertyType::Float)
                    .WithDisplayName("Angular Damping").WithRange(0.0f, 100.0f, 0.01f),
                MakeProperty<RigidBody3D, &RigidBody3D::GravityFactor>("GravityFactor", PropertyType::Float)
                    .WithDisplayName("Gravity Factor").WithRange(-10.0f, 10.0f, 0.05f),
                MakeProperty<RigidBody3D, &RigidBody3D::MaxLinearVelocity>("MaxLinearVelocity", PropertyType::Float)
                    .WithDisplayName("Max Linear Velocity").WithRange(0.0f, 10000.0f, 1.0f),
                MakeProperty<RigidBody3D, &RigidBody3D::MaxAngularVelocity>("MaxAngularVelocity", PropertyType::Float)
                    .WithDisplayName("Max Angular Velocity").WithRange(0.0f, 1000.0f, 0.5f),
                MakeProperty<RigidBody3D, &RigidBody3D::AllowSleeping>("AllowSleeping", PropertyType::Bool)
                    .WithDisplayName("Allow Sleeping"),
                MakeProperty<RigidBody3D, &RigidBody3D::IsDebris>("IsDebris", PropertyType::Bool)
                    .WithDisplayName("Is Debris"),
                MakeProperty<RigidBody3D, &RigidBody3D::WindDragCoefficient>("WindDragCoefficient", PropertyType::Float)
                    .WithDisplayName("Wind Drag Coefficient").WithRange(0.0f, 100.0f, 0.05f),
            };

            ReflectedCodecOverrides overrides;
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("RigidBody3D");
                const auto& rb = ctx.Registry.get<RigidBody3D>(ctx.Entity);
                if (!d || !ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &rb, out)) {
                    return false;
                }
                if (ctx.IncludeRuntimeQueries) {
                    if (const auto* uctx = GetWriteUserCtx(ctx); uctx && uctx->Physics &&
                        !rb.RuntimeBodyID.IsInvalid() && uctx->Physics->IsBodyValid(rb.RuntimeBodyID)) {
                        const bool isDynamic = uctx->Physics->IsBodyDynamic(rb.RuntimeBodyID);
                        std::string motionStr = isDynamic ? "Dynamic" : "Static";
                        if (rb.MotionType == BodyMotionType::Kinematic) motionStr = "Kinematic";
                        out.Properties["MotionType"] = PropertyValue::FromString(motionStr);
                        out.Properties["IsDynamic"] = PropertyValue::FromBool(isDynamic);
                    }
                }
                return true;
            };
            RegisterReflectedCodec<RigidBody3D>(codecs, std::move(desc), std::move(overrides));
        }

        // 17. CollisionShape3D (Tier 2 HookedReflected)
        {
            auto combineToStr = [](uint64_t raw) -> std::string {
                return PhysicsMaterial::CombineModeToString(static_cast<PhysicsCombineMode>(raw));
            };
            auto strToCombine = [](std::string_view text, uint64_t& out) -> bool {
                PhysicsCombineMode m = PhysicsCombineMode::Average;
                if (!PhysicsMaterial::CombineModeFromString(std::string(text), m)) return false;
                out = static_cast<uint64_t>(m);
                return true;
            };

            TypeDescriptor desc;
            desc.TypeName = "CollisionShape3D";
            desc.DisplayName = "Collision Shape 3D";
            desc.Category = "Physics";
            desc.LegacyAliases = { "CollisionShape" };
            desc.Tier = ReflectionTier::HookedReflected;
            BindComponentOps<CollisionShape3D>(desc);
            desc.Properties = {
                MakeProperty<CollisionShape3D, &CollisionShape3D::ShapeType>("ShapeType", PropertyType::Enum)
                    .WithDisplayName("Shape Type")
                    .WithEnumNames({ "Box", "Sphere", "Capsule", "Cylinder", "Cone", "Plane", "ConvexHull", "Mesh" })
                    .WithEnumCodec(
                        [](uint64_t raw) -> std::string {
                            return CollisionShapeTypeToString(static_cast<CollisionShapeType>(raw));
                        },
                        [](std::string_view text, uint64_t& out) -> bool {
                            out = static_cast<uint64_t>(ParseCollisionShapeType(std::string(text)));
                            return true;
                        }),
                MakeProperty<CollisionShape3D, &CollisionShape3D::HalfExtent>("HalfExtent", PropertyType::Vec3)
                    .WithDisplayName("Half Extent"),
                MakeProperty<CollisionShape3D, &CollisionShape3D::Radius>("Radius", PropertyType::Float)
                    .WithRange(0.001f, 1000.0f, 0.05f),
                MakeProperty<CollisionShape3D, &CollisionShape3D::HalfHeight>("HalfHeight", PropertyType::Float)
                    .WithDisplayName("Half Height").WithRange(0.001f, 1000.0f, 0.05f),
                MakeProperty<CollisionShape3D, &CollisionShape3D::CapsuleAxis>("CapsuleAxis", PropertyType::UInt32)
                    .WithDisplayName("Capsule Axis").WithRange(0.0f, 2.0f, 1.0f)
                    .WithCustomTree(
                        [](const void* comp) -> PropertyValue {
                            return PropertyValue::FromUInt64(static_cast<u64>(static_cast<const CollisionShape3D*>(comp)->CapsuleAxis));
                        },
                        [](void* comp, const PropertyValue& val) -> bool {
                            auto& cs = *static_cast<CollisionShape3D*>(comp);
                            cs.CapsuleAxis = static_cast<u8>(std::min<u64>(val.AsUInt64(cs.CapsuleAxis), 2ull));
                            return true;
                        }),
                MakeProperty<CollisionShape3D, &CollisionShape3D::Offset>("Offset", PropertyType::Vec3),
                MakeProperty<CollisionShape3D, &CollisionShape3D::Rotation>("Rotation", PropertyType::Quat),
                MakeProperty<CollisionShape3D, &CollisionShape3D::Friction>("Friction", PropertyType::Float)
                    .WithRange(0.0f, 5.0f, 0.05f),
                MakeProperty<CollisionShape3D, &CollisionShape3D::Restitution>("Restitution", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.05f),
                MakeProperty<CollisionShape3D, &CollisionShape3D::Density>("Density", PropertyType::Float)
                    .WithRange(0.01f, 100000.0f, 10.0f),
                MakeProperty<CollisionShape3D, &CollisionShape3D::FrictionCombine>("FrictionCombine", PropertyType::Enum)
                    .WithDisplayName("Friction Combine")
                    .WithEnumNames({ "Average", "Min", "Multiply", "Max" })
                    .WithEnumCodec(combineToStr, strToCombine),
                MakeProperty<CollisionShape3D, &CollisionShape3D::RestitutionCombine>("RestitutionCombine", PropertyType::Enum)
                    .WithDisplayName("Restitution Combine")
                    .WithEnumNames({ "Average", "Min", "Multiply", "Max" })
                    .WithEnumCodec(combineToStr, strToCombine),
                MakeProperty<CollisionShape3D, &CollisionShape3D::SurfaceTag>("SurfaceTag", PropertyType::String)
                    .WithDisplayName("Surface Tag")
                    .WithCustomTree(
                        [](const void* comp) -> PropertyValue {
                            const auto& cs = *static_cast<const CollisionShape3D*>(comp);
                            return PropertyValue::FromString(cs.SurfaceTag.empty() ? "Default" : cs.SurfaceTag);
                        },
                        [](void* comp, const PropertyValue& val) -> bool {
                            if (val.Kind == PropertyValueKind::String) {
                                static_cast<CollisionShape3D*>(comp)->SurfaceTag = val.AsString();
                            }
                            return true;
                        }),
                MakeProperty<CollisionShape3D, &CollisionShape3D::PhysicsMaterialPath>("PhysicsMaterialPath", PropertyType::String)
                    .WithDisplayName("Physics Material Path").WithAssetKind("PhysicsMaterial"),
                MakeProperty<CollisionShape3D, &CollisionShape3D::PhysicsMaterialAsset>("PhysicsMaterialAsset", PropertyType::AssetUUID,
                                                                                       kDefaultPropertyFlags | PropertyFlags::AssetRef)
                    .WithDisplayName("Physics Material Asset").WithAssetKind("PhysicsMaterial"),
                MakeProperty<CollisionShape3D, &CollisionShape3D::CookedShapePath>("CookedShapePath", PropertyType::String)
                    .WithDisplayName("Cooked Shape Path"),
                MakeProperty<CollisionShape3D, &CollisionShape3D::IsTrigger>("IsTrigger", PropertyType::Bool)
                    .WithDisplayName("Is Trigger"),
                MakeProperty<CollisionShape3D, &CollisionShape3D::AutoFitToMesh>("AutoFitToMesh", PropertyType::Bool)
                    .WithDisplayName("Auto Fit To Mesh"),
            };

            ReflectedCodecOverrides overrides;
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("CollisionShape3D");
                const auto& cs = ctx.Registry.get<CollisionShape3D>(ctx.Entity);
                if (!d || !ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &cs, out)) {
                    return false;
                }
                if (ctx.IncludeRuntimeQueries && ctx.Registry.all_of<RigidBody3D>(ctx.Entity)) {
                    const auto& rb = ctx.Registry.get<RigidBody3D>(ctx.Entity);
                    if (const auto* uctx = GetWriteUserCtx(ctx); uctx && uctx->Physics &&
                        !rb.RuntimeBodyID.IsInvalid() && uctx->Physics->IsBodyValid(rb.RuntimeBodyID)) {
                        out.Properties["Friction"] = PropertyValue::FromFloat(uctx->Physics->GetBodyFriction(rb.RuntimeBodyID));
                        out.Properties["Restitution"] = PropertyValue::FromFloat(uctx->Physics->GetBodyRestitution(rb.RuntimeBodyID));
                    }
                }
                return true;
            };
            overrides.CustomWriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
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
            RegisterReflectedCodec<CollisionShape3D>(codecs, std::move(desc), std::move(overrides));
        }

        // 18. ScriptStackComponent (Tier 3 CustomCodec + dynamic EntityRef path descriptor)
        {
            TypeDescriptor desc;
            desc.TypeName = "ScriptStackComponent";
            desc.DisplayName = "Script Stack";
            desc.Category = "Gameplay";
            desc.Tier = ReflectionTier::CustomCodec;
            desc.CanReset = false;
            desc.CustomInspectorId = "ScriptStackComponent";
            desc.DynamicEntityRefPathFn = [](std::string_view propertyPath) -> bool {
                return propertyPath.starts_with("Slots[") &&
                       propertyPath.find("].EntityFields.") != std::string_view::npos;
            };
            BindComponentOps<ScriptStackComponent>(desc);
            ReflectionRegistry::Get().RegisterType(std::move(desc));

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

        // 19. AudioListenerComponent (Tier 1 Pure Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "AudioListenerComponent";
            desc.DisplayName = "Audio Listener";
            desc.Category = "Audio";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<AudioListenerComponent, &AudioListenerComponent::Active>("Active", PropertyType::Bool)
            };
            RegisterReflectedCodec<AudioListenerComponent>(codecs, std::move(desc));
        }

        // 20. AudioSourceComponent (Tier 2 Hooked Reflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "AudioSourceComponent";
            desc.DisplayName = "Audio Source";
            desc.Category = "Audio";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::AssetPath>("AssetPath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Audio"),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::Volume>("Volume", PropertyType::Float)
                    .WithRange(0.0f, 4.0f, 0.01f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::Pitch>("Pitch", PropertyType::Float)
                    .WithRange(0.1f, 4.0f, 0.01f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::Loop>("Loop", PropertyType::Bool),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::PlayOnAwake>("PlayOnAwake", PropertyType::Bool),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::Spatialized>("Spatialized", PropertyType::Bool),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::Attenuation>("AttenuationModel", PropertyType::Int32)
                    .WithRange(0.0f, 3.0f, 1.0f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::MinDistance>("MinDistance", PropertyType::Float)
                    .WithRange(0.01f, 500.0f, 0.1f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::MaxDistance>("MaxDistance", PropertyType::Float)
                    .WithRange(0.1f, 5000.0f, 0.5f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::RollOff>("RollOff", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.05f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::InnerAngle>("InnerAngle", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(0.0f, 360.0f, 1.0f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::OuterAngle>("OuterAngle", PropertyType::Float,
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(0.0f, 360.0f, 1.0f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::OuterGain>("OuterGain", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::DopplerFactor>("DopplerFactor", PropertyType::Float)
                    .WithRange(0.0f, 5.0f, 0.05f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::OcclusionEnabled>("OcclusionEnabled", PropertyType::Bool),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::OcclusionGain>("OcclusionGain", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::OcclusionSmoothing>("OcclusionSmoothing", PropertyType::Float)
                    .WithRange(0.1f, 60.0f, 0.25f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::OcclusionLayerMask>("OcclusionLayerMask", PropertyType::Bitmask),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::WindVolumeScale>("WindVolumeScale", PropertyType::Float)
                    .WithDisplayName("Wind Volume Scale").WithRange(0.0f, 10.0f, 0.01f),
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::WindPitchScale>("WindPitchScale", PropertyType::Float)
                    .WithDisplayName("Wind Pitch Scale").WithRange(-1.0f, 1.0f, 0.01f)
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComponent) {
                auto& dst = *static_cast<AudioSourceComponent*>(dstComponent);
                dst.IsOccluded = false;
                dst.CurrentOcclusionFactor = 1.0f;
                dst.CurrentWindVolumeFactor = 1.0f;
                dst.CurrentWindPitchFactor = 1.0f;
                dst.Source.reset();
            };
            RegisterReflectedCodec<AudioSourceComponent>(codecs, std::move(desc));
        }

        // 21. SkeletalMeshComponent (Tier 2 Hooked Reflected + MaterialOverrides map)
        {
            TypeDescriptor desc;
            desc.TypeName = "SkeletalMeshComponent";
            desc.DisplayName = "Skeletal Mesh";
            desc.Category = "Animation";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.CustomInspectorId = "SkeletalMeshComponent";
            desc.Properties = {
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::AssetPath>("AssetPath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("SkeletalMesh"),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::SkeletonPath>("SkeletonPath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Skeleton"),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::PatternMode>("PatternMode", PropertyType::Int32)
                    .WithRange(0.0f, 3.0f, 1.0f),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::TileScale>("TileScale", PropertyType::Float)
                    .WithRange(0.01f, 256.0f, 0.1f),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::Color1>("Color1", PropertyType::Color4),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::Color2>("Color2", PropertyType::Color4),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::CastShadows>("CastShadows", PropertyType::Bool),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::RTParticipation>("RTParticipation", PropertyType::Enum)
                    .WithEnumNames({ "Default", "ForceInclude", "ExcludeFromRT" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string {
                            switch (static_cast<RTParticipationMode>(v)) {
                                case RTParticipationMode::ForceInclude: return "ForceInclude";
                                case RTParticipationMode::ExcludeFromRT: return "ExcludeFromRT";
                                default: return "Default";
                            }
                        },
                        [](std::string_view s, uint64_t& out) -> bool {
                            if (s == "ForceInclude" || s == "1") out = static_cast<uint64_t>(RTParticipationMode::ForceInclude);
                            else if (s == "ExcludeFromRT" || s == "2") out = static_cast<uint64_t>(RTParticipationMode::ExcludeFromRT);
                            else out = static_cast<uint64_t>(RTParticipationMode::Default);
                            return true;
                        }),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::CastRTShadows>("CastRTShadows", PropertyType::Bool),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::VisibleInRTReflections>("VisibleInRTReflections", PropertyType::Bool),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::Visible>("Visible", PropertyType::Bool),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::ReceiveDecals>("ReceiveDecals", PropertyType::Bool),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::DecalReceiverMask>("DecalReceiverMask", PropertyType::Bitmask),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::LightChannelMask>("LightChannelMask", PropertyType::Bitmask),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::EnableNaniteDeformation>("EnableNaniteDeformation", PropertyType::Bool),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::EnableCurveDrivenMorphs>("EnableCurveDrivenMorphs", PropertyType::Bool),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::Skinning>("SkinningMode", PropertyType::Enum)
                    .WithEnumNames({ "LBS", "DualQuaternion", "HybridLBSDQS" })
                    .WithEnumCodec(
                        [](uint64_t v) -> std::string {
                            switch (static_cast<SkinningMode>(v)) {
                                case SkinningMode::DualQuaternion: return "DualQuaternion";
                                case SkinningMode::HybridLBSDQS: return "HybridLBSDQS";
                                default: return "LBS";
                            }
                        },
                        [](std::string_view s, uint64_t& out) -> bool {
                            if (s == "DualQuaternion" || s == "1") out = static_cast<uint64_t>(SkinningMode::DualQuaternion);
                            else if (s == "HybridLBSDQS" || s == "2") out = static_cast<uint64_t>(SkinningMode::HybridLBSDQS);
                            else out = static_cast<uint64_t>(SkinningMode::LBS);
                            return true;
                        }),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::OverrideMeshSkinningMode>("OverrideMeshSkinningMode", PropertyType::Bool),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::HybridDQSBlendFactor>("HybridDQSBlendFactor", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f)
            };
            ReflectedCodecOverrides overrides;
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("SkeletalMeshComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<SkeletalMeshComponent>(ctx.Entity)) {
                    return false;
                }
                const auto& smc = ctx.Registry.get<SkeletalMeshComponent>(ctx.Entity);
                if (!ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &smc, out)) {
                    return false;
                }
                for (const auto& [slotId, matRef] : smc.MaterialOverrides) {
                    out.Properties["MaterialOverrides." + slotId] = PropertyValue::FromString(matRef);
                }
                for (const auto& [targetName, weight] : smc.MorphWeightOverrides) {
                    if (!targetName.empty() && std::isfinite(weight)) {
                        out.Properties["MorphWeightOverrides." + targetName] = PropertyValue::FromFloat(weight);
                    }
                }
                return true;
            };
            overrides.CustomReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("SkeletalMeshComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity)) {
                    return false;
                }
                auto& smc = EnsureComp<SkeletalMeshComponent>(ctx.Registry, ctx.Entity);
                if (!ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*d, ctx, &smc, tree)) {
                    return false;
                }
                smc.MaterialOverrides.clear();
                smc.MorphWeightOverrides.clear();
                for (const auto& [path, val] : tree.Properties) {
                    if (path.starts_with("MaterialOverrides.")) {
                        const std::string slotId = path.substr(18);
                        if (!slotId.empty() && !val.AsString().empty()) {
                            smc.MaterialOverrides[slotId] = val.AsString();
                        }
                    } else if (path.starts_with("MorphWeightOverrides.")) {
                        const std::string targetName = path.substr(21);
                        const float weight = val.AsFloat(0.0f);
                        if (!targetName.empty() && std::isfinite(weight)) {
                            smc.MorphWeightOverrides[targetName] = weight;
                        }
                    }
                }
                return true;
            };
            overrides.CustomWriteYamlFn = [](const ComponentWriteContext& ctx, const ComponentPropertyTree& tree, std::ostream& out) -> bool {
                SkeletalMeshComponent temp;
                const SkeletalMeshComponent* src = nullptr;
                if (ctx.Registry.valid(ctx.Entity) && ctx.Registry.all_of<SkeletalMeshComponent>(ctx.Entity)) {
                    src = &ctx.Registry.get<SkeletalMeshComponent>(ctx.Entity);
                } else {
                    const TypeDescriptor* d = ReflectionRegistry::Get().FindType("SkeletalMeshComponent");
                    if (!d) return false;
                    entt::registry tempReg;
                    const auto tempEnt = tempReg.create();
                    ComponentReadContext rctx{ tempReg, tempEnt, nullptr, false, nullptr };
                    ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*d, rctx, &temp, tree);
                    for (const auto& [path, val] : tree.Properties) {
                        if (path.starts_with("MaterialOverrides.")) {
                            const std::string slotId = path.substr(18);
                            if (!slotId.empty() && !val.AsString().empty()) temp.MaterialOverrides[slotId] = val.AsString();
                        } else if (path.starts_with("MorphWeightOverrides.")) {
                            const std::string targetName = path.substr(21);
                            const float weight = val.AsFloat(0.0f);
                            if (!targetName.empty() && std::isfinite(weight)) temp.MorphWeightOverrides[targetName] = weight;
                        }
                    }
                    src = &temp;
                }
                out << "    SkeletalMeshComponent:\n";
                WriteAnimationComponentBindingLines(out, src, nullptr);
                out << "      AssetPath: " << src->AssetPath << "\n";
                if (!src->SkeletonPath.empty()) out << "      SkeletonPath: " << src->SkeletonPath << "\n";
                out << "      PatternMode: " << src->PatternMode << "\n";
                out << "      TileScale: " << src->TileScale << "\n";
                CodecYaml::WriteVec4(out, "Color1", src->Color1);
                CodecYaml::WriteVec4(out, "Color2", src->Color2);
                out << "      CastShadows: " << (src->CastShadows ? "true" : "false") << "\n";
                out << "      RTParticipation: "
                    << (src->RTParticipation == RTParticipationMode::ForceInclude ? "ForceInclude"
                        : (src->RTParticipation == RTParticipationMode::ExcludeFromRT ? "ExcludeFromRT" : "Default"))
                    << "\n";
                out << "      CastRTShadows: " << (src->CastRTShadows ? "true" : "false") << "\n";
                out << "      VisibleInRTReflections: " << (src->VisibleInRTReflections ? "true" : "false") << "\n";
                out << "      Visible: " << (src->Visible ? "true" : "false") << "\n";
                out << "      ReceiveDecals: " << (src->ReceiveDecals ? "true" : "false") << "\n";
                out << "      DecalReceiverMask: " << src->DecalReceiverMask << "\n";
                out << "      LightChannelMask: " << src->LightChannelMask << "\n";
                out << "      EnableNaniteDeformation: " << (src->EnableNaniteDeformation ? "true" : "false") << "\n";
                out << "      EnableCurveDrivenMorphs: " << (src->EnableCurveDrivenMorphs ? "true" : "false") << "\n";
                out << "      SkinningMode: "
                    << (src->Skinning == SkinningMode::DualQuaternion ? "DualQuaternion"
                        : (src->Skinning == SkinningMode::HybridLBSDQS ? "HybridLBSDQS" : "LBS"))
                    << "\n";
                out << "      OverrideMeshSkinningMode: " << (src->OverrideMeshSkinningMode ? "true" : "false") << "\n";
                out << "      HybridDQSBlendFactor: " << src->HybridDQSBlendFactor << "\n";
                if (!src->MorphWeightOverrides.empty()) {
                    std::vector<std::string> sortedMorphNames;
                    sortedMorphNames.reserve(src->MorphWeightOverrides.size());
                    for (const auto& [name, weight] : src->MorphWeightOverrides) {
                        if (!name.empty() && std::isfinite(weight)) {
                            sortedMorphNames.push_back(name);
                        }
                    }
                    std::sort(sortedMorphNames.begin(), sortedMorphNames.end());
                    for (const auto& name : sortedMorphNames) {
                        out << "      MorphWeightOverride: " << name << " " << src->MorphWeightOverrides.at(name) << "\n";
                    }
                }
                return true;
            };
            overrides.CustomReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("SkeletalMeshComponent");
                if (!d || !ReflectedCodecDetail::ReadYamlLinesToDescriptor(*d, lines, out)) {
                    return false;
                }
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.rfind("MaterialOverride:", 0) == 0) {
                        const std::string rest = CodecYaml::Trim(trimmed.substr(17));
                        const auto sp = rest.find(' ');
                        if (sp != std::string::npos) {
                            const std::string slotId = CodecYaml::Trim(rest.substr(0, sp));
                            const std::string matRef = CodecYaml::Trim(rest.substr(sp + 1));
                            if (!slotId.empty() && !matRef.empty()) {
                                out.Properties["MaterialOverrides." + slotId] = PropertyValue::FromString(matRef);
                            }
                        }
                    } else if (trimmed.rfind("MorphWeightOverride:", 0) == 0) {
                        const std::string rest = CodecYaml::Trim(trimmed.substr(20));
                        const auto sp = rest.find_last_of(" \t");
                        if (sp != std::string::npos) {
                            const std::string targetName = CodecYaml::Trim(rest.substr(0, sp));
                            const std::string weightStr = CodecYaml::Trim(rest.substr(sp + 1));
                            char* endPtr = nullptr;
                            const float weight = std::strtof(weightStr.c_str(), &endPtr);
                            if (!targetName.empty() && endPtr && endPtr != weightStr.c_str() && std::isfinite(weight)) {
                                out.Properties["MorphWeightOverrides." + targetName] = PropertyValue::FromFloat(weight);
                            }
                        }
                    }
                }
                return true;
            };
            RegisterReflectedCodec<SkeletalMeshComponent>(codecs, std::move(desc), std::move(overrides));
        }

        // 22. AnimatorComponent (Tier 3 CustomCodec + metadata descriptor)
        {
            TypeDescriptor desc;
            desc.TypeName = "AnimatorComponent";
            desc.DisplayName = "Animator";
            desc.Category = "Animation";
            desc.Tier = ReflectionTier::CustomCodec;
            desc.CustomInspectorId = "AnimatorComponent";
            BindComponentOps<AnimatorComponent>(desc);
            ReflectionRegistry::Get().RegisterType(std::move(desc));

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

        // 23. CharacterControllerComponent (Tier 2 HookedReflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "CharacterControllerComponent";
            desc.DisplayName = "Character Controller";
            desc.Category = "Physics";
            desc.Tier = ReflectionTier::HookedReflected;
            BindComponentOps<CharacterControllerComponent>(desc);
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dst) {
                auto* ccc = static_cast<CharacterControllerComponent*>(dst);
                ccc->RuntimeController.reset();
                ccc->PurgePendingRootMotion();
                ccc->RootMotionDiagnostic.clear();
            };
            desc.Properties = {
                MakeProperty<CharacterControllerComponent, &CharacterControllerComponent::WalkSpeed>("WalkSpeed", PropertyType::Float)
                    .WithDisplayName("Walk Speed").WithRange(0.0f, 100.0f, 0.1f),
                MakeProperty<CharacterControllerComponent, &CharacterControllerComponent::RunSpeed>("RunSpeed", PropertyType::Float)
                    .WithDisplayName("Run Speed").WithRange(0.0f, 100.0f, 0.1f),
                MakeProperty<CharacterControllerComponent, &CharacterControllerComponent::JumpSpeed>("JumpSpeed", PropertyType::Float)
                    .WithDisplayName("Jump Speed").WithRange(0.0f, 100.0f, 0.1f),
                MakeProperty<CharacterControllerComponent, &CharacterControllerComponent::TurnSmoothing>("TurnSmoothing", PropertyType::Float)
                    .WithDisplayName("Turn Smoothing").WithRange(0.0f, 100.0f, 0.5f),
                MakeProperty<CharacterControllerComponent, &CharacterControllerComponent::OrientRotationToMovement>("OrientRotationToMovement", PropertyType::Bool)
                    .WithDisplayName("Orient Rotation To Movement"),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::Radius>("Settings.Radius", PropertyType::Float)
                    .WithDisplayName("Radius").WithYamlKey("Radius").WithCategory("Capsule").WithRange(0.05f, 10.0f, 0.05f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::HalfHeight>("Settings.HalfHeight", PropertyType::Float)
                    .WithDisplayName("Half Height").WithYamlKey("HalfHeight").WithCategory("Capsule").WithRange(0.05f, 10.0f, 0.05f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::Mass>("Settings.Mass", PropertyType::Float)
                    .WithDisplayName("Mass").WithYamlKey("Mass").WithCategory("Capsule").WithRange(1.0f, 10000.0f, 1.0f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::MaxSlopeAngle>("Settings.MaxSlopeAngle", PropertyType::Float)
                    .WithDisplayName("Max Slope Angle").WithYamlKey("MaxSlopeAngle").WithCategory("Movement").WithRange(0.0f, 89.0f, 1.0f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::StepOffset>("Settings.StepOffset", PropertyType::Float)
                    .WithDisplayName("Step Offset").WithYamlKey("StepOffset").WithCategory("Movement").WithRange(0.0f, 2.0f, 0.05f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::CoyoteTimeSeconds>("Settings.CoyoteTimeSeconds", PropertyType::Float)
                    .WithDisplayName("Coyote Time Seconds").WithYamlKey("CoyoteTimeSeconds").WithCategory("Jumping").WithRange(0.0f, 2.0f, 0.01f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::JumpBufferSeconds>("Settings.JumpBufferSeconds", PropertyType::Float)
                    .WithDisplayName("Jump Buffer Seconds").WithYamlKey("JumpBufferSeconds").WithCategory("Jumping").WithRange(0.0f, 2.0f, 0.01f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::MaxAirJumps>("Settings.MaxAirJumps", PropertyType::UInt32)
                    .WithDisplayName("Max Air Jumps").WithYamlKey("MaxAirJumps").WithCategory("Jumping").WithRange(0.0f, 16.0f, 1.0f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::GroundAcceleration>("Settings.GroundAcceleration", PropertyType::Float)
                    .WithDisplayName("Ground Acceleration").WithYamlKey("GroundAcceleration").WithCategory("Movement").WithRange(0.0f, 500.0f, 0.5f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::GroundDeceleration>("Settings.GroundDeceleration", PropertyType::Float)
                    .WithDisplayName("Ground Deceleration").WithYamlKey("GroundDeceleration").WithCategory("Movement").WithRange(0.0f, 500.0f, 0.5f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::AirControl>("Settings.AirControl", PropertyType::Float)
                    .WithDisplayName("Air Control").WithYamlKey("AirControl").WithCategory("Movement").WithRange(0.0f, 10.0f, 0.05f),
                MakeSubProperty<CharacterControllerComponent, &CharacterControllerComponent::Settings, &CharacterControllerSettings::AirDrag>("Settings.AirDrag", PropertyType::Float)
                    .WithDisplayName("Air Drag").WithYamlKey("AirDrag").WithCategory("Movement").WithRange(0.0f, 100.0f, 0.05f),
                MakeProperty<CharacterControllerComponent, &CharacterControllerComponent::ConsumeRootMotion>("ConsumeRootMotion", PropertyType::Bool)
                    .WithDisplayName("Consume Root Motion"),
            };
            RegisterReflectedCodec<CharacterControllerComponent>(codecs, std::move(desc));
        }

        // 24. VFXComponent (Tier 3 CustomCodec + metadata descriptor)
        {
            TypeDescriptor desc;
            desc.TypeName = "VFXComponent";
            desc.DisplayName = "VFX";
            desc.Category = "VFX";
            desc.Tier = ReflectionTier::CustomCodec;
            desc.CustomInspectorId = "VFXComponent";
            BindComponentOps<VFXComponent>(desc);
            ReflectionRegistry::Get().RegisterType(std::move(desc));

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

        // 25. CharacterVFXComponent (Tier 3 CustomCodec + metadata descriptor)
        {
            TypeDescriptor desc;
            desc.TypeName = "CharacterVFXComponent";
            desc.DisplayName = "Character VFX";
            desc.Category = "VFX";
            desc.Tier = ReflectionTier::CustomCodec;
            desc.CustomInspectorId = "CharacterVFXComponent";
            BindComponentOps<CharacterVFXComponent>(desc);
            ReflectionRegistry::Get().RegisterType(std::move(desc));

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

        // 26. BoneSocketComponent (Tier 2 Hooked Reflected with EntityRef TargetEntityUUID)
        {
            TypeDescriptor desc;
            desc.TypeName = "BoneSocketComponent";
            desc.DisplayName = "Bone Socket";
            desc.Category = "Animation";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.Properties = {
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::SocketId>("SocketId", PropertyType::String),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::SocketName>("SocketName", PropertyType::String),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::TargetEntityUUID>("TargetEntityUUID", PropertyType::EntityUUID,
                    kDefaultPropertyFlags | PropertyFlags::EntityRef),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::BoneName>("BoneName", PropertyType::String),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::LocalPosition>("LocalPosition", PropertyType::Vec3),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::LocalRotation>("LocalRotation", PropertyType::Quat),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::LocalScale>("LocalScale", PropertyType::Vec3),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::AttachmentOffsetPosition>("AttachmentOffsetPosition", PropertyType::Vec3),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::AttachmentOffsetRotation>("AttachmentOffsetRotation", PropertyType::Quat),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::AttachmentOffsetScale>("AttachmentOffsetScale", PropertyType::Vec3),
                MakeProperty<BoneSocketComponent, &BoneSocketComponent::InheritScale>("InheritScale", PropertyType::Bool)
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComponent) {
                auto& copy = *static_cast<BoneSocketComponent*>(dstComponent);
                copy.TargetSceneInstanceId = 0;
                copy.BindingDiagnostic.clear();
                copy.HasValidWorldTransform = false;
            };
            RegisterReflectedCodec<BoneSocketComponent>(codecs, std::move(desc));
        }

        // 27. FootIKComponent (Tier 2 Hooked Reflected + Feet[] dynamic list overrides)
        {
            TypeDescriptor desc;
            desc.TypeName = "FootIKComponent";
            desc.DisplayName = "Foot IK";
            desc.Category = "Animation";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.CustomInspectorId = "FootIKComponent";
            desc.Properties = {
                MakeProperty<FootIKComponent, &FootIKComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeSubProperty<FootIKComponent, &FootIKComponent::Config, &FootIKConfig::Enabled>(
                    "ConfigEnabled", PropertyType::Bool),
                MakeSubProperty<FootIKComponent, &FootIKComponent::Config, &FootIKConfig::PelvisBoneName>(
                    "PelvisBoneName", PropertyType::String),
                MakeSubProperty<FootIKComponent, &FootIKComponent::Config, &FootIKConfig::MaxPelvisStepDown>(
                    "MaxPelvisStepDown", PropertyType::Float).WithRange(0.0f, 2.0f, 0.01f),
                MakeSubProperty<FootIKComponent, &FootIKComponent::Config, &FootIKConfig::MaxPelvisStepUp>(
                    "MaxPelvisStepUp", PropertyType::Float).WithRange(0.0f, 2.0f, 0.01f),
                MakeSubProperty<FootIKComponent, &FootIKComponent::Config, &FootIKConfig::PelvisSmoothSpeed>(
                    "PelvisSmoothSpeed", PropertyType::Float).WithRange(0.1f, 60.0f, 0.25f),
                MakeSubProperty<FootIKComponent, &FootIKComponent::Config, &FootIKConfig::FootSmoothSpeed>(
                    "FootSmoothSpeed", PropertyType::Float).WithRange(0.1f, 60.0f, 0.25f),
                MakeSubProperty<FootIKComponent, &FootIKComponent::Config, &FootIKConfig::MaxReachRatio>(
                    "MaxReachRatio", PropertyType::Float).WithRange(0.5f, 1.0f, 0.01f)
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComponent) {
                auto& copy = *static_cast<FootIKComponent*>(dstComponent);
                copy.AdditionalIgnoredBodies.clear();
                copy.RuntimeState.Reset();
                copy.Diagnostic.clear();
            };

            ReflectedCodecOverrides overrides;
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("FootIKComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<FootIKComponent>(ctx.Entity)) {
                    return false;
                }
                const auto& ik = ctx.Registry.get<FootIKComponent>(ctx.Entity);
                if (!ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &ik, out)) {
                    return false;
                }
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
                return true;
            };
            overrides.CustomReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("FootIKComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity)) {
                    return false;
                }
                auto& ik = EnsureComp<FootIKComponent>(ctx.Registry, ctx.Entity);
                if (!ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*d, ctx, &ik, tree)) {
                    return false;
                }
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
                return true;
            };
            overrides.CustomWriteYamlFn = [](const ComponentWriteContext& ctx, const ComponentPropertyTree& tree, std::ostream& out) -> bool {
                if (ctx.Registry.valid(ctx.Entity) && ctx.Registry.all_of<FootIKComponent>(ctx.Entity)) {
                    WriteFootIKComponentLines(out, ctx.Registry.get<FootIKComponent>(ctx.Entity));
                    return true;
                }
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                ComponentReadContext rctx{ tempReg, tempEnt, nullptr, false, nullptr };
                if (!SceneComponentCodec::ReadComponentTree(rctx, tree)) return false;
                WriteFootIKComponentLines(out, tempReg.get<FootIKComponent>(tempEnt));
                return true;
            };
            overrides.CustomReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) -> bool {
                out.ComponentName = "FootIKComponent";
                FootIKComponent comp;
                for (const auto& line : lines) {
                    const std::string trimmed = CodecYaml::Trim(line);
                    if (trimmed.empty() || trimmed[0] == '#') continue;
                    ReadFootIKComponentLine(trimmed, comp);
                }
                entt::registry tempReg;
                const auto tempEnt = tempReg.create();
                tempReg.emplace<FootIKComponent>(tempEnt, std::move(comp));
                ComponentWriteContext wctx{ tempReg, tempEnt, nullptr, false };
                return SceneComponentCodec::WriteComponentTree(wctx, "FootIKComponent", out);
            };
            RegisterReflectedCodec<FootIKComponent>(codecs, std::move(desc), std::move(overrides));
        }

        // 28. UICanvasComponent (Tier 2 Hooked Reflected with EntityRef DataSourceEntityID)
        {
            TypeDescriptor desc;
            desc.TypeName = "UICanvasComponent";
            desc.DisplayName = "UI Canvas";
            desc.Category = "UI";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.CustomInspectorId = "UICanvasComponent";
            desc.Properties = {
                MakeProperty<UICanvasComponent, &UICanvasComponent::AssetHandle>("AssetHandle", PropertyType::AssetUUID,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Canvas"),
                MakeProperty<UICanvasComponent, &UICanvasComponent::AssetPath>("AssetPath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithAssetKind("Canvas"),
                MakeProperty<UICanvasComponent, &UICanvasComponent::DataSourceEntityID>("DataSourceEntityID", PropertyType::EntityUUID,
                    kDefaultPropertyFlags | PropertyFlags::EntityRef),
                MakeProperty<UICanvasComponent, &UICanvasComponent::RenderTargetId>("RenderTargetId", PropertyType::String),
                MakeProperty<UICanvasComponent, &UICanvasComponent::SortOrder>("SortOrder", PropertyType::Int32),
                MakeProperty<UICanvasComponent, &UICanvasComponent::Visible>("Visible", PropertyType::Bool)
            };

            ReflectedCodecOverrides overrides;
            overrides.CustomCopyFn = [](const ComponentCopyContext& ctx) {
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
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) -> bool {
                const TypeDescriptor* d = ReflectionRegistry::Get().FindType("UICanvasComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<UICanvasComponent>(ctx.Entity)) {
                    return false;
                }
                const auto& uic = ctx.Registry.get<UICanvasComponent>(ctx.Entity);
                if (!ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &uic, out)) {
                    return false;
                }
                uint64_t handleVal = static_cast<uint64_t>(uic.AssetHandle);
                if (handleVal == 0 && !uic.AssetPath.empty() && ctx.IncludeRuntimeQueries) {
                    handleVal = static_cast<uint64_t>(AssetManager::GetAssetUUID(FileSystem::ResolveAssetPath(PathFromUtf8(uic.AssetPath))));
                    out.Properties["AssetHandle"] = PropertyValue::FromUInt64(handleVal);
                }
                return true;
            };
            overrides.CustomWriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) -> bool {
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
            RegisterReflectedCodec<UICanvasComponent>(codecs, std::move(desc), std::move(overrides));
        }

        // 29. CompoundCollider3D (Tier 3 CustomCodec + metadata descriptor)
        {
            TypeDescriptor desc;
            desc.TypeName = "CompoundCollider3D";
            desc.DisplayName = "Compound Collider 3D";
            desc.Category = "Physics";
            desc.Tier = ReflectionTier::CustomCodec;
            desc.CustomInspectorId = "CompoundCollider3D";
            BindComponentOps<CompoundCollider3D>(desc);
            desc.Properties = {
                MakeProperty<CompoundCollider3D, &CompoundCollider3D::AllowRuntimeShapeMutation>("AllowRuntimeShapeMutation", PropertyType::Bool)
                    .WithDisplayName("Allow Runtime Shape Mutation"),
            };
            ReflectionRegistry::Get().RegisterType(std::move(desc));
        }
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

        // 30-35. Physics Joint Components (FixedJoint3D..SixDOFJoint3D, Tier 2 HookedReflected)
        {
            auto initJointDescriptor = []<typename JointT>(std::string typeName, std::string displayName) {
                TypeDescriptor desc;
                desc.TypeName = std::move(typeName);
                desc.DisplayName = std::move(displayName);
                desc.Category = "Physics Joints";
                desc.Tier = ReflectionTier::HookedReflected;
                BindComponentOps<JointT>(desc);
                desc.PostReadFn = [](const ComponentReadContext&, void* comp) {
                    auto* j = static_cast<JointT*>(comp);
                    j->Broken = false;
                    j->RuntimeHandle = {};
                };
                desc.PostCopyFn = [](const ComponentCopyContext&, void* dst) {
                    auto* j = static_cast<JointT*>(dst);
                    j->Broken = false;
                    j->RuntimeHandle = {};
                };
                desc.Properties = {
                    MakeProperty<JointT, &JointT::ConnectedEntityUUID>("ConnectedEntityUUID", PropertyType::EntityUUID,
                                                                       kDefaultPropertyFlags | PropertyFlags::EntityRef)
                        .WithDisplayName("Connected Entity"),
                    MakeProperty<JointT, &JointT::LocalAnchorA>("LocalAnchorA", PropertyType::Vec3)
                        .WithDisplayName("Local Anchor A"),
                    MakeProperty<JointT, &JointT::LocalAnchorB>("LocalAnchorB", PropertyType::Vec3)
                        .WithDisplayName("Local Anchor B"),
                    MakeProperty<JointT, &JointT::AutoConfigureConnectedAnchor>("AutoConfigureConnectedAnchor", PropertyType::Bool)
                        .WithDisplayName("Auto Configure Connected Anchor"),
                    MakeProperty<JointT, &JointT::CollideConnected>("CollideConnected", PropertyType::Bool)
                        .WithDisplayName("Collide Connected"),
                    MakeProperty<JointT, &JointT::BreakForce>("BreakForce", PropertyType::Float)
                        .WithDisplayName("Break Force").WithRange(0.0f, 1000000.0f, 1.0f),
                    MakeProperty<JointT, &JointT::BreakTorque>("BreakTorque", PropertyType::Float)
                        .WithDisplayName("Break Torque").WithRange(0.0f, 1000000.0f, 1.0f),
                };
                return desc;
            };

            // 30. FixedJoint3D
            {
                TypeDescriptor desc = initJointDescriptor.operator()<FixedJoint3D>("FixedJoint3D", "Fixed Joint 3D");
                desc.Properties.push_back(MakeProperty<FixedJoint3D, &FixedJoint3D::LocalAxisA>("LocalAxisA", PropertyType::Vec3).WithDisplayName("Local Axis A"));
                desc.Properties.push_back(MakeProperty<FixedJoint3D, &FixedJoint3D::LocalAxisB>("LocalAxisB", PropertyType::Vec3).WithDisplayName("Local Axis B"));
                RegisterReflectedCodec<FixedJoint3D>(codecs, std::move(desc));
            }

            // 31. HingeJoint3D
            {
                TypeDescriptor desc = initJointDescriptor.operator()<HingeJoint3D>("HingeJoint3D", "Hinge Joint 3D");
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::LocalAxisA>("LocalAxisA", PropertyType::Vec3).WithDisplayName("Local Axis A"));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::LocalAxisB>("LocalAxisB", PropertyType::Vec3).WithDisplayName("Local Axis B"));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::LocalNormalA>("LocalNormalA", PropertyType::Vec3).WithDisplayName("Local Normal A"));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::LocalNormalB>("LocalNormalB", PropertyType::Vec3).WithDisplayName("Local Normal B"));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::UseLimits>("UseLimits", PropertyType::Bool).WithDisplayName("Use Limits"));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::LimitsMinDeg>("LimitsMinDeg", PropertyType::Float).WithDisplayName("Limits Min (deg)").WithRange(-180.0f, 180.0f, 1.0f));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::LimitsMaxDeg>("LimitsMaxDeg", PropertyType::Float).WithDisplayName("Limits Max (deg)").WithRange(-180.0f, 180.0f, 1.0f));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::MaxFrictionTorque>("MaxFrictionTorque", PropertyType::Float).WithDisplayName("Max Friction Torque").WithRange(0.0f, 100000.0f, 0.5f));
                desc.Properties.push_back(
                    MakeProperty<HingeJoint3D, &HingeJoint3D::MotorMode>("MotorMode", PropertyType::Enum)
                        .WithDisplayName("Motor Mode")
                        .WithEnumNames({ "Off", "Velocity", "Position" })
                        .WithEnumCodec(
                            [](uint64_t raw) -> std::string {
                                switch (static_cast<JointMotorMode>(raw)) {
                                    case JointMotorMode::Velocity: return "Velocity";
                                    case JointMotorMode::Position: return "Position";
                                    default: return "Off";
                                }
                            },
                            [](std::string_view text, uint64_t& out) -> bool {
                                if (text == "Velocity") out = static_cast<uint64_t>(JointMotorMode::Velocity);
                                else if (text == "Position") out = static_cast<uint64_t>(JointMotorMode::Position);
                                else out = static_cast<uint64_t>(JointMotorMode::Off);
                                return true;
                            }));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::TargetVelocityDegPerSec>("TargetVelocityDegPerSec", PropertyType::Float).WithDisplayName("Target Velocity (deg/s)").WithRange(-3600.0f, 3600.0f, 1.0f));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::TargetAngleDeg>("TargetAngleDeg", PropertyType::Float).WithDisplayName("Target Angle (deg)").WithRange(-180.0f, 180.0f, 1.0f));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::MaxMotorTorque>("MaxMotorTorque", PropertyType::Float).WithDisplayName("Max Motor Torque").WithRange(0.0f, 1000000.0f, 1.0f));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::SpringFrequency>("SpringFrequency", PropertyType::Float).WithDisplayName("Spring Frequency").WithRange(0.0f, 100.0f, 0.1f));
                desc.Properties.push_back(MakeProperty<HingeJoint3D, &HingeJoint3D::SpringDamping>("SpringDamping", PropertyType::Float).WithDisplayName("Spring Damping").WithRange(0.0f, 10.0f, 0.05f));
                RegisterReflectedCodec<HingeJoint3D>(codecs, std::move(desc));
            }

            // 32. SliderJoint3D
            {
                TypeDescriptor desc = initJointDescriptor.operator()<SliderJoint3D>("SliderJoint3D", "Slider Joint 3D");
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::LocalAxisA>("LocalAxisA", PropertyType::Vec3).WithDisplayName("Local Axis A"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::LocalAxisB>("LocalAxisB", PropertyType::Vec3).WithDisplayName("Local Axis B"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::LocalNormalA>("LocalNormalA", PropertyType::Vec3).WithDisplayName("Local Normal A"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::LocalNormalB>("LocalNormalB", PropertyType::Vec3).WithDisplayName("Local Normal B"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::UseLimits>("UseLimits", PropertyType::Bool).WithDisplayName("Use Limits"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::LimitsMin>("LimitsMin", PropertyType::Float).WithDisplayName("Limits Min"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::LimitsMax>("LimitsMax", PropertyType::Float).WithDisplayName("Limits Max"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::MaxFrictionForce>("MaxFrictionForce", PropertyType::Float).WithDisplayName("Max Friction Force").WithRange(0.0f, 100000.0f, 0.5f));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::MotorEnabled>("MotorEnabled", PropertyType::Bool).WithDisplayName("Motor Enabled"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::MotorPositionMode>("MotorPositionMode", PropertyType::Bool).WithDisplayName("Motor Position Mode"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::TargetVelocity>("TargetVelocity", PropertyType::Float).WithDisplayName("Target Velocity"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::TargetPosition>("TargetPosition", PropertyType::Float).WithDisplayName("Target Position"));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::MaxMotorForce>("MaxMotorForce", PropertyType::Float).WithDisplayName("Max Motor Force").WithRange(0.0f, 1000000.0f, 1.0f));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::SpringFrequency>("SpringFrequency", PropertyType::Float).WithDisplayName("Spring Frequency").WithRange(0.0f, 100.0f, 0.1f));
                desc.Properties.push_back(MakeProperty<SliderJoint3D, &SliderJoint3D::SpringDamping>("SpringDamping", PropertyType::Float).WithDisplayName("Spring Damping").WithRange(0.0f, 10.0f, 0.05f));
                RegisterReflectedCodec<SliderJoint3D>(codecs, std::move(desc));
            }

            // 33. DistanceJoint3D
            {
                TypeDescriptor desc = initJointDescriptor.operator()<DistanceJoint3D>("DistanceJoint3D", "Distance Joint 3D");
                desc.Properties.push_back(MakeProperty<DistanceJoint3D, &DistanceJoint3D::MinDistance>("MinDistance", PropertyType::Float).WithDisplayName("Min Distance"));
                desc.Properties.push_back(MakeProperty<DistanceJoint3D, &DistanceJoint3D::MaxDistance>("MaxDistance", PropertyType::Float).WithDisplayName("Max Distance"));
                desc.Properties.push_back(MakeProperty<DistanceJoint3D, &DistanceJoint3D::SpringFrequency>("SpringFrequency", PropertyType::Float).WithDisplayName("Spring Frequency").WithRange(0.0f, 100.0f, 0.1f));
                desc.Properties.push_back(MakeProperty<DistanceJoint3D, &DistanceJoint3D::SpringDamping>("SpringDamping", PropertyType::Float).WithDisplayName("Spring Damping").WithRange(0.0f, 10.0f, 0.05f));
                RegisterReflectedCodec<DistanceJoint3D>(codecs, std::move(desc));
            }

            // 34. ConeTwistJoint3D
            {
                TypeDescriptor desc = initJointDescriptor.operator()<ConeTwistJoint3D>("ConeTwistJoint3D", "Cone Twist Joint 3D");
                desc.Properties.push_back(MakeProperty<ConeTwistJoint3D, &ConeTwistJoint3D::LocalTwistAxisA>("LocalTwistAxisA", PropertyType::Vec3).WithDisplayName("Local Twist Axis A"));
                desc.Properties.push_back(MakeProperty<ConeTwistJoint3D, &ConeTwistJoint3D::LocalTwistAxisB>("LocalTwistAxisB", PropertyType::Vec3).WithDisplayName("Local Twist Axis B"));
                desc.Properties.push_back(MakeProperty<ConeTwistJoint3D, &ConeTwistJoint3D::LocalPlaneAxisA>("LocalPlaneAxisA", PropertyType::Vec3).WithDisplayName("Local Plane Axis A"));
                desc.Properties.push_back(MakeProperty<ConeTwistJoint3D, &ConeTwistJoint3D::LocalPlaneAxisB>("LocalPlaneAxisB", PropertyType::Vec3).WithDisplayName("Local Plane Axis B"));
                desc.Properties.push_back(MakeProperty<ConeTwistJoint3D, &ConeTwistJoint3D::HalfConeAngleDeg>("HalfConeAngleDeg", PropertyType::Float).WithDisplayName("Half Cone Angle (deg)").WithRange(0.0f, 180.0f, 1.0f));
                desc.Properties.push_back(MakeProperty<ConeTwistJoint3D, &ConeTwistJoint3D::PlaneHalfConeAngleDeg>("PlaneHalfConeAngleDeg", PropertyType::Float).WithDisplayName("Plane Half Cone Angle (deg)").WithRange(0.0f, 180.0f, 1.0f));
                desc.Properties.push_back(MakeProperty<ConeTwistJoint3D, &ConeTwistJoint3D::TwistMinDeg>("TwistMinDeg", PropertyType::Float).WithDisplayName("Twist Min (deg)").WithRange(-180.0f, 180.0f, 1.0f));
                desc.Properties.push_back(MakeProperty<ConeTwistJoint3D, &ConeTwistJoint3D::TwistMaxDeg>("TwistMaxDeg", PropertyType::Float).WithDisplayName("Twist Max (deg)").WithRange(-180.0f, 180.0f, 1.0f));
                desc.Properties.push_back(MakeProperty<ConeTwistJoint3D, &ConeTwistJoint3D::MaxFrictionTorque>("MaxFrictionTorque", PropertyType::Float).WithDisplayName("Max Friction Torque").WithRange(0.0f, 100000.0f, 0.5f));
                RegisterReflectedCodec<ConeTwistJoint3D>(codecs, std::move(desc));
            }

            // 35. SixDOFJoint3D
            {
                TypeDescriptor desc = initJointDescriptor.operator()<SixDOFJoint3D>("SixDOFJoint3D", "6-DOF Joint 3D");
                desc.Properties.push_back(MakeProperty<SixDOFJoint3D, &SixDOFJoint3D::LocalAxisXA>("LocalAxisXA", PropertyType::Vec3).WithDisplayName("Local Axis X A"));
                desc.Properties.push_back(MakeProperty<SixDOFJoint3D, &SixDOFJoint3D::LocalAxisYA>("LocalAxisYA", PropertyType::Vec3).WithDisplayName("Local Axis Y A"));
                desc.Properties.push_back(MakeProperty<SixDOFJoint3D, &SixDOFJoint3D::LocalAxisXB>("LocalAxisXB", PropertyType::Vec3).WithDisplayName("Local Axis X B"));
                desc.Properties.push_back(MakeProperty<SixDOFJoint3D, &SixDOFJoint3D::LocalAxisYB>("LocalAxisYB", PropertyType::Vec3).WithDisplayName("Local Axis Y B"));
                desc.Properties.push_back(
                    PropertyMeta{ "LinearMotion", "Linear Motion", "LinearMotion", {}, PropertyType::IVec3, kDefaultPropertyFlags,
                                  sizeof(glm::ivec3), true }
                        .WithCustomTree(
                            [](const void* comp) -> PropertyValue {
                                const auto& j = *static_cast<const SixDOFJoint3D*>(comp);
                                return PropertyValue::FromIVec3(glm::ivec3(
                                    static_cast<int>(j.LinearMotion[0]),
                                    static_cast<int>(j.LinearMotion[1]),
                                    static_cast<int>(j.LinearMotion[2])));
                            },
                            [](void* comp, const PropertyValue& val) -> bool {
                                auto& j = *static_cast<SixDOFJoint3D*>(comp);
                                const glm::ivec3 m = val.AsIVec3(glm::ivec3(0));
                                for (int a = 0; a < 3; ++a) {
                                    j.LinearMotion[a] = m[a] <= 0 ? SixDOFAxisMotion::Locked
                                        : (m[a] >= 2 ? SixDOFAxisMotion::Free : SixDOFAxisMotion::Limited);
                                }
                                return true;
                            }));
                desc.Properties.push_back(
                    PropertyMeta{ "AngularMotion", "Angular Motion", "AngularMotion", {}, PropertyType::IVec3, kDefaultPropertyFlags,
                                  sizeof(glm::ivec3), true }
                        .WithCustomTree(
                            [](const void* comp) -> PropertyValue {
                                const auto& j = *static_cast<const SixDOFJoint3D*>(comp);
                                return PropertyValue::FromIVec3(glm::ivec3(
                                    static_cast<int>(j.AngularMotion[0]),
                                    static_cast<int>(j.AngularMotion[1]),
                                    static_cast<int>(j.AngularMotion[2])));
                            },
                            [](void* comp, const PropertyValue& val) -> bool {
                                auto& j = *static_cast<SixDOFJoint3D*>(comp);
                                const glm::ivec3 m = val.AsIVec3(glm::ivec3(0));
                                for (int a = 0; a < 3; ++a) {
                                    j.AngularMotion[a] = m[a] <= 0 ? SixDOFAxisMotion::Locked
                                        : (m[a] >= 2 ? SixDOFAxisMotion::Free : SixDOFAxisMotion::Limited);
                                }
                                return true;
                            }));
                desc.Properties.push_back(MakeProperty<SixDOFJoint3D, &SixDOFJoint3D::LinearLimitMin>("LinearLimitMin", PropertyType::Vec3).WithDisplayName("Linear Limit Min"));
                desc.Properties.push_back(MakeProperty<SixDOFJoint3D, &SixDOFJoint3D::LinearLimitMax>("LinearLimitMax", PropertyType::Vec3).WithDisplayName("Linear Limit Max"));
                desc.Properties.push_back(MakeProperty<SixDOFJoint3D, &SixDOFJoint3D::AngularLimitMinDeg>("AngularLimitMinDeg", PropertyType::Vec3).WithDisplayName("Angular Limit Min (deg)"));
                desc.Properties.push_back(MakeProperty<SixDOFJoint3D, &SixDOFJoint3D::AngularLimitMaxDeg>("AngularLimitMaxDeg", PropertyType::Vec3).WithDisplayName("Angular Limit Max (deg)"));
                desc.Properties.push_back(MakeProperty<SixDOFJoint3D, &SixDOFJoint3D::LinearSpringFrequency>("LinearSpringFrequency", PropertyType::Vec3).WithDisplayName("Linear Spring Frequency"));
                desc.Properties.push_back(MakeProperty<SixDOFJoint3D, &SixDOFJoint3D::LinearSpringDamping>("LinearSpringDamping", PropertyType::Vec3).WithDisplayName("Linear Spring Damping"));
                RegisterReflectedCodec<SixDOFJoint3D>(codecs, std::move(desc));
            }
        }

        // RagdollComponent (Tier 3 CustomCodec + metadata descriptor)
        {
            TypeDescriptor desc;
            desc.TypeName = "RagdollComponent";
            desc.DisplayName = "Ragdoll";
            desc.Category = "Physics";
            desc.Tier = ReflectionTier::CustomCodec;
            desc.CustomInspectorId = "RagdollComponent";
            BindComponentOps<RagdollComponent>(desc);
            ReflectionRegistry::Get().RegisterType(std::move(desc));
        }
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

        // PhysicsImpactAudioComponent (Tier 1 PureReflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "PhysicsImpactAudioComponent";
            desc.DisplayName = "Physics Impact Audio";
            desc.Category = "Audio";
            desc.Tier = ReflectionTier::PureReflected;
            BindComponentOps<PhysicsImpactAudioComponent>(desc);
            desc.Properties = {
                MakeProperty<PhysicsImpactAudioComponent, &PhysicsImpactAudioComponent::Enabled>("Enabled", PropertyType::Bool),
                MakeProperty<PhysicsImpactAudioComponent, &PhysicsImpactAudioComponent::DefaultAudioAssetPath>("DefaultAudioAssetPath", PropertyType::String)
                    .WithDisplayName("Default Audio Asset Path").WithAssetKind("Audio"),
                MakeProperty<PhysicsImpactAudioComponent, &PhysicsImpactAudioComponent::MinImpactSpeed>("MinImpactSpeed", PropertyType::Float)
                    .WithDisplayName("Min Impact Speed").WithRange(0.0f, 1000.0f, 0.1f),
                MakeProperty<PhysicsImpactAudioComponent, &PhysicsImpactAudioComponent::MinNormalImpulse>("MinNormalImpulse", PropertyType::Float)
                    .WithDisplayName("Min Normal Impulse").WithRange(0.0f, 10000.0f, 0.1f),
                MakeProperty<PhysicsImpactAudioComponent, &PhysicsImpactAudioComponent::ReferenceImpulse>("ReferenceImpulse", PropertyType::Float)
                    .WithDisplayName("Reference Impulse").WithRange(0.01f, 100000.0f, 0.5f),
                MakeProperty<PhysicsImpactAudioComponent, &PhysicsImpactAudioComponent::MinVolume>("MinVolume", PropertyType::Float)
                    .WithDisplayName("Min Volume").WithRange(0.0f, 1.0f, 0.05f),
                MakeProperty<PhysicsImpactAudioComponent, &PhysicsImpactAudioComponent::MaxVolume>("MaxVolume", PropertyType::Float)
                    .WithDisplayName("Max Volume").WithRange(0.0f, 1.0f, 0.05f),
                MakeProperty<PhysicsImpactAudioComponent, &PhysicsImpactAudioComponent::CooldownSeconds>("CooldownSeconds", PropertyType::Float)
                    .WithDisplayName("Cooldown Seconds").WithRange(0.0f, 10.0f, 0.01f),
                MakeProperty<PhysicsImpactAudioComponent, &PhysicsImpactAudioComponent::MaxVoices>("MaxVoices", PropertyType::UInt32)
                    .WithDisplayName("Max Voices").WithRange(1.0f, 64.0f, 1.0f),
            };
            RegisterReflectedCodec<PhysicsImpactAudioComponent>(codecs, std::move(desc));
        }

        // Navigation Components (M31-C1.1)
        // 1) NavMeshVolumeComponent (Tier 2 HookedReflected + dynamic profiles/costs/rules + BakedNavBytes snapshot)
        {
            TypeDescriptor desc;
            desc.TypeName = "NavMeshVolumeComponent";
            desc.DisplayName = "NavMesh Volume";
            desc.Category = "Navigation";
            desc.Tier = ReflectionTier::HookedReflected;
            desc.CustomInspectorId = "NavMeshVolumeComponent";
            BindComponentOps<NavMeshVolumeComponent>(desc);
            desc.Properties = {
                MakeProperty<NavMeshVolumeComponent, &NavMeshVolumeComponent::HalfExtents>("HalfExtents", PropertyType::Vec3)
                    .WithDisplayName("Half Extents"),
                MakeProperty<NavMeshVolumeComponent, &NavMeshVolumeComponent::Priority>("Priority", PropertyType::Int32)
                    .WithDisplayName("Priority"),
                MakeProperty<NavMeshVolumeComponent, &NavMeshVolumeComponent::EnableDynamicObstacles>("EnableDynamicObstacles", PropertyType::Bool)
                    .WithDisplayName("Enable Dynamic Obstacles"),
                MakeProperty<NavMeshVolumeComponent, &NavMeshVolumeComponent::GeometrySourceMask>("GeometrySourceMask", PropertyType::Bitmask)
                    .WithDisplayName("Geometry Source Mask"),
                MakeProperty<NavMeshVolumeComponent, &NavMeshVolumeComponent::BakedAssetPath>("BakedAssetPath", PropertyType::String,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithDisplayName("Baked Asset Path").WithAssetKind("NavMesh"),
                MakeProperty<NavMeshVolumeComponent, &NavMeshVolumeComponent::BakedAssetUUID>("BakedAssetUUID", PropertyType::AssetUUID,
                    kDefaultPropertyFlags | PropertyFlags::AssetRef).WithDisplayName("Baked Asset UUID").WithAssetKind("NavMesh"),
                MakeProperty<NavMeshVolumeComponent, &NavMeshVolumeComponent::MaxTileRebuildsPerTick>("MaxTileRebuildsPerTick", PropertyType::UInt32)
                    .WithDisplayName("Max Tile Rebuilds Per Tick").WithRange(1.0f, 64.0f, 1.0f),
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComp) {
                auto& dst = *static_cast<NavMeshVolumeComponent*>(dstComp);
                // Keep immutable BakedNavBytes shared pointer intact for O(1) Edit<->Play snapshot;
                // reset runtime mount flag only.
                dst.RuntimeMounted = false;
            };
            desc.PostDeserializeClampFn = [](void* compPtr) {
                auto& v = *static_cast<NavMeshVolumeComponent*>(compPtr);
                v.HalfExtents = glm::max(v.HalfExtents, glm::vec3{0.5f});
                v.MaxTileRebuildsPerTick = std::clamp(v.MaxTileRebuildsPerTick, 1u, 64u);
                if (v.AgentProfiles.empty()) {
                    v.AgentProfiles.push_back(Navigation::NavAgentProfile{});
                }
            };

            ReflectedCodecOverrides overrides;
            overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) {
                const auto* d = ReflectionRegistry::Get().FindType("NavMeshVolumeComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<NavMeshVolumeComponent>(ctx.Entity)) {
                    return false;
                }
                const auto& v = ctx.Registry.get<NavMeshVolumeComponent>(ctx.Entity);
                if (!ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &v, out)) {
                    return false;
                }
                out.Properties["AgentProfileCount"] = PropertyValue::FromUInt64(v.AgentProfiles.size());
                for (size_t i = 0; i < v.AgentProfiles.size(); ++i) {
                    const auto& p = v.AgentProfiles[i];
                    const std::string pre = "AgentProfiles[" + std::to_string(i) + "].";
                    out.Properties[pre + "AgentTypeId"] = PropertyValue::FromUInt64(p.AgentTypeId);
                    out.Properties[pre + "Name"] = PropertyValue::FromString(p.Name);
                    out.Properties[pre + "Radius"] = PropertyValue::FromFloat(p.Radius);
                    out.Properties[pre + "Height"] = PropertyValue::FromFloat(p.Height);
                    out.Properties[pre + "MaxClimb"] = PropertyValue::FromFloat(p.MaxClimb);
                    out.Properties[pre + "MaxSlopeDeg"] = PropertyValue::FromFloat(p.MaxSlopeDeg);
                    out.Properties[pre + "CellSize"] = PropertyValue::FromFloat(p.CellSize);
                    out.Properties[pre + "CellHeight"] = PropertyValue::FromFloat(p.CellHeight);
                    out.Properties[pre + "TileSizeVoxels"] = PropertyValue::FromInt(p.TileSizeVoxels);
                    out.Properties[pre + "MaxTiles"] = PropertyValue::FromUInt64(p.MaxTiles);
                    out.Properties[pre + "MaxPolysPerTile"] = PropertyValue::FromUInt64(p.MaxPolysPerTile);
                    out.Properties[pre + "MaxAgents"] = PropertyValue::FromUInt64(p.MaxAgents);
                    out.Properties[pre + "MaxLayersPerTile"] = PropertyValue::FromUInt64(p.MaxLayersPerTile);
                    out.Properties[pre + "MaxObstacles"] = PropertyValue::FromUInt64(p.MaxObstacles);
                    out.Properties[pre + "MaxSimplificationError"] = PropertyValue::FromFloat(p.MaxSimplificationError);
                    out.Properties[pre + "MinRegionArea"] = PropertyValue::FromInt(p.MinRegionArea);
                    out.Properties[pre + "MergeRegionArea"] = PropertyValue::FromInt(p.MergeRegionArea);
                    out.Properties[pre + "DetailSampleDist"] = PropertyValue::FromFloat(p.DetailSampleDist);
                    out.Properties[pre + "DetailSampleMaxError"] = PropertyValue::FromFloat(p.DetailSampleMaxError);
                }
                for (size_t i = 0; i < v.AreaCosts.size(); ++i) {
                    const float defCost = (i == 0) ? 0.0f : 1.0f;
                    if (std::abs(v.AreaCosts[i] - defCost) > 1e-4f) {
                        out.Properties["AreaCosts[" + std::to_string(i) + "]"] = PropertyValue::FromFloat(v.AreaCosts[i]);
                    }
                }
                out.Properties["SurfaceRuleCount"] = PropertyValue::FromUInt64(v.SurfaceAreaRules.size());
                for (size_t i = 0; i < v.SurfaceAreaRules.size(); ++i) {
                    const std::string pre = "SurfaceRules[" + std::to_string(i) + "].";
                    out.Properties[pre + "SurfaceTag"] = PropertyValue::FromString(v.SurfaceAreaRules[i].SurfaceTag);
                    out.Properties[pre + "AreaId"] = PropertyValue::FromUInt64(v.SurfaceAreaRules[i].AreaId);
                }
                return true;
            };

            overrides.CustomReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) {
                const auto* d = ReflectionRegistry::Get().FindType("NavMeshVolumeComponent");
                if (!d || !ctx.Registry.valid(ctx.Entity)) {
                    return false;
                }
                auto& v = ctx.Registry.get_or_emplace<NavMeshVolumeComponent>(ctx.Entity);
                if (!ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*d, ctx, &v, tree)) {
                    return false;
                }
                if (const auto* cntProp = FindProp(tree, "AgentProfileCount")) {
                    const size_t cnt = static_cast<size_t>(std::min<u64>(cntProp->AsUInt64(1ull), 32ull));
                    v.AgentProfiles.assign(std::max<size_t>(1u, cnt), Navigation::NavAgentProfile{});
                }
                for (const auto& [path, val] : tree.Properties) {
                    if (path.starts_with("AgentProfiles[")) {
                        const size_t close = path.find("].", 14);
                        if (close == std::string::npos) continue;
                        size_t idx = 0;
                        try { idx = std::stoul(path.substr(14, close - 14)); } catch (...) { continue; }
                        if (idx >= 32u) continue;
                        if (idx >= v.AgentProfiles.size()) v.AgentProfiles.resize(idx + 1);
                        auto& p = v.AgentProfiles[idx];
                        const std::string_view rem = std::string_view(path).substr(close + 2);
                        if (rem == "AgentTypeId") p.AgentTypeId = static_cast<uint32_t>(val.AsUInt64(p.AgentTypeId));
                        else if (rem == "Name") p.Name = val.AsString();
                        else if (rem == "Radius") p.Radius = val.AsFloat(p.Radius);
                        else if (rem == "Height") p.Height = val.AsFloat(p.Height);
                        else if (rem == "MaxClimb") p.MaxClimb = val.AsFloat(p.MaxClimb);
                        else if (rem == "MaxSlopeDeg") p.MaxSlopeDeg = val.AsFloat(p.MaxSlopeDeg);
                        else if (rem == "CellSize") p.CellSize = val.AsFloat(p.CellSize);
                        else if (rem == "CellHeight") p.CellHeight = val.AsFloat(p.CellHeight);
                        else if (rem == "TileSizeVoxels") p.TileSizeVoxels = static_cast<int32_t>(val.AsInt(p.TileSizeVoxels));
                        else if (rem == "MaxTiles") p.MaxTiles = static_cast<uint32_t>(val.AsUInt64(p.MaxTiles));
                        else if (rem == "MaxPolysPerTile") p.MaxPolysPerTile = static_cast<uint32_t>(val.AsUInt64(p.MaxPolysPerTile));
                        else if (rem == "MaxAgents") p.MaxAgents = static_cast<uint32_t>(val.AsUInt64(p.MaxAgents));
                        else if (rem == "MaxLayersPerTile") p.MaxLayersPerTile = static_cast<uint32_t>(val.AsUInt64(p.MaxLayersPerTile));
                        else if (rem == "MaxObstacles") p.MaxObstacles = static_cast<uint32_t>(val.AsUInt64(p.MaxObstacles));
                        else if (rem == "MaxSimplificationError") p.MaxSimplificationError = val.AsFloat(p.MaxSimplificationError);
                        else if (rem == "MinRegionArea") p.MinRegionArea = static_cast<int32_t>(val.AsInt(p.MinRegionArea));
                        else if (rem == "MergeRegionArea") p.MergeRegionArea = static_cast<int32_t>(val.AsInt(p.MergeRegionArea));
                        else if (rem == "DetailSampleDist") p.DetailSampleDist = val.AsFloat(p.DetailSampleDist);
                        else if (rem == "DetailSampleMaxError") p.DetailSampleMaxError = val.AsFloat(p.DetailSampleMaxError);
                    } else if (path.starts_with("AreaCosts[") && path.back() == ']') {
                        size_t idx = 0;
                        try { idx = std::stoul(path.substr(10, path.size() - 11)); } catch (...) { continue; }
                        if (idx < v.AreaCosts.size()) {
                            v.AreaCosts[idx] = val.AsFloat(v.AreaCosts[idx]);
                        }
                    } else if (path == "SurfaceRuleCount") {
                        const size_t cnt = static_cast<size_t>(std::min<u64>(val.AsUInt64(0), 256ull));
                        v.SurfaceAreaRules.resize(cnt);
                    } else if (path.starts_with("SurfaceRules[")) {
                        const size_t close = path.find("].", 13);
                        if (close == std::string::npos) continue;
                        size_t idx = 0;
                        try { idx = std::stoul(path.substr(13, close - 13)); } catch (...) { continue; }
                        if (idx >= 256u) continue;
                        if (idx >= v.SurfaceAreaRules.size()) v.SurfaceAreaRules.resize(idx + 1);
                        const std::string_view rem = std::string_view(path).substr(close + 2);
                        if (rem == "SurfaceTag") v.SurfaceAreaRules[idx].SurfaceTag = val.AsString();
                        else if (rem == "AreaId") v.SurfaceAreaRules[idx].AreaId = static_cast<uint32_t>(val.AsUInt64(1ull));
                    }
                }
                if (d->PostDeserializeClampFn) {
                    d->PostDeserializeClampFn(&v);
                }
                return true;
            };

            overrides.CustomWriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) {
                const auto* he = FindProp(tree, "HalfExtents");
                const auto* pri = FindProp(tree, "Priority");
                const auto* dyn = FindProp(tree, "EnableDynamicObstacles");
                const auto* gsm = FindProp(tree, "GeometrySourceMask");
                const auto* path = FindProp(tree, "BakedAssetPath");
                const auto* uuid = FindProp(tree, "BakedAssetUUID");
                const auto* mtr = FindProp(tree, "MaxTileRebuildsPerTick");
                out << "    NavMeshVolumeComponent:\n";
                CodecYaml::WriteVec3(out, "HalfExtents", he ? he->AsVec3(glm::vec3{25.0f, 10.0f, 25.0f}) : glm::vec3{25.0f, 10.0f, 25.0f});
                out << "      Priority: " << (pri ? pri->AsInt(0) : 0) << "\n";
                out << "      EnableDynamicObstacles: " << ((dyn ? dyn->AsBool(true) : true) ? "true" : "false") << "\n";
                out << "      GeometrySourceMask: " << (gsm ? gsm->AsUInt64(NavGeoSource_All) : NavGeoSource_All) << "\n";
                if (path && !path->AsString().empty()) {
                    out << "      BakedAssetPath: " << path->AsString() << "\n";
                }
                if (uuid && uuid->AsUInt64() != 0ull) {
                    out << "      BakedAssetUUID: " << uuid->AsUInt64() << "\n";
                }
                out << "      MaxTileRebuildsPerTick: " << (mtr ? mtr->AsUInt64(4ull) : 4ull) << "\n";
                const size_t profCount = static_cast<size_t>(std::min<u64>(
                    FindProp(tree, "AgentProfileCount") ? FindProp(tree, "AgentProfileCount")->AsUInt64(1ull) : 1ull, 32ull));
                out << "      AgentProfileCount: " << profCount << "\n";
                for (size_t i = 0; i < profCount; ++i) {
                    const std::string tp = "AgentProfiles[" + std::to_string(i) + "].";
                    const std::string yp = "AgentProfile_" + std::to_string(i) + "_";
                    auto wp = [&](const char* k, const auto& defVal) {
                        const auto* pv = FindProp(tree, tp + k);
                        if constexpr (std::is_same_v<std::decay_t<decltype(defVal)>, std::string>) {
                            out << "      " << yp << k << ": " << (pv ? pv->AsString() : defVal) << "\n";
                        } else if constexpr (std::is_floating_point_v<std::decay_t<decltype(defVal)>>) {
                            out << "      " << yp << k << ": " << (pv ? pv->AsFloat(defVal) : defVal) << "\n";
                        } else if constexpr (std::is_signed_v<std::decay_t<decltype(defVal)>>) {
                            out << "      " << yp << k << ": " << (pv ? pv->AsInt(defVal) : defVal) << "\n";
                        } else {
                            out << "      " << yp << k << ": " << (pv ? pv->AsUInt64(defVal) : defVal) << "\n";
                        }
                    };
                    wp("AgentTypeId", static_cast<u64>(i));
                    wp("Name", std::string("Humanoid"));
                    wp("Radius", 0.4f);
                    wp("Height", 1.8f);
                    wp("MaxClimb", 0.4f);
                    wp("MaxSlopeDeg", 45.0f);
                    wp("CellSize", 0.2f);
                    wp("CellHeight", 0.2f);
                    wp("TileSizeVoxels", int64_t(48));
                    wp("MaxTiles", u64(1024));
                    wp("MaxPolysPerTile", u64(1024));
                    wp("MaxAgents", u64(256));
                    wp("MaxLayersPerTile", u64(8));
                    wp("MaxObstacles", u64(256));
                    wp("MaxSimplificationError", 1.3f);
                    wp("MinRegionArea", int64_t(8));
                    wp("MergeRegionArea", int64_t(20));
                    wp("DetailSampleDist", 6.0f);
                    wp("DetailSampleMaxError", 1.0f);
                }
                for (size_t i = 0; i < 64u; ++i) {
                    if (const auto* ac = FindProp(tree, "AreaCosts[" + std::to_string(i) + "]")) {
                        out << "      AreaCost_" << i << ": " << ac->AsFloat(1.0f) << "\n";
                    }
                }
                const size_t ruleCount = static_cast<size_t>(std::min<u64>(
                    FindProp(tree, "SurfaceRuleCount") ? FindProp(tree, "SurfaceRuleCount")->AsUInt64(0ull) : 0ull, 256ull));
                out << "      SurfaceRuleCount: " << ruleCount << "\n";
                for (size_t i = 0; i < ruleCount; ++i) {
                    const std::string tp = "SurfaceRules[" + std::to_string(i) + "].";
                    const std::string yp = "SurfaceRule_" + std::to_string(i) + "_";
                    const auto* tagP = FindProp(tree, tp + "SurfaceTag");
                    const auto* areaP = FindProp(tree, tp + "AreaId");
                    out << "      " << yp << "SurfaceTag: " << (tagP && !tagP->AsString().empty() ? tagP->AsString() : "Default") << "\n";
                    out << "      " << yp << "AreaId: " << (areaP ? areaP->AsUInt64(1ull) : 1ull) << "\n";
                }
                return true;
            };

            overrides.CustomReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& outTree) {
                std::string k, v;
                for (const auto& line : lines) {
                    if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                    if (k == "HalfExtents") { glm::vec3 gv{}; if (CodecYaml::ParseVec3(v, gv)) outTree.Properties[k] = PropertyValue::FromVec3(gv); }
                    else if (k == "Priority") { try { outTree.Properties[k] = PropertyValue::FromInt(std::stoll(v)); } catch (...) {} }
                    else if (k == "EnableDynamicObstacles") { bool b = true; if (CodecYaml::ParseBool(v, b)) outTree.Properties[k] = PropertyValue::FromBool(b); }
                    else if (k == "GeometrySourceMask" || k == "BakedAssetUUID" || k == "MaxTileRebuildsPerTick" ||
                             k == "AgentProfileCount" || k == "SurfaceRuleCount") {
                        try { outTree.Properties[k] = PropertyValue::FromUInt64(std::stoull(v)); } catch (...) {}
                    } else if (k == "BakedAssetPath") {
                        outTree.Properties[k] = PropertyValue::FromString(v);
                    } else if (k.starts_with("AreaCost_")) {
                        try {
                            const size_t idx = std::stoul(k.substr(9));
                            if (idx < 64u) outTree.Properties["AreaCosts[" + std::to_string(idx) + "]"] = PropertyValue::FromFloat(std::stof(v));
                        } catch (...) {}
                    } else if (k.starts_with("AgentProfile_")) {
                        const size_t us = k.find('_', 13);
                        if (us == std::string::npos) continue;
                        const std::string idxStr = k.substr(13, us - 13);
                        const std::string field = k.substr(us + 1);
                        const std::string dstKey = "AgentProfiles[" + idxStr + "]." + field;
                        if (field == "Name") {
                            outTree.Properties[dstKey] = PropertyValue::FromString(v);
                        } else if (field == "Radius" || field == "Height" || field == "MaxClimb" ||
                                   field == "MaxSlopeDeg" || field == "CellSize" || field == "CellHeight" ||
                                   field == "MaxSimplificationError" || field == "DetailSampleDist" ||
                                   field == "DetailSampleMaxError") {
                            try { outTree.Properties[dstKey] = PropertyValue::FromFloat(std::stof(v)); } catch (...) {}
                        } else if (field == "TileSizeVoxels" || field == "MinRegionArea" || field == "MergeRegionArea") {
                            try { outTree.Properties[dstKey] = PropertyValue::FromInt(std::stoll(v)); } catch (...) {}
                        } else {
                            try { outTree.Properties[dstKey] = PropertyValue::FromUInt64(std::stoull(v)); } catch (...) {}
                        }
                    } else if (k.starts_with("SurfaceRule_")) {
                        const size_t us = k.find('_', 12);
                        if (us == std::string::npos) continue;
                        const std::string idxStr = k.substr(12, us - 12);
                        const std::string field = k.substr(us + 1);
                        const std::string dstKey = "SurfaceRules[" + idxStr + "]." + field;
                        if (field == "SurfaceTag") outTree.Properties[dstKey] = PropertyValue::FromString(v);
                        else if (field == "AreaId") { try { outTree.Properties[dstKey] = PropertyValue::FromUInt64(std::stoull(v)); } catch (...) {} }
                    }
                }
                return true;
            };

            RegisterReflectedCodec<NavMeshVolumeComponent>(codecs, std::move(desc), std::move(overrides));
        }

        // 2) NavModifierVolumeComponent (Tier 1 PureReflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "NavModifierVolumeComponent";
            desc.DisplayName = "Nav Modifier Volume";
            desc.Category = "Navigation";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<NavModifierVolumeComponent, &NavModifierVolumeComponent::Shape>("Shape", PropertyType::Enum)
                    .WithEnumNames({ "Box", "Cylinder" })
                    .WithEnumCodec(
                        [](uint64_t r) -> std::string { return (r == 1ull) ? "Cylinder" : "Box"; },
                        [](std::string_view s, uint64_t& o) -> bool { o = (s == "Cylinder" || s == "1") ? 1ull : 0ull; return true; }),
                MakeProperty<NavModifierVolumeComponent, &NavModifierVolumeComponent::HalfExtents>("HalfExtents", PropertyType::Vec3),
                MakeProperty<NavModifierVolumeComponent, &NavModifierVolumeComponent::Radius>("Radius", PropertyType::Float)
                    .WithRange(0.05f, 1000.0f, 0.1f),
                MakeProperty<NavModifierVolumeComponent, &NavModifierVolumeComponent::Height>("Height", PropertyType::Float)
                    .WithRange(0.05f, 1000.0f, 0.1f),
                MakeProperty<NavModifierVolumeComponent, &NavModifierVolumeComponent::AreaId>("AreaId", PropertyType::UInt32)
                    .WithRange(0.0f, 63.0f, 1.0f),
                MakeProperty<NavModifierVolumeComponent, &NavModifierVolumeComponent::Priority>("Priority", PropertyType::Int32),
                MakeProperty<NavModifierVolumeComponent, &NavModifierVolumeComponent::AgentTypeMask>("AgentTypeMask", PropertyType::Bitmask),
            };
            RegisterReflectedCodec<NavModifierVolumeComponent>(codecs, std::move(desc));
        }

        // 3) NavAgentComponent (Tier 1 PureReflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "NavAgentComponent";
            desc.DisplayName = "Nav Agent";
            desc.Category = "Navigation";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<NavAgentComponent, &NavAgentComponent::AgentTypeId>("AgentTypeId", PropertyType::UInt32),
                MakeProperty<NavAgentComponent, &NavAgentComponent::DriveMode>("DriveMode", PropertyType::Enum)
                    .WithEnumNames({ "TransformOnly", "CharacterControllerInput", "RootMotion" })
                    .WithEnumCodec(
                        [](uint64_t r) -> std::string {
                            if (r == 0ull) return "TransformOnly";
                            if (r == 2ull) return "RootMotion";
                            return "CharacterControllerInput";
                        },
                        [](std::string_view s, uint64_t& o) -> bool {
                            if (s == "TransformOnly" || s == "0") o = 0ull;
                            else if (s == "RootMotion" || s == "2") o = 2ull;
                            else o = 1ull;
                            return true;
                        }),
                MakeProperty<NavAgentComponent, &NavAgentComponent::Radius>("Radius", PropertyType::Float).WithRange(0.05f, 50.0f, 0.05f),
                MakeProperty<NavAgentComponent, &NavAgentComponent::Height>("Height", PropertyType::Float).WithRange(0.1f, 50.0f, 0.1f),
                MakeProperty<NavAgentComponent, &NavAgentComponent::Speed>("Speed", PropertyType::Float).WithRange(0.0f, 100.0f, 0.1f),
                MakeProperty<NavAgentComponent, &NavAgentComponent::Acceleration>("Acceleration", PropertyType::Float).WithRange(0.1f, 200.0f, 0.5f),
                MakeProperty<NavAgentComponent, &NavAgentComponent::StoppingDistance>("StoppingDistance", PropertyType::Float).WithRange(0.01f, 50.0f, 0.05f),
                MakeProperty<NavAgentComponent, &NavAgentComponent::AutoBrake>("AutoBrake", PropertyType::Bool),
                MakeProperty<NavAgentComponent, &NavAgentComponent::YieldToPawnInput>("YieldToPawnInput", PropertyType::Bool),
                MakeProperty<NavAgentComponent, &NavAgentComponent::RepathDeviationThreshold>("RepathDeviationThreshold", PropertyType::Float).WithRange(0.05f, 20.0f, 0.05f),
                MakeProperty<NavAgentComponent, &NavAgentComponent::ObstacleAvoidanceQuality>("ObstacleAvoidanceQuality", PropertyType::UInt32).WithRange(0.0f, 7.0f, 1.0f),
                MakeProperty<NavAgentComponent, &NavAgentComponent::SeparationWeight>("SeparationWeight", PropertyType::Float).WithRange(0.0f, 16.0f, 0.1f),
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComp) {
                auto& a = *static_cast<NavAgentComponent*>(dstComp);
                a.HasDestination = false;
                a.Destination = glm::vec3{0.0f};
                a.CrowdHandle = Navigation::kInvalidCrowdAgentHandle;
                a.DormantDetached = false;
                a.LastRepathTick = 0;
                a.LastState = {};
                a.WasOnOffMeshLink = false;
                a.PathCompleteEmitted = false;
                a.PathFailedEmitted = false;
            };
            RegisterReflectedCodec<NavAgentComponent>(codecs, std::move(desc));
        }

        // 4) NavObstacleComponent (Tier 1 PureReflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "NavObstacleComponent";
            desc.DisplayName = "Nav Obstacle";
            desc.Category = "Navigation";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<NavObstacleComponent, &NavObstacleComponent::Shape>("Shape", PropertyType::Enum)
                    .WithEnumNames({ "Cylinder", "OrientedBox" })
                    .WithEnumCodec(
                        [](uint64_t r) -> std::string { return (r == 1ull) ? "OrientedBox" : "Cylinder"; },
                        [](std::string_view s, uint64_t& o) -> bool { o = (s == "OrientedBox" || s == "1") ? 1ull : 0ull; return true; }),
                MakeProperty<NavObstacleComponent, &NavObstacleComponent::HalfExtents>("HalfExtents", PropertyType::Vec3),
                MakeProperty<NavObstacleComponent, &NavObstacleComponent::Radius>("Radius", PropertyType::Float).WithRange(0.05f, 100.0f, 0.05f),
                MakeProperty<NavObstacleComponent, &NavObstacleComponent::Height>("Height", PropertyType::Float).WithRange(0.05f, 100.0f, 0.05f),
                MakeProperty<NavObstacleComponent, &NavObstacleComponent::CarveEnabled>("CarveEnabled", PropertyType::Bool),
                MakeProperty<NavObstacleComponent, &NavObstacleComponent::MoveThreshold>("MoveThreshold", PropertyType::Float).WithRange(0.0f, 10.0f, 0.05f),
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComp) {
                auto& o = *static_cast<NavObstacleComponent*>(dstComp);
                o.LastSyncedPos = glm::vec3{0.0f};
                o.LastSyncedYaw = 0.0f;
                o.RegisteredInWorld = false;
            };
            RegisterReflectedCodec<NavObstacleComponent>(codecs, std::move(desc));
        }

        // 5) NavLinkComponent (Tier 1 PureReflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "NavLinkComponent";
            desc.DisplayName = "Nav Off-Mesh Link";
            desc.Category = "Navigation";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<NavLinkComponent, &NavLinkComponent::StartOffset>("StartOffset", PropertyType::Vec3),
                MakeProperty<NavLinkComponent, &NavLinkComponent::EndOffset>("EndOffset", PropertyType::Vec3),
                MakeProperty<NavLinkComponent, &NavLinkComponent::Radius>("Radius", PropertyType::Float).WithRange(0.05f, 50.0f, 0.05f),
                MakeProperty<NavLinkComponent, &NavLinkComponent::Bidirectional>("Bidirectional", PropertyType::Bool),
                MakeProperty<NavLinkComponent, &NavLinkComponent::AreaId>("AreaId", PropertyType::UInt32).WithRange(0.0f, 63.0f, 1.0f),
                MakeProperty<NavLinkComponent, &NavLinkComponent::UserId>("UserId", PropertyType::UInt32),
                MakeProperty<NavLinkComponent, &NavLinkComponent::AgentTypeMask>("AgentTypeMask", PropertyType::Bitmask),
            };
            RegisterReflectedCodec<NavLinkComponent>(codecs, std::move(desc));
        }

        // GlobalWindComponent (Tier 1 PureReflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "GlobalWindComponent";
            desc.DisplayName = "Global Wind";
            desc.Category = "Environment";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<GlobalWindComponent, &GlobalWindComponent::Direction>("Direction", PropertyType::Vec3),
                MakeProperty<GlobalWindComponent, &GlobalWindComponent::BaseSpeed>("BaseSpeed", PropertyType::Float)
                    .WithRange(0.0f, 100.0f, 0.1f),
                MakeProperty<GlobalWindComponent, &GlobalWindComponent::TurbulenceStrength>("TurbulenceStrength", PropertyType::Float)
                    .WithRange(0.0f, 50.0f, 0.05f),
                MakeProperty<GlobalWindComponent, &GlobalWindComponent::TurbulenceFrequency>("TurbulenceFrequency", PropertyType::Float)
                    .WithRange(0.0f, 20.0f, 0.05f),
                MakeProperty<GlobalWindComponent, &GlobalWindComponent::GustStrength>("GustStrength", PropertyType::Float)
                    .WithRange(0.0f, 50.0f, 0.05f),
                MakeProperty<GlobalWindComponent, &GlobalWindComponent::GustFrequency>("GustFrequency", PropertyType::Float)
                    .WithRange(0.0f, 20.0f, 0.05f),
                MakeProperty<GlobalWindComponent, &GlobalWindComponent::Enabled>("Enabled", PropertyType::Bool),
            };
            RegisterReflectedCodec<GlobalWindComponent>(codecs, std::move(desc));
        }

        // WindZoneComponent (Tier 1 PureReflected)
        {
            TypeDescriptor desc;
            desc.TypeName = "WindZoneComponent";
            desc.DisplayName = "Wind Zone";
            desc.Category = "Environment";
            desc.Tier = ReflectionTier::PureReflected;
            desc.Properties = {
                MakeProperty<WindZoneComponent, &WindZoneComponent::Shape>("Shape", PropertyType::Enum)
                    .WithEnumNames({ "Directional", "Spherical", "Box" })
                    .WithEnumCodec(
                        [](uint64_t r) -> std::string {
                            if (r == 0ull) return "Directional";
                            if (r == 2ull) return "Box";
                            return "Spherical";
                        },
                        [](std::string_view s, uint64_t& o) -> bool {
                            if (s == "Directional" || s == "0") o = 0ull;
                            else if (s == "Box" || s == "2") o = 2ull;
                            else o = 1ull;
                            return true;
                        }),
                MakeProperty<WindZoneComponent, &WindZoneComponent::Mode>("Mode", PropertyType::Enum)
                    .WithEnumNames({ "Additive", "Override", "Vortex" })
                    .WithEnumCodec(
                        [](uint64_t r) -> std::string {
                            if (r == 1ull) return "Override";
                            if (r == 2ull) return "Vortex";
                            return "Additive";
                        },
                        [](std::string_view s, uint64_t& o) -> bool {
                            if (s == "Override" || s == "1") o = 1ull;
                            else if (s == "Vortex" || s == "2") o = 2ull;
                            else o = 0ull;
                            return true;
                        }),
                MakeProperty<WindZoneComponent, &WindZoneComponent::Falloff>("Falloff", PropertyType::Enum)
                    .WithEnumNames({ "None", "Linear", "InverseSquare" })
                    .WithEnumCodec(
                        [](uint64_t r) -> std::string {
                            if (r == 0ull) return "None";
                            if (r == 2ull) return "InverseSquare";
                            return "Linear";
                        },
                        [](std::string_view s, uint64_t& o) -> bool {
                            if (s == "None" || s == "0") o = 0ull;
                            else if (s == "InverseSquare" || s == "2") o = 2ull;
                            else o = 1ull;
                            return true;
                        }),
                MakeProperty<WindZoneComponent, &WindZoneComponent::Direction>("Direction", PropertyType::Vec3),
                MakeProperty<WindZoneComponent, &WindZoneComponent::Strength>("Strength", PropertyType::Float)
                    .WithRange(0.0f, 100.0f, 0.1f),
                MakeProperty<WindZoneComponent, &WindZoneComponent::Radius>("Radius", PropertyType::Float)
                    .WithRange(0.1f, 500.0f, 0.25f),
                MakeProperty<WindZoneComponent, &WindZoneComponent::HalfExtents>("HalfExtents", PropertyType::Vec3),
                MakeProperty<WindZoneComponent, &WindZoneComponent::Turbulence>("Turbulence", PropertyType::Float)
                    .WithRange(0.0f, 50.0f, 0.05f),
                MakeProperty<WindZoneComponent, &WindZoneComponent::GustFrequency>("GustFrequency", PropertyType::Float)
                    .WithRange(0.0f, 20.0f, 0.05f),
                MakeProperty<WindZoneComponent, &WindZoneComponent::GustAmplitude>("GustAmplitude", PropertyType::Float)
                    .WithRange(0.0f, 10.0f, 0.05f),
                MakeProperty<WindZoneComponent, &WindZoneComponent::Priority>("Priority", PropertyType::Int32),
                MakeProperty<WindZoneComponent, &WindZoneComponent::AffectLayerMask>("AffectLayerMask", PropertyType::Bitmask),
                MakeProperty<WindZoneComponent, &WindZoneComponent::Enabled>("Enabled", PropertyType::Bool),
            };
            RegisterReflectedCodec<WindZoneComponent>(codecs, std::move(desc));
        }

        SceneAnimationDetail::RegisterAnimationWave1ComponentCodecs(codecs);
    }

} // namespace Kite
