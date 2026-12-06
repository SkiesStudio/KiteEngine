#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string_view>

namespace KiteFoliage {
namespace {

struct FoliKTDCHeaderV2 {
    char Magic[4] = {'K', 'T', 'D', 'C'};
    std::uint32_t ContainerVersion = 1u;
    char DomainFourCC[4] = {'F', 'O', 'L', 'I'};
    std::uint32_t Flags = 0u;
    std::uint32_t SectionCount = 0u;
    std::uint32_t Reserved0 = 0u;
    std::uint64_t PayloadOffset64 = 0ull;
    std::uint64_t TotalSize64 = 0ull;
    std::uint8_t ProductKey[32]{};
    std::uint32_t HeaderCRC32 = 0u;
    std::uint32_t Reserved1 = 0u;
};
static_assert(sizeof(FoliKTDCHeaderV2) == 80u);

struct FoliKTDCSectionEntryV2 {
    char SectionFourCC[4] = {0, 0, 0, 0};
    std::uint32_t SectionSchemaVersion = 1u;
    std::uint32_t SectionFlags = 1u;
    std::uint32_t Reserved = 0u;
    std::uint64_t Offset64 = 0ull;
    std::uint64_t Size64 = 0ull;
    std::uint32_t SectionCRC32 = 0u;
    std::uint32_t UncompressedSizeOrFlags = 0u;
};
static_assert(sizeof(FoliKTDCSectionEntryV2) == 40u);

std::uint64_t Align8(std::uint64_t v) noexcept {
    return (v + 7ull) & ~7ull;
}

std::uint32_t ComputeCRC32(const void* data, std::size_t size, std::uint32_t seed = 0u) noexcept {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0u; i < 256u; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
            }
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = seed ^ 0xFFFFFFFFu;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0u; i < size; ++i) {
        crc = table[(crc ^ bytes[i]) & 0xFFu] ^ (crc >> 8u);
    }
    return crc ^ 0xFFFFFFFFu;
}

template <typename T>
void AppendPOD(std::vector<std::uint8_t>& buf, const T& v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    buf.insert(buf.end(), p, p + sizeof(T));
}

void AppendStr(std::vector<std::uint8_t>& buf, const std::string& s) {
    const std::uint32_t len = static_cast<std::uint32_t>(s.size());
    AppendPOD(buf, len);
    if (len > 0u) {
        buf.insert(buf.end(), reinterpret_cast<const std::uint8_t*>(s.data()),
                   reinterpret_cast<const std::uint8_t*>(s.data()) + len);
    }
}

bool ReadBytes(const std::uint8_t* data, std::size_t size, std::size_t& cursor, void* dst, std::size_t count) {
    if (cursor + count > size) return false;
    std::memcpy(dst, data + cursor, count);
    cursor += count;
    return true;
}

template <typename T>
bool ReadPOD(const std::uint8_t* data, std::size_t size, std::size_t& cursor, T& out) {
    return ReadBytes(data, size, cursor, &out, sizeof(T));
}

bool ReadStr(const std::uint8_t* data, std::size_t size, std::size_t& cursor, std::string& out) {
    std::uint32_t len = 0u;
    if (!ReadPOD(data, size, cursor, len) || len > 1024u * 1024u || cursor + len > size) return false;
    out.assign(reinterpret_cast<const char*>(data + cursor), len);
    cursor += len;
    return true;
}

bool ReadVfsExactRange(const Kite::SDK::AssetIOService* assetIO,
                       std::uint64_t owner,
                       const char* path,
                       std::uint64_t offset,
                       std::uint64_t byteCount,
                       std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    if (byteCount == 0ull) return true;
    if (!assetIO || !assetIO->ReadVfsBinaryRange || !path || owner == 0ull) return false;
    struct SinkUser {
        std::vector<std::uint8_t>* Dst = nullptr;
    } user{&outBytes};
    auto sink = [](void* u, const void* ptr, std::uint64_t sz) -> bool {
        auto* su = static_cast<SinkUser*>(u);
        if (!su || !su->Dst || (!ptr && sz > 0ull)) return false;
        const auto* b = static_cast<const std::uint8_t*>(ptr);
        su->Dst->insert(su->Dst->end(), b, b + static_cast<std::size_t>(sz));
        return true;
    };
    outBytes.reserve(static_cast<std::size_t>(byteCount));
    return assetIO->ReadVfsBinaryRange(assetIO->User, owner, path, offset, byteCount, sink, &user) ==
               Kite::SDK::AssetIOStatus::Ok &&
           outBytes.size() == static_cast<std::size_t>(byteCount);
}

