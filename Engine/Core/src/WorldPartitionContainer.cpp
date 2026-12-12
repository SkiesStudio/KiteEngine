#include <Kite/WorldPartitionContainer.hpp>
#include <Kite/WorldCellContainer.hpp>
#include <algorithm>
#include <cmath>
#include <set>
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
    if (payload.TerrainTilePaths.size() > 4096 || payload.FoliageCellPaths.size() > 4096 ||
        payload.EmbeddedSplineUUIDs.size() > 65536 || payload.SceneDeltaText.size() > (64ull << 20) ||
        !std::isfinite(payload.CellSizeMeters) || payload.CellSizeMeters <= 0) {
        if (outError) *outError = "Invalid WPAR sizes";
        return false;
    }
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

    if (rawData.size() > (64ull << 20)) {
        if (outError) *outError = "Oversized WPAR data";
        return false;
    }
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
    if (!dataEntry || !std::isfinite(outPayload.CellSizeMeters) || outPayload.CellSizeMeters <= 0 ||
        dataEntry->UncompressedSizeOrFlags > (64ull << 20) || sceneBytes > dataEntry->UncompressedSizeOrFlags ||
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
    if (!ReadString(rawData, dc, outPayload.SceneDeltaText) || dc != rawData.size() || outPayload.SceneDeltaText.size() != sceneBytes) {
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

namespace {
bool SafePath(const std::string& path) {
    const auto framed = "/" + path + "/";
    return !path.empty() && path.size() <= 4096 && path.find_first_of(":\\\n\r") == path.npos &&
           path.find('\0') == path.npos && framed.find("//") == path.npos &&
           framed.find("/../") == path.npos && framed.find("/./") == path.npos;
}

bool ValidCell(const LiveWorldCell& c) {
    for (int n = 0; n < 3; ++n)
        if (!std::isfinite(c.Min[n]) || !std::isfinite(c.Max[n]) || c.Min[n] > c.Max[n]) return false;
    if (!c.World || !c.Revision || c.Layer > 255 || c.Layer == 1 || c.Source.IsZero() ||
        c.Payload.SceneDeltaText.empty() || c.Roots.empty() || c.Roots.size() > 65536 ||
        c.Dependencies.size() > 4096 || (!c.HLODAssetPath.empty() && !SafePath(c.HLODAssetPath)) ||
        c.Payload.CellSizeMeters < 16 || !c.Roots.front()) return false;
    return std::is_sorted(c.Roots.begin(), c.Roots.end()) &&
        std::adjacent_find(c.Roots.begin(), c.Roots.end()) == c.Roots.end() &&
        std::all_of(c.Dependencies.begin(), c.Dependencies.end(), SafePath) &&
        std::all_of(c.Payload.TerrainTilePaths.begin(), c.Payload.TerrainTilePaths.end(), SafePath) &&
        std::all_of(c.Payload.FoliageCellPaths.begin(), c.Payload.FoliageCellPaths.end(), SafePath);
}
}

bool WorldCellContainer::Encode(const LiveWorldCell& cell, std::vector<uint8_t>& out, std::string& error) {
    if (!ValidCell(cell)) { error = "Invalid WPAR v2 cell"; return false; }
    std::vector<uint8_t> meta, data;
    if (!WorldPartitionContainer::SerializeCell(cell.Payload, data, &error)) return false;
    AppendU64(meta, cell.World);
    AppendU64(meta, cell.Revision);
    AppendU32(meta, cell.Layer);
    for (auto v : cell.Min) AppendF64(meta, v);
    for (auto v : cell.Max) AppendF64(meta, v);
    AppendString(meta, cell.Source.ToHex());
    AppendString(meta, SHA256Hasher::Compute(data).ToHex());
    AppendString(meta, cell.HLODAssetPath);
    AppendU32(meta, uint32_t(cell.Roots.size()));
    for (auto id : cell.Roots) AppendU64(meta, id);
    AppendU32(meta, uint32_t(cell.Dependencies.size()));
    for (auto& dep : cell.Dependencies) AppendString(meta, dep);
    auto hash = SHA256Hasher::Compute(meta);
    return SectionedBinaryWriter::Serialize(WorldPartitionContainer::kDomainFourCC, hash, {
        {{'M','E','T','A'}, 2, KTDC_SECTION_MANDATORY, std::move(meta)},
        {{'D','A','T','A'}, 2, KTDC_SECTION_MANDATORY, std::move(data)}
    }, out, 0, &error);
}

bool WorldCellContainer::Decode(std::span<const uint8_t> bytes, LiveWorldCell& out, std::string& error) {
    using W = WorldPartitionContainer;
    using Status = SectionedBinaryReader::SectionReadStatus;
    SectionedBinaryReader reader;
    if (bytes.size() > (96ull << 20)) { error = "Oversized WPAR"; return false; }
    if (!reader.Parse(bytes, W::kDomainFourCC, &error)) return false;
    std::set<std::string> seen;
    for (auto& entry : reader.Sections()) {
        std::string tag(entry.SectionFourCC, 4);
        bool known = tag == "META" || tag == "DATA";
        if (!seen.insert(tag).second || known != bool(entry.SectionFlags & KTDC_SECTION_MANDATORY)) {
            error = "Duplicate or unsupported mandatory WPAR section";
            return false;
        }
    }
    std::span<const uint8_t> meta, data;
    if (reader.ReadSection(W::kMetaFourCC, 2, meta, &error) != Status::Ok ||
        reader.ReadSection(W::kDataFourCC, 2, data, &error) != Status::Ok) return false;
    error = "Invalid WPAR v2 metadata or digest";
    if (reader.ProductKey() != SHA256Hasher::Compute(meta) || meta.size() > (20ull << 20)) return false;
    LiveWorldCell next;
    size_t pos = 0;
    if (!ReadU64(meta, pos, next.World) || !ReadU64(meta, pos, next.Revision) ||
        !ReadU32(meta, pos, next.Layer)) return false;
    for (auto& v : next.Min) if (!ReadF64(meta, pos, v)) return false;
    for (auto& v : next.Max) if (!ReadF64(meta, pos, v)) return false;
    std::string source, payload;
    uint32_t roots = 0, deps = 0;
    if (!ReadString(meta, pos, source) || !SHA256Digest::FromHex(source, next.Source) ||
        !ReadString(meta, pos, payload) || payload != SHA256Hasher::Compute(data).ToHex() ||
        !ReadString(meta, pos, next.HLODAssetPath) || !ReadU32(meta, pos, roots) ||
        roots > 65536 || roots > (meta.size() - pos) / 8) return false;
    next.Roots.resize(roots);
    for (auto& id : next.Roots) if (!ReadU64(meta, pos, id)) return false;
    if (!ReadU32(meta, pos, deps) || deps > 4096 || deps > (meta.size() - pos) / 4) return false;
    next.Dependencies.resize(deps);
    for (auto& dep : next.Dependencies) if (!ReadString(meta, pos, dep)) return false;
    if (pos != meta.size() || !W::DeserializeCell(data, next.Payload, &error) || !ValidCell(next)) return false;
    out = std::move(next);
    error.clear();
    return true;
}

} // namespace Kite
