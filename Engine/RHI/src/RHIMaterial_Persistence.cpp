#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/Log.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/BlockText.hpp>
#include <algorithm>
#include <cstdio>
#include <sstream>

namespace Kite::RHI {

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

    bool RHIMaterial::Save(const std::filesystem::path& filepath) const {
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
        if (extension == ".kiteasset" || extension.empty()) {
            fout << "Material {\n";
            fout << "    name: \"" << m_Desc.Name << "\"\n";
            fout << "    shader: \"ForwardPBR\"\n\n";
            fout << "    // Surface Options\n";
            fout << "    surfaceType: \"" << SurfaceTypeToString(m_Desc.SurfaceType) << "\"\n";
            fout << "    cullMode: \"" << CullModeToString(m_Desc.CullMode) << "\"\n";
            fout << "    alphaCutoff: " << m_Desc.AlphaCutoff << "\n";
            fout << "    depthWrite: " << (m_Desc.DepthWrite ? "true" : "false") << "\n\n";
            fout << "    // Base Color & Texture\n";
            fout << "    albedoColor: [ " << m_Desc.BaseColor.r << " , " << m_Desc.BaseColor.g << " , " << m_Desc.BaseColor.b << " , " << m_Desc.BaseColor.a << " ]\n";
            fout << "    albedoMap: \"" << reference(m_Desc.AlbedoPath) << "\"\n\n";
            fout << "    // Surface Microfacet\n";
            fout << "    metallic: " << m_Desc.Metallic << "\n";
            fout << "    roughness: " << m_Desc.Roughness << "\n";
            fout << "    normalMap: \"" << reference(m_Desc.NormalPath) << "\"\n";
            fout << "    normalStrength: " << m_Desc.NormalStrength << "\n";
            fout << "    occlusionMap: \"" << reference(m_Desc.AOPath) << "\"\n";
            fout << "    occlusionStrength: " << m_Desc.AO << "\n\n";
            fout << "    detailNormalStrength: " << m_Desc.DetailNormalStrength << "\n";
            fout << "    detailUVScale: [ " << m_Desc.DetailUVScale.x << " , " << m_Desc.DetailUVScale.y << " ]\n";
            fout << "    detailUVOffset: [ " << m_Desc.DetailUVOffset.x << " , " << m_Desc.DetailUVOffset.y << " ]\n";
            fout << "    refractionEnabled: " << (m_Desc.RefractionEnabled ? "true" : "false") << "\n";
            fout << "    refractionStrength: " << m_Desc.RefractionStrength << "\n";
            fout << "    refractionIOR: " << m_Desc.RefractionIOR << "\n";
            fout << "    refractionThickness: " << m_Desc.RefractionThickness << "\n";
            fout << "    refractionTint: [ " << m_Desc.RefractionTint.x << " , " << m_Desc.RefractionTint.y << " , " << m_Desc.RefractionTint.z << " ]\n";
            fout << "    clearcoatStrength: " << m_Desc.ClearcoatStrength << "\n";
            fout << "    clearcoatRoughness: " << m_Desc.ClearcoatRoughness << "\n";
            fout << "    anisotropyStrength: " << m_Desc.AnisotropyStrength << "\n";
            fout << "    anisotropyRotation: " << m_Desc.AnisotropyRotation << "\n";
            fout << "    sheenEnabled: " << (m_Desc.SheenEnabled ? "true" : "false") << "\n";
            fout << "    sheenColor: [ " << m_Desc.SheenColor.r << " , " << m_Desc.SheenColor.g << " , " << m_Desc.SheenColor.b << " ]\n";
            fout << "    sheenRoughness: " << m_Desc.SheenRoughness << "\n";
            fout << "    subsurfaceEnabled: " << (m_Desc.SubsurfaceEnabled ? "true" : "false") << "\n";
            fout << "    subsurfaceColor: [ " << m_Desc.SubsurfaceColor.r << " , " << m_Desc.SubsurfaceColor.g << " , " << m_Desc.SubsurfaceColor.b << " ]\n";
            fout << "    subsurfaceRadius: " << m_Desc.SubsurfaceRadius << "\n";
            fout << "    absorptionEnabled: " << (m_Desc.AbsorptionEnabled ? "true" : "false") << "\n";
            fout << "    absorptionColor: [ " << m_Desc.AbsorptionColor.r << " , " << m_Desc.AbsorptionColor.g << " , " << m_Desc.AbsorptionColor.b << " ]\n";
            fout << "    dispersion: " << m_Desc.Dispersion << "\n";
            fout << "    renderQueue: " << m_Desc.RenderQueue << "\n";
            fout << "    roughnessMap: \"" << reference(m_Desc.RoughnessPath) << "\"\n";
            fout << "    metallicMap: \"" << reference(m_Desc.MetallicPath) << "\"\n";
            fout << "    emissiveMap: \"" << reference(m_Desc.EmissivePath) << "\"\n";
            fout << "    ormMap: \"" << reference(m_Desc.ORMPath) << "\"\n";
            fout << "    clearcoatMap: \"" << reference(m_Desc.ClearcoatPath) << "\"\n";
            fout << "    useClearcoatMap: " << ((m_Desc.TextureEnableMask & (1u << 6)) ? "true" : "false") << "\n";
            fout << "    anisotropyFlowMap: \"" << reference(m_Desc.AnisotropyFlowPath) << "\"\n";
            fout << "    useAnisotropyFlowMap: " << ((m_Desc.TextureEnableMask & (1u << 7)) ? "true" : "false") << "\n";
            fout << "    detailNormalMap: \"" << reference(m_Desc.DetailNormalPath) << "\"\n";
            fout << "    useDetailNormalMap: " << ((m_Desc.TextureEnableMask & (1u << 8)) ? "true" : "false") << "\n";
            fout << "    detailMaskMap: \"" << reference(m_Desc.DetailMaskPath) << "\"\n";
            fout << "    useDetailMaskMap: " << ((m_Desc.TextureEnableMask & (1u << 9)) ? "true" : "false") << "\n";
            fout << "    heightMap: \"" << reference(m_Desc.HeightPath) << "\"\n";
            fout << "    useHeightMap: " << (m_Desc.UseHeightMap ? "true" : "false") << "\n";
            fout << "    reliefMode: \"" << MaterialReliefModeToString(m_Desc.ReliefMode) << "\"\n";
            fout << "    heightScale: " << m_Desc.HeightScale << "\n";
            fout << "    parallaxMinSteps: " << m_Desc.ParallaxMinSteps << "\n";
            fout << "    parallaxMaxSteps: " << m_Desc.ParallaxMaxSteps << "\n";
            fout << "    parallaxReferencePlane: " << m_Desc.ParallaxReferencePlane << "\n";
            fout << "    pomSelfShadowStrength: " << m_Desc.POMSelfShadowStrength << "\n";
            fout << "    displacementMagnitude: " << m_Desc.DisplacementMagnitude << "\n";
            fout << "    displacementCenter: " << m_Desc.DisplacementCenter << "\n";
            fout << "    packORMHeightInAlpha: " << (m_Desc.PackORMHeightInAlpha ? "true" : "false") << "\n";
            fout << "    flipNormalY: " << (m_Desc.FlipNormalY ? "true" : "false") << "\n";
            fout << "    specular: " << m_Desc.Specular << "\n";
            fout << "    microShadowStrength: " << m_Desc.MicroShadowStrength << "\n";
            fout << "    specularAAStrength: " << m_Desc.SpecularAAStrength << "\n";
            fout << "    enablePOMPixelDepthOffset: " << (m_Desc.EnablePOMPixelDepthOffset ? "true" : "false") << "\n";
            fout << "    pixelDepthOffsetScale: " << m_Desc.PixelDepthOffsetScale << "\n";
            fout << "    materialShadingModel: \"" << MaterialShadingModelToString(m_Desc.MaterialShadingModel) << "\"\n";
            fout << "    textureMode: \"" << TextureModeToString(m_Desc.TextureMode) << "\"\n";
            fout << "    specularHighlights: " << (m_Desc.EnableSpecularHighlights ? "true" : "false") << "\n";
            fout << "    environmentReflections: " << (m_Desc.EnableEnvironmentReflections ? "true" : "false") << "\n";
            fout << "    useORMMap: " << (m_Desc.UseORMMap ? "true" : "false") << "\n";
            fout << "    useAlbedoMap: " << ((m_Desc.TextureEnableMask & (1u << 0)) ? "true" : "false") << "\n";
            fout << "    useNormalMap: " << ((m_Desc.TextureEnableMask & (1u << 1)) ? "true" : "false") << "\n";
            fout << "    useRoughnessMap: " << ((m_Desc.TextureEnableMask & (1u << 2)) ? "true" : "false") << "\n";
            fout << "    useMetallicMap: " << ((m_Desc.TextureEnableMask & (1u << 3)) ? "true" : "false") << "\n";
            fout << "    useAOMap: " << ((m_Desc.TextureEnableMask & (1u << 4)) ? "true" : "false") << "\n";
            fout << "    useEmissiveMap: " << ((m_Desc.TextureEnableMask & (1u << 5)) ? "true" : "false") << "\n";
            fout << "    // Emission & UV Scaling\n";
            fout << "    emissionColor: [ " << m_Desc.EmissiveColor.r << " , " << m_Desc.EmissiveColor.g << " , " << m_Desc.EmissiveColor.b << " ]\n";
            fout << "    emissionIntensity: " << m_Desc.EmissiveIntensity << "\n";
            fout << "    uvTiling: [ " << m_Desc.UVScale.x << " , " << m_Desc.UVScale.y << " ]\n";
            fout << "    uvOffset: [ " << m_Desc.UVOffset.x << " , " << m_Desc.UVOffset.y << " ]\n";
            fout << "}\n";
            return pathsValid && FileSystem::WriteIdentifiedTextFile(filepath, fout.str());
        }

        fout << "RHIMaterial:\n";
        fout << "  Name: " << m_Desc.Name << "\n";
        fout << "  SurfaceType: " << SurfaceTypeToString(m_Desc.SurfaceType) << "\n";
        fout << "  CullMode: " << CullModeToString(m_Desc.CullMode) << "\n";
        fout << "  AlphaCutoff: " << m_Desc.AlphaCutoff << "\n";
        fout << "  DepthWrite: " << (m_Desc.DepthWrite ? "true" : "false") << "\n";
        fout << "  BaseColor: [ " << m_Desc.BaseColor.r << " , " << m_Desc.BaseColor.g << " , " << m_Desc.BaseColor.b << " , " << m_Desc.BaseColor.a << " ]\n";
        fout << "  Roughness: " << m_Desc.Roughness << "\n";
        fout << "  Metallic: " << m_Desc.Metallic << "\n";
        fout << "  NormalStrength: " << m_Desc.NormalStrength << "\n";
        fout << "  ClearcoatStrength: " << m_Desc.ClearcoatStrength << "\n";
        fout << "  ClearcoatRoughness: " << m_Desc.ClearcoatRoughness << "\n";
        fout << "  AnisotropyStrength: " << m_Desc.AnisotropyStrength << "\n";
        fout << "  AnisotropyRotation: " << m_Desc.AnisotropyRotation << "\n";
        fout << "  SheenEnabled: " << (m_Desc.SheenEnabled ? "true" : "false") << "\n";
        fout << "  SheenColor: [ " << m_Desc.SheenColor.r << " , " << m_Desc.SheenColor.g << " , " << m_Desc.SheenColor.b << " ]\n";
        fout << "  SheenRoughness: " << m_Desc.SheenRoughness << "\n";
        fout << "  SubsurfaceEnabled: " << (m_Desc.SubsurfaceEnabled ? "true" : "false") << "\n";
        fout << "  SubsurfaceColor: [ " << m_Desc.SubsurfaceColor.r << " , " << m_Desc.SubsurfaceColor.g << " , " << m_Desc.SubsurfaceColor.b << " ]\n";
        fout << "  SubsurfaceRadius: " << m_Desc.SubsurfaceRadius << "\n";
        fout << "  AbsorptionEnabled: " << (m_Desc.AbsorptionEnabled ? "true" : "false") << "\n";
        fout << "  AbsorptionColor: [ " << m_Desc.AbsorptionColor.r << " , " << m_Desc.AbsorptionColor.g << " , " << m_Desc.AbsorptionColor.b << " ]\n";
        fout << "  Dispersion: " << m_Desc.Dispersion << "\n";
        fout << "  AO: " << m_Desc.AO << "\n";
        fout << "  EmissiveColor: [ " << m_Desc.EmissiveColor.r << " , " << m_Desc.EmissiveColor.g << " , " << m_Desc.EmissiveColor.b << " ]\n";
        fout << "  EmissiveIntensity: " << m_Desc.EmissiveIntensity << "\n";
        fout << "  UVScale: [ " << m_Desc.UVScale.x << " , " << m_Desc.UVScale.y << " ]\n";
        fout << "  UVOffset: [ " << m_Desc.UVOffset.x << " , " << m_Desc.UVOffset.y << " ]\n";
        fout << "  ShadingModel: " << static_cast<uint32_t>(m_Desc.ShadingModel) << "\n";
        fout << "  ReliefMode: " << MaterialReliefModeToString(m_Desc.ReliefMode) << "\n";
        fout << "  HeightScale: " << m_Desc.HeightScale << "\n";
        fout << "  ParallaxMinSteps: " << m_Desc.ParallaxMinSteps << "\n";
        fout << "  ParallaxMaxSteps: " << m_Desc.ParallaxMaxSteps << "\n";
        fout << "  ParallaxReferencePlane: " << m_Desc.ParallaxReferencePlane << "\n";
        fout << "  POMSelfShadowStrength: " << m_Desc.POMSelfShadowStrength << "\n";
        fout << "  DisplacementMagnitude: " << m_Desc.DisplacementMagnitude << "\n";
        fout << "  DisplacementCenter: " << m_Desc.DisplacementCenter << "\n";
        fout << "  PackORMHeightInAlpha: " << (m_Desc.PackORMHeightInAlpha ? "true" : "false") << "\n";
        fout << "  UseHeightMap: " << (m_Desc.UseHeightMap ? "true" : "false") << "\n";
        fout << "  FlipNormalY: " << (m_Desc.FlipNormalY ? "true" : "false") << "\n";
        fout << "  Specular: " << m_Desc.Specular << "\n";
        fout << "  MicroShadowStrength: " << m_Desc.MicroShadowStrength << "\n";
        fout << "  SpecularAAStrength: " << m_Desc.SpecularAAStrength << "\n";
        fout << "  EnablePOMPixelDepthOffset: " << (m_Desc.EnablePOMPixelDepthOffset ? "true" : "false") << "\n";
        fout << "  PixelDepthOffsetScale: " << m_Desc.PixelDepthOffsetScale << "\n";
        fout << "  MaterialShadingModel: " << MaterialShadingModelToString(m_Desc.MaterialShadingModel) << "\n";

        if (!m_Desc.AlbedoPath.empty()) fout << "  AlbedoPath: " << reference(m_Desc.AlbedoPath) << "\n";
        if (!m_Desc.NormalPath.empty()) fout << "  NormalPath: " << reference(m_Desc.NormalPath) << "\n";
        if (!m_Desc.RoughnessPath.empty()) fout << "  RoughnessPath: " << reference(m_Desc.RoughnessPath) << "\n";
        if (!m_Desc.MetallicPath.empty()) fout << "  MetallicPath: " << reference(m_Desc.MetallicPath) << "\n";
        if (!m_Desc.AOPath.empty()) fout << "  AOPath: " << reference(m_Desc.AOPath) << "\n";
        if (!m_Desc.EmissivePath.empty()) fout << "  EmissivePath: " << reference(m_Desc.EmissivePath) << "\n";
        if (!m_Desc.HeightPath.empty()) fout << "  HeightPath: " << reference(m_Desc.HeightPath) << "\n";

        return pathsValid && FileSystem::WriteIdentifiedTextFile(filepath, fout.str());
    }