void SerializeSpecSection(const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                          std::vector<std::uint8_t>& outSec) {
    outSec.clear();
    const std::uint32_t magic = 0x53504532u; // '2EPS'
    const std::uint32_t count = static_cast<std::uint32_t>(palette.size());
    AppendPOD(outSec, magic);
    AppendPOD(outSec, count);
    for (const auto& sp : palette) {
        AppendStr(outSec, sp.SpeciesId);
        AppendStr(outSec, sp.SpeciesAssetPath);
        AppendStr(outSec, sp.MaterialPath);
        AppendPOD(outSec, sp.LODCount);
        for (std::uint32_t li = 0u; li < 4u; ++li) {
            AppendStr(outSec, sp.MeshPaths[li]);
            AppendPOD(outSec, sp.LODDistances[li]);
        }
        AppendStr(outSec, sp.ImpostorAlbedoPath);
        AppendStr(outSec, sp.ImpostorNormalPath);
        AppendStr(outSec, sp.ImpostorDepthPath);
        const std::uint8_t policy = static_cast<std::uint8_t>(sp.ShadowPolicy);
        AppendPOD(outSec, policy);
        AppendPOD(outSec, sp.MinSpacingMeters);
        AppendPOD(outSec, sp.DensityPerSqM);
        AppendPOD(outSec, sp.MinHeight);
        AppendPOD(outSec, sp.MaxHeight);
        AppendPOD(outSec, sp.MinSlopeDeg);
        AppendPOD(outSec, sp.MaxSlopeDeg);
        AppendPOD(outSec, sp.SplatLayerWeights);
        AppendPOD(outSec, sp.FlowmapWeight);
        AppendPOD(outSec, sp.AlignToNormalBlend);
        AppendPOD(outSec, sp.MinScale);
        AppendPOD(outSec, sp.MaxScale);
        AppendPOD(outSec, sp.CullDistance);
        AppendPOD(outSec, sp.ScaleToZeroStart);
        AppendPOD(outSec, sp.DitherTransitionWidth);
        AppendStr(outSec, sp.ParentSpeciesId);
        AppendPOD(outSec, sp.ClusterRadiusMin);
        AppendPOD(outSec, sp.ClusterRadiusMax);
        AppendPOD(outSec, sp.ClusterCountMin);
        AppendPOD(outSec, sp.ClusterCountMax);
        AppendPOD(outSec, sp.NoiseClumpingScale);
        AppendPOD(outSec, sp.NoiseClumpingStrength);
        AppendPOD(outSec, sp.CanopyRadiusMeters);
        AppendPOD(outSec, sp.ShadeTolerance);
        const std::uint8_t procFlag = sp.IsProceduralOnly ? 1u : 0u;
        const std::uint8_t trunkFlag = sp.EnableTrunkCollider ? 1u : 0u;
        const std::uint8_t navFlag = sp.EnableNavObstacle ? 1u : 0u;
        const std::uint8_t destFlag = sp.Destructible ? 1u : 0u;
        AppendPOD(outSec, procFlag);
        AppendPOD(outSec, sp.ProceduralRingRadius);
        AppendPOD(outSec, trunkFlag);
        AppendPOD(outSec, sp.TrunkColliderRadius);
        AppendPOD(outSec, sp.TrunkColliderHeight);
        AppendPOD(outSec, navFlag);
        AppendPOD(outSec, destFlag);
        AppendStr(outSec, sp.DynamicFellingPrefabPath);
        AppendPOD(outSec, sp.SpecHash);
    }
}

