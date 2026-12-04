#include <KiteTerrain/TerrainContainer.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace KiteTerrain {
namespace {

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

constexpr std::uint32_t kTerrSectionMandatory = 1u << 0;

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

void AppendPod(std::vector<std::uint8_t>& dst, const void* ptr, std::size_t size) {
    const auto* b = static_cast<const std::uint8_t*>(ptr);
    dst.insert(dst.end(), b, b + size);
}

void AppendStr(std::vector<std::uint8_t>& dst, std::string_view s) {
    const std::uint32_t len = static_cast<std::uint32_t>(s.size());
    AppendPod(dst, &len, sizeof(len));
    if (len > 0u) {
        dst.insert(dst.end(), reinterpret_cast<const std::uint8_t*>(s.data()),
                   reinterpret_cast<const std::uint8_t*>(s.data()) + len);
    }
}

bool ReadPod(const std::uint8_t*& cur, const std::uint8_t* end, void* dst, std::size_t size) {
    if (static_cast<std::size_t>(end - cur) < size) return false;
    std::memcpy(dst, cur, size);
    cur += size;
    return true;
}

bool ReadStr(const std::uint8_t*& cur, const std::uint8_t* end, std::string& out) {
    std::uint32_t len = 0u;
    if (!ReadPod(cur, end, &len, sizeof(len)) || len > (16u << 20)) return false;
    if (static_cast<std::size_t>(end - cur) < len) return false;
    out.assign(reinterpret_cast<const char*>(cur), len);
    cur += len;
    return true;
}

bool TryCompressChunk(const Kite::SDK::AssetIOService* assetIO,
                      std::uint64_t owner,
                      const void* src,
                      std::size_t srcBytes,
                      std::vector<std::uint8_t>& outStored,
                      bool& outCompressed) {
    outCompressed = false;
    outStored.clear();
    if (srcBytes == 0u) return true;
    if (assetIO && assetIO->CompressLZ4 && owner != 0u) {
        std::vector<std::uint8_t> comp;
        const auto status = assetIO->CompressLZ4(
            assetIO->User, owner, src, srcBytes,
            [](void* u, const void* bytes, std::uint64_t sz) -> bool {
                auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
                const auto* b = static_cast<const std::uint8_t*>(bytes);
                if (sz > 0ull && b) dst->assign(b, b + sz);
                return true;
            },
            &comp);
        if (status == Kite::SDK::AssetIOStatus::Ok && !comp.empty() && comp.size() < srcBytes) {
            outStored = std::move(comp);
            outCompressed = true;
            return true;
        }
    }
    const auto* raw = static_cast<const std::uint8_t*>(src);
    outStored.assign(raw, raw + srcBytes);
    outCompressed = false;
    return true;
}

bool TryDecompressChunk(const Kite::SDK::AssetIOService* assetIO,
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

struct SectionInput {
    char FourCC[4]{};
    std::vector<std::uint8_t> Data;
};

bool BuildKTDCBytes(const std::vector<SectionInput>& sections, std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    TerrKTDCHeader hdr{};
    hdr.ContainerVersion = 1u;
    std::memcpy(hdr.DomainFourCC, "TERR", 4u);
    hdr.SectionCount = static_cast<std::uint32_t>(sections.size());
    hdr.PayloadOffset64 = sizeof(TerrKTDCHeader) + static_cast<std::uint64_t>(sections.size()) * sizeof(TerrKTDCSectionEntry);

    std::vector<TerrKTDCSectionEntry> entries(sections.size());
    std::uint64_t cursor = Align8(hdr.PayloadOffset64);
    for (std::size_t i = 0u; i < sections.size(); ++i) {
        std::memcpy(entries[i].SectionFourCC, sections[i].FourCC, 4u);
        entries[i].SectionSchemaVersion = 1u;
        entries[i].SectionFlags = kTerrSectionMandatory;
        entries[i].Offset64 = cursor;
        entries[i].Size64 = static_cast<std::uint64_t>(sections[i].Data.size());
        entries[i].SectionCRC32 = sections[i].Data.empty()
            ? 0u
            : ComputeCRC32(sections[i].Data.data(), sections[i].Data.size());
        cursor = Align8(cursor + entries[i].Size64);
    }

    hdr.TotalSize64 = cursor;
    hdr.HeaderCRC32 = 0u;
    hdr.Reserved1 = 0u;
    std::uint32_t crc = ComputeCRC32(&hdr, sizeof(hdr), 0u);
    if (!entries.empty()) {
        crc = ComputeCRC32(entries.data(), entries.size() * sizeof(TerrKTDCSectionEntry), crc);
    }
    hdr.HeaderCRC32 = crc;

    outBytes.resize(static_cast<std::size_t>(hdr.TotalSize64), 0u);
    std::memcpy(outBytes.data(), &hdr, sizeof(hdr));
    if (!entries.empty()) {
        std::memcpy(outBytes.data() + sizeof(hdr), entries.data(), entries.size() * sizeof(TerrKTDCSectionEntry));
    }
    for (std::size_t i = 0u; i < sections.size(); ++i) {
        if (!sections[i].Data.empty()) {
            std::memcpy(outBytes.data() + entries[i].Offset64, sections[i].Data.data(), sections[i].Data.size());
        }
    }
    return true;
}

bool ValidateKTDCSections(const std::uint8_t* bytes,
                          std::size_t size,
                          const TerrKTDCSectionEntry*& outEntries,
                          std::uint32_t& outCount) {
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

const TerrKTDCSectionEntry* FindEntry(const TerrKTDCSectionEntry* entries,
                                      std::uint32_t count,
                                      const char fourCC[4]) {
    for (std::uint32_t i = 0u; i < count; ++i) {
        if (std::memcmp(entries[i].SectionFourCC, fourCC, 4u) == 0) return &entries[i];
    }
    return nullptr;
}

} // namespace

bool TerrainContainer::SerializeToBytes(const NativeTerrain& terrain,
                                        const Kite::SDK::AssetIOService* assetIO,
                                        std::uint64_t owner,
                                        std::vector<std::uint8_t>& outBytes) {
    if (!terrain.Valid()) return false;
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    const std::uint32_t totalChunks = cxCount * czCount;
    if (totalChunks == 0u) return false;

    const float heightSpan = std::max(1e-3f, terrain.MaxHeight - terrain.MinHeight);
    const std::uint32_t step = terrain.ChunkSize - 1u;
    const std::uint32_t splatRes = terrain.SplatResolutionPerChunk;
    const std::size_t splatBytes = static_cast<std::size_t>(splatRes) * splatRes * 4u;

    std::vector<ChunkDirectoryEntryPOD> chunkDir(totalChunks);
    std::vector<std::uint8_t> chkhBytes;
    std::vector<std::uint8_t> holeBytes;
    std::vector<std::uint8_t> splaBytes;

    std::vector<std::uint16_t> chunkU16(static_cast<std::size_t>(terrain.ChunkSize) * terrain.ChunkSize);
    std::vector<std::uint8_t> holeBits;
    std::vector<std::uint8_t> compressedScratch;
    std::vector<std::uint8_t> splatDefault;

    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t chunkIdx = cz * cxCount + cx;
            auto& dir = chunkDir[chunkIdx];

            const std::uint32_t baseX = cx * step;
            const std::uint32_t baseZ = cz * step;
            float cMinY = 1e20f;
            float cMaxY = -1e20f;

            for (std::uint32_t lz = 0u; lz < terrain.ChunkSize; ++lz) {
                const std::uint32_t gz = std::min(baseZ + lz, terrain.Depth - 1u);
                for (std::uint32_t lx = 0u; lx < terrain.ChunkSize; ++lx) {
                    const std::uint32_t gx = std::min(baseX + lx, terrain.Width - 1u);
                    const float h = terrain.Heights.empty()
                        ? 0.0f
                        : terrain.Heights[static_cast<std::size_t>(gz) * terrain.Width + gx];
                    cMinY = std::min(cMinY, h);
                    cMaxY = std::max(cMaxY, h);
                    const double norm = std::clamp(static_cast<double>(h - terrain.MinHeight) / heightSpan, 0.0, 1.0);
                    chunkU16[static_cast<std::size_t>(lz) * terrain.ChunkSize + lx] =
                        static_cast<std::uint16_t>(std::llround(norm * 65535.0));
                }
            }
            dir.ChunkMinY = cMinY;
            dir.ChunkMaxY = cMaxY;

            // Pack height chunk
            bool hComp = false;
            TryCompressChunk(assetIO, owner, chunkU16.data(), chunkU16.size() * sizeof(std::uint16_t),
                             compressedScratch, hComp);
            dir.HeightOffset = static_cast<std::uint32_t>(chkhBytes.size());
            dir.HeightStoredSize = static_cast<std::uint32_t>(compressedScratch.size());
            dir.HeightUncompressedSize = static_cast<std::uint32_t>(chunkU16.size() * sizeof(std::uint16_t));
            dir.HeightCompressed = hComp ? 1u : 0u;
            chkhBytes.insert(chkhBytes.end(), compressedScratch.begin(), compressedScratch.end());

            // Pack hole bitmask (1 bit per chunk quad)
            const std::uint32_t qSide = terrain.ChunkSize - 1u;
            const std::uint32_t chunkQuadCount = qSide * qSide;
            const std::uint32_t bitBytes = (chunkQuadCount + 7u) / 8u;
            holeBits.assign(bitBytes, 0u);
            bool anyHole = false;
            for (std::uint32_t lqz = 0u; lqz < qSide; ++lqz) {
                const std::uint32_t gqz = baseZ + lqz;
                if (gqz + 1u >= terrain.Depth) continue;
                for (std::uint32_t lqx = 0u; lqx < qSide; ++lqx) {
                    const std::uint32_t gqx = baseX + lqx;
                    if (gqx + 1u >= terrain.Width) continue;
                    const std::size_t globalQuad = static_cast<std::size_t>(gqz) * (terrain.Width - 1u) + gqx;
                    if (globalQuad < terrain.HoleQuads.size() && terrain.HoleQuads[globalQuad] != 0u) {
                        const std::uint32_t localBit = lqz * qSide + lqx;
                        holeBits[localBit >> 3u] |= static_cast<std::uint8_t>(1u << (localBit & 7u));
                        anyHole = true;
                    }
                }
            }
            dir.HasHoles = anyHole ? 1u : 0u;
            dir.HoleOffset = static_cast<std::uint32_t>(holeBytes.size());
            dir.HoleByteSize = bitBytes;
            holeBytes.insert(holeBytes.end(), holeBits.begin(), holeBits.end());

            // Pack splat0 & splat1
            const auto* chunkPtr = (chunkIdx < terrain.Chunks.size()) ? &terrain.Chunks[chunkIdx] : nullptr;
            const std::uint8_t* srcSplat0 = (chunkPtr && chunkPtr->Splat0RGBA.size() == splatBytes)
                ? chunkPtr->Splat0RGBA.data()
                : nullptr;
            if (!srcSplat0) {
                splatDefault.assign(splatBytes, 0u);
                for (std::size_t p = 0u; p < splatBytes; p += 4u) splatDefault[p] = 255u;
                srcSplat0 = splatDefault.data();
            }
            bool s0Comp = false;
            TryCompressChunk(assetIO, owner, srcSplat0, splatBytes, compressedScratch, s0Comp);
            dir.Splat0Offset = static_cast<std::uint32_t>(splaBytes.size());
            dir.Splat0StoredSize = static_cast<std::uint32_t>(compressedScratch.size());
            dir.Splat0UncompressedSize = static_cast<std::uint32_t>(splatBytes);
            dir.Splat0Compressed = s0Comp ? 1u : 0u;
            splaBytes.insert(splaBytes.end(), compressedScratch.begin(), compressedScratch.end());

            const std::uint8_t* srcSplat1 = (chunkPtr && chunkPtr->Splat1RGBA.size() == splatBytes)
                ? chunkPtr->Splat1RGBA.data()
                : nullptr;
            if (!srcSplat1) {
                splatDefault.assign(splatBytes, 0u);
                srcSplat1 = splatDefault.data();
            }
            bool s1Comp = false;
            TryCompressChunk(assetIO, owner, srcSplat1, splatBytes, compressedScratch, s1Comp);
            dir.Splat1Offset = static_cast<std::uint32_t>(splaBytes.size());
            dir.Splat1StoredSize = static_cast<std::uint32_t>(compressedScratch.size());
            dir.Splat1UncompressedSize = static_cast<std::uint32_t>(splatBytes);
            dir.Splat1Compressed = s1Comp ? 1u : 0u;
            splaBytes.insert(splaBytes.end(), compressedScratch.begin(), compressedScratch.end());
        }
    }

