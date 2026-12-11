#include <Kite/Material.hpp>
#include <Kite/ShaderPropertyPersistence.hpp>
#include <Kite/Log.hpp>

namespace Kite {

    Material::Material(const std::string& name, UUID handle)
        : m_Handle(handle), m_Name(name) {
    }

    void Material::SetAlbedoPath(const std::string& path) {
        m_AlbedoPath = path;
        m_UseAlbedoMap = !path.empty();
    }

    void Material::ClearAlbedoTexture() {
        m_AlbedoPath.clear();
        m_UseAlbedoMap = false;
    }

    void Material::SetNormalPath(const std::string& path) {
        m_NormalPath = path;
        m_UseNormalMap = !path.empty();
    }

    void Material::ClearNormalTexture() {
        m_NormalPath.clear();
        m_UseNormalMap = false;
    }

    void Material::SetRoughnessPath(const std::string& path) {
        m_RoughnessPath = path;
        m_UseRoughnessMap = !path.empty();
    }

    void Material::ClearRoughnessTexture() {
        m_RoughnessPath.clear();
        m_UseRoughnessMap = false;
    }

    void Material::SetMetallicPath(const std::string& path) {
        m_MetallicPath = path;
        m_UseMetallicMap = !path.empty();
    }

    void Material::ClearMetallicTexture() {
        m_MetallicPath.clear();
        m_UseMetallicMap = false;
    }

    void Material::SetAOPath(const std::string& path) {
        m_AOPath = path;
        m_UseAOMap = !path.empty();
    }

    void Material::ClearAOTexture() {
        m_AOPath.clear();
        m_UseAOMap = false;
    }

    void Material::SetEmissivePath(const std::string& path) {
        m_EmissivePath = path;
        m_UseEmissiveMap = !path.empty();
    }

    void Material::ClearEmissiveTexture() {
        m_EmissivePath.clear();
        m_UseEmissiveMap = false;
    }

    void Material::SetORMPath(const std::string& path) {
        m_ORMPath = path;
        m_UseORMMap = !path.empty();
    }

    void Material::ClearORMTexture() {
        m_ORMPath.clear();
        m_UseORMMap = false;
    }

    void Material::SetHeightPath(const std::string& path) {
        m_HeightPath = path;
        m_UseHeightMap = !path.empty();
    }

    void Material::ClearHeightTexture() {
        m_HeightPath.clear();
        m_UseHeightMap = false;
    }

    void Material::ResetTextures() {
        m_AnisotropyFlowPath.clear(); m_UseAnisotropyFlowMap = false;
        m_DetailNormalPath.clear(); m_UseDetailNormalMap = false;
        m_DetailMaskPath.clear(); m_UseDetailMaskMap = false;
        m_ClearcoatPath.clear(); m_UseClearcoatMap = false;
        ClearAlbedoTexture();
        ClearNormalTexture();
        ClearRoughnessTexture();
        ClearMetallicTexture();
        ClearAOTexture();
        ClearEmissiveTexture();
        ClearORMTexture();
        ClearHeightTexture();
        m_TextureMode = TextureMode::SeparateMaps;
        m_ReliefMode = MaterialReliefMode::None;
        m_DisplacementMagnitude = MaterialParameterBounds::DefaultDisplacementMagnitude;
        m_PackORMHeightInAlpha = false;
        m_ClearcoatStrength = 0.0f;
        m_ClearcoatRoughness = 0.04f;
        m_AnisotropyStrength = 0.0f;
        m_AnisotropyRotation = 0.0f;
        m_SurfaceType = SurfaceType::Opaque;
        m_CullMode = CullMode::Back;
        m_AlphaCutoff = 0.5f;
        m_DepthWrite = true;
        m_UVOffset = glm::vec2(0.0f);
    }

    void Material::ResetToDefault() {
        const auto name = m_Name;
        const auto handle = m_Handle;
        const auto filePath = m_FilePath;
        *this = Material(name, handle);
        m_FilePath = filePath;
    }