bool DeserializeSpecSection(const std::uint8_t* data,
                            std::size_t size,
                            std::vector<FoliageSpeciesRuntimeDesc>& outPalette) {
    outPalette.clear();
    std::size_t cursor = 0u;
    std::uint32_t magic = 0u;
    std::uint32_t count = 0u;
    if (!ReadPOD(data, size, cursor, magic) || magic != 0x53504532u ||
        !ReadPOD(data, size, cursor, count) || count > 4096u) {
        return false;
    }
    outPalette.resize(count);
    for (std::uint32_t i = 0u; i < count; ++i) {
        auto& sp = outPalette[i];
        std::uint8_t policy = 0u, procFlag = 0u, trunkFlag = 0u, navFlag = 0u, destFlag = 0u;
        if (!ReadStr(data, size, cursor, sp.SpeciesId) ||
            !ReadStr(data, size, cursor, sp.SpeciesAssetPath) ||
            !ReadStr(data, size, cursor, sp.MaterialPath) ||
            !ReadPOD(data, size, cursor, sp.LODCount)) {
            return false;
        }
        sp.LODCount = std::clamp<std::uint32_t>(sp.LODCount, 1u, 4u);
        for (std::uint32_t li = 0u; li < 4u; ++li) {
            if (!ReadStr(data, size, cursor, sp.MeshPaths[li]) ||
                !ReadPOD(data, size, cursor, sp.LODDistances[li])) {
                return false;
            }
        }
        if (!ReadStr(data, size, cursor, sp.ImpostorAlbedoPath) ||
            !ReadStr(data, size, cursor, sp.ImpostorNormalPath) ||
            !ReadStr(data, size, cursor, sp.ImpostorDepthPath) ||
            !ReadPOD(data, size, cursor, policy) ||
            !ReadPOD(data, size, cursor, sp.MinSpacingMeters) ||
            !ReadPOD(data, size, cursor, sp.DensityPerSqM) ||
            !ReadPOD(data, size, cursor, sp.MinHeight) ||
            !ReadPOD(data, size, cursor, sp.MaxHeight) ||
            !ReadPOD(data, size, cursor, sp.MinSlopeDeg) ||
            !ReadPOD(data, size, cursor, sp.MaxSlopeDeg) ||
            !ReadPOD(data, size, cursor, sp.SplatLayerWeights) ||
            !ReadPOD(data, size, cursor, sp.FlowmapWeight) ||
            !ReadPOD(data, size, cursor, sp.AlignToNormalBlend) ||
            !ReadPOD(data, size, cursor, sp.MinScale) ||
            !ReadPOD(data, size, cursor, sp.MaxScale) ||
            !ReadPOD(data, size, cursor, sp.CullDistance) ||
            !ReadPOD(data, size, cursor, sp.ScaleToZeroStart) ||
            !ReadPOD(data, size, cursor, sp.DitherTransitionWidth) ||
            !ReadStr(data, size, cursor, sp.ParentSpeciesId) ||
            !ReadPOD(data, size, cursor, sp.ClusterRadiusMin) ||
            !ReadPOD(data, size, cursor, sp.ClusterRadiusMax) ||
            !ReadPOD(data, size, cursor, sp.ClusterCountMin) ||
            !ReadPOD(data, size, cursor, sp.ClusterCountMax) ||
            !ReadPOD(data, size, cursor, sp.NoiseClumpingScale) ||
            !ReadPOD(data, size, cursor, sp.NoiseClumpingStrength) ||
            !ReadPOD(data, size, cursor, sp.CanopyRadiusMeters) ||
            !ReadPOD(data, size, cursor, sp.ShadeTolerance) ||
            !ReadPOD(data, size, cursor, procFlag) ||
            !ReadPOD(data, size, cursor, sp.ProceduralRingRadius) ||
            !ReadPOD(data, size, cursor, trunkFlag) ||
            !ReadPOD(data, size, cursor, sp.TrunkColliderRadius) ||
            !ReadPOD(data, size, cursor, sp.TrunkColliderHeight) ||
            !ReadPOD(data, size, cursor, navFlag) ||
            !ReadPOD(data, size, cursor, destFlag) ||
            !ReadStr(data, size, cursor, sp.DynamicFellingPrefabPath) ||
            !ReadPOD(data, size, cursor, sp.SpecHash)) {
            return false;
        }
        sp.ShadowPolicy = static_cast<Kite::SDK::FoliageShadowPolicy>(policy);
        sp.IsProceduralOnly = (procFlag != 0u);
        sp.EnableTrunkCollider = (trunkFlag != 0u);
        sp.EnableNavObstacle = (navFlag != 0u);
        sp.Destructible = (destFlag != 0u);
    }
    return true;
}