    // Build META section
    std::vector<std::uint8_t> metaBytes;
    TerrMetaHeaderPOD meta{};
    meta.Width = terrain.Width;
    meta.Depth = terrain.Depth;
    meta.ChunkSize = terrain.ChunkSize;
    meta.ChunksX = cxCount;
    meta.ChunksZ = czCount;
    meta.LayerCount = static_cast<std::uint32_t>(terrain.Layers.size());
    meta.SplatResolutionPerChunk = terrain.SplatResolutionPerChunk;
    meta.Spacing = terrain.Spacing;
    meta.Elevation = terrain.Elevation;
    meta.MinHeight = terrain.MinHeight;
    meta.MaxHeight = terrain.MaxHeight;
    meta.Friction = terrain.Friction;
    meta.Restitution = terrain.Restitution;
    AppendPod(metaBytes, &meta, sizeof(meta));
    AppendStr(metaBytes, terrain.SurfaceTag);
    AppendStr(metaBytes, terrain.MaterialPath);
    AppendPod(metaBytes, chunkDir.data(), chunkDir.size() * sizeof(ChunkDirectoryEntryPOD));
    for (const auto& l : terrain.Layers) {
        AppendStr(metaBytes, l.Name);
        AppendStr(metaBytes, l.AlbedoPath);
        AppendStr(metaBytes, l.NormalPath);
        AppendStr(metaBytes, l.ORMPath);
        AppendStr(metaBytes, l.SurfaceTag);
        AppendPod(metaBytes, &l.TilingScale, sizeof(l.TilingScale));
        AppendPod(metaBytes, &l.RoughnessScale, sizeof(l.RoughnessScale));
        AppendPod(metaBytes, &l.MetallicScale, sizeof(l.MetallicScale));
        AppendPod(metaBytes, l.GroundAlbedoRGB.data(), sizeof(float) * 3u);
        AppendPod(metaBytes, &l.SlopeMinDeg, sizeof(l.SlopeMinDeg));
        AppendPod(metaBytes, &l.SlopeMaxDeg, sizeof(l.SlopeMaxDeg));
        AppendPod(metaBytes, &l.HeightMin, sizeof(l.HeightMin));
        AppendPod(metaBytes, &l.HeightMax, sizeof(l.HeightMax));
    }

