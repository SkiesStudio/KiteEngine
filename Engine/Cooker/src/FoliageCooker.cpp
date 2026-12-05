#include <Kite/FoliageCooker.hpp>

#include <Kite/Compression.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <set>

namespace Kite {
namespace {

struct FoliMetaHeaderPOD {
    uint32_t Magic = 0x464F4C31u; // '1LOF'
    uint32_t CellCount = 0u;
    float CellSizeMeters = 64.0f;
    uint32_t Reserved = 0u;
};
static_assert(sizeof(FoliMetaHeaderPOD) == 16u);

struct FoliCellDirectoryPOD {
    int32_t CellX = 0;
    int32_t CellZ = 0;
    uint32_t PayloadOffset = 0u;
    uint32_t StoredSize = 0u;
    uint32_t UncompressedSize = 0u;
    uint8_t Compressed = 0u;
    uint8_t Reserved[3]{};
    uint64_t CombinedSpecHash = 0ull;
    float BoundsMin[3]{ 0.0f, 0.0f, 0.0f };
    float BoundsMax[3]{ 64.0f, 32.0f, 64.0f };
};
static_assert(sizeof(FoliCellDirectoryPOD) == 56u);

bool ReadBytes(const uint8_t* data, size_t size, size_t& cursor, void* dst, size_t count) {
    if (cursor + count > size) return false;
    std::memcpy(dst, data + cursor, count);
    cursor += count;
    return true;
}

template <typename T>
bool ReadPod(const uint8_t* data, size_t size, size_t& cursor, T& outVal) {
    return ReadBytes(data, size, cursor, &outVal, sizeof(T));
}

bool ReadStr(const uint8_t* data, size_t size, size_t& cursor, std::string& outStr) {
    uint32_t len = 0u;
    if (!ReadPod(data, size, cursor, len) || len > (16u * 1024u) || cursor + len > size) return false;
    outStr.assign(reinterpret_cast<const char*>(data + cursor), len);
    cursor += len;
    return true;
}

template <typename T>
void AppendPod(std::vector<uint8_t>& buf, const T& val) {
    const auto* p = reinterpret_cast<const uint8_t*>(&val);
    buf.insert(buf.end(), p, p + sizeof(T));
}

} // namespace

bool FoliageCooker::ParsePassiveFoliageVolumePayload(std::string_view payloadText,
                                                    ParsedPassiveFoliageVolume& out) {
    out = {};
    if (payloadText.empty()) return false;
    bool parsedAny = false;
    size_t pos = 0u;
    while (pos < payloadText.size()) {
        size_t nl = payloadText.find('\n', pos);
        if (nl == std::string_view::npos) nl = payloadText.size();
        std::string_view line = payloadText.substr(pos, nl - pos);
        pos = nl + 1u;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1u);
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view k = line.substr(0u, eq);
        const std::string val(line.substr(eq + 1u));
        if (k == "Visible") { out.Visible = (val == "1" || val == "true"); parsedAny = true; }
        else if (k == "EnableStreaming") { out.EnableStreaming = (val == "1" || val == "true"); parsedAny = true; }
        else if (k == "StreamInRadius") { out.StreamInRadius = std::max(1.0f, std::strtof(val.c_str(), nullptr)); parsedAny = true; }
        else if (k == "StreamOutRadius") { out.StreamOutRadius = std::max(1.0f, std::strtof(val.c_str(), nullptr)); parsedAny = true; }
        else if (k == "CellSizeMeters") { out.CellSizeMeters = std::max(8.0f, std::strtof(val.c_str(), nullptr)); parsedAny = true; }
        else if (k == "TrunkCollisionRadiusMeters") { out.TrunkCollisionRadiusMeters = std::max(1.0f, std::strtof(val.c_str(), nullptr)); parsedAny = true; }
        else if (k == "DataPath") { out.DataPath = val; parsedAny = true; }
    }
    return parsedAny;
}