void SerializeOvrdSection(const std::vector<FoliageCellOverride>& overrides,
                          std::vector<std::uint8_t>& outSec) {
    outSec.clear();
    const std::uint32_t magic = 0x4F565232u; // '2RVO'
    std::uint32_t nonEmptyCount = 0u;
    for (const auto& ov : overrides) {
        if (!ov.IsEmpty()) ++nonEmptyCount;
    }
    AppendPOD(outSec, magic);
    AppendPOD(outSec, nonEmptyCount);
    for (const auto& ov : overrides) {
        if (ov.IsEmpty()) continue;
        AppendPOD(outSec, ov.CellX);
        AppendPOD(outSec, ov.CellZ);
        const std::uint32_t manCount = static_cast<std::uint32_t>(ov.ManualAdditions.size());
        AppendPOD(outSec, manCount);
        for (const auto& m : ov.ManualAdditions) {
            AppendStr(outSec, m.SpeciesId);
            AppendPOD(outSec, m.Instance);
            const std::uint8_t felled = m.Felled ? 1u : 0u;
            AppendPOD(outSec, felled);
        }
        const std::uint32_t supCount = static_cast<std::uint32_t>(ov.SuppressedKeys.size());
        AppendPOD(outSec, supCount);
        for (const auto& sk : ov.SuppressedKeys) {
            AppendStr(outSec, sk.SpeciesId);
            AppendPOD(outSec, sk.Seed);
        }
        const std::uint32_t zoneCount = static_cast<std::uint32_t>(ov.EraseZones.size());
        AppendPOD(outSec, zoneCount);
        for (const auto& z : ov.EraseZones) {
            AppendPOD(outSec, z.CenterX);
            AppendPOD(outSec, z.CenterZ);
            AppendPOD(outSec, z.Radius);
            AppendStr(outSec, z.SpeciesFilterId);
        }
    }
}

bool DeserializeOvrdSection(const std::uint8_t* data,
                            std::size_t size,
                            std::vector<FoliageCellOverride>& outOverrides) {
    outOverrides.clear();
    std::size_t cursor = 0u;
    std::uint32_t magic = 0u;
    std::uint32_t cellCount = 0u;
    if (!ReadPOD(data, size, cursor, magic) || magic != 0x4F565232u ||
        !ReadPOD(data, size, cursor, cellCount) || cellCount > 262144u) {
        return false;
    }
    outOverrides.resize(cellCount);
    for (std::uint32_t ci = 0u; ci < cellCount; ++ci) {
        auto& ov = outOverrides[ci];
        std::uint32_t manCount = 0u, supCount = 0u, zoneCount = 0u;
        if (!ReadPOD(data, size, cursor, ov.CellX) ||
            !ReadPOD(data, size, cursor, ov.CellZ) ||
            !ReadPOD(data, size, cursor, manCount) || manCount > 2000000u) {
            return false;
        }
        ov.ManualAdditions.resize(manCount);
        for (std::uint32_t mi = 0u; mi < manCount; ++mi) {
            std::uint8_t felled = 0u;
            if (!ReadStr(data, size, cursor, ov.ManualAdditions[mi].SpeciesId) ||
                !ReadPOD(data, size, cursor, ov.ManualAdditions[mi].Instance) ||
                !ReadPOD(data, size, cursor, felled)) {
                return false;
            }
            ov.ManualAdditions[mi].Felled = (felled != 0u);
        }
        if (!ReadPOD(data, size, cursor, supCount) || supCount > 2000000u) return false;
        ov.SuppressedKeys.resize(supCount);
        for (std::uint32_t si = 0u; si < supCount; ++si) {
            if (!ReadStr(data, size, cursor, ov.SuppressedKeys[si].SpeciesId) ||
                !ReadPOD(data, size, cursor, ov.SuppressedKeys[si].Seed)) {
                return false;
            }
        }
        if (!ReadPOD(data, size, cursor, zoneCount) || zoneCount > 262144u) return false;
        ov.EraseZones.resize(zoneCount);
        for (std::uint32_t zi = 0u; zi < zoneCount; ++zi) {
            if (!ReadPOD(data, size, cursor, ov.EraseZones[zi].CenterX) ||
                !ReadPOD(data, size, cursor, ov.EraseZones[zi].CenterZ) ||
                !ReadPOD(data, size, cursor, ov.EraseZones[zi].Radius) ||
                !ReadStr(data, size, cursor, ov.EraseZones[zi].SpeciesFilterId)) {
                return false;
            }
        }
    }
    return true;
}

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