    std::vector<SectionInput> sections(4u);
    std::memcpy(sections[0].FourCC, "META", 4u);
    sections[0].Data = std::move(metaBytes);
    std::memcpy(sections[1].FourCC, "CHKH", 4u);
    sections[1].Data = std::move(chkhBytes);
    std::memcpy(sections[2].FourCC, "HOLE", 4u);
    sections[2].Data = std::move(holeBytes);
    std::memcpy(sections[3].FourCC, "SPLA", 4u);
    sections[3].Data = std::move(splaBytes);

    return BuildKTDCBytes(sections, outBytes);
}

bool TerrainContainer::DeserializeFromBytes(const std::uint8_t* bytes,
                                            std::size_t byteCount,
                                            const Kite::SDK::AssetIOService* assetIO,
                                            std::uint64_t owner,
                                            NativeTerrain& outTerrain) {
    const TerrKTDCSectionEntry* entries = nullptr;
    std::uint32_t count = 0u;
    if (!ValidateKTDCSections(bytes, byteCount, entries, count)) return false;

    const auto* secMeta = FindEntry(entries, count, "META");
    const auto* secChkh = FindEntry(entries, count, "CHKH");
    const auto* secHole = FindEntry(entries, count, "HOLE");
    const auto* secSpla = FindEntry(entries, count, "SPLA");
    if (!secMeta || !secChkh || !secHole || !secSpla) return false;

    const std::uint8_t* cur = bytes + secMeta->Offset64;
    const std::uint8_t* end = cur + secMeta->Size64;
    TerrMetaHeaderPOD meta{};
    if (!ReadPod(cur, end, &meta, sizeof(meta)) || meta.Magic != 0x54455231u) return false;

    NativeTerrain parsed;
    parsed.Width = meta.Width;
    parsed.Depth = meta.Depth;
    parsed.ChunkSize = meta.ChunkSize;
    parsed.SplatResolutionPerChunk = meta.SplatResolutionPerChunk;
    parsed.Spacing = meta.Spacing;
    parsed.Elevation = meta.Elevation;
    parsed.MinHeight = meta.MinHeight;
    parsed.MaxHeight = meta.MaxHeight;
    parsed.Friction = meta.Friction;
    parsed.Restitution = meta.Restitution;

    if (!ReadStr(cur, end, parsed.SurfaceTag) || !ReadStr(cur, end, parsed.MaterialPath)) return false;
    if (meta.ChunksX != parsed.ChunksX() || meta.ChunksZ != parsed.ChunksZ() ||
        meta.LayerCount == 0u || meta.LayerCount > 8u) {
        return false;
    }

    const std::uint32_t totalChunks = meta.ChunksX * meta.ChunksZ;
    std::vector<ChunkDirectoryEntryPOD> chunkDir(totalChunks);
    if (!ReadPod(cur, end, chunkDir.data(), chunkDir.size() * sizeof(ChunkDirectoryEntryPOD))) return false;

    parsed.Layers.resize(meta.LayerCount);
    for (std::uint32_t i = 0u; i < meta.LayerCount; ++i) {
        auto& l = parsed.Layers[i];
        if (!ReadStr(cur, end, l.Name) ||
            !ReadStr(cur, end, l.AlbedoPath) ||
            !ReadStr(cur, end, l.NormalPath) ||
            !ReadStr(cur, end, l.ORMPath) ||
            !ReadStr(cur, end, l.SurfaceTag) ||
            !ReadPod(cur, end, &l.TilingScale, sizeof(l.TilingScale)) ||
            !ReadPod(cur, end, &l.RoughnessScale, sizeof(l.RoughnessScale)) ||
            !ReadPod(cur, end, &l.MetallicScale, sizeof(l.MetallicScale)) ||
            !ReadPod(cur, end, l.GroundAlbedoRGB.data(), sizeof(float) * 3u) ||
            !ReadPod(cur, end, &l.SlopeMinDeg, sizeof(l.SlopeMinDeg)) ||
            !ReadPod(cur, end, &l.SlopeMaxDeg, sizeof(l.SlopeMaxDeg)) ||
            !ReadPod(cur, end, &l.HeightMin, sizeof(l.HeightMin)) ||
            !ReadPod(cur, end, &l.HeightMax, sizeof(l.HeightMax))) {
            return false;
        }
    }

    parsed.EnsureRuntimeStorage(true);
    const std::uint32_t step = parsed.ChunkSize - 1u;
    const float heightSpan = parsed.MaxHeight - parsed.MinHeight;
    const std::uint8_t* chkhBase = bytes + secChkh->Offset64;
    const std::uint8_t* holeBase = bytes + secHole->Offset64;
    const std::uint8_t* splaBase = bytes + secSpla->Offset64;

    std::vector<std::uint8_t> rawBuf;
    const std::size_t splatBytes = static_cast<std::size_t>(parsed.SplatResolutionPerChunk) * parsed.SplatResolutionPerChunk * 4u;

    for (std::uint32_t cz = 0u; cz < meta.ChunksZ; ++cz) {
        for (std::uint32_t cx = 0u; cx < meta.ChunksX; ++cx) {
            const std::uint32_t chunkIdx = cz * meta.ChunksX + cx;
            const auto& dir = chunkDir[chunkIdx];
            if (static_cast<std::uint64_t>(dir.HeightOffset) + dir.HeightStoredSize > secChkh->Size64 ||
                static_cast<std::uint64_t>(dir.HoleOffset) + dir.HoleByteSize > secHole->Size64 ||
                static_cast<std::uint64_t>(dir.Splat0Offset) + dir.Splat0StoredSize > secSpla->Size64 ||
                static_cast<std::uint64_t>(dir.Splat1Offset) + dir.Splat1StoredSize > secSpla->Size64) {
                return false;
            }

            if (!TryDecompressChunk(assetIO, owner, chkhBase + dir.HeightOffset, dir.HeightStoredSize,
                                    dir.HeightUncompressedSize, dir.HeightCompressed != 0u, rawBuf)) {
                return false;
            }
            if (rawBuf.size() != static_cast<std::size_t>(parsed.ChunkSize) * parsed.ChunkSize * sizeof(std::uint16_t)) {
                return false;
            }

            const auto* u16 = reinterpret_cast<const std::uint16_t*>(rawBuf.data());
            const std::uint32_t baseX = cx * step;
            const std::uint32_t baseZ = cz * step;
            for (std::uint32_t lz = 0u; lz < parsed.ChunkSize; ++lz) {
                const std::uint32_t gz = baseZ + lz;
                if (gz >= parsed.Depth) continue;
                for (std::uint32_t lx = 0u; lx < parsed.ChunkSize; ++lx) {
                    const std::uint32_t gx = baseX + lx;
                    if (gx >= parsed.Width) continue;
                    const float norm = static_cast<float>(u16[static_cast<std::size_t>(lz) * parsed.ChunkSize + lx]) / 65535.0f;
                    parsed.Heights[static_cast<std::size_t>(gz) * parsed.Width + gx] =
                        parsed.MinHeight + norm * heightSpan;
                }
            }

            // Decode holes
            if (dir.HasHoles != 0u && dir.HoleByteSize > 0u) {
                const std::uint32_t qSide = parsed.ChunkSize - 1u;
                const std::uint8_t* hPtr = holeBase + dir.HoleOffset;
                for (std::uint32_t lqz = 0u; lqz < qSide; ++lqz) {
                    const std::uint32_t gqz = baseZ + lqz;
                    if (gqz + 1u >= parsed.Depth) continue;
                    for (std::uint32_t lqx = 0u; lqx < qSide; ++lqx) {
                        const std::uint32_t gqx = baseX + lqx;
                        if (gqx + 1u >= parsed.Width) continue;
                        const std::uint32_t localBit = lqz * qSide + lqx;
                        const std::uint8_t bitVal = (hPtr[localBit >> 3u] >> (localBit & 7u)) & 1u;
                        parsed.HoleQuads[static_cast<std::size_t>(gqz) * (parsed.Width - 1u) + gqx] = bitVal;
                    }
                }
            }

            // Decode splats
            if (!TryDecompressChunk(assetIO, owner, splaBase + dir.Splat0Offset, dir.Splat0StoredSize,
                                    splatBytes, dir.Splat0Compressed != 0u, parsed.Chunks[chunkIdx].Splat0RGBA) ||
                !TryDecompressChunk(assetIO, owner, splaBase + dir.Splat1Offset, dir.Splat1StoredSize,
                                    splatBytes, dir.Splat1Compressed != 0u, parsed.Chunks[chunkIdx].Splat1RGBA)) {
                return false;
            }
        }
    }

    // Preserve transient runtime metadata on target container caller
    parsed.DataPath = outTerrain.DataPath;
    parsed.AssetPath = outTerrain.AssetPath;
    if (parsed.MaterialPath.empty() && !outTerrain.MaterialPath.empty()) {
        parsed.MaterialPath = outTerrain.MaterialPath;
    }
    parsed.Running = outTerrain.Running;
    parsed.SceneId = outTerrain.SceneId;
    parsed.EntityId = outTerrain.EntityId;
    if (!parsed.Valid()) return false;
    outTerrain = std::move(parsed);
    outTerrain.MarkAllChunksDirty(0x7u);
    outTerrain.MaterialArraysDirty = true;
    return true;
}

