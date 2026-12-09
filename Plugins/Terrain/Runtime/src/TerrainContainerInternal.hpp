#pragma once
#include <KiteTerrain/TerrainContainer.hpp>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace KiteTerrain::detail {

// Exact byte-locked mirrors of Kite::KTDCHeader (80 bytes) & Kite::KTDCSectionEntry (40 bytes).
struct TerrKTDCHeader {
    char Magic[4] = {'K', 'T', 'D', 'C'};
    std::uint32_t ContainerVersion = 1u;
    char DomainFourCC[4] = {'T', 'E', 'R', 'R'};
    std::uint32_t Flags = 0u;
    std::uint32_t SectionCount = 0u;
    std::uint32_t Reserved0 = 0u;
    std::uint64_t PayloadOffset64 = 0ull;
    std::uint64_t TotalSize64 = 0ull;
    std::uint8_t ProductKey[32]{};
    std::uint32_t HeaderCRC32 = 0u;
    std::uint32_t Reserved1 = 0u;
};
static_assert(sizeof(TerrKTDCHeader) == 80u);

inline constexpr std::uint32_t kTerrSectionMandatory = 1u << 0;
inline constexpr std::uint32_t kTerrSectionOptionalFallback = 1u << 1;

struct TerrKTDCSectionEntry {
    char SectionFourCC[4] = {0, 0, 0, 0};
    std::uint32_t SectionSchemaVersion = 1u;
    std::uint32_t SectionFlags = kTerrSectionMandatory;
    std::uint32_t Reserved = 0u;
    std::uint64_t Offset64 = 0ull;
    std::uint64_t Size64 = 0ull;
    std::uint32_t SectionCRC32 = 0u;
    std::uint32_t UncompressedSizeOrFlags = 0u;
};
static_assert(sizeof(TerrKTDCSectionEntry) == 40u);

struct ChunkDirectoryEntryPOD {
    std::uint32_t HeightOffset = 0u;
    std::uint32_t HeightStoredSize = 0u;
    std::uint32_t HeightUncompressedSize = 0u;
    std::uint8_t HeightCompressed = 0u;
    std::uint8_t HasHoles = 0u;
    std::uint8_t Reserved[2]{};
    std::uint32_t HoleOffset = 0u;
    std::uint32_t HoleByteSize = 0u;
    std::uint32_t Splat0Offset = 0u;
    std::uint32_t Splat0StoredSize = 0u;
    std::uint32_t Splat0UncompressedSize = 0u;
    std::uint32_t Splat1Offset = 0u;
    std::uint32_t Splat1StoredSize = 0u;
    std::uint32_t Splat1UncompressedSize = 0u;
    std::uint8_t Splat0Compressed = 0u;
    std::uint8_t Splat1Compressed = 0u;
    std::uint8_t Pad2[2]{};
    float ChunkMinY = 0.0f;
    float ChunkMaxY = 0.0f;
};
static_assert(std::is_trivially_copyable_v<ChunkDirectoryEntryPOD>);

struct TerrMetaHeaderPOD {
    std::uint32_t Magic = 0x54455231u; // '1RET'
    std::uint32_t Width = 0u;
    std::uint32_t Depth = 0u;
    std::uint32_t ChunkSize = 33u;
    std::uint32_t ChunksX = 0u;
    std::uint32_t ChunksZ = 0u;
    std::uint32_t LayerCount = 1u;
    std::uint32_t SplatResolutionPerChunk = 32u;
    float Spacing = 1.0f;
    float Elevation = 0.0f;
    float MinHeight = 0.0f;
    float MaxHeight = 60.0f;
    float Friction = 0.85f;
    float Restitution = 0.05f;
    std::uint32_t SurfaceTagLen = 0u;
    std::uint32_t MaterialPathLen = 0u;
};
static_assert(std::is_trivially_copyable_v<TerrMetaHeaderPOD>);

struct TerrLayrHeaderPOD {
    std::uint32_t Magic = 0x4C415952u; // 'RYAL'
    std::uint32_t FormatVersion = 2u;
    std::uint32_t ActiveLayerId = 0u;
    std::uint32_t NextLayerId = 1u;
    std::uint32_t EditLayerCount = 0u;
    std::uint32_t BaseHeightStoredSize = 0u;
    std::uint32_t BaseHeightUncompressedSize = 0u;
    std::uint8_t BaseHeightCompressed = 0u;
    std::uint8_t HasBaseSplats = 0u;
    std::uint8_t Reserved[2]{};
};
static_assert(std::is_trivially_copyable_v<TerrLayrHeaderPOD>);

struct TerrLayrEntryHeaderPOD {
    std::uint32_t LayerId = 0u;
    std::uint8_t Kind = 0u;
    std::uint8_t BlendMode = 0u;
    std::uint8_t Reserved[2]{};
    float Opacity = 1.0f;
    std::uint32_t Flags = 0u;
    std::uint64_t LinkedSplineUUID = 0u;
    float CarveEmbankmentWidth = 4.0f;
    std::int32_t CarveRoadLayerIndex = -1;
    float CarveHeightOffset = 0.0f;
    std::uint32_t HeightTileCount = 0u;
    std::uint32_t SplatTileCount = 0u;
};
static_assert(std::is_trivially_copyable_v<TerrLayrEntryHeaderPOD>);

