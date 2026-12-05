#include <KiteFoliage/FoliageContainer.hpp>
#include <algorithm>
#include <array>
#include <cstring>

namespace KiteFoliage {
namespace {

struct FoliKTDCHeader {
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
static_assert(sizeof(FoliKTDCHeader) == 80u);

constexpr std::uint32_t kFoliSectionMandatory = 1u << 0;

struct FoliKTDCSectionEntry {
    char SectionFourCC[4] = {0, 0, 0, 0};
    std::uint32_t SectionSchemaVersion = 1u;
    std::uint32_t SectionFlags = kFoliSectionMandatory;
    std::uint32_t Reserved = 0u;
    std::uint64_t Offset64 = 0ull;
    std::uint64_t Size64 = 0ull;
    std::uint32_t SectionCRC32 = 0u;
    std::uint32_t UncompressedSizeOrFlags = 0u;
};
static_assert(sizeof(FoliKTDCSectionEntry) == 40u);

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

struct FoliMetaHeaderPOD {
    std::uint32_t Magic = 0x464F4C31u; // '1LOF'
    std::uint32_t CellCount = 0u;
    float CellSizeMeters = 64.0f;
    std::uint32_t Reserved = 0u;
};
static_assert(sizeof(FoliMetaHeaderPOD) == 16u && std::is_trivially_copyable_v<FoliMetaHeaderPOD>);

struct FoliCellDirectoryPOD {
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    std::uint32_t PayloadOffset = 0u;
    std::uint32_t StoredSize = 0u;
    std::uint32_t UncompressedSize = 0u;
    std::uint8_t Compressed = 0u;
    std::uint8_t Reserved[3]{};
    std::uint64_t CombinedSpecHash = 0ull;
    float BoundsMin[3]{0.0f, 0.0f, 0.0f};
    float BoundsMax[3]{64.0f, 32.0f, 64.0f};
};
static_assert(sizeof(FoliCellDirectoryPOD) == 56u && std::is_trivially_copyable_v<FoliCellDirectoryPOD>);

template <typename T>
void AppendPOD(std::vector<std::uint8_t>& buf, const T& v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    buf.insert(buf.end(), p, p + sizeof(T));
}

void AppendString(std::vector<std::uint8_t>& buf, const std::string& s) {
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
bool ReadPOD(const std::uint8_t* data, std::size_t size, std::size_t& cursor, T& outVal) {
    return ReadBytes(data, size, cursor, &outVal, sizeof(T));
}

bool ReadString(const std::uint8_t* data, std::size_t size, std::size_t& cursor, std::string& outStr) {
    std::uint32_t len = 0u;
    if (!ReadPOD(data, size, cursor, len) || len > 1024u * 1024u || cursor + len > size) return false;
    outStr.assign(reinterpret_cast<const char*>(data + cursor), len);
    cursor += len;
    return true;
}

bool SerializeSingleCellPayload(const FoliageSpatialCell& cell, std::vector<std::uint8_t>& outPayload) {
    outPayload.clear();
    AppendPOD(outPayload, cell.CellX);
    AppendPOD(outPayload, cell.CellZ);
    AppendPOD(outPayload, cell.CellSizeMeters);
    AppendPOD(outPayload, cell.BoundsMin);
    AppendPOD(outPayload, cell.BoundsMax);
    const std::uint32_t speciesCount = static_cast<std::uint32_t>(cell.Species.size());
    AppendPOD(outPayload, speciesCount);
    for (const auto& g : cell.Species) {
        AppendString(outPayload, g.SpeciesId);
        AppendString(outPayload, g.MaterialPath);
        AppendPOD(outPayload, g.LODCount);
        for (std::uint32_t li = 0u; li < 4u; ++li) {
            AppendString(outPayload, g.MeshPaths[li]);
            AppendPOD(outPayload, g.LODDistances[li]);
        }
        const std::uint8_t policyU8 = static_cast<std::uint8_t>(g.ShadowPolicy);
        AppendPOD(outPayload, policyU8);
        AppendPOD(outPayload, g.CullDistance);
        AppendPOD(outPayload, g.ScaleToZeroStart);
        AppendPOD(outPayload, g.DitherTransitionWidth);
        AppendPOD(outPayload, g.SpecHash);

        const std::uint32_t instCount = static_cast<std::uint32_t>(g.Instances.size());
        AppendPOD(outPayload, instCount);
        if (instCount > 0u) {
            const auto* raw = reinterpret_cast<const std::uint8_t*>(g.Instances.data());
            outPayload.insert(outPayload.end(), raw, raw + instCount * sizeof(Kite::SDK::FoliageInstancePOD));
        }

        const std::uint32_t maskWords = static_cast<std::uint32_t>(g.VisibilityBitmask.size());
        AppendPOD(outPayload, maskWords);
        if (maskWords > 0u) {
            const auto* raw = reinterpret_cast<const std::uint8_t*>(g.VisibilityBitmask.data());
            outPayload.insert(outPayload.end(), raw, raw + maskWords * sizeof(std::uint64_t));
        }
    }
    return true;
}

bool DeserializeSingleCellPayload(const std::uint8_t* data, std::size_t size, FoliageSpatialCell& outCell) {
    outCell = FoliageSpatialCell{};
    std::size_t cursor = 0u;
    if (!ReadPOD(data, size, cursor, outCell.CellX) ||
        !ReadPOD(data, size, cursor, outCell.CellZ) ||
        !ReadPOD(data, size, cursor, outCell.CellSizeMeters) ||
        !ReadPOD(data, size, cursor, outCell.BoundsMin) ||
        !ReadPOD(data, size, cursor, outCell.BoundsMax)) {
        return false;
    }
    std::uint32_t speciesCount = 0u;
    if (!ReadPOD(data, size, cursor, speciesCount) || speciesCount > 4096u) return false;
    outCell.Species.resize(speciesCount);
    for (std::uint32_t s = 0u; s < speciesCount; ++s) {
        auto& g = outCell.Species[s];
        if (!ReadString(data, size, cursor, g.SpeciesId) ||
            !ReadString(data, size, cursor, g.MaterialPath) ||
            !ReadPOD(data, size, cursor, g.LODCount)) {
            return false;
        }
        g.LODCount = std::clamp<std::uint32_t>(g.LODCount, 1u, 4u);
        for (std::uint32_t li = 0u; li < 4u; ++li) {
            if (!ReadString(data, size, cursor, g.MeshPaths[li]) ||
                !ReadPOD(data, size, cursor, g.LODDistances[li])) {
                return false;
            }
        }
        std::uint8_t policyU8 = 0u;
        if (!ReadPOD(data, size, cursor, policyU8) ||
            !ReadPOD(data, size, cursor, g.CullDistance) ||
            !ReadPOD(data, size, cursor, g.ScaleToZeroStart) ||
            !ReadPOD(data, size, cursor, g.DitherTransitionWidth) ||
            !ReadPOD(data, size, cursor, g.SpecHash)) {
            return false;
        }
        g.ShadowPolicy = static_cast<Kite::SDK::FoliageShadowPolicy>(policyU8);

        std::uint32_t instCount = 0u;
        if (!ReadPOD(data, size, cursor, instCount) || instCount > 2000000u) return false;
        g.Instances.resize(instCount);
        if (instCount > 0u &&
            !ReadBytes(data, size, cursor, g.Instances.data(), instCount * sizeof(Kite::SDK::FoliageInstancePOD))) {
            return false;
        }

        std::uint32_t maskWords = 0u;
        if (!ReadPOD(data, size, cursor, maskWords) || maskWords > 65536u) return false;
        g.VisibilityBitmask.resize(maskWords);
        if (maskWords > 0u &&
            !ReadBytes(data, size, cursor, g.VisibilityBitmask.data(), maskWords * sizeof(std::uint64_t))) {
            return false;
        }
    }
    return true;
}

bool VectorSink(void* sinkUser, const void* bytes, std::uint64_t byteSize) {
    auto* dst = static_cast<std::vector<std::uint8_t>*>(sinkUser);
    if (!dst || (!bytes && byteSize > 0ull)) return false;
    if (byteSize > 0ull) {
        const auto* p = static_cast<const std::uint8_t*>(bytes);
        dst->insert(dst->end(), p, p + static_cast<std::size_t>(byteSize));
    }
    return true;
}

bool ReadVfsRangeIntoVector(const Kite::SDK::AssetIOService* assetIO,
                            std::uint64_t owner,
                            const char* virtualPath,
                            std::uint64_t offset,
                            std::uint64_t byteCount,
                            std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    if (!assetIO || !assetIO->ReadVfsBinaryRange || !virtualPath || owner == 0ull) return false;
    outBytes.reserve(static_cast<std::size_t>(byteCount));
    if (assetIO->ReadVfsBinaryRange(assetIO->User, owner, virtualPath, offset, byteCount,
                                    &VectorSink, &outBytes) != Kite::SDK::AssetIOStatus::Ok) {
        return false;
    }
    return outBytes.size() == static_cast<std::size_t>(byteCount);
}

bool CompressOptionalLZ4(const std::vector<std::uint8_t>& raw,
                         const Kite::SDK::AssetIOService* assetIO,
                         std::uint64_t owner,
                         std::vector<std::uint8_t>& outStored,
                         std::uint8_t& outCompressed) {
    outCompressed = 0u;
    if (assetIO && assetIO->CompressLZ4 && owner != 0u && raw.size() >= 128u) {
        std::vector<std::uint8_t> comp;
        comp.reserve(raw.size());
        if (assetIO->CompressLZ4(assetIO->User, owner, raw.data(), static_cast<std::uint64_t>(raw.size()),
                                 &VectorSink, &comp) == Kite::SDK::AssetIOStatus::Ok &&
            !comp.empty() && comp.size() < raw.size()) {
            outStored = std::move(comp);
            outCompressed = 1u;
            return true;
        }
    }
    outStored = raw;
    return true;
}

bool DecompressOptionalLZ4(const std::uint8_t* stored,
                           std::uint32_t storedSize,
                           std::uint32_t uncompressedSize,
                           std::uint8_t compressedFlag,
                           const Kite::SDK::AssetIOService* assetIO,
                           std::uint64_t owner,
                           std::vector<std::uint8_t>& outRaw) {
    if (compressedFlag == 0u) {
        outRaw.assign(stored, stored + storedSize);
        return true;
    }
    if (!assetIO || !assetIO->DecompressLZ4 || owner == 0u || uncompressedSize == 0u) {
        return false;
    }
    outRaw.clear();
    outRaw.reserve(uncompressedSize);
    if (assetIO->DecompressLZ4(assetIO->User, owner, stored, storedSize, uncompressedSize,
                               &VectorSink, &outRaw) != Kite::SDK::AssetIOStatus::Ok ||
        outRaw.size() != uncompressedSize) {
        return false;
    }
    return true;
}

} // namespace

bool FoliageContainer::SerializeCellsToBytes(const std::vector<FoliageSpatialCell>& cells,
                                             float cellSizeMeters,
                                             const Kite::SDK::AssetIOService* assetIO,
                                             std::uint64_t owner,
                                             std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    std::vector<std::uint8_t> cellBlob;
    std::vector<FoliCellDirectoryPOD> dir;
    dir.reserve(cells.size());

    std::vector<std::uint8_t> rawCell;
    std::vector<std::uint8_t> storedCell;
    for (const auto& cell : cells) {
        if (!SerializeSingleCellPayload(cell, rawCell)) return false;
        std::uint8_t compFlag = 0u;
        CompressOptionalLZ4(rawCell, assetIO, owner, storedCell, compFlag);

        FoliCellDirectoryPOD entry{};
        entry.CellX = cell.CellX;
        entry.CellZ = cell.CellZ;
        entry.PayloadOffset = static_cast<std::uint32_t>(cellBlob.size());
        entry.StoredSize = static_cast<std::uint32_t>(storedCell.size());
        entry.UncompressedSize = static_cast<std::uint32_t>(rawCell.size());
        entry.Compressed = compFlag;
        std::uint64_t combinedHash = 14695981039346656037ull;
        for (const auto& s : cell.Species) {
            combinedHash ^= s.SpecHash + 0x9e3779b97f4a7c15ull + (combinedHash << 6u) + (combinedHash >> 2u);
        }
        entry.CombinedSpecHash = combinedHash;
        std::copy_n(cell.BoundsMin.begin(), 3, entry.BoundsMin);
        std::copy_n(cell.BoundsMax.begin(), 3, entry.BoundsMax);
        dir.push_back(entry);

        cellBlob.insert(cellBlob.end(), storedCell.begin(), storedCell.end());
    }

    FoliMetaHeaderPOD metaHdr{};
    metaHdr.CellCount = static_cast<std::uint32_t>(cells.size());
    metaHdr.CellSizeMeters = cellSizeMeters > 0.0f ? cellSizeMeters : kDefaultCellSizeMeters;

    std::vector<std::uint8_t> metaSection;
    AppendPOD(metaSection, metaHdr);
    if (!dir.empty()) {
        const auto* rawDir = reinterpret_cast<const std::uint8_t*>(dir.data());
        metaSection.insert(metaSection.end(), rawDir, rawDir + dir.size() * sizeof(FoliCellDirectoryPOD));
    }

    std::array<FoliKTDCSectionEntry, 2> sections{};
    const std::uint64_t payloadOffset = Align8(sizeof(FoliKTDCHeader) + sections.size() * sizeof(FoliKTDCSectionEntry));

    sections[0].SectionFourCC[0] = 'M';
    sections[0].SectionFourCC[1] = 'E';
    sections[0].SectionFourCC[2] = 'T';
    sections[0].SectionFourCC[3] = 'A';
    sections[0].Offset64 = payloadOffset;
    sections[0].Size64 = metaSection.size();
    sections[0].SectionCRC32 = ComputeCRC32(metaSection.data(), metaSection.size());

    sections[1].SectionFourCC[0] = 'C';
    sections[1].SectionFourCC[1] = 'E';
    sections[1].SectionFourCC[2] = 'L';
    sections[1].SectionFourCC[3] = 'L';
    sections[1].Offset64 = Align8(sections[0].Offset64 + sections[0].Size64);
    sections[1].Size64 = cellBlob.size();
    sections[1].SectionCRC32 = ComputeCRC32(cellBlob.data(), cellBlob.size());

    const std::uint64_t totalSize = Align8(sections[1].Offset64 + sections[1].Size64);
    FoliKTDCHeader hdr{};
    hdr.SectionCount = 2u;
    hdr.PayloadOffset64 = payloadOffset;
    hdr.TotalSize64 = totalSize;

    outBytes.assign(static_cast<std::size_t>(totalSize), 0u);
    std::memcpy(outBytes.data(), &hdr, sizeof(hdr));
    std::memcpy(outBytes.data() + sizeof(hdr), sections.data(), sections.size() * sizeof(FoliKTDCSectionEntry));
    if (!metaSection.empty()) {
        std::memcpy(outBytes.data() + sections[0].Offset64, metaSection.data(), metaSection.size());
    }
    if (!cellBlob.empty()) {
        std::memcpy(outBytes.data() + sections[1].Offset64, cellBlob.data(), cellBlob.size());
    }
    // Header CRC covers the directory + header with HeaderCRC32 = 0
    hdr.HeaderCRC32 = ComputeCRC32(outBytes.data(), static_cast<std::size_t>(payloadOffset));
    std::memcpy(outBytes.data(), &hdr, sizeof(hdr));
    return true;
}

bool FoliageContainer::DeserializeCellsFromBytes(const std::vector<std::uint8_t>& bytes,
                                                 const Kite::SDK::AssetIOService* assetIO,
                                                 std::uint64_t owner,
                                                 float& outCellSizeMeters,
                                                 std::vector<FoliageSpatialCell>& outCells) {
    outCells.clear();
    if (bytes.size() < sizeof(FoliKTDCHeader)) return false;

    FoliKTDCHeader hdr{};
    std::memcpy(&hdr, bytes.data(), sizeof(hdr));
    if (std::memcmp(hdr.Magic, "KTDC", 4) != 0 || std::memcmp(hdr.DomainFourCC, "FOLI", 4) != 0 ||
        hdr.SectionCount < 2u || hdr.TotalSize64 > bytes.size()) {
        return false;
    }
    const std::size_t tableSize = sizeof(FoliKTDCHeader) + static_cast<std::size_t>(hdr.SectionCount) * sizeof(FoliKTDCSectionEntry);
    if (tableSize > bytes.size()) return false;

    const FoliKTDCSectionEntry* metaSec = nullptr;
    const FoliKTDCSectionEntry* cellSec = nullptr;
    const auto* entries = reinterpret_cast<const FoliKTDCSectionEntry*>(bytes.data() + sizeof(FoliKTDCHeader));
    for (std::uint32_t i = 0u; i < hdr.SectionCount; ++i) {
        if (entries[i].Offset64 + entries[i].Size64 > bytes.size()) return false;
        if (std::memcmp(entries[i].SectionFourCC, "META", 4) == 0) metaSec = &entries[i];
        if (std::memcmp(entries[i].SectionFourCC, "CELL", 4) == 0) cellSec = &entries[i];
    }
    if (!metaSec || !cellSec || metaSec->Size64 < sizeof(FoliMetaHeaderPOD)) return false;

    FoliMetaHeaderPOD metaHdr{};
    std::memcpy(&metaHdr, bytes.data() + metaSec->Offset64, sizeof(metaHdr));
    if (metaHdr.Magic != 0x464F4C31u) return false;
    if (metaSec->Size64 < sizeof(FoliMetaHeaderPOD) + static_cast<std::uint64_t>(metaHdr.CellCount) * sizeof(FoliCellDirectoryPOD)) {
        return false;
    }
    outCellSizeMeters = metaHdr.CellSizeMeters;

    outCells.resize(metaHdr.CellCount);
    const auto* dir = reinterpret_cast<const FoliCellDirectoryPOD*>(bytes.data() + metaSec->Offset64 + sizeof(FoliMetaHeaderPOD));
    std::vector<std::uint8_t> rawCell;
    for (std::uint32_t i = 0u; i < metaHdr.CellCount; ++i) {
        const auto& d = dir[i];
        if (static_cast<std::uint64_t>(d.PayloadOffset) + d.StoredSize > cellSec->Size64) return false;
        const std::uint8_t* stored = bytes.data() + cellSec->Offset64 + d.PayloadOffset;
        if (!DecompressOptionalLZ4(stored, d.StoredSize, d.UncompressedSize, d.Compressed, assetIO, owner, rawCell)) {
            return false;
        }
        if (!DeserializeSingleCellPayload(rawCell.data(), rawCell.size(), outCells[i])) return false;
    }
    return true;
}

bool FoliageContainer::ReadIndexFromVfs(const char* projectRelativePath,
                                        const Kite::SDK::AssetIOService* assetIO,
                                        std::uint64_t owner,
                                        FoliageVfsIndex& outIndex) {
    outIndex = FoliageVfsIndex{};
    if (!projectRelativePath || !assetIO || !assetIO->ReadVfsBinaryRange || owner == 0u) return false;

    std::vector<std::uint8_t> hdrBuf;
    if (!ReadVfsRangeIntoVector(assetIO, owner, projectRelativePath, 0ull, sizeof(FoliKTDCHeader), hdrBuf)) {
        return false;
    }
    FoliKTDCHeader hdr{};
    std::memcpy(&hdr, hdrBuf.data(), sizeof(hdr));
    if (std::memcmp(hdr.Magic, "KTDC", 4) != 0 || std::memcmp(hdr.DomainFourCC, "FOLI", 4) != 0 ||
        hdr.SectionCount < 2u || hdr.SectionCount > 64u) {
        return false;
    }

    std::vector<std::uint8_t> secBuf;
    if (!ReadVfsRangeIntoVector(assetIO, owner, projectRelativePath, sizeof(FoliKTDCHeader),
                                static_cast<std::uint64_t>(hdr.SectionCount) * sizeof(FoliKTDCSectionEntry),
                                secBuf)) {
        return false;
    }
    std::vector<FoliKTDCSectionEntry> sections(hdr.SectionCount);
    std::memcpy(sections.data(), secBuf.data(), secBuf.size());

    const FoliKTDCSectionEntry* metaSec = nullptr;
    const FoliKTDCSectionEntry* cellSec = nullptr;
    for (const auto& s : sections) {
        if (std::memcmp(s.SectionFourCC, "META", 4) == 0) metaSec = &s;
        if (std::memcmp(s.SectionFourCC, "CELL", 4) == 0) cellSec = &s;
    }
    if (!metaSec || !cellSec || metaSec->Size64 < sizeof(FoliMetaHeaderPOD)) return false;

    std::vector<std::uint8_t> metaBytes;
    if (!ReadVfsRangeIntoVector(assetIO, owner, projectRelativePath, metaSec->Offset64, metaSec->Size64, metaBytes)) {
        return false;
    }

    FoliMetaHeaderPOD metaHdr{};
    std::memcpy(&metaHdr, metaBytes.data(), sizeof(metaHdr));
    if (metaHdr.Magic != 0x464F4C31u) return false;
    if (metaBytes.size() < sizeof(FoliMetaHeaderPOD) + static_cast<std::size_t>(metaHdr.CellCount) * sizeof(FoliCellDirectoryPOD)) {
        return false;
    }

    outIndex.CellSizeMeters = metaHdr.CellSizeMeters;
    outIndex.CellSectionOffset64 = cellSec->Offset64;
    outIndex.Cells.resize(metaHdr.CellCount);
    const auto* dir = reinterpret_cast<const FoliCellDirectoryPOD*>(metaBytes.data() + sizeof(FoliMetaHeaderPOD));
    for (std::uint32_t i = 0u; i < metaHdr.CellCount; ++i) {
        auto& dst = outIndex.Cells[i];
        dst.CellX = dir[i].CellX;
        dst.CellZ = dir[i].CellZ;
        dst.PayloadOffset = dir[i].PayloadOffset;
        dst.StoredSize = dir[i].StoredSize;
        dst.UncompressedSize = dir[i].UncompressedSize;
        dst.Compressed = dir[i].Compressed;
        dst.CombinedSpecHash = dir[i].CombinedSpecHash;
        std::copy_n(dir[i].BoundsMin, 3, dst.BoundsMin.begin());
        std::copy_n(dir[i].BoundsMax, 3, dst.BoundsMax.begin());
    }
    outIndex.Valid = true;
    return true;
}

bool FoliageContainer::LoadCellFromVfs(const char* projectRelativePath,
                                       const FoliageVfsIndex& index,
                                       std::size_t entryIndex,
                                       const Kite::SDK::AssetIOService* assetIO,
                                       std::uint64_t owner,
                                       FoliageSpatialCell& outCell) {
    if (!index.Valid || entryIndex >= index.Cells.size() || !projectRelativePath ||
        !assetIO || !assetIO->ReadVfsBinaryRange || owner == 0u) {
        return false;
    }
    const auto& entry = index.Cells[entryIndex];
    std::vector<std::uint8_t> stored;
    if (entry.StoredSize > 0u) {
        if (!ReadVfsRangeIntoVector(assetIO, owner, projectRelativePath,
                                    index.CellSectionOffset64 + entry.PayloadOffset,
                                    entry.StoredSize, stored)) {
            return false;
        }
    }
    std::vector<std::uint8_t> raw;
    if (!DecompressOptionalLZ4(stored.data(), entry.StoredSize, entry.UncompressedSize,
                               entry.Compressed, assetIO, owner, raw)) {
        return false;
    }
    return DeserializeSingleCellPayload(raw.data(), raw.size(), outCell);
}

bool FoliageContainer::LoadFromVfsProject(const char* projectRelativePath,
                                          const Kite::SDK::AssetIOService* assetIO,
                                          std::uint64_t owner,
                                          float& outCellSizeMeters,
                                          std::vector<FoliageSpatialCell>& outCells) {
    outCells.clear();
    FoliageVfsIndex idx{};
    if (!ReadIndexFromVfs(projectRelativePath, assetIO, owner, idx)) return false;
    outCellSizeMeters = idx.CellSizeMeters;
    outCells.resize(idx.Cells.size());
    for (std::size_t i = 0u; i < idx.Cells.size(); ++i) {
        if (!LoadCellFromVfs(projectRelativePath, idx, i, assetIO, owner, outCells[i])) return false;
    }
    return true;
}

bool FoliageContainer::SaveToVfsProject(const char* projectRelativePath,
                                        const std::vector<FoliageSpatialCell>& cells,
                                        float cellSizeMeters,
                                        const Kite::SDK::AssetIOService* assetIO,
                                        std::uint64_t owner) {
    if (!projectRelativePath || !assetIO || !assetIO->WriteProjectBinary || owner == 0u) return false;
    std::vector<std::uint8_t> bytes;
    if (!SerializeCellsToBytes(cells, cellSizeMeters, assetIO, owner, bytes)) return false;
    return assetIO->WriteProjectBinary(assetIO->User, owner, projectRelativePath,
                                       bytes.data(), bytes.size()) == Kite::SDK::AssetIOStatus::Ok;
}

} // namespace KiteFoliage
