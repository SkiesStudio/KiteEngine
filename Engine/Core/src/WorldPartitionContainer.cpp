#include <Kite/WorldPartitionContainer.hpp>
#include <Kite/Compression.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <cstring>
#include <fstream>
#include <system_error>

namespace Kite {
namespace {

void AppendU32(std::vector<uint8_t>& out, uint32_t v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof(v));
}

void AppendI32(std::vector<uint8_t>& out, int32_t v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof(v));
}

void AppendU64(std::vector<uint8_t>& out, uint64_t v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof(v));
}

void AppendF64(std::vector<uint8_t>& out, double v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof(v));
}

void AppendString(std::vector<uint8_t>& out, std::string_view s) {
    AppendU32(out, static_cast<uint32_t>(s.size()));
    if (!s.empty()) {
        out.insert(out.end(), reinterpret_cast<const uint8_t*>(s.data()),
                   reinterpret_cast<const uint8_t*>(s.data()) + s.size());
    }
}

bool ReadU32(std::span<const uint8_t> buf, size_t& cursor, uint32_t& out) {
    if (cursor + sizeof(out) > buf.size()) return false;
    std::memcpy(&out, buf.data() + cursor, sizeof(out));
    cursor += sizeof(out);
    return true;
}

bool ReadI32(std::span<const uint8_t> buf, size_t& cursor, int32_t& out) {
    if (cursor + sizeof(out) > buf.size()) return false;
    std::memcpy(&out, buf.data() + cursor, sizeof(out));
    cursor += sizeof(out);
    return true;
}

bool ReadU64(std::span<const uint8_t> buf, size_t& cursor, uint64_t& out) {
    if (cursor + sizeof(out) > buf.size()) return false;
    std::memcpy(&out, buf.data() + cursor, sizeof(out));
    cursor += sizeof(out);
    return true;
}

bool ReadF64(std::span<const uint8_t> buf, size_t& cursor, double& out) {
    if (cursor + sizeof(out) > buf.size()) return false;
    std::memcpy(&out, buf.data() + cursor, sizeof(out));
    cursor += sizeof(out);
    return true;
}

bool ReadString(std::span<const uint8_t> buf, size_t& cursor, std::string& out) {
    uint32_t len = 0u;
    if (!ReadU32(buf, cursor, len) || cursor + len > buf.size()) return false;
    out.assign(reinterpret_cast<const char*>(buf.data() + cursor), len);
    cursor += len;
    return true;
}

} // namespace

bool WorldPartitionContainer::SerializeCell(const WorldPartitionCellPayload& payload,
                                            std::vector<uint8_t>& outBytes,
                                            std::string* outError) {
    std::vector<uint8_t> meta;
    meta.reserve(128u);
    AppendI32(meta, payload.TileX);
    AppendI32(meta, payload.TileZ);
    AppendF64(meta, payload.CellSizeMeters);
    AppendU32(meta, static_cast<uint32_t>(payload.TerrainTilePaths.size()));
    AppendU32(meta, static_cast<uint32_t>(payload.FoliageCellPaths.size()));
    AppendU32(meta, static_cast<uint32_t>(payload.EmbeddedSplineUUIDs.size()));
    AppendU32(meta, static_cast<uint32_t>(payload.SceneDeltaText.size()));

    std::vector<uint8_t> rawData;
    rawData.reserve(payload.SceneDeltaText.size() + 256u);
    for (const auto& p : payload.TerrainTilePaths) AppendString(rawData, p);
    for (const auto& p : payload.FoliageCellPaths) AppendString(rawData, p);
    for (uint64_t id : payload.EmbeddedSplineUUIDs) AppendU64(rawData, id);
    AppendString(rawData, payload.SceneDeltaText);

    std::vector<uint8_t> compressedData;
    if (!CompressLZ4(rawData, compressedData, false, 9, outError)) {
        return false;
    }

    const SHA256Digest key = SHA256Hasher::Compute(meta.data(), meta.size());
    std::vector<SectionedBinaryWriter::SectionInput> sections;
    sections.push_back({ { 'M', 'E', 'T', 'A' }, kFormatVersion, KTDC_SECTION_MANDATORY, std::move(meta), 0u });
    sections.push_back({
        { 'D', 'A', 'T', 'A' },
        kFormatVersion,
        KTDC_SECTION_MANDATORY,
        std::move(compressedData),
        static_cast<uint32_t>(rawData.size())
    });

    return SectionedBinaryWriter::Serialize(kDomainFourCC, key, sections, outBytes, 0u, outError);
}

