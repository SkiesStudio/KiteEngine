#include <Kite/FoliageSpeciesAsset.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>

#include <algorithm>
#include <iomanip>
#include <locale>
#include <sstream>

namespace Kite {

namespace {

const char* ShadowPolicyToString(FoliageSpeciesShadowPolicy p) {
    switch (p) {
        case FoliageSpeciesShadowPolicy::NearOnly: return "NearOnly";
        case FoliageSpeciesShadowPolicy::None:     return "None";
        case FoliageSpeciesShadowPolicy::Full:
        default:                                   return "Full";
    }
}

FoliageSpeciesShadowPolicy ShadowPolicyFromString(std::string_view s) {
    if (s == "NearOnly") return FoliageSpeciesShadowPolicy::NearOnly;
    if (s == "None") return FoliageSpeciesShadowPolicy::None;
    return FoliageSpeciesShadowPolicy::Full;
}

uint64_t Fnv1aUpdate(uint64_t h, std::string_view text) {
    for (unsigned char c : text) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ull;
    }
    h ^= 0xFFull;
    h *= 1099511628211ull;
    return h;
}

} // namespace

uint64_t FoliageSpeciesAsset::ComputeSpecHash() const {
    const std::string canonical = Serialize(*this);
    return Fnv1aUpdate(14695981039346656037ull, canonical);
}

std::string FoliageSpeciesAsset::Serialize(const FoliageSpeciesAsset& asset) {
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << "FoliageSpecies {\n";
    ss << "    speciesId: " << AssetDSL::QuoteString(asset.SpeciesId.empty() ? "DefaultSpecies" : asset.SpeciesId) << "\n";
    ss << "    name: " << AssetDSL::QuoteString(asset.Name.empty() ? "FoliageSpecies" : asset.Name) << "\n";
    ss << "    lodCount: " << std::clamp<uint32_t>(asset.LODCount, 1u, 4u) << "\n";
    ss << "    mesh0: " << AssetDSL::QuoteString(asset.MeshPaths[0]) << "\n";
    if (!asset.MeshPaths[1].empty()) ss << "    mesh1: " << AssetDSL::QuoteString(asset.MeshPaths[1]) << "\n";
    if (!asset.MeshPaths[2].empty()) ss << "    mesh2: " << AssetDSL::QuoteString(asset.MeshPaths[2]) << "\n";
    if (!asset.MeshPaths[3].empty()) ss << "    mesh3: " << AssetDSL::QuoteString(asset.MeshPaths[3]) << "\n";
    ss << "    lodDistances: [" << std::fixed << std::setprecision(2)
       << asset.LODDistances[0] << ", " << asset.LODDistances[1] << ", "
       << asset.LODDistances[2] << ", " << asset.LODDistances[3] << "]\n";
    if (!asset.MaterialPath.empty()) ss << "    materialPath: " << AssetDSL::QuoteString(asset.MaterialPath) << "\n";
    if (!asset.ImpostorAlbedoPath.empty()) ss << "    impostorAlbedoPath: " << AssetDSL::QuoteString(asset.ImpostorAlbedoPath) << "\n";
    if (!asset.ImpostorNormalPath.empty()) ss << "    impostorNormalPath: " << AssetDSL::QuoteString(asset.ImpostorNormalPath) << "\n";
    if (!asset.ImpostorDepthPath.empty()) ss << "    impostorDepthPath: " << AssetDSL::QuoteString(asset.ImpostorDepthPath) << "\n";
    ss << "    shadowPolicy: " << AssetDSL::QuoteString(ShadowPolicyToString(asset.ShadowPolicy)) << "\n";
    ss << "    minSpacingMeters: " << std::setprecision(4) << asset.MinSpacingMeters << "\n";
    ss << "    densityPerSqM: " << asset.DensityPerSqM << "\n";
    ss << "    minHeight: " << std::setprecision(2) << asset.MinHeight << "\n";
    ss << "    maxHeight: " << asset.MaxHeight << "\n";
    ss << "    minSlopeDeg: " << asset.MinSlopeDeg << "\n";
    ss << "    maxSlopeDeg: " << asset.MaxSlopeDeg << "\n";
    ss << "    splatLayerWeights: [" << std::setprecision(4)
       << asset.SplatLayerWeights[0] << ", " << asset.SplatLayerWeights[1] << ", "
       << asset.SplatLayerWeights[2] << ", " << asset.SplatLayerWeights[3] << ", "
       << asset.SplatLayerWeights[4] << ", " << asset.SplatLayerWeights[5] << ", "
       << asset.SplatLayerWeights[6] << ", " << asset.SplatLayerWeights[7] << "]\n";
    ss << "    flowmapWeight: " << asset.FlowmapWeight << "\n";
    ss << "    alignToNormalBlend: " << asset.AlignToNormalBlend << "\n";
    ss << "    minScale: " << asset.MinScale << "\n";
    ss << "    maxScale: " << asset.MaxScale << "\n";
    ss << "    cullDistance: " << std::setprecision(2) << asset.CullDistance << "\n";
    ss << "    scaleToZeroStart: " << asset.ScaleToZeroStart << "\n";
    ss << "    ditherTransitionWidth: " << asset.DitherTransitionWidth << "\n";
    if (!asset.ParentSpeciesId.empty()) ss << "    parentSpeciesId: " << AssetDSL::QuoteString(asset.ParentSpeciesId) << "\n";
    ss << "    clusterRadiusMin: " << asset.ClusterRadiusMin << "\n";
    ss << "    clusterRadiusMax: " << asset.ClusterRadiusMax << "\n";
    ss << "    clusterCountMin: " << asset.ClusterCountMin << "\n";
    ss << "    clusterCountMax: " << asset.ClusterCountMax << "\n";
    ss << "    noiseClumpingScale: " << std::setprecision(4) << asset.NoiseClumpingScale << "\n";
    ss << "    noiseClumpingStrength: " << asset.NoiseClumpingStrength << "\n";
    ss << "    canopyRadiusMeters: " << std::setprecision(3) << asset.CanopyRadiusMeters << "\n";
    ss << "    shadeTolerance: " << std::setprecision(4) << asset.ShadeTolerance << "\n";
    ss << "    isProceduralOnly: " << (asset.IsProceduralOnly ? "true" : "false") << "\n";
    ss << "    proceduralRingRadius: " << std::setprecision(2) << asset.ProceduralRingRadius << "\n";
    ss << "    enableTrunkCollider: " << (asset.EnableTrunkCollider ? "true" : "false") << "\n";
    ss << "    trunkColliderRadius: " << std::setprecision(3) << asset.TrunkColliderRadius << "\n";
    ss << "    trunkColliderHeight: " << asset.TrunkColliderHeight << "\n";
    ss << "    enableNavObstacle: " << (asset.EnableNavObstacle ? "true" : "false") << "\n";
    ss << "    destructible: " << (asset.Destructible ? "true" : "false") << "\n";
    if (!asset.DynamicFellingPrefabPath.empty()) {
        ss << "    dynamicFellingPrefabPath: " << AssetDSL::QuoteString(asset.DynamicFellingPrefabPath) << "\n";
    }
    ss << "    subsurfaceBacklight: " << (asset.SubsurfaceBacklight ? "true" : "false") << "\n";
    ss << "    terrainRootBlend: " << std::setprecision(4) << asset.TerrainRootBlend << "\n";
    ss << "    enableNanite: " << (asset.EnableNanite ? "true" : "false") << "\n";
    ss << "    nanitePreserveArea: " << (asset.NanitePreserveArea ? "true" : "false") << "\n";
    ss << "    nanitePreserveAreaScale: " << std::setprecision(4) << std::clamp(asset.NanitePreserveAreaScale, 0.5f, 2.0f) << "\n";
    ss << "}\n";
    return ss.str();
}