const FoliageSpeciesRuntimeDesc* FindSpeciesDesc(const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                                 const std::string& speciesId) {
    for (const auto& sp : palette) {
        if (sp.SpeciesId == speciesId) return &sp;
    }
    return nullptr;
}

void EnsureSpeciesGroupFromDesc(FoliageSpatialCell& cell,
                                const FoliageSpeciesRuntimeDesc* tmpl,
                                const std::string& speciesId,
                                FoliageCellSpeciesGroup*& outGroup) {
    for (auto& g : cell.Species) {
        if (g.SpeciesId == speciesId) {
            outGroup = &g;
            return;
        }
    }
    FoliageCellSpeciesGroup g{};
    g.SpeciesId = speciesId;
    if (tmpl) {
        g.MaterialPath = tmpl->MaterialPath;
        g.MeshPaths = tmpl->MeshPaths;
        g.LODDistances = tmpl->LODDistances;
        g.LODCount = tmpl->LODCount;
        g.ShadowPolicy = tmpl->ShadowPolicy;
        g.CullDistance = tmpl->CullDistance;
        g.ScaleToZeroStart = tmpl->ScaleToZeroStart;
        g.DitherTransitionWidth = tmpl->DitherTransitionWidth;
        g.SpecHash = tmpl->SpecHash;
    }
    cell.Species.push_back(std::move(g));
    outGroup = &cell.Species.back();
}

} // namespace