bool TerrainContainer::SaveToVfsProject(const char* projectRelativePath,
                                        const NativeTerrain& terrain,
                                        const Kite::SDK::AssetIOService* assetIO,
                                        std::uint64_t owner) {
    if (!projectRelativePath || projectRelativePath[0] == '\0' || !assetIO || !assetIO->WriteProjectBinary || owner == 0u) {
        return false;
    }
    std::vector<std::uint8_t> bytes;
    if (!SerializeToBytes(terrain, assetIO, owner, bytes) || bytes.empty()) return false;
    return assetIO->WriteProjectBinary(assetIO->User, owner, projectRelativePath, bytes.data(), bytes.size()) ==
           Kite::SDK::AssetIOStatus::Ok;
}

bool TerrainContainer::LoadFromVfs(const char* virtualPath,
                                   const Kite::SDK::AssetIOService* assetIO,
                                   std::uint64_t owner,
                                   NativeTerrain& outTerrain) {
    if (!virtualPath || virtualPath[0] == '\0' || !assetIO || !assetIO->ReadVfsBinary || owner == 0u) {
        return false;
    }
    std::vector<std::uint8_t> bytes;
    const auto status = assetIO->ReadVfsBinary(
        assetIO->User, owner, virtualPath,
        [](void* u, const void* ptr, std::uint64_t sz) -> bool {
            auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
            if (sz > 0ull && ptr) {
                const auto* b = static_cast<const std::uint8_t*>(ptr);
                dst->assign(b, b + sz);
            }
            return true;
        },
        &bytes);
    if (status != Kite::SDK::AssetIOStatus::Ok || bytes.empty()) return false;
    return DeserializeFromBytes(bytes.data(), bytes.size(), assetIO, owner, outTerrain);
}