bool FoliageCooker::ParseFoliageKtdc(std::span<const uint8_t> bytes,
                                     ParsedFoliageKtdc& out,
                                     std::string* outError) {
    out = {};
    SectionedBinaryReader reader;
    if (!reader.Parse(bytes, "FOLI", outError)) {
        return false;
    }
    if (!reader.ValidateMandatorySections(outError)) {
        return false;
    }

    std::span<const uint8_t> secMeta, secCell;
    if (reader.ReadSection("META", 1u, secMeta, outError) != SectionedBinaryReader::SectionReadStatus::Ok ||
        reader.ReadSection("CELL", 1u, secCell, outError) != SectionedBinaryReader::SectionReadStatus::Ok) {
        if (outError && outError->empty()) {
            *outError = "KTDC FOLI missing mandatory META or CELL section";
        }
        return false;
    }

    if (secMeta.size() < sizeof(FoliMetaHeaderPOD)) {
        if (outError) *outError = "KTDC FOLI META section truncated";
        return false;
    }

    FoliMetaHeaderPOD meta{};
    std::memcpy(&meta, secMeta.data(), sizeof(meta));
    if (meta.Magic != 0x464F4C31u) {
        if (outError) *outError = "Invalid KTDC FOLI META magic";
        return false;
    }
    const size_t expectedDirBytes = sizeof(FoliMetaHeaderPOD) + static_cast<size_t>(meta.CellCount) * sizeof(FoliCellDirectoryPOD);
    if (secMeta.size() < expectedDirBytes) {
        if (outError) *outError = "KTDC FOLI cell directory truncated";
        return false;
    }

    out.CellSizeMeters = meta.CellSizeMeters > 0.0f ? meta.CellSizeMeters : 64.0f;
    out.CellCount = meta.CellCount;

    SHA256Hasher payloadHasher;
    payloadHasher.Update(secMeta.data(), secMeta.size());
    payloadHasher.Update(secCell.data(), secCell.size());
    out.PayloadHash = payloadHasher.Finalize();

    std::set<std::string> matSet, meshSet;
    std::vector<uint8_t> rawCell;
    out.Cells.reserve(meta.CellCount);

    for (uint32_t ci = 0u; ci < meta.CellCount; ++ci) {
        FoliCellDirectoryPOD dir{};
        std::memcpy(&dir, secMeta.data() + sizeof(FoliMetaHeaderPOD) + static_cast<size_t>(ci) * sizeof(FoliCellDirectoryPOD), sizeof(dir));
        if (static_cast<size_t>(dir.PayloadOffset) + static_cast<size_t>(dir.StoredSize) > secCell.size()) {
            if (outError) *outError = "KTDC FOLI cell directory offset exceeds CELL section bounds";
            return false;
        }
        const uint8_t* storedPtr = secCell.data() + dir.PayloadOffset;
        if (dir.Compressed != 0u) {
            if (dir.UncompressedSize == 0u ||
                !DecompressLZ4(std::span<const uint8_t>(storedPtr, dir.StoredSize), dir.UncompressedSize, rawCell)) {
                if (outError) *outError = "KTDC FOLI LZ4 decompression failure in cell";
                return false;
            }
        } else {
            rawCell.assign(storedPtr, storedPtr + dir.StoredSize);
        }

        size_t cur = 0u;
        const uint8_t* p = rawCell.data();
        const size_t sz = rawCell.size();
        int32_t payloadCellX = 0, payloadCellZ = 0;
        float payloadCellSize = 0.0f;
        float payloadBoundsMin[3]{}, payloadBoundsMax[3]{};
        if (!ReadPod(p, sz, cur, payloadCellX) ||
            !ReadPod(p, sz, cur, payloadCellZ) ||
            !ReadPod(p, sz, cur, payloadCellSize) ||
            !ReadBytes(p, sz, cur, payloadBoundsMin, sizeof(payloadBoundsMin)) ||
            !ReadBytes(p, sz, cur, payloadBoundsMax, sizeof(payloadBoundsMax))) {
            if (outError) *outError = "KTDC FOLI truncated cell payload header";
            return false;
        }
        uint32_t speciesCount = 0u;
        if (!ReadPod(p, sz, cur, speciesCount) || speciesCount > 4096u) {
            if (outError) *outError = "KTDC FOLI corrupt species count inside cell";
            return false;
        }

        ParsedFoliageCellEntry entry{};
        entry.CellX = dir.CellX;
        entry.CellZ = dir.CellZ;
        entry.SpeciesCount = speciesCount;
        entry.CombinedSpecHash = dir.CombinedSpecHash;
        std::copy_n(dir.BoundsMin, 3, entry.BoundsMin.begin());
        std::copy_n(dir.BoundsMax, 3, entry.BoundsMax.begin());

        for (uint32_t si = 0u; si < speciesCount; ++si) {
            std::string spId, matPath;
            uint32_t lodCount = 0u;
            if (!ReadStr(p, sz, cur, spId) || !ReadStr(p, sz, cur, matPath) || !ReadPod(p, sz, cur, lodCount)) {
                if (outError) *outError = "KTDC FOLI truncated species header in cell";
                return false;
            }
            if (!matPath.empty()) matSet.insert(matPath);
            lodCount = std::clamp<uint32_t>(lodCount, 1u, 4u);
            for (uint32_t li = 0u; li < 4u; ++li) {
                std::string meshPath;
                float lodDist = 0.0f;
                if (!ReadStr(p, sz, cur, meshPath) || !ReadPod(p, sz, cur, lodDist)) {
                    if (outError) *outError = "KTDC FOLI truncated LOD entry in cell";
                    return false;
                }
                if (li < lodCount && !meshPath.empty()) meshSet.insert(meshPath);
            }
            uint8_t policyU8 = 0u;
            float fCull = 0.0f, fScaleStart = 0.0f, fDither = 0.0f;
            uint64_t specHash = 0ull;
            uint32_t instCount = 0u;
            if (!ReadPod(p, sz, cur, policyU8) ||
                !ReadPod(p, sz, cur, fCull) ||
                !ReadPod(p, sz, cur, fScaleStart) ||
                !ReadPod(p, sz, cur, fDither) ||
                !ReadPod(p, sz, cur, specHash) ||
                !ReadPod(p, sz, cur, instCount) ||
                instCount > 2000000u) {
                if (outError) *outError = "KTDC FOLI corrupt species metrics in cell";
                return false;
            }
            const size_t instBytes = static_cast<size_t>(instCount) * 64u; // 64B FoliageInstancePOD
            if (cur + instBytes > sz) {
                if (outError) *outError = "KTDC FOLI truncated instance array in cell";
                return false;
            }
            cur += instBytes;
            uint32_t maskWords = 0u;
            if (!ReadPod(p, sz, cur, maskWords) || maskWords > 65536u) {
                if (outError) *outError = "KTDC FOLI corrupt bitmask word count in cell";
                return false;
            }
            const size_t maskBytes = static_cast<size_t>(maskWords) * sizeof(uint64_t);
            if (cur + maskBytes > sz) {
                if (outError) *outError = "KTDC FOLI truncated visibility bitmask in cell";
                return false;
            }
            cur += maskBytes;
            entry.InstanceCount += instCount;
        }
        out.TotalInstanceCount += entry.InstanceCount;
        out.Cells.push_back(std::move(entry));
    }

    out.ReferencedMaterialPaths.assign(matSet.begin(), matSet.end());
    out.ReferencedMeshPaths.assign(meshSet.begin(), meshSet.end());
    return true;
}