bool FoliageContainer::SerializeVolumeToBytes(const std::vector<FoliageSpatialCell>& cells,
                                              float cellSizeMeters,
                                              const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                              const std::vector<FoliageCellOverride>& overrides,
                                              const Kite::SDK::AssetIOService* assetIO,
                                              std::uint64_t owner,
                                              std::vector<std::uint8_t>& outBytes) {
    // Strip zero-disk IsProceduralOnly groups when writing persistent KTDC FOLI.
    std::vector<FoliageSpatialCell> persistentCells;
    persistentCells.reserve(cells.size());
    for (const auto& c : cells) {
        FoliageSpatialCell filtered = c;
        std::erase_if(filtered.Species, [&](const FoliageCellSpeciesGroup& g) {
            const auto* desc = FindSpeciesDesc(palette, g.SpeciesId);
            return desc && desc->IsProceduralOnly;
        });
        persistentCells.push_back(std::move(filtered));
    }

    std::vector<std::uint8_t> v1Bytes;
    if (!SerializeCellsToBytes(persistentCells, cellSizeMeters, assetIO, owner, v1Bytes) ||
        v1Bytes.size() < sizeof(FoliKTDCHeaderV2)) {
        return false;
    }

    if (palette.empty() && overrides.empty()) {
        outBytes = std::move(v1Bytes);
        return true;
    }

    FoliKTDCHeaderV2 v1Hdr{};
    std::memcpy(&v1Hdr, v1Bytes.data(), sizeof(v1Hdr));
    if (v1Hdr.SectionCount < 2u ||
        sizeof(FoliKTDCHeaderV2) + static_cast<std::size_t>(v1Hdr.SectionCount) * sizeof(FoliKTDCSectionEntryV2) > v1Bytes.size()) {
        return false;
    }

    const auto* v1Secs = reinterpret_cast<const FoliKTDCSectionEntryV2*>(v1Bytes.data() + sizeof(FoliKTDCHeaderV2));
    const std::uint8_t* metaPtr = v1Bytes.data() + v1Secs[0].Offset64;
    const std::size_t metaSize = static_cast<std::size_t>(v1Secs[0].Size64);
    const std::uint8_t* cellPtr = v1Bytes.data() + v1Secs[1].Offset64;
    const std::size_t cellSize = static_cast<std::size_t>(v1Secs[1].Size64);

    std::vector<std::uint8_t> specSec, ovrdSec;
    SerializeSpecSection(palette, specSec);
    SerializeOvrdSection(overrides, ovrdSec);

    std::vector<FoliKTDCSectionEntryV2> secs(4u);
    const std::uint64_t rawTableEnd = sizeof(FoliKTDCHeaderV2) + secs.size() * sizeof(FoliKTDCSectionEntryV2);
    const std::uint64_t payloadOffset = Align8(rawTableEnd);

    std::memcpy(secs[0].SectionFourCC, "META", 4);
    secs[0].SectionSchemaVersion = 1u;
    secs[0].SectionFlags = 1u;
    secs[0].Offset64 = payloadOffset;
    secs[0].Size64 = metaSize;
    secs[0].SectionCRC32 = v1Secs[0].SectionCRC32;

    std::memcpy(secs[1].SectionFourCC, "CELL", 4);
    secs[1].SectionSchemaVersion = 1u;
    secs[1].SectionFlags = 1u;
    secs[1].Offset64 = Align8(secs[0].Offset64 + secs[0].Size64);
    secs[1].Size64 = cellSize;
    secs[1].SectionCRC32 = v1Secs[1].SectionCRC32;

    // Optional v2 sections keep SectionFlags = 0 so v1 readers / ValidateMandatorySections remain valid.
    std::memcpy(secs[2].SectionFourCC, "SPEC", 4);
    secs[2].SectionSchemaVersion = 2u;
    secs[2].SectionFlags = 0u;
    secs[2].Offset64 = Align8(secs[1].Offset64 + secs[1].Size64);
    secs[2].Size64 = specSec.size();
    secs[2].SectionCRC32 = specSec.empty() ? 0u : ComputeCRC32(specSec.data(), specSec.size());

    std::memcpy(secs[3].SectionFourCC, "OVRD", 4);
    secs[3].SectionSchemaVersion = 2u;
    secs[3].SectionFlags = 0u;
    secs[3].Offset64 = Align8(secs[2].Offset64 + secs[2].Size64);
    secs[3].Size64 = ovrdSec.size();
    secs[3].SectionCRC32 = ovrdSec.empty() ? 0u : ComputeCRC32(ovrdSec.data(), ovrdSec.size());

    const std::uint64_t totalSize = Align8(secs[3].Offset64 + secs[3].Size64);
    FoliKTDCHeaderV2 hdr{};
    hdr.ContainerVersion = 1u;
    hdr.SectionCount = static_cast<std::uint32_t>(secs.size());
    hdr.PayloadOffset64 = rawTableEnd;
    hdr.TotalSize64 = totalSize;
    std::uint32_t hdrCrc = ComputeCRC32(&hdr, sizeof(hdr), 0u);
    hdrCrc = ComputeCRC32(secs.data(), secs.size() * sizeof(FoliKTDCSectionEntryV2), hdrCrc);
    hdr.HeaderCRC32 = hdrCrc;

    outBytes.assign(static_cast<std::size_t>(totalSize), 0u);
    std::memcpy(outBytes.data(), &hdr, sizeof(hdr));
    std::memcpy(outBytes.data() + sizeof(hdr), secs.data(), secs.size() * sizeof(FoliKTDCSectionEntryV2));
    if (metaSize > 0u) std::memcpy(outBytes.data() + secs[0].Offset64, metaPtr, metaSize);
    if (cellSize > 0u) std::memcpy(outBytes.data() + secs[1].Offset64, cellPtr, cellSize);
    if (!specSec.empty()) std::memcpy(outBytes.data() + secs[2].Offset64, specSec.data(), specSec.size());
    if (!ovrdSec.empty()) std::memcpy(outBytes.data() + secs[3].Offset64, ovrdSec.data(), ovrdSec.size());
    return true;
}

bool FoliageContainer::DeserializeVolumeFromBytes(const std::vector<std::uint8_t>& bytes,
                                                  const Kite::SDK::AssetIOService* assetIO,
                                                  std::uint64_t owner,
                                                  float& outCellSizeMeters,
                                                  std::vector<FoliageSpatialCell>& outCells,
                                                  std::vector<FoliageSpeciesRuntimeDesc>& outPalette,
                                                  std::vector<FoliageCellOverride>& outOverrides) {
    outPalette.clear();
    outOverrides.clear();
    if (!DeserializeCellsFromBytes(bytes, assetIO, owner, outCellSizeMeters, outCells)) {
        return false;
    }
    FoliKTDCHeaderV2 hdr{};
    std::memcpy(&hdr, bytes.data(), sizeof(hdr));
    const auto* entries = reinterpret_cast<const FoliKTDCSectionEntryV2*>(bytes.data() + sizeof(FoliKTDCHeaderV2));
    for (std::uint32_t i = 0u; i < hdr.SectionCount; ++i) {
        if (entries[i].Offset64 + entries[i].Size64 > bytes.size()) return false;
        if (std::memcmp(entries[i].SectionFourCC, "SPEC", 4) == 0 && entries[i].Size64 > 0u) {
            if (!DeserializeSpecSection(bytes.data() + entries[i].Offset64,
                                        static_cast<std::size_t>(entries[i].Size64),
                                        outPalette)) {
                return false;
            }
        } else if (std::memcmp(entries[i].SectionFourCC, "OVRD", 4) == 0 && entries[i].Size64 > 0u) {
            if (!DeserializeOvrdSection(bytes.data() + entries[i].Offset64,
                                        static_cast<std::size_t>(entries[i].Size64),
                                        outOverrides)) {
                return false;
            }
        }
    }
    return true;
}

