#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string_view>

namespace KiteFoliage {
namespace {

std::string EscapeToken(std::string_view src) {
    std::string out;
    out.reserve(src.size());
    for (char c : src) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '|') out += "\\p";
        else out += c;
    }
    return out;
}

std::string UnescapeToken(std::string_view src) {
    std::string out;
    out.reserve(src.size());
    for (std::size_t i = 0u; i < src.size(); ++i) {
        if (src[i] == '\\' && i + 1u < src.size()) {
            const char n = src[++i];
            if (n == 'n') out += '\n';
            else if (n == 'r') out += '\r';
            else if (n == 'p') out += '|';
            else out += n;
        } else {
            out += src[i];
        }
    }
    return out;
}

std::vector<std::string_view> SplitFields(std::string_view line, char delim = '|') {
    std::vector<std::string_view> parts;
    std::size_t pos = 0u;
    while (pos <= line.size()) {
        const std::size_t next = line.find(delim, pos);
        if (next == std::string_view::npos) {
            parts.push_back(line.substr(pos));
            break;
        }
        parts.push_back(line.substr(pos, next - pos));
        pos = next + 1u;
    }
    return parts;
}

std::string_view Trim(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1u);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1u);
    return sv;
}

std::string Unquote(std::string_view sv) {
    sv = Trim(sv);
    if (sv.size() >= 2u && sv.front() == '"' && sv.back() == '"') {
        sv.remove_prefix(1u);
        sv.remove_suffix(1u);
        return UnescapeToken(sv);
    }
    return std::string(sv);
}

} // namespace

