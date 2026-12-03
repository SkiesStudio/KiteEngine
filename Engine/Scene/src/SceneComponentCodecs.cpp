#include "SceneCodecUserContext.hpp"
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
                MakeProperty<MeshInstance3D, &MeshInstance3D::DecalReceiverMask>("DecalReceiverMask", PropertyType::Bitmask)
            };
            RegisterReflectedCodec<MeshInstance3D>(codecs, std::move(desc));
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
                    .WithRange(0.5f, 4.0f, 0.05f)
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
                    .WithRange(0.1f, 8.0f, 0.05f)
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
                    kDefaultPropertyFlags | PropertyFlags::AngleDegrees).WithRange(0.5f, 89.5f, 0.5f)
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
                MakeProperty<DecalVolumeComponent, &DecalVolumeComponent::RoughnessOverride>("RoughnessOverride", PropertyType::Float)
                    .WithRange(0.0f, 1.0f, 0.01f),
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
                MakeProperty<RectLightComponent, &RectLightComponent::ShadowPolicy>("ShadowPolicy", PropertyType::Int32),
                MakeProperty<RectLightComponent, &RectLightComponent::Color>("Color", PropertyType::Color3),
                MakeProperty<RectLightComponent, &RectLightComponent::Intensity>("Intensity", PropertyType::Float)
                    .WithRange(0.0f, 1000.0f, 0.1f),
                MakeProperty<RectLightComponent, &RectLightComponent::Width>("Width", PropertyType::Float)
                    .WithRange(0.01f, 200.0f, 0.05f),
                MakeProperty<RectLightComponent, &RectLightComponent::Height>("Height", PropertyType::Float)
                    .WithRange(0.01f, 200.0f, 0.05f),
                MakeProperty<RectLightComponent, &RectLightComponent::Range>("Range", PropertyType::Float)
                    .WithRange(0.0f, 500.0f, 0.25f),
                MakeProperty<RectLightComponent, &RectLightComponent::TwoSided>("TwoSided", PropertyType::Bool)
            };
            desc.PostDeserializeClampFn = [](void* component) {
                auto& c = *static_cast<RectLightComponent*>(component);
                c.ShadowPolicy = AreaLightShadowPolicy::UnshadowedAnalyticLTC;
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
                    .WithRange(0.0f, 2.0f, 0.01f)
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
                    .WithRange(0.0f, 1.0f, 1.0f),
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
                MakeProperty<SkyboxComponent, &SkyboxComponent::HemisphereAmbient>("HemisphereAmbient", PropertyType::Bool)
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
                MakeProperty<AudioSourceComponent, &AudioSourceComponent::OcclusionLayerMask>("OcclusionLayerMask", PropertyType::Bitmask)
            };
            desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComponent) {
                auto& dst = *static_cast<AudioSourceComponent*>(dstComponent);
                dst.IsOccluded = false;
                dst.CurrentOcclusionFactor = 1.0f;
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
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::Visible>("Visible", PropertyType::Bool),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::ReceiveDecals>("ReceiveDecals", PropertyType::Bool),
                MakeProperty<SkeletalMeshComponent, &SkeletalMeshComponent::DecalReceiverMask>("DecalReceiverMask", PropertyType::Bitmask)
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
                for (const auto& [path, val] : tree.Properties) {
                    if (path.starts_with("MaterialOverrides.")) {
                        const std::string slotId = path.substr(18);
                        if (!slotId.empty() && !val.AsString().empty()) {
                            smc.MaterialOverrides[slotId] = val.AsString();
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
                out << "      Visible: " << (src->Visible ? "true" : "false") << "\n";
                out << "      ReceiveDecals: " << (src->ReceiveDecals ? "true" : "false") << "\n";
                out << "      DecalReceiverMask: " << src->DecalReceiverMask << "\n";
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