// TERR v3 Compact R16_UNORM Height-Page Atlas Directory ('HPGS') & Clipmap Config ('CLIP')
struct TerrHpgsHeaderPOD {
    std::uint32_t Magic = 0x53475048u; // 'HPGS'
    std::uint32_t FormatVersion = 3u;
    std::uint32_t PixelFormat = 1u;    // 1 = R16_UNORM
    std::uint32_t TileSize = 128u;
    std::uint32_t TilesX = 0u;
    std::uint32_t TilesZ = 0u;
    std::uint32_t PageCount = 0u;
    std::uint32_t Width = 0u;
    std::uint32_t Depth = 0u;
    float MinHeight = 0.0f;
    float MaxHeight = 60.0f;
};
static_assert(std::is_trivially_copyable_v<TerrHpgsHeaderPOD>);

struct TerrHpgsPageEntryPOD {
    std::uint32_t DataOffset = 0u;
    std::uint32_t StoredSize = 0u;
    std::uint32_t UncompressedSize = 0u;
    std::uint16_t PixelWidth = 0u;
    std::uint16_t PixelHeight = 0u;
    std::uint8_t Compressed = 0u;
    std::uint8_t Pad[3]{};
    float MinY = 0.0f;
    float MaxY = 0.0f;
};
static_assert(std::is_trivially_copyable_v<TerrHpgsPageEntryPOD>);

struct TerrClipHeaderPOD {
    std::uint32_t Magic = 0x50494C43u; // 'CLIP'
    std::uint32_t FormatVersion = 3u;
    std::uint8_t RenderMode = 0u;
    std::uint8_t ClipmapEnabled = 0u;
    std::uint8_t HeightFormat = 0u;
    std::uint8_t Reserved = 0u;
    std::uint32_t AtlasTileSize = 256u;
    std::uint32_t AtlasTilesPerSide = 8u;
    std::uint32_t ClipmapRings = 8u;
    std::uint32_t DeformResolution = 1024u;
    std::uint32_t MaxPhysicsPatchesPerStep = 4u;
    float BaseCellMeters = 1.0f;
    float ClipmapRadiusMeters = 16384.0f;
    float DeformGridMeters = 256.0f;
    float CollisionDeformThreshold = 0.15f;
    float RTProxyRadiusMeters = 128.0f;
};
static_assert(std::is_trivially_copyable_v<TerrClipHeaderPOD>);

struct SectionInput {
    char FourCC[4]{};
    std::uint32_t SchemaVersion = 1u;
    std::uint32_t Flags = kTerrSectionMandatory;
    std::vector<std::uint8_t> Data;
};

inline std::uint64_t Align8(std::uint64_t v) noexcept {
    return (v + 7ull) & ~7ull;
}