SHA256Digest FoliageCooker::ComputeFoliageProductKey(uint64_t canonicalAssetUUID,
                                                      const std::string& normalizedDataPath,
                                                      const SHA256Digest& sourceFileHash,
                                                      const SHA256Digest& profileHash) {
    SHA256Hasher h;
    constexpr char kDomain[] = "KiteFoliageSummaryV1";
    h.Update(kDomain, sizeof(kDomain) - 1u);
    h.Update(&ProducerSchemaVersion, sizeof(ProducerSchemaVersion));
    h.Update(&ProducerToolVersion, sizeof(ProducerToolVersion));
    h.Update(&canonicalAssetUUID, sizeof(canonicalAssetUUID));
    h.Update(normalizedDataPath.data(), normalizedDataPath.size());
    h.Update(sourceFileHash.Bytes.data(), sourceFileHash.Bytes.size());
    h.Update(profileHash.Bytes.data(), profileHash.Bytes.size());
    return h.Finalize();
}

bool FoliageCooker::CookFoliageKtdcBinary(const ParsedFoliageKtdc& parsed,
                                           const SHA256Digest& productKey,
                                           FoliageCookResult& outResult) {
    outResult = {};
    outResult.ProductKey = productKey;
    std::vector<uint8_t> metaBytes;
    const uint32_t magic = 0x464F4C43u; // 'CLOF' cooked index summary
    AppendPod(metaBytes, magic);
    AppendPod(metaBytes, ProducerSchemaVersion);
    AppendPod(metaBytes, parsed.CellSizeMeters);
    AppendPod(metaBytes, parsed.CellCount);
    AppendPod(metaBytes, parsed.TotalInstanceCount);
    metaBytes.insert(metaBytes.end(), parsed.PayloadHash.Bytes.begin(), parsed.PayloadHash.Bytes.end());
    for (const auto& c : parsed.Cells) {
        AppendPod(metaBytes, c.CellX);
        AppendPod(metaBytes, c.CellZ);
        AppendPod(metaBytes, c.SpeciesCount);
        AppendPod(metaBytes, c.InstanceCount);
        AppendPod(metaBytes, c.CombinedSpecHash);
    }

    SectionedBinaryWriter::SectionInput sec{};
    std::memcpy(sec.FourCC, "INDX", 4);
    sec.SchemaVersion = 1u;
    sec.Flags = KTDC_SECTION_MANDATORY;
    sec.Data = std::move(metaBytes);
    std::vector<SectionedBinaryWriter::SectionInput> sections;
    sections.push_back(std::move(sec));
    if (!SectionedBinaryWriter::Serialize("FOLI", productKey, sections, outResult.CookedBytes, 0u, &outResult.ErrorMessage)) {
        return false;
    }
    outResult.Success = true;
    return true;
}

} // namespace Kite