bool TerrainContainer::LoadChunkHeightsRangeFromVfs(const char* virtualPath,
                                                    std::uint32_t chunkIndex,
                                                    const Kite::SDK::AssetIOService* assetIO,
                                                    std::uint64_t owner,
                                                    std::vector<float>& outChunkHeights,
                                                    std::uint32_t& outChunkSide) {
    if (!virtualPath || !assetIO || !assetIO->ReadVfsBinaryRange || owner == 0u) return false;

    auto readRange = [&](std::uint64_t offset, std::uint64_t count, std::vector<std::uint8_t>& dst) -> bool {
        dst.clear();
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
                   &dst) == Kite::SDK::AssetIOStatus::Ok &&
               dst.size() == count;
    };

    std::vector<std::uint8_t> hdrBytes;
    if (!readRange(0ull, sizeof(TerrKTDCHeader), hdrBytes)) return false;
    TerrKTDCHeader hdr{};
    std::memcpy(&hdr, hdrBytes.data(), sizeof(hdr));
    if (std::memcmp(hdr.Magic, "KTDC", 4u) != 0 || std::memcmp(hdr.DomainFourCC, "TERR", 4u) != 0 ||
        hdr.SectionCount == 0u || hdr.SectionCount > 32u) {
        return false;
    }

    std::vector<std::uint8_t> tableBytes;
    if (!readRange(sizeof(TerrKTDCHeader), static_cast<std::uint64_t>(hdr.SectionCount) * sizeof(TerrKTDCSectionEntry), tableBytes)) {
        return false;
    }
    const auto* entries = reinterpret_cast<const TerrKTDCSectionEntry*>(tableBytes.data());
    const auto* secMeta = FindEntry(entries, hdr.SectionCount, "META");
    const auto* secChkh = FindEntry(entries, hdr.SectionCount, "CHKH");
    if (!secMeta || !secChkh || secMeta->Size64 < sizeof(TerrMetaHeaderPOD)) return false;

    std::vector<std::uint8_t> metaBytes;
    if (!readRange(secMeta->Offset64, secMeta->Size64, metaBytes)) return false;

    const std::uint8_t* cur = metaBytes.data();
    const std::uint8_t* end = cur + metaBytes.size();
    TerrMetaHeaderPOD meta{};
    std::string skipTag, skipMat;
    if (!ReadPod(cur, end, &meta, sizeof(meta)) || meta.Magic != 0x54455231u) return false;
    if (!ReadStr(cur, end, skipTag) || !ReadStr(cur, end, skipMat)) return false;

    const std::uint32_t totalChunks = meta.ChunksX * meta.ChunksZ;
    if (chunkIndex >= totalChunks) return false;
    std::vector<ChunkDirectoryEntryPOD> chunkDir(totalChunks);
    if (!ReadPod(cur, end, chunkDir.data(), chunkDir.size() * sizeof(ChunkDirectoryEntryPOD))) return false;

    const auto& dir = chunkDir[chunkIndex];
    std::vector<std::uint8_t> stored;
    if (!readRange(secChkh->Offset64 + dir.HeightOffset, dir.HeightStoredSize, stored)) return false;

    std::vector<std::uint8_t> raw;
    if (!TryDecompressChunk(assetIO, owner, stored.data(), stored.size(),
                            dir.HeightUncompressedSize, dir.HeightCompressed != 0u, raw)) {
        return false;
    }
    const std::size_t expectedVerts = static_cast<std::size_t>(meta.ChunkSize) * meta.ChunkSize;
    if (raw.size() != expectedVerts * sizeof(std::uint16_t)) return false;

    outChunkSide = meta.ChunkSize;
    outChunkHeights.resize(expectedVerts);
    const auto* u16 = reinterpret_cast<const std::uint16_t*>(raw.data());
    const float span = meta.MaxHeight - meta.MinHeight;
    for (std::size_t i = 0u; i < expectedVerts; ++i) {
        outChunkHeights[i] = meta.MinHeight + (static_cast<float>(u16[i]) / 65535.0f) * span;
    }
    return true;
}

} // namespace KiteTerrain