bool WorldPartitionContainer::DeserializeCell(std::span<const uint8_t> bytes,
                                              WorldPartitionCellPayload& outPayload,
                                              std::string* outError) {
    outPayload = {};
    SectionedBinaryReader reader;
    if (!reader.Parse(bytes, kDomainFourCC, outError)) {
        return false;
    }

    std::span<const uint8_t> metaSpan;
    if (reader.ReadSection(kMetaFourCC, kFormatVersion, metaSpan, outError) != SectionedBinaryReader::SectionReadStatus::Ok) {
        return false;
    }

    size_t mc = 0u;
    uint32_t terrainCount = 0u, foliageCount = 0u, splineCount = 0u, sceneBytes = 0u;
    if (!ReadI32(metaSpan, mc, outPayload.TileX) ||
        !ReadI32(metaSpan, mc, outPayload.TileZ) ||
        !ReadF64(metaSpan, mc, outPayload.CellSizeMeters) ||
        !ReadU32(metaSpan, mc, terrainCount) ||
        !ReadU32(metaSpan, mc, foliageCount) ||
        !ReadU32(metaSpan, mc, splineCount) ||
        !ReadU32(metaSpan, mc, sceneBytes) ||
        terrainCount > 4096u || foliageCount > 4096u || splineCount > 65536u) {
        if (outError) *outError = "Invalid KTDC WPAR META header";
        return false;
    }

    const KTDCSectionEntry* dataEntry = reader.FindSection(kDataFourCC);
    std::span<const uint8_t> dataSpan;
    if (!dataEntry ||
        reader.ReadSection(kDataFourCC, kFormatVersion, dataSpan, outError) != SectionedBinaryReader::SectionReadStatus::Ok) {
        return false;
    }

    std::vector<uint8_t> rawData;
    if (!DecompressLZ4(dataSpan, dataEntry->UncompressedSizeOrFlags, rawData, outError)) {
        return false;
    }

    size_t dc = 0u;
    outPayload.TerrainTilePaths.resize(terrainCount);
    for (uint32_t i = 0u; i < terrainCount; ++i) {
        if (!ReadString(rawData, dc, outPayload.TerrainTilePaths[i])) {
            if (outError) *outError = "Truncated WPAR terrain paths";
            return false;
        }
    }
    outPayload.FoliageCellPaths.resize(foliageCount);
    for (uint32_t i = 0u; i < foliageCount; ++i) {
        if (!ReadString(rawData, dc, outPayload.FoliageCellPaths[i])) {
            if (outError) *outError = "Truncated WPAR foliage paths";
            return false;
        }
    }
    outPayload.EmbeddedSplineUUIDs.resize(splineCount);
    for (uint32_t i = 0u; i < splineCount; ++i) {
        if (!ReadU64(rawData, dc, outPayload.EmbeddedSplineUUIDs[i])) {
            if (outError) *outError = "Truncated WPAR spline UUIDs";
            return false;
        }
    }
    if (!ReadString(rawData, dc, outPayload.SceneDeltaText) || outPayload.SceneDeltaText.size() != sceneBytes) {
        if (outError) *outError = "Corrupt WPAR scene delta payload";
        return false;
    }

    return true;
}

bool WorldPartitionContainer::WriteCellFile(const std::filesystem::path& diskPath,
                                            const WorldPartitionCellPayload& payload,
                                            std::string* outError) {
    std::vector<uint8_t> bytes;
    if (!SerializeCell(payload, bytes, outError)) return false;

    std::error_code ec;
    if (diskPath.has_parent_path()) {
        std::filesystem::create_directories(diskPath.parent_path(), ec);
    }
    std::ofstream out(diskPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        if (outError) *outError = "Failed opening WPAR cell file for write";
        return false;
    }
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return out.good();
}

bool WorldPartitionContainer::LoadCellFromVfs(std::string_view virtualPath,
                                              WorldPartitionCellPayload& outPayload,
                                              std::string* outError) {
    if (virtualPath.empty()) {
        if (outError) *outError = "Empty WPAR virtual path";
        return false;
    }

    const std::filesystem::path reqPath = PathFromUtf8(std::string(virtualPath));
    std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(reqPath);
    if (bytes.empty()) {
        if (outError) *outError = "Missing or empty WPAR cell in VFS";
        return false;
    }
    return DeserializeCell(bytes, outPayload, outError);
}

} // namespace Kite
