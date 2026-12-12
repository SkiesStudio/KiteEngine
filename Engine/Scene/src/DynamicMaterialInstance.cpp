#include <Kite/DynamicMaterialInstance.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/Path.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <memory>
#include <string>

namespace Kite {
    namespace {

        std::atomic<uint64_t> g_NextDynamicMaterialInstanceId{ 1ull };

        std::string ToLowerAscii(std::string_view s) {
            std::string out(s);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        bool IsFiniteVec4(const glm::vec4& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
        }

        bool ApplyFlatScalar(MaterialComponent& comp, std::string_view name, float value) {
            const std::string key = ToLowerAscii(name);
            if (key == "roughness") {
                comp.Roughness = MaterialParameterBounds::ClampFinite(
                    value, 0.0f, MaterialParameterBounds::MaxRoughness, MaterialParameterBounds::DefaultRoughness);
            } else if (key == "metallic") {
                comp.Metallic = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinMetallic, MaterialParameterBounds::MaxMetallic,
                    MaterialParameterBounds::DefaultMetallic);
            } else if (key == "ao" || key == "aostrength") {
                comp.AOStrength = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinAO, MaterialParameterBounds::MaxAO, MaterialParameterBounds::DefaultAO);
            } else if (key == "normalstrength") {
                comp.NormalStrength = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinNormalStrength, MaterialParameterBounds::MaxNormalStrength,
                    MaterialParameterBounds::DefaultNormalStrength);
            } else if (key == "emissionintensity") {
                comp.EmissionIntensity = MaterialParameterBounds::ClampMinFinite(
                    value, MaterialParameterBounds::MinEmissionIntensity, 0.0f);
            } else if (key == "heightscale") {
                comp.HeightScale = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinHeightScale, MaterialParameterBounds::MaxHeightScale,
                    MaterialParameterBounds::DefaultHeightScale);
            } else if (key == "displacementmagnitude") {
                comp.DisplacementMagnitude = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinDisplacementMagnitude, MaterialParameterBounds::MaxDisplacementMagnitude,
                    MaterialParameterBounds::DefaultDisplacementMagnitude);
            } else if (key == "displacementcenter") {
                comp.DisplacementCenter = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinDisplacementCenter, MaterialParameterBounds::MaxDisplacementCenter,
                    MaterialParameterBounds::DefaultDisplacementCenter);
            } else if (key == "specular") {
                comp.Specular = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinSpecular, MaterialParameterBounds::MaxSpecular,
                    MaterialParameterBounds::DefaultSpecular);
            } else if (key == "microshadowstrength") {
                comp.MicroShadowStrength = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinMicroShadowStrength, MaterialParameterBounds::MaxMicroShadowStrength,
                    MaterialParameterBounds::DefaultMicroShadowStrength);
            } else if (key == "specularaastrength") {
                comp.SpecularAAStrength = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinSpecularAAStrength, MaterialParameterBounds::MaxSpecularAAStrength,
                    MaterialParameterBounds::DefaultSpecularAAStrength);
            } else if (key == "clearcoatstrength") {
                comp.ClearcoatStrength = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinClearcoatStrength, MaterialParameterBounds::MaxClearcoatStrength, 0.0f);
            } else if (key == "clearcoatroughness") {
                comp.ClearcoatRoughness = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinClearcoatRoughness, MaterialParameterBounds::MaxClearcoatRoughness,
                    MaterialParameterBounds::DefaultClearcoatRoughness);
            } else if (key == "anisotropystrength") {
                comp.AnisotropyStrength = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinAnisotropyStrength, MaterialParameterBounds::MaxAnisotropyStrength, 0.0f);
            } else if (key == "anisotropyrotation") {
                comp.AnisotropyRotation = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinAnisotropyRotation, MaterialParameterBounds::MaxAnisotropyRotation, 0.0f);
            } else if (key == "alphacutoff") {
                comp.AlphaCutoff = MaterialParameterBounds::ClampFinite(
                    value, MaterialParameterBounds::MinAlphaCutoff, MaterialParameterBounds::MaxAlphaCutoff,
                    MaterialParameterBounds::DefaultAlphaCutoff);
            } else {
                return false;
            }
            comp.SyncToRHI();
            return true;
        }

        bool ApplyFlatVector(MaterialComponent& comp, std::string_view name, const glm::vec4& value) {
            const std::string key = ToLowerAscii(name);
            if (key == "albedocolor" || key == "basecolor" || key == "color") {
                comp.AlbedoColor = MaterialParameterBounds::SanitizeAlbedo(value);
            } else if (key == "emissioncolor") {
                comp.EmissionColor = MaterialParameterBounds::ClampMinVec3(glm::vec3(value), 0.0f);
            } else if (key == "uvscale" || key == "uvtiling") {
                comp.UVScale = MaterialParameterBounds::SanitizeVec2(glm::vec2(value.x, value.y), glm::vec2(1.0f));
            } else if (key == "uvoffset") {
                comp.UVOffset = MaterialParameterBounds::SanitizeVec2(glm::vec2(value.x, value.y), glm::vec2(0.0f));
            } else if (key == "sheencolor") {
                comp.SheenColor = MaterialParameterBounds::ClampVec3(glm::vec3(value), 0.0f, 1.0f, glm::vec3(1.0f));
            } else if (key == "subsurfacecolor") {
                comp.SubsurfaceColor = MaterialParameterBounds::ClampVec3(glm::vec3(value), 0.0f, 1.0f, glm::vec3(1.0f, 0.8f, 0.7f));
            } else if (key == "absorptioncolor") {
                comp.AbsorptionColor = MaterialParameterBounds::ClampMinVec3(glm::vec3(value), 0.0f);
            } else if (key == "refractiontint") {
                comp.RefractionTint = MaterialParameterBounds::ClampVec3(glm::vec3(value), 0.0f, 1.0f, glm::vec3(1.0f));
            } else {
                return false;
            }
            comp.SyncToRHI();
            return true;
        }

        bool ApplyFlatTexture(MaterialComponent& comp, std::string_view name, std::string_view vfsPath) {
            const std::string key = ToLowerAscii(name);
            const std::string path(vfsPath);
            const bool enabled = !path.empty();
            if (key == "albedomap" || key == "albedo") {
                comp.AlbedoPath = path;
                comp.UseAlbedoMap = enabled;
            } else if (key == "normalmap" || key == "normal") {
                comp.NormalPath = path;
                comp.UseNormalMap = enabled;
            } else if (key == "ormmap" || key == "orm") {
                comp.ORMPath = path;
                comp.UseORMMap = enabled;
                if (enabled) {
                    comp.TextureMode = TextureMode::PackedORM;
                }
            } else if (key == "roughnessmap" || key == "roughness") {
                comp.RoughnessPath = path;
                comp.UseRoughnessMap = enabled;
            } else if (key == "metallicmap" || key == "metallic") {
                comp.MetallicPath = path;
                comp.UseMetallicMap = enabled;
            } else if (key == "aomap" || key == "ao") {
                comp.AOPath = path;
                comp.UseAOMap = enabled;
            } else if (key == "emissivemap" || key == "emissive") {
                comp.EmissivePath = path;
                comp.UseEmissiveMap = enabled;
            } else if (key == "heightmap" || key == "height") {
                comp.HeightPath = path;
                comp.UseHeightMap = enabled;
            } else {
                return false;
            }
            comp.SyncToRHI();
            return true;
        }

    } // namespace

    DynamicMaterialInstance DynamicMaterialInstance::Create(Entity entity, uint32_t slot) {
        if (!entity || slot != 0u) {
            return {};
        }
        auto* sceneData = entity.GetSceneData();
        if (!sceneData || !sceneData->CanMutate()) {
            return {};
        }
        if (!entity.HasComponent<MaterialComponent>()) {
            entity.AddComponent<MaterialComponent>();
        }
        auto& comp = entity.GetComponent<MaterialComponent>();
        if (!comp.UseMaterialGraph && !comp.AssetPath.empty()) {
            if (BuiltinMasterMaterials::FindBuiltin(comp.AssetPath) != nullptr) {
                comp.UseMaterialGraph = true;
            } else {
                const auto resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(comp.AssetPath));
                const MaterialAssetFormat fmt = MaterialGraphSession::InspectMaterialAssetFile(resolvedPath);
                if (fmt == MaterialAssetFormat::Graph || fmt == MaterialAssetFormat::Instance) {
                    comp.UseMaterialGraph = true;
                }
            }
        }
        if (!comp.UseMaterialGraph && !comp.IsDynamicMaterialInstance) {
            if (comp.MaterialAsset) {
                comp.SyncFromAsset();
            } else if (!comp.AssetPath.empty()) {
                const auto resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(comp.AssetPath));
                auto tmpMat = std::make_shared<Material>();
                if (tmpMat->Load(resolvedPath, false)) {
                    comp.MaterialAsset = tmpMat;
                    comp.SyncFromAsset();
                }
            }
            // Detach shared Material asset so entity mutations stay isolated.
            comp.MaterialAsset.reset();
            comp.MaterialHandle = 0;
            comp.SyncToRHI();
        }
        comp.IsDynamicMaterialInstance = true;
        if (comp.DynamicInstanceId == 0ull) {
            comp.DynamicInstanceId = g_NextDynamicMaterialInstanceId.fetch_add(1ull, std::memory_order_relaxed);
        }

        DynamicMaterialInstance instance;
        instance.m_Entity = entity;
        instance.m_Slot = slot;
        return instance;
    }

    bool DynamicMaterialInstance::IsValid() const {
        return m_Slot == 0u && static_cast<bool>(m_Entity) &&
               m_Entity.HasComponent<MaterialComponent>() &&
               m_Entity.GetComponent<MaterialComponent>().IsDynamicMaterialInstance;
    }

    bool DynamicMaterialInstance::SetScalar(std::string_view name, float value) {
        if (name.empty() || !std::isfinite(value) || !IsValid()) {
            return false;
        }
        auto& comp = m_Entity.GetComponent<MaterialComponent>();
        if (comp.UseMaterialGraph) {
            comp.GraphInstance.Overrides[std::string(name)] = MaterialValue{ MaterialValueType::Float, { value } };
            return true;
        }
        return ApplyFlatScalar(comp, name, value);
    }

    bool DynamicMaterialInstance::SetVector(std::string_view name, const glm::vec4& value) {
        if (name.empty() || !IsFiniteVec4(value) || !IsValid()) {
            return false;
        }
        auto& comp = m_Entity.GetComponent<MaterialComponent>();
        if (comp.UseMaterialGraph) {
            auto it = comp.GraphInstance.Overrides.find(name);
            if (it != comp.GraphInstance.Overrides.end()) {
                const MaterialValueType existingType = it->second.Type;
                if (existingType == MaterialValueType::Float) {
                    it->second.Components = { value.x };
                    return true;
                }
                if (existingType == MaterialValueType::Float2) {
                    it->second.Components = { value.x, value.y };
                    return true;
                }
                if (existingType == MaterialValueType::Float3) {
                    it->second.Components = { value.x, value.y, value.z };
                    return true;
                }
            }
            comp.GraphInstance.Overrides[std::string(name)] = MaterialValue{
                MaterialValueType::Float4, { value.x, value.y, value.z, value.w }
            };
            return true;
        }
        return ApplyFlatVector(comp, name, value);
    }

    bool DynamicMaterialInstance::SetTexture(std::string_view name, std::string_view vfsPath) {
        if (name.empty() || !IsValid()) {
            return false;
        }
        auto& comp = m_Entity.GetComponent<MaterialComponent>();
        if (comp.UseMaterialGraph) {
            if (vfsPath.empty()) {
                comp.GraphInstance.TextureOverrides.erase(std::string(name));
            } else {
                comp.GraphInstance.TextureOverrides[std::string(name)] = std::string(vfsPath);
            }
            return true;
        }
        return ApplyFlatTexture(comp, name, vfsPath);
    }

    bool DynamicMaterialInstance::ResetOverrides() {
        if (!IsValid()) {
            return false;
        }
        auto& comp = m_Entity.GetComponent<MaterialComponent>();
        if (comp.UseMaterialGraph) {
            comp.ResetGraphOverridesToDefault();
            return true;
        }
        if (!comp.AssetPath.empty()) {
            const auto resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(comp.AssetPath));
            auto tmpMat = std::make_shared<Material>();
            if (tmpMat->Load(resolvedPath, false)) {
                comp.MaterialAsset = tmpMat;
                comp.SyncFromAsset();
                comp.MaterialAsset.reset();
            }
        }
        comp.SyncToRHI();
        return true;
    }

} // namespace Kite