std::string FoliageContainer::SerializeSpeciesAssetDSL(const FoliageSpeciesRuntimeDesc& sp) {
    auto shStr = [](Kite::SDK::FoliageShadowPolicy p) -> const char* {
        if (p == Kite::SDK::FoliageShadowPolicy::NearOnly) return "NearOnly";
        if (p == Kite::SDK::FoliageShadowPolicy::None) return "None";
        return "Full";
    };
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << "FoliageSpecies {\n";
    ss << "    speciesId: \"" << EscapeToken(sp.SpeciesId.empty() ? "DefaultSpecies" : sp.SpeciesId) << "\"\n";
    ss << "    lodCount: " << std::clamp<std::uint32_t>(sp.LODCount, 1u, 4u) << "\n";
    ss << "    mesh0: \"" << EscapeToken(sp.MeshPaths[0]) << "\"\n";
    if (!sp.MeshPaths[1].empty()) ss << "    mesh1: \"" << EscapeToken(sp.MeshPaths[1]) << "\"\n";
    if (!sp.MeshPaths[2].empty()) ss << "    mesh2: \"" << EscapeToken(sp.MeshPaths[2]) << "\"\n";
    if (!sp.MeshPaths[3].empty()) ss << "    mesh3: \"" << EscapeToken(sp.MeshPaths[3]) << "\"\n";
    ss << "    lodDistances: [" << std::fixed << std::setprecision(2)
       << sp.LODDistances[0] << ", " << sp.LODDistances[1] << ", "
       << sp.LODDistances[2] << ", " << sp.LODDistances[3] << "]\n";
    if (!sp.MaterialPath.empty()) ss << "    materialPath: \"" << EscapeToken(sp.MaterialPath) << "\"\n";
    if (!sp.ImpostorAlbedoPath.empty()) ss << "    impostorAlbedoPath: \"" << EscapeToken(sp.ImpostorAlbedoPath) << "\"\n";
    if (!sp.ImpostorNormalPath.empty()) ss << "    impostorNormalPath: \"" << EscapeToken(sp.ImpostorNormalPath) << "\"\n";
    if (!sp.ImpostorDepthPath.empty()) ss << "    impostorDepthPath: \"" << EscapeToken(sp.ImpostorDepthPath) << "\"\n";
    ss << "    shadowPolicy: \"" << shStr(sp.ShadowPolicy) << "\"\n";
    ss << "    minSpacingMeters: " << std::setprecision(4) << sp.MinSpacingMeters << "\n";
    ss << "    densityPerSqM: " << sp.DensityPerSqM << "\n";
    ss << "    minHeight: " << std::setprecision(2) << sp.MinHeight << "\n";
    ss << "    maxHeight: " << sp.MaxHeight << "\n";
    ss << "    minSlopeDeg: " << sp.MinSlopeDeg << "\n";
    ss << "    maxSlopeDeg: " << sp.MaxSlopeDeg << "\n";
    ss << "    splatLayerWeights: [" << std::setprecision(4)
       << sp.SplatLayerWeights[0] << ", " << sp.SplatLayerWeights[1] << ", "
       << sp.SplatLayerWeights[2] << ", " << sp.SplatLayerWeights[3] << ", "
       << sp.SplatLayerWeights[4] << ", " << sp.SplatLayerWeights[5] << ", "
       << sp.SplatLayerWeights[6] << ", " << sp.SplatLayerWeights[7] << "]\n";
    ss << "    flowmapWeight: " << sp.FlowmapWeight << "\n";
    ss << "    alignToNormalBlend: " << sp.AlignToNormalBlend << "\n";
    ss << "    minScale: " << sp.MinScale << "\n";
    ss << "    maxScale: " << sp.MaxScale << "\n";
    ss << "    cullDistance: " << std::setprecision(2) << sp.CullDistance << "\n";
    ss << "    scaleToZeroStart: " << sp.ScaleToZeroStart << "\n";
    ss << "    ditherTransitionWidth: " << sp.DitherTransitionWidth << "\n";
    if (!sp.ParentSpeciesId.empty()) ss << "    parentSpeciesId: \"" << EscapeToken(sp.ParentSpeciesId) << "\"\n";
    ss << "    clusterRadiusMin: " << sp.ClusterRadiusMin << "\n";
    ss << "    clusterRadiusMax: " << sp.ClusterRadiusMax << "\n";
    ss << "    clusterCountMin: " << sp.ClusterCountMin << "\n";
    ss << "    clusterCountMax: " << sp.ClusterCountMax << "\n";
    ss << "    noiseClumpingScale: " << std::setprecision(4) << sp.NoiseClumpingScale << "\n";
    ss << "    noiseClumpingStrength: " << sp.NoiseClumpingStrength << "\n";
    ss << "    canopyRadiusMeters: " << std::setprecision(3) << sp.CanopyRadiusMeters << "\n";
    ss << "    shadeTolerance: " << std::setprecision(4) << sp.ShadeTolerance << "\n";
    ss << "    isProceduralOnly: " << (sp.IsProceduralOnly ? "true" : "false") << "\n";
    ss << "    proceduralRingRadius: " << std::setprecision(2) << sp.ProceduralRingRadius << "\n";
    ss << "    enableTrunkCollider: " << (sp.EnableTrunkCollider ? "true" : "false") << "\n";
    ss << "    trunkColliderRadius: " << std::setprecision(3) << sp.TrunkColliderRadius << "\n";
    ss << "    trunkColliderHeight: " << sp.TrunkColliderHeight << "\n";
    ss << "    enableNavObstacle: " << (sp.EnableNavObstacle ? "true" : "false") << "\n";
    ss << "    destructible: " << (sp.Destructible ? "true" : "false") << "\n";
    if (!sp.DynamicFellingPrefabPath.empty()) {
        ss << "    dynamicFellingPrefabPath: \"" << EscapeToken(sp.DynamicFellingPrefabPath) << "\"\n";
    }
    ss << "    enableNanite: " << (sp.EnableNanite ? "true" : "false") << "\n";
    ss << "    nanitePreserveArea: " << (sp.NanitePreserveArea ? "true" : "false") << "\n";
    ss << "    nanitePreserveAreaScale: " << std::setprecision(4)
       << std::clamp(sp.NanitePreserveAreaScale, 0.5f, 2.0f) << "\n";
    ss << "}\n";
    return ss.str();
}