    bool RHIMaterial::Load(const std::filesystem::path& filepath) {
        std::string content = Kite::FileSystem::ReadTextFile(filepath);
        if (content.empty()) {
            KITE_CORE_ERROR("RHIMaterial::Load: Could not read material '{0}'", filepath.string());
            return false;
        }
        std::string extension = filepath.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if ((extension == ".kiteasset" || extension.empty() || content.find("Material {") != std::string::npos || content.find("Material{") != std::string::npos) &&
            !BlockText::IsUnversionedFlatDocument(content, "Material")) {
            KITE_CORE_ERROR("RHIMaterial::Load: Unsupported structured, versioned or malformed material '{0}'", filepath.string());
            return false;
        }

        const auto name = m_Desc.Name;
        m_Desc = RHIMaterialDesc{};
        m_Desc.Name = name;
        m_Textures.fill(nullptr);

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
                if (trimmed.rfind("name:", 0) == 0) m_Desc.Name = Unquote(Trim(trimmed.substr(5)));
                else if (trimmed.rfind("surfaceType:", 0) == 0) m_Desc.SurfaceType = StringToSurfaceType(Unquote(Trim(trimmed.substr(12))));
                else if (trimmed.rfind("cullMode:", 0) == 0) m_Desc.CullMode = StringToCullMode(Unquote(Trim(trimmed.substr(9))));
                else if (trimmed.rfind("alphaCutoff:", 0) == 0) { try { m_Desc.AlphaCutoff = std::clamp(std::stof(Trim(trimmed.substr(12))), 0.0f, 1.0f); } catch (...) {} }
                else if (trimmed.rfind("depthWrite:", 0) == 0) m_Desc.DepthWrite = parseBool(trimmed.substr(11));
                else if (trimmed.rfind("clearcoatMap:", 0) == 0) m_Desc.ClearcoatPath = Unquote(Trim(trimmed.substr(13)));
                else if (trimmed.rfind("useClearcoatMap:", 0) == 0) {
                    if (parseBool(trimmed.substr(16))) m_Desc.TextureEnableMask |= 1u << 6;
                    else m_Desc.TextureEnableMask &= ~(1u << 6);
                } else if (trimmed.rfind("anisotropyFlowMap:", 0) == 0) m_Desc.AnisotropyFlowPath = Unquote(Trim(trimmed.substr(18)));
                else if (trimmed.rfind("useAnisotropyFlowMap:", 0) == 0) {
                    if (parseBool(trimmed.substr(21))) m_Desc.TextureEnableMask |= 1u << 7;
                    else m_Desc.TextureEnableMask &= ~(1u << 7);
                } else if (trimmed.rfind("detailNormalMap:", 0) == 0) m_Desc.DetailNormalPath = Unquote(Trim(trimmed.substr(16)));
                else if (trimmed.rfind("useDetailNormalMap:", 0) == 0) {
                    if (parseBool(trimmed.substr(19))) m_Desc.TextureEnableMask |= 1u << 8;
                    else m_Desc.TextureEnableMask &= ~(1u << 8);
                } else if (trimmed.rfind("detailMaskMap:", 0) == 0) m_Desc.DetailMaskPath = Unquote(Trim(trimmed.substr(14)));
                else if (trimmed.rfind("useDetailMaskMap:", 0) == 0) {
                    if (parseBool(trimmed.substr(17))) m_Desc.TextureEnableMask |= 1u << 9;
                    else m_Desc.TextureEnableMask &= ~(1u << 9);
                } else if (trimmed.rfind("heightMap:", 0) == 0) {
                    m_Desc.HeightPath = Unquote(Trim(trimmed.substr(10)));
                    if (!m_Desc.HeightPath.empty()) m_Desc.UseHeightMap = true;
                } else if (trimmed.rfind("useHeightMap:", 0) == 0) {
                    const bool en = parseBool(trimmed.substr(13));
                    m_Desc.UseHeightMap = en;
                    if (en) m_Desc.TextureEnableMask |= 1u << 10;
                    else m_Desc.TextureEnableMask &= ~(1u << 10);
                } else if (trimmed.rfind("reliefMode:", 0) == 0) m_Desc.ReliefMode = StringToMaterialReliefMode(Unquote(Trim(trimmed.substr(11))));
                else if (trimmed.rfind("heightScale:", 0) == 0) { try { SetHeightScale(std::stof(Trim(trimmed.substr(12)))); } catch (...) {} }
                else if (trimmed.rfind("parallaxMinSteps:", 0) == 0) { try { SetParallaxMinSteps(std::stoi(Trim(trimmed.substr(17)))); } catch (...) {} }
                else if (trimmed.rfind("parallaxMaxSteps:", 0) == 0) { try { SetParallaxMaxSteps(std::stoi(Trim(trimmed.substr(17)))); } catch (...) {} }
                else if (trimmed.rfind("parallaxReferencePlane:", 0) == 0) { try { SetParallaxReferencePlane(std::stof(Trim(trimmed.substr(23)))); } catch (...) {} }
                else if (trimmed.rfind("pomSelfShadowStrength:", 0) == 0) { try { SetPOMSelfShadowStrength(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
                else if (trimmed.rfind("displacementMagnitude:", 0) == 0) { try { SetDisplacementMagnitude(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
                else if (trimmed.rfind("displacementCenter:", 0) == 0) { try { SetDisplacementCenter(std::stof(Trim(trimmed.substr(19)))); } catch (...) {} }
                else if (trimmed.rfind("packORMHeightInAlpha:", 0) == 0) m_Desc.PackORMHeightInAlpha = parseBool(trimmed.substr(21));
                else if (trimmed.rfind("flipNormalY:", 0) == 0) m_Desc.FlipNormalY = parseBool(trimmed.substr(12));
                else if (trimmed.rfind("specular:", 0) == 0) { try { SetSpecular(std::stof(Trim(trimmed.substr(9)))); } catch (...) {} }
                else if (trimmed.rfind("microShadowStrength:", 0) == 0) { try { SetMicroShadowStrength(std::stof(Trim(trimmed.substr(20)))); } catch (...) {} }
                else if (trimmed.rfind("specularAAStrength:", 0) == 0) { try { SetSpecularAAStrength(std::stof(Trim(trimmed.substr(19)))); } catch (...) {} }
                else if (trimmed.rfind("enablePOMPixelDepthOffset:", 0) == 0) m_Desc.EnablePOMPixelDepthOffset = parseBool(trimmed.substr(26));
                else if (trimmed.rfind("pixelDepthOffsetScale:", 0) == 0) { try { SetPixelDepthOffsetScale(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
                else if (trimmed.rfind("materialShadingModel:", 0) == 0) m_Desc.MaterialShadingModel = StringToMaterialShadingModel(Unquote(Trim(trimmed.substr(21))));
                else if (trimmed.rfind("detailNormalStrength:", 0) == 0) { try { m_Desc.DetailNormalStrength = std::stof(Trim(trimmed.substr(21))); } catch (...) {} }
                else if (trimmed.rfind("detailUVScale:", 0) == 0) std::sscanf(trimmed.c_str(), "detailUVScale: [ %f , %f ]", &m_Desc.DetailUVScale.x, &m_Desc.DetailUVScale.y);
                else if (trimmed.rfind("detailUVOffset:", 0) == 0) std::sscanf(trimmed.c_str(), "detailUVOffset: [ %f , %f ]", &m_Desc.DetailUVOffset.x, &m_Desc.DetailUVOffset.y);
                else if (trimmed.rfind("refractionEnabled:", 0) == 0) m_Desc.RefractionEnabled = parseBool(trimmed.substr(18));
                else if (trimmed.rfind("refractionStrength:", 0) == 0) { try { m_Desc.RefractionStrength = std::stof(Trim(trimmed.substr(19))); } catch (...) {} }
                else if (trimmed.rfind("refractionIOR:", 0) == 0) { try { m_Desc.RefractionIOR = std::stof(Trim(trimmed.substr(14))); } catch (...) {} }
                else if (trimmed.rfind("refractionThickness:", 0) == 0) { try { m_Desc.RefractionThickness = std::stof(Trim(trimmed.substr(20))); } catch (...) {} }
                else if (trimmed.rfind("refractionTint:", 0) == 0) std::sscanf(trimmed.c_str(), "refractionTint: [ %f , %f , %f ]", &m_Desc.RefractionTint.x, &m_Desc.RefractionTint.y, &m_Desc.RefractionTint.z);
                else if (trimmed.rfind("clearcoatStrength:", 0) == 0) { try { m_Desc.ClearcoatStrength = std::stof(Trim(trimmed.substr(18))); } catch (...) {} }
                else if (trimmed.rfind("clearcoatRoughness:", 0) == 0) { try { m_Desc.ClearcoatRoughness = std::stof(Trim(trimmed.substr(19))); } catch (...) {} }
                else if (trimmed.rfind("anisotropyStrength:", 0) == 0) { try { m_Desc.AnisotropyStrength = std::stof(Trim(trimmed.substr(19))); } catch (...) {} }
                else if (trimmed.rfind("anisotropyRotation:", 0) == 0) { try { m_Desc.AnisotropyRotation = std::stof(Trim(trimmed.substr(19))); } catch (...) {} }
                else if (trimmed.rfind("sheenEnabled:", 0) == 0) m_Desc.SheenEnabled = parseBool(trimmed.substr(13));
                else if (trimmed.rfind("sheenColor:", 0) == 0) {
                    float r = 1, g = 1, b = 1;
                    std::sscanf(trimmed.c_str(), "sheenColor: [ %f , %f , %f ]", &r, &g, &b);
                    m_Desc.SheenColor = glm::clamp(glm::vec3(r, g, b), glm::vec3(0.0f), glm::vec3(1.0f));
                } else if (trimmed.rfind("sheenRoughness:", 0) == 0) {
                    try { m_Desc.SheenRoughness = std::clamp(std::stof(Trim(trimmed.substr(15))), 0.01f, 1.0f); } catch (...) {}
                } else if (trimmed.rfind("subsurfaceEnabled:", 0) == 0) m_Desc.SubsurfaceEnabled = parseBool(trimmed.substr(18));
                else if (trimmed.rfind("subsurfaceColor:", 0) == 0) {
                    float r = 1, g = 1, b = 1;
                    std::sscanf(trimmed.c_str(), "subsurfaceColor: [ %f , %f , %f ]", &r, &g, &b);
                    m_Desc.SubsurfaceColor = glm::clamp(glm::vec3(r, g, b), glm::vec3(0.0f), glm::vec3(1.0f));
                } else if (trimmed.rfind("subsurfaceRadius:", 0) == 0) {
                    try { m_Desc.SubsurfaceRadius = std::clamp(std::stof(Trim(trimmed.substr(17))), 0.0f, 16.0f); } catch (...) {}
                } else if (trimmed.rfind("absorptionEnabled:", 0) == 0) m_Desc.AbsorptionEnabled = parseBool(trimmed.substr(18));
                else if (trimmed.rfind("absorptionColor:", 0) == 0) {
                    float r = 0, g = 0, b = 0;
                    std::sscanf(trimmed.c_str(), "absorptionColor: [ %f , %f , %f ]", &r, &g, &b);
                    m_Desc.AbsorptionColor = glm::max(glm::vec3(r, g, b), glm::vec3(0.0f));
                } else if (trimmed.rfind("dispersion:", 0) == 0) {
                    try { m_Desc.Dispersion = std::clamp(std::stof(Trim(trimmed.substr(11))), 0.0f, 1.0f); } catch (...) {}
                } else if (trimmed.rfind("renderQueue:", 0) == 0) {
                    try { m_Desc.RenderQueue = std::stoi(Trim(trimmed.substr(12))); } catch (...) {}
                } else if (trimmed.rfind("specularHighlights:", 0) == 0) m_Desc.EnableSpecularHighlights = parseBool(trimmed.substr(19));
                else if (trimmed.rfind("environmentReflections:", 0) == 0) m_Desc.EnableEnvironmentReflections = parseBool(trimmed.substr(23));
                else if (trimmed.rfind("useORMMap:", 0) == 0) m_Desc.UseORMMap = parseBool(trimmed.substr(10));
                else if (trimmed.rfind("useAlbedoMap:", 0) == 0) {
                    if (parseBool(trimmed.substr(13))) m_Desc.TextureEnableMask |= 1u << 0;
                    else m_Desc.TextureEnableMask &= ~(1u << 0);
                } else if (trimmed.rfind("useNormalMap:", 0) == 0) {
                    if (parseBool(trimmed.substr(13))) m_Desc.TextureEnableMask |= 1u << 1;
                    else m_Desc.TextureEnableMask &= ~(1u << 1);
                } else if (trimmed.rfind("useRoughnessMap:", 0) == 0) {
                    if (parseBool(trimmed.substr(16))) m_Desc.TextureEnableMask |= 1u << 2;
                    else m_Desc.TextureEnableMask &= ~(1u << 2);
                } else if (trimmed.rfind("useMetallicMap:", 0) == 0) {
                    if (parseBool(trimmed.substr(15))) m_Desc.TextureEnableMask |= 1u << 3;
                    else m_Desc.TextureEnableMask &= ~(1u << 3);
                } else if (trimmed.rfind("useAOMap:", 0) == 0) {
                    if (parseBool(trimmed.substr(9))) m_Desc.TextureEnableMask |= 1u << 4;
                    else m_Desc.TextureEnableMask &= ~(1u << 4);
                } else if (trimmed.rfind("useEmissiveMap:", 0) == 0) {
                    if (parseBool(trimmed.substr(15))) m_Desc.TextureEnableMask |= 1u << 5;
                    else m_Desc.TextureEnableMask &= ~(1u << 5);
                } else if (trimmed.rfind("roughnessMap:", 0) == 0) m_Desc.RoughnessPath = Unquote(Trim(trimmed.substr(13)));
                else if (trimmed.rfind("metallicMap:", 0) == 0) m_Desc.MetallicPath = Unquote(Trim(trimmed.substr(12)));
                else if (trimmed.rfind("emissiveMap:", 0) == 0) m_Desc.EmissivePath = Unquote(Trim(trimmed.substr(12)));
                else if (trimmed.rfind("ormMap:", 0) == 0) m_Desc.ORMPath = Unquote(Trim(trimmed.substr(7)));
                else if (trimmed.rfind("textureMode:", 0) == 0) m_Desc.TextureMode = StringToTextureMode(Unquote(Trim(trimmed.substr(12))));
                else if (trimmed.rfind("albedoColor:", 0) == 0) {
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
                            m_Desc.BaseColor = glm::vec4(r / 255.0f, g / 255.0f, b / 255.0f, 1.0f);
                        } else if (h.size() == 8) {
                            uint32_t r = (hexCharToInt(h[0]) << 4) | hexCharToInt(h[1]);
                            uint32_t g = (hexCharToInt(h[2]) << 4) | hexCharToInt(h[3]);
                            uint32_t b = (hexCharToInt(h[4]) << 4) | hexCharToInt(h[5]);
                            uint32_t a = (hexCharToInt(h[6]) << 4) | hexCharToInt(h[7]);
                            m_Desc.BaseColor = glm::vec4(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
                        }
                    } else {
                        float r = 1, g = 1, b = 1, a = 1;
                        std::sscanf(val.c_str(), "[ %f , %f , %f , %f ]", &r, &g, &b, &a);
                        m_Desc.BaseColor = glm::vec4(r, g, b, a);
                    }
                } else if (trimmed.rfind("albedoMap:", 0) == 0) m_Desc.AlbedoPath = Unquote(Trim(trimmed.substr(10)));
                else if (trimmed.rfind("metallic:", 0) == 0) { try { SetMetallic(std::stof(Trim(trimmed.substr(9)))); } catch (...) {} }
                else if (trimmed.rfind("roughness:", 0) == 0) { try { SetRoughness(std::stof(Trim(trimmed.substr(10)))); } catch (...) {} }
                else if (trimmed.rfind("normalMap:", 0) == 0) m_Desc.NormalPath = Unquote(Trim(trimmed.substr(10)));
                else if (trimmed.rfind("normalStrength:", 0) == 0) { try { m_Desc.NormalStrength = std::stof(Trim(trimmed.substr(15))); } catch (...) {} }
                else if (trimmed.rfind("uvScale:", 0) == 0 || trimmed.rfind("uvTiling:", 0) == 0) {
                    float x = 1, y = 1;
                    const char* fmt = (trimmed.rfind("uvTiling:", 0) == 0) ? "uvTiling: [ %f , %f ]" : "uvScale: [ %f , %f ]";
                    std::sscanf(trimmed.c_str(), fmt, &x, &y);
                    m_Desc.UVScale = glm::vec2(x, y);
                } else if (trimmed.rfind("uvOffset:", 0) == 0) {
                    float x = 0, y = 0;
                    std::sscanf(trimmed.c_str(), "uvOffset: [ %f , %f ]", &x, &y);
                    m_Desc.UVOffset = glm::vec2(x, y);
                } else if (trimmed.rfind("occlusionMap:", 0) == 0 || trimmed.rfind("aoMap:", 0) == 0) {
                    size_t colon = trimmed.find(':');
                    m_Desc.AOPath = Unquote(Trim(trimmed.substr(colon + 1)));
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
                            m_Desc.EmissiveColor = glm::vec3(r / 255.0f, g / 255.0f, b / 255.0f);
                        }
                    } else {
                        float r = 0, g = 0, b = 0;
                        std::sscanf(val.c_str(), "[ %f , %f , %f ]", &r, &g, &b);
                        m_Desc.EmissiveColor = glm::vec3(r, g, b);
                    }
                } else if (trimmed.rfind("emissionIntensity:", 0) == 0) {
                    try { m_Desc.EmissiveIntensity = std::stof(Trim(trimmed.substr(18))); } catch (...) {}
                }
            }
            if (!m_Desc.UseHeightMap) m_Desc.TextureEnableMask &= ~(1u << 10);
            if (m_Desc.TextureMode == Kite::TextureMode::PackedORM) m_Desc.ShadingModel = RHIShadingModel::PackedORMTexturedPBR;
            else {
                for (uint32_t i = 0; i < static_cast<uint32_t>(RHITextureSlot::Count); ++i) {
                    if ((m_Desc.TextureEnableMask & (1u << i)) && !GetTexturePath(static_cast<RHITextureSlot>(i)).empty()) {
                        m_Desc.ShadingModel = RHIShadingModel::TexturedPBR;
                    }
                }
            }
            return true;
        }

        std::string line;
        bool inSection = false;
        std::istringstream stream(content);
        while (std::getline(stream, line)) {
            std::string trimmed = Trim(line);
            if (trimmed.empty() || trimmed[0] == '#') continue;

            if (trimmed == "RHIMaterial:" || trimmed == "MaterialAsset:" || trimmed == "MaterialComponent:") {
                inSection = true;
                continue;
            }
            if (!inSection) continue;

            if (trimmed.rfind("Name:", 0) == 0) m_Desc.Name = Trim(trimmed.substr(5));
            else if (trimmed.rfind("SurfaceType:", 0) == 0) m_Desc.SurfaceType = StringToSurfaceType(Trim(trimmed.substr(12)));
            else if (trimmed.rfind("CullMode:", 0) == 0) m_Desc.CullMode = StringToCullMode(Trim(trimmed.substr(9)));
            else if (trimmed.rfind("AlphaCutoff:", 0) == 0) { try { m_Desc.AlphaCutoff = std::clamp(std::stof(Trim(trimmed.substr(12))), 0.0f, 1.0f); } catch (...) {} }
            else if (trimmed.rfind("DepthWrite:", 0) == 0) {
                std::string val = Trim(trimmed.substr(11));
                m_Desc.DepthWrite = (val == "true" || val == "1");
            } else if (trimmed.rfind("BaseColor:", 0) == 0 || trimmed.rfind("AlbedoColor:", 0) == 0) {
                float r = 1, g = 1, b = 1, a = 1;
                const char* fmt = (trimmed.rfind("BaseColor:", 0) == 0) ? "BaseColor: [ %f , %f , %f , %f ]" : "AlbedoColor: [ %f , %f , %f , %f ]";
                std::sscanf(trimmed.c_str(), fmt, &r, &g, &b, &a);
                m_Desc.BaseColor = glm::vec4(r, g, b, a);
            } else if (trimmed.rfind("Roughness:", 0) == 0) { try { SetRoughness(std::stof(Trim(trimmed.substr(10)))); } catch (...) {} }
            else if (trimmed.rfind("Metallic:", 0) == 0) { try { SetMetallic(std::stof(Trim(trimmed.substr(9)))); } catch (...) {} }
            else if (trimmed.rfind("NormalStrength:", 0) == 0) { try { m_Desc.NormalStrength = std::stof(Trim(trimmed.substr(15))); } catch (...) {} }
            else if (trimmed.rfind("AO:", 0) == 0) { try { SetAO(std::stof(Trim(trimmed.substr(3)))); } catch (...) {} }
            else if (trimmed.rfind("EmissiveColor:", 0) == 0 || trimmed.rfind("EmissionColor:", 0) == 0) {
                float r = 0, g = 0, b = 0;
                const char* fmt = (trimmed.rfind("EmissiveColor:", 0) == 0) ? "EmissiveColor: [ %f , %f , %f ]" : "EmissionColor: [ %f , %f , %f ]";
                std::sscanf(trimmed.c_str(), fmt, &r, &g, &b);
                m_Desc.EmissiveColor = glm::vec3(r, g, b);
            } else if (trimmed.rfind("EmissiveIntensity:", 0) == 0 || trimmed.rfind("EmissionIntensity:", 0) == 0) {
                size_t colon = trimmed.find(':');
                try { m_Desc.EmissiveIntensity = std::stof(Trim(trimmed.substr(colon + 1))); } catch (...) {}
            } else if (trimmed.rfind("UVScale:", 0) == 0) {
                float x = 1, y = 1;
                std::sscanf(trimmed.c_str(), "UVScale: [ %f , %f ]", &x, &y);
                m_Desc.UVScale = glm::vec2(x, y);
            } else if (trimmed.rfind("UVOffset:", 0) == 0) {
                float x = 0, y = 0;
                std::sscanf(trimmed.c_str(), "UVOffset: [ %f , %f ]", &x, &y);
                m_Desc.UVOffset = glm::vec2(x, y);
            } else if (trimmed.rfind("ShadingModel:", 0) == 0) m_Desc.ShadingModel = static_cast<RHIShadingModel>(std::stoul(Trim(trimmed.substr(13))));
            else if (trimmed.rfind("AlbedoPath:", 0) == 0) m_Desc.AlbedoPath = Trim(trimmed.substr(11));
            else if (trimmed.rfind("NormalPath:", 0) == 0) m_Desc.NormalPath = Trim(trimmed.substr(11));
            else if (trimmed.rfind("RoughnessPath:", 0) == 0) m_Desc.RoughnessPath = Trim(trimmed.substr(14));
            else if (trimmed.rfind("MetallicPath:", 0) == 0) m_Desc.MetallicPath = Trim(trimmed.substr(13));
            else if (trimmed.rfind("AOPath:", 0) == 0) m_Desc.AOPath = Trim(trimmed.substr(7));
            else if (trimmed.rfind("EmissivePath:", 0) == 0) m_Desc.EmissivePath = Trim(trimmed.substr(13));
            else if (trimmed.rfind("HeightPath:", 0) == 0) {
                m_Desc.HeightPath = Trim(trimmed.substr(11));
                if (!m_Desc.HeightPath.empty()) m_Desc.UseHeightMap = true;
            } else if (trimmed.rfind("UseHeightMap:", 0) == 0) {
                m_Desc.UseHeightMap = (Trim(trimmed.substr(13)) == "true");
            } else if (trimmed.rfind("ReliefMode:", 0) == 0) m_Desc.ReliefMode = StringToMaterialReliefMode(Trim(trimmed.substr(11)));
            else if (trimmed.rfind("HeightScale:", 0) == 0) { try { SetHeightScale(std::stof(Trim(trimmed.substr(12)))); } catch (...) {} }
            else if (trimmed.rfind("ParallaxMinSteps:", 0) == 0) { try { SetParallaxMinSteps(std::stoi(Trim(trimmed.substr(17)))); } catch (...) {} }
            else if (trimmed.rfind("ParallaxMaxSteps:", 0) == 0) { try { SetParallaxMaxSteps(std::stoi(Trim(trimmed.substr(17)))); } catch (...) {} }
            else if (trimmed.rfind("ParallaxReferencePlane:", 0) == 0) { try { SetParallaxReferencePlane(std::stof(Trim(trimmed.substr(23)))); } catch (...) {} }
            else if (trimmed.rfind("POMSelfShadowStrength:", 0) == 0) { try { SetPOMSelfShadowStrength(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
            else if (trimmed.rfind("DisplacementMagnitude:", 0) == 0) { try { SetDisplacementMagnitude(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
            else if (trimmed.rfind("DisplacementCenter:", 0) == 0) { try { SetDisplacementCenter(std::stof(Trim(trimmed.substr(19)))); } catch (...) {} }
            else if (trimmed.rfind("PackORMHeightInAlpha:", 0) == 0) m_Desc.PackORMHeightInAlpha = (Trim(trimmed.substr(21)) == "true");
            else if (trimmed.rfind("FlipNormalY:", 0) == 0) m_Desc.FlipNormalY = (Trim(trimmed.substr(12)) == "true");
            else if (trimmed.rfind("Specular:", 0) == 0) { try { SetSpecular(std::stof(Trim(trimmed.substr(9)))); } catch (...) {} }
            else if (trimmed.rfind("MicroShadowStrength:", 0) == 0) { try { SetMicroShadowStrength(std::stof(Trim(trimmed.substr(20)))); } catch (...) {} }
            else if (trimmed.rfind("SpecularAAStrength:", 0) == 0) { try { SetSpecularAAStrength(std::stof(Trim(trimmed.substr(19)))); } catch (...) {} }
            else if (trimmed.rfind("EnablePOMPixelDepthOffset:", 0) == 0) m_Desc.EnablePOMPixelDepthOffset = (Trim(trimmed.substr(26)) == "true");
            else if (trimmed.rfind("PixelDepthOffsetScale:", 0) == 0) { try { SetPixelDepthOffsetScale(std::stof(Trim(trimmed.substr(22)))); } catch (...) {} }
            else if (trimmed.rfind("MaterialShadingModel:", 0) == 0) m_Desc.MaterialShadingModel = StringToMaterialShadingModel(Trim(trimmed.substr(21)));
            else if (trimmed.rfind("ClearcoatStrength:", 0) == 0) { try { m_Desc.ClearcoatStrength = std::stof(Trim(trimmed.substr(18))); } catch (...) {} }
            else if (trimmed.rfind("ClearcoatRoughness:", 0) == 0) { try { m_Desc.ClearcoatRoughness = std::stof(Trim(trimmed.substr(19))); } catch (...) {} }
            else if (trimmed.rfind("AnisotropyStrength:", 0) == 0) { try { m_Desc.AnisotropyStrength = std::stof(Trim(trimmed.substr(19))); } catch (...) {} }
            else if (trimmed.rfind("AnisotropyRotation:", 0) == 0) { try { m_Desc.AnisotropyRotation = std::stof(Trim(trimmed.substr(19))); } catch (...) {} }
            else if (trimmed.rfind("SheenEnabled:", 0) == 0 || trimmed.rfind("sheenEnabled:", 0) == 0) {
                size_t colon = trimmed.find(':');
                m_Desc.SheenEnabled = (Trim(trimmed.substr(colon + 1)) == "true");
            } else if (trimmed.rfind("SheenColor:", 0) == 0 || trimmed.rfind("sheenColor:", 0) == 0) {
                size_t colon = trimmed.find(':');
                float r = 1, g = 1, b = 1;
                std::sscanf(trimmed.substr(colon + 1).c_str(), " [ %f , %f , %f ]", &r, &g, &b);
                m_Desc.SheenColor = glm::clamp(glm::vec3(r, g, b), glm::vec3(0.0f), glm::vec3(1.0f));
            } else if (trimmed.rfind("SheenRoughness:", 0) == 0 || trimmed.rfind("sheenRoughness:", 0) == 0) {
                size_t colon = trimmed.find(':');
                try { m_Desc.SheenRoughness = std::clamp(std::stof(Trim(trimmed.substr(colon + 1))), 0.01f, 1.0f); } catch (...) {}
            } else if (trimmed.rfind("SubsurfaceEnabled:", 0) == 0 || trimmed.rfind("subsurfaceEnabled:", 0) == 0) {
                size_t colon = trimmed.find(':');
                m_Desc.SubsurfaceEnabled = (Trim(trimmed.substr(colon + 1)) == "true");
            } else if (trimmed.rfind("SubsurfaceColor:", 0) == 0 || trimmed.rfind("subsurfaceColor:", 0) == 0) {
                size_t colon = trimmed.find(':');
                float r = 1, g = 1, b = 1;
                std::sscanf(trimmed.substr(colon + 1).c_str(), " [ %f , %f , %f ]", &r, &g, &b);
                m_Desc.SubsurfaceColor = glm::clamp(glm::vec3(r, g, b), glm::vec3(0.0f), glm::vec3(1.0f));
            } else if (trimmed.rfind("SubsurfaceRadius:", 0) == 0 || trimmed.rfind("subsurfaceRadius:", 0) == 0) {
                size_t colon = trimmed.find(':');
                try { m_Desc.SubsurfaceRadius = std::clamp(std::stof(Trim(trimmed.substr(colon + 1))), 0.0f, 16.0f); } catch (...) {}
            } else if (trimmed.rfind("AbsorptionEnabled:", 0) == 0 || trimmed.rfind("absorptionEnabled:", 0) == 0) {
                size_t colon = trimmed.find(':');
                m_Desc.AbsorptionEnabled = (Trim(trimmed.substr(colon + 1)) == "true");
            } else if (trimmed.rfind("AbsorptionColor:", 0) == 0 || trimmed.rfind("absorptionColor:", 0) == 0) {
                size_t colon = trimmed.find(':');
                float r = 0, g = 0, b = 0;
                std::sscanf(trimmed.substr(colon + 1).c_str(), " [ %f , %f , %f ]", &r, &g, &b);
                m_Desc.AbsorptionColor = glm::max(glm::vec3(r, g, b), glm::vec3(0.0f));
            } else if (trimmed.rfind("Dispersion:", 0) == 0 || trimmed.rfind("dispersion:", 0) == 0) {
                size_t colon = trimmed.find(':');
                try { m_Desc.Dispersion = std::clamp(std::stof(Trim(trimmed.substr(colon + 1))), 0.0f, 1.0f); } catch (...) {}
            }
        }
        return true;
    }

    std::shared_ptr<RHIMaterial> RHIMaterial::LoadFromFile(const std::filesystem::path& filepath) {
        auto mat = std::make_shared<RHIMaterial>(filepath.stem().string());
        if (mat->Load(filepath)) {
            return mat;
        }
        return nullptr;
    }

} // namespace Kite::RHI