inline std::uint32_t ComputeCRC32(const void* data, std::size_t size, std::uint32_t seed = 0u) noexcept {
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

inline void AppendPod(std::vector<std::uint8_t>& dst, const void* ptr, std::size_t size) {
    const auto* b = static_cast<const std::uint8_t*>(ptr);
    dst.insert(dst.end(), b, b + size);
}

inline void AppendStr(std::vector<std::uint8_t>& dst, std::string_view s) {
    const std::uint32_t len = static_cast<std::uint32_t>(s.size());
    AppendPod(dst, &len, sizeof(len));
    if (len > 0u) {
        dst.insert(dst.end(), reinterpret_cast<const std::uint8_t*>(s.data()),
                   reinterpret_cast<const std::uint8_t*>(s.data()) + len);
    }
}

inline bool ReadPod(const std::uint8_t*& cur, const std::uint8_t* end, void* dst, std::size_t size) noexcept {
    if (static_cast<std::size_t>(end - cur) < size) return false;
    std::memcpy(dst, cur, size);
    cur += size;
    return true;
}

inline bool ReadStr(const std::uint8_t*& cur, const std::uint8_t* end, std::string& out) {
    std::uint32_t len = 0u;
    if (!ReadPod(cur, end, &len, sizeof(len)) || len > static_cast<std::size_t>(end - cur) || len > 16384u) {
        return false;
    }
    out.assign(reinterpret_cast<const char*>(cur), len);
    cur += len;
    return true;
}

inline bool TryCompressChunk(const Kite::SDK::AssetIOService* assetIO,
                             std::uint64_t owner,
                             const void* src,
                             std::size_t srcBytes,
                             std::vector<std::uint8_t>& outStored,
                             bool& outCompressed) {
    outStored.clear();
    outCompressed = false;
    if (srcBytes == 0u) return true;
    if (assetIO && assetIO->CompressLZ4 && owner != 0u) {
        const auto status = assetIO->CompressLZ4(
            assetIO->User, owner, src, srcBytes,
            [](void* u, const void* bytes, std::uint64_t sz) -> bool {
                auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
                const auto* b = static_cast<const std::uint8_t*>(bytes);
                if (sz > 0ull && b) dst->assign(b, b + sz);
                return true;
            },
            &outStored);
        if (status == Kite::SDK::AssetIOStatus::Ok && !outStored.empty() && outStored.size() < srcBytes) {
            outCompressed = true;
            return true;
        }
    }
    const auto* raw = static_cast<const std::uint8_t*>(src);
    outStored.assign(raw, raw + srcBytes);
    outCompressed = false;
    return true;
}

inline bool TryDecompressChunk(const Kite::SDK::AssetIOService* assetIO,
                               std::uint64_t owner,
                               const std::uint8_t* src,
                               std::size_t srcBytes,
                               std::size_t expectedUncompressedBytes,
                               bool compressed,
                               std::vector<std::uint8_t>& outUncompressed) {
    if (!compressed) {
        if (srcBytes != expectedUncompressedBytes) return false;
        outUncompressed.assign(src, src + srcBytes);
        return true;
    }
    if (!assetIO || !assetIO->DecompressLZ4 || owner == 0u) return false;
    outUncompressed.clear();
    const auto status = assetIO->DecompressLZ4(
        assetIO->User, owner, src, srcBytes, expectedUncompressedBytes,
        [](void* u, const void* bytes, std::uint64_t sz) -> bool {
            auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
            const auto* b = static_cast<const std::uint8_t*>(bytes);
            if (sz > 0ull && b) dst->assign(b, b + sz);
            return true;
        },
        &outUncompressed);
    return status == Kite::SDK::AssetIOStatus::Ok && outUncompressed.size() == expectedUncompressedBytes;
}

inline const TerrKTDCSectionEntry* FindEntry(const TerrKTDCSectionEntry* entries,
                                             std::uint32_t count,
                                             const char fourCC[4]) noexcept {
    for (std::uint32_t i = 0u; i < count; ++i) {
        if (std::memcmp(entries[i].SectionFourCC, fourCC, 4u) == 0) return &entries[i];
    }
    return nullptr;
}

inline bool ValidateKTDCSections(const std::uint8_t* bytes,
                                 std::size_t size,
                                 const TerrKTDCSectionEntry*& outEntries,
                                 std::uint32_t& outCount) noexcept {
    if (!bytes || size < sizeof(TerrKTDCHeader)) return false;
    TerrKTDCHeader hdr{};
    std::memcpy(&hdr, bytes, sizeof(hdr));
    if (std::memcmp(hdr.Magic, "KTDC", 4u) != 0 || hdr.ContainerVersion != 1u ||
        std::memcmp(hdr.DomainFourCC, "TERR", 4u) != 0) {
        return false;
    }
    const std::uint64_t tableBytes = static_cast<std::uint64_t>(hdr.SectionCount) * sizeof(TerrKTDCSectionEntry);
    if (sizeof(TerrKTDCHeader) + tableBytes > size || hdr.TotalSize64 > size) return false;

    TerrKTDCHeader zeroed = hdr;
    zeroed.HeaderCRC32 = 0u;
    zeroed.Reserved1 = 0u;
    std::uint32_t crc = ComputeCRC32(&zeroed, sizeof(zeroed), 0u);
    const auto* entries = reinterpret_cast<const TerrKTDCSectionEntry*>(bytes + sizeof(TerrKTDCHeader));
    if (hdr.SectionCount > 0u) {
        crc = ComputeCRC32(entries, static_cast<std::size_t>(tableBytes), crc);
    }
    if (crc != hdr.HeaderCRC32) return false;

    for (std::uint32_t i = 0u; i < hdr.SectionCount; ++i) {
        if (entries[i].Offset64 + entries[i].Size64 > size) return false;
        const std::uint32_t secCrc = entries[i].Size64 == 0u
            ? 0u
            : ComputeCRC32(bytes + entries[i].Offset64, static_cast<std::size_t>(entries[i].Size64));
        if (secCrc != entries[i].SectionCRC32) return false;
    }

    outEntries = entries;
    outCount = hdr.SectionCount;
    return true;
}

inline bool ReadVfsRangeHelper(const Kite::SDK::AssetIOService* assetIO,
                               std::uint64_t owner,
                               const char* virtualPath,
                               std::uint64_t offset,
                               std::uint64_t count,
                               std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    if (count == 0ull) return true;
    if (!virtualPath || !assetIO || !assetIO->ReadVfsBinaryRange || owner == 0u) return false;
    return assetIO->ReadVfsBinaryRange(
               assetIO->User, owner, virtualPath, offset, count,
               [](void* u, const void* ptr, std::uint64_t sz) -> bool {
                   auto* v = static_cast<std::vector<std::uint8_t>*>(u);
                   if (sz > 0ull && ptr) {
                       const auto* b = static_cast<const std::uint8_t*>(ptr);
                       v->assign(b, b + sz);
                   }
                   return true;
               },
               &outBytes) == Kite::SDK::AssetIOStatus::Ok &&
           outBytes.size() == count;
}

} // namespace KiteTerrain::detail
