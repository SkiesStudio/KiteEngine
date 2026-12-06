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
    const std::uint32_t magic = 0x53504533u; // '3EPS' (M45-E1.1 Nanite controls)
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
        const std::uint8_t naniteFlag = sp.EnableNanite ? 1u : 0u;
        const std::uint8_t preserveAreaFlag = sp.NanitePreserveArea ? 1u : 0u;
        AppendPOD(outSec, naniteFlag);
        AppendPOD(outSec, preserveAreaFlag);
        AppendPOD(outSec, std::clamp(sp.NanitePreserveAreaScale, 0.5f, 2.0f));
    }
}

bool DeserializeSpecSection(const std::uint8_t* data,
                            std::size_t size,
                            std::vector<FoliageSpeciesRuntimeDesc>& outPalette) {
    outPalette.clear();
    std::size_t cursor = 0u;
    std::uint32_t magic = 0u;
    std::uint32_t count = 0u;
    if (!ReadPOD(data, size, cursor, magic) ||
        (magic != 0x53504532u && magic != 0x53504533u) ||
        !ReadPOD(data, size, cursor, count) || count > 4096u) {
        return false;
    }
    const bool hasNaniteFields = (magic == 0x53504533u);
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
        if (hasNaniteFields) {
            std::uint8_t naniteFlag = 1u;
            std::uint8_t preserveAreaFlag = 1u;
            float areaScale = 1.0f;
            if (!ReadPOD(data, size, cursor, naniteFlag) ||
                !ReadPOD(data, size, cursor, preserveAreaFlag) ||
                !ReadPOD(data, size, cursor, areaScale)) {
                return false;
            }
            sp.EnableNanite = (naniteFlag != 0u);
            sp.NanitePreserveArea = (preserveAreaFlag != 0u);
            sp.NanitePreserveAreaScale = std::clamp(areaScale, 0.5f, 2.0f);
        }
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
        g.ImpostorAlbedoPath = tmpl->ImpostorAlbedoPath;
        g.ImpostorNormalPath = tmpl->ImpostorNormalPath;
        g.ImpostorDepthPath = tmpl->ImpostorDepthPath;
        g.ShadowPolicy = tmpl->ShadowPolicy;
        g.CullDistance = tmpl->CullDistance;
        g.ScaleToZeroStart = tmpl->ScaleToZeroStart;
        g.DitherTransitionWidth = tmpl->DitherTransitionWidth;
        g.EnableNanite = tmpl->EnableNanite;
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

} // namespace KiteFoliage
