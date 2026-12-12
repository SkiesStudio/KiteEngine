#include <Kite/MaterialComponentCodec.hpp>
#include <Kite/Components.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/ShaderPropertyPersistence.hpp>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <cstdio>
namespace Kite {
    static std::string Trim(const std::string& value) {
        const auto first=value.find_first_not_of(" \t\r\n");
        if(first==std::string::npos)return {};
        return value.substr(first,value.find_last_not_of(" \t\r\n")-first+1);
    }
    static bool IsGraphMaterialAssetPath(const std::string& rawPath) {
        if (rawPath.empty()) return false;
        const auto resolved = FileSystem::ResolveAssetPath(PathFromUtf8(rawPath));
        const auto fmt = MaterialGraphSession::InspectMaterialAssetFile(resolved);
        return fmt == MaterialAssetFormat::Graph || fmt == MaterialAssetFormat::Instance;
    }
    static bool IsGraphMaterialHandle(UUID handle) {
        if (handle == 0) return false;
        const auto resolved = AssetManager::GetAssetPath(handle);
        if (resolved.empty()) return false;
        const auto fmt = MaterialGraphSession::InspectMaterialAssetFile(FileSystem::ResolveAssetPath(resolved));
        return fmt == MaterialAssetFormat::Graph || fmt == MaterialAssetFormat::Instance;
    }
    static const char* GraphOverrideTypeName(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float:  return "Float";
            case MaterialValueType::Float2: return "Float2";
            case MaterialValueType::Float3: return "Float3";
            case MaterialValueType::Float4: return "Float4";
        }
        return "Float";
    }
    static bool ParseGraphOverrideType(std::string_view token, MaterialValueType& outType, size_t& outCount) {
        if (token == "Float")  { outType = MaterialValueType::Float;  outCount = 1; return true; }
        if (token == "Float2") { outType = MaterialValueType::Float2; outCount = 2; return true; }
        if (token == "Float3") { outType = MaterialValueType::Float3; outCount = 3; return true; }
        if (token == "Float4") { outType = MaterialValueType::Float4; outCount = 4; return true; }
        return false;
    }
    static bool ParseGraphOverrideLine(std::string_view payload, std::string& outName, MaterialValue& outValue) {
        std::istringstream iss{std::string(payload)};
        std::string name;
        if (!(iss >> std::quoted(name)) || name.empty()) return false;
        std::string typeToken;
        if (!(iss >> typeToken)) return false;
        MaterialValueType type = MaterialValueType::Float;
        size_t count = 1;
        if (!ParseGraphOverrideType(typeToken, type, count)) return false;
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
    void WriteMaterialComponent(std::ostream& stream,const MaterialComponent& mat) {
        std::ostringstream ss;

        ss << "    MaterialComponent:\n";
        if (mat.MaterialHandle!=0)ss<<"      MaterialHandle: "<<static_cast<uint64_t>(mat.MaterialHandle)<<"\n";
        const auto path=!mat.AssetPath.empty()?mat.AssetPath:mat.MaterialAsset?mat.MaterialAsset->GetFilePath().string():std::string{};
        if(!path.empty())ss<<"      AssetPath: "<<path<<"\n";

        ss << "      AlbedoPath: " << mat.AlbedoPath << "\n";
        ss << "      UseAlbedoMap: " << (mat.UseAlbedoMap ? "true" : "false") << "\n";
        ss << "      AlbedoColor: [ " << mat.AlbedoColor.r << " , " << mat.AlbedoColor.g << " , " << mat.AlbedoColor.b << " , " << mat.AlbedoColor.a << " ]\n";
        ss << "      AOPath: " << mat.AOPath << "\n";
        ss << "      EmissivePath: " << mat.EmissivePath << "\n";
        ss << "      ORMPath: " << mat.ORMPath << "\n";
        ss << "      HeightPath: " << mat.HeightPath << "\n";
        ss << "      UseHeightMap: " << (mat.UseHeightMap ? "true" : "false") << "\n";
        ss << "      ReliefMode: " << MaterialReliefModeToString(mat.ReliefMode) << "\n";
        ss << "      HeightScale: " << mat.HeightScale << "\n";
        ss << "      ParallaxMinSteps: " << mat.ParallaxMinSteps << "\n";
        ss << "      ParallaxMaxSteps: " << mat.ParallaxMaxSteps << "\n";
        ss << "      ParallaxReferencePlane: " << mat.ParallaxReferencePlane << "\n";
        ss << "      POMSelfShadowStrength: " << mat.POMSelfShadowStrength << "\n";
        ss << "      DisplacementMagnitude: " << mat.DisplacementMagnitude << "\n";
        ss << "      DisplacementCenter: " << mat.DisplacementCenter << "\n";
        ss << "      PackORMHeightInAlpha: " << (mat.PackORMHeightInAlpha ? "true" : "false") << "\n";
        ss << "      FlipNormalY: " << (mat.FlipNormalY ? "true" : "false") << "\n";
        ss << "      Specular: " << mat.Specular << "\n";
        ss << "      MicroShadowStrength: " << mat.MicroShadowStrength << "\n";
        ss << "      SpecularAAStrength: " << mat.SpecularAAStrength << "\n";
        ss << "      EnablePOMPixelDepthOffset: " << (mat.EnablePOMPixelDepthOffset ? "true" : "false") << "\n";
        ss << "      PixelDepthOffsetScale: " << mat.PixelDepthOffsetScale << "\n";
        ss << "      MaterialShadingModel: " << MaterialShadingModelToString(mat.ShadingModelUE) << "\n";
        ss << "      CustomShaderPath: " << mat.CustomShaderPath << "\n";
        ss << "      TextureMode: " << TextureModeToString(mat.TextureMode) << "\n";
        ss << "      UseAOMap: " << (mat.UseAOMap ? "true" : "false") << "\n";
        ss << "      UseEmissiveMap: " << (mat.UseEmissiveMap ? "true" : "false") << "\n";
        ss << "      UseORMMap: " << (mat.UseORMMap ? "true" : "false") << "\n";
        ss << "      EnableSpecularHighlights: " << (mat.EnableSpecularHighlights ? "true" : "false") << "\n";
        ss << "      EnableEnvironmentReflections: " << (mat.EnableEnvironmentReflections ? "true" : "false") << "\n";
        ss << "      UseCustomShader: " << (mat.UseCustomShader ? "true" : "false") << "\n";
        ss << "      AOStrength: " << mat.AOStrength << "\n";
        ss << "      DetailNormalStrength: " << mat.DetailNormalStrength << "\n";
        ss << "      DetailUVScale: " << "[ " << mat.DetailUVScale.x << " , " << mat.DetailUVScale.y << " ]\n";
        ss << "      DetailUVOffset: " << "[ " << mat.DetailUVOffset.x << " , " << mat.DetailUVOffset.y << " ]\n";
        ss << "      RefractionEnabled: " << (mat.RefractionEnabled?"true":"false") << "\n";
        ss << "      RefractionStrength: " << mat.RefractionStrength << "\n";
        ss << "      RefractionIOR: " << mat.RefractionIOR << "\n";
        ss << "      RefractionThickness: " << mat.RefractionThickness << "\n";
        ss << "      RefractionTint: " << "[ " << mat.RefractionTint.x << " , " << mat.RefractionTint.y << " , " << mat.RefractionTint.z << " ]\n";
        ss << "      ClearcoatStrength: " << mat.ClearcoatStrength << "\n";
        ss << "      ClearcoatRoughness: " << mat.ClearcoatRoughness << "\n";
        ss << "      AnisotropyStrength: " << mat.AnisotropyStrength << "\n";
        ss << "      AnisotropyRotation: " << mat.AnisotropyRotation << "\n";
        ss << "      SheenEnabled: " << (mat.SheenEnabled ? "true" : "false") << "\n";
        ss << "      SheenColor: [ " << mat.SheenColor.r << " , " << mat.SheenColor.g << " , " << mat.SheenColor.b << " ]\n";
        ss << "      SheenRoughness: " << mat.SheenRoughness << "\n";
        ss << "      SubsurfaceEnabled: " << (mat.SubsurfaceEnabled ? "true" : "false") << "\n";
        ss << "      SubsurfaceColor: [ " << mat.SubsurfaceColor.r << " , " << mat.SubsurfaceColor.g << " , " << mat.SubsurfaceColor.b << " ]\n";
        ss << "      SubsurfaceRadius: " << mat.SubsurfaceRadius << "\n";
        ss << "      AbsorptionEnabled: " << (mat.AbsorptionEnabled ? "true" : "false") << "\n";
        ss << "      AbsorptionColor: [ " << mat.AbsorptionColor.r << " , " << mat.AbsorptionColor.g << " , " << mat.AbsorptionColor.b << " ]\n";
        ss << "      Dispersion: " << mat.Dispersion << "\n";
        ss << "      RenderQueue: " << mat.RenderQueue << "\n";
        ss << "      ClearcoatPath: " << mat.ClearcoatPath << "\n";
        ss << "      UseClearcoatMap: " << (mat.UseClearcoatMap?"true":"false") << "\n";
        ss << "      AnisotropyFlowPath: " << mat.AnisotropyFlowPath << "\n";
        ss << "      UseAnisotropyFlowMap: " << (mat.UseAnisotropyFlowMap?"true":"false") << "\n";
        ss << "      DetailNormalPath: " << mat.DetailNormalPath << "\n";
        ss << "      UseDetailNormalMap: " << (mat.UseDetailNormalMap?"true":"false") << "\n";
        ss << "      DetailMaskPath: " << mat.DetailMaskPath << "\n";
        ss << "      UseDetailMaskMap: " << (mat.UseDetailMaskMap?"true":"false") << "\n";
        WriteShaderProperties(ss,mat.CustomProperties,"      ");
        ss << "      NormalPath: " << mat.NormalPath << "\n";
        ss << "      UseNormalMap: " << (mat.UseNormalMap ? "true" : "false") << "\n";
        ss << "      NormalStrength: " << mat.NormalStrength << "\n";
        ss << "      RoughnessPath: " << mat.RoughnessPath << "\n";
        ss << "      UseRoughnessMap: " << (mat.UseRoughnessMap ? "true" : "false") << "\n";
        ss << "      Roughness: " << mat.Roughness << "\n";
        ss << "      MetallicPath: " << mat.MetallicPath << "\n";
        ss << "      UseMetallicMap: " << (mat.UseMetallicMap ? "true" : "false") << "\n";
        ss << "      Metallic: " << mat.Metallic << "\n";
        ss << "      EmissionColor: [ " << mat.EmissionColor.r << " , " << mat.EmissionColor.g << " , " << mat.EmissionColor.b << " ]\n";
        ss << "      EmissionIntensity: " << mat.EmissionIntensity << "\n";
        ss << "      UVScale: [ " << mat.UVScale.x << " , " << mat.UVScale.y << " ]\n";
        ss << "      UVOffset: [ " << mat.UVOffset.x << " , " << mat.UVOffset.y << " ]\n";
        ss << "      SurfaceType: " << SurfaceTypeToString(mat.SurfaceType) << "\n";
        ss << "      CullMode: " << CullModeToString(mat.CullMode) << "\n";
        ss << "      AlphaCutoff: " << mat.AlphaCutoff << "\n";
        ss << "      DepthWrite: " << (mat.DepthWrite ? "true" : "false") << "\n";
        if (mat.UseMaterialGraph) {
            ss << "      UseMaterialGraph: true\n";
            const auto precision = ss.precision();
            ss << std::setprecision(std::numeric_limits<float>::max_digits10);
            for (const auto& [name, val] : mat.GraphInstance.Overrides) {
                const size_t count = static_cast<size_t>(val.Type) + 1u;
                ss << "      GraphOverride: " << std::quoted(name) << " " << GraphOverrideTypeName(val.Type);
                for (size_t i = 0; i < count; ++i) {
                    const float c = (i < val.Components.size()) ? val.Components[i] : 0.0f;
                    ss << " " << c;
                }
                ss << "\n";
            }
            ss.precision(precision);
        }

        stream<<ss.str();
    }
    bool ReadMaterialComponentLine(MaterialComponent& mat,std::string_view line) {
        const auto trimmed=Trim(std::string(line));
        if (ReadShaderPropertyLine(trimmed,mat.CustomProperties)) {
            // Parsed a typed shader parameter.
        } else if (trimmed.rfind("UseMaterialGraph:", 0) == 0) {
            const std::string val = Trim(trimmed.substr(17));
            mat.UseMaterialGraph = (val == "true" || val == "1");
            if (mat.UseMaterialGraph) {
                mat.MaterialAsset.reset();
                mat.UseCustomShader = false;
                mat.CustomShaderPath.clear();
            }
        } else if (trimmed.rfind("GraphOverride:", 0) == 0) {
            std::string name;
            MaterialValue value;
            if (!ParseGraphOverrideLine(trimmed.substr(14), name, value)) return false;
            mat.GraphInstance.Overrides[std::move(name)] = std::move(value);
        } else if (trimmed.rfind("MaterialHandle:", 0) == 0) {
            mat.MaterialHandle = std::stoull(Trim(trimmed.substr(15)));
            if (mat.MaterialHandle != 0) {
                AssetManager::TrackReferencedAsset(mat.MaterialHandle);
                if (mat.UseMaterialGraph || IsGraphMaterialHandle(mat.MaterialHandle)) {
                    mat.UseMaterialGraph = true;
                    mat.MaterialAsset.reset();
                } else {
                    mat.MaterialAsset = MaterialCache::GetMaterial(mat.MaterialHandle);
                    if (!mat.MaterialAsset) {
                        auto resolvedPath = AssetManager::GetAssetPath(mat.MaterialHandle);
                        if (!resolvedPath.empty()) {
                            mat.MaterialAsset = MaterialCache::GetMaterial(resolvedPath);
                        }
                    }
                    if (mat.MaterialAsset) mat.SyncFromAsset();
                }
            }
        } else if (trimmed.rfind("AssetPath:", 0) == 0) {
            std::string path = Trim(trimmed.substr(10));
            mat.AssetPath = path;
            if (mat.MaterialHandle != 0) {
                AssetManager::TrackReferencedAsset(mat.MaterialHandle, path);
                auto resolved = AssetManager::GetRelativeAssetPath(mat.MaterialHandle);
                if (!resolved.empty()) mat.AssetPath = resolved.generic_string();
                else AssetManager::ReportDiagnostic(AssetDiagnostic::Level::Error, "Material UUID is unresolved", path, mat.MaterialHandle);
            }
            std::string candidatePath = path;
            if (mat.MaterialHandle != 0) {
                const auto resolvedPath = AssetManager::GetAssetPath(mat.MaterialHandle);
                if (!resolvedPath.empty()) candidatePath = resolvedPath.string();
            }
            if (mat.UseMaterialGraph || IsGraphMaterialHandle(mat.MaterialHandle) || IsGraphMaterialAssetPath(candidatePath) || IsGraphMaterialAssetPath(mat.AssetPath)) {
                mat.UseMaterialGraph = true;
                mat.MaterialAsset.reset();
            } else if (!mat.MaterialAsset) {
                if (mat.MaterialHandle != 0) {
                    auto resolvedPath = AssetManager::GetAssetPath(mat.MaterialHandle);
                    if (!resolvedPath.empty()) {
                        mat.MaterialAsset = MaterialCache::GetMaterial(resolvedPath);
                    }
                }
                if (!mat.MaterialAsset && !path.empty()) {
                    mat.MaterialAsset = MaterialCache::GetMaterial(path);
                }
                if (mat.MaterialAsset) {
                    if (mat.MaterialHandle == 0) mat.MaterialHandle = mat.MaterialAsset->GetHandle();
                    mat.SyncFromAsset();
                }
            }
        } else if (trimmed.rfind("AlbedoPath:", 0) == 0) {
            std::string p = Trim(trimmed.substr(11));
            if (!p.empty()) mat.SetAlbedo(p);
        } else if (trimmed.rfind("UseAlbedoMap:", 0) == 0) {
            mat.UseAlbedoMap = (Trim(trimmed.substr(13)) == "true");
        } else if (trimmed.rfind("AlbedoColor:", 0) == 0) {
            float r = 1, g = 1, b = 1, a = 1;
            sscanf(trimmed.c_str(), "AlbedoColor: [ %f , %f , %f , %f ]", &r, &g, &b, &a);
            mat.AlbedoColor = glm::vec4(r, g, b, a);
        } else if (trimmed.rfind("AOPath:", 0) == 0) {
            mat.AOPath = Trim(trimmed.substr(7));
        } else if (trimmed.rfind("EmissivePath:", 0) == 0) {
            mat.EmissivePath = Trim(trimmed.substr(13));
        } else if (trimmed.rfind("ORMPath:", 0) == 0) {
            mat.ORMPath = Trim(trimmed.substr(8));
        } else if (trimmed.rfind("CustomShaderPath:", 0) == 0) {
            mat.CustomShaderPath = Trim(trimmed.substr(17));
        } else if (trimmed.rfind("TextureMode:", 0) == 0) {
            mat.TextureMode = StringToTextureMode(Trim(trimmed.substr(12)));
        } else if (trimmed.rfind("UseAOMap:", 0) == 0) {
            mat.UseAOMap = Trim(trimmed.substr(9)) == "true";
        } else if (trimmed.rfind("UseEmissiveMap:", 0) == 0) {
            mat.UseEmissiveMap = Trim(trimmed.substr(15)) == "true";
        } else if (trimmed.rfind("UseORMMap:", 0) == 0) {
            mat.UseORMMap = Trim(trimmed.substr(10)) == "true";
        } else if (trimmed.rfind("EnableSpecularHighlights:", 0) == 0) {
            mat.EnableSpecularHighlights = Trim(trimmed.substr(25)) == "true";
        } else if (trimmed.rfind("EnableEnvironmentReflections:", 0) == 0) {
            mat.EnableEnvironmentReflections = Trim(trimmed.substr(29)) == "true";
        } else if (trimmed.rfind("UseCustomShader:", 0) == 0) {
            mat.UseCustomShader = Trim(trimmed.substr(16)) == "true";
        } else if (trimmed.rfind("AOStrength:", 0) == 0) {
            mat.AOStrength = std::stof(Trim(trimmed.substr(11)));
        } else if (trimmed.rfind("ClearcoatPath:", 0) == 0) {
            mat.ClearcoatPath=Trim(trimmed.substr(14));
        } else if (trimmed.rfind("UseClearcoatMap:", 0) == 0) {
            mat.UseClearcoatMap=Trim(trimmed.substr(16))=="true";
        } else if (trimmed.rfind("AnisotropyFlowPath:", 0) == 0) {
            mat.AnisotropyFlowPath=Trim(trimmed.substr(19));
        } else if (trimmed.rfind("UseAnisotropyFlowMap:", 0) == 0) {
            mat.UseAnisotropyFlowMap=Trim(trimmed.substr(21))=="true";
        } else if (trimmed.rfind("DetailNormalPath:", 0) == 0) {
            mat.DetailNormalPath=Trim(trimmed.substr(17));
        } else if (trimmed.rfind("UseDetailNormalMap:", 0) == 0) {
            mat.UseDetailNormalMap=Trim(trimmed.substr(19))=="true";
        } else if (trimmed.rfind("DetailMaskPath:", 0) == 0) {
            mat.DetailMaskPath=Trim(trimmed.substr(15));
        } else if (trimmed.rfind("UseDetailMaskMap:", 0) == 0) {
            mat.UseDetailMaskMap=Trim(trimmed.substr(17))=="true";
        } else if (trimmed.rfind("DetailNormalStrength:", 0) == 0) {
            mat.DetailNormalStrength=std::stof(Trim(trimmed.substr(21)));
        } else if (trimmed.rfind("DetailUVScale:", 0) == 0) {
            std::sscanf(trimmed.c_str(), "DetailUVScale: [ %f , %f ]", &mat.DetailUVScale.x, &mat.DetailUVScale.y);
        } else if (trimmed.rfind("DetailUVOffset:", 0) == 0) {
            std::sscanf(trimmed.c_str(), "DetailUVOffset: [ %f , %f ]", &mat.DetailUVOffset.x, &mat.DetailUVOffset.y);
        } else if (trimmed.rfind("RefractionEnabled:", 0) == 0) {
            mat.RefractionEnabled=Trim(trimmed.substr(18))=="true";
        } else if (trimmed.rfind("RefractionStrength:", 0) == 0) {
            mat.RefractionStrength=std::stof(Trim(trimmed.substr(19)));
        } else if (trimmed.rfind("RefractionIOR:", 0) == 0) {
            mat.RefractionIOR=std::stof(Trim(trimmed.substr(14)));
        } else if (trimmed.rfind("RefractionThickness:", 0) == 0) {
            mat.RefractionThickness=std::stof(Trim(trimmed.substr(20)));
        } else if (trimmed.rfind("RefractionTint:", 0) == 0) {
            std::sscanf(trimmed.c_str(), "RefractionTint: [ %f , %f , %f ]", &mat.RefractionTint.x, &mat.RefractionTint.y, &mat.RefractionTint.z);
        } else if (trimmed.rfind("ClearcoatStrength:", 0) == 0) {
            mat.ClearcoatStrength = std::stof(Trim(trimmed.substr(18)));
        } else if (trimmed.rfind("ClearcoatRoughness:", 0) == 0) {
            mat.ClearcoatRoughness = std::stof(Trim(trimmed.substr(19)));
        } else if (trimmed.rfind("AnisotropyStrength:", 0) == 0) {
            mat.AnisotropyStrength = std::stof(Trim(trimmed.substr(19)));
        } else if (trimmed.rfind("AnisotropyRotation:", 0) == 0) {
            mat.AnisotropyRotation = std::stof(Trim(trimmed.substr(19)));
        } else if (trimmed.rfind("SheenEnabled:", 0) == 0) {
            mat.SheenEnabled = Trim(trimmed.substr(13)) == "true";
        } else if (trimmed.rfind("SheenColor:", 0) == 0) {
            float r = 1, g = 1, b = 1;
            std::sscanf(trimmed.c_str(), "SheenColor: [ %f , %f , %f ]", &r, &g, &b);
            mat.SheenColor = glm::clamp(glm::vec3(r, g, b), glm::vec3(0.0f), glm::vec3(1.0f));
        } else if (trimmed.rfind("SheenRoughness:", 0) == 0) {
            try { mat.SheenRoughness = std::clamp(std::stof(Trim(trimmed.substr(15))), 0.01f, 1.0f); } catch (...) {}
        } else if (trimmed.rfind("SubsurfaceEnabled:", 0) == 0) {
            mat.SubsurfaceEnabled = Trim(trimmed.substr(18)) == "true";
        } else if (trimmed.rfind("SubsurfaceColor:", 0) == 0) {
            float r = 1, g = 0.8f, b = 0.7f;
            std::sscanf(trimmed.c_str(), "SubsurfaceColor: [ %f , %f , %f ]", &r, &g, &b);
            mat.SubsurfaceColor = glm::clamp(glm::vec3(r, g, b), glm::vec3(0.0f), glm::vec3(1.0f));
        } else if (trimmed.rfind("SubsurfaceRadius:", 0) == 0) {
            try { mat.SubsurfaceRadius = std::clamp(std::stof(Trim(trimmed.substr(17))), 0.0f, 16.0f); } catch (...) {}
        } else if (trimmed.rfind("AbsorptionEnabled:", 0) == 0) {
            mat.AbsorptionEnabled = Trim(trimmed.substr(18)) == "true";
        } else if (trimmed.rfind("AbsorptionColor:", 0) == 0) {
            float r = 0, g = 0, b = 0;
            std::sscanf(trimmed.c_str(), "AbsorptionColor: [ %f , %f , %f ]", &r, &g, &b);
            mat.AbsorptionColor = glm::max(glm::vec3(r, g, b), glm::vec3(0.0f));
        } else if (trimmed.rfind("Dispersion:", 0) == 0) {
            try { mat.Dispersion = std::clamp(std::stof(Trim(trimmed.substr(11))), 0.0f, 1.0f); } catch (...) {}
        } else if (trimmed.rfind("RenderQueue:", 0) == 0) {
            mat.RenderQueue = std::stoi(Trim(trimmed.substr(12)));
        } else if (trimmed.rfind("NormalPath:", 0) == 0) {
            std::string p = Trim(trimmed.substr(11));
            if (!p.empty()) mat.SetNormal(p);
        } else if (trimmed.rfind("UseNormalMap:", 0) == 0) {
            mat.UseNormalMap = (Trim(trimmed.substr(13)) == "true");
        } else if (trimmed.rfind("NormalStrength:", 0) == 0) {
            mat.NormalStrength = std::stof(Trim(trimmed.substr(15)));
        } else if (trimmed.rfind("RoughnessPath:", 0) == 0) {
            std::string p = Trim(trimmed.substr(14));
            if (!p.empty()) mat.SetRoughnessMap(p);
        } else if (trimmed.rfind("UseRoughnessMap:", 0) == 0) {
            mat.UseRoughnessMap = (Trim(trimmed.substr(16)) == "true");
        } else if (trimmed.rfind("Roughness:", 0) == 0) {
            mat.Roughness = std::stof(Trim(trimmed.substr(10)));
        } else if (trimmed.rfind("MetallicPath:", 0) == 0) {
            std::string p = Trim(trimmed.substr(13));
            if (!p.empty()) mat.SetMetallicMap(p);
        } else if (trimmed.rfind("UseMetallicMap:", 0) == 0) {
            mat.UseMetallicMap = (Trim(trimmed.substr(15)) == "true");
        } else if (trimmed.rfind("Metallic:", 0) == 0) {
            mat.Metallic = std::stof(Trim(trimmed.substr(9)));
        } else if (trimmed.rfind("EmissionColor:", 0) == 0) {
            float r = 0, g = 0, b = 0;
            sscanf(trimmed.c_str(), "EmissionColor: [ %f , %f , %f ]", &r, &g, &b);
            mat.EmissionColor = glm::vec3(r, g, b);
        } else if (trimmed.rfind("EmissionIntensity:", 0) == 0) {
            mat.EmissionIntensity = std::stof(Trim(trimmed.substr(18)));
        } else if (trimmed.rfind("UVScale:", 0) == 0 || trimmed.rfind("UVTiling:", 0) == 0) {
            float u = 1, v = 1;
            const char* fmt = (trimmed.rfind("UVTiling:", 0) == 0) ? "UVTiling: [ %f , %f ]" : "UVScale: [ %f , %f ]";
            sscanf(trimmed.c_str(), fmt, &u, &v);
            mat.UVScale = glm::vec2(u, v);
        } else if (trimmed.rfind("UVOffset:", 0) == 0) {
            float u = 0, v = 0;
            sscanf(trimmed.c_str(), "UVOffset: [ %f , %f ]", &u, &v);
            mat.UVOffset = glm::vec2(u, v);
        } else if (trimmed.rfind("SurfaceType:", 0) == 0) {
            mat.SurfaceType = StringToSurfaceType(Trim(trimmed.substr(12)));
        } else if (trimmed.rfind("CullMode:", 0) == 0) {
            mat.CullMode = StringToCullMode(Trim(trimmed.substr(9)));
        } else if (trimmed.rfind("AlphaCutoff:", 0) == 0) {
            try { mat.AlphaCutoff = std::clamp(std::stof(Trim(trimmed.substr(12))), 0.0f, 1.0f); } catch (...) {}
        } else if (trimmed.rfind("DepthWrite:", 0) == 0) {
            std::string val = Trim(trimmed.substr(11));
            mat.DepthWrite = (val == "true" || val == "1");
        } else if (trimmed.rfind("HeightPath:", 0) == 0) {
            std::string p = Trim(trimmed.substr(11));
            if (!p.empty()) mat.SetHeight(p);
            else { mat.HeightPath.clear(); mat.UseHeightMap = false; }
        } else if (trimmed.rfind("UseHeightMap:", 0) == 0) {
            mat.UseHeightMap = (Trim(trimmed.substr(13)) == "true");
        } else if (trimmed.rfind("ReliefMode:", 0) == 0) {
            mat.ReliefMode = StringToMaterialReliefMode(Trim(trimmed.substr(11)));
        } else if (trimmed.rfind("HeightScale:", 0) == 0) {
            try {
                mat.HeightScale = MaterialParameterBounds::ClampFinite(
                    std::stof(Trim(trimmed.substr(12))), MaterialParameterBounds::MinHeightScale,
                    MaterialParameterBounds::MaxHeightScale, MaterialParameterBounds::DefaultHeightScale);
            } catch (...) {}
        } else if (trimmed.rfind("ParallaxMinSteps:", 0) == 0) {
            try {
                mat.ParallaxMinSteps = std::clamp(std::stoi(Trim(trimmed.substr(17))), MaterialParameterBounds::MinParallaxSteps, MaterialParameterBounds::MaxParallaxSteps);
                if (mat.ParallaxMaxSteps < mat.ParallaxMinSteps) mat.ParallaxMaxSteps = mat.ParallaxMinSteps;
            } catch (...) {}
        } else if (trimmed.rfind("ParallaxMaxSteps:", 0) == 0) {
            try {
                mat.ParallaxMaxSteps = std::clamp(std::stoi(Trim(trimmed.substr(17))), mat.ParallaxMinSteps, MaterialParameterBounds::MaxParallaxSteps);
            } catch (...) {}
        } else if (trimmed.rfind("ParallaxReferencePlane:", 0) == 0) {
            try {
                mat.ParallaxReferencePlane = MaterialParameterBounds::ClampFinite(
                    std::stof(Trim(trimmed.substr(23))), MaterialParameterBounds::MinParallaxReferencePlane,
                    MaterialParameterBounds::MaxParallaxReferencePlane, MaterialParameterBounds::DefaultParallaxReferencePlane);
            } catch (...) {}
        } else if (trimmed.rfind("POMSelfShadowStrength:", 0) == 0) {
            try {
                mat.POMSelfShadowStrength = MaterialParameterBounds::ClampFinite(
                    std::stof(Trim(trimmed.substr(22))), MaterialParameterBounds::MinPOMSelfShadowStrength,
                    MaterialParameterBounds::MaxPOMSelfShadowStrength, MaterialParameterBounds::DefaultPOMSelfShadowStrength);
            } catch (...) {}
        } else if (trimmed.rfind("DisplacementMagnitude:", 0) == 0) {
            try {
                mat.DisplacementMagnitude = MaterialParameterBounds::ClampFinite(
                    std::stof(Trim(trimmed.substr(22))), MaterialParameterBounds::MinDisplacementMagnitude,
                    MaterialParameterBounds::MaxDisplacementMagnitude, MaterialParameterBounds::DefaultDisplacementMagnitude);
            } catch (...) {}
        } else if (trimmed.rfind("DisplacementCenter:", 0) == 0) {
            try {
                mat.DisplacementCenter = MaterialParameterBounds::ClampFinite(
                    std::stof(Trim(trimmed.substr(19))), MaterialParameterBounds::MinDisplacementCenter,
                    MaterialParameterBounds::MaxDisplacementCenter, MaterialParameterBounds::DefaultDisplacementCenter);
            } catch (...) {}
        } else if (trimmed.rfind("PackORMHeightInAlpha:", 0) == 0) {
            mat.PackORMHeightInAlpha = (Trim(trimmed.substr(21)) == "true");
        } else if (trimmed.rfind("FlipNormalY:", 0) == 0) {
            mat.FlipNormalY = (Trim(trimmed.substr(12)) == "true");
        } else if (trimmed.rfind("Specular:", 0) == 0) {
            try {
                mat.Specular = MaterialParameterBounds::ClampFinite(
                    std::stof(Trim(trimmed.substr(9))), MaterialParameterBounds::MinSpecular,
                    MaterialParameterBounds::MaxSpecular, MaterialParameterBounds::DefaultSpecular);
            } catch (...) {}
        } else if (trimmed.rfind("MicroShadowStrength:", 0) == 0) {
            try {
                mat.MicroShadowStrength = MaterialParameterBounds::ClampFinite(
                    std::stof(Trim(trimmed.substr(20))), MaterialParameterBounds::MinMicroShadowStrength,
                    MaterialParameterBounds::MaxMicroShadowStrength, MaterialParameterBounds::DefaultMicroShadowStrength);
            } catch (...) {}
        } else if (trimmed.rfind("SpecularAAStrength:", 0) == 0) {
            try {
                mat.SpecularAAStrength = MaterialParameterBounds::ClampFinite(
                    std::stof(Trim(trimmed.substr(19))), MaterialParameterBounds::MinSpecularAAStrength,
                    MaterialParameterBounds::MaxSpecularAAStrength, MaterialParameterBounds::DefaultSpecularAAStrength);
            } catch (...) {}
        } else if (trimmed.rfind("EnablePOMPixelDepthOffset:", 0) == 0) {
            mat.EnablePOMPixelDepthOffset = (Trim(trimmed.substr(26)) == "true");
        } else if (trimmed.rfind("PixelDepthOffsetScale:", 0) == 0) {
            try {
                mat.PixelDepthOffsetScale = MaterialParameterBounds::ClampFinite(
                    std::stof(Trim(trimmed.substr(22))), MaterialParameterBounds::MinPixelDepthOffsetScale,
                    MaterialParameterBounds::MaxPixelDepthOffsetScale, MaterialParameterBounds::DefaultPixelDepthOffsetScale);
            } catch (...) {}
        } else if (trimmed.rfind("MaterialShadingModel:", 0) == 0) {
            mat.ShadingModelUE = StringToMaterialShadingModel(Trim(trimmed.substr(21)));
        } else return false;
        return true;
    }
}