    void Material::SetPresetCarPaintRed() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.85f, 0.06f, 0.08f, 1.0f);
        m_Roughness = 0.15f;
        m_Metallic = 0.0f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
        m_ClearcoatStrength = 1.0f;
        m_ClearcoatRoughness = 0.03f;
    }

    void Material::SetPresetCarPaintBlue() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.08f, 0.28f, 0.65f, 1.0f);
        m_Roughness = 0.22f;
        m_Metallic = 0.75f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
        m_ClearcoatStrength = 1.0f;
        m_ClearcoatRoughness = 0.03f;
    }

    void Material::SetPresetCarPaintSilver() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.92f, 0.93f, 0.96f, 1.0f);
        m_Roughness = 0.14f;
        m_Metallic = 0.92f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
        m_ClearcoatStrength = 1.0f;
        m_ClearcoatRoughness = 0.03f;
    }

    void Material::SetPresetChrome() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.95f, 0.95f, 0.95f, 1.0f);
        m_Roughness = 0.04f;
        m_Metallic = 1.0f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
    }

    void Material::SetPresetGold() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(1.00f, 0.77f, 0.34f, 1.0f);
        m_Roughness = 0.18f;
        m_Metallic = 1.0f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
    }

    void Material::SetPresetCopper() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.96f, 0.64f, 0.54f, 1.0f);
        m_Roughness = 0.35f;
        m_Metallic = 0.95f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
    }

    void Material::SetPresetRubber() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.07f, 0.07f, 0.07f, 1.0f);
        m_Roughness = 0.85f;
        m_Metallic = 0.0f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
    }

    void Material::SetPresetAluminum() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.91f, 0.92f, 0.92f, 1.0f);
        m_Roughness = 0.25f;
        m_Metallic = 0.90f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
    }

    void Material::SetPresetObsidian() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.12f, 0.12f, 0.14f, 1.0f);
        m_Roughness = 0.08f;
        m_Metallic = 0.05f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
    }

    void Material::SetPresetPlastic() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.80f, 0.80f, 0.80f, 1.0f);
        m_Roughness = 0.40f;
        m_Metallic = 0.00f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
    }

    void Material::SetPresetCastIron() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.25f, 0.25f, 0.26f, 1.0f);
        m_Roughness = 0.70f;
        m_Metallic = 0.85f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
    }

    void Material::SetPresetHeadlightLED() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
        m_Roughness = 0.05f;
        m_Metallic = 0.0f;
        m_EmissionColor = glm::vec3(1.0f, 0.95f, 0.85f);
        m_EmissionIntensity = 15.0f;
    }

    void Material::SetPresetTaillightLED() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.85f, 0.05f, 0.05f, 1.0f);
        m_Roughness = 0.10f;
        m_Metallic = 0.0f;
        m_EmissionColor = glm::vec3(1.0f, 0.05f, 0.05f);
        m_EmissionIntensity = 12.0f;
        m_SurfaceType = SurfaceType::Additive;
        m_DepthWrite = false;
    }

    void Material::SetPresetGlass() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.92f, 0.96f, 1.0f, 0.35f);
        m_Roughness = 0.04f;
        m_Metallic = 0.0f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
        m_SurfaceType = SurfaceType::Transparent;
        m_CullMode = CullMode::None;
        m_DepthWrite = false;
    }

    void Material::SetPresetFoliage() {
        ResetTextures();
        m_AlbedoColor = glm::vec4(0.20f, 0.65f, 0.15f, 1.0f);
        m_Roughness = 0.60f;
        m_Metallic = 0.0f;
        m_EmissionColor = glm::vec3(0.0f);
        m_EmissionIntensity = 0.0f;
        m_SurfaceType = SurfaceType::Cutout;
        m_CullMode = CullMode::None;
        m_AlphaCutoff = 0.5f;
        m_DepthWrite = true;
    }

    std::shared_ptr<Material> Material::Create(const std::string& name, UUID handle) {
        return std::make_shared<Material>(name, handle);
    }

    void Material::SetCustomFloat(const std::string& name, float value) {
        for (auto& prop : m_CustomProperties) {
            if (prop.Desc.Name == name) {
                prop.FloatVal = value;
                return;
            }
        }
        ShaderPropertyInstance inst;
        inst.Desc.Name = name;
        inst.Desc.DisplayName = ShaderPropertyParser::FormatDisplayName(name);
        inst.Desc.Type = ShaderPropertyType::Float;
        inst.FloatVal = value;
        m_CustomProperties.push_back(inst);
    }

    float Material::GetCustomFloat(const std::string& name, float defaultVal) const {
        for (const auto& prop : m_CustomProperties) {
            if (prop.Desc.Name == name) return prop.FloatVal;
        }
        return defaultVal;
    }

    void Material::SetCustomVec4(const std::string& name, const glm::vec4& value) {
        for (auto& prop : m_CustomProperties) {
            if (prop.Desc.Name == name) {
                prop.Vec4Val = value;
                return;
            }
        }
        ShaderPropertyInstance inst;
        inst.Desc.Name = name;
        inst.Desc.DisplayName = ShaderPropertyParser::FormatDisplayName(name);
        inst.Desc.Type = ShaderPropertyType::Color;
        inst.Vec4Val = value;
        m_CustomProperties.push_back(inst);
    }

    glm::vec4 Material::GetCustomVec4(const std::string& name, const glm::vec4& defaultVal) const {
        for (const auto& prop : m_CustomProperties) {
            if (prop.Desc.Name == name) return prop.Vec4Val;
        }
        return defaultVal;
    }

    void Material::SetCustomTexture(const std::string& name, const std::string& path) {
        for (auto& prop : m_CustomProperties) {
            if (prop.Desc.Name == name) {
                prop.TexturePath = path;
                return;
            }
        }
        ShaderPropertyInstance inst;
        inst.Desc.Name = name;
        inst.Desc.DisplayName = ShaderPropertyParser::FormatDisplayName(name);
        inst.Desc.Type = ShaderPropertyType::Texture2D;
        inst.TexturePath = path;
        m_CustomProperties.push_back(inst);
    }

    std::string Material::GetCustomTexture(const std::string& name) const {
        for (const auto& prop : m_CustomProperties) {
            if (prop.Desc.Name == name) return prop.TexturePath;
        }
        return "";
    }

}
