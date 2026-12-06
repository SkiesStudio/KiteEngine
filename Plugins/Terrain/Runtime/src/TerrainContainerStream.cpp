#include "TerrainContainerInternal.hpp"
#include <algorithm>
#include <cstring>

namespace KiteTerrain {

using namespace detail;

bool TerrainContainer::LoadChunkHeightsRangeFromVfs(const char* virtualPath,
                                                    std::uint32_t chunkIndex,
                                                    const Kite::SDK::AssetIOService* assetIO,
                                                    std::uint64_t owner,
                                                    std::vector<float>& outChunkHeights,
                                                    std::uint32_t& outChunkSide) {
    if (!virtualPath || !assetIO || !assetIO->ReadVfsBinaryRange || owner == 0u) return false;

    std::vector<std::uint8_t> hdrBytes;
    if (!ReadVfsRangeHelper(assetIO, owner, virtualPath, 0ull, sizeof(TerrKTDCHeader), hdrBytes)) return false;
    TerrKTDCHeader hdr{};
    std::memcpy(&hdr, hdrBytes.data(), sizeof(hdr));
    if (std::memcmp(hdr.Magic, "KTDC", 4u) != 0 || std::memcmp(hdr.DomainFourCC, "TERR", 4u) != 0 ||
        hdr.SectionCount == 0u || hdr.SectionCount > 32u) {
        return false;
    }

    std::vector<std::uint8_t> tableBytes;
    if (!ReadVfsRangeHelper(assetIO, owner, virtualPath, sizeof(TerrKTDCHeader),
                            static_cast<std::uint64_t>(hdr.SectionCount) * sizeof(TerrKTDCSectionEntry), tableBytes)) {
        return false;
    }
    const auto* entries = reinterpret_cast<const TerrKTDCSectionEntry*>(tableBytes.data());
    const auto* secMeta = FindEntry(entries, hdr.SectionCount, "META");
    const auto* secChkh = FindEntry(entries, hdr.SectionCount, "CHKH");
    if (!secMeta || !secChkh || secMeta->Size64 < sizeof(TerrMetaHeaderPOD)) return false;

    std::vector<std::uint8_t> metaBytes;
    if (!ReadVfsRangeHelper(assetIO, owner, virtualPath, secMeta->Offset64, secMeta->Size64, metaBytes)) return false;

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
    if (!ReadVfsRangeHelper(assetIO, owner, virtualPath, secChkh->Offset64 + dir.HeightOffset, dir.HeightStoredSize, stored)) return false;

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

bool TerrainContainer::LoadStreamingIndexFromVfs(const char* virtualPath,
                                                 const Kite::SDK::AssetIOService* assetIO,
                                                 std::uint64_t owner,
                                                 TerrainStreamIndex& outIndex) {
    outIndex = {};
    if (!virtualPath || virtualPath[0] == '\0' || !assetIO || !assetIO->ReadVfsBinaryRange || owner == 0u) {
        return false;
    }

    std::vector<std::uint8_t> hdrBytes;
    if (!ReadVfsRangeHelper(assetIO, owner, virtualPath, 0ull, sizeof(TerrKTDCHeader), hdrBytes)) {
        return false;
    }
    TerrKTDCHeader hdr{};
    std::memcpy(&hdr, hdrBytes.data(), sizeof(hdr));
    if (std::memcmp(hdr.Magic, "KTDC", 4u) != 0 ||
        hdr.ContainerVersion != 1u ||
        std::memcmp(hdr.DomainFourCC, "TERR", 4u) != 0 ||
        hdr.SectionCount == 0u || hdr.SectionCount > 32u) {
        return false;
    }

    std::vector<std::uint8_t> tableBytes;
    if (!ReadVfsRangeHelper(
            assetIO, owner, virtualPath, sizeof(TerrKTDCHeader),
            static_cast<std::uint64_t>(hdr.SectionCount) * sizeof(TerrKTDCSectionEntry), tableBytes)) {
        return false;
    }

    const auto* entries = reinterpret_cast<const TerrKTDCSectionEntry*>(tableBytes.data());
    const auto* secMeta = FindEntry(entries, hdr.SectionCount, "META");
    const auto* secChkh = FindEntry(entries, hdr.SectionCount, "CHKH");
    const auto* secHole = FindEntry(entries, hdr.SectionCount, "HOLE");
    const auto* secSpla = FindEntry(entries, hdr.SectionCount, "SPLA");
    if (!secMeta || !secChkh || !secHole || !secSpla || secMeta->Size64 < sizeof(TerrMetaHeaderPOD)) {
        return false;
    }
    const auto* secHlod = FindEntry(entries, hdr.SectionCount, "HLOD");
    const auto* secHalo = FindEntry(entries, hdr.SectionCount, "HALO");

    std::vector<std::uint8_t> metaBytes;
    if (!ReadVfsRangeHelper(assetIO, owner, virtualPath, secMeta->Offset64, secMeta->Size64, metaBytes)) {
        return false;
    }

    const std::uint8_t* cur = metaBytes.data();
    const std::uint8_t* end = cur + metaBytes.size();
    TerrMetaHeaderPOD meta{};
    if (!ReadPod(cur, end, &meta, sizeof(meta)) || meta.Magic != 0x54455231u) return false;
    outIndex.Width = meta.Width;
    outIndex.Depth = meta.Depth;
    outIndex.ChunkSize = meta.ChunkSize;
    outIndex.ChunksX = meta.ChunksX;
    outIndex.ChunksZ = meta.ChunksZ;
    outIndex.SplatResolutionPerChunk = meta.SplatResolutionPerChunk;
    outIndex.Spacing = meta.Spacing;
    outIndex.Elevation = meta.Elevation;
    outIndex.MinHeight = meta.MinHeight;
    outIndex.MaxHeight = meta.MaxHeight;
    outIndex.Friction = meta.Friction;
    outIndex.Restitution = meta.Restitution;

    if (!ReadStr(cur, end, outIndex.SurfaceTag) || !ReadStr(cur, end, outIndex.MaterialPath)) return false;
    if (meta.Width < 2u || meta.Depth < 2u || (meta.ChunkSize != 33u && meta.ChunkSize != 65u) ||
        meta.LayerCount == 0u || meta.LayerCount > 8u || meta.ChunksX == 0u || meta.ChunksZ == 0u) {
        return false;
    }

    const std::uint32_t totalChunks = meta.ChunksX * meta.ChunksZ;
    std::vector<ChunkDirectoryEntryPOD> chunkDir(totalChunks);
    if (!ReadPod(cur, end, chunkDir.data(), chunkDir.size() * sizeof(ChunkDirectoryEntryPOD))) return false;

    outIndex.Layers.resize(meta.LayerCount);
    for (std::uint32_t i = 0u; i < meta.LayerCount; ++i) {
        auto& l = outIndex.Layers[i];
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

    outIndex.Chunks.resize(totalChunks);
    for (std::uint32_t i = 0u; i < totalChunks; ++i) {
        const auto& s = chunkDir[i];
        auto& d = outIndex.Chunks[i];
        d.HeightOffset = s.HeightOffset;
        d.HeightStoredSize = s.HeightStoredSize;
        d.HeightUncompressedSize = s.HeightUncompressedSize;
        d.HeightCompressed = s.HeightCompressed;
        d.HasHoles = s.HasHoles;
        d.HoleOffset = s.HoleOffset;
        d.HoleByteSize = s.HoleByteSize;
        d.Splat0Offset = s.Splat0Offset;
        d.Splat0StoredSize = s.Splat0StoredSize;
        d.Splat0UncompressedSize = s.Splat0UncompressedSize;
        d.Splat1Offset = s.Splat1Offset;
        d.Splat1StoredSize = s.Splat1StoredSize;
        d.Splat1UncompressedSize = s.Splat1UncompressedSize;
        d.Splat0Compressed = s.Splat0Compressed;
        d.Splat1Compressed = s.Splat1Compressed;
        d.ChunkMinY = s.ChunkMinY;
        d.ChunkMaxY = s.ChunkMaxY;
    }

    outIndex.ChkhOffset64 = secChkh->Offset64;
    outIndex.HoleOffset64 = secHole->Offset64;
    outIndex.SplaOffset64 = secSpla->Offset64;
    if (secHlod && secHlod->Size64 > 0ull) {
        outIndex.HlodOffset64 = secHlod->Offset64;
        outIndex.HlodSize64 = secHlod->Size64;
    }
    if (secHalo && secHalo->Size64 > 0ull) {
        outIndex.HaloOffset64 = secHalo->Offset64;
        outIndex.HaloSize64 = secHalo->Size64;
    }
    outIndex.Valid = true;
    return true;
}

bool TerrainContainer::LoadChunkPayloadRangeFromVfs(const char* virtualPath,
                                                    const TerrainStreamIndex& index,
                                                    std::uint32_t chunkIndex,
                                                    const Kite::SDK::AssetIOService* assetIO,
                                                    std::uint64_t owner,
                                                    StreamedChunkPayload& outPayload) {
    outPayload = {};
    if (!index.Valid || chunkIndex >= index.Chunks.size() ||
        !virtualPath || !assetIO || !assetIO->ReadVfsBinaryRange || owner == 0u) {
        return false;
    }

    const auto& dir = index.Chunks[chunkIndex];
    const std::uint32_t side = index.ChunkSize;
    const std::size_t expectedVerts = static_cast<std::size_t>(side) * side;

    std::vector<std::uint8_t> stored;
    if (!ReadVfsRangeHelper(assetIO, owner, virtualPath, index.ChkhOffset64 + dir.HeightOffset, dir.HeightStoredSize, stored)) {
        return false;
    }
    std::vector<std::uint8_t> rawH;
    if (!TryDecompressChunk(assetIO, owner, stored.data(), stored.size(),
                            dir.HeightUncompressedSize, dir.HeightCompressed != 0u, rawH) ||
        rawH.size() != expectedVerts * sizeof(std::uint16_t)) {
        return false;
    }

    outPayload.ChunkIndex = chunkIndex;
    outPayload.ChunkX = chunkIndex % index.ChunksX;
    outPayload.ChunkZ = chunkIndex / index.ChunksX;
    outPayload.ChunkSide = side;
    outPayload.SplatResolution = index.SplatResolutionPerChunk;
    outPayload.Spacing = index.Spacing;
    outPayload.Elevation = index.Elevation;
    outPayload.MinY = dir.ChunkMinY;
    outPayload.MaxY = dir.ChunkMaxY;
    outPayload.LocalHeights.resize(expectedVerts);

    const auto* u16 = reinterpret_cast<const std::uint16_t*>(rawH.data());
    const float span = index.MaxHeight - index.MinHeight;
    for (std::size_t i = 0u; i < expectedVerts; ++i) {
        outPayload.LocalHeights[i] = index.MinHeight + (static_cast<float>(u16[i]) / 65535.0f) * span;
    }

    const std::uint64_t haloRecordBytes = 4ull * side * sizeof(std::uint16_t);
    const std::uint64_t haloRelOffset = static_cast<std::uint64_t>(chunkIndex) * haloRecordBytes;
    if (index.HaloSize64 >= haloRelOffset + haloRecordBytes) {
        std::vector<std::uint8_t> haloRaw;
        if (ReadVfsRangeHelper(assetIO, owner, virtualPath, index.HaloOffset64 + haloRelOffset, haloRecordBytes, haloRaw) &&
            haloRaw.size() == haloRecordBytes) {
            const auto* hu16 = reinterpret_cast<const std::uint16_t*>(haloRaw.data());
            outPayload.HaloWest.resize(side);
            outPayload.HaloEast.resize(side);
            outPayload.HaloSouth.resize(side);
            outPayload.HaloNorth.resize(side);
            for (std::uint32_t i = 0u; i < side; ++i) {
                outPayload.HaloWest[i]  = index.MinHeight + (static_cast<float>(hu16[0u * side + i]) / 65535.0f) * span;
                outPayload.HaloEast[i]  = index.MinHeight + (static_cast<float>(hu16[1u * side + i]) / 65535.0f) * span;
                outPayload.HaloSouth[i] = index.MinHeight + (static_cast<float>(hu16[2u * side + i]) / 65535.0f) * span;
                outPayload.HaloNorth[i] = index.MinHeight + (static_cast<float>(hu16[3u * side + i]) / 65535.0f) * span;
            }
        }
    }

    const std::uint32_t qSide = side - 1u;
    outPayload.LocalHoles.assign(static_cast<std::size_t>(qSide) * qSide, 0u);
    if (dir.HasHoles != 0u && dir.HoleByteSize > 0u) {
        std::vector<std::uint8_t> holeBytes;
        if (!ReadVfsRangeHelper(assetIO, owner, virtualPath, index.HoleOffset64 + dir.HoleOffset, dir.HoleByteSize, holeBytes)) {
            return false;
        }
        for (std::uint32_t lqz = 0u; lqz < qSide; ++lqz) {
            for (std::uint32_t lqx = 0u; lqx < qSide; ++lqx) {
                const std::uint32_t bit = lqz * qSide + lqx;
                const std::size_t byteIdx = bit >> 3u;
                if (byteIdx < holeBytes.size()) {
                    outPayload.LocalHoles[bit] = (holeBytes[byteIdx] >> (bit & 7u)) & 1u;
                }
            }
        }
    }

    const std::size_t splatBytes =
        static_cast<std::size_t>(index.SplatResolutionPerChunk) * index.SplatResolutionPerChunk * 4u;
    if (dir.Splat0StoredSize > 0u) {
        if (!ReadVfsRangeHelper(assetIO, owner, virtualPath, index.SplaOffset64 + dir.Splat0Offset, dir.Splat0StoredSize, stored) ||
            !TryDecompressChunk(assetIO, owner, stored.data(), stored.size(), splatBytes,
                                dir.Splat0Compressed != 0u, outPayload.Splat0RGBA)) {
            return false;
        }
    }
    if (dir.Splat1StoredSize > 0u) {
        if (!ReadVfsRangeHelper(assetIO, owner, virtualPath, index.SplaOffset64 + dir.Splat1Offset, dir.Splat1StoredSize, stored) ||
            !TryDecompressChunk(assetIO, owner, stored.data(), stored.size(), splatBytes,
                                dir.Splat1Compressed != 0u, outPayload.Splat1RGBA)) {
            return false;
        }
    }

    outPayload.RamBytes =
        outPayload.LocalHeights.size() * sizeof(float) +
        outPayload.LocalHoles.size() +
        outPayload.HaloWest.size() * sizeof(float) * 4u +
        outPayload.Splat0RGBA.size() +
        outPayload.Splat1RGBA.size();
    return true;
}

bool TerrainContainer::ReadHlodSectionFromVfs(const char* virtualPath,
                                              const TerrainStreamIndex& index,
                                              const Kite::SDK::AssetIOService* assetIO,
                                              std::uint64_t owner,
                                              std::vector<std::uint8_t>& outHlodBytes) {
    outHlodBytes.clear();
    if (!index.Valid || index.HlodSize64 == 0ull) return false;
    return ReadVfsRangeHelper(assetIO, owner, virtualPath, index.HlodOffset64, index.HlodSize64, outHlodBytes);
}

bool TerrainContainer::LoadHlodSectionFromManifestOrSidecarVfs(const char* virtualPath,
                                                                const Kite::SDK::AssetIOService* assetIO,
                                                                std::uint64_t owner,
                                                                std::vector<std::uint8_t>& outHlodBytes) {
    outHlodBytes.clear();
    if (!virtualPath || virtualPath[0] == '\0' || !assetIO || !assetIO->ReadVfsBinary || owner == 0u) {
        return false;
    }

    auto readWhole = [&](const char* vfsPath, std::vector<std::uint8_t>& dst) -> bool {
        dst.clear();
        if (!vfsPath || vfsPath[0] == '\0') return false;
        return assetIO->ReadVfsBinary(
                   assetIO->User, owner, vfsPath,
                   [](void* u, const void* ptr, std::uint64_t sz) -> bool {
                       auto* vec = static_cast<std::vector<std::uint8_t>*>(u);
                       if (sz > 0ull && ptr) {
                           const auto* b = static_cast<const std::uint8_t*>(ptr);
                           vec->assign(b, b + sz);
                       }
                       return true;
                   },
                   &dst) == Kite::SDK::AssetIOStatus::Ok &&
               !dst.empty();
    };

    auto normalizeRef = [](std::string ref) -> std::string {
        for (char& c : ref) {
            if (c == '\\') c = '/';
            else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        while (ref.rfind("./", 0) == 0) ref.erase(0, 2);
        while (!ref.empty() && ref.front() == '/') ref.erase(0, 1);
        if (ref.rfind("assets/", 0) == 0) ref.erase(0, 7);
        return ref;
    };

    const std::string normTarget = normalizeRef(virtualPath);
    std::string hlodVfsPath;
    std::vector<std::uint8_t> manifestBytes;
    if (readWhole("derived/cook_manifest.txt", manifestBytes)) {
        const std::string text(reinterpret_cast<const char*>(manifestBytes.data()), manifestBytes.size());
        std::size_t pos = 0u;
        while (pos < text.size()) {
            const std::size_t eol = std::min(text.find('\n', pos), text.size());
            std::string_view line(text.data() + pos, eol - pos);
            pos = eol + 1u;
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1u);
            if (line.rfind("PHYS\t", 0) != 0) continue;
            std::string_view cols[8]{};
            std::size_t ci = 0u, cur = 0u;
            while (ci < 8u) {
                const std::size_t tab = line.find('\t', cur);
                if (tab == std::string_view::npos) {
                    cols[ci++] = line.substr(cur);
                    break;
                }
                cols[ci++] = line.substr(cur, tab - cur);
                cur = tab + 1u;
            }
            if (ci >= 4u && cols[2] == "TerrainHlod" && normalizeRef(std::string(cols[1])) == normTarget) {
                hlodVfsPath = std::string(cols[3]);
                break;
            }
        }
    }

    std::vector<std::uint8_t> containerBytes;
    if (!hlodVfsPath.empty()) {
        (void)readWhole(hlodVfsPath.c_str(), containerBytes);
    }
    if (containerBytes.empty()) {
        std::string sidecar = virtualPath;
        const std::size_t dot = sidecar.find_last_of('.');
        const std::size_t slash = sidecar.find_last_of("/\\");
        if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
            sidecar = sidecar.substr(0u, dot) + ".kitehlod";
        } else {
            sidecar += ".kitehlod";
        }
        if (!readWhole(sidecar.c_str(), containerBytes)) {
            const std::string appended = std::string(virtualPath) + ".kitehlod";
            (void)readWhole(appended.c_str(), containerBytes);
        }
    }
    if (containerBytes.size() < sizeof(TerrKTDCHeader)) return false;

    TerrKTDCHeader hdr{};
    std::memcpy(&hdr, containerBytes.data(), sizeof(hdr));
    if (std::memcmp(hdr.Magic, "KTDC", 4u) != 0 ||
        std::memcmp(hdr.DomainFourCC, "HLOD", 4u) != 0 ||
        hdr.SectionCount == 0u || hdr.SectionCount > 32u) {
        return false;
    }
    const std::size_t tableBytes = static_cast<std::size_t>(hdr.SectionCount) * sizeof(TerrKTDCSectionEntry);
    if (sizeof(TerrKTDCHeader) + tableBytes > containerBytes.size()) return false;
    const auto* entries = reinterpret_cast<const TerrKTDCSectionEntry*>(containerBytes.data() + sizeof(TerrKTDCHeader));
    const auto* secHlod = FindEntry(entries, hdr.SectionCount, "HLOD");
    if (!secHlod || secHlod->Size64 == 0ull ||
        secHlod->Offset64 + secHlod->Size64 > containerBytes.size()) {
        return false;
    }
    outHlodBytes.assign(
        containerBytes.data() + secHlod->Offset64,
        containerBytes.data() + secHlod->Offset64 + secHlod->Size64);
    return !outHlodBytes.empty();
}

} // namespace KiteTerrain
