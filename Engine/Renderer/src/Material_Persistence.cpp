#include <Kite/Material.hpp>
#include <Kite/ShaderPropertyPersistence.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/BlockText.hpp>
#include <Kite/Log.hpp>
#include <algorithm>
#include <cstdio>
#include <sstream>

namespace Kite {

    static std::string Trim(const std::string& str) {
        size_t first = str.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return "";
        size_t last = str.find_last_not_of(" \t\r\n");
        return str.substr(first, (last - first + 1));
    }

    static std::string Unquote(std::string val) {
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
            return val.substr(1, val.size() - 2);
        }
        return val;
    }

    bool Material::Save(const std::filesystem::path& filepath) const {
        std::string extension = filepath.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (FileSystem::Exists(filepath)) {
            const auto previous = FileSystem::ReadTextFile(filepath);
            if ((extension == ".kiteasset" || extension.empty() || previous.find("Material {") != std::string::npos || previous.find("Material{") != std::string::npos) &&
                !BlockText::IsUnversionedFlatDocument(previous, "Material")) {
                return false;
            }
        }
        std::ostringstream fout;
        bool pathsValid = true;
        auto reference = [&](const std::string& path) {
            std::string relative;
            pathsValid = FileSystem::MakeAssetReference(path, relative) && pathsValid;
            return relative;
        };
        auto persist = [&] {
            if (!pathsValid) return false;
            if (!FileSystem::WriteIdentifiedTextFile(filepath, fout.str(), nullptr, uint64_t(m_Handle))) return false;
            uint64_t stored = 0;
            if (FileSystem::ReadFileIdentity(filepath, stored)) m_Handle = UUID(stored);
            return true;
        };
        if (extension == ".kiteasset" || extension.empty()) {
            fout << "Material {\n";
            fout << "    name: \"" << m_Name << "\"\n";
            fout << "    shader: \"ForwardPBR\"\n";
            fout << "    useCustomShader: " << (m_UseCustomShader ? "true" : "false") << "\n";
            if (!m_CustomShaderPath.empty()) {
                fout << "    customShaderPath: \"" << reference(m_CustomShaderPath) << "\"\n";
            }
            fout << "\n";
            fout << "    // Texture Packing Mode\n";
            fout << "    textureMode: \"" << TextureModeToString(m_TextureMode) << "\"\n";
            if (!m_ORMPath.empty()) {
                fout << "    ormMap: \"" << reference(m_ORMPath) << "\"\n";
            }

            fout << "    // Surface Options\n";
            fout << "    surfaceType: \"" << SurfaceTypeToString(m_SurfaceType) << "\"\n";
            fout << "    cullMode: \"" << CullModeToString(m_CullMode) << "\"\n";
            fout << "    alphaCutoff: " << m_AlphaCutoff << "\n";
            fout << "    depthWrite: " << (m_DepthWrite ? "true" : "false") << "\n";
            fout << "    specularHighlights: " << (m_EnableSpecularHighlights ? "true" : "false") << "\n";
            fout << "    environmentReflections: " << (m_EnableEnvironmentReflections ? "true" : "false") << "\n";
            fout << "    renderQueue: " << m_RenderQueue << "\n\n";
            fout << "    // Base Color & Texture\n";
            fout << "    albedoColor: [ " << m_AlbedoColor.r << " , " << m_AlbedoColor.g << " , " << m_AlbedoColor.b << " , " << m_AlbedoColor.a << " ]\n";
            fout << "    albedoMap: \"" << reference(m_AlbedoPath) << "\"\n\n";
            fout << "    // Surface Microfacet\n";
            fout << "    metallic: " << m_Metallic << "\n";
            fout << "    roughness: " << m_Roughness << "\n";
            fout << "    normalMap: \"" << reference(m_NormalPath) << "\"\n";
            fout << "    roughnessMap: \"" << reference(m_RoughnessPath) << "\"\n";
            fout << "    metallicMap: \"" << reference(m_MetallicPath) << "\"\n";
            fout << "    emissiveMap: \"" << reference(m_EmissivePath) << "\"\n";
            fout << "    normalStrength: " << m_NormalStrength << "\n";
            fout << "    detailNormalStrength: " << m_DetailNormalStrength << "\n";
            fout << "    detailUVScale: [ " << m_DetailUVScale.x << " , " << m_DetailUVScale.y << " ]\n";
            fout << "    detailUVOffset: [ " << m_DetailUVOffset.x << " , " << m_DetailUVOffset.y << " ]\n";
            fout << "    refractionEnabled: " << (m_RefractionEnabled ? "true" : "false") << "\n";
            fout << "    refractionStrength: " << m_RefractionStrength << "\n";
            fout << "    refractionIOR: " << m_RefractionIOR << "\n";
            fout << "    refractionThickness: " << m_RefractionThickness << "\n";
            fout << "    refractionTint: [ " << m_RefractionTint.x << " , " << m_RefractionTint.y << " , " << m_RefractionTint.z << " ]\n";
            fout << "    clearcoatStrength: " << m_ClearcoatStrength << "\n";
            fout << "    clearcoatRoughness: " << m_ClearcoatRoughness << "\n";
            fout << "    anisotropyStrength: " << m_AnisotropyStrength << "\n";
            fout << "    anisotropyRotation: " << m_AnisotropyRotation << "\n";
            fout << "    sheenEnabled: " << (m_SheenEnabled ? "true" : "false") << "\n";
            fout << "    sheenColor: [ " << m_SheenColor.r << " , " << m_SheenColor.g << " , " << m_SheenColor.b << " ]\n";
            fout << "    sheenRoughness: " << m_SheenRoughness << "\n";
            fout << "    subsurfaceEnabled: " << (m_SubsurfaceEnabled ? "true" : "false") << "\n";
            fout << "    subsurfaceColor: [ " << m_SubsurfaceColor.r << " , " << m_SubsurfaceColor.g << " , " << m_SubsurfaceColor.b << " ]\n";
            fout << "    subsurfaceRadius: " << m_SubsurfaceRadius << "\n";
            fout << "    absorptionEnabled: " << (m_AbsorptionEnabled ? "true" : "false") << "\n";
            fout << "    absorptionColor: [ " << m_AbsorptionColor.r << " , " << m_AbsorptionColor.g << " , " << m_AbsorptionColor.b << " ]\n";
            fout << "    dispersion: " << m_Dispersion << "\n";
            fout << "    occlusionMap: \"" << reference(m_AOPath) << "\"\n";
            fout << "    occlusionStrength: " << m_AOStrength << "\n\n";
            fout << "    // Height, POM & Displacement (M51)\n";
            fout << "    heightMap: \"" << reference(m_HeightPath) << "\"\n";
            fout << "    useHeightMap: " << (m_UseHeightMap ? "true" : "false") << "\n";
            fout << "    reliefMode: \"" << MaterialReliefModeToString(m_ReliefMode) << "\"\n";
            fout << "    heightScale: " << m_HeightScale << "\n";
            fout << "    parallaxMinSteps: " << m_ParallaxMinSteps << "\n";
            fout << "    parallaxMaxSteps: " << m_ParallaxMaxSteps << "\n";
            fout << "    parallaxReferencePlane: " << m_ParallaxReferencePlane << "\n";
            fout << "    pomSelfShadowStrength: " << m_POMSelfShadowStrength << "\n";
            fout << "    displacementMagnitude: " << m_DisplacementMagnitude << "\n";
            fout << "    displacementCenter: " << m_DisplacementCenter << "\n";
            fout << "    packORMHeightInAlpha: " << (m_PackORMHeightInAlpha ? "true" : "false") << "\n";
            fout << "    flipNormalY: " << (m_FlipNormalY ? "true" : "false") << "\n";
            fout << "    specular: " << m_Specular << "\n";
            fout << "    microShadowStrength: " << m_MicroShadowStrength << "\n";
            fout << "    specularAAStrength: " << m_SpecularAAStrength << "\n";
            fout << "    enablePOMPixelDepthOffset: " << (m_EnablePOMPixelDepthOffset ? "true" : "false") << "\n";
            fout << "    pixelDepthOffsetScale: " << m_PixelDepthOffsetScale << "\n";
            fout << "    materialShadingModel: \"" << MaterialShadingModelToString(m_MaterialShadingModel) << "\"\n\n";
            fout << "    // Emission & UV Scaling\n";
            fout << "    emissionColor: [ " << m_EmissionColor.r << " , " << m_EmissionColor.g << " , " << m_EmissionColor.b << " ]\n";
            fout << "    emissionIntensity: " << m_EmissionIntensity << "\n";
            fout << "    uvTiling: [ " << m_UVScale.x << " , " << m_UVScale.y << " ]\n";
            fout << "    uvOffset: [ " << m_UVOffset.x << " , " << m_UVOffset.y << " ]\n";
            fout << "    useORMMap: " << (m_UseORMMap ? "true" : "false") << "\n";
            fout << "    useAlbedoMap: " << (m_UseAlbedoMap ? "true" : "false") << "\n";
            fout << "    useNormalMap: " << (m_UseNormalMap ? "true" : "false") << "\n";
            fout << "    useRoughnessMap: " << (m_UseRoughnessMap ? "true" : "false") << "\n";
            fout << "    useMetallicMap: " << (m_UseMetallicMap ? "true" : "false") << "\n";
            fout << "    useAOMap: " << (m_UseAOMap ? "true" : "false") << "\n";
            fout << "    useEmissiveMap: " << (m_UseEmissiveMap ? "true" : "false") << "\n";
            fout << "    clearcoatMap: \"" << reference(m_ClearcoatPath) << "\"\n";
            fout << "    useClearcoatMap: " << (m_UseClearcoatMap ? "true" : "false") << "\n";
            fout << "    anisotropyFlowMap: \"" << reference(m_AnisotropyFlowPath) << "\"\n";
            fout << "    useAnisotropyFlowMap: " << (m_UseAnisotropyFlowMap ? "true" : "false") << "\n";
            fout << "    detailNormalMap: \"" << reference(m_DetailNormalPath) << "\"\n";
            fout << "    useDetailNormalMap: " << (m_UseDetailNormalMap ? "true" : "false") << "\n";
            fout << "    detailMaskMap: \"" << reference(m_DetailMaskPath) << "\"\n";
            fout << "    useDetailMaskMap: " << (m_UseDetailMaskMap ? "true" : "false") << "\n";
            WriteShaderProperties(fout, m_CustomProperties);
            fout << "}\n";
            return persist();
        }

        fout << "MaterialAsset:\n";
        fout << "  TextureMode: " << TextureModeToString(m_TextureMode) << "\n";
        if (!m_ORMPath.empty()) {
            fout << "  ORMPath: " << reference(m_ORMPath) << "\n";
            fout << "  UseORMMap: " << (m_UseORMMap ? "true" : "false") << "\n";
        }
        if (!m_Name.empty()) fout << "  Name: " << m_Name << "\n";
        fout << "  SurfaceType: " << SurfaceTypeToString(m_SurfaceType) << "\n";
        fout << "  CullMode: " << CullModeToString(m_CullMode) << "\n";
        fout << "  AlphaCutoff: " << m_AlphaCutoff << "\n";
        fout << "  DepthWrite: " << (m_DepthWrite ? "true" : "false") << "\n";
        fout << "  AlbedoColor: [ " << m_AlbedoColor.r << " , " << m_AlbedoColor.g << " , " << m_AlbedoColor.b << " , " << m_AlbedoColor.a << " ]\n";
        fout << "  AlbedoPath: " << reference(m_AlbedoPath) << "\n";
        fout << "  UseAlbedoMap: " << (m_UseAlbedoMap ? "true" : "false") << "\n";
        fout << "  NormalPath: " << reference(m_NormalPath) << "\n";
        fout << "  UseNormalMap: " << (m_UseNormalMap ? "true" : "false") << "\n";
        fout << "  NormalStrength: " << m_NormalStrength << "\n";
        fout << "  ClearcoatStrength: " << m_ClearcoatStrength << "\n";
        fout << "  ClearcoatRoughness: " << m_ClearcoatRoughness << "\n";
        fout << "  AnisotropyStrength: " << m_AnisotropyStrength << "\n";
        fout << "  AnisotropyRotation: " << m_AnisotropyRotation << "\n";
        fout << "  SheenEnabled: " << (m_SheenEnabled ? "true" : "false") << "\n";
        fout << "  SheenColor: [ " << m_SheenColor.r << " , " << m_SheenColor.g << " , " << m_SheenColor.b << " ]\n";
        fout << "  SheenRoughness: " << m_SheenRoughness << "\n";
        fout << "  SubsurfaceEnabled: " << (m_SubsurfaceEnabled ? "true" : "false") << "\n";
        fout << "  SubsurfaceColor: [ " << m_SubsurfaceColor.r << " , " << m_SubsurfaceColor.g << " , " << m_SubsurfaceColor.b << " ]\n";
        fout << "  SubsurfaceRadius: " << m_SubsurfaceRadius << "\n";
        fout << "  AbsorptionEnabled: " << (m_AbsorptionEnabled ? "true" : "false") << "\n";
        fout << "  AbsorptionColor: [ " << m_AbsorptionColor.r << " , " << m_AbsorptionColor.g << " , " << m_AbsorptionColor.b << " ]\n";
        fout << "  Dispersion: " << m_Dispersion << "\n";
        fout << "  Roughness: " << m_Roughness << "\n";
        fout << "  RoughnessPath: " << reference(m_RoughnessPath) << "\n";
        fout << "  UseRoughnessMap: " << (m_UseRoughnessMap ? "true" : "false") << "\n";
        fout << "  Metallic: " << m_Metallic << "\n";
        fout << "  MetallicPath: " << reference(m_MetallicPath) << "\n";
        fout << "  UseMetallicMap: " << (m_UseMetallicMap ? "true" : "false") << "\n";
        fout << "  AO: " << m_AOStrength << "\n";
        fout << "  AOPath: " << reference(m_AOPath) << "\n";
        fout << "  UseAOMap: " << (m_UseAOMap ? "true" : "false") << "\n";
        fout << "  EmissivePath: " << reference(m_EmissivePath) << "\n";
        fout << "  UseEmissiveMap: " << (m_UseEmissiveMap ? "true" : "false") << "\n";
        fout << "  HeightPath: " << reference(m_HeightPath) << "\n";
        fout << "  UseHeightMap: " << (m_UseHeightMap ? "true" : "false") << "\n";
        fout << "  ReliefMode: " << MaterialReliefModeToString(m_ReliefMode) << "\n";
        fout << "  HeightScale: " << m_HeightScale << "\n";
        fout << "  ParallaxMinSteps: " << m_ParallaxMinSteps << "\n";
        fout << "  ParallaxMaxSteps: " << m_ParallaxMaxSteps << "\n";
        fout << "  ParallaxReferencePlane: " << m_ParallaxReferencePlane << "\n";
        fout << "  POMSelfShadowStrength: " << m_POMSelfShadowStrength << "\n";
        fout << "  DisplacementMagnitude: " << m_DisplacementMagnitude << "\n";
        fout << "  DisplacementCenter: " << m_DisplacementCenter << "\n";
        fout << "  PackORMHeightInAlpha: " << (m_PackORMHeightInAlpha ? "true" : "false") << "\n";
        fout << "  FlipNormalY: " << (m_FlipNormalY ? "true" : "false") << "\n";
        fout << "  Specular: " << m_Specular << "\n";
        fout << "  MicroShadowStrength: " << m_MicroShadowStrength << "\n";
        fout << "  SpecularAAStrength: " << m_SpecularAAStrength << "\n";
        fout << "  EnablePOMPixelDepthOffset: " << (m_EnablePOMPixelDepthOffset ? "true" : "false") << "\n";
        fout << "  PixelDepthOffsetScale: " << m_PixelDepthOffsetScale << "\n";
        fout << "  MaterialShadingModel: " << MaterialShadingModelToString(m_MaterialShadingModel) << "\n";
        fout << "  EmissionColor: [ " << m_EmissionColor.r << " , " << m_EmissionColor.g << " , " << m_EmissionColor.b << " ]\n";
        fout << "  EmissionIntensity: " << m_EmissionIntensity << "\n";
        fout << "  UVScale: [ " << m_UVScale.x << " , " << m_UVScale.y << " ]\n";
        fout << "  UVOffset: [ " << m_UVOffset.x << " , " << m_UVOffset.y << " ]\n";

        return persist();
    }

    bool Material::Load(const std::filesystem::path& filepath, bool resolveTextures) {
        auto loadAlbedoPath = [&](const std::string& path) { if (resolveTextures) SetAlbedoPath(path); else m_AlbedoPath = path; };
        auto loadNormalPath = [&](const std::string& path) { if (resolveTextures) SetNormalPath(path); else m_NormalPath = path; };
        auto loadRoughnessPath = [&](const std::string& path) { if (resolveTextures) SetRoughnessPath(path); else m_RoughnessPath = path; };
        auto loadMetallicPath = [&](const std::string& path) { if (resolveTextures) SetMetallicPath(path); else m_MetallicPath = path; };
        auto loadAOPath = [&](const std::string& path) { if (resolveTextures) SetAOPath(path); else m_AOPath = path; };
        auto loadEmissivePath = [&](const std::string& path) { if (resolveTextures) SetEmissivePath(path); else m_EmissivePath = path; };
        auto loadORMPath = [&](const std::string& path) { if (resolveTextures) SetORMPath(path); else m_ORMPath = path; };
        auto loadHeightPath = [&](const std::string& path) { if (resolveTextures) SetHeightPath(path); else m_HeightPath = path; };

        std::string content = FileSystem::ReadTextFile(filepath);
        if (content.empty() && !FileSystem::Exists(filepath)) {
            KITE_ERROR("Material::Load: Could not read file '{0}'", filepath.string());
            return false;
        }

        std::string extension = filepath.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if ((extension == ".kiteasset" || extension.empty() || content.find("Material {") != std::string::npos || content.find("Material{") != std::string::npos) &&
            !BlockText::IsUnversionedFlatDocument(content, "Material")) {
            KITE_ERROR("Material::Load: Unsupported structured, versioned or malformed material '{0}'", filepath.string());
            return false;
        }

        *this = Material(m_Name, m_Handle);
        uint64_t storedID = 0;
        if (FileSystem::ReadFileIdentity(filepath, storedID)) m_Handle = UUID(storedID);
        m_FilePath = filepath;
        if (m_Name.empty() || m_Name == "New Material") {
            m_Name = filepath.stem().string();
        }

        if (content.find("Material {") != std::string::npos || content.find("Material{") != std::string::npos) {
            std::istringstream stream(content);
            std::string line;
            while (std::getline(stream, line)) {
                std::string trimmed = Trim(line);
                if (trimmed.empty() || trimmed[0] == '/' || trimmed[0] == '#') continue;
                auto parseBool = [](const std::string& raw) {
                    const std::string v = Trim(raw);
                    return v == "true" || v == "1";
                };
                if (trimmed.rfind("name:", 0) == 0) m_Name = Unquote(Trim(trimmed.substr(5)));
                else if (trimmed.rfind("useCustomShader:", 0) == 0) m_UseCustomShader = parseBool(trimmed.substr(16));
                else if (trimmed.rfind("customShaderPath:", 0) == 0) {
                    m_CustomShaderPath = Unquote(Trim(trimmed.substr(17)));
                    if (!m_CustomShaderPath.empty()) m_UseCustomShader = true;
                } else if (trimmed.rfind("surfaceType:", 0) == 0) m_SurfaceType = StringToSurfaceType(Unquote(Trim(trimmed.substr(12))));
                else if (trimmed.rfind("cullMode:", 0) == 0) m_CullMode = StringToCullMode(Unquote(Trim(trimmed.substr(9))));
                else if (trimmed.rfind("alphaCutoff:", 0) == 0) { try { m_AlphaCutoff = std::clamp(std::stof(Trim(trimmed.substr(12))), 0.0f, 1.0f); } catch (...) {} }
                else if (trimmed.rfind("depthWrite:", 0) == 0) m_DepthWrite = parseBool(trimmed.substr(11));
                else if (trimmed.rfind("specularHighlights:", 0) == 0) m_EnableSpecularHighlights = parseBool(trimmed.substr(19));
                else if (trimmed.rfind("environmentReflections:", 0) == 0) m_EnableEnvironmentReflections = parseBool(trimmed.substr(23));
                else if (ReadShaderPropertyLine(trimmed, m_CustomProperties)) {}
                else if (trimmed.rfind("renderQueue:", 0) == 0) { try { m_RenderQueue = std::stoi(Trim(trimmed.substr(12))); } catch (...) {} }
                else if (trimmed.rfind("useORMMap:", 0) == 0) m_UseORMMap = parseBool(trimmed.substr(10));
                else if (trimmed.rfind("useAlbedoMap:", 0) == 0) m_UseAlbedoMap = parseBool(trimmed.substr(13));
                else if (trimmed.rfind("useNormalMap:", 0) == 0) m_UseNormalMap = parseBool(trimmed.substr(13));
                else if (trimmed.rfind("useRoughnessMap:", 0) == 0) m_UseRoughnessMap = parseBool(trimmed.substr(16));
                else if (trimmed.rfind("useMetallicMap:", 0) == 0) m_UseMetallicMap = parseBool(trimmed.substr(15));
                else if (trimmed.rfind("useAOMap:", 0) == 0) m_UseAOMap = parseBool(trimmed.substr(9));
                else if (trimmed.rfind("useEmissiveMap:", 0) == 0) m_UseEmissiveMap = parseBool(trimmed.substr(15));
                else if (trimmed.rfind("heightMap:", 0) == 0) {
                    std::string val = Unquote(Trim(trimmed.substr(10)));
                    if (!val.empty()) { loadHeightPath(val); m_UseHeightMap = true; }
                    else ClearHeightTexture();
                } else if (trimmed.rfind("useHeightMap:", 0) == 0) m_UseHeightMap = parseBool(trimmed.substr(13));
                else if (trimmed.rfind("reliefMode:", 0) == 0) m_ReliefMode = StringToMaterialReliefMode(Unquote(Trim(trimmed.substr(11))));
                else if (trimmed.rfind("heightScale:", 0) == 0) { try { SetHeightScale(std::stof(Trim(trimmed.substr(12)))); } catch (...) {} }
                else if (trimmed.rfind("parallaxMinSteps:", 0) == 0) { try { SetParallaxMinSteps(std::stoi(Trim(trimmed.substr(17)))); } catch (...) {} }
                else if (trimmed.rfind("parallaxMaxSteps:", 0) == 0) { try { SetParallaxMaxSteps(std::stoi(Trim(trimmed.substr(17)))); } catch (...) {} }
                else if (trimmed.rfind("parallaxReferencePlane:", 0) == 0) { try { SetParallaxReferencePlane(std::stof(Trim(trimmed.substr(23)))); } catch (...) {} }
                else if (trimmed.rfind("pomSelfShadowStrength:", 0) == 0) { try { SetPOMSelfShadowStrength(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
                else if (trimmed.rfind("displacementMagnitude:", 0) == 0) { try { SetDisplacementMagnitude(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
                else if (trimmed.rfind("displacementCenter:", 0) == 0) { try { SetDisplacementCenter(std::stof(Trim(trimmed.substr(19)))); } catch (...) {} }
                else if (trimmed.rfind("packORMHeightInAlpha:", 0) == 0) m_PackORMHeightInAlpha = parseBool(trimmed.substr(21));
                else if (trimmed.rfind("flipNormalY:", 0) == 0) m_FlipNormalY = parseBool(trimmed.substr(12));
                else if (trimmed.rfind("specular:", 0) == 0) { try { SetSpecular(std::stof(Trim(trimmed.substr(9)))); } catch (...) {} }
                else if (trimmed.rfind("microShadowStrength:", 0) == 0) { try { SetMicroShadowStrength(std::stof(Trim(trimmed.substr(20)))); } catch (...) {} }
                else if (trimmed.rfind("specularAAStrength:", 0) == 0) { try { SetSpecularAAStrength(std::stof(Trim(trimmed.substr(19)))); } catch (...) {} }
                else if (trimmed.rfind("enablePOMPixelDepthOffset:", 0) == 0) m_EnablePOMPixelDepthOffset = parseBool(trimmed.substr(26));
                else if (trimmed.rfind("pixelDepthOffsetScale:", 0) == 0) { try { SetPixelDepthOffsetScale(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
                else if (trimmed.rfind("materialShadingModel:", 0) == 0) m_MaterialShadingModel = StringToMaterialShadingModel(Unquote(Trim(trimmed.substr(21))));
                else if (trimmed.rfind("roughnessMap:", 0) == 0) {
                    std::string value = Unquote(Trim(trimmed.substr(13)));
                    loadRoughnessPath(value);
                    m_UseRoughnessMap = !value.empty();
                } else if (trimmed.rfind("metallicMap:", 0) == 0) {
                    std::string value = Unquote(Trim(trimmed.substr(12)));
                    loadMetallicPath(value);
                    m_UseMetallicMap = !value.empty();
                } else if (trimmed.rfind("emissiveMap:", 0) == 0) {
                    std::string value = Unquote(Trim(trimmed.substr(12)));
                    loadEmissivePath(value);
                    m_UseEmissiveMap = !value.empty();
                } else if (trimmed.rfind("albedoColor:", 0) == 0) {
                    std::string val = Unquote(Trim(trimmed.substr(12)));
                    if (!val.empty() && val[0] == '#') {
                        auto hexCharToInt = [](char c) -> uint32_t {
                            if (c >= '0' && c <= '9') return c - '0';
                            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                            return 0;
                        };
                        std::string h = val.substr(1);
                        if (h.size() == 6) {
                            uint32_t r = (hexCharToInt(h[0]) << 4) | hexCharToInt(h[1]);
                            uint32_t g = (hexCharToInt(h[2]) << 4) | hexCharToInt(h[3]);
                            uint32_t b = (hexCharToInt(h[4]) << 4) | hexCharToInt(h[5]);
                            m_AlbedoColor = glm::vec4(r / 255.0f, g / 255.0f, b / 255.0f, 1.0f);
                        } else if (h.size() == 8) {
                            uint32_t r = (hexCharToInt(h[0]) << 4) | hexCharToInt(h[1]);
                            uint32_t g = (hexCharToInt(h[2]) << 4) | hexCharToInt(h[3]);
                            uint32_t b = (hexCharToInt(h[4]) << 4) | hexCharToInt(h[5]);
                            uint32_t a = (hexCharToInt(h[6]) << 4) | hexCharToInt(h[7]);
                            m_AlbedoColor = glm::vec4(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
                        }
                    } else {
                        float r = 1, g = 1, b = 1, a = 1;
                        std::sscanf(val.c_str(), "[ %f , %f , %f , %f ]", &r, &g, &b, &a);
                        m_AlbedoColor = glm::vec4(r, g, b, a);
                    }
                } else if (trimmed.rfind("textureMode:", 0) == 0) {
                    m_TextureMode = StringToTextureMode(Unquote(Trim(trimmed.substr(12))));
                } else if (trimmed.rfind("ormMap:", 0) == 0) {
                    std::string p = Unquote(Trim(trimmed.substr(7)));
                    if (!p.empty()) { loadORMPath(p); m_UseORMMap = true; }
                    else ClearORMTexture();
                } else if (trimmed.rfind("albedoMap:", 0) == 0) {
                    std::string p = Unquote(Trim(trimmed.substr(10)));
                    if (!p.empty()) { loadAlbedoPath(p); m_UseAlbedoMap = true; }
                    else ClearAlbedoTexture();
                } else if (trimmed.rfind("metallic:", 0) == 0) { try { SetMetallic(std::stof(Trim(trimmed.substr(9)))); } catch (...) {} }
                else if (trimmed.rfind("roughness:", 0) == 0) { try { SetRoughness(std::stof(Trim(trimmed.substr(10)))); } catch (...) {} }
                else if (trimmed.rfind("normalMap:", 0) == 0) {
                    std::string p = Unquote(Trim(trimmed.substr(10)));
                    if (!p.empty()) { loadNormalPath(p); m_UseNormalMap = true; }
                    else ClearNormalTexture();
                } else if (trimmed.rfind("clearcoatMap:", 0) == 0) {
                    m_ClearcoatPath = Unquote(Trim(trimmed.substr(13)));
                    m_UseClearcoatMap = !m_ClearcoatPath.empty();
                } else if (trimmed.rfind("useClearcoatMap:", 0) == 0) m_UseClearcoatMap = parseBool(trimmed.substr(16));
                else if (trimmed.rfind("anisotropyFlowMap:", 0) == 0) {
                    m_AnisotropyFlowPath = Unquote(Trim(trimmed.substr(18)));
                    m_UseAnisotropyFlowMap = !m_AnisotropyFlowPath.empty();
                } else if (trimmed.rfind("useAnisotropyFlowMap:", 0) == 0) m_UseAnisotropyFlowMap = parseBool(trimmed.substr(21));
                else if (trimmed.rfind("detailNormalMap:", 0) == 0) {
                    m_DetailNormalPath = Unquote(Trim(trimmed.substr(16)));
                    m_UseDetailNormalMap = !m_DetailNormalPath.empty();
                } else if (trimmed.rfind("useDetailNormalMap:", 0) == 0) m_UseDetailNormalMap = parseBool(trimmed.substr(19));
                else if (trimmed.rfind("detailMaskMap:", 0) == 0) {
                    m_DetailMaskPath = Unquote(Trim(trimmed.substr(14)));
                    m_UseDetailMaskMap = !m_DetailMaskPath.empty();
                } else if (trimmed.rfind("useDetailMaskMap:", 0) == 0) m_UseDetailMaskMap = parseBool(trimmed.substr(17));
                else if (trimmed.rfind("detailNormalStrength:", 0) == 0) { try { m_DetailNormalStrength = std::stof(Trim(trimmed.substr(21))); } catch (...) {} }
                else if (trimmed.rfind("detailUVScale:", 0) == 0) std::sscanf(trimmed.c_str(), "detailUVScale: [ %f , %f ]", &m_DetailUVScale.x, &m_DetailUVScale.y);
                else if (trimmed.rfind("detailUVOffset:", 0) == 0) std::sscanf(trimmed.c_str(), "detailUVOffset: [ %f , %f ]", &m_DetailUVOffset.x, &m_DetailUVOffset.y);
                else if (trimmed.rfind("refractionEnabled:", 0) == 0) m_RefractionEnabled = parseBool(trimmed.substr(18));
                else if (trimmed.rfind("refractionStrength:", 0) == 0) { try { m_RefractionStrength = std::stof(Trim(trimmed.substr(19))); } catch (...) {} }
                else if (trimmed.rfind("refractionIOR:", 0) == 0) { try { m_RefractionIOR = std::stof(Trim(trimmed.substr(14))); } catch (...) {} }
                else if (trimmed.rfind("refractionThickness:", 0) == 0) { try { m_RefractionThickness = std::stof(Trim(trimmed.substr(20))); } catch (...) {} }
                else if (trimmed.rfind("refractionTint:", 0) == 0) std::sscanf(trimmed.c_str(), "refractionTint: [ %f , %f , %f ]", &m_RefractionTint.x, &m_RefractionTint.y, &m_RefractionTint.z);
                else if (trimmed.rfind("clearcoatStrength:", 0) == 0) { try { m_ClearcoatStrength = std::clamp(std::stof(Trim(trimmed.substr(18))), 0.0f, 1.0f); } catch (...) {} }
                else if (trimmed.rfind("clearcoatRoughness:", 0) == 0) { try { m_ClearcoatRoughness = std::clamp(std::stof(Trim(trimmed.substr(19))), 0.001f, 1.0f); } catch (...) {} }
                else if (trimmed.rfind("anisotropyStrength:", 0) == 0) { try { m_AnisotropyStrength = std::clamp(std::stof(Trim(trimmed.substr(19))), -1.0f, 1.0f); } catch (...) {} }
                else if (trimmed.rfind("anisotropyRotation:", 0) == 0) { try { m_AnisotropyRotation = std::clamp(std::stof(Trim(trimmed.substr(19))), 0.0f, 1.0f); } catch (...) {} }
                else if (trimmed.rfind("SheenEnabled:", 0) == 0 || trimmed.rfind("sheenEnabled:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    m_SheenEnabled = parseBool(trimmed.substr(colon + 1));
                } else if (trimmed.rfind("SheenColor:", 0) == 0 || trimmed.rfind("sheenColor:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    float r = 1, g = 1, b = 1;
                    std::sscanf(trimmed.substr(colon + 1).c_str(), " [ %f , %f , %f ]", &r, &g, &b);
                    m_SheenColor = glm::clamp(glm::vec3(r, g, b), glm::vec3(0.0f), glm::vec3(1.0f));
                } else if (trimmed.rfind("SheenRoughness:", 0) == 0 || trimmed.rfind("sheenRoughness:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    try { m_SheenRoughness = std::clamp(std::stof(Trim(trimmed.substr(colon + 1))), 0.01f, 1.0f); } catch (...) {}
                } else if (trimmed.rfind("SubsurfaceEnabled:", 0) == 0 || trimmed.rfind("subsurfaceEnabled:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    m_SubsurfaceEnabled = parseBool(trimmed.substr(colon + 1));
                } else if (trimmed.rfind("SubsurfaceColor:", 0) == 0 || trimmed.rfind("subsurfaceColor:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    float r = 1, g = 1, b = 1;
                    std::sscanf(trimmed.substr(colon + 1).c_str(), " [ %f , %f , %f ]", &r, &g, &b);
                    m_SubsurfaceColor = glm::clamp(glm::vec3(r, g, b), glm::vec3(0.0f), glm::vec3(1.0f));
                } else if (trimmed.rfind("SubsurfaceRadius:", 0) == 0 || trimmed.rfind("subsurfaceRadius:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    try { m_SubsurfaceRadius = std::clamp(std::stof(Trim(trimmed.substr(colon + 1))), 0.0f, 16.0f); } catch (...) {}
                } else if (trimmed.rfind("AbsorptionEnabled:", 0) == 0 || trimmed.rfind("absorptionEnabled:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    m_AbsorptionEnabled = parseBool(trimmed.substr(colon + 1));
                } else if (trimmed.rfind("AbsorptionColor:", 0) == 0 || trimmed.rfind("absorptionColor:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    float r = 0, g = 0, b = 0;
                    std::sscanf(trimmed.substr(colon + 1).c_str(), " [ %f , %f , %f ]", &r, &g, &b);
                    m_AbsorptionColor = glm::max(glm::vec3(r, g, b), glm::vec3(0.0f));
                } else if (trimmed.rfind("Dispersion:", 0) == 0 || trimmed.rfind("dispersion:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    try { m_Dispersion = std::clamp(std::stof(Trim(trimmed.substr(colon + 1))), 0.0f, 1.0f); } catch (...) {}
                } else if (trimmed.rfind("normalStrength:", 0) == 0) {
                    try { m_NormalStrength = std::stof(Trim(trimmed.substr(15))); } catch (...) {}
                } else if (trimmed.rfind("uvScale:", 0) == 0 || trimmed.rfind("uvTiling:", 0) == 0) {
                    float x = 1, y = 1;
                    const char* fmt = (trimmed.rfind("uvTiling:", 0) == 0) ? "uvTiling: [ %f , %f ]" : "uvScale: [ %f , %f ]";
                    std::sscanf(trimmed.c_str(), fmt, &x, &y);
                    m_UVScale = glm::vec2(x, y);
                } else if (trimmed.rfind("uvOffset:", 0) == 0) {
                    float x = 0, y = 0;
                    std::sscanf(trimmed.c_str(), "uvOffset: [ %f , %f ]", &x, &y);
                    m_UVOffset = glm::vec2(x, y);
                } else if (trimmed.rfind("occlusionMap:", 0) == 0 || trimmed.rfind("aoMap:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    std::string p = Unquote(Trim(trimmed.substr(colon + 1)));
                    if (!p.empty()) { loadAOPath(p); m_UseAOMap = true; }
                    else ClearAOTexture();
                } else if (trimmed.rfind("occlusionStrength:", 0) == 0 || trimmed.rfind("ao:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    try { SetAO(std::stof(Trim(trimmed.substr(colon + 1)))); } catch (...) {}
                } else if (trimmed.rfind("emissionColor:", 0) == 0) {
                    std::string val = Unquote(Trim(trimmed.substr(14)));
                    if (!val.empty() && val[0] == '#') {
                        auto hexCharToInt = [](char c) -> uint32_t {
                            if (c >= '0' && c <= '9') return c - '0';
                            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                            return 0;
                        };
                        std::string h = val.substr(1);
                        if (h.size() >= 6) {
                            uint32_t r = (hexCharToInt(h[0]) << 4) | hexCharToInt(h[1]);
                            uint32_t g = (hexCharToInt(h[2]) << 4) | hexCharToInt(h[3]);
                            uint32_t b = (hexCharToInt(h[4]) << 4) | hexCharToInt(h[5]);
                            m_EmissionColor = glm::vec3(r / 255.0f, g / 255.0f, b / 255.0f);
                        }
                    } else {
                        float r = 0, g = 0, b = 0;
                        std::sscanf(val.c_str(), "[ %f , %f , %f ]", &r, &g, &b);
                        m_EmissionColor = glm::vec3(r, g, b);
                    }
                } else if (trimmed.rfind("emissionIntensity:", 0) == 0) {
                    try { m_EmissionIntensity = std::stof(Trim(trimmed.substr(18))); } catch (...) {}
                }
            }
            return true;
        }

        std::istringstream stream(content);
        std::string line;
        bool inSection = false;
        while (std::getline(stream, line)) {
            std::string trimmed = Trim(line);
            if (trimmed.empty() || trimmed[0] == '#') continue;

            if (trimmed == "MaterialAsset:" || trimmed == "MaterialComponent:" || trimmed == "RHIMaterial:") {
                inSection = true;
                continue;
            }
            if (!inSection) continue;

            if (trimmed.rfind("Name:", 0) == 0) m_Name = Trim(trimmed.substr(5));
            else if (trimmed.rfind("SurfaceType:", 0) == 0) m_SurfaceType = StringToSurfaceType(Trim(trimmed.substr(12)));
            else if (trimmed.rfind("CullMode:", 0) == 0) m_CullMode = StringToCullMode(Trim(trimmed.substr(9)));
            else if (trimmed.rfind("AlphaCutoff:", 0) == 0) { try { m_AlphaCutoff = std::clamp(std::stof(Trim(trimmed.substr(12))), 0.0f, 1.0f); } catch (...) {} }
            else if (trimmed.rfind("DepthWrite:", 0) == 0) {
                std::string val = Trim(trimmed.substr(11));
                m_DepthWrite = (val == "true" || val == "1");
            } else if (trimmed.rfind("TextureMode:", 0) == 0) m_TextureMode = StringToTextureMode(Trim(trimmed.substr(12)));
            else if (trimmed.rfind("ORMPath:", 0) == 0) loadORMPath(Trim(trimmed.substr(8)));
            else if (trimmed.rfind("UseORMMap:", 0) == 0) m_UseORMMap = (Trim(trimmed.substr(10)) == "true");
            else if (trimmed.rfind("AlbedoPath:", 0) == 0) {
                std::string p = Trim(trimmed.substr(11));
                if (!p.empty()) loadAlbedoPath(p); else ClearAlbedoTexture();
            } else if (trimmed.rfind("UseAlbedoMap:", 0) == 0) m_UseAlbedoMap = (Trim(trimmed.substr(13)) == "true");
            else if (trimmed.rfind("AlbedoColor:", 0) == 0) {
                float r = 1, g = 1, b = 1, a = 1;
                std::sscanf(trimmed.c_str(), "AlbedoColor: [ %f , %f , %f , %f ]", &r, &g, &b, &a);
                m_AlbedoColor = glm::vec4(r, g, b, a);
            } else if (trimmed.rfind("NormalPath:", 0) == 0) {
                std::string p = Trim(trimmed.substr(11));
                if (!p.empty()) loadNormalPath(p); else ClearNormalTexture();
            } else if (trimmed.rfind("UseNormalMap:", 0) == 0) m_UseNormalMap = (Trim(trimmed.substr(13)) == "true");
            else if (trimmed.rfind("HeightPath:", 0) == 0) {
                std::string p = Trim(trimmed.substr(11));
                if (!p.empty()) { loadHeightPath(p); m_UseHeightMap = true; } else ClearHeightTexture();
            } else if (trimmed.rfind("UseHeightMap:", 0) == 0) m_UseHeightMap = (Trim(trimmed.substr(13)) == "true");
            else if (trimmed.rfind("ReliefMode:", 0) == 0) m_ReliefMode = StringToMaterialReliefMode(Trim(trimmed.substr(11)));
            else if (trimmed.rfind("HeightScale:", 0) == 0) { try { SetHeightScale(std::stof(Trim(trimmed.substr(12)))); } catch (...) {} }
            else if (trimmed.rfind("ParallaxMinSteps:", 0) == 0) { try { SetParallaxMinSteps(std::stoi(Trim(trimmed.substr(17)))); } catch (...) {} }
            else if (trimmed.rfind("ParallaxMaxSteps:", 0) == 0) { try { SetParallaxMaxSteps(std::stoi(Trim(trimmed.substr(17)))); } catch (...) {} }
            else if (trimmed.rfind("ParallaxReferencePlane:", 0) == 0) { try { SetParallaxReferencePlane(std::stof(Trim(trimmed.substr(23)))); } catch (...) {} }
            else if (trimmed.rfind("POMSelfShadowStrength:", 0) == 0) { try { SetPOMSelfShadowStrength(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
            else if (trimmed.rfind("DisplacementMagnitude:", 0) == 0) { try { SetDisplacementMagnitude(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
            else if (trimmed.rfind("DisplacementCenter:", 0) == 0) { try { SetDisplacementCenter(std::stof(Trim(trimmed.substr(19)))); } catch (...) {} }
            else if (trimmed.rfind("PackORMHeightInAlpha:", 0) == 0) m_PackORMHeightInAlpha = (Trim(trimmed.substr(21)) == "true");
            else if (trimmed.rfind("FlipNormalY:", 0) == 0) m_FlipNormalY = (Trim(trimmed.substr(12)) == "true");
            else if (trimmed.rfind("Specular:", 0) == 0) { try { SetSpecular(std::stof(Trim(trimmed.substr(9)))); } catch (...) {} }
            else if (trimmed.rfind("MicroShadowStrength:", 0) == 0) { try { SetMicroShadowStrength(std::stof(Trim(trimmed.substr(20)))); } catch (...) {} }
            else if (trimmed.rfind("SpecularAAStrength:", 0) == 0) { try { SetSpecularAAStrength(std::stof(Trim(trimmed.substr(19)))); } catch (...) {} }
            else if (trimmed.rfind("EnablePOMPixelDepthOffset:", 0) == 0) m_EnablePOMPixelDepthOffset = (Trim(trimmed.substr(26)) == "true");
            else if (trimmed.rfind("PixelDepthOffsetScale:", 0) == 0) { try { SetPixelDepthOffsetScale(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
            else if (trimmed.rfind("MaterialShadingModel:", 0) == 0) m_MaterialShadingModel = StringToMaterialShadingModel(Trim(trimmed.substr(21)));
            else if (trimmed.rfind("ClearcoatStrength:", 0) == 0) { try { m_ClearcoatStrength = std::clamp(std::stof(Trim(trimmed.substr(18))), 0.0f, 1.0f); } catch (...) {} }
            else if (trimmed.rfind("ClearcoatRoughness:", 0) == 0) { try { m_ClearcoatRoughness = std::clamp(std::stof(Trim(trimmed.substr(19))), 0.001f, 1.0f); } catch (...) {} }
            else if (trimmed.rfind("AnisotropyStrength:", 0) == 0) { try { m_AnisotropyStrength = std::clamp(std::stof(Trim(trimmed.substr(19))), -1.0f, 1.0f); } catch (...) {} }
            else if (trimmed.rfind("AnisotropyRotation:", 0) == 0) { try { m_AnisotropyRotation = std::clamp(std::stof(Trim(trimmed.substr(19))), 0.0f, 1.0f); } catch (...) {} }
            else if (trimmed.rfind("SheenEnabled:", 0) == 0) m_SheenEnabled = (Trim(trimmed.substr(13)) == "true");
            else if (trimmed.rfind("SheenColor:", 0) == 0) {
                float r = 1, g = 1, b = 1;
                std::sscanf(trimmed.c_str(), "SheenColor: [ %f , %f , %f ]", &r, &g, &b);
                m_SheenColor = glm::clamp(glm::vec3(r, g, b), glm::vec3(0.0f), glm::vec3(1.0f));
            } else if (trimmed.rfind("SheenRoughness:", 0) == 0) {
                try { m_SheenRoughness = std::clamp(std::stof(Trim(trimmed.substr(15))), 0.01f, 1.0f); } catch (...) {}
            } else if (trimmed.rfind("SubsurfaceEnabled:", 0) == 0) m_SubsurfaceEnabled = (Trim(trimmed.substr(18)) == "true");
            else if (trimmed.rfind("SubsurfaceColor:", 0) == 0) {
                float r = 1, g = 1, b = 1;
                std::sscanf(trimmed.c_str(), "SubsurfaceColor: [ %f , %f , %f ]", &r, &g, &b);
                m_SubsurfaceColor = glm::clamp(glm::vec3(r, g, b), glm::vec3(0.0f), glm::vec3(1.0f));
            } else if (trimmed.rfind("SubsurfaceRadius:", 0) == 0) {
                try { m_SubsurfaceRadius = std::clamp(std::stof(Trim(trimmed.substr(17))), 0.0f, 16.0f); } catch (...) {}
            } else if (trimmed.rfind("AbsorptionEnabled:", 0) == 0) m_AbsorptionEnabled = (Trim(trimmed.substr(18)) == "true");
            else if (trimmed.rfind("AbsorptionColor:", 0) == 0) {
                float r = 0, g = 0, b = 0;
                std::sscanf(trimmed.c_str(), "AbsorptionColor: [ %f , %f , %f ]", &r, &g, &b);
                m_AbsorptionColor = glm::max(glm::vec3(r, g, b), glm::vec3(0.0f));
            } else if (trimmed.rfind("Dispersion:", 0) == 0) {
                try { m_Dispersion = std::clamp(std::stof(Trim(trimmed.substr(11))), 0.0f, 1.0f); } catch (...) {}
            } else if (trimmed.rfind("NormalStrength:", 0) == 0) { try { m_NormalStrength = std::stof(Trim(trimmed.substr(15))); } catch (...) {} }
            else if (trimmed.rfind("RoughnessPath:", 0) == 0) {
                std::string p = Trim(trimmed.substr(14));
                if (!p.empty()) loadRoughnessPath(p); else ClearRoughnessTexture();
            } else if (trimmed.rfind("UseRoughnessMap:", 0) == 0) m_UseRoughnessMap = (Trim(trimmed.substr(16)) == "true");
            else if (trimmed.rfind("Roughness:", 0) == 0) { try { m_Roughness = std::stof(Trim(trimmed.substr(10))); } catch (...) {} }
            else if (trimmed.rfind("MetallicPath:", 0) == 0) {
                std::string p = Trim(trimmed.substr(13));
                if (!p.empty()) loadMetallicPath(p); else ClearMetallicTexture();
            } else if (trimmed.rfind("UseMetallicMap:", 0) == 0) m_UseMetallicMap = (Trim(trimmed.substr(15)) == "true");
            else if (trimmed.rfind("Metallic:", 0) == 0) { try { m_Metallic = std::stof(Trim(trimmed.substr(9))); } catch (...) {} }
            else if (trimmed.rfind("AOPath:", 0) == 0) {
                std::string p = Trim(trimmed.substr(7));
                if (!p.empty()) loadAOPath(p); else ClearAOTexture();
            } else if (trimmed.rfind("UseAOMap:", 0) == 0) m_UseAOMap = (Trim(trimmed.substr(9)) == "true");
            else if (trimmed.rfind("AO:", 0) == 0) { try { m_AOStrength = std::stof(Trim(trimmed.substr(3))); } catch (...) {} }
            else if (trimmed.rfind("EmissivePath:", 0) == 0) {
                std::string p = Trim(trimmed.substr(13));
                if (!p.empty()) loadEmissivePath(p); else ClearEmissiveTexture();
            } else if (trimmed.rfind("UseEmissiveMap:", 0) == 0) m_UseEmissiveMap = (Trim(trimmed.substr(15)) == "true");
            else if (trimmed.rfind("EmissionColor:", 0) == 0) {
                float r = 0, g = 0, b = 0;
                std::sscanf(trimmed.c_str(), "EmissionColor: [ %f , %f , %f ]", &r, &g, &b);
                m_EmissionColor = glm::vec3(r, g, b);
            } else if (trimmed.rfind("EmissionIntensity:", 0) == 0) { try { m_EmissionIntensity = std::stof(Trim(trimmed.substr(18))); } catch (...) {} }
            else if (trimmed.rfind("UVScale:", 0) == 0 || trimmed.rfind("UVTiling:", 0) == 0) {
                float x = 1, y = 1;
                const char* fmt = (trimmed.rfind("UVTiling:", 0) == 0) ? "UVTiling: [ %f , %f ]" : "UVScale: [ %f , %f ]";
                std::sscanf(trimmed.c_str(), fmt, &x, &y);
                m_UVScale = glm::vec2(x, y);
            } else if (trimmed.rfind("UVOffset:", 0) == 0) {
                float x = 0, y = 0;
                std::sscanf(trimmed.c_str(), "UVOffset: [ %f , %f ]", &x, &y);
                m_UVOffset = glm::vec2(x, y);
            }
        }
        return true;
    }

    std::shared_ptr<Material> Material::LoadFromFile(const std::filesystem::path& filepath) {
        auto mat = std::make_shared<Material>(filepath.stem().string());
        if (mat->Load(filepath)) {
            return mat;
        }
        return nullptr;
    }

} // namespace Kite