bool FoliageContainer::SaveVolumeToVfsProject(const char* projectRelativePath,
                                              const NativeFoliageVolume& volume,
                                              const Kite::SDK::AssetIOService* assetIO,
                                              std::uint64_t owner) {
    if (!projectRelativePath || !assetIO || !assetIO->WriteProjectBinary || owner == 0ull) return false;
    std::vector<std::uint8_t> bytes;
    if (!SerializeVolumeToBytes(volume.Cells, volume.CellSizeMeters,
                                volume.SpeciesPalette, volume.Overrides,
                                assetIO, owner, bytes)) {
        return false;
    }
    return assetIO->WriteProjectBinary(assetIO->User, owner, projectRelativePath,
                                       bytes.data(), bytes.size()) == Kite::SDK::AssetIOStatus::Ok;
}

bool FoliageContainer::LoadVolumeFromVfsProject(const char* projectRelativePath,
                                                const Kite::SDK::AssetIOService* assetIO,
                                                std::uint64_t owner,
                                                NativeFoliageVolume& inOutVolume) {
    if (!projectRelativePath || !assetIO || owner == 0ull) return false;
    float cellSize = inOutVolume.CellSizeMeters;
    std::vector<FoliageSpatialCell> loadedCells;
    if (!LoadFromVfsProject(projectRelativePath, assetIO, owner, cellSize, loadedCells)) {
        return false;
    }
    inOutVolume.CellSizeMeters = cellSize;
    inOutVolume.Cells = std::move(loadedCells);

    std::vector<std::uint8_t> hdrBuf;
    if (!ReadVfsExactRange(assetIO, owner, projectRelativePath, 0ull, sizeof(FoliKTDCHeaderV2), hdrBuf)) {
        return true;
    }
    FoliKTDCHeaderV2 hdr{};
    std::memcpy(&hdr, hdrBuf.data(), sizeof(hdr));
    if (std::memcmp(hdr.Magic, "KTDC", 4) != 0 || std::memcmp(hdr.DomainFourCC, "FOLI", 4) != 0 ||
        hdr.SectionCount < 2u || hdr.SectionCount > 64u) {
        return true;
    }
    std::vector<std::uint8_t> secBuf;
    if (!ReadVfsExactRange(assetIO, owner, projectRelativePath, sizeof(FoliKTDCHeaderV2),
                           static_cast<std::uint64_t>(hdr.SectionCount) * sizeof(FoliKTDCSectionEntryV2),
                           secBuf)) {
        return true;
    }
    std::vector<FoliKTDCSectionEntryV2> entries(hdr.SectionCount);
    std::memcpy(entries.data(), secBuf.data(), secBuf.size());
    for (const auto& sec : entries) {
        if (std::memcmp(sec.SectionFourCC, "SPEC", 4) == 0 && sec.Size64 > 0ull && inOutVolume.SpeciesPalette.empty()) {
            std::vector<std::uint8_t> specBuf;
            if (ReadVfsExactRange(assetIO, owner, projectRelativePath, sec.Offset64, sec.Size64, specBuf)) {
                (void)DeserializeSpecSection(specBuf.data(), specBuf.size(), inOutVolume.SpeciesPalette);
            }
        } else if (std::memcmp(sec.SectionFourCC, "OVRD", 4) == 0 && sec.Size64 > 0ull && inOutVolume.Overrides.empty()) {
            std::vector<std::uint8_t> ovrdBuf;
            if (ReadVfsExactRange(assetIO, owner, projectRelativePath, sec.Offset64, sec.Size64, ovrdBuf)) {
                (void)DeserializeOvrdSection(ovrdBuf.data(), ovrdBuf.size(), inOutVolume.Overrides);
            }
        }
    }
    return true;
}