bool FoliageSpeciesAsset::Deserialize(std::string_view source, FoliageSpeciesAsset& outAsset) {
    AssetDocument doc;
    std::string err;
    if (!AssetDSL::ParseSource(source, doc, &err) || !doc.IsValid() || !doc.Root) {
        KITE_ERROR("FoliageSpeciesAsset: Failed to parse FoliageSpecies .kiteasset: {0}", err);
        return false;
    }
    if (doc.Kind != AssetKind::FoliageSpecies && doc.Root->Type != "FoliageSpecies") {
        KITE_ERROR("FoliageSpeciesAsset: Root block is not 'FoliageSpecies' (found '{0}')", doc.Root->Type);
        return false;
    }

    outAsset = FoliageSpeciesAsset{};
    outAsset.SpeciesId = doc.Root->GetString("speciesId", "OakTree");
    outAsset.Name = doc.Root->GetString("name", "NewFoliageSpecies");
    outAsset.LODCount = std::clamp<uint32_t>(doc.Root->GetUInt("lodCount", 1u), 1u, 4u);
    outAsset.MeshPaths[0] = doc.Root->GetString("mesh0", "");
    outAsset.MeshPaths[1] = doc.Root->GetString("mesh1", "");
    outAsset.MeshPaths[2] = doc.Root->GetString("mesh2", "");
    outAsset.MeshPaths[3] = doc.Root->GetString("mesh3", "");
    if (const auto* prop = doc.Root->GetProperty("lodDistances")) {
        const auto vals = prop->AsFloatArray();
        for (size_t i = 0; i < std::min<size_t>(vals.size(), 4u); ++i) {
            outAsset.LODDistances[i] = vals[i];
        }
    }
    outAsset.MaterialPath = doc.Root->GetString("materialPath", "");
    outAsset.ImpostorAlbedoPath = doc.Root->GetString("impostorAlbedoPath", "");
    outAsset.ImpostorNormalPath = doc.Root->GetString("impostorNormalPath", "");
    outAsset.ImpostorDepthPath = doc.Root->GetString("impostorDepthPath", "");
    outAsset.ShadowPolicy = ShadowPolicyFromString(doc.Root->GetString("shadowPolicy", "Full"));
    outAsset.MinSpacingMeters = doc.Root->GetFloat("minSpacingMeters", 2.5f);
    outAsset.DensityPerSqM = doc.Root->GetFloat("densityPerSqM", 0.05f);
    outAsset.MinHeight = doc.Root->GetFloat("minHeight", -1000.0f);
    outAsset.MaxHeight = doc.Root->GetFloat("maxHeight", 10000.0f);
    outAsset.MinSlopeDeg = doc.Root->GetFloat("minSlopeDeg", 0.0f);
    outAsset.MaxSlopeDeg = doc.Root->GetFloat("maxSlopeDeg", 45.0f);
    if (const auto* prop = doc.Root->GetProperty("splatLayerWeights")) {
        outAsset.SplatLayerWeights.fill(0.0f);
        const auto vals = prop->AsFloatArray();
        for (size_t i = 0; i < std::min<size_t>(vals.size(), 8u); ++i) {
            outAsset.SplatLayerWeights[i] = vals[i];
        }
    }
    outAsset.FlowmapWeight = doc.Root->GetFloat("flowmapWeight", 0.0f);
    outAsset.AlignToNormalBlend = doc.Root->GetFloat("alignToNormalBlend", 0.15f);
    outAsset.MinScale = doc.Root->GetFloat("minScale", 0.85f);
    outAsset.MaxScale = doc.Root->GetFloat("maxScale", 1.25f);
    outAsset.CullDistance = doc.Root->GetFloat("cullDistance", 250.0f);
    outAsset.ScaleToZeroStart = doc.Root->GetFloat("scaleToZeroStart", 200.0f);
    outAsset.DitherTransitionWidth = doc.Root->GetFloat("ditherTransitionWidth", 8.0f);
    outAsset.ParentSpeciesId = doc.Root->GetString("parentSpeciesId", "");
    outAsset.ClusterRadiusMin = doc.Root->GetFloat("clusterRadiusMin", 1.0f);
    outAsset.ClusterRadiusMax = doc.Root->GetFloat("clusterRadiusMax", 5.0f);
    outAsset.ClusterCountMin = doc.Root->GetUInt("clusterCountMin", 2u);
    outAsset.ClusterCountMax = doc.Root->GetUInt("clusterCountMax", 6u);
    outAsset.NoiseClumpingScale = doc.Root->GetFloat("noiseClumpingScale", 0.0f);
    outAsset.NoiseClumpingStrength = doc.Root->GetFloat("noiseClumpingStrength", 0.0f);
    outAsset.CanopyRadiusMeters = doc.Root->GetFloat("canopyRadiusMeters", 0.0f);
    outAsset.ShadeTolerance = doc.Root->GetFloat("shadeTolerance", 1.0f);
    outAsset.IsProceduralOnly = doc.Root->GetBool("isProceduralOnly", false);
    outAsset.ProceduralRingRadius = doc.Root->GetFloat("proceduralRingRadius", 60.0f);
    outAsset.EnableTrunkCollider = doc.Root->GetBool("enableTrunkCollider", false);
    outAsset.TrunkColliderRadius = doc.Root->GetFloat("trunkColliderRadius", 0.35f);
    outAsset.TrunkColliderHeight = doc.Root->GetFloat("trunkColliderHeight", 4.0f);
    outAsset.EnableNavObstacle = doc.Root->GetBool("enableNavObstacle", false);
    outAsset.Destructible = doc.Root->GetBool("destructible", false);
    outAsset.DynamicFellingPrefabPath = doc.Root->GetString("dynamicFellingPrefabPath", "");
    outAsset.SubsurfaceBacklight = doc.Root->GetBool("subsurfaceBacklight", true);
    outAsset.TerrainRootBlend = doc.Root->GetFloat("terrainRootBlend", 0.5f);
    outAsset.EnableNanite = doc.Root->GetBool("enableNanite", true);
    outAsset.NanitePreserveArea = doc.Root->GetBool("nanitePreserveArea", true);
    outAsset.NanitePreserveAreaScale = std::clamp(doc.Root->GetFloat("nanitePreserveAreaScale", 1.0f), 0.5f, 2.0f);
    return true;
}

bool FoliageSpeciesAsset::Load(const std::filesystem::path& filepath, FoliageSpeciesAsset& outAsset) {
    const std::string text = FileSystem::ReadTextFile(filepath);
    if (text.empty()) {
        KITE_ERROR("FoliageSpeciesAsset: Empty or missing file '{}'", filepath.string());
        return false;
    }
    return Deserialize(text, outAsset);
}

bool FoliageSpeciesAsset::Save(const std::filesystem::path& filepath, const FoliageSpeciesAsset& asset) {
    return FileSystem::WriteTextFile(filepath, Serialize(asset));
}

} // namespace Kite
