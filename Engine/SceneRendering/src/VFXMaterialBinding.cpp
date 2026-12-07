#include <Kite/VFXMaterialBinding.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/Path.hpp>

namespace Kite {

    namespace {
        bool DetectGraphMaterialText(const std::string& text) {
            if (text.empty()) return false;
            AssetDocument doc;
            if (AssetDSL::ParseSource(text, doc) && doc.IsValid() && doc.Root) {
                const std::string type = doc.Root->GetString("type", "");
                if (type == "Graph" || type == "MaterialGraph") return true;
            }
            return text.find("MaterialGraph {") != std::string::npos ||
                   text.find("type: \"Graph\"") != std::string::npos ||
                   text.find("type = \"Graph\"") != std::string::npos;
        }
    } // namespace

    std::shared_ptr<Material> VFXMaterialCache::Acquire(const std::string& path, bool* outIsGraph) {
        if (outIsGraph) *outIsGraph = false;
        if (path.empty()) return nullptr;

        // Live unsaved Editor/Inspector edits take precedence over disk cache
        if (auto loaded = MaterialCache::FindLoadedMaterial(path)) {
            const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(path));
            const bool isGraph = FileSystem::Exists(resolved) &&
                DetectGraphMaterialText(FileSystem::ReadTextFile(resolved));
            if (outIsGraph) *outIsGraph = isGraph;
            return std::make_shared<Material>(*loaded);
        }

        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(path));
        if (!FileSystem::Exists(resolved)) {
            m_Entries.erase(path);
            return nullptr;
        }

        const uint64_t srcGen = FileSystem::GetSourceGeneration();
        const uint64_t writeRev = FileSystem::GetPathWriteRevision(resolved);
        if (const auto it = m_Entries.find(path); it != m_Entries.end()) {
            if (it->second.SourceGeneration == srcGen && it->second.FileWriteRevision == writeRev) {
                if (outIsGraph) *outIsGraph = it->second.IsGraphMaterial;
                return it->second.MaterialAsset;
            }
        }

        const std::string text = FileSystem::ReadTextFile(resolved);
        const bool isGraph = DetectGraphMaterialText(text);

        auto mat = std::make_shared<Material>(resolved.stem().string());
        if (!mat->Load(resolved, false)) {
            mat.reset();
        }

        m_Entries[path] = VFXMaterialCacheEntry{srcGen, writeRev, isGraph, mat};
        if (outIsGraph) *outIsGraph = isGraph;
        return mat;
    }

    VFXMaterialSettings VFXMaterialBinding::Resolve(
        const ParticleEmitterConfig& config,
        const EmitterResources& resources,
        MaterialLoaderFunc materialLoader)
    {
        VFXMaterialSettings settings;
        settings.BaseColor = glm::vec4(1.0f);
        settings.TexturePath = resources.TexturePath;
        settings.NormalMapPath = resources.NormalMapPath;
        settings.MaterialPath = resources.MaterialPath;
        settings.FlowMapPath = resources.FlowMapPath;
        settings.BlendMode = ToVFXBlendMode(config.BlendMode);
        settings.ShadingModel = ToVFXShadingModel(config.ShadingModel);
        settings.AlphaCutoff = 0.5f;
        settings.DepthWrite = (config.BlendMode == ParticleBlendMode::Cutout);
        settings.UseTexture = resources.UseTexture && !resources.TexturePath.empty();
        settings.UseNormalMap = resources.UseNormalMap && !resources.NormalMapPath.empty();
        settings.UseFlowMap = resources.UseFlowMap && !resources.FlowMapPath.empty();
        settings.FlowMapStrength = std::max(0.0f, config.FlowMapStrength);

        settings.LightingEnabled = config.LightingEnabled;
        settings.WrapLighting = config.WrapLighting;
        settings.ScatteringFactor = config.ScatteringFactor;
        settings.NormalMapStrength = config.NormalMapStrength;
        settings.Roughness = 0.5f;
        settings.Metallic = 0.0f;
        settings.AO = 1.0f;
        settings.EmissiveColor = glm::vec3(0.0f);
        settings.EmissiveIntensity = 0.0f;
        settings.UVScale = glm::vec2(1.0f);
        settings.UVOffset = glm::vec2(0.0f);

        if (resources.MaterialPath.empty()) {
            return settings;
        }

        std::shared_ptr<Material> mat = nullptr;
        bool isGraphMaterial = false;
        const auto resolved = FileSystem::ResolveAssetPath(PathFromUtf8(resources.MaterialPath));
        const bool existsOnVfs = FileSystem::Exists(resolved);
        if (existsOnVfs) {
            isGraphMaterial = DetectGraphMaterialText(FileSystem::ReadTextFile(resolved));
        }

        if (isGraphMaterial) {
            settings.UseMaterialGraph = true;
            MaterialGraphDocument graphDoc;
            MaterialGraphDiagnostic graphDiag;
            if (!MaterialGraph::Load(resolved, graphDoc, &graphDiag)) {
                settings.Diagnostics.push_back({
                    true,
                    "VFX_MATERIAL_GRAPH_INVALID",
                    "materialRef",
                    (graphDiag.Code.empty() ? std::string("MG_PARSE") : graphDiag.Code) + ": " + graphDiag.Message
                });
                return settings;
            }
            if (graphDoc.SurfaceType == "Cutout" || graphDoc.SurfaceType == "AlphaCutout") {
                settings.BlendMode = VFXBlendMode::Cutout;
                settings.AlphaCutoff = 0.5f;
                settings.DepthWrite = true;
            } else if (graphDoc.SurfaceType == "Additive") {
                settings.BlendMode = VFXBlendMode::Additive;
                settings.DepthWrite = false;
            } else if (graphDoc.SurfaceType == "Opaque") {
                settings.BlendMode = VFXBlendMode::Cutout;
                settings.AlphaCutoff = 0.0f;
                settings.DepthWrite = true;
            } else {
                if (config.BlendMode == ParticleBlendMode::PremultipliedAlpha) {
                    settings.BlendMode = VFXBlendMode::PremultipliedAlpha;
                } else if (config.BlendMode == ParticleBlendMode::Multiply) {
                    settings.BlendMode = VFXBlendMode::Multiply;
                } else {
                    settings.BlendMode = VFXBlendMode::AlphaBlend;
                }
                settings.DepthWrite = false;
            }
            return settings;
        }

        if (materialLoader) {
            mat = materialLoader(resources.MaterialPath);
        } else {
            if (auto loaded = MaterialCache::FindLoadedMaterial(resources.MaterialPath)) {
                mat = std::make_shared<Material>(*loaded);
            } else if (existsOnVfs) {
                mat = std::make_shared<Material>(resolved.stem().string());
                if (!mat->Load(resolved, false)) {
                    mat.reset();
                }
            }
        }

        if (!mat) {
            settings.Diagnostics.push_back({
                true,
                "VFX_RESOURCE_MISSING",
                "materialRef",
                "Referenced material asset not found or unreadable: " + resources.MaterialPath
            });
            return settings;
        }

        settings.UseMaterialGraph = isGraphMaterial;
        settings.BaseColor = mat->GetAlbedoColor();

        if (mat->IsAlbedoMapEnabled() && !mat->GetAlbedoPath().empty()) {
            settings.TexturePath = mat->GetAlbedoPath();
            settings.UseTexture = true;
        }

        if (mat->IsNormalMapEnabled() && !mat->GetNormalPath().empty()) {
            settings.NormalMapPath = mat->GetNormalPath();
            settings.UseNormalMap = true;
            settings.NormalMapStrength = mat->GetNormalStrength();
        }

        settings.Roughness = mat->GetRoughness();
        settings.Metallic = mat->GetMetallic();
        settings.AO = mat->GetAO();
        settings.EmissiveColor = mat->GetEmissionColor();
        settings.EmissiveIntensity = mat->GetEmissionIntensity();
        settings.UVScale = mat->GetUVScale();
        settings.UVOffset = mat->GetUVOffset();

        switch (mat->GetSurfaceType()) {
            case SurfaceType::Cutout:
                settings.BlendMode = VFXBlendMode::Cutout;
                settings.AlphaCutoff = mat->GetAlphaCutoff();
                settings.DepthWrite = true;
                break;
            case SurfaceType::Additive:
                settings.BlendMode = VFXBlendMode::Additive;
                settings.DepthWrite = false;
                break;
            case SurfaceType::Transparent:
                if (config.BlendMode == ParticleBlendMode::PremultipliedAlpha) {
                    settings.BlendMode = VFXBlendMode::PremultipliedAlpha;
                } else if (config.BlendMode == ParticleBlendMode::Multiply) {
                    settings.BlendMode = VFXBlendMode::Multiply;
                } else {
                    settings.BlendMode = VFXBlendMode::AlphaBlend;
                }
                settings.DepthWrite = false;
                break;
            case SurfaceType::Opaque:
                settings.BlendMode = VFXBlendMode::Cutout;
                settings.AlphaCutoff = 0.0f;
                settings.DepthWrite = true;
                break;
        }

        if (mat->IsEmissiveMapEnabled() && !mat->GetEmissivePath().empty()) {
            settings.Diagnostics.push_back({
                false,
                "VFX_UNSUPPORTED_FEATURE",
                "emissionTexture",
                "Flat particle materials use emissive color/intensity unless using MaterialGraph."
            });
        }

        if (mat->GetUseCustomShader()) {
            settings.Diagnostics.push_back({
                false,
                "VFX_UNSUPPORTED_FEATURE",
                "customShader",
                "Material uses a legacy custom shader override which is unsupported in particle shaders."
            });
        }

        if (mat->GetClearcoatStrength() > 0.0f || mat->GetRefractionEnabled()) {
            settings.Diagnostics.push_back({
                false,
                "VFX_UNSUPPORTED_FEATURE",
                "advancedPBR",
                "Material uses clearcoat/refraction unsupported on translucent particles; using base color and emission."
            });
        }

        return settings;
    }

} // namespace Kite