std::uint64_t FoliageContainer::ComputeSpeciesSpecHash(const FoliageSpeciesRuntimeDesc& sp) {
    const std::string text = SerializeSpeciesAssetDSL(sp);
    std::uint64_t h = 14695981039346656037ull;
    for (unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

bool FoliageContainer::ParseSpeciesAssetDSL(const char* text,
                                            std::size_t length,
                                            FoliageSpeciesRuntimeDesc& outSpecies) {
    if (!text || length == 0u) return false;
    outSpecies = FoliageSpeciesRuntimeDesc{};
    std::string_view sv(text, length);
    if (sv.find("FoliageSpecies") == std::string_view::npos) return false;

    auto parseArray = [](std::string_view val, float* dst, std::size_t cap) {
        const auto lb = val.find('[');
        const auto rb = val.find(']');
        if (lb == std::string_view::npos || rb == std::string_view::npos || rb <= lb) return;
        const auto parts = SplitFields(val.substr(lb + 1u, rb - lb - 1u), ',');
        for (std::size_t i = 0u; i < std::min(cap, parts.size()); ++i) {
            const std::string t(Trim(parts[i]));
            dst[i] = std::strtof(t.c_str(), nullptr);
        }
    };

    std::size_t pos = 0u;
    while (pos < sv.size()) {
        std::size_t nl = sv.find('\n', pos);
        if (nl == std::string_view::npos) nl = sv.size();
        const std::string_view line = Trim(sv.substr(pos, nl - pos));
        pos = nl + 1u;
        const auto colon = line.find(':');
        if (colon == std::string_view::npos) continue;
        const std::string_view k = Trim(line.substr(0u, colon));
        const std::string_view vRaw = Trim(line.substr(colon + 1u));
        const std::string vStr(vRaw);
        if (k == "speciesId") outSpecies.SpeciesId = Unquote(vRaw);
        else if (k == "lodCount") outSpecies.LODCount = std::clamp<std::uint32_t>(std::strtoul(vStr.c_str(), nullptr, 10), 1u, 4u);
        else if (k == "mesh0") outSpecies.MeshPaths[0] = Unquote(vRaw);
        else if (k == "mesh1") outSpecies.MeshPaths[1] = Unquote(vRaw);
        else if (k == "mesh2") outSpecies.MeshPaths[2] = Unquote(vRaw);
        else if (k == "mesh3") outSpecies.MeshPaths[3] = Unquote(vRaw);
        else if (k == "lodDistances") parseArray(vRaw, outSpecies.LODDistances.data(), 4u);
        else if (k == "materialPath") outSpecies.MaterialPath = Unquote(vRaw);
        else if (k == "impostorAlbedoPath") outSpecies.ImpostorAlbedoPath = Unquote(vRaw);
        else if (k == "impostorNormalPath") outSpecies.ImpostorNormalPath = Unquote(vRaw);
        else if (k == "impostorDepthPath") outSpecies.ImpostorDepthPath = Unquote(vRaw);
        else if (k == "shadowPolicy") {
            const std::string sp = Unquote(vRaw);
            outSpecies.ShadowPolicy = (sp == "NearOnly") ? Kite::SDK::FoliageShadowPolicy::NearOnly
                : ((sp == "None") ? Kite::SDK::FoliageShadowPolicy::None : Kite::SDK::FoliageShadowPolicy::Full);
        }
        else if (k == "minSpacingMeters") outSpecies.MinSpacingMeters = std::strtof(vStr.c_str(), nullptr);
        else if (k == "densityPerSqM") outSpecies.DensityPerSqM = std::strtof(vStr.c_str(), nullptr);
        else if (k == "minHeight") outSpecies.MinHeight = std::strtof(vStr.c_str(), nullptr);
        else if (k == "maxHeight") outSpecies.MaxHeight = std::strtof(vStr.c_str(), nullptr);
        else if (k == "minSlopeDeg") outSpecies.MinSlopeDeg = std::strtof(vStr.c_str(), nullptr);
        else if (k == "maxSlopeDeg") outSpecies.MaxSlopeDeg = std::strtof(vStr.c_str(), nullptr);
        else if (k == "splatLayerWeights") parseArray(vRaw, outSpecies.SplatLayerWeights.data(), 8u);
        else if (k == "flowmapWeight") outSpecies.FlowmapWeight = std::strtof(vStr.c_str(), nullptr);
        else if (k == "alignToNormalBlend") outSpecies.AlignToNormalBlend = std::strtof(vStr.c_str(), nullptr);
        else if (k == "minScale") outSpecies.MinScale = std::strtof(vStr.c_str(), nullptr);
        else if (k == "maxScale") outSpecies.MaxScale = std::strtof(vStr.c_str(), nullptr);
        else if (k == "cullDistance") outSpecies.CullDistance = std::strtof(vStr.c_str(), nullptr);
        else if (k == "scaleToZeroStart") outSpecies.ScaleToZeroStart = std::strtof(vStr.c_str(), nullptr);
        else if (k == "ditherTransitionWidth") outSpecies.DitherTransitionWidth = std::strtof(vStr.c_str(), nullptr);
        else if (k == "parentSpeciesId") outSpecies.ParentSpeciesId = Unquote(vRaw);
        else if (k == "clusterRadiusMin") outSpecies.ClusterRadiusMin = std::strtof(vStr.c_str(), nullptr);
        else if (k == "clusterRadiusMax") outSpecies.ClusterRadiusMax = std::strtof(vStr.c_str(), nullptr);
        else if (k == "clusterCountMin") outSpecies.ClusterCountMin = std::strtoul(vStr.c_str(), nullptr, 10);
        else if (k == "clusterCountMax") outSpecies.ClusterCountMax = std::strtoul(vStr.c_str(), nullptr, 10);
        else if (k == "noiseClumpingScale") outSpecies.NoiseClumpingScale = std::strtof(vStr.c_str(), nullptr);
        else if (k == "noiseClumpingStrength") outSpecies.NoiseClumpingStrength = std::strtof(vStr.c_str(), nullptr);
        else if (k == "canopyRadiusMeters") outSpecies.CanopyRadiusMeters = std::strtof(vStr.c_str(), nullptr);
        else if (k == "shadeTolerance") outSpecies.ShadeTolerance = std::strtof(vStr.c_str(), nullptr);
        else if (k == "isProceduralOnly") outSpecies.IsProceduralOnly = (vRaw == "true" || vRaw == "1");
        else if (k == "proceduralRingRadius") outSpecies.ProceduralRingRadius = std::strtof(vStr.c_str(), nullptr);
        else if (k == "enableTrunkCollider") outSpecies.EnableTrunkCollider = (vRaw == "true" || vRaw == "1");
        else if (k == "trunkColliderRadius") outSpecies.TrunkColliderRadius = std::strtof(vStr.c_str(), nullptr);
        else if (k == "trunkColliderHeight") outSpecies.TrunkColliderHeight = std::strtof(vStr.c_str(), nullptr);
        else if (k == "enableNavObstacle") outSpecies.EnableNavObstacle = (vRaw == "true" || vRaw == "1");
        else if (k == "destructible") outSpecies.Destructible = (vRaw == "true" || vRaw == "1");
        else if (k == "dynamicFellingPrefabPath") outSpecies.DynamicFellingPrefabPath = Unquote(vRaw);
        else if (k == "enableNanite") outSpecies.EnableNanite = (vRaw == "true" || vRaw == "1");
        else if (k == "nanitePreserveArea") outSpecies.NanitePreserveArea = (vRaw == "true" || vRaw == "1");
        else if (k == "nanitePreserveAreaScale") outSpecies.NanitePreserveAreaScale = std::clamp(std::strtof(vStr.c_str(), nullptr), 0.5f, 2.0f);
    }
    outSpecies.SpecHash = ComputeSpeciesSpecHash(outSpecies);
    return !outSpecies.SpeciesId.empty();
}

std::string FoliageContainer::SerializeNativeVolumePayloadV2(const NativeFoliageVolume& d) {
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << "Format=foliage-native-v2\n"
       << "Visible=" << (d.Visible ? 1u : 0u) << "\n"
       << "EnableStreaming=" << (d.EnableStreaming ? 1u : 0u) << "\n"
       << "StreamInRadius=" << d.StreamInRadius << "\n"
       << "StreamOutRadius=" << d.StreamOutRadius << "\n"
       << "CellSizeMeters=" << d.CellSizeMeters << "\n"
       << "MaxActiveTrunkColliders=" << d.MaxActiveTrunkColliders << "\n"
       << "TrunkCollisionRadiusMeters=" << d.TrunkCollisionRadiusMeters << "\n"
       << "DataPath=" << d.DataPath << "\n"
       << "SpeciesCount=" << d.SpeciesPalette.size() << "\n";
    for (std::size_t i = 0u; i < d.SpeciesPalette.size(); ++i) {
        const auto& sp = d.SpeciesPalette[i];
        ss << "Species." << i << ".Core=" << EscapeToken(sp.SpeciesId) << "|" << EscapeToken(sp.SpeciesAssetPath)
           << "|" << EscapeToken(sp.MaterialPath) << "|" << sp.LODCount << "|"
           << static_cast<std::uint32_t>(sp.ShadowPolicy) << "|" << EscapeToken(sp.ParentSpeciesId) << "\n"
           << "Species." << i << ".Meshes=" << EscapeToken(sp.MeshPaths[0]) << "|" << EscapeToken(sp.MeshPaths[1])
           << "|" << EscapeToken(sp.MeshPaths[2]) << "|" << EscapeToken(sp.MeshPaths[3]) << "|"
           << sp.LODDistances[0] << "|" << sp.LODDistances[1] << "|" << sp.LODDistances[2] << "|" << sp.LODDistances[3] << "\n"
           << "Species." << i << ".Impostors=" << EscapeToken(sp.ImpostorAlbedoPath) << "|"
           << EscapeToken(sp.ImpostorNormalPath) << "|" << EscapeToken(sp.ImpostorDepthPath) << "\n"
           << "Species." << i << ".Placement=" << sp.MinSpacingMeters << "|" << sp.DensityPerSqM << "|"
           << sp.MinHeight << "|" << sp.MaxHeight << "|" << sp.MinSlopeDeg << "|" << sp.MaxSlopeDeg << "|"
           << sp.FlowmapWeight << "|" << sp.AlignToNormalBlend << "|" << sp.MinScale << "|" << sp.MaxScale << "|"
           << sp.CullDistance << "|" << sp.ScaleToZeroStart << "|" << sp.DitherTransitionWidth << "\n"
           << "Species." << i << ".Splats=" << sp.SplatLayerWeights[0] << "|" << sp.SplatLayerWeights[1] << "|"
           << sp.SplatLayerWeights[2] << "|" << sp.SplatLayerWeights[3] << "|"
           << sp.SplatLayerWeights[4] << "|" << sp.SplatLayerWeights[5] << "|"
           << sp.SplatLayerWeights[6] << "|" << sp.SplatLayerWeights[7] << "\n"
           << "Species." << i << ".Ecology=" << sp.ClusterRadiusMin << "|" << sp.ClusterRadiusMax << "|"
           << sp.ClusterCountMin << "|" << sp.ClusterCountMax << "|"
           << sp.NoiseClumpingScale << "|" << sp.NoiseClumpingStrength << "|"
           << sp.CanopyRadiusMeters << "|" << sp.ShadeTolerance << "|"
           << (sp.IsProceduralOnly ? 1u : 0u) << "|" << sp.ProceduralRingRadius << "\n"
           << "Species." << i << ".Physics=" << (sp.EnableTrunkCollider ? 1u : 0u) << "|"
           << sp.TrunkColliderRadius << "|" << sp.TrunkColliderHeight << "|"
           << (sp.EnableNavObstacle ? 1u : 0u) << "|" << (sp.Destructible ? 1u : 0u) << "|"
           << EscapeToken(sp.DynamicFellingPrefabPath) << "|" << sp.SpecHash << "\n"
           << "Species." << i << ".Nanite=" << (sp.EnableNanite ? 1u : 0u) << "|"
           << (sp.NanitePreserveArea ? 1u : 0u) << "|"
           << std::clamp(sp.NanitePreserveAreaScale, 0.5f, 2.0f) << "\n";
    }
    std::vector<const FoliageCellOverride*> nonEmpty;
    for (const auto& ov : d.Overrides) {
        if (!ov.IsEmpty()) nonEmpty.push_back(&ov);
    }
    ss << "OverrideCount=" << nonEmpty.size() << "\n";
    for (std::size_t oi = 0u; oi < nonEmpty.size(); ++oi) {
        const auto& ov = *nonEmpty[oi];
        ss << "Override." << oi << ".Cell=" << ov.CellX << "|" << ov.CellZ << "|"
           << ov.ManualAdditions.size() << "|" << ov.SuppressedKeys.size() << "|" << ov.EraseZones.size() << "\n";
        for (std::size_t mi = 0u; mi < ov.ManualAdditions.size(); ++mi) {
            const auto& m = ov.ManualAdditions[mi];
            const auto& inst = m.Instance;
            ss << "Override." << oi << ".Man." << mi << "=" << EscapeToken(m.SpeciesId) << "|"
               << inst.TransformRow0[0] << "|" << inst.TransformRow0[1] << "|" << inst.TransformRow0[2] << "|" << inst.TransformRow0[3] << "|"
               << inst.TransformRow1[0] << "|" << inst.TransformRow1[1] << "|" << inst.TransformRow1[2] << "|" << inst.TransformRow1[3] << "|"
               << inst.TransformRow2[0] << "|" << inst.TransformRow2[1] << "|" << inst.TransformRow2[2] << "|" << inst.TransformRow2[3] << "|"
               << inst.Seed << "|" << inst.GroundColorTintRGBA8 << "|" << inst.ScaleBias << "|"
               << inst.DensityAndMaskFlags << "|" << (m.Felled ? 1u : 0u) << "\n";
        }
        for (std::size_t si = 0u; si < ov.SuppressedKeys.size(); ++si) {
            ss << "Override." << oi << ".Sup." << si << "="
               << EscapeToken(ov.SuppressedKeys[si].SpeciesId) << "|" << ov.SuppressedKeys[si].Seed << "\n";
        }
        for (std::size_t zi = 0u; zi < ov.EraseZones.size(); ++zi) {
            const auto& z = ov.EraseZones[zi];
            ss << "Override." << oi << ".Zone." << zi << "=" << z.CenterX << "|" << z.CenterZ << "|"
               << z.Radius << "|" << EscapeToken(z.SpeciesFilterId) << "\n";
        }
    }
    return ss.str();
}

void FoliageContainer::ParseNativeVolumePayload(NativeFoliageVolume& d, const char* payload, std::uint32_t bytes) {
    if (!payload || bytes == 0u) return;
    std::string_view sv(payload, bytes);
    std::size_t pos = 0u;
    auto flt = [](std::string_view s) { return std::strtof(std::string(s).c_str(), nullptr); };
    auto u32 = [](std::string_view s) { return static_cast<std::uint32_t>(std::strtoul(std::string(s).c_str(), nullptr, 10)); };
    auto i32 = [](std::string_view s) { return static_cast<std::int32_t>(std::strtol(std::string(s).c_str(), nullptr, 10)); };
    auto u64 = [](std::string_view s) { return static_cast<std::uint64_t>(std::strtoull(std::string(s).c_str(), nullptr, 10)); };

    while (pos < sv.size()) {
        std::size_t nl = sv.find('\n', pos);
        if (nl == std::string_view::npos) nl = sv.size();
        std::string_view line = sv.substr(pos, nl - pos);
        pos = nl + 1u;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1u);
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view k = line.substr(0u, eq);
        const std::string_view vRaw = line.substr(eq + 1u);
        const std::string val(vRaw);

        if (k == "Visible") d.Visible = (val == "1" || val == "true");
        else if (k == "EnableStreaming") d.EnableStreaming = (val == "1" || val == "true");
        else if (k == "StreamInRadius") d.StreamInRadius = std::max(1.0f, flt(vRaw));
        else if (k == "StreamOutRadius") d.StreamOutRadius = std::max(1.0f, flt(vRaw));
        else if (k == "CellSizeMeters") d.CellSizeMeters = std::max(8.0f, flt(vRaw));
        else if (k == "MaxActiveTrunkColliders") d.MaxActiveTrunkColliders = std::max(1u, u32(vRaw));
        else if (k == "TrunkCollisionRadiusMeters") d.TrunkCollisionRadiusMeters = std::max(1.0f, flt(vRaw));
        else if (k == "DataPath") d.DataPath = val;
        else if (k == "SpeciesCount") {
            d.SpeciesPalette.assign(std::min<std::size_t>(u32(vRaw), 1024u), FoliageSpeciesRuntimeDesc{});
        } else if (k.starts_with("Species.")) {
            const auto rest = k.substr(8u);
            const auto dot = rest.find('.');
            if (dot == std::string_view::npos) continue;
            const std::size_t idx = u32(rest.substr(0u, dot));
            if (idx >= d.SpeciesPalette.size()) continue;
            auto& sp = d.SpeciesPalette[idx];
            const std::string_view sub = rest.substr(dot + 1u);
            const auto f = SplitFields(vRaw);
            if (sub == "Core" && f.size() >= 6u) {
                sp.SpeciesId = UnescapeToken(f[0]); sp.SpeciesAssetPath = UnescapeToken(f[1]);
                sp.MaterialPath = UnescapeToken(f[2]);
                sp.LODCount = std::clamp(u32(f[3]), 1u, 4u);
                sp.ShadowPolicy = static_cast<Kite::SDK::FoliageShadowPolicy>(u32(f[4]));
                sp.ParentSpeciesId = UnescapeToken(f[5]);
            } else if (sub == "Meshes" && f.size() >= 8u) {
                for (int i = 0; i < 4; ++i) sp.MeshPaths[i] = UnescapeToken(f[i]);
                for (int i = 0; i < 4; ++i) sp.LODDistances[i] = flt(f[4 + i]);
            } else if (sub == "Impostors" && f.size() >= 3u) {
                sp.ImpostorAlbedoPath = UnescapeToken(f[0]);
                sp.ImpostorNormalPath = UnescapeToken(f[1]);
                sp.ImpostorDepthPath = UnescapeToken(f[2]);
            } else if (sub == "Placement" && f.size() >= 13u) {
                sp.MinSpacingMeters = flt(f[0]); sp.DensityPerSqM = flt(f[1]);
                sp.MinHeight = flt(f[2]); sp.MaxHeight = flt(f[3]);
                sp.MinSlopeDeg = flt(f[4]); sp.MaxSlopeDeg = flt(f[5]);
                sp.FlowmapWeight = flt(f[6]); sp.AlignToNormalBlend = flt(f[7]);
                sp.MinScale = flt(f[8]); sp.MaxScale = flt(f[9]);
                sp.CullDistance = flt(f[10]); sp.ScaleToZeroStart = flt(f[11]);
                sp.DitherTransitionWidth = flt(f[12]);
            } else if (sub == "Splats" && f.size() >= 8u) {
                for (int i = 0; i < 8; ++i) sp.SplatLayerWeights[i] = flt(f[i]);
            } else if (sub == "Ecology" && f.size() >= 10u) {
                sp.ClusterRadiusMin = flt(f[0]); sp.ClusterRadiusMax = flt(f[1]);
                sp.ClusterCountMin = u32(f[2]); sp.ClusterCountMax = u32(f[3]);
                sp.NoiseClumpingScale = flt(f[4]); sp.NoiseClumpingStrength = flt(f[5]);
                sp.CanopyRadiusMeters = flt(f[6]); sp.ShadeTolerance = flt(f[7]);
                sp.IsProceduralOnly = (u32(f[8]) != 0u); sp.ProceduralRingRadius = flt(f[9]);
            } else if (sub == "Physics" && f.size() >= 7u) {
                sp.EnableTrunkCollider = (u32(f[0]) != 0u);
                sp.TrunkColliderRadius = flt(f[1]); sp.TrunkColliderHeight = flt(f[2]);
                sp.EnableNavObstacle = (u32(f[3]) != 0u);
                sp.Destructible = (u32(f[4]) != 0u);
                sp.DynamicFellingPrefabPath = UnescapeToken(f[5]);
                sp.SpecHash = u64(f[6]);
            } else if (sub == "Nanite" && f.size() >= 3u) {
                sp.EnableNanite = (u32(f[0]) != 0u);
                sp.NanitePreserveArea = (u32(f[1]) != 0u);
                sp.NanitePreserveAreaScale = std::clamp(flt(f[2]), 0.5f, 2.0f);
            }
        } else if (k == "OverrideCount") {
            d.Overrides.assign(std::min<std::size_t>(u32(vRaw), 262144u), FoliageCellOverride{});
        } else if (k.starts_with("Override.")) {
            const auto rest = k.substr(9u);
            const auto dot = rest.find('.');
            if (dot == std::string_view::npos) continue;
            const std::size_t oi = u32(rest.substr(0u, dot));
            if (oi >= d.Overrides.size()) continue;
            auto& ov = d.Overrides[oi];
            const std::string_view sub = rest.substr(dot + 1u);
            const auto f = SplitFields(vRaw);
            if (sub == "Cell" && f.size() >= 5u) {
                ov.CellX = i32(f[0]); ov.CellZ = i32(f[1]);
                ov.ManualAdditions.resize(std::min<std::size_t>(u32(f[2]), 1000000u));
                ov.SuppressedKeys.resize(std::min<std::size_t>(u32(f[3]), 1000000u));
                ov.EraseZones.resize(std::min<std::size_t>(u32(f[4]), 100000u));
            } else if (sub.starts_with("Man.") && f.size() >= 18u) {
                const std::size_t mi = u32(sub.substr(4u));
                if (mi >= ov.ManualAdditions.size()) continue;
                auto& m = ov.ManualAdditions[mi];
                m.SpeciesId = UnescapeToken(f[0]);
                for (int j = 0; j < 4; ++j) {
                    m.Instance.TransformRow0[j] = flt(f[1 + j]);
                    m.Instance.TransformRow1[j] = flt(f[5 + j]);
                    m.Instance.TransformRow2[j] = flt(f[9 + j]);
                }
                m.Instance.Seed = u32(f[13]);
                m.Instance.GroundColorTintRGBA8 = u32(f[14]);
                m.Instance.ScaleBias = flt(f[15]);
                m.Instance.DensityAndMaskFlags = u32(f[16]);
                m.Felled = (u32(f[17]) != 0u);
            } else if (sub.starts_with("Sup.") && f.size() >= 2u) {
                const std::size_t si = u32(sub.substr(4u));
                if (si < ov.SuppressedKeys.size()) {
                    ov.SuppressedKeys[si] = {UnescapeToken(f[0]), u32(f[1])};
                }
            } else if (sub.starts_with("Zone.") && f.size() >= 4u) {
                const std::size_t zi = u32(sub.substr(5u));
                if (zi < ov.EraseZones.size()) {
                    ov.EraseZones[zi] = {flt(f[0]), flt(f[1]), flt(f[2]), UnescapeToken(f[3])};
                }
            }
        }
    }
    for (auto& sp : d.SpeciesPalette) {
        if (sp.SpecHash == 0ull) sp.SpecHash = ComputeSpeciesSpecHash(sp);
    }
}

} // namespace KiteFoliage