FoliageCellOverride* FoliageContainer::FindOrCreateOverride(std::vector<FoliageCellOverride>& overrides,
                                                            std::int32_t cellX,
                                                            std::int32_t cellZ,
                                                            bool create) {
    for (auto& ov : overrides) {
        if (ov.CellX == cellX && ov.CellZ == cellZ) return &ov;
    }
    if (!create) return nullptr;
    overrides.push_back(FoliageCellOverride{cellX, cellZ, {}, {}, {}});
    return &overrides.back();
}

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
    }
    outSpecies.SpecHash = ComputeSpeciesSpecHash(outSpecies);
    return !outSpecies.SpeciesId.empty();
}

void FoliageContainer::MergeProceduralCellWithOverrides(FoliageSpatialCell& inOutCell,
                                                      const FoliageCellOverride* cellOverride,
                                                      const std::vector<FoliageSpeciesRuntimeDesc>& palette) {
    if (!cellOverride) return;

    for (auto& g : inOutCell.Species) {
        if (!cellOverride->SuppressedKeys.empty() || !cellOverride->EraseZones.empty()) {
            std::erase_if(g.Instances, [&](const Kite::SDK::FoliageInstancePOD& inst) {
                for (const auto& sk : cellOverride->SuppressedKeys) {
                    if (sk.Seed == inst.Seed && (sk.SpeciesId.empty() || sk.SpeciesId == g.SpeciesId)) {
                        return true;
                    }
                }
                for (const auto& ez : cellOverride->EraseZones) {
                    if (!ez.SpeciesFilterId.empty() && ez.SpeciesFilterId != g.SpeciesId) continue;
                    const float dx = inst.TransformRow0[3] - ez.CenterX;
                    const float dz = inst.TransformRow2[3] - ez.CenterZ;
                    if (dx * dx + dz * dz <= ez.Radius * ez.Radius) return true;
                }
                return false;
            });
        }
        const std::size_t n = g.Instances.size();
        g.VisibilityBitmask.assign((n + 63u) / 64u, ~0ull);
        for (std::size_t i = 0u; i < n; ++i) {
            if ((g.Instances[i].DensityAndMaskFlags & kFoliageInstanceFlagActive) == 0u) {
                g.VisibilityBitmask[i / 64u] &= ~(1ull << (i % 64u));
            }
        }
    }

    for (const auto& manual : cellOverride->ManualAdditions) {
        FoliageCellSpeciesGroup* target = nullptr;
        EnsureSpeciesGroupFromDesc(inOutCell, FindSpeciesDesc(palette, manual.SpeciesId), manual.SpeciesId, target);
        auto inst = manual.Instance;
        inst.DensityAndMaskFlags |= kFoliageInstanceFlagManual;
        if (manual.Felled) {
            inst.DensityAndMaskFlags &= ~kFoliageInstanceFlagActive;
            inst.DensityAndMaskFlags |= kFoliageInstanceFlagFelled;
        } else {
            inst.DensityAndMaskFlags |= kFoliageInstanceFlagActive;
        }
        const std::size_t idx = target->Instances.size();
        target->Instances.push_back(inst);
        const std::size_t words = (target->Instances.size() + 63u) / 64u;
        target->VisibilityBitmask.resize(words, ~0ull);
        if (manual.Felled) {
            target->VisibilityBitmask[idx / 64u] &= ~(1ull << (idx % 64u));
        }
        inOutCell.BoundsMin[0] = std::min(inOutCell.BoundsMin[0], inst.TransformRow0[3]);
        inOutCell.BoundsMin[1] = std::min(inOutCell.BoundsMin[1], inst.TransformRow1[3]);
        inOutCell.BoundsMin[2] = std::min(inOutCell.BoundsMin[2], inst.TransformRow2[3]);
        inOutCell.BoundsMax[0] = std::max(inOutCell.BoundsMax[0], inst.TransformRow0[3]);
        inOutCell.BoundsMax[1] = std::max(inOutCell.BoundsMax[1], inst.TransformRow1[3] + 4.0f);
        inOutCell.BoundsMax[2] = std::max(inOutCell.BoundsMax[2], inst.TransformRow2[3]);
    }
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
           << EscapeToken(sp.DynamicFellingPrefabPath) << "|" << sp.SpecHash << "\n";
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
